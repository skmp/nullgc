// crl_tex_addr_pkg: the types of tex_addr (docs/fpga/RTL.md 4.7, 6.4): a texture map's state (mdl_map without the
// levels), one level of the level table (mdl_lvl in 32-byte line units), the tap word to tex_l1.
package crl_tex_addr_pkg;
  // one level of a map (mdl_lvl): a, b are line addresses (byte >> 5): pa (21 bits) or tmem even / odd (15 bits);
  // w, h - 1; blocks a row; inside ram
  typedef struct packed {
    logic [20:0] a;
    logic [14:0] b;
    logic [9:0]  wm1, hm1;
    logic [8:0]  p;
    logic        ok;
  } lvl_t;

  // a map's state (mdl_map): the mode / image fields, levels, map format ok, keep over efb copies
  typedef struct packed {
    logic [1:0] ws, wt;
    logic       mag;
    logic [2:0] min;
    logic       diag;
    logic [7:0] bias;
    logic [7:0] minlod, maxlod;
    logic [3:0] fmt;
    logic       tm;
    logic [3:0] nlev;
    logic       keep, ok;
  } map_t;

  // one tap: its line (and rgba8's second line), the texel's place in its block
  typedef struct packed {
    logic [20:0] la, la2;
    logic [5:0]  n;
    logic [2:0]  bx, by;
  } tap_t;

  // what every pipe's pixel of a tap word shares: the request (slot, map mi, indirect fetch, last word of it), the
  // word (k: trilinear's second level, lv its level, ok: the map and the level are good), the filter
  typedef struct packed {
    logic [1:0] slot;
    logic [2:0] mi;
    logic       ind, last, k;
    logic [3:0] lv;
    logic       ok, lin;
    logic [4:0] f;
    logic [3:0] fmt;
    logic       tm, two, keep;
  } tpc_t;

  // a pipe's pixel: pv (in the mask: has taps), px its index in the quad, weights, taps (x0 y0) (x1 y0) (x0 y1)
  // (x1 y1); nearest uses tap 0
  typedef struct packed {
    logic       pv;
    logic [1:0] px;
    logic [5:0] fu, fv;
    tap_t [3:0] t;
  } tpp_t;

  // texture formats (mdl_tex.cpp): block width / height log2 3 or 2 (wl, hl), rgba8 two lines
  function automatic logic fmt_wl3(input logic [3:0] f);
    return f == 4'd0 || f == 4'd8 || f == 4'd1 || f == 4'd9 || f == 4'd2 || f == 4'd14;
  endfunction
  function automatic logic fmt_hl3(input logic [3:0] f);
    return f == 4'd0 || f == 4'd8 || f == 4'd14;
  endfunction
  function automatic logic fmt_ok(input logic [3:0] f);
    return f <= 4'd6 || (f >= 4'd8 && f <= 4'd10) || f == 4'd14;
  endfunction
endpackage
