// crl_su_m18: one DSP block of crl_su as two 18x18: p0 = a0 b0 , p1 = a1 b1, signed or unsigned (AU , BU) operands of up
// to 18 bits, registered w/ their enables (l0 : a0 b0 , l1 : a1 b1), and registered products: 2 clocks. ce holds all of it.
(* multstyle = "dsp" *)
module crl_su_m18 #(
  parameter int AW = 16,
  parameter int BW = 16,
  parameter bit A0U = 1'b0,
  parameter bit B0U = 1'b0,
  parameter bit A1U = 1'b0,
  parameter bit B1U = 1'b0
) (
  input  logic                    clk,
  input  logic                    ce,
  input  logic                    la0, lb0, la1, lb1,
  input  logic        [AW-1:0]    a0, a1,
  input  logic        [BW-1:0]    b0, b1,
  output logic signed [AW+BW-1:0] p0, p1
);
  logic signed [AW:0] a0r, a1r;
  logic signed [BW:0] b0r, b1r;
  always_ff @(posedge clk)
    if (ce) begin
      if (la0) a0r <= {!A0U && a0[AW-1], a0};
      if (lb0) b0r <= {!B0U && b0[BW-1], b0};
      if (la1) a1r <= {!A1U && a1[AW-1], a1};
      if (lb1) b1r <= {!B1U && b1[BW-1], b1};
      p0 <= (AW+BW)'(a0r * b0r);
      p1 <= (AW+BW)'(a1r * b1r);
    end
endmodule
