// crl_tsp_att_div: the DSP products of one divide lane of tsp_att (mdl_pl.cpp mdl_rcp21 and mul_sr): q g (21x13, the
// newton residual), d g (13 signed x 13, the correction) and s r, t r (27 signed x 21, one pass of mul_sr each).
// Outputs registered: latency 1, the inputs come from the lane's registers. The 8x7 of the guess is logic
// (crl_tsp_att_dl), so a lane is 3 27x27 + an 18x18.
(* multstyle = "dsp" *)
module crl_tsp_att_div (
  input  logic               clk,
  input  logic [20:0]        qa,
  input  logic [12:0]        qb,
  output logic [33:0]        qp,
  input  logic signed [12:0] da,
  input  logic [12:0]        db,
  output logic signed [26:0] dp,
  input  logic signed [26:0] sa,
  input  logic [20:0]        sb,
  output logic signed [47:0] sp,
  input  logic signed [26:0] ta,
  input  logic [20:0]        tb,
  output logic signed [47:0] tp
);
  always_ff @(posedge clk) begin
    qp <= qa * qb;
    dp <= da * $signed({1'b0, db});
    sp <= 48'(sa * $signed({1'b0, sb}));
    tp <= 48'(ta * $signed({1'b0, tb}));
  end
endmodule
