// crl_tex_filt: texel decode and filtering (docs/fpga/RTL.md 6.6): every format, the TLUT, bilinear and the mip blend,
// PIPES pixels a clock. Bit exact with mdl_tex_sample (fpga/model/mdl_tex.cpp) for the groups tex_l1 returns:
// mdl_tex_dec a tap, mdl_tex_lerp (texel()) a pixel, the 5-bit mip blend of two levels.
//   in  a word a clock: PIPES pixels of a request (pv, pi the pixel 0-3, fu fv the weights) of one level (k 0: l0,
//       1: l1 when the mip fraction f != 0; a pixel's l1 word after its l0 one), 4 taps a pixel (texel groups,
//       RTL.md 4.7: g0 the group of the texel's line, g1 rgba8's gb group; n bx by), nearest: tap 0 only. last: the
//       request's last word, ind: an indirect fetch, ok 0: the level is outside ram (texels 0). slot, map pick the
//       TLUT state.
//   out a word a request: 4 pixels of {a, b, g, r}, pixels w/o a word 0 (outside the mask); the indirect ones also
//       on itx (a b g of each pixel, a in the low byte: the bytes ind_px reads) in the same clock.
//   S0 input register; CI4 / CI8 bilinear at one pipe a clock when the TLUT has less than PIPES x 4 ports
//   S1 crl_tex_filt_dec (lane muxes, CMPR's compare and sums), TLUT addresses into the RAMs' address registers
//   S2 TLUT data, crl_tex_filt_dec2 (one expander)    B1-B5 crl_tex_filt_bil, a pipe each
//   M1 mip difference (the pixel's level 0 texel kept)    M2 product    M3 sum -> the request word
// No stall inside the pipe. FLG 0 (default): o_v 10 clocks after the clock that takes the request's last word,
// o_rdy not looked at (the texel FIFO is the tev's, tex_addr's credits, RTL.md 4.7). FLG > 0: an output FIFO of
// 2^FLG words, i_rdy reserves one for each request in flight, so o_rdy back pressure stops the input (a bench and
// standalone option). TLUT: tl_a is the palette's tmem line & 0xFFF (r0: 4096 entries, CI14X2 not supported, its
// texels are 0); a map's base is BP_TX_TLUT bits 0-7 (bits 8-9 alias), its format bits 10-11.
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
  localparam int T = PIPES * 4,
  localparam int R = TLUT_COPIES * TLUT_PORTS
) (
  input  logic               clk,
  input  logic               rst,
  // state port (RTL.md 4.2): BP_TX_TLUT of each map
  input  logic               bp_v,
  input  logic [1:0]         bp_slot,
  input  logic [31:0]        bp_d,
  // TLUT load
  input  logic               tl_we,
  input  logic [11:0]        tl_a,
  input  logic [15:0]        tl_d,
  // texel groups
  input  logic               i_v,
  output logic               i_rdy,
  input  logic [1:0]         i_slot,
  input  logic [2:0]         i_map,
  input  logic [3:0]         i_fmt,
  input  logic               i_tm,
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
  input  logic [T*64-1:0]    i_g0,
  input  logic [T*64-1:0]    i_g1,
  input  logic [T*6-1:0]     i_n,
  input  logic [T*3-1:0]     i_bx,
  input  logic [T*3-1:0]     i_by,
  // texels
  output logic               o_v,
  input  logic               o_rdy,
  output logic               o_ind,
  output logic [127:0]       o_d,
  output logic               itx_v,
  output logic [95:0]        itx_d
);
  localparam bit MB = R < T;  // bilinear CI one pipe a clock
  localparam int PW = PIPES > 1 ? $clog2(PIPES) : 1;

  // the TLUT state: base and format of each slot's map (MLAB)
  logic [11:0] tst [32];
  wire  [7:0]  ba = bp_d[31:24];
  always_ff @(posedge clk)
    if (bp_v && ba[7:6] == 2'b10 && ba[4:2] == 3'b110) tst[{bp_slot, ba[5], ba[1:0]}] <= bp_d[11:0];

  // S0
  logic               s0_v, s0_tm, s0_ok, s0_lin, s0_k, s0_last, s0_ind;
  logic [1:0]         s0_slot;
  logic [2:0]         s0_map;
  logic [3:0]         s0_fmt;
  logic [4:0]         s0_f;
  logic [PIPES-1:0]   s0_pv;
  logic [PIPES*2-1:0] s0_pi;
  logic [PIPES*6-1:0] s0_fu, s0_fv;
  logic [T*64-1:0]    s0_g0, s0_g1;
  logic [T*6-1:0]     s0_n;
  logic [T*3-1:0]     s0_bx, s0_by;
  logic [PW-1:0]      ph, cur;
  logic               fnd, more, spl, done;
  logic [PIPES-1:0]   sub_pv;
  logic               cok;

  always_comb begin
    spl = MB && s0_lin && (s0_fmt == TF_CI4 || s0_fmt == TF_CI8);
    cur  = '0;
    fnd  = 1'b0;
    more = 1'b0;
    for (int p = 0; p < PIPES; p++)
      if (s0_pv[p] && p >= int'(ph)) begin
        if (fnd) more = 1'b1;
        else begin
          cur = PW'(p);
          fnd = 1'b1;
        end
      end
    done = !spl || !more;
    sub_pv = s0_pv;
    if (spl) for (int p = 0; p < PIPES; p++) sub_pv[p] = fnd && cur == PW'(p);
  end
  assign i_rdy = cok && (!s0_v || done);

  always_ff @(posedge clk) begin
    if (rst) begin
      s0_v <= 1'b0;
      ph   <= '0;
    end else begin
      if (i_v && i_rdy) s0_v <= 1'b1;
      else if (done) s0_v <= 1'b0;
      if (s0_v) ph <= done ? '0 : cur + 1'b1;
    end
    if (i_v && i_rdy) begin
      s0_slot <= i_slot;
      s0_map  <= i_map;
      s0_fmt  <= i_fmt;
      s0_tm   <= i_tm;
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
      s0_g0   <= i_g0;
      s0_g1   <= i_g1;
      s0_n    <= i_n;
      s0_bx   <= i_bx;
      s0_by   <= i_by;
    end
  end

  // S1: decode, TLUT addresses (into the RAM's own address register)
  logic [15:0]  dv [T], dv2 [T];
  logic [1:0]   dcix [T];
  logic         dcg [T];
  logic [26:0]  dcs [T];
  logic [11:0]  st0;
  logic [11:0]  ta [T];
  logic [R*12-1:0] ra;
  logic [R*16-1:0] rd;
  logic [3:0]   ek;

  for (genvar t = 0; t < T; t++) begin : g_dec
    crl_tex_filt_dec u_d (.fmt(s0_fmt), .tm(s0_tm), .g0(s0_g0[64*t +: 64]), .g1(s0_g1[64*t +: 64]), .n(s0_n[6*t +: 6]),
      .bx(s0_bx[3*t +: 3]), .by(s0_by[3*t +: 3]), .v(dv[t]), .v2(dv2[t]), .cix(dcix[t]), .cg(dcg[t]), .cs(dcs[t]));
  end

  always_comb begin
    st0 = tst[{s0_slot, s0_map}];
    for (int t = 0; t < T; t++) ta[t] = {st0[7:0], 4'd0} | {4'd0, dv[t][7:0]};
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
    case (s0_fmt)
      TF_I4:     ek = E_I4;
      TF_I8:     ek = E_I8;
      TF_IA4:    ek = E_IA4;
      TF_IA8:    ek = E_IA8;
      TF_RGB565: ek = E_565;
      TF_RGB5A3: ek = E_5A3;
      TF_RGBA8:  ek = E_RGBA8;
      TF_CMPR:   ek = E_CMPR;
      TF_CI4, TF_CI8:
        case (st0[11:10])
          2'd0:    ek = E_IA8;
          2'd1:    ek = E_565;
          2'd2:    ek = E_5A3;
          default: ek = s0_fmt == TF_CI8 ? E_I8 : E_I4;
        endcase
      default:   ek = E_ZERO;
    endcase
    if (!s0_ok) ek = E_ZERO;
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

  logic               s1_v, s1_lin, s1_ci8, s1_ci, s1_t3;
  logic [3:0]         s1_ek;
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
    s1_v    <= rst ? 1'b0 : s0_v;
    s1_lin  <= s0_lin;
    s1_ci8  <= s0_fmt == TF_CI8;
    s1_ci   <= s0_fmt == TF_CI4 || s0_fmt == TF_CI8;
    s1_t3   <= st0[11:10] == 2'd3;
    s1_ek   <= ek;
    s1_h    <= '{k: s0_k, f: s0_f, last: s0_last && done, ind: s0_ind};
    s1_pv   <= sub_pv;
    s1_pi   <= s0_pi;
    s1_fu   <= s0_lin ? s0_fu : '0;
    s1_fv   <= s0_lin ? s0_fv : '0;
    for (int t = 0; t < T; t++) begin
      s1_tv[t]  <= dv[t];
      s1_tv2[t] <= dv2[t];
      s1_cix[t] <= dcix[t];
      s1_cg[t]  <= dcg[t];
      s1_cs[t]  <= dcs[t];
      s1_par[t] <= {s0_bx[3*t], s0_by[3*t]};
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

  for (genvar t = 0; t < T; t++) begin : g_dec2
    crl_tex_filt_dec2 u_d2 (.ek(s1_ek), .ci(s1_ci), .t3(s1_t3), .ci8(s1_ci8), .v(s1_tv[t]), .v2(s1_tv2[t]),
      .cix(s1_cix[t]), .cg(s1_cg[t]), .cs(s1_cs[t]), .e(te[t]), .p(s1_par[t]), .o(dc[t]));
  end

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

  for (genvar p = 0; p < PIPES; p++) begin : g_bil
    crl_tex_filt_bil #(.TW(TW)) u_b (.clk, .rst, .i_v(s2_v), .i_tg({s2_h, s2_pv[p], s2_pi[2*p +: 2]}),
      .i_p(s2_c[128*p +: 128]), .i_fu(s2_fu[6*p +: 6]), .i_fv(s2_fv[6*p +: 6]), .o_v(b_v[p]), .o_tg(b_tg[p]),
      .o_c(b_c[p]));
  end

  // M1-M3: the mip blend a + ((b - a) f >> 5), a the pixel's level 0 texel (acc), b its level 1 texel; f 0: b
  hdr_t              bh;
  logic              m1_v, m2_v;
  hdr_t              m1_h, m2_h;
  logic [PIPES-1:0]  m1_pv, m2_pv;
  logic [1:0]        m1_pi [PIPES], m2_pi [PIPES];
  logic [31:0]       acc [4];
  logic [7:0]        m1_a [PIPES][4], m2_a [PIPES][4], m2_hm [PIPES][4];
  logic signed [8:0] m1_d [PIPES][4];
  logic signed [10:0] m1_e [PIPES][4];
  logic [31:0]       ob [4], nob [4];
  logic              push;
  assign bh = hdr_t'(b_tg[0][TW-1:3]);

  always_ff @(posedge clk) begin
    m1_v <= rst ? 1'b0 : b_v[0];
    m1_h <= bh;
    for (int p = 0; p < PIPES; p++) begin
      logic [1:0]  i;
      logic [31:0] a;
      i = b_tg[p][1:0];
      a = acc[i];
      m1_pv[p] <= b_tg[p][2];
      m1_pi[p] <= i;
      for (int c = 0; c < 4; c++) begin
        logic signed [8:0] d;
        m1_a[p][c] <= bh.f == 5'd0 ? b_c[p][8*c +: 8] : a[8*c +: 8];
        d = $signed({1'b0, b_c[p][8*c +: 8]}) - $signed({1'b0, a[8*c +: 8]});
        m1_d[p][c] <= d;
        m1_e[p][c] <= x3d(d);
      end
    end
    for (int p = 0; p < PIPES; p++)
      if (b_v[0] && b_tg[p][2] && !bh.k) acc[b_tg[p][1:0]] <= b_c[p];
    m2_v  <= rst ? 1'b0 : m1_v;
    m2_h  <= m1_h;
    m2_pv <= m1_pv;
    m2_pi <= m1_pi;
    m2_a  <= m1_a;
    for (int p = 0; p < PIPES; p++)
      for (int c = 0; c < 4; c++) m2_hm[p][c] <= lm5(m1_d[p][c], m1_e[p][c], m1_h.f);
  end

  // M3: the request word
  always_comb begin
    nob = ob;
    for (int p = 0; p < PIPES; p++)
      if (m2_v && m2_pv[p] && (m2_h.k || m2_h.f == 5'd0))
        for (int c = 0; c < 4; c++) nob[m2_pi[p]][8*c +: 8] = m2_a[p][c] + m2_hm[p][c];
  end
  assign push = m2_v && m2_h.last;

  always_ff @(posedge clk)
    if (rst || push) ob <= '{default: '0};
    else ob <= nob;

  // the output: a register (FLG 0: the texel FIFO is the tev's , credits in tex_addr , RTL.md 4.7 ; o_rdy is not
  // looked at) or a FIFO of 2^FLG words w/ credits: i_rdy reserves a word for each request in flight
  logic take;
  if (FLG == 0) begin : g_or
    assign cok  = 1'b1;
    assign take = 1'b1;
    always_ff @(posedge clk) begin
      o_v   <= rst ? 1'b0 : push;
      o_ind <= m2_h.ind;
      o_d   <= {nob[3], nob[2], nob[1], nob[0]};
    end
  end else begin : g_of
    logic [FLG:0] cr;
    logic         ff;
    assign cok  = !cr[FLG];
    assign take = o_rdy;
    always_ff @(posedge clk)
      cr <= rst ? '0 : cr + (FLG+1)'(i_v && i_rdy && i_last) - (FLG+1)'(o_v && o_rdy);
    crl_fifo #(.W(129), .LG(FLG)) u_of (.clk, .rst, .push, .d({m2_h.ind, nob[3], nob[2], nob[1], nob[0]}),
      .full(ff), .pop(o_rdy), .v(o_v), .q({o_ind, o_d}));
  end

  assign itx_v = o_v && take && o_ind;
  always_comb
    for (int i = 0; i < 4; i++) itx_d[24*i +: 24] = {o_d[32*i+8 +: 8], o_d[32*i+16 +: 8], o_d[32*i+24 +: 8]};
endmodule
