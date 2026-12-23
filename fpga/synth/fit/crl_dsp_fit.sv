// crl_dsp_fit: crl_dsp w/ a register at every port, for a fit of the unit alone (quartus.sh --dsp): the paths from and to
// its ports count. Not a working unit: the handshakes are a clock late.
module crl_dsp_fit (
  input  logic         clk,
  input  logic         rst,
  input  logic [120:0] i,
  output logic [121:0] o
);
  logic         r;
  logic [120:0] ir;
  logic [121:0] od;
  always_ff @(posedge clk) begin
    r  <= rst;
    ir <= i;
    o  <= od;
  end
  crl_dsp u_dsp (.clk, .rst(r),
    .h_we(ir[0]), .h_re(ir[1]), .h_a(ir[4:2]), .h_d(ir[20:5]), .ld_we(ir[21]), .ld_c(ir[22]), .ld_a(ir[34:23]), .ld_d(ir[50:35]),
    .mm_rdy(ir[51]), .mm_wrdy(ir[52]), .mm_rv(ir[53]), .mm_rd(ir[85:54]), .ar_inv(ir[86]), .ar_rdy(ir[87]), .ar_rv(ir[88]),
    .ar_q(ir[120:89]),
    .h_q(od[15:0]), .h_irq(od[16]), .mm_v(od[17]), .mm_we(od[18]), .mm_a(od[42:19]), .mm_n(od[46:43]), .mm_wv(od[47]), .mm_wd(od[79:48]),
    .mm_rrdy(od[80]), .ar_v(od[81]), .ar_we(od[82]), .ar_a(od[105:83]), .ar_d(od[121:106]));
endmodule
