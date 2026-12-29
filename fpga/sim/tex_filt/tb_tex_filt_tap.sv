// tb_tex_filt_tap: the decode of one tap alone (a bench top, not synthesized): crl_tex_filt_dec of the group (and of
// RGBA8's GB group, as crl_tex_filt keeps the AR word's halfwords), the palette index out, the entry in, then
// crl_tex_filt_dec2, combinational. The bench (tex_filt_tap_tb.cpp) compares every tap w/ mdl_tex_dec.
module tb_tex_filt_tap
  import crl_tex_filt_pkg::*;
(
  input  logic [3:0]  fmt,
  input  logic        tm,
  input  logic        rv,
  input  logic [1:0]  tf,
  input  logic        ok,
  input  logic [63:0] g,
  input  logic [63:0] g2,
  input  logic [5:0]  n,
  input  logic [15:0] e,
  output logic [7:0]  ix,
  output logic [31:0] o
);
  logic [15:0] v, v2, w, w2;
  logic [1:0]  cix, cix2;
  logic        cg, cg2;
  logic [7:0]  ix2;
  logic [3:0]  bs;
  logic [26:0] cs, cs2;

  assign bs = bsel(fmt, tm, rv, n);
  crl_tex_filt_dec u_a (.fmt, .tm, .rv, .g, .n, .bs_i(bs[2:0]), .bs_h(bs[3]), .c4(fmt == TF_CI4), .ix, .v, .v2,
    .cix, .cg, .cs);
  crl_tex_filt_dec u_b (.fmt, .tm, .rv, .g(g2), .n, .bs_i(bs[2:0]), .bs_h(bs[3]), .c4(1'b0), .ix(ix2), .v(w), .v2(w2),
    .cix(cix2), .cg(cg2), .cs(cs2));
  crl_tex_filt_dec2 u_c (.fmt, .tf, .ok, .v(fmt == TF_RGBA8 ? w : v), .v2, .ar(v), .cix, .cg, .cs, .e,
    .p({n[0], n[3]}), .o);
endmodule
