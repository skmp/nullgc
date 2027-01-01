// crl_cp_reg: the cp's registers (docs/fpga/RTL.md 4.10, 4.15; COMMANDS.md 2) behind the register port: a single-beat
// Avalon slave, a read's data a clock later (rg_rdv), APER_DATA and DBG_DATA through the executor (sl_*: the access
// waits, rg_wait high until it is done). An access is decoded in the clock before it is taken (the master holds it while
// rg_wait is up: one clock at least): rg_wait and each register's write enable are flops, the bus comes from far away.
// The base registers (RING_BASE / SIZE, GUEST_TOP / SIZE, TMEM_BASE, EFB_BASE) ignore writes while RUN; IRQ_STATUS is write 1 to clear; PERF_CTRL 0x0BAD0000 clears the counters; a SOFT_RESET (CTRL
// bit 1, self-clearing) clears WPTR, PERF and IRQ_STATUS here. r0's PERF set (4.10): 0 busy clocks, 1 segments, 2
// tiles, 3 prim refs, 26 copies, 27 TMEM loads, 28 setup drains, 29 state drains, 30 drain clocks, 31 mem's beats on
// the port (its beat); the others read 0. The counters live in a 16 x 32 LUT RAM, one updated a clock in turn from a
// 4-bit count of its pulses since its last turn (a read adds that count: exact).
// After polly2-rtl polly2-de10nano/rtl/pvr_mmio.sv (the hand decode, a read a clock later, waitrequest only for the
// accesses that wait).
// r0's DDR3 window (RTL.md 4.10): the address registers keep bits 0-27 (bits 28-31 read 3; FENCE_ADDR 0 still 0),
// TMEM_BASE bits 20-27, EFB_BASE 22-27.
module crl_cp_reg #(
  parameter int VER = 2         // VERSION (COMMANDS.md 2) : 2 compact prims , 3 strip and list records
) (
  input  logic        clk,
  input  logic        rst,
  input  logic [7:0]  rg_a,
  input  logic        rg_rd,
  input  logic        rg_wr,
  input  logic [31:0] rg_wd,
  output logic        rg_wait,
  output logic        rg_rdv,
  output logic [31:0] rg_rd_d,
  output logic        irq,
  // to the executor
  output logic        run,
  output logic        sr,        // SOFT_RESET written (a pulse)
  input  logic        sr_clr,    // the soft reset's clear
  output logic        fwd,
  output logic        irq_en,
  output logic [31:0] ring_base,
  output logic [23:0] ring_mask,
  output logic [23:0] wptr,
  output logic [31:0] fence_addr,
  output logic [31:0] guest_top,
  output logic [31:0] guest_size,
  output logic [31:0] tmem_base,
  output logic [31:0] efb_base,
  output logic [31:0] aper,
  output logic [31:0] dbg,
  output logic        sl_v,      // an APER_DATA / DBG_DATA access for the executor
  output logic        sl_wr,
  output logic        sl_dbg,
  output logic [31:0] sl_wd,
  input  logic        sl_done,
  input  logic [31:0] sl_rd,
  input  logic [23:0] rptr,
  input  logic [31:0] fence_done,
  input  logic        busy,
  input  logic        idle,
  input  logic [7:0]  err,
  input  logic [31:0] err_info,
  input  logic [31:0] err_data,
  input  logic [1:0]  irq_set,
  input  logic [9:0]  pv         // PERF pulses : 0 1 2 3 26 27 28 29 30 31
);
  logic [9:0]       ctrl;
  logic [27:12]     rb_r;
  logic [27:2]      fa_r;
  logic             fa_v;
  logic [27:0]      gt_r;
  logic [27:20]     tm_r;
  logic [27:22]     eb_r;
  assign ring_base  = {4'h3, rb_r, 12'd0};
  assign fence_addr = fa_v ? {4'h3, fa_r, 2'd0} : 32'd0;
  assign guest_top  = {4'h3, gt_r};
  assign tmem_base  = {4'h3, tm_r, 20'd0};
  assign efb_base   = {4'h3, eb_r, 22'd0};
  logic [24:0]      rsz;
  logic [1:0]       ist, imk;
  // PERF : pm (LUT RAM) + pa (pulses since the counter's turn) ; pz : cleared , pm not yet
  logic [31:0]      pm [16];
  logic [9:0][3:0]  pa;
  logic [9:0]       pz;
  logic [3:0]       pt, pi;
  logic [31:0]      pq;
  always_comb begin
    pi = 4'd15;
    case (rg_a)
      8'h20: pi = 4'd0;
      8'h21: pi = 4'd1;
      8'h22: pi = 4'd2;
      8'h23: pi = 4'd3;
      8'h3A: pi = 4'd4;
      8'h3B: pi = 4'd5;
      8'h3C: pi = 4'd6;
      8'h3D: pi = 4'd7;
      8'h3E: pi = 4'd8;
      8'h3F: pi = 4'd9;
      default: ;
    endcase
  end
  // a PERF read : its index registered (pr) , the sum registered (pq_r) , taken the clock after (2 wait clocks)
  logic [3:0] pr;
  assign pq = pr == 4'd15 ? 32'd0 : (pz[pr] ? 32'd0 : pm[pr]) + 32'(pa[pr]);
  always_ff @(posedge clk) pm[pt] <= (pz[pt] ? 32'd0 : pm[pt]) + 32'(5'(pa[pt]) + 5'(pv[pt]));
  // ph : the access is taken in this clock , ph_n in the next . what is registered w/ it : re a read of a register's , sle APER_DATA or
  // DBG_DATA , we_* a write of that register (the bases' only while not RUN)
  logic             ph, ph_n, sl, re, sle;
  logic             we_ctrl, we_rb, we_rs, we_wp, we_fa, we_is, we_im, we_gt, we_gs, we_tm, we_eb, we_ap, we_db, we_pz;
  assign ph_n = (rg_rd || rg_wr) && !ph && !sl_v && (!rg_rd || pi == 4'd15 || pw == 2'd1);
  assign sl   = rg_a == 8'h15 || rg_a == 8'h17;
  assign run    = ctrl[0];
  assign fwd    = ctrl[2];
  assign irq_en = ctrl[4];
  logic [1:0]  pw;
  logic [31:0] pq_r;
  assign rg_wait = !ph;
  assign irq = |(ist & imk) && ctrl[4];

  logic [31:0] rv;
  always_comb begin
    rv = '0;
    case (rg_a)
      8'h00: rv = 32'h4E475831;
      8'h01: rv = VER;
      8'h02: rv = {22'd0, ctrl[9:8], 3'd0, ctrl[4:2], 1'b0, ctrl[0]};
      8'h03: rv = {16'd0, err, 5'd0, err != 0, idle, busy};
      8'h04: rv = ring_base;
      8'h05: rv = {7'd0, rsz};
      8'h06: rv = {8'd0, wptr};
      8'h07: rv = {8'd0, rptr};
      8'h08: rv = fence_done;
      8'h09: rv = fence_addr;
      8'h0A: rv = {30'd0, ist};
      8'h0B: rv = {30'd0, imk};
      8'h0C: rv = guest_top;
      8'h0D: rv = guest_size;
      8'h0E: rv = tmem_base;
      8'h0F: rv = efb_base;
      8'h10: rv = err_info;
      8'h11: rv = err_data;
      8'h14: rv = aper;
      8'h16: rv = dbg;
      default: rv = pq_r;
    endcase
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      ctrl       <= '0;
      rb_r       <= '0;
      rsz        <= 25'h1000;
      ring_mask  <= 24'hFFF;
      wptr       <= '0;
      fa_v       <= 1'b0;
      ist        <= '0;
      imk        <= '0;
      gt_r       <= 28'h5800000;
      guest_size <= 32'h01800000;
      tm_r       <= 8'h01;
      eb_r       <= 6'h0B;
      aper       <= '0;
      dbg        <= '0;
      pa         <= '0;
      pz         <= '1;
      pt         <= '0;
      rg_rdv     <= 1'b0;
      pw         <= 2'd0;
      {ph, re, sle} <= '0;
      {we_ctrl, we_rb, we_rs, we_wp, we_fa, we_is, we_im, we_gt, we_gs, we_tm, we_eb, we_ap, we_db, we_pz} <= '0;
      sl_v       <= 1'b0;
      sr         <= 1'b0;
    end else begin
      sr     <= 1'b0;
      ph      <= ph_n;
      re      <= ph_n && rg_rd && !sl;
      sle     <= ph_n && sl;
      we_ctrl <= ph_n && rg_wr && rg_a == 8'h02;
      we_rb   <= ph_n && rg_wr && rg_a == 8'h04 && !run;
      we_rs   <= ph_n && rg_wr && rg_a == 8'h05 && !run;
      we_wp   <= ph_n && rg_wr && rg_a == 8'h06;
      we_fa   <= ph_n && rg_wr && rg_a == 8'h09;
      we_is   <= ph_n && rg_wr && rg_a == 8'h0A;
      we_im   <= ph_n && rg_wr && rg_a == 8'h0B;
      we_gt   <= ph_n && rg_wr && rg_a == 8'h0C && !run;
      we_gs   <= ph_n && rg_wr && rg_a == 8'h0D && !run;
      we_tm   <= ph_n && rg_wr && rg_a == 8'h0E && !run;
      we_eb   <= ph_n && rg_wr && rg_a == 8'h0F && !run;
      we_ap   <= ph_n && rg_wr && rg_a == 8'h14;
      we_db   <= ph_n && rg_wr && rg_a == 8'h16;
      we_pz   <= ph_n && rg_wr && rg_a == 8'h1F && rg_wd == 32'h0BAD0000;
      rg_rdv <= re;
      pw     <= rg_rd && pi != 4'd15 && pw != 2'd2 ? pw + 2'd1 : 2'd0;
      pr     <= pi;
      pq_r   <= pq;
      pt <= pt == 4'd9 ? 4'd0 : pt + 4'd1;
      for (int i = 0; i < 10; i++) pa[i] <= 4'(i) == pt ? 4'd0 : pa[i] + 4'(pv[i]);
      pz[pt] <= 1'b0;
      ist <= ist | irq_set;
      // (loaded every clock : looked at only w/ rg_rdv)
      rg_rd_d <= sl_done ? sl_rd : rv;
      if (sle) begin
        sl_v   <= 1'b1;
        sl_wr  <= rg_wr;
        sl_dbg <= rg_a == 8'h17;
        sl_wd  <= rg_wd;
      end
      if (sl_done) begin
        sl_v <= 1'b0;
        if (!sl_wr) rg_rdv <= 1'b1;
        // AUTOINC : x + 1 ; DBG : the index + 1 , every access
        if (sl_dbg) dbg[15:0] <= dbg[15:0] + 16'd1;
        else if (aper[31]) aper[9:0] <= aper[9:0] + 10'd1;
      end
      if (we_ctrl) begin
        ctrl <= {rg_wd[9:8], 3'd0, rg_wd[4:2], 1'b0, rg_wd[0]};
        sr   <= rg_wd[1];
      end
      if (we_rb) rb_r <= rg_wd[27:12];
      if (we_rs) begin
        rsz       <= rg_wd[24:0];
        ring_mask <= 24'(rg_wd[24:0] - 25'd1);
      end
      if (we_wp) wptr <= {rg_wd[23:2], 2'd0};
      if (we_fa) begin
        fa_r <= rg_wd[27:2];
        fa_v <= rg_wd[31:2] != 0;
      end
      if (we_is) ist <= (ist | irq_set) & ~rg_wd[1:0];
      if (we_im) imk <= rg_wd[1:0];
      if (we_gt) gt_r <= rg_wd[27:0];
      if (we_gs) guest_size <= rg_wd;
      if (we_tm) tm_r <= rg_wd[27:20];
      if (we_eb) eb_r <= rg_wd[27:22];
      if (we_ap) aper <= rg_wd;
      if (we_db) dbg <= rg_wd;
      if (we_pz) begin
        pa <= '0;
        pz <= '1;
      end
      if (sr_clr) begin
        wptr <= '0;
        pa   <= '0;
        pz   <= '1;
        ist  <= '0;
      end
    end
  end
`ifndef SYNTHESIS
  // the bus stands still while it waits , and the enables are the access's
  logic        seen, bw;  // seen : a reset was (the registers are random before it)
  logic [41:0] bus;
  initial seen = 1'b0;
  always_ff @(posedge clk) begin
    if (rst) seen <= 1'b1;
    bw  <= (rg_rd || rg_wr) && rg_wait;
    bus <= {rg_rd, rg_wr, rg_a, rg_wd};
    if (seen && !rst && bw && bus != {rg_rd, rg_wr, rg_a, rg_wr ? rg_wd : bus[31:0]}) $error("crl_cp_reg: the access moved while it waits");
    if (seen && !rst && ph && ((sl_v || !(rg_rd || rg_wr)) || sle != sl || re != (rg_rd && !sl) ||
        we_gs != (rg_wr && rg_a == 8'h0D && !run) || we_wp != (rg_wr && rg_a == 8'h06) || we_ctrl != (rg_wr && rg_a == 8'h02) ||
        we_pz != (rg_wr && rg_a == 8'h1F && rg_wd == 32'h0BAD0000))) $error("crl_cp_reg: the decode isn't the access's");
  end
`endif
endmodule
