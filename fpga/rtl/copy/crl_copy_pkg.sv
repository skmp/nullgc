// crl_copy_pkg: the copy unit's static state (docs/fpga/RTL.md 6.11), decoded once from the 14 BP words of a COPY
// (COMMANDS.md 7.3) as mdl_copy / copy_xfb / copy_tex do (fpga/model/mdl_copy.cpp), and the small pure functions the
// unit's parts share.
package crl_copy_pkg;
  typedef struct packed {
    logic        xfb, z, half, ct, cb, inten, st, t0, sn, oxv, stg, gam, g22;
    logic [2:0]  fmt, tf;
    logic [1:0]  fm;
    logic [9:0]  x0, y0;       // the source rect, x0 even (x & ~1)
    logic [10:0] hsz;          // h - 1
    logic [10:0] w, h;         // the rect's grid width, height (texture: <= the grid)
    logic [10:0] gw, gh;       // the source grid
    logic [10:0] cw;           // columns filtered (xfb (w + 1) & ~1, texture w)
    logic [3:0]  ox;           // with oxv: the odd x's column not stored
    logic [6:0]  wp, wn;       // filter weights
    logic [7:0]  wc;
    logic [10:0] ts;           // the last 16 line tile's first row (odd h)
    logic [3:0]  n;            // (h - ts + 1) >> 1
    logic [12:0] sl;           // the stale line (signed)
    logic [8:0]  s;            // y scale step (256: none)
    logic [25:0] dst;
    logic [14:0] stride;
    logic [1:0]  bwl, bhl;     // texture block log2 width, height (output pixels)
    logic        b64;          // 64 byte blocks (RGBA8)
    logic [8:0]  nbx, nby;     // blocks a row, block rows
  } cfg_t;

  // mdl_efb_dec: an EFB word -> r g b a
  function automatic logic [31:0] efb_dec(input logic [2:0] fmt, input logic [23:0] v);
    case (fmt)
      3'd1: return {v[5:0], v[5:4], v[11:6], v[11:10], v[17:12], v[17:16], v[23:18], v[23:22]};
      3'd2: return {8'hff, v[4:0], v[4:2], v[10:5], v[10:9], v[15:11], v[15:13]};
      default: return {8'hff, v[7:0], v[15:8], v[23:16]};
    endcase
  endfunction

  // rgb_yuv: constant products as shifts, 16-bit sums (none wraps), the high bytes. Two levels of three-term sums (an
  // ALM's adder takes three), the subtractions as ones' complements w/ their + 1s in the constant: y 4224, u 32896 + 7,
  // v 32896 + 4 (left to right the 9 terms are 5 carry chains, 7 ns of cells)
  function automatic logic [23:0] rgb_yuv(input logic [23:0] c);
    logic [15:0] r, g, b, y, u, v, y0, y1, y2, u0, u1, u2, v0, v1, v2;
    r = 16'(c[7:0]);
    g = 16'(c[15:8]);
    b = 16'(c[23:16]);
    y0 = (r << 6) + (r << 1) + (g << 7);
    y1 = g + (b << 4) + (b << 3);
    y2 = b + 16'd4224;
    u0 = (b << 7) + ~(b << 4) + ~(r << 5);
    u1 = ~(r << 2) + ~(r << 1) + ~(g << 6);
    u2 = ~(g << 3) + ~(g << 1) + 16'd32903;
    v0 = (r << 7) + ~(r << 4) + ~(g << 7);
    v1 = (g << 5) + (g << 1) + ~(b << 4);
    v2 = ~(b << 1) + 16'd32900;
    y = y0 + y1 + y2;
    u = u0 + u1 + u2;
    v = v0 + v1 + v2;
    return {v[15:8], u[15:8], y[15:8]};
  endfunction

  // mdl_ztest
  function automatic logic ztest(input logic [2:0] f, input logic [23:0] z, input logic [23:0] o);
    case (f)
      3'd0: return 1'b0;
      3'd1: return z < o;
      3'd2: return z == o;
      3'd3: return z <= o;
      3'd4: return z > o;
      3'd5: return z != o;
      3'd6: return z >= o;
      default: return 1'b1;
    endcase
  endfunction
endpackage
