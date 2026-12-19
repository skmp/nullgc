// crl_tex_addr_ind: the indirect offset of one texcoord component of one pixel, mdl_tev.cpp ind_px's d and b (bit
// exact): the 3 offsets from the indirect texel (9 bits signed: >> by the format, the bias bits add 1 or -128), the
// matrix row (3 products 11 x 9 signed, sum cut to 21 bits) or a dynamic matrix (the coordinate s8.2 x one offset,
// which fits the 19 bits the model cuts it to), scaled by 2^(e - 20) (floor), low 25 bits; plus b, the coordinate
// after the IND_CMD wrap (16 - w bits, or 0), plus the previous stage's coordinate (pv, 0 unless IND_CMD adds it):
// the new coordinate, cut to 25 bits. Also an indirect fetch's coordinate (tc >> IND_SCALE, through the same
// shifter). One component a clock, 4 clocks; en stops it.
// Products in logic (docs/fpga/RTL.md 3.6).
(* multstyle = "logic" *)
module crl_tex_addr_ind (
  input  logic               clk,
  input  logic               rst,
  input  logic               en,
  input  logic               i_v,
  input  logic [2:0]         i_tag,
  input  logic signed [24:0] tc,
  input  logic [23:0]        it,     // the indirect texel: a, b, g (it[3], it[2], it[1])
  input  logic [32:0]        mrow,   // matrix row: 3 x 11 signed
  input  logic [4:0]         ie,     // its exponent
  input  logic [20:0]        ic,     // IND_CMD
  input  logic               r,      // t
  input  logic               ind,    // an indirect fetch's coordinate: b = tc >> sc, d = 0
  input  logic [3:0]         sc,
  input  logic [24:0]        pv,     // the previous stage's coordinate, or 0
  output logic               o_v,
  output logic [2:0]         o_tag,
  output logic [24:0]        o_s
);
  logic [1:0] fmt, mid, kind;
  logic [2:0] wr;
  assign fmt  = ic[3:2];
  assign mid  = ic[10:9];
  assign kind = ic[12:11];
  assign wr   = r ? ic[18:16] : ic[15:13];

  // X1: offsets, the matrix entries, b
  logic signed [8:0]  o [3];
  logic signed [10:0] m [3];
  logic [24:0]        b;
  always_comb begin
    for (int j = 0; j < 3; j++) begin
      logic [7:0] raw, sh;
      raw  = it[23 - 8 * j -: 8];
      sh   = fmt == 2'd0 ? raw : fmt == 2'd1 ? raw >> 3 : fmt == 2'd2 ? raw >> 4 : raw >> 5;
      o[j] = 9'(sh) + (!ic[4 + j] ? 9'd0 : fmt != 2'd0 ? 9'd1 : 9'h180);
      m[j] = kind == 2'd0 ? mrow[11 * j +: 11] : 2'(j + 1) == kind ? tc[15:5] : 11'd0;
    end
    b = wr == 3'd0 ? tc : wr > 3'd5 ? 25'd0 : tc & (25'h1FFFFFF >> (9 + wr));
  end

  logic               v1, v2, v3, v4;
  logic [2:0]         t1, t2, t3, t4;
  logic signed [8:0]  o1 [3];
  logic signed [10:0] m1 [3];
  logic signed [19:0] p2 [3];
  logic signed [20:0] s3;
  logic [24:0]        b1, b2, b3, s4;
  logic [4:0]         e1, e2, a3;
  logic               z1, z2, z3, n1, n2, n3;

  // X4: v 2^(e - 20): (v << 11) >>> (31 - e), the low 25 bits, + b; the indirect fetch's (tc << 11) >>> (sc + 11)
  // in the same shifter (e1 holds sc, b1 tc there; a3 the shift, made in X3)
  logic signed [35:0] sx0, sx;
  logic signed [20:0] sm;
  assign sx0 = n3 ? {b3, 11'd0} : {{4{s3[20]}}, s3, 11'd0};
  assign sx  = sx0 >>> a3;
  assign sm  = 21'(p2[0]) + 21'(p2[1]) + 21'(p2[2]);

  always_ff @(posedge clk)
    if (en) begin
      t1 <= i_tag;
      o1 <= o;
      m1 <= m;
      b1 <= ind ? tc : b + pv;
      e1 <= ind ? {1'b0, sc} : ie;
      n1 <= ind;
      z1 <= (mid == 2'd0 || kind == 2'd3) && !ind;
      // X2: the products (a dynamic matrix's one product, s8.2 x an offset of -128 .. 255, always fits the 19 bits
      // ind_px cuts it to)
      t2 <= t1;
      for (int j = 0; j < 3; j++) p2[j] <= m1[j] * o1[j];
      b2 <= b1;
      e2 <= e1;
      n2 <= n1;
      z2 <= z1;
      // X3: the sum (21 bits)
      t3 <= t2;
      s3 <= sm;
      b3 <= b2;
      a3 <= n2 ? e2 + 5'd11 : 5'd31 - e2;
      n3 <= n2;
      z3 <= z2;
      // X4: the scale
      t4 <= t3;
      s4 <= n3 ? sx[24:0] : b3 + (z3 ? 25'd0 : sx[24:0]);
    end
  // the valids are control (RTL.md 3.1): reset whatever en
  always_ff @(posedge clk)
    if (rst) begin
      v1 <= 1'b0;
      v2 <= 1'b0;
      v3 <= 1'b0;
      v4 <= 1'b0;
    end else if (en) begin
      v1 <= i_v;
      v2 <= v1;
      v3 <= v2;
      v4 <= v3;
    end
  assign o_v   = v4;
  assign o_tag = t4;
  assign o_s   = s4;
endmodule
