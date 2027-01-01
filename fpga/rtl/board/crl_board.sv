// crl_board: the DE10-Nano top's logic (docs/fpga/RTL.md 6.14), everything but the HPS atoms and the PLLs (those
// are crl_de10's): crl_core, the lightweight bridge's register window (crl_board_lw: crl_core's register port and
// the board's registers), the VI (crl_board_vi on clk_hdmi, crl_board_vif on clk: mem's master 0, crl_board_lbuf
// between them), the audio FIFO and I2S (crl_board_aud, clk -> clk_aud) and the interrupts.
//   clocks: clk (crl_core, the F2SDRAM port, the bridge; 75 MHz on the board: crl_de10), clk_hdmi 148.5 MHz (480p, 576p: 27),
//   clk_aud 24.576 MHz, each w/ its synchronous reset (crl_de10 synchronizes them). Crossings: the line buffers and
//   the audio FIFO (dual clock M10K), Gray pointers, toggles and quasi-static values through 2-flop synchronizers.
//   f2h_irq: [0] the raster's vsync (active high in every mode; polly2's IRQ0, GIC 72), [1] crl_core's irq (a level, GIC 73), [2] the audio DSP's (a
//   level, GIC 74).
//   dsp_*: the audio DSP's registers (crl_de10_dsp, outside: its clock and memory port are); DSP_KHZ 0: there is none.
//   SYNTH_1CLK 1 ties clk_hdmi and clk_aud (and their resets) to clk (the synthesis flow's one clock: the same area).
//   rst_core: crl_core's and the VI fetch's reset (rst, or crl_de10's clock switch: the registers, the audio FIFO and
//   the bridge keep theirs); clk_sel / clk_busy / clk_cur: the core clock's select and crl_de10's sequencer (CLK);
//   KHZ0 / KHZ1 the two clocks (CLK_KHZ0 / 1).
//   vid_sel / vid_busy / vid_cur: the output's mode asked (HDMI_MODE), crl_de10's sequencer for clk_hdmi and the mode
//   running (0 1080p, 1 480p, 3 576p, 5 480i / 240p, 7 576i / 288p): vid_en: a signal wanted, in that mode (else the ADV7513 stays powered down); vid_prog: 15 kHz's
//   field has an even number of half lines, 240p / 288p (the VIC). vid_cur moves only while rst_hdmi is on and clk_hdmi gated; everything but the raster goes on.
//   CORE_STUB 1 puts crl_board_cstub (a register stub w/ crl_core's ports) in crl_core's place: synthesis of the
//   board alone, board_sim.
// After polly2-rtl polly2-de10nano/rtl/sys_top.v (what the top holds, the IRQ lines, the HDMI and I2S outputs).
module crl_board #(
  parameter int          SYNTH_1CLK = 0,
  parameter int          CORE_STUB  = 0,
  parameter int          STRIPS     = 0,
  parameter logic [31:0] KHZ0       = 32'd75000,
  parameter logic [31:0] KHZ1       = 32'd105000,
  parameter logic [31:0] DSP_KHZ    = 32'd0
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         rst_core,
  output logic         clk_sel,
  input  logic         clk_busy,
  input  logic         clk_cur,
  output logic [2:0]   vid_sel,
  input  logic         vid_busy,
  input  logic [2:0]   vid_cur,
  output logic         vid_en,
  output logic         vid_prog,
  input  logic         clk_hdmi,
  input  logic         rst_hdmi,
  input  logic         clk_aud,
  input  logic         rst_aud,
  // the lightweight bridge's AXI-3 (the atom is the master)
  input  logic [11:0]  awid,
  input  logic [20:0]  awaddr,
  input  logic [3:0]   awlen,
  input  logic         awvalid,
  output logic         awready,
  input  logic [31:0]  wdata,
  input  logic [3:0]   wstrb,
  input  logic         wvalid,
  output logic         wready,
  output logic [11:0]  bid,
  output logic         bvalid,
  input  logic         bready,
  input  logic [11:0]  arid,
  input  logic [20:0]  araddr,
  input  logic [3:0]   arlen,
  input  logic         arvalid,
  output logic         arready,
  output logic [11:0]  rid,
  output logic [31:0]  rdata,
  output logic         rlast,
  output logic         rvalid,
  input  logic         rready,
  // the F2SDRAM 128-bit Avalon-MM master (16-byte word address)
  output logic [27:0]  av_a,
  output logic [7:0]   av_n,
  output logic         av_rd,
  output logic         av_wr,
  output logic [127:0] av_wd,
  output logic [15:0]  av_be,
  input  logic         av_wait,
  input  logic         av_rv,
  input  logic [127:0] av_rd_d,
  output logic [2:0]   f2h_irq,
  // the audio DSP (crl_de10_dsp), on clk
  output logic         dsp_v,
  output logic         dsp_we,
  output logic [3:0]   dsp_a,
  output logic [31:0]  dsp_d,
  input  logic         dsp_ack,
  input  logic [31:0]  dsp_q,
  input  logic         dsp_irq,
  input  logic [7:0]   dsp_st,
  // HDMI (clk_hdmi) and I2S (clk_aud)
  output logic [23:0]  hdmi_d,
  output logic         hdmi_hs,
  output logic         hdmi_vs,
  output logic         hdmi_de,
  output logic         i2s_sclk,
  output logic         i2s_lrclk,
  output logic         i2s_d
);
  logic ch, rh, ca, ra;
  generate
  if (SYNTH_1CLK != 0) begin : g_1clk
    assign {ch, rh, ca, ra} = {clk, rst, clk, rst};
  end else begin : g_3clk
    assign {ch, rh, ca, ra} = {clk_hdmi, rst_hdmi, clk_aud, rst_aud};
  end
  endgenerate

  // the register window
  logic [7:0]  rg_a;
  logic        rg_rd, rg_wr, rg_wait, rg_rdv, irq;
  logic [31:0] rg_wd, rg_rd_d;
  logic [2:0]  vi_ctrl;
  logic [31:0] vi_xfb, vi_band;
  logic [31:5] vi_xfl;
  logic [5:0]  vi_dx;
  logic        vi_field, field_h, vid_csync, vid_on, v_hs, v_vs, v_de;
  logic [1:0]  ven, vrn;
  logic        vgo;
  logic [9:0]  vi_w, vi_h;
  logic [15:0] vi_stride;
  logic [10:0] vi_line, line_h;
  logic        vi_urun, aud_wr, aud_full, vsync;
  logic [31:0] aud_wd;
  logic [5:0]  vid_trim;
  logic [11:0] aud_level;
  assign vid_prog = vid_trim[3];
  crl_board_lw #(.KHZ0(KHZ0), .KHZ1(KHZ1), .DSP_KHZ(DSP_KHZ)) u_lw (
    .clk(clk), .rst(rst), .awid(awid), .awaddr(awaddr), .awlen(awlen), .awvalid(awvalid), .awready(awready),
    .wdata(wdata),
    .wstrb(wstrb), .wvalid(wvalid), .wready(wready), .bid(bid), .bvalid(bvalid), .bready(bready), .arid(arid),
    .araddr(araddr), .arlen(arlen), .arvalid(arvalid), .arready(arready), .rid(rid), .rdata(rdata), .rlast(rlast),
    .rvalid(rvalid),
    .rready(rready), .rg_a(rg_a), .rg_rd(rg_rd), .rg_wr(rg_wr), .rg_wd(rg_wd), .rg_wait(rg_wait), .rg_rdv(rg_rdv),
    .rg_rd_d(rg_rd_d), .vi_ctrl(vi_ctrl), .vi_band(vi_band), .clk_sel(clk_sel), .clk_busy(clk_busy),
    .clk_cur(clk_cur), .rst_core(rst_core), .vid_sel(vid_sel), .vid_busy(vid_busy), .vid_cur(vid_cur),
    .vid_en(vid_en), .vid_on(vid_on), .vid_csync(vid_csync), .vi_xfl(vi_xfl), .vi_dx(vi_dx), .vi_field(vi_field), .vid_trim(vid_trim), .aud_lr(i2s_lrclk), .vsync(vsync), .vi_xfb(vi_xfb), .vi_w(vi_w), .vi_h(vi_h), .vi_stride(vi_stride),
    .vi_line(vi_line), .vi_urun(vi_urun), .aud_wr(aud_wr), .aud_wd(aud_wd), .aud_full(aud_full),
    .aud_level(aud_level), .dsp_v(dsp_v), .dsp_we(dsp_we), .dsp_a(dsp_a), .dsp_d(dsp_d), .dsp_ack(dsp_ack), .dsp_q(dsp_q),
    .dsp_st(dsp_st)
  );

  // crl_core (or its stub)
  logic         vi_rd, vi_wait, vi_rv, guest_fwd;
  logic [31:0]  vi_a, guest_top;
  logic [7:0]   vi_n;
  logic [127:0] vi_d;
  logic         ev_v, ev_end;
  logic [7:0]   ev_op;
  generate
  if (CORE_STUB != 0) begin : g_stub
    crl_board_cstub u_core (
      .clk(clk), .rst(rst_core), .rg_a(rg_a), .rg_rd(rg_rd), .rg_wr(rg_wr), .rg_wd(rg_wd), .rg_wait(rg_wait),
      .rg_rdv(rg_rdv), .rg_rd_d(rg_rd_d), .irq(irq), .av_a(av_a), .av_n(av_n), .av_rd(av_rd), .av_wr(av_wr),
      .av_wd(av_wd), .av_be(av_be), .av_wait(av_wait), .av_rv(av_rv), .av_rd_d(av_rd_d), .vi_rd(vi_rd),
      .vi_a(vi_a), .vi_n(vi_n), .vi_wait(vi_wait), .vi_rv(vi_rv), .vi_d(vi_d), .guest_top(guest_top),
      .guest_fwd(guest_fwd), .dbg_ev_v(ev_v), .dbg_ev_op(ev_op), .dbg_ev_end(ev_end)
    );
  end else begin : g_core
    crl_core #(.STRIPS(STRIPS)) u_core (
      .clk(clk), .rst(rst_core), .rg_a(rg_a), .rg_rd(rg_rd), .rg_wr(rg_wr), .rg_wd(rg_wd), .rg_wait(rg_wait),
      .rg_rdv(rg_rdv), .rg_rd_d(rg_rd_d), .irq(irq), .av_a(av_a), .av_n(av_n), .av_rd(av_rd), .av_wr(av_wr),
      .av_wd(av_wd), .av_be(av_be), .av_wait(av_wait), .av_rv(av_rv), .av_rd_d(av_rd_d), .vi_rd(vi_rd),
      .vi_a(vi_a), .vi_n(vi_n), .vi_wait(vi_wait), .vi_rv(vi_rv), .vi_d(vi_d), .guest_top(guest_top),
      .guest_fwd(guest_fwd), .dbg_ev_v(ev_v), .dbg_ev_op(ev_op), .dbg_ev_end(ev_end)
    );
  end
  endgenerate

  // the VI
  logic         req_t, req_first, req_band, req_buf, done_t, done_band, urun_t, lb_we;
  logic [9:0]   req_line, done_line, w_frm;
  logic [7:0]   lb_wa, lb_ra;
  logic [1:0]   vi_scan;
  logic [127:0] lb_wd, lb_rd;
  crl_board_vif u_vif (
    .clk(clk), .rst(rst_core), .req_t(req_t), .req_line(req_line), .req_first(req_first), .req_band(req_band),
    .req_buf(req_buf), .done_t(done_t), .done_line(done_line), .done_band(done_band), .band(vi_band), .urun_t(urun_t),
    .line_h(line_h), .mode(vid_cur[0]), .field_h(field_h), .field(vi_field), .xfl(vi_xfl), .urun(vi_urun), .line(vi_line), .scan(vi_scan), .xfb(vi_xfb), .stride(vi_stride), .w(w_frm),
    .guest_top(guest_top), .guest_fwd(guest_fwd), .vi_rd(vi_rd), .vi_a(vi_a), .vi_n(vi_n), .vi_wait(vi_wait),
    .vi_rv(vi_rv), .vi_d(vi_d), .lb_we(lb_we), .lb_wa(lb_wa), .lb_wd(lb_wd)
  );
  // clk's side of the raster's config and of the signal wanted : a register w/ no other load right in front of the crossing (clk_hdmi's
  // synchronizers , 6 ns w/ 2.5 ns of skew against it) : the bridge's registers are where the bridge is
  (* preserve, dont_merge, dont_retime *) logic [37:0] vq;
  always_ff @(posedge clk) vq <= {vid_en, vid_on, vid_csync, vi_dx, vid_trim, vi_ctrl[2], vi_ctrl[0], vi_ctrl[1], vi_w, vi_h};
  crl_board_lbuf u_lbuf (.wclk(clk), .we(lb_we), .wa(lb_wa), .wd(lb_wd), .rclk(ch), .ra(lb_ra), .rd(lb_rd));
  crl_board_vi u_vi (
    .clk(ch), .rst(rh), .mode(vid_cur), .cfg_on(vq[21]), .cfg_dbl(vq[20]), .cfg_w(vq[19:10]), .cfg_h(vq[9:0]), .cfg_band(vq[22]),
    .cfg_trim(vq[28:23]), .cfg_dx(vq[34:29]), .cfg_csync(vq[35]), .fl(field_h),
    .req_t(req_t), .req_line(req_line), .req_first(req_first), .req_band(req_band), .req_buf(req_buf), .done_t(done_t),
    .done_line(done_line), .done_band(done_band), .w_frm(w_frm), .scan(vi_scan), .urun_t(urun_t),
    .line(line_h), .lb_ra(lb_ra),
    .lb_rd(lb_rd), .hd(hdmi_d), .hs(v_hs), .vs(v_vs), .de(v_de), .vsync(vsync)
  );
  // no sync leaves the chip w/o a signal wanted (vid_on; the syncs at rest: high in all modes but 1080p): a power down the
  // ADV7513 missed (its I2C has no ACK check) shows nothing
  // (they open once the mode asked runs, and shut w/ vid_on alone: a switch ends in the raster's reset as before)
  always_ff @(posedge ch) begin
    ven <= {ven[0], vq[36]};
    vrn <= {vrn[0], vq[37]};
    vgo <= ven[1] && (vrn[1] || vgo);
  end
  assign {hdmi_hs, hdmi_vs, hdmi_de} = vgo ? {v_hs, v_vs, v_de} : {vid_cur[0], vid_cur[0], 1'b0};

  // audio
  crl_board_aud u_aud (
    .clk(clk), .rst(rst), .wr(aud_wr), .wd(aud_wd), .full(aud_full), .level(aud_level), .clk_aud(ca), .rst_aud(ra),
    .sclk(i2s_sclk), .lrclk(i2s_lrclk), .sdata(i2s_d)
  );

  assign f2h_irq = {dsp_irq, irq, vsync};
endmodule
