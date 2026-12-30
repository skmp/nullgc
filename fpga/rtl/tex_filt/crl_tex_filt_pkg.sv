// crl_tex_filt_pkg: tex_filt's formats and texel expansions, as fpga/model/mdl_tex.cpp (x4, x5, x6, x3, c565,
// c5a3). Colours are {a, b, g, r}, r in the low byte.
package crl_tex_filt_pkg;
  localparam logic [3:0] TF_I4 = 4'd0, TF_I8 = 4'd1, TF_IA4 = 4'd2, TF_IA8 = 4'd3, TF_RGB565 = 4'd4,
    TF_RGB5A3 = 4'd5, TF_RGBA8 = 4'd6, TF_CI4 = 4'd8, TF_CI8 = 4'd9, TF_CMPR = 4'd14;

  // how the second decode stage expands a tap's 16-bit value (a palette entry's by the TLUT format): 0 (bad
  // format, CI14X2, a level outside ram), I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CMPR
  localparam logic [3:0] E_ZERO = 4'd0, E_I4 = 4'd1, E_I8 = 4'd2, E_IA4 = 4'd3, E_IA8 = 4'd4, E_565 = 4'd5,
    E_5A3 = 4'd6, E_RGBA8 = 4'd7, E_CMPR = 4'd8;

  function automatic logic [7:0] x4(input logic [3:0] v);
    return {v, v};
  endfunction
  function automatic logic [7:0] x5(input logic [4:0] v);
    return {v, v[4:2]};
  endfunction
  function automatic logic [7:0] x6(input logic [5:0] v);
    return {v, v[5:4]};
  endfunction
  function automatic logic [7:0] x3(input logic [2:0] v);
    return {v, v, v[2:1]};
  endfunction
  function automatic logic [31:0] c565(input logic [15:0] v);
    return {8'hFF, x5(v[4:0]), x6(v[10:5]), x5(v[15:11])};
  endfunction
  function automatic logic [31:0] c5a3(input logic [15:0] v);
    if (v[15]) return {8'hFF, x5(v[4:0]), x5(v[9:5]), x5(v[14:10])};
    return {x3(v[14:12]), x4(v[3:0]), x4(v[7:4]), x4(v[11:8])};
  endfunction

  // a tap's byte of its group and the nibble's half, {high half, byte}: the 8-bit formats' byte n & 7 ; the 4-bit
  // formats' nibble: (byte (n >> 1) & 7, high when n is even), preloaded (tm: byte n & 7, high when n < 8). rv: the
  // group's bytes are reversed (an xor on the select)
  function automatic logic [3:0] bsel(input logic [3:0] fmt, input logic tm, input logic rv, input logic [5:0] n);
    return {tm ? !n[3] : !n[0], ((fmt == TF_I4 || fmt == TF_CI4) && !tm ? n[3:1] : n[2:0]) ^ {3{rv}}};
  endfunction

  // the lerp products in logic, d (b - a, 9 bits signed) x f, radix 4 w/o booth (rows of 0, d, 2d, 3d, 3d = d3 from
  // the stage before: 20% fewer cells than yosys' booth here, an adder less deep): bits 13-6 of d x f (6 bits), bits
  // 12-5 of d x f (5 bits)
  function automatic logic signed [10:0] x3d(input logic signed [8:0] d);
    return 11'(d) + 11'($signed({d, 1'b0}));
  endfunction
  function automatic logic [13:0] prow(input logic [1:0] f, input logic [13:0] d1, input logic [13:0] d3);
    return f == 2'd0 ? '0 : f == 2'd1 ? d1 : f == 2'd2 ? {d1[12:0], 1'b0} : d3;
  endfunction
  function automatic logic [7:0] lm6(input logic signed [8:0] d, input logic signed [10:0] d3, input logic [5:0] f);
    logic [13:0] d1, e3, r0, r1, r2, pr;
    d1 = 14'(d);
    e3 = 14'(d3);
    r0 = prow(f[1:0], d1, e3);
    r1 = prow(f[3:2], d1, e3);
    r2 = prow(f[5:4], d1, e3);
    pr = r0 + {r1[11:0], 2'd0} + {r2[9:0], 4'd0};
    return pr[13:6];
  endfunction
  function automatic logic [7:0] lm5(input logic signed [8:0] d, input logic signed [10:0] d3, input logic [4:0] f);
    logic [13:0] d1, e3, r0, r1, pr;
    d1 = 14'(d);
    e3 = 14'(d3);
    r0 = prow(f[1:0], d1, e3);
    r1 = prow(f[3:2], d1, e3);
    pr = r0 + {r1[11:0], 2'd0} + (f[4] ? {d1[9:0], 4'd0} : '0);
    return pr[12:5];
  endfunction
endpackage
