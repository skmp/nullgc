// crl_tex_filt_bil: the bilinear filter of one pixel, 5 stages, no stall (mdl_tex.cpp texel()):
//   lerp (lerp (p0, p1, fu), lerp (p2, p3, fu), fv) a channel, lerp (a, b, f) = a + ((b - a) f >> 6) cut to 8 bits
// (mdl_tex_lerp: a 9 x 6 product in logic, bits 13-6 of it, an 8-bit adder). Nearest: fu = fv = 0 gives p0.
//   B1 row differences (and 3 x)   B2 row products   B3 row sums, column difference (and 3 x)   B4 column product
//   B5 column sum
// tg rides along. after polly2-rtl polly2-core/rtl/tsp/tex/tex_filter.sv (sub, product, add each in a stage of its
// own)
(* multstyle = "logic" *)
module crl_tex_filt_bil
  import crl_tex_filt_pkg::*;
#(
  parameter int TW = 8
) (
  input  logic          clk,
  input  logic          rst,
  input  logic          i_v,
  input  logic [TW-1:0] i_tg,
  input  logic [127:0]  i_p,    // 4 taps of {a, b, g, r}: (x0, y0), (x1, y0), (x0, y1), (x1, y1)
  input  logic [5:0]    i_fu,
  input  logic [5:0]    i_fv,
  output logic          o_v,
  output logic [TW-1:0] o_tg,
  output logic [31:0]   o_c
);
  logic [4:0] v;
  logic [TW-1:0] tg [5];
  logic [5:0] fu1, fv1, fv2, fv3;
  logic [7:0] a1 [2][4], a2 [2][4], r3 [4], r4 [4];
  logic signed [8:0] d1 [2][4], d3 [4];
  logic signed [10:0] e1 [2][4], e3 [4];
  logic [7:0] h2 [2][4], h4 [4];

  always_ff @(posedge clk) begin
    v  <= rst ? '0 : {v[3:0], i_v};
    tg[0] <= i_tg;
    for (int k = 1; k < 5; k++) tg[k] <= tg[k-1];
    // B1
    fu1 <= i_fu;
    fv1 <= i_fv;
    for (int c = 0; c < 4; c++)
      for (int k = 0; k < 2; k++) begin
        logic signed [8:0] d;
        a1[k][c] <= i_p[64*k + 8*c +: 8];
        d = $signed({1'b0, i_p[64*k + 32 + 8*c +: 8]}) - $signed({1'b0, i_p[64*k + 8*c +: 8]});
        d1[k][c] <= d;
        e1[k][c] <= x3d(d);
      end
    // B2
    fv2 <= fv1;
    a2  <= a1;
    for (int c = 0; c < 4; c++)
      for (int k = 0; k < 2; k++) h2[k][c] <= lm6(d1[k][c], e1[k][c], fu1);
    // B3
    fv3 <= fv2;
    for (int c = 0; c < 4; c++) begin
      logic [7:0] t, b;
      logic signed [8:0] d;
      t = a2[0][c] + h2[0][c];
      b = a2[1][c] + h2[1][c];
      d = $signed({1'b0, b}) - $signed({1'b0, t});
      r3[c] <= t;
      d3[c] <= d;
      e3[c] <= x3d(d);
    end
    // B4
    r4 <= r3;
    for (int c = 0; c < 4; c++) h4[c] <= lm6(d3[c], e3[c], fv3);
    // B5
    for (int c = 0; c < 4; c++) o_c[8*c +: 8] <= r4[c] + h4[c];
  end
  assign o_v  = v[4];
  assign o_tg = tg[4];
endmodule
