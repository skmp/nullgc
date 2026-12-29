// crl_ff: crl_de10 without the HPS atoms and the PLLs, for the joint simulation (fpga/sim/ff): crl_board (the renderer,
// CORE_STUB 1: its stub), its F2SDRAM terminator, and the audio DSP on a port of its own.
module crl_ff #(
  parameter int CORE_STUB = 0
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         rst_core,
  input  logic         clk_dsp,
  input  logic         rst_dsp,
  input  logic         clk_hdmi,
  input  logic         rst_hdmi,
  input  logic         clk_aud,
  input  logic         rst_aud,
  // the lightweight bridge, single beats
  input  logic [20:0]  awaddr,
  input  logic         awvalid,
  output logic         awready,
  input  logic [31:0]  wdata,
  input  logic         wvalid,
  output logic         wready,
  output logic         bvalid,
  input  logic [20:0]  araddr,
  input  logic         arvalid,
  output logic         arready,
  output logic [31:0]  rdata,
  output logic         rvalid,
  // the F2SDRAM ports: 0 (128 bits, on clk), 1 (64 bits, on clk_dsp)
  output logic [27:0]  p0_a,
  output logic [7:0]   p0_n,
  output logic         p0_rd,
  output logic         p0_wr,
  output logic [127:0] p0_wd,
  output logic [15:0]  p0_be,
  input  logic         p0_wait,
  input  logic         p0_rv,
  input  logic [127:0] p0_q,
  output logic [28:0]  p1_a,
  output logic [7:0]   p1_n,
  output logic         p1_rd,
  output logic         p1_wr,
  output logic [63:0]  p1_wd,
  output logic [7:0]   p1_be,
  input  logic         p1_wait,
  input  logic         p1_rv,
  input  logic [63:0]  p1_q,
  output logic [2:0]   irq,
  output logic         vs
);
  logic [27:0]  s_a;
  logic [7:0]   s_n;
  logic         s_rd, s_wr, s_wait, s_rv, quiet;
  logic [127:0] s_wd, s_q;
  logic [15:0]  s_be;
  logic         d_v, d_we, d_ack, d_irq;
  logic [3:0]   d_a;
  logic [31:0]  d_d, d_q;
  logic [7:0]   d_st;
  logic [11:0]  bid, rid;
  logic         rlast, clk_sel, hs, de, i0, i1, i2;
  logic [2:0]   vid_sel;
  logic         v0, v1;
  logic [23:0]  hd;
  crl_board #(.CORE_STUB(CORE_STUB), .KHZ0(32'd100000), .KHZ1(32'd100000), .DSP_KHZ(32'd90000)) u_board (
    .clk(clk), .rst(rst), .rst_core(rst_core), .clk_sel(clk_sel), .clk_busy(1'b0), .clk_cur(clk_sel), .clk_hdmi(clk_hdmi),
    .vid_sel(vid_sel), .vid_busy(1'b0), .vid_cur(3'd0), .vid_en(v0), .vid_prog(v1),
    .rst_hdmi(rst_hdmi), .clk_aud(clk_aud), .rst_aud(rst_aud), .awid(12'd0), .awaddr(awaddr), .awlen(4'd0),
    .awvalid(awvalid), .awready(awready), .wdata(wdata), .wstrb(4'hF), .wvalid(wvalid), .wready(wready), .bid(bid),
    .bvalid(bvalid), .bready(1'b1), .arid(12'd0), .araddr(araddr), .arlen(4'd0), .arvalid(arvalid), .arready(arready),
    .rid(rid), .rdata(rdata), .rlast(rlast), .rvalid(rvalid), .rready(1'b1), .av_a(s_a), .av_n(s_n), .av_rd(s_rd),
    .av_wr(s_wr), .av_wd(s_wd), .av_be(s_be), .av_wait(s_wait), .av_rv(s_rv), .av_rd_d(s_q), .f2h_irq(irq), .dsp_v(d_v),
    .dsp_we(d_we), .dsp_a(d_a), .dsp_d(d_d), .dsp_ack(d_ack), .dsp_q(d_q), .dsp_irq(d_irq), .dsp_st(d_st), .hdmi_d(hd),
    .hdmi_hs(hs), .hdmi_vs(vs), .hdmi_de(de), .i2s_sclk(i0), .i2s_lrclk(i1), .i2s_d(i2)
  );
  crl_de10_term u_term (
    .clk(clk), .rst(rst_core), .s_a(s_a), .s_n(s_n), .s_rd(s_rd), .s_wr(s_wr), .s_wd(s_wd), .s_be(s_be),
    .s_wait(s_wait), .s_rv(s_rv), .s_rd_d(s_q), .m_a(p0_a), .m_n(p0_n), .m_rd(p0_rd), .m_wr(p0_wr), .m_wd(p0_wd), .m_be(p0_be),
    .m_wait(p0_wait), .m_rv(p0_rv), .m_rd_d(p0_q), .quiet(quiet)
  );
  crl_de10_dsp u_dsp (
    .h_clk(clk), .h_rst(rst), .h_v(d_v), .h_we(d_we), .h_a(d_a), .h_d(d_d), .h_ack(d_ack), .h_q(d_q), .h_irq(d_irq),
    .h_st(d_st), .clk(clk_dsp), .rst(rst_dsp), .m_a(p1_a), .m_n(p1_n), .m_rd(p1_rd), .m_wr(p1_wr), .m_wd(p1_wd), .m_be(p1_be),
    .m_wait(p1_wait), .m_rv(p1_rv), .m_rd_d(p1_q)
  );
endmodule
