// crl_tev_alu: one pixel lane of a TEV stage, the 4 components (r g b from the colour op, a from the alpha op),
// mdl_tev.cpp's comb() and cmp() at the widths of COMMANDS.md 6.9: a b c 8 bits, d 11 signed, d + bias 12, the lerp
// a 256 + (b - a)(c + c[7]) from one 9 x 9 product in logic, the 24 bit comparator. 3 stages (t4 t5 t6 of crl_tev),
// all held by en; res is the stage's result (11 bits signed) in t6, combinational, for the register file write.
//
// One adder a stage and component: t4 the difference , c + c[7] , e = d + bias +- a; t5 the product P = (b - a)(c +
// c[7]) , or (a - b)(c + c[7]) for a sub; t6 u = (e << 8 | rk) + P , the shift and the clamp. scale 0-2: d' 2^sc +
// ((+-l 2^sc + 128) >> 8) = u >> (8 - sc) w/ rk = 128 >> sc (l = a 256 + P , the low 8 bits of e << 8 are 0). scale 3
// (half): d' +- (l >> 8) = u >> 8 w/ rk 0 , or 255 for a sub (the floor of -P / 256 is minus the ceiling of P / 256) ,
// then >> 1. The comparator is the sign and the zero of b - a (a > b , a == b); the compare's d + (hit ? c : 0) is the
// same sum (e = d , c << 8 for P , rk 0 , >> 8). op: BP_TEV_COLOR / ALPHA >> 16: bias 0-1 , sub (the compare's ==) 2 ,
// clamp 3 , scale (the compare's width) 4-5; bias 3 is the compare. k6: t6's controls, decoded in t5 (crl_tev):
// {compare (unused here) , clamp , shift (>> 8 7 6 9) , rk}.
// After polly2-rtl polly2-core/rtl/tsp/color_combiner.sv (the select / delta / product / sum stages).
(* multstyle = "logic" *)
module crl_tev_alu (
  input  logic             clk,
  input  logic             en,
  input  logic [3:0][7:0]  a,
  input  logic [3:0][7:0]  b,
  input  logic [3:0][7:0]  c,
  input  logic [3:0][10:0] d,
  input  logic [5:0]       op4c,
  input  logic [5:0]       op4a,
  input  logic [5:0]       op5c,
  input  logic [5:0]       op5a,
  input  logic [11:0]      k6c,
  input  logic [11:0]      k6a,
  output logic [3:0][10:0] res
);
  // ------------------------------------------------------------------------------------------------ t4
  logic [3:0][8:0]  t5_ba, t5_cp;
  logic [3:0][11:0] t5_e;
  logic [3:0][7:0]  t5_c;
  always_ff @(posedge clk) if (en) begin
    for (int k = 0; k < 4; k++) begin
      logic [5:0]  o;
      logic [11:0] db;
      logic [12:0] e2;
      logic        neg;
      o   = k < 3 ? op4c : op4a;
      // the bias on bits 7 up , none for the compare ; +- a w/ the carry in below bit 0
      db  = {{d[k][10], d[k][10:7]} + (o[1:0] == 2'd1 ? 5'd1 : o[1:0] == 2'd2 ? 5'h1F : 5'd0), d[k][6:0]};
      neg = o[2] && o[1:0] != 2'd3;
      e2  = {db, 1'b1} + ({4'd0, o[1:0] == 2'd3 ? 8'd0 : a[k], 1'b0} ^ {13{neg}});
      begin
        logic [7:0] x, y;
        x = neg ? a[k] : b[k];
        y = neg ? b[k] : a[k];
        t5_ba[k] <= {1'b0, x} - {1'b0, y};
      end
      t5_cp[k] <= {1'b0, c[k]} + {8'd0, c[k][7]};
      t5_e[k]  <= e2[12:1];
      t5_c[k]  <= c[k];
    end
  end

  // ------------------------------------------------------------------------------------------------ t5
  // the comparator: a > b is the sign of b - a (a - b > 0 w/ a sub) , a == b its zero ; r | g << 8 | b << 16 (the alpha
  // compare reads the colour components)
  logic [3:0] gt, eq, hit;
  always_comb begin
    logic g16, e16, g24, e24;
    for (int k = 0; k < 4; k++) begin
      logic [5:0] o;
      o     = k < 3 ? op5c : op5a;
      eq[k] = t5_ba[k] == 9'd0;
      gt[k] = o[2] && o[1:0] != 2'd3 ? !t5_ba[k][8] && !eq[k] : t5_ba[k][8];
    end
    g16 = gt[1] || (eq[1] && gt[0]);
    e16 = eq[1] && eq[0];
    g24 = gt[2] || (eq[2] && g16);
    e24 = eq[2] && e16;
    for (int k = 0; k < 4; k++) begin
      logic [5:0] o;
      logic       g, e;
      o = k < 3 ? op5c : op5a;
      case (o[5:4])
        2'd0: begin g = gt[0]; e = eq[0]; end
        2'd1: begin g = g16; e = e16; end
        2'd2: begin g = g24; e = e24; end
        default: begin g = gt[k]; e = eq[k]; end
      endcase
      hit[k] = o[2] ? e : g;
    end
  end
  logic [3:0][17:0] t6_p;
  logic [3:0][11:0] t6_e;
  always_ff @(posedge clk) if (en) begin
    for (int k = 0; k < 4; k++) begin
      logic [5:0] o;
      o = k < 3 ? op5c : op5a;
      // the compare: e is d , c << 8 in the product's place
      t6_p[k]  <= o[1:0] == 2'd3 ? {2'd0, hit[k] ? t5_c[k] : 8'd0, 8'd0}
                                 : 18'($signed(t5_ba[k]) * $signed({1'b0, t5_cp[k]}));
      t6_e[k]  <= t5_e[k];
    end
  end

  // ------------------------------------------------------------------------------------------------ t6
  always_comb begin
    for (int k = 0; k < 4; k++) begin
      logic [11:0]        o;
      logic signed [20:0] u, v;
      o = k < 3 ? k6c : k6a;
      u = {t6_e[k][11], t6_e[k], o[7:0]} + {{3{t6_p[k][17]}}, t6_p[k]};
      case (o[9:8])
        2'd0: v = u >>> 8;
        2'd1: v = u >>> 7;
        2'd2: v = u >>> 6;
        default: v = u >>> 9;
      endcase
      // clamp: 0-255 , else -1024-1023 (v has at most 14 bits)
      if (o[10]) res[k] = v[20] ? 11'd0 : |v[19:8] ? 11'd255 : {3'd0, v[7:0]};
      else res[k] = v[20] && !(&v[19:10]) ? 11'h400 : !v[20] && |v[19:10] ? 11'h3FF : v[10:0];
    end
  end
endmodule
