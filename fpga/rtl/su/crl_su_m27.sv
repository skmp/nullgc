// crl_su_m27: one 27x27 DSP block of crl_su: a (signed, or unsigned w/ AU) times b (signed), registered operands w/ their
// enables and a registered product: 2 clocks. ce holds all of it.
(* multstyle = "dsp" *)
module crl_su_m27 #(
  parameter int AW = 27,
  parameter bit AU = 1'b0,
  parameter int BW = 27,
  parameter int PW = AW + BW
) (
  input  logic                 clk,
  input  logic                 ce,
  input  logic                 la,
  input  logic                 lb,
  input  logic        [AW-1:0] a,
  input  logic signed [BW-1:0] b,
  output logic signed [PW-1:0] p
);
  // (a 28th bit , w/ a signed a , would take 3 blocks)
  logic signed [AW-1+int'(AU):0] ar;
  logic signed [BW-1:0] br;
  always_ff @(posedge clk)
    if (ce) begin
      if (la) ar <= (AW+int'(AU))'({1'b0, a});
      if (lb) br <= b;
      p <= PW'(ar * br);
    end
endmodule
