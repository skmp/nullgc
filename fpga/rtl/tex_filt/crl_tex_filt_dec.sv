// crl_tex_filt_dec: a tap's first decode stage, combinational (mdl_tex_dec in fpga/model/mdl_tex.cpp): the lane
// muxes. In: the 8-byte aligned group of the tap's line (byte j in g [8j +: 8], guest order) and, for RGBA8, the same
// group of the GB line; n, bx, by the texel's place in its block. Out: v, the texel's nibble (I4, CI4), byte (I8,
// IA4, CI8; v [7:0] is also the palette index) or big endian halfword (IA8, RGB565, RGB5A3, RGBA8's AR), v2 RGBA8's
// GB halfword; CMPR: v = c0, v2 = c1 and the 2-bit index of the texel's sub-block. Preloaded (tmem) I4, CI4 and CMPR
// read the group as line_4b reorders it: nibble j of the group is the high nibble of byte j (j < 8), else the low
// one of byte j - 8. after polly2-rtl polly2-core/rtl/tsp/tex/tex_decode.sv (lane muxes off the memory word)
module crl_tex_filt_dec
  import crl_tex_filt_pkg::*;
(
  input  logic [3:0]  fmt,
  input  logic        tm,
  input  logic [63:0] g0,
  input  logic [63:0] g1,
  input  logic [5:0]  n,
  input  logic [2:0]  bx,
  input  logic [2:0]  by,
  output logic [15:0] v,
  output logic [15:0] v2,
  output logic [1:0]  cix,
  output logic        cg,    // CMPR: c0 > c1
  output logic [26:0] cs     // CMPR: a + b of each channel (9 bits)
);
  logic [7:0] b [8];
  logic [7:0] s [8];
  logic [7:0] row, bs;
  logic [31:0] q0, q1;
  logic [2:0] bi;
  logic       f4;

  always_comb begin
    for (int j = 0; j < 8; j++) b[j] = g0[8*j +: 8];
    // line_4b's cmpr bytes: t [k] = nibble 2k << 4 | nibble 2k + 1
    for (int k = 0; k < 8; k++)
      s[k] = !tm ? b[k] : k < 4 ? {b[2*k][7:4], b[2*k+1][7:4]} : {b[2*k-8][3:0], b[2*k-7][3:0]};
    row = s[{1'b1, by[1:0]}];
    case (bx[1:0])
      2'd0:    cix = row[7:6];
      2'd1:    cix = row[5:4];
      2'd2:    cix = row[3:2];
      default: cix = row[1:0];
    endcase
    // one byte mux: the 8-bit formats' byte n & 7 ; the 4-bit formats' nibble: (byte (n >> 1) & 7, high when n is
    // even), preloaded (byte n & 7, high when n < 8)
    f4 = fmt == TF_I4 || fmt == TF_CI4;
    bi = f4 && !tm ? n[3:1] : n[2:0];
    bs = b[bi];
    case (fmt)
      TF_I4, TF_CI4: v = {12'd0, (tm ? !n[3] : !n[0]) ? bs[7:4] : bs[3:0]};
      TF_I8, TF_IA4, TF_CI8: v = {8'd0, bs};
      TF_CMPR: v = {s[0], s[1]};
      default: v = {b[{n[1:0], 1'b0}], b[{n[1:0], 1'b1}]};
    endcase
    v2 = fmt == TF_CMPR ? {s[2], s[3]} : {g1[16*n[1:0] +: 8], g1[16*n[1:0]+8 +: 8]};
    // the start of CMPR's arithmetic (crl_tex_filt_dec2 has the rest)
    cg = {s[0], s[1]} > {s[2], s[3]};
    q0 = c565({s[0], s[1]});
    q1 = c565({s[2], s[3]});
    for (int c = 0; c < 3; c++) cs[9*c +: 9] = {1'b0, q0[8*c +: 8]} + {1'b0, q1[8*c +: 8]};
  end
endmodule
