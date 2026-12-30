// crl_tsp_att_dl: one divide lane of tsp_att, a pixel's texcoord a clock (mdl_att_quad's divide: the leading one of
// |q|, mdl_rcp21, mul_sr, the shift by tk + e - 30 and gx_tc_wrap; gx_tc_aff for TCA coordinates, 0 for TC0 ones).
// In: |q| as n (q = the plane value >> 14; ones' complement of a negative q, 0 counts as 1) and neg; s and t (the
// plane values >> 14; TCA too: with r = 2^19 the product is s itself, and gx_tc_aff's bits k + 8 up are bits 14 up
// since tk >= 8 , setup.h K' ; the shift is by tk - 6); tk of s and t; mode (0 divide, 1 TCA, 2 TC0). mul_sr's two
// passes (s of more than 27 bits, slivers) are two products side by side (crl_tsp_att_div): a pixel a clock whatever
// s and t. Fixed latency, no stalls: o_* 13 clocks after i_*. A value's name ends in the clock
// it is seen in (i_* at 0):
//   0 e - 1 (e the bits of n)   1 n's leading byte   2 m = 21 bits of n from its leading one
//   3 the table (base, slope by m[19:15])   4 slope x m[14:8] (8x7, logic)   5 g   6 m g (21x13, dsp)   7 q g
//   8 d g (dsp), d = ~(q g)[23:11]   9 r = g << 8 + (d g >> 14) (TCA 2^19)   10 s r, t r (dsp)
//   11 x = (s r) >> 19 = (high r) << 7 + (low r) >> 19; u   12, 13 the shift by u (tk + e - 1; TCA tk + 23) of x << 29
//   (~x for a negative q)
// s, t and the flags wait in a delay line (M10K to 8, a register from 8 to 9), e and the valid bit in registers.
// after polly2-rtl polly2-core/rtl/fp/fp_rcp_fast.sv (table guess + one newton step, pipelined); r0's reciprocal is the
// integer mdl_rcp21.
(* multstyle = "logic" *)
module crl_tsp_att_dl (
  input  logic        clk,
  input  logic        rst,
  input  logic        i_v,
  input  logic [1:0]  i_mode,
  input  logic        i_neg,
  input  logic [44:0] i_n,
  input  logic [45:0] i_s,
  input  logic [45:0] i_t,
  input  logic [3:0]  i_tks,
  input  logic [3:0]  i_tkt,
  input  logic [1:0]  i_k,
  output logic        o_v,
  output logic [1:0]  o_k,
  output logic [24:0] o_s,
  output logic [24:0] o_t
);
  import crl_tsp_att_pkg::*;

  // the bits of n less 1 (n is never 0): the leading one's group of 8, then its place in it
  function automatic logic [2:0] lead8(input logic [7:0] x);
    logic p2, p1;
    p2 = |x[7:4];
    p1 = p2 ? |x[7:6] : |x[3:2];
    return {p2, p1, p2 ? (p1 ? x[7] : x[5]) : (p1 ? x[3] : x[1])};
  endfunction
  function automatic logic [5:0] lead45(input logic [44:0] n);
    logic [47:0] x;
    logic [5:0]  any;
    logic [2:0]  g;
    logic [2:0]  pos [6];
    x = {3'd0, n};
    for (int k = 0; k < 6; k++) begin
      any[k] = |x[k*8 +: 8];
      pos[k] = lead8(x[k*8 +: 8]);
    end
    g[2] = any[5] || any[4];
    g[1] = !g[2] && (any[3] || any[2]);
    g[0] = g[2] ? any[5] : g[1] ? any[3] : any[1];
    return {g, pos[g]};
  endfunction

  // ------------------------------------------------------------------------------------------------ the delay line
  typedef struct packed {
    logic       v;
    logic [1:0] mode;
    logic       neg;
    logic [5:0] e;  // e - 1
    logic [3:0] tks;
    logic [3:0] tkt;
    logic [1:0] k;
  } ctl_t;

  ctl_t        c0, c8, c9, c10, c11, c12;
  logic [45:0] s8, t8, s9, t9;
  logic [5:0]  e0;
  logic [3:0]  wp;
  logic [7:0]  vd;
  logic [5:0]  ep [1:8];
  (* ramstyle = "M10K" *) logic [91+$bits(ctl_t):0] dmem [16];

  assign e0 = lead45(i_n);
  assign c0 = '{i_v, i_mode, i_neg, 6'd0, i_tks, i_tkt, i_k};

  // written at 0, read so that c9 / s9 / t9 are the word of 9 clocks before (c9.v from vd, c9.e from ep): 8 is the
  // memory's output. s9, t9 and r9 are the products' inputs w/ nothing between: quartus puts them in the DSP blocks
  always_ff @(posedge clk) begin
    if (rst) wp <= 4'd0;
    else wp <= wp + 4'd1;
    dmem[wp] <= {c0, i_s, i_t};
    {c8, s8, t8} <= dmem[wp - 4'd7];
    {c9, s9, t9} <= {c8, s8, t8};
    // the valid bits in registers: the memory's words are random until written
    if (rst) vd <= '0;
    else vd <= {vd[6:0], i_v};
    c9.v <= !rst && vd[7];
    // e from registers too (the leading one is most of 0's depth)
    ep[1] <= e0;
    for (int k = 2; k <= 8; k++) ep[k] <= ep[k-1];
    c9.e <= ep[8];
  end

  // ------------------------------------------------------------------------------------------------ mdl_rcp21
  logic [26:0]        w1;
  logic [2:0]         p1;
  logic [20:0]        m2, m3, m4, m5;
  logic [19:0]        tb3;
  logic [14:0]        sp4;
  logic [12:0]        b4, g5, g6, g7, g8;
  logic [19:0]        gg;
  logic [33:0]        qp;
  logic [33:0]        qg7;
  logic signed [26:0] dp;
  logic [20:0]        r9;

  assign gg = {b4, 7'd0} - {5'd0, sp4};
  always_ff @(posedge clk) begin
    // m = n >> (e - 21) or n << (21 - e), the leading one at 20: bits 8g + 26 .. 8g of n << 20 (g the leading one's
    // byte), then >> its place p. Bit 20 is that one (n 0 gives m of n 1)
    w1  <= 27'({27'd0, i_n, 20'd0} >> {e0[5:3], 3'd0});
    p1  <= e0[2:0];
    m2  <= {1'b1, 20'(w1 >> p1)};
    tb3 <= rcp_tab(m2[19:15]);
    m3  <= m2;
    // slope x m[14:8]
    sp4 <= tb3[19:12] * m3[14:8];
    b4  <= {1'b1, tb3[11:0]};
    m4  <= m3;
    // g = (b 128 - slope m7) >> 7
    g5  <= gg[19:7];
    m5  <= m4;
    // q g (21x13, a 27x27 block)
    qg7 <= qp;
    {g6, g7, g8} <= {g5, g6, g7};
    // r = g << 8 + (d g >> 14) ; TCA 2^19: picked here, so that no select is between r and the products
    r9  <= c8.mode == 2'd1 ? 21'h80000 : 21'({g8, 8'd0}) + 21'(dp >>> 14);
  end

  // ------------------------------------------------------------------------------------------------ mul_sr
  logic [46:0]        slo, tlo;
  logic signed [40:0] shi, thi;

  crl_tsp_att_div dv (
    .clk, .qa(m5), .qb(g5), .qp, .da(~qg7[23:11]), .db(g7), .dp, .sa(s9), .ta(t9), .rb(r9), .slo, .shi, .tlo, .thi
  );

`ifndef SYNTHESIS
  // r9 is what c9's mode picks (the select behind the register)
  logic [20:0] rq9;
  logic        seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk) begin
    if (rst) seen <= 1'b1;
    rq9 <= 21'({g8, 8'd0}) + 21'(dp >>> 14);
    if (seen && c9.v && r9 != (c9.mode == 2'd1 ? 21'h80000 : rq9)) $error("crl_tsp_att_dl: r's select");
  end
`endif

  logic [47:0] xs, xt;
  logic [5:0]  us, ut;
  always_ff @(posedge clk) begin
    c10 <= c9;
    // x = floor(s r / 2^19)
    xs  <= {shi, 7'd0} + {20'd0, slo[46:19]};
    xt  <= {thi, 7'd0} + {20'd0, tlo[46:19]};
    // y = ((x << 29) >>> u)[24:0]: divide u = tk + e - 1 (the shift by tk + e - 30), TCA u = tk + 23 (gx_tc_aff)
    us  <= c10.mode == 2'd1 ? 6'(c10.tks) + 6'd23 : 6'(c10.tks) + c10.e;
    ut  <= c10.mode == 2'd1 ? 6'(c10.tkt) + 6'd23 : 6'(c10.tkt) + c10.e;
    c11 <= c10;
  end

  // ------------------------------------------------------------------------------------------------ the shift
  function automatic logic [87:0] zx(input logic [47:0] x, input logic neg);
    logic [47:0] v;
    v = neg ? ~x : x;
    return {{11{v[47]}}, v, 29'd0};
  endfunction

  logic [31:0] ys, yt;
  logic [2:0]  vs, vt;
  always_ff @(posedge clk) begin
    ys  <= 32'(zx(xs, c11.neg) >> {us[5:3], 3'd0});
    yt  <= 32'(zx(xt, c11.neg) >> {ut[5:3], 3'd0});
    vs  <= us[2:0];
    vt  <= ut[2:0];
    c12 <= c11;
    if (rst) o_v <= 1'b0;
    else o_v <= c12.v;
    o_k <= c12.k;
    o_s <= c12.mode == 2'd2 ? 25'd0 : 25'(ys >> vs);
    o_t <= c12.mode == 2'd2 ? 25'd0 : 25'(yt >> vt);
  end
endmodule
