// crl_tsp_att_smul: a plane start product of tsp_att (mdl_pl.cpp pl_start's mulw): a (the plane's slope mod 2^44)
// times b (11 bits signed: 3 i or 3 j, or 3 (i + qx) for a texcoord's quad) mod 2^44, as two DSP products: the low
// 26 bits of a (a 27x27 block, the port stays signed) and its high 18 bits (an 18x18, only the low 18 bits of that
// product count mod 2^44). The caller adds plo + (phi << 26). Outputs registered (ce holds them): latency 1, the
// inputs come from the caller's registers.
(* multstyle = "dsp" *)
module crl_tsp_att_smul (
  input  logic               clk,
  input  logic               ce,
  input  logic [43:0]        a,
  input  logic signed [10:0] b,
  output logic signed [37:0] plo,
  output logic [17:0]        phi
);
  logic [17:0] bx;
  logic [35:0] ph;

  assign bx = {{7{b[10]}}, b};
  assign ph = a[43:26] * bx;

  always_ff @(posedge clk) begin
    if (ce) begin
      plo <= $signed({1'b0, a[25:0]}) * b;
      phi <= ph[17:0];
    end
  end
endmodule
