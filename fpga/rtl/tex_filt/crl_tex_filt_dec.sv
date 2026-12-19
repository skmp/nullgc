// crl_tex_filt_dec: a tap's first decode stage, combinational (mdl_tex_dec in fpga/model/mdl_tex.cpp): the lane
// muxes. In: the 8-byte aligned group of the tap's line as tex_l1 returns it (byte j in g [8j +: 8]; rv: a guest RAM
// group read with GUEST_FWD 0, its bytes in reverse, COMMANDS.md 3.3: byte j is guest byte 7 - j) and n, the texel's
// index in its block (bx = n & (w - 1), by = n >> log2 w; CMPR bx n[1:0], by n[4:3]). Out: v, the texel's nibble
// (I4, CI4), byte (I8, IA4, CI8; v [7:0] is also the palette index) or big endian halfword (IA8, RGB565, RGB5A3,
// RGBA8's AR of the first group, GB of the second); CMPR: v = c0, v2 = c1 and the 2-bit index of the texel's
// sub-block. Preloaded (tmem, never reversed) I4, CI4 and CMPR read the group as line_4b reorders it: nibble j of
// the group is the high nibble of byte j (j < 8), else the low one of byte j - 8. The reversal is an xor on the byte
// selects (and a mux on CMPR's colour bytes). after polly2-rtl polly2-core/rtl/tsp/tex/tex_decode.sv (lane muxes
// off the memory word)
module crl_tex_filt_dec
  import crl_tex_filt_pkg::*;
(
  input  logic [3:0]  fmt,
  input  logic        tm,
  input  logic        rv,
  input  logic [63:0] g,
  input  logic [5:0]  n,
  output logic [15:0] v,
  output logic [15:0] v2,
  output logic [1:0]  cix,
  output logic        cg,    // CMPR: c0 > c1
  output logic [26:0] cs     // CMPR: a + b of each channel (9 bits)
);
  logic [7:0]  c [4];
  logic [7:0]  row, bs;
  logic [31:0] q0, q1;
  logic [2:0]  r3, bi;
  logic        f4;

  function automatic logic [7:0] gb(input logic [63:0] w, input logic [2:0] i);
    return w[8*i +: 8];
  endfunction
  function automatic logic [15:0] gh(input logic [63:0] w, input logic [1:0] i);
    return w[16*i +: 16];
  endfunction

  always_comb begin
    r3 = {3{rv}};
    // CMPR: the colour bytes (line_4b's t [k] = nibble 2k << 4 | nibble 2k + 1) and the index row
    for (int k = 0; k < 4; k++) c[k] = tm ? {g[16*k+4 +: 4], g[16*k+12 +: 4]} : gb(g, 3'(k) ^ r3);
    row = tm ? {g[16*n[4:3] +: 4], g[16*n[4:3]+8 +: 4]} : gb(g, {1'b1, n[4:3]} ^ r3);
    case (n[1:0])
      2'd0:    cix = row[7:6];
      2'd1:    cix = row[5:4];
      2'd2:    cix = row[3:2];
      default: cix = row[1:0];
    endcase
    // one byte mux: the 8-bit formats' byte n & 7 ; the 4-bit formats' nibble: (byte (n >> 1) & 7, high when n is
    // even), preloaded (byte n & 7, high when n < 8)
    f4 = fmt == TF_I4 || fmt == TF_CI4;
    bi = f4 && !tm ? n[3:1] : n[2:0];
    bs = gb(g, bi ^ r3);
    case (fmt)
      TF_I4, TF_CI4: v = {12'd0, (tm ? !n[3] : !n[0]) ? bs[7:4] : bs[3:0]};
      TF_I8, TF_IA4, TF_CI8: v = {8'd0, bs};
      TF_CMPR: v = {c[0], c[1]};
      // halfword n, reversed: halfword 3 - n w/ its bytes swapped
      default: begin
        v = gh(g, n[1:0] ^ r3[1:0]);
        v = rv ? v : {v[7:0], v[15:8]};
      end
    endcase
    v2 = {c[2], c[3]};
    // the start of CMPR's arithmetic (crl_tex_filt_dec2 has the rest)
    cg = {c[0], c[1]} > {c[2], c[3]};
    q0 = c565({c[0], c[1]});
    q1 = c565({c[2], c[3]});
    for (int k = 0; k < 3; k++) cs[9*k +: 9] = {1'b0, q0[8*k +: 8]} + {1'b0, q1[8*k +: 8]};
  end
endmodule
