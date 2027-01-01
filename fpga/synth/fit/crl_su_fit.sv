// crl_su_fit: crl_su w/ a register at every port, for a fit of the unit alone (quartus.sh --su): the paths from and to
// its ports count (o_rdy holds a whole pipeline). Not a working unit: the handshakes are a clock late.
module crl_su_fit #(
  parameter int STRIPS = 0
) (
  input  logic         clk,
  input  logic         rst,
  input  logic [209:0] i,
  input  logic [131:0] m,
  output logic [206:0] o
);
  logic         r;
  logic [209:0] ir;
  logic [131:0] mr;
  logic [206:0] od;
  always_ff @(posedge clk) begin
    r  <= rst;
    ir <= i;
    mr <= m;
    o  <= od;
  end
  crl_su #(.STRIPS(STRIPS)) u_su (.clk, .rst(r),
    .j_p(ir[127:0]), .j_slot(ir[133:128]), .j_nc(ir[135:134]), .j_nt(ir[139:136]), .j_qo(ir[140]), .j_tz(ir[195]), .j_ox(ir[151:141]),
    .j_oy(ir[162:152]), .j_v(ir[163]), .inval(ir[164]), .vbase(ir[192:165]), .rq_rdy(ir[193]), .o_rdy(ir[194]),
    .rv_d(mr[127:0]), .rv_v(mr[128]),
    .j_rdy(od[0]), .rq_v(od[1]), .rq_a(od[29:2]), .rq_n(od[35:30]), .rv_rdy(od[36]), .o_v(od[37]), .o_slot(od[43:38]),
    .o_q(od[49:44]), .o_we(od[51:50]), .o_d(od[179:52]), .o_last(od[180]), .j_new(ir[199]), .j_xy(ir[209:200]), .b_err(od[181]),
    .b_errd(od[206:182]), .idle());
endmodule
