// crl_dsp_sh: the 40 bit shifter: left, or right w/ zeros or the sign, by 0..63. A right shift w/ the bits turned around
// for left.
module crl_dsp_sh (
  input  logic [39:0] v,
  input  logic        r,
  input  logic        ar,
  input  logic [5:0]  n,
  output logic [39:0] q
);
  logic        f;
  logic [39:0] i, a, b, c;
  assign f = r && ar && v[39];
  always_comb begin
    for (int k = 0; k < 40; k++) i[k] = r ? v[k] : v[39-k];
    a = 40'({{3{f}}, i} >> n[1:0]);
    b = 40'({{12{f}}, a} >> {n[3:2], 2'b00});
    unique case (n[5:4])
      2'd0: c = b;
      2'd1: c = {{16{f}}, b[39:16]};
      2'd2: c = {{32{f}}, b[39:32]};
      2'd3: c = {40{f}};
    endcase
    for (int k = 0; k < 40; k++) q[k] = r ? c[k] : c[39-k];
  end
endmodule
