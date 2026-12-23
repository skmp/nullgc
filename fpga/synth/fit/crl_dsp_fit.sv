// crl_dsp_fit: crl_dsp_top w/ a register at every port, for a fit of the unit alone (quartus.sh --dsp): the paths from and
// to its ports count. Not a working unit: the handshakes are a clock late.
module crl_dsp_fit (
  input  logic         clk,
  input  logic         h_clk,
  input  logic         rst,
  input  logic         h_rst,
  input  logic [37:0]  h,
  output logic [41:0]  ho,
  input  logic [65:0]  i,
  output logic [110:0] o
);
  logic         r, hr;
  logic [37:0]  hi;
  logic [41:0]  hd;
  logic [65:0]  ir;
  logic [110:0] od;
  always_ff @(posedge h_clk) begin
    hr <= h_rst;
    hi <= h;
    ho <= hd;
  end
  always_ff @(posedge clk) begin
    r  <= rst;
    ir <= i;
    o  <= od;
  end
  crl_dsp_top u_dsp (.h_clk, .h_rst(hr), .h_v(hi[0]), .h_we(hi[1]), .h_a(hi[5:2]), .h_d(hi[37:6]), .h_ack(hd[0]), .h_irq(hd[1]), .h_q(hd[33:2]), .h_st(hd[41:34]),
    .clk, .rst(r), .mem_wait(ir[0]), .mem_rv(ir[1]), .mem_q(ir[65:2]), .mem_a(od[28:0]), .mem_n(od[36:29]), .mem_rd(od[37]),
    .mem_wr(od[38]), .mem_wd(od[102:39]), .mem_be(od[110:103]));
endmodule
