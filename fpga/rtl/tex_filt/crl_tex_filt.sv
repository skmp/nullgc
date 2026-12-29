// crl_tex_filt: texel decode and filtering (docs/fpga/RTL.md 6.6): every format, the TLUT, bilinear and the mip blend,
// PIPES pixels a clock. Bit exact with mdl_tex_sample (fpga/model/mdl_tex.cpp) for the groups tex_l1 returns:
// mdl_tex_dec a tap, mdl_tex_lerp (texel()) a pixel, the 5-bit mip blend of two levels.
//   in  tex_l1's output word (RTL.md 4.7), a word a clock: PIPES x 4 taps (pipe p tap j at 4p + j; nearest: tap 0
//       only), each the 8-byte group g of the line that holds the texel (DDR3 order: guest RAM groups byte reversed
//       unless guest_fwd, COMMANDS.md 3.3; TMEM groups in guest order) and n, the texel's index in its block; fmt,
//       tm, hi (RGBA8 comes as two words, hi 0 the AR groups, hi 1 the GB groups, same payload); the payload
//       (tex_l1's pl): PIPES pixels of a request (pv, pi the pixel 0-3, fu fv the weights) of one level (k 0: l0,
//       1: l1 when the mip fraction f != 0; a pixel's l1 word after its l0 one), last: the request's last word,
//       ind: an indirect fetch, ok 0: the level is outside ram (texels 0); slot, map pick the TLUT state.
//   out a word a request: 4 pixels of {a, b, g, r}, pixels w/o a word 0 (outside the mask); the indirect ones also
//       on itx, 4 pixels of {a, b, g} (a in the high byte: o_d's top 24 bits a pixel; ind_px's it[3] it[2] it[1]).
//   S0 input register; CI4 / CI8 bilinear at one pipe a clock when the TLUT has less than PIPES x 4 ports; i_rdy a
//      flop
//   S1 crl_tex_filt_dec (lane muxes, CMPR's compare and sums), TLUT addresses into the RAMs' address registers;
//      RGBA8's AR word is kept here (its halfwords) for the GB word
//   S2 TLUT data, crl_tex_filt_dec2 (one expander)    B1-B5 crl_tex_filt_bil, a pipe each
//   M1 mip difference (the pixel's level 0 texel kept)    M2 product    M3 sum -> the request word
// No stall inside the pipe. FLG 0 (default): o_v 10 clocks after the clock that takes the request's last word,
// o_rdy not looked at (the texel FIFO is the tev's, tex_addr's credits, RTL.md 4.7). FLG > 0: an output FIFO of
// 2^FLG words, i_rdy reserves one for each request in flight, so o_rdy back pressure stops the input (a bench and
// standalone option); itx then leaves when the word enters the FIFO. TLUT: tl_a is the palette's tmem line & 0xFFF
// (r0: 4096 entries written by TLUT_LOAD only, CI14X2 not supported, its texels are 0; README.md r0 limits); a
// map's base is BP_TX_TLUT bits 0-7 (bits 8-9 alias), its format bits 10-11. TLUT_COPIES x TLUT_PORTS >= 4 and
// >= PIPES.
// after polly2-rtl polly2-core/rtl/tsp/tex/tex_decode.sv (the palette address straight into the RAM's address
// register), tex_filter.sv (sub, product, add in stages of their own)
(* multstyle = "logic" *)
module crl_tex_filt
  import crl_tex_filt_pkg::*;
#(
  parameter int PIPES       = 2,
  parameter int TLUT_COPIES = 4,
  parameter int TLUT_PORTS  = 1,
  parameter int FLG         = 0,
  parameter int MIPL        = 1,
  parameter int T = PIPES * 4,
  parameter int R = TLUT_COPIES * TLUT_PORTS
) (
  input  logic               clk,
  input  logic               rst,
  input  logic               guest_fwd,
  // state port (RTL.md 4.2): BP_TX_TLUT of each map
  input  logic               bp_v,
  input  logic [1:0]         bp_slot,
  input  logic [31:0]        bp_d,
  // TLUT load
  input  logic               tl_we,
  input  logic [11:0]        tl_a,
  input  logic [15:0]        tl_d,
  // texel groups (tex_l1's o_*)
  input  logic               i_v,
  output logic               i_rdy,
  input  logic [T*64-1:0]    i_g,
  input  logic [T*6-1:0]     i_n,
  input  logic [3:0]         i_fmt,
  input  logic               i_tm,
  input  logic               i_hi,
  // the payload (tex_l1's pl)
  input  logic [1:0]         i_slot,
  input  logic [2:0]         i_map,
  input  logic               i_ok,
  input  logic               i_lin,
  input  logic               i_k,
  input  logic [4:0]         i_f,
  input  logic               i_last,
  input  logic               i_ind,
  input  logic [PIPES-1:0]   i_pv,
  input  logic [PIPES*2-1:0] i_pi,
  input  logic [PIPES*6-1:0] i_fu,
  input  logic [PIPES*6-1:0] i_fv,
  // texels
  output logic               o_v,
  input  logic               o_rdy,
  output logic               o_ind,
  output logic [127:0]       o_d,
  output logic               itx_v,
  output logic [95:0]        itx_d,
  output logic               idle    // RTL.md 4.16: no word in S0 .. M2 or the output
);
  localparam bit MB = R < T;  // bilinear CI one pipe a clock
  localparam int PW = PIPES > 1 ? $clog2(PIPES) : 1;

  // the CI path reads ports 0-3 (a bilinear pipe) and 0 .. PIPES-1 (nearest)
  genvar gv_t, gv_p;
  generate
  if (R < 4 || R < PIPES) begin : g_bad
    
`ifndef SYNTHESIS
    $error("crl_tex_filt: TLUT_COPIES x TLUT_PORTS must be >= 4 and >= PIPES");
`endif

  end
  endgenerate
  generate
  if (MIPL != 1 && MIPL != PIPES) begin : g_badm
    
`ifndef SYNTHESIS
    $error("crl_tex_filt: MIPL must be 1 or PIPES");
`endif

  end
  endgenerate

  // the TLUT state: base and format of each slot's map (MLAB)
  logic [11:0] tst [32];
  wire  [7:0]  ba = bp_d[31:24];
  always_ff @(posedge clk)
    if (bp_v && ba[7:6] == 2'b10 && ba[4:2] == 3'b110) tst[{bp_slot, ba[5], ba[1:0]}] <= bp_d[11:0];

  // S0
  logic               s0_v, s0_tm, s0_rv, s0_hi, s0_ok, s0_lin, s0_k, s0_last, s0_ind;
  logic [1:0]         s0_slot;
  logic [2:0]         s0_map;
  logic [3:0]         s0_fmt;
  logic [4:0]         s0_f;
  logic [PIPES-1:0]   s0_pv;
  logic [PIPES*2-1:0] s0_pi;
  logic [PIPES*6-1:0] s0_fu, s0_fv;
  logic [T*64-1:0]    s0_g;
  logic [T*6-1:0]     s0_n;
  logic [T*4-1:0]     s0_bs;     // a tap's byte select and nibble half (bsel), here: S1's TLUT address is right behind
  logic               s0_c4;     // CI4
  logic [PW-1:0]      ph, cur;
  logic               fnd, more, more2, spl, done, ispl, i2, rn;
  logic [PIPES-1:0]   sub_pv;
  logic               tk, cok_n;

  // the CI split: cur the pipe this clock, done the word's last clock; more2: two pipes or more after cur (the
  // word isn't done next clock either). i_rdy is cok && (!s0_v || done) of the next clock, a flop (RTL.md 3.2)
  always_comb begin
    spl   = MB && s0_lin && (s0_fmt == TF_CI4 || s0_fmt == TF_CI8) ||
            MIPL < PIPES && s0_k && s0_f != 5'd0 && (s0_fmt != TF_RGBA8 || s0_hi);
    cur   = '0;
    fnd   = 1'b0;
    more  = 1'b0;
    more2 = 1'b0;
    for (int p = 0; p < PIPES; p++)
      if (s0_pv[p] && p >= int'(ph)) begin
        if (more) more2 = 1'b1;
        if (fnd) more = 1'b1;
        else begin
          cur = PW'(p);
          fnd = 1'b1;
        end
      end
    done = !spl || !more;
    sub_pv = s0_pv;
    if (spl) for (int p = 0; p < PIPES; p++) sub_pv[p] = fnd && cur == PW'(p);
    ispl = MB && i_lin && (i_fmt == TF_CI4 || i_fmt == TF_CI8) ||
           MIPL < PIPES && i_k && i_f != 5'd0 && (i_fmt != TF_RGBA8 || i_hi);
    i2   = 1'b0;
    for (int p = 0; p < PIPES; p++)
      for (int q = 0; q < p; q++) if (i_pv[p] && i_pv[q]) i2 = 1'b1;
    tk = i_v && i_rdy;
    rn = tk ? !(ispl && i2) : s0_v && !done ? !(spl && more2) : 1'b1;
  end

  logic i_rv;
  assign i_rv = !guest_fwd && !i_tm;
  always_ff @(posedge clk) begin
    if (rst) begin
      s0_v  <= 1'b0;
      ph    <= '0;
      i_rdy <= 1'b0;
    end else begin
      if (tk) s0_v <= 1'b1;
      else if (done) s0_v <= 1'b0;
      if (tk) ph <= '0;
      else if (s0_v) ph <= done ? '0 : cur + 1'b1;
      i_rdy <= cok_n && rn;
    end
    if (tk) begin
      s0_slot <= i_slot;
      s0_map  <= i_map;
      s0_fmt  <= i_fmt;
      s0_tm   <= i_tm;
      s0_rv   <= i_rv;  // here, not at S1: the cp's register to the TLUT's address was critical
      s0_hi   <= i_hi;
      s0_ok   <= i_ok;
      s0_lin  <= i_lin;
      s0_k    <= i_k;
      s0_f    <= i_f;
      s0_last <= i_last;
      s0_ind  <= i_ind;
      s0_pv   <= i_pv;
      s0_pi   <= i_pi;
      s0_fu   <= i_fu;
      s0_fv   <= i_fv;
      s0_g    <= i_g;
      s0_n    <= i_n;
      s0_c4   <= i_fmt == TF_CI4;
      for (int t = 0; t < T; t++) s0_bs[4*t +: 4] <= bsel(i_fmt, i_tm, i_rv, i_n[6*t +: 6]);
    end
  end

  // S1: decode, TLUT addresses (into the RAM's own address register)
  logic [15:0]  dv [T], dv2 [T], ar [T];
  logic [7:0]   dix [T];
  logic [1:0]   dcix [T];
  logic         dcg [T];
  logic [26:0]  dcs [T];
  logic [11:0]  st0;
  logic [11:0]  ta [T];
  logic [R*12-1:0] ra;
  logic [R*16-1:0] rd;
  logic         c8, pass;

  generate
  for (gv_t = 0; gv_t < T; gv_t++) begin : g_dec
    crl_tex_filt_dec u_d (.fmt(s0_fmt), .tm(s0_tm), .rv(s0_rv), .g(s0_g[64*gv_t +: 64]), .n(s0_n[6*gv_t +: 6]),
      .bs_i(s0_bs[4*gv_t +: 3]), .bs_h(s0_bs[4*gv_t+3]), .c4(s0_c4), .ix(dix[gv_t]), .v(dv[gv_t]),
      .v2(dv2[gv_t]), .cix(dcix[gv_t]), .cg(dcg[gv_t]), .cs(dcs[gv_t]));
  end
  endgenerate

  always_comb begin
    st0 = tst[{s0_slot, s0_map}];
    for (int t = 0; t < T; t++) ta[t] = {st0[7:0], 4'd0} | {4'd0, dix[t]};
    // ports: tap t on port t (R >= T); else bilinear, the taps of pipe cur on ports 0-3, nearest, tap 0 of pipe p
    // on port p
    for (int j = 0; j < R; j++) begin
      ra[12*j +: 12] = '0;
      if (!MB) begin
        if (j < T) ra[12*j +: 12] = ta[j];
      end else if (!s0_lin) begin
        if (j < PIPES) ra[12*j +: 12] = ta[4*j];
      end else if (j < 4) ra[12*j +: 12] = ta[4*int'(cur) + j];
    end
    // RGBA8: the AR word (hi 0) stops here, its halfwords kept (ar: dec2 reads them while the GB word is in S1, a
    // next AR word writes them a clock later)
    c8   = s0_fmt == TF_RGBA8;
    pass = !c8 || s0_hi;
  end

  crl_tex_filt_tlut #(.COPIES(TLUT_COPIES), .PORTS(TLUT_PORTS)) u_tl (.clk, .we(tl_we), .wa(tl_a), .wd(tl_d), .ra,
    .rd);

  // the header that rides along: k, f, last, ind
  typedef struct packed {
    logic       k;
    logic [4:0] f;
    logic       last;
    logic       ind;
  } hdr_t;

  logic               s1_v, s1_lin, s1_ok;
  logic [3:0]         s1_fmt;
  logic [1:0]         s1_tf;
  hdr_t               s1_h;
  logic [PIPES-1:0]   s1_pv;
  logic [PIPES*2-1:0] s1_pi;
  logic [PIPES*6-1:0] s1_fu, s1_fv;
  logic [15:0]        s1_tv [T], s1_tv2 [T];
  logic [1:0]         s1_cix [T];
  logic               s1_cg [T];
  logic [26:0]        s1_cs [T];
  logic [1:0]         s1_par [T];

  always_ff @(posedge clk) begin
    s1_v    <= rst ? 1'b0 : s0_v && pass;
    s1_lin  <= s0_lin;
    s1_fmt  <= s0_fmt;
    s1_tf   <= st0[11:10];
    s1_ok   <= s0_ok;
    s1_h    <= '{s0_k, s0_f, s0_last && done, s0_ind};
    s1_pv   <= sub_pv;
    s1_pi   <= s0_pi;
    s1_fu   <= s0_lin ? s0_fu : '0;
    s1_fv   <= s0_lin ? s0_fv : '0;
    for (int t = 0; t < T; t++) begin
      if (s0_v && !pass) ar[t] <= dv[t];
      s1_tv[t]  <= dv[t];
      s1_tv2[t] <= dv2[t];
      s1_cix[t] <= dcix[t];
      s1_cg[t]  <= dcg[t];
      s1_cs[t]  <= dcs[t];
      s1_par[t] <= {s0_n[6*t], s0_n[6*t+3]};  // x & 1, y & 1 (CI4 / CI8 blocks are 8 wide)
    end
  end

  // S2: the palette entries, second decode
  logic [15:0]        te [T];
  logic [31:0]        dc [T];
  logic               s2_v;
  hdr_t               s2_h;
  logic [PIPES-1:0]   s2_pv;
  logic [PIPES*2-1:0] s2_pi;
  logic [PIPES*6-1:0] s2_fu, s2_fv;
  logic [T*32-1:0]    s2_c;

  always_comb
    for (int t = 0; t < T; t++)
      te[t] = !MB ? rd[16*t +: 16] : !s1_lin && t % 4 == 0 ? rd[16*(t/4) +: 16] : rd[16*(t%4) +: 16];

  generate
  for (gv_t = 0; gv_t < T; gv_t++) begin : g_dec2
    crl_tex_filt_dec2 u_d2 (.fmt(s1_fmt), .tf(s1_tf), .ok(s1_ok), .v(s1_tv[gv_t]), .v2(s1_tv2[gv_t]), .ar(ar[gv_t]),
      .cix(s1_cix[gv_t]), .cg(s1_cg[gv_t]), .cs(s1_cs[gv_t]), .e(te[gv_t]), .p(s1_par[gv_t]), .o(dc[gv_t]));
  end
  endgenerate

  always_ff @(posedge clk) begin
    s2_v  <= rst ? 1'b0 : s1_v;
    s2_h  <= s1_h;
    s2_pv <= s1_pv;
    s2_pi <= s1_pi;
    s2_fu <= s1_fu;
    s2_fv <= s1_fv;
    for (int t = 0; t < T; t++) s2_c[32*t +: 32] <= dc[t];
  end

  // B1-B5: a bilinear filter a pipe
  localparam int TW = $bits(hdr_t) + 3;
  logic          b_v [PIPES];
  logic [TW-1:0] b_tg [PIPES];
  logic [31:0]   b_c [PIPES];

  generate
  for (gv_p = 0; gv_p < PIPES; gv_p++) begin : g_bil
    crl_tex_filt_bil #(.TW(TW)) u_b (.clk, .rst, .i_v(s2_v), .i_tg({s2_h, s2_pv[gv_p], s2_pi[2*gv_p +: 2]}),
      .i_p(s2_c[128*gv_p +: 128]), .i_fu(s2_fu[6*gv_p +: 6]), .i_fv(s2_fv[6*gv_p +: 6]), .o_v(b_v[gv_p]), .o_tg(b_tg[gv_p]),
      .o_c(b_c[gv_p]));
  end
  endgenerate

  // M1-M3: the mip blend a + ((b - a) f >> 5), a the pixel's level 0 texel (acc), b its level 1 texel; f 0: b.
  // MIPL lanes: PIPES, or 1 (a mip word, k 1 f != 0, is split at S0 to one pipe a clock; the lane takes that pipe)
  hdr_t              bh;
  logic              m1_v, m2_v;
  hdr_t              m1_h, m2_h;
  logic [PIPES-1:0]  m1_pv, m2_pv;
  logic [1:0]        m1_pi [PIPES], m2_pi [PIPES];
  logic [31:0]       m1_b [PIPES], m2_b [PIPES];
  logic [31:0]       acc [4];
  logic [1:0]        m1_li [MIPL], m2_li [MIPL];
  logic [7:0]        m1_a [MIPL][4], m2_a [MIPL][4], m2_hm [MIPL][4];
  logic signed [8:0] m1_d [MIPL][4];
  logic signed [10:0] m1_e [MIPL][4];
  logic [31:0]       ob [4], nob [4];
  logic              push, mw2;
  logic [PW-1:0]     ls [MIPL];
  assign bh = hdr_t'(b_tg[0][TW-1:3]);

  // a lane's pipe
  always_comb
    for (int l = 0; l < MIPL; l++) begin
      ls[l] = PW'(l);
      if (MIPL < PIPES)
        for (int p = PIPES - 1; p >= 0; p--) if (b_tg[p][2]) ls[l] = PW'(p);
    end

  always_ff @(posedge clk) begin
    m1_v <= rst ? 1'b0 : b_v[0];
    m1_h <= bh;
    for (int p = 0; p < PIPES; p++) begin
      m1_pv[p] <= b_tg[p][2];
      m1_pi[p] <= b_tg[p][1:0];
      m1_b[p]  <= b_c[p];
    end
    for (int l = 0; l < MIPL; l++) begin
      logic [1:0]  i;
      logic [31:0] a, bb;
      i  = b_tg[ls[l]][1:0];
      a  = acc[i];
      bb = b_c[ls[l]];
      m1_li[l] <= i;
      for (int c = 0; c < 4; c++) begin
        logic signed [8:0] d;
        m1_a[l][c] <= a[8*c +: 8];
        d = $signed({1'b0, bb[8*c +: 8]}) - $signed({1'b0, a[8*c +: 8]});
        m1_d[l][c] <= d;
        m1_e[l][c] <= x3d(d);
      end
    end
    for (int p = 0; p < PIPES; p++)
      if (b_v[0] && b_tg[p][2] && !bh.k) acc[b_tg[p][1:0]] <= b_c[p];
    m2_v  <= rst ? 1'b0 : m1_v;
    m2_h  <= m1_h;
    m2_pv <= m1_pv;
    m2_pi <= m1_pi;
    m2_b  <= m1_b;
    m2_a  <= m1_a;
    m2_li <= m1_li;
    for (int l = 0; l < MIPL; l++)
      for (int c = 0; c < 4; c++) m2_hm[l][c] <= lm5(m1_d[l][c], m1_e[l][c], m1_h.f);
  end

  // M3: the request word: f 0 the pixels' texels, a mip word the lanes' blends (k 0 words of a mip request write
  // nothing, acc has them)
  assign mw2 = m2_h.k && m2_h.f != 5'd0;
  always_comb begin
    nob = ob;
    if (m2_v && !mw2 && m2_h.f == 5'd0)
      for (int p = 0; p < PIPES; p++) if (m2_pv[p]) nob[m2_pi[p]] = m2_b[p];
    if (m2_v && mw2)
      for (int l = 0; l < MIPL; l++)
        if (MIPL < PIPES ? m2_pv != '0 : m2_pv[l])
          for (int c = 0; c < 4; c++) nob[m2_li[l]][8*c +: 8] = m2_a[l][c] + m2_hm[l][c];
  end
  assign push = m2_v && m2_h.last;

  always_ff @(posedge clk)
    if (rst || push) ob <= '{default: '0};
    else ob <= nob;

  // the output: a register (FLG 0: the texel FIFO is the tev's , credits in tex_addr , RTL.md 4.7 ; o_rdy is not
  // looked at) or a FIFO of 2^FLG words w/ credits: i_rdy reserves a word for each request in flight
  generate
  if (FLG == 0) begin : g_or
    assign cok_n = 1'b1;
    always_ff @(posedge clk) begin
      o_v   <= rst ? 1'b0 : push;
      o_ind <= m2_h.ind;
      o_d   <= {nob[3], nob[2], nob[1], nob[0]};
    end
    // itx: the same register
    assign itx_v = o_v && o_ind;
    always_comb for (int i = 0; i < 4; i++) itx_d[24*i +: 24] = o_d[32*i+8 +: 24];
  end else begin : g_of
    logic [FLG:0] cr, cr_n;
    logic         ff;
    assign cr_n  = cr + (FLG+1)'(tk && i_last && (i_fmt != TF_RGBA8 || i_hi)) - (FLG+1)'(o_v && o_rdy);
    assign cok_n = !cr_n[FLG];
    always_ff @(posedge clk) cr <= rst ? '0 : cr_n;
    crl_fifo #(.W(129), .LG(FLG)) u_of (.clk, .rst, .push, .d({m2_h.ind, nob[3], nob[2], nob[1], nob[0]}),
      .full(ff), .pop(o_rdy), .v(o_v), .q({o_ind, o_d}));
    // itx leaves as the word enters the FIFO (tex_addr's own buffer, credits)
    always_ff @(posedge clk) begin
      itx_v <= rst ? 1'b0 : push && m2_h.ind;
      for (int i = 0; i < 4; i++) itx_d[24*i +: 24] <= nob[i][31:8];
    end
  end
  endgenerate
  // idle: the bilinear pipes' 5 stages mirrored (bq)
  logic [4:0] bq;
  always_ff @(posedge clk) bq <= rst ? '0 : {bq[3:0], s2_v};
  assign idle = !s0_v && !s1_v && !s2_v && bq == '0 && !m1_v && !m2_v && !o_v;
endmodule
