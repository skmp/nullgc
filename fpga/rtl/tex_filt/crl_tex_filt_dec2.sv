// crl_tex_filt_dec2: a tap's second decode stage, combinational (mdl_tex_dec's expansions, CMPR and ctlut): u, the
// tap's value or its palette entry e (TLUT format 3: the entry's nibble (CI4) or byte (CI8) by the texel's parity
// p = {x & 1, y & 1}), expanded by ek (one expander for the texel and palette formats). CMPR: c0 = v, c1 = v2,
// (5a + 3b) >> 3, (3a + 5b) >> 3 when c0 > c1 (cg), else (a + b) / 2 and alpha 0 at index 3; cs the sums a + b
module crl_tex_filt_dec2
  import crl_tex_filt_pkg::*;
(
  input  logic [3:0]  ek,
  input  logic        ci,     // palette: u from e
  input  logic        t3,     // TLUT format 3
  input  logic        ci8,
  input  logic [15:0] v,
  input  logic [15:0] v2,
  input  logic [1:0]  cix,
  input  logic        cg,
  input  logic [26:0] cs,
  input  logic [15:0] e,
  input  logic [1:0]  p,
  output logic [31:0] o
);
  logic [15:0] u;
  logic [31:0] p0, p1, cm;

  always_comb begin
    u = !ci ? v : !t3 ? e : ci8 ? {8'd0, p[1] ? e[7:0] : e[15:8]} : {12'd0, p[1] ? (p[0] ? e[3:0] : e[7:4]) : (p[0] ? e[11:8] : e[15:12])};
    // cmpr: w the colour weighted 5 / 8 ; 5w + 3 (the other) = 3s + 2w = s + 2 (s + w)
    p0 = c565(v);
    p1 = c565(v2);
    cm = {cg || cix == 2'd2 ? 8'hFF : 8'h00, 24'd0};
    for (int c = 0; c < 3; c++) begin
      logic [8:0]  sm;
      logic [9:0]  sw;
      logic [10:0] r;
      sm = cs[9*c +: 9];
      sw = {1'b0, sm} + {2'b0, cix[0] ? p1[8*c +: 8] : p0[8*c +: 8]};
      r = {2'b0, sm} + {sw, 1'b0};
      cm[8*c +: 8] = cg ? r[10:3] : sm[8:1];
    end
    if (!cix[1]) cm = cix[0] ? p1 : p0;
    case (ek)
      E_I4:    o = {4{x4(u[3:0])}};
      E_I8:    o = {4{u[7:0]}};
      E_IA4:   o = {x4(u[7:4]), {3{x4(u[3:0])}}};
      E_IA8:   o = {u[15:8], {3{u[7:0]}}};
      E_565:   o = c565(u);
      E_5A3:   o = c5a3(u);
      E_RGBA8: o = {u[15:8], v2[7:0], v2[15:8], u[7:0]};
      E_CMPR:  o = cm;
      default: o = '0;
    endcase
  end
endmodule
