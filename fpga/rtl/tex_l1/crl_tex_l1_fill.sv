// crl_tex_l1_fill: tex_l1's line fills (docs/fpga/RTL.md 6.5). A ring of NFILL line slots, all in order: a slot is
// taken when the tags commit a miss (up to 4 a clock, bank order), read from memory (a 2-beat burst on the
// Avalon-MM-like master, RTL.md 4.9), filled as the beats return (in order) into the line buffer, and freed when the
// queue head has written it into the data banks. At most NFILL lines in flight; the tags reserve the slots before a
// round issues (crl_tex_l1_tag's credits), so a miss always gets one.
//
// Line address (COMMANDS.md 3.3, 10.1): TMEM tmem_base + (line & 0x7FFF) * 32; guest RAM guest_top + line * 32 with
// guest_fwd, else guest_top - 32 - line * 32 (the byte reversed image). The beats are stored as they come (DDR3
// order); tex_filt does the byte swap.
module crl_tex_l1_fill #(
  parameter  int NFILL = 8,
  parameter int NFL   = $clog2(NFILL),
  parameter int LA    = 21
) (
  input  logic              clk,
  input  logic              rst,
  input  logic [31:0]       guest_top,
  input  logic              guest_fwd,
  input  logic [31:0]       tmem_base,
  // misses from the tags (bank order)
  input  logic [3:0]        a_miss,
  input  logic [3:0][LA:0]  a_key,
  input  logic [3:0]        a_way,
  // the head: the oldest slot, its line, its way, its beats
  output logic              h_rdy,
  output logic [LA:0]       h_key,
  output logic              h_way,
  input  logic              h_re,
  input  logic              h_beat,
  output logic [127:0]      h_d,
  input  logic              h_free,
  output logic              busy,
  // memory
  output logic              m_rd,
  output logic [31:0]       m_a,
  output logic [7:0]        m_n,
  input  logic              m_wait,
  input  logic              m_rv,
  input  logic [127:0]      m_rd_d
);
  logic [LA:0]            rk [NFILL];  // unpacked: a mux (sv2v's packed index is a multiply , a DSP in quartus)
  logic [NFILL-1:0]       rw;
  logic [NFL:0]           ap, ip, rp, fp;
  logic                   bt;

  assign h_rdy = rp != fp;
  assign h_key = rk[fp[NFL-1:0]];
  assign h_way = rw[fp[NFL-1:0]];
  assign busy  = ap != fp;
  assign m_n   = 8'd2;

  // allocation: slot ap + the misses of the lower banks (a slot matches its place after ap against each bank's)
  logic [3:0][2:0] pre;
  assign pre[0] = '0;
  assign pre[1] = {2'b0, a_miss[0]};
  assign pre[2] = 3'(a_miss[0]) + 3'(a_miss[1]);
  assign pre[3] = 3'(a_miss[0]) + 3'(a_miss[1]) + 3'(a_miss[2]);
  always_ff @(posedge clk) begin
    for (int i = 0; i < NFILL; i++) begin
      logic [NFL-1:0] r;
      r = NFL'(i) - ap[NFL-1:0];
      for (int b = 0; b < 4; b++)
        if (a_miss[b] && (NFL + 3)'(r) == (NFL + 3)'(pre[b])) begin
          rk[i] <= a_key[b];
          rw[i] <= a_way[b];
        end
    end
    if (rst) ap <= '0;
    else ap <= ap + (NFL + 1)'(pre[3] + {2'b0, a_miss[3]});
  end

  // the master: one burst a slot, in order ; one adder: guest_top - 32 - x = (guest_top - 31) + ~x. The slot's key is
  // taken (ik , av) a clock before its address is summed into m_a (the ring's read mux and the adder in two clocks) ,
  // only into an empty ik: a burst every 2 clocks at most , its 2 beats' , and m_wait stays off ik's enable
  logic [LA:0]  ik;
  logic         av, bf;
  logic [31:0]  ia, ib, io, gtm;
  always_ff @(posedge clk) gtm <= guest_top - 32'd31;
  assign bf = !m_rd || !m_wait;
  always_comb begin
    ib = ik[LA] ? tmem_base : guest_fwd ? guest_top : gtm;
    io = ik[LA] ? {12'b0, ik[14:0], 5'b0} : {6'b0, ik[LA-1:0], 5'b0};
    ia = ib + (!ik[LA] && !guest_fwd ? ~io : io);
  end
  always_ff @(posedge clk) begin
    if (rst) begin
      m_rd <= 1'b0;
      av   <= 1'b0;
      ip   <= '0;
    end else begin
      if (!av) begin
        av <= ip != ap;
        if (ip != ap) begin
          ik <= rk[ip[NFL-1:0]];
          ip <= ip + 1'b1;
        end
      end else if (bf) av <= 1'b0;
      if (bf) begin
        m_rd <= av;
        if (av) m_a <= ia;
      end
    end
  end

  // returns: two beats a slot into the line buffer ; the head frees in order
  // 32 deep at least: an M10K (4 of them) , not 64 MLABs . the beat is registered here first (rvq , rdq): the arbiter's
  // register feeds every master , all over the chip , and the way to this RAM alone was a clock . the slot counts from m_rv:
  // the head reads beat 0 first , beat 1 (written as it does) the clock after , so a miss is no clock longer
  localparam int LBD = 2 * NFILL < 32 ? 32 : 2 * NFILL;
  logic         rvq;
  logic [NFL:0] waq;
  (* dont_merge *) logic [127:0] rdq;  // (cp_mm , the te and the vif have the same one)
  always_ff @(posedge clk) begin
    rvq <= !rst && m_rv;
    waq <= {rp[NFL-1:0], bt};
    rdq <= m_rd_d;
  end
  crl_sdp #(.W(128), .D(LBD)) u_lb (
    .clk(clk), .we(rvq), .wa($clog2(LBD)'(waq)), .wd(rdq), .re(h_re),
    .ra($clog2(LBD)'({fp[NFL-1:0], h_beat})), .rd(h_d)
  );
  always_ff @(posedge clk) begin
    if (rst) begin
      rp <= '0;
      fp <= '0;
      bt <= 1'b0;
    end else begin
      if (m_rv) begin
        bt <= !bt;
        if (bt) rp <= rp + 1'b1;
      end
      if (h_free) fp <= fp + 1'b1;
    end
  end
`ifndef SYNTHESIS
  always_ff @(posedge clk)
    if (!rst && h_re && rvq && waq == {fp[NFL-1:0], h_beat}) $error("crl_tex_l1_fill: a beat read as it is written");
`endif
endmodule
