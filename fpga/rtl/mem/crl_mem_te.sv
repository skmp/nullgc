// crl_mem_te: the tile engine (docs/fpga/RTL.md 4.12, 6.13): LOAD / STORE / FLUSH of a tile's planes between the
// EFB in DDR3 (efb_base, +0x200000 for z, + t * 4096, a row 128 bytes, COMMANDS.md 3.2) and the PE's other buffer
// (tb_*: a beat = 4 pixels of a row, tb_a = y * 8 + x / 4, TB_LAT 2). Valid rows only: 16 for t >= 320, else 32.
// The words follow mdl_tile_get's pending rule and mdl_tile_flush: a word is (d & ~m) | (v & m), m and v of its plane
//   LOAD   d the DDR3 word        colour (cm, cv), z (0, -)           -> tb, as the beats come (tb has no stall)
//   STORE  d the tb word          (0, -) both planes, only the dirty planes (tb_cw / tb_zw at the op's start)
//   FLUSH  colour (cm, cv) on the DDR3 word (no read when cm = FFFFFF), z (FFFFFF, zv) w/o a read
// STORE / FLUSH words go through a FIFO (SF beats of 4 x 24 bits, an M10K) into 32-beat write bursts, a burst only
// with 32 beats in it (no gap holds the port), the top byte of each word 0. The planes run colour then z; three
// walkers: S (read commands, tb reads, constant words), R (read beats), W (write beats). te_tbf: done w/ tb (LOAD:
// the last beat written, STORE: the last beat read, FLUSH: with te_done); te_done: every write beat taken by the
// port (the arbiter's stage holds none of master 1's). The master port is master 1 of crl_mem_arb (4.11).
module crl_mem_te #(
  parameter  int SF = 256,
  parameter int SW = $clog2(SF)
) (
  input  logic          clk,
  input  logic          rst,
  input  logic [31:0]   efb_base,
  input  logic          te_v,
  output logic          te_rdy,
  input  logic [1:0]    te_op,
  input  logic [8:0]    te_t,
  input  logic          te_c,
  input  logic          te_z,
  input  logic [23:0]   te_cm,
  input  logic [23:0]   te_cv,
  input  logic [23:0]   te_zv,
  output logic          te_tbf,
  output logic          te_done,
  output logic          te_sc,
  output logic          te_sz,
  output logic          tb_re,
  output logic          tb_we,
  output logic          tb_z,
  output logic [7:0]    tb_a,
  output logic [127:0]  tb_wd,
  input  logic [127:0]  tb_rd,
  input  logic          tb_cw,
  input  logic          tb_zw,
  output logic          m_rd,
  output logic          m_wr,
  output logic [31:0]   m_a,
  output logic [7:0]    m_n,
  output logic [127:0]  m_wd,
  output logic [15:0]   m_be,
  input  logic          m_wait,
  input  logic          m_rv,
  input  logic [127:0]  m_rd_d,
  input  logic          o_mw      // the arbiter's stage holds a write beat of this master
);
  // the op
  logic        busy, ld, st, fl, kc, bot, pc, pz, tbs;
  logic [8:0]  t;
  logic [23:0] mc, mz, vc, vz;
  // S: read commands (32 beats), tb reads and constant words ; R: read beats ; W: write bursts
  logic        sz, sf, rz, rf, wz, wf, wact;
  logic [7:0]  sb, rb;
  logic [2:0]  wb;
  logic [4:0]  wi;
  // the FIFO
  logic [SW:0] occ, wc, wp, rp;
  logic        wc32;  // wc >= 32
  logic        hv, re, pop, popd;
  logic [95:0] fq;
  // the 3-clock tb read pipe (tb_re, then TB_LAT) and the merge stage
  logic [2:0]  pv, pzp;
  logic        mg_tb, mg_ff;
  logic [95:0] mg_d;
  // the read beat , registered here first (a clock more a LOAD): the arbiter's register feeds every master , all over
  // the chip , and the way to the merge was a clock
  logic        rvq;
  (* dont_merge *) logic [95:0] rdq;  // (cp_mm , tex_l1 and the vif have the same one)
  always_ff @(posedge clk) begin
    rvq <= !rst && m_rv;
    for (int j = 0; j < 4; j++) rdq[24 * j +: 24] <= m_rd_d[32 * j +: 24];
  end

  assign te_rdy = !busy;
  assign m_n    = 8'd32;
  assign m_be   = '1;
  assign m_wr   = wact && hv;
  always_comb for (int j = 0; j < 4; j++) m_wd[32 * j +: 32] = {8'd0, fq[24 * j +: 24]};

  function automatic logic lastb(input logic [7:0] b, input logic bt);
    return bt ? b[6:0] == 7'h7F : b == 8'hFF;
  endfunction

  logic srd, spush, rdgo, wgo, lst;
  assign srd   = ld || (fl && !sz && !kc);
  assign spush = busy && !sf && !srd && occ < (SW + 1)'(SF) && rf;
  assign rdgo  = busy && !sf && srd && !m_rd && !wact && !wgo && (ld || occ <= (SW + 1)'(SF - 32));
  assign wgo   = busy && !wf && !m_rd && !wact && wc32;
  assign pop   = m_wr && !m_wait;
  assign re    = (!hv || pop) && wp != rp;
  assign lst   = bot ? wb[1:0] == 2'd3 : wb == 3'd7;

  // the op's fields load in every clock w/o an op , te_v only sets busy (it comes late , over a hundred enables behind
  // it) : nothing below moves w/o busy
  always_ff @(posedge clk) begin
    if (!busy) begin
      logic c, z;
      c   = te_c && (te_op != 2'd1 || tb_cw);
      z   = te_z && (te_op != 2'd1 || tb_zw);
      ld  <= te_op == 2'd0;
      st  <= te_op == 2'd1;
      fl  <= te_op == 2'd2;
      kc  <= te_cm == 24'hFFFFFF;
      t   <= te_t;
      bot <= te_t >= 9'd320;
      pc  <= c;
      pz  <= z;
      mc  <= te_op == 2'd1 ? 24'd0 : te_cm;
      mz  <= te_op == 2'd2 ? 24'hFFFFFF : 24'd0;
      vc  <= te_cv;
      vz  <= te_zv;
      sz  <= !c;
      sb  <= '0;
      sf  <= !c && !z;
      rz  <= te_op == 2'd0 && !c;
      rb  <= '0;
      rf  <= te_op == 2'd0 ? !c && !z : !(te_op == 2'd2 && c && te_cm != 24'hFFFFFF);
      wz  <= !c;
      wb  <= '0;
      wf  <= te_op == 2'd0 || (!c && !z);
    end else begin
      // S
      if (rdgo || spush) begin
        if (rdgo ? (bot ? sb[6:5] == 2'd3 : sb[7:5] == 3'd7) : lastb(sb, bot)) begin
          sb <= '0;
          if (!sz && pz) sz <= 1'b1;
          else sf <= 1'b1;
        end else sb <= rdgo ? sb + 8'd32 : sb + 8'd1;
      end
      // R
      if (rvq) begin
        if (lastb(rb, bot)) begin
          rb <= '0;
          if (!rz && ld && pz) rz <= 1'b1;
          else rf <= 1'b1;
        end else rb <= rb + 1'b1;
      end
      // W
      if (pop && wi == 5'd31) begin
        if (lst) begin
          wb <= '0;
          if (!wz && pz) wz <= 1'b1;
          else wf <= 1'b1;
        end else wb <= wb + 1'b1;
      end
    end
    // loaded in every clock w/o a command: rdgo and wgo start one only then
    if (!m_rd && !wact) m_a <= {efb_base[31:22], wgo ? wz : sz, t, wgo ? wb : sb[7:5], 9'd0};
    if (pop) wi <= wi + 1'b1;
    if (wgo) wi <= '0;
    if (rst) begin
      busy <= 1'b0;
      m_rd <= 1'b0;
      wact <= 1'b0;
      tbs  <= 1'b0;
    end else begin
      if (te_v && te_rdy) busy <= 1'b1;
      if (!busy) tbs <= 1'b0;
      if (m_rd && !m_wait) m_rd <= 1'b0;
      if (rdgo) m_rd <= 1'b1;
      if (wgo) wact <= 1'b1;
      if (pop && wi == 5'd31) wact <= 1'b0;
      if (te_tbf) tbs <= 1'b1;
      if (te_done) busy <= 1'b0;
    end
  end

  // the tb read pipe (STORE) / constant words (FLUSH), and the merge (every word that goes to tb or the FIFO)
  always_ff @(posedge clk) begin
    logic [95:0] d;
    logic        pl;
    pl = pv[2] ? pzp[2] : rz;
    for (int j = 0; j < 4; j++) begin
      d[24 * j +: 24] = st ? tb_rd[32 * j +: 24] : rdq[24 * j +: 24];
      mg_d[24 * j +: 24] <= (d[24 * j +: 24] & ~(pl ? mz : mc)) | ((pl ? vz : vc) & (pl ? mz : mc));
    end
    if (spush) begin
      tb_a <= sb;
      tb_z <= sz;
    end else if (rvq) begin
      tb_a <= rb;
      tb_z <= rz;
    end
    pzp <= {pzp[1:0], sz};
    if (rst) begin
      pv    <= '0;
      tb_re <= 1'b0;
      mg_tb <= 1'b0;
      mg_ff <= 1'b0;
    end else begin
      pv    <= {pv[1:0], spush};
      tb_re <= spush && st;
      mg_tb <= rvq && ld;
      mg_ff <= pv[2] || (rvq && !ld);
    end
  end
  assign tb_we = mg_tb;
  always_comb for (int j = 0; j < 4; j++) tb_wd[32 * j +: 32] = {8'd0, mg_d[24 * j +: 24]};

  // the FIFO: occ the slots taken (words reserved: tb reads and read bursts in flight, words in the ram and the head ,
  // freed a clock after they are sent), wc the words
  // written and not yet sent ; the head is the ram's read register (show ahead , a word a clock)
  (* ramstyle = "M10K" *) logic [95:0] fm [SF];
  always_ff @(posedge clk) begin
    if (mg_ff) fm[wp[SW-1:0]] <= mg_d;
    if (re) fq <= fm[rp[SW-1:0]];
    if (rst || !busy) begin
      occ <= '0;
      wc  <= '0;
      wc32 <= 1'b0;
      wp  <= '0;
      rp  <= '0;
      hv  <= 1'b0;
      popd <= 1'b0;
    end else begin
      popd <= pop;
      occ <= occ + (rdgo && !ld ? (SW + 1)'(32) : (SW + 1)'(spush)) - (SW + 1)'(popd);
      wc  <= wc + (SW + 1)'(mg_ff) - (SW + 1)'(pop);
      // the next wc's: a word more reaches 32 from 31 , a word less leaves it from 32
      if (mg_ff && !pop) wc32 <= wc[SW:5] != '0 || &wc[4:0];
      else if (pop && !mg_ff) wc32 <= wc[SW:5] != '0 && wc != (SW + 1)'(32);
      if (mg_ff) wp <= wp + 1'b1;
      if (re) rp <= rp + 1'b1;
      if (re) hv <= 1'b1;
      else if (pop) hv <= 1'b0;
    end
  end

`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && !busy && (m_rd || wact || rvq || hv || popd || mg_ff || mg_tb ||
        spush || pv != '0 || te_tbf || te_done))
      $error("crl_mem_te: something moves w/o an op");
    else if (seen && wc32 != (wc >= (SW + 1)'(32))) $error("crl_mem_te: the words for a burst");
`endif

  // done: S, R, W walked, nothing in the pipe or the FIFO, the last write beat taken by the port
  logic dn;
  assign dn = sf && rf && wf && !pv[0] && !pv[1] && !pv[2] && !mg_tb && !mg_ff && !hv && wc == '0 && !o_mw;
  always_ff @(posedge clk) begin
    if (rst) begin
      te_tbf  <= 1'b0;
      te_done <= 1'b0;
      te_sc   <= 1'b0;
      te_sz   <= 1'b0;
    end else begin
      te_tbf  <= busy && !tbs && !te_tbf && (st ? sf && !pv[0] && !pv[1] && !pv[2] : dn);
      te_done <= busy && !te_done && dn;
      te_sc   <= busy && !te_done && dn && st && pc;
      te_sz   <= busy && !te_done && dn && st && pz;
    end
  end
endmodule
