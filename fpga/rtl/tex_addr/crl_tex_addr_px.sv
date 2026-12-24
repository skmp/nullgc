// crl_tex_addr_px: one pipe's pixel of a texture request -> its taps (mdl_tex.cpp texel() up to the fetches, bit
// exact), 5 stages under a common enable (en); the word's fields come from crl_tex_addr at each stage.
//   A: the level-0 coordinate (s17.6: st >> 1) at the word's level: lin_pos, or lin_next for trilinear's second
//      level w/ the mirror halving, as one subtract: (h - 32), (h - 64) >> 1, (h - 63) >> 1; nearest h >> 6 or 7.
//      The caller shifts (s, t come as st >> 1 >> l0 = h: its low 18 bits, and whether the bits above are 0 or < 0;
//      the subtract is on the low 18 bits, the rest only decides the sign and > 1023)
//   B: the wrap of the first and second texel (mdl_tex_wrap / wrap1, 11 bits, clamp's + 1 before the saturation)
//   C: the block row times the blocks a row (one 8 x 9 product a pixel, in logic)
//   D: the second row's product (the first's, +- the blocks a row, or 0: the second texel is the first's
//      neighbour or 0), the block index of the 4 taps
//   E: mdl_tex_addr's lines
// After polly2-rtl polly2-core/rtl/tsp/tex/tex_addr_pp.sv (the address in pipelined pieces: product, then adds).
(* multstyle = "logic" *)
module crl_tex_addr_px
  import crl_tex_addr_pkg::*;
(
  input  logic        clk,
  input  logic        en,
  // A: the word entering
  input  logic [19:0] s,      // st >> 1 >> l0 = h: {h < 0, h >> 18 == 0, h[17:0]}
  input  logic [19:0] t,
  input  logic        pv,
  input  logic [1:0]  px,
  input  logic        k,
  input  logic        lin,
  input  logic [1:0]  ws,
  input  logic [1:0]  wt,
  input  logic [10:0] n0w,    // level 0's w, h (lin_next's mirror test)
  input  logic [10:0] n0h,
  // B: the word in stage A
  input  logic [9:0]  b_wm1,  // the word's level: w - 1, w, h - 1, h
  input  logic [10:0] b_w,
  input  logic [9:0]  b_hm1,
  input  logic [10:0] b_h,
  input  logic [1:0]  b_ws,
  input  logic [1:0]  b_wt,
  // C: the word in stage B
  input  logic        c_wl3,
  input  logic        c_hl3,
  input  logic [8:0]  c_p,
  // D: the word in stage C
  input  logic [8:0]  d_p,
  // E: the word in stage D
  input  logic [20:0] e_a,    // the first line's base (tmem: 15 bits), the second's (tmem: b; ram: a + 1)
  input  logic [20:0] e_a2,
  input  logic        e_tm,
  input  logic        e_two,
  // the word in stage E
  input  logic        o_wl3,
  output tpp_t        o
);
  // ------------------------------------------------------------------------------------------------ A
  // the texel index (< 0; > 1023; 11 low bits) and the weight: v = h - sub, u = v or v >> 1. h = H 2^18 + h[17:0],
  // v = H 2^18 + L (L = h[17:0] - sub, -64 .. 2^18 - 1): H < 0 is v < 0, H > 0 is v > 2^17 - 64, H 0 is v = L
  function automatic logic [18:0] pos(input logic [19:0] h, input logic fk, input logic fln,
                                      input logic [1:0] mode, input logic [10:0] n0);
    logic [18:0] l;
    logic [16:0] u;
    logic        neg, big;
    logic [6:0]  sub;
    sub = !fln ? 7'd0 : !fk ? 7'd32 : mode == 2'd2 && (h[16:6] & n0) != 11'd0 ? 7'd63 : 7'd64;
    l   = {1'b0, h[17:0]} - 19'(sub);
    u   = fk ? l[17:1] : l[16:0];
    neg = h[19] || (h[18] && l[18]);
    big = !neg && (!h[18] || l[17] || (!fk && l[16]));
    return {neg, big, u[16:6], fln ? u[5:0] : 6'd0};
  endfunction

  logic [18:0] q_s, q_t;
  logic        pv_a, pv_b, pv_c, pv_d, pv_e;
  logic [1:0]  px_a, px_b, px_c, px_d, px_e;

  // ------------------------------------------------------------------------------------------------ B
  // the first (a) and second (b) texel of a pair, size n, m = n - 1, each mode's a and b side by side (their
  // increments next to the compares), then the mode's. repeat: a = i & m, b = a + 1 or 0 at m; mirror: a = (i or
  // ~i when i & n) & m, b = a - 1 down to 0 when flipped, else a + 1 up to m; clamp: a = min(i, m), b = min(i + 1,
  // m), both 0 below 0 (i + 1 > m is i >= m: the + 1 before the saturation)
  function automatic logic [19:0] wrp(input logic [18:0] q, input logic [9:0] m, input logic [10:0] n,
                                      input logic [1:0] mode);
    logic        neg, ge, fl;
    logic [10:0] lo;
    logic [9:0]  ar, br, am, bm, ac, bc, lo1, ar1, am1, amd;
    neg = q[18];
    lo  = q[16:6];
    ge  = q[17] || lo >= {1'b0, m};
    fl  = (lo & n) != 11'd0;
    lo1 = lo[9:0] + 10'd1;
    ar  = lo[9:0] & m;
    ar1 = ar + 10'd1;
    am  = (fl ? ~lo[9:0] : lo[9:0]) & m;
    am1 = am + 10'd1;
    amd = am - 10'd1;
    br  = ar == m ? 10'd0 : ar1;
    bm  = fl ? (am != 10'd0 ? amd : 10'd0) : am == m ? am : am1;
    ac  = neg ? 10'd0 : ge ? m : lo[9:0];
    bc  = neg ? 10'd0 : ge ? m : lo1;
    return mode == 2'd1 ? {ar, br} : mode == 2'd2 ? {am, bm} : {ac, bc};
  endfunction

  logic [9:0] x0, x1, y0, y1;
  logic [5:0] fu_b, fv_b, fu_c, fv_c, fu_d, fv_d, fu_e, fv_e;

  // ------------------------------------------------------------------------------------------------ C
  logic [7:0]  ry0, ry1;
  logic [16:0] pr;
  logic [7:0]  x0b, x1b;
  logic [2:0]  bx0, bx1, by0, by1, bx0_d, bx1_d, by0_d, by1_d, bx0_e, bx1_e, by0_e, by1_e;
  logic        z, up, eq;
  assign ry0 = c_hl3 ? 8'(y0 >> 3) : 8'(y0 >> 2);
  assign ry1 = c_hl3 ? 8'(y1 >> 3) : 8'(y1 >> 2);

  // ------------------------------------------------------------------------------------------------ D
  logic [16:0] pr1;
  logic [15:0] c_bk [4], bk [4];
  logic [20:0] la [4], la2 [4];
  always_comb begin
    pr1   = z ? 17'd0 : eq ? pr : pr + (up ? 17'(d_p) : ~(17'(d_p))) + 17'(!up);
    c_bk[0] = 16'(pr + 17'(x0b));
    c_bk[1] = 16'(pr + 17'(x1b));
    c_bk[2] = 16'(pr1 + 17'(x0b));
    c_bk[3] = 16'(pr1 + 17'(x1b));
  end

  always_ff @(posedge clk)
    if (en) begin
      // A
      q_s  <= pos(s, k, lin, ws, n0w);
      q_t  <= pos(t, k, lin, wt, n0h);
      pv_a <= pv;
      px_a <= px;
      // B
      {x0, x1} <= wrp(q_s, b_wm1, b_w, b_ws);
      {y0, y1} <= wrp(q_t, b_hm1, b_h, b_wt);
      fu_b     <= q_s[5:0];
      fv_b     <= q_t[5:0];
      pv_b     <= pv_a;
      px_b     <= px_a;
      // C
      pr   <= ry0 * c_p;
      x0b  <= c_wl3 ? 8'(x0 >> 3) : 8'(x0 >> 2);
      x1b  <= c_wl3 ? 8'(x1 >> 3) : 8'(x1 >> 2);
      bx0  <= c_wl3 ? x0[2:0] : {1'b0, x0[1:0]};
      bx1  <= c_wl3 ? x1[2:0] : {1'b0, x1[1:0]};
      by0  <= c_hl3 ? y0[2:0] : {1'b0, y0[1:0]};
      by1  <= c_hl3 ? y1[2:0] : {1'b0, y1[1:0]};
      z    <= y1 == 10'd0;
      up   <= ry1 > ry0;
      eq   <= ry1 == ry0;
      fu_c <= fu_b;
      fv_c <= fv_b;
      pv_c <= pv_b;
      px_c <= px_b;
      // D
      bk   <= c_bk;
      {bx0_d, bx1_d, by0_d, by1_d} <= {bx0, bx1, by0, by1};
      fu_d <= fu_c;
      fv_d <= fv_c;
      pv_d <= pv_c;
      px_d <= px_c;
      // E
      for (int i = 0; i < 4; i++) begin
        logic [20:0] o1, o2, sb;
        sb     = 21'(bk[i]) << (e_two && !e_tm);
        o1     = e_a + sb;
        o2     = e_a2 + sb;
        la[i]  <= {e_tm ? 6'd0 : o1[20:15], o1[14:0]};
        la2[i] <= {e_tm ? 6'd0 : o2[20:15], o2[14:0]};
      end
      {bx0_e, bx1_e, by0_e, by1_e} <= {bx0_d, bx1_d, by0_d, by1_d};
      fu_e <= fu_d;
      fv_e <= fv_d;
      pv_e <= pv_d;
      px_e <= px_d;
    end

  // the taps: (x0 y0) (x1 y0) (x0 y1) (x1 y1); n = by << wl | bx
  always_comb begin
    logic [2:0] bxs [4], bys [4];
    bxs  = '{bx0_e, bx1_e, bx0_e, bx1_e};
    bys  = '{by0_e, by0_e, by1_e, by1_e};
    o.pv = pv_e;
    o.px = px_e;
    o.fu = fu_e;
    o.fv = fv_e;
    for (int i = 0; i < 4; i++) begin
      o.t[i].la  = la[i];
      o.t[i].la2 = la2[i];
      o.t[i].bx  = bxs[i];
      o.t[i].by  = bys[i];
      o.t[i].n   = o_wl3 ? {bys[i], bxs[i]} : {1'b0, bys[i], bxs[i][1:0]};
    end
  end
endmodule
