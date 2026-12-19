// crl_tsp_att_div: the DSP products of one divide lane of tsp_att (mdl_pl.cpp mdl_rcp21 and mul_sr): q g (21x13, the
// newton residual), d g (13 signed x 13, the correction) and s r, t r (46 signed x 21) each as two products, the low 26
// bits (unsigned, the port stays signed) and the high 20: mul_sr's two passes side by side, so a lane takes a pixel a
// clock whatever its s and t. Outputs registered: latency 1, the inputs come from the lane's registers. The 8x7 of the
// guess is logic (crl_tsp_att_dl), so a lane is 5 27x27 + an 18x18.
(* multstyle = "dsp" *)
module crl_tsp_att_div (
  input  logic               clk,
  input  logic [20:0]        qa,
  input  logic [12:0]        qb,
  output logic [33:0]        qp,
  input  logic signed [12:0] da,
  input  logic [12:0]        db,
  output logic signed [26:0] dp,
  input  logic [45:0]        sa,
  input  logic [45:0]        ta,
  input  logic [20:0]        rb,
  output logic [46:0]        slo,
  output logic signed [40:0] shi,
  output logic [46:0]        tlo,
  output logic signed [40:0] thi
);
  always_ff @(posedge clk) begin
    qp  <= qa * qb;
    dp  <= da * $signed({1'b0, db});
    slo <= 47'($signed({1'b0, sa[25:0]}) * $signed({1'b0, rb}));
    shi <= 41'($signed(sa[45:26]) * $signed({1'b0, rb}));
    tlo <= 47'($signed({1'b0, ta[25:0]}) * $signed({1'b0, rb}));
    thi <= 41'($signed(ta[45:26]) * $signed({1'b0, rb}));
  end
endmodule
