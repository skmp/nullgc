// crl_tex_addr: texture requests and addresses (docs/fpga/RTL.md 6.4): the fetch plan of each quad (crl_tex_addr_plan:
// tev_fetch_plan's order, the ind_px chain), then per request the quad's LOD and the level pick (mdl_tex_lod,
// mdl_tex_pick), and per pixel and tap the wrap and the texel's lines (crl_tex_addr_px: mdl_tex_lin_pos / next,
// mdl_tex_wrap / wrap1, mdl_tex_addr), bit exact. The map state and level table come from the TEX words
// (crl_tex_addr_st, crl_tex_addr_lvl: mdl_tex_setup).
//
// In: the state port (4.2), the coordinate stream (4.7), the indirect texels itx (from tex_filt, never blocked: their
// place is taken at the request), credits cr_v (a word of the TEV's texel FIFO freed). Out: tap words (4.7), PIPES
// pixels of one request a word (pixel g PIPES + i on pipe i; a group of pixels w/o a mask bit is skipped, a request
// always has a word; trilinear's second level is the next word of the same pixels, k = 1), common part tp_c.
//
// A request: R0 (taken from the plan; the 4 rho differences), R1 .. R4 (rho max and leading one, the bits under it,
// biased and clamped lod, filter), R5 (pick, the level table read: l0 and l0 + 1 from the even / odd banks at once,
// the levels); E sends its words into the pixel pipes: P (the pixels' coordinates shifted to the level), then
// crl_tex_addr_px's stages A .. E. A request has a tag (16) from R0 to its last tap word: its coordinates (sq) and
// what the pixel stages need of it (the levels, the map) wait in small M10Ks read by the tag a stage will hold
// next (the read registered), so only tag, k and last travel. The map record is read where a stage needs it. The
// R stages share one enable, the pixel stages another (pen: the tap output moves or is empty). tex_l1's ready ends at
// pen: E's word goes to X (its pixels' coordinates shifted to the level) and on when e_rdy, a flop, is set, and the word X
// gave in the clock the pixel stages stop waits in pw_s (as crl_skid: no clock lost).
// Latency: 13 clocks from the plan's request to its first tap word; a request a clock through R; E a word a clock
// (bilinear: 2 words a request of 4 pixels, trilinear 4).
//
// Memories: M10K for the ones read a clock ahead (16 deep ones declared 32: yosys takes an M10K for a memory that
// fills 5% of its blocks, Quartus by ramstyle), MLAB for the map records' last fields.
module crl_tex_addr
  import crl_tex_addr_pkg::*;
#(
  parameter int PIPES   = 2,
  parameter int CREDITS = 32,
  parameter int RAM_SZ  = 24 * 1024 * 1024,
  parameter int TAGS    = 16  // tags in flight, at most 16 (a bench makes it less than the stages hold)
) (
  input  logic                  clk,
  input  logic                  rst,
  // state
  input  logic                  bp_v,
  input  logic                  bp_h,
  input  logic [1:0]            bp_slot,
  input  logic [31:0]           bp_d,
  // coordinates
  input  logic                  cd_v,
  output logic                  cd_rdy,
  input  logic [3:0][1:0][24:0] cd_tc,
  input  logic [2:0]            cd_i,
  input  logic                  cd_last,
  input  logic [5:0]            cd_prim,
  input  logic [1:0]            cd_slot,
  input  logic [3:0]            cd_sm,
  // indirect texels, credits
  input  logic                  itx_v,
  input  logic [3:0][23:0]      itx_d,
  input  logic                  cr_v,
  // taps
  output logic                  tp_v,
  input  logic                  tp_rdy,
  output tpc_t                  tp_c,
  output tpp_t [PIPES-1:0]      tp_p,
  output logic                  idle   // RTL.md 4.16: the plan idle , no request between R0 and its last tap word
);
  localparam int NG = 4 / PIPES;

  // ------------------------------------------------------------------------------------------------ state, plan
  logic [1:0]  ps_slot;
  logic [3:0]  ps_n, fld;
  logic [2:0]  ps_nind;
  logic [23:0] ps_iref;
  logic [15:0] ps_isc0, ps_isc1;
  logic [5:0]  ss_a;
  logic [6:0]  ss_ord;
  logic [20:0] ss_ic;
  logic [3:0]  mx_a;
  logic [71:0] mx_d;
  logic        rec_v, b_busy, lv_re;
  logic [4:0]  b_idx;
  logic [31:0] dirty;
  map_t        rec_d;
  logic [7:0]  lv_ae, lv_ao;
  lvl_t        lv_de, lv_do;

  logic                  rq_v /*verilator public_flat_rd*/;
  logic [2:0]            rq_mi /*verilator public_flat_rd*/;
  logic [1:0]            rq_slot /*verilator public_flat_rd*/;
  crl_tex_addr_st #(.RAM_SZ(RAM_SZ)) u_st (
    .clk(clk), .rst(rst), .bp_v(bp_v), .bp_h(bp_h), .bp_slot(bp_slot), .bp_d(bp_d), .ps_slot(ps_slot), .ps_n(ps_n),
    .ps_nind(ps_nind), .ps_iref(ps_iref), .ps_isc0(ps_isc0), .ps_isc1(ps_isc1), .ss_a(ss_a), .ss_ord(ss_ord),
    .ss_ic(ss_ic), .mx_a(mx_a), .mx_d(mx_d), .rec_v(rec_v), .rec_i(b_idx), .rec_d(rec_d), .dirty(dirty),
    .want_v(rq_v), .want_i({rq_slot, rq_mi}),
    .b_busy(b_busy), .fld(fld), .lv_re(lv_re), .lv_ae(lv_ae), .lv_ao(lv_ao), .lv_de(lv_de), .lv_do(lv_do)
  );

  // the requests (the bench reads them)
  logic                  rq_take /*verilator public_flat_rd*/;
  logic                  rq_ind /*verilator public_flat_rd*/;
  logic [3:0]            rq_mask /*verilator public_flat_rd*/;
  logic [3:0][1:0][24:0] rq_st /*verilator public_flat_rd*/;
  logic [4:0]            rq_nx;
  logic                  pl_idle;

  crl_tex_addr_plan #(.CREDITS(CREDITS)) u_plan (
    .clk(clk), .rst(rst), .cd_v(cd_v), .cd_rdy(cd_rdy), .cd_tc(cd_tc), .cd_i(cd_i), .cd_last(cd_last),
    .cd_prim(cd_prim), .cd_slot(cd_slot), .cd_sm(cd_sm), .itx_v(itx_v), .itx_d(itx_d), .cr_v(cr_v),
    .ps_slot(ps_slot), .ps_n(ps_n), .ps_nind(ps_nind), .ps_iref(ps_iref), .ps_isc0(ps_isc0), .ps_isc1(ps_isc1),
    .ss_a(ss_a), .ss_ord(ss_ord), .ss_ic(ss_ic), .mx_a(mx_a), .mx_d(mx_d), .rq_v(rq_v), .rq_take(rq_take),
    .rq_mi(rq_mi), .rq_slot(rq_slot), .rq_ind(rq_ind), .rq_mask(rq_mask), .rq_st(rq_st), .rq_nx(rq_nx), .idle(pl_idle)
  );

  // ------------------------------------------------------------------------------------------------ map records
  // read where they are used: R0 the diagonal, R2 the lod and mip fields (M10K, read a clock ahead; the mip
  // fields kept to R4), E the rest
  typedef struct packed {
    logic [7:0] bias;
    logic       mag, lmin;
    logic [7:0] minlod, maxlod;
    logic [5:0] mp;
  } rld_t;
  typedef struct packed {
    logic       ok;
    logic [3:0] fmt;
    logic       tm, keep;
    logic [1:0] ws, wt;
  } rwd_t;
  (* ramstyle = "M10K" *) rld_t       rc_ld [32];
  always_ff @(posedge clk)
    if (rec_v) begin
      rc_ld[b_idx] <= '{rec_d.bias, rec_d.mag, rec_d.min[2], rec_d.minlod, rec_d.maxlod, {rec_d.min[1:0], rec_d.nlev}};
    end

  // ------------------------------------------------------------------------------------------------ R0: take
  // rho1: |a - b| (26 bits; ~d below 0) >> sh, saturated at 2^21 (the map's diag picks the operands)
  function automatic logic [21:0] rho1(input logic [24:0] a, input logic [24:0] b, input logic sh);
    logic [25:0] d, m;
    d = 26'($signed(a)) - 26'($signed(b));
    m = (d[25] ? ~d : d) >> sh;
    return m[25:21] != 5'd0 ? 22'h200000 : m[21:0];
  endfunction

  logic        ren, acc, fr, rcw, e_v, wlast;
  logic        e_rdy;
  logic        busy0 /*verilator public_flat_rd*/;   // the request's map is dirty or being built
  logic        diag, dg_n;
  logic [4:0]  mr_a;
  logic [3:0]  tg_w;
  // the tags in flight: taken and gone counted a clock late, from registers. The take not counted yet is one at most: the limit is one lower, a <
  // (tg_n steps over the limit when that take lands), and idle looks at it; a late gone only keeps the tag longer
  logic [4:0]  tg_n;
  logic        acc_q, fr_q;
  assign idle = pl_idle && tg_n == 5'd0 && !acc_q;
  // the diagonal in an MLAB of its own: as an array read into diag quartus made it an M10K , whose late output was in
  // front of the rho differences. A read in the clock of the record's write (any value) is not used: rcw
  crl_mlab #(.W(1), .D(32)) u_dg (.clk(clk), .we(rec_v), .wa(b_idx), .wd(rec_d.diag), .ra(rq_nx), .rd(dg_n));
  assign mr_a    = rq_v ? {rq_slot, rq_mi} : 5'd0;
  // the request's map is dirty, being built or its record written a clock ago (diag is a clock behind)
  assign busy0   = dirty[mr_a] || ((b_busy || rcw) && b_idx == mr_a);
  assign rq_take = acc;
  always_ff @(posedge clk) begin
    diag <= dg_n;           // registered: it picks the rho operands of 100 bits
    rcw  <= rec_v;
  end

  // the request along R
  typedef struct packed {
    logic [1:0] slot;
    logic [2:0] mi;
    logic       ind;
    logic [3:0] mask;
    logic [3:0] tag;
  } rq_t;

  rq_t         q1, q2, q3, q4, q5;
  logic        v1, v2, v3, v4, v5;
  assign acc     = rq_v && ren && !busy0 && tg_n < 5'(TAGS - 1);
  logic [21:0] rh [4];
  logic [21:0] m012, m232;
  logic [4:0]  e3, f3;
  logic signed [10:0] lod4;
  logic        lin4, lin5;

  // R2: the larger of each pair; the largest's leading one (the OR's: 0 as 1, the same e, f)
  logic [21:0] c_m01, c_m23;
  logic [4:0]  c_e, e2, c_f;
  assign c_m01 = rh[0] > rh[1] ? rh[0] : rh[1];
  assign c_m23 = rh[2] > rh[3] ? rh[2] : rh[3];
  always_comb begin
    logic [21:0] mo;
    mo  = rh[0] | rh[1] | rh[2] | rh[3];
    c_e = '0;
    for (int i = 0; i < 22; i++)
      if (mo[i]) c_e = 5'(i);
  end

  // R3: the largest, the 5 bits under its leading one
  always_comb begin
    logic [21:0] mx;
    logic [26:0] t;
    mx  = m012 > m232 ? m012 : m232;
    t   = {mx, 5'd0} >> e2;
    c_f = t[4:0];
  end

  // R4: lod (1/32, biased, -1 .. 320), the filter, min then max lod (max wins): the map's lod fields read at R2 for
  // R3, the bias - 224 and the limits ready; the lod's compares side by side
  rld_t               ld2;
  logic signed [11:0] bs3, lmin3, lmax3;
  logic               mag3, lmn3, mn320, mx320, mnx3;
  logic signed [10:0] c_lm;
  logic               c_lin;
  logic [5:0]         mp3;
  always_ff @(posedge clk) ld2 <= rc_ld[ren ? {q1.slot, q1.mi} : {q2.slot, q2.mi}];
  always_comb begin
    logic signed [11:0] l;
    logic               lo, hi, ltn, gtx;
    l   = 12'(signed'({2'b0, e3, f3})) + bs3;
    lo  = l < -12'sd1;
    hi  = l > 12'sd320;
    // the clamped lod against min (>= 0) and max
    ltn = lo || (hi ? mn320 : l < lmin3);
    gtx = ltn ? mnx3 : !lo && (hi ? mx320 : l > lmax3);
    c_lin = l < 12'sd0 ? mag3 : lmn3;
    c_lm  = gtx ? 11'(lmax3) : ltn ? 11'(lmin3) : lo ? -11'sd1 : hi ? 11'sd320 : 11'(l);
  end

  // R5: the levels (mdl_tex_pick): nearest mip rounds, linear mip has a fraction unless at the top; the level
  // table read (l0 and l0 + 1 from the even / odd banks at once), its data is R5's
  logic [5:0] mp4;   // registered at R4
  logic [3:0] c_l0, top, l05;
  logic [4:0] c_mf, f5;
  logic [5:0] c_r;
  assign top = mp4[3:0] - 4'd1;
  assign c_r = 6'((lod4 + 11'sd16) >>> 5);
  always_comb begin
    c_l0 = '0;
    c_mf = '0;
    if (mp4[5:4] != 2'd0 && lod4 > 0) begin
      if (mp4[5:4] == 2'd1) c_l0 = c_r > 6'(top) ? top : 4'(c_r);
      else if (lod4[9:5] >= 5'(top)) c_l0 = top;
      else begin
        c_l0 = 4'(lod4[9:5]);
        c_mf = lod4[4:0];
      end
    end
  end
  assign lv_re = ren;
  assign lv_ae = {q4.slot, q4.mi, 3'((c_l0 + 4'd1) >> 1)};
  assign lv_ao = {q4.slot, q4.mi, 3'(c_l0 >> 1)};

  always_ff @(posedge clk) begin
    if (acc) tg_w <= tg_w + 4'd1;
    acc_q <= acc;
    fr_q  <= fr;
    tg_n  <= tg_n + 5'(acc_q) - 5'(fr_q);
    if (ren) begin
      v1      <= acc;
      q1.slot <= rq_slot;
      q1.mi   <= rq_mi;
      q1.ind  <= rq_ind;
      q1.mask <= rq_mask;
      q1.tag  <= tg_w;
      for (int k = 0; k < 2; k++) begin
        rh[2 * k]     <= rho1(diag ? rq_st[3][k] : rq_st[1][k], rq_st[0][k], 1'b0);
        rh[2 * k + 1] <= rho1(rq_st[2][k], diag ? rq_st[1][k] : rq_st[0][k], fld[rq_slot]);
      end
      // R2 .. R5
      v2   <= v1;
      q2   <= q1;
      m012 <= c_m01;
      m232 <= c_m23;
      e2   <= c_e;
      v3   <= v2;
      q3   <= q2;
      e3   <= e2;
      f3   <= c_f;
      bs3   <= 12'(signed'(ld2.bias)) - 12'sd224;
      lmin3 <= 12'({ld2.minlod, 1'b0});
      lmax3 <= 12'({ld2.maxlod, 1'b0});
      mn320 <= {ld2.minlod, 1'b0} > 9'd320;
      mx320 <= {ld2.maxlod, 1'b0} < 9'd320;
      mnx3  <= ld2.minlod > ld2.maxlod;
      mag3  <= ld2.mag;
      lmn3  <= ld2.lmin;
      mp3   <= ld2.mp;
      mp4   <= mp3;
      v4   <= v3;
      q4   <= q3;
      lod4 <= c_lm;
      lin4 <= c_lin;
      v5   <= v4;
      q5   <= q4;
      lin5 <= lin4;
      l05  <= c_l0;
      f5   <= c_mf;
    end
    if (rst) begin
      tg_w <= '0;
      tg_n <= '0;
      acc_q <= 1'b0;
      fr_q <= 1'b0;
      v1   <= 1'b0;
      v2   <= 1'b0;
      v3   <= 1'b0;
      v4   <= 1'b0;
      v5   <= 1'b0;
    end
  end

  // ------------------------------------------------------------------------------------------------ E: words
  logic          pen, e_k, e_take, e_go, e_ok, e_lin;
  logic [3:0]    e_tag, e_l0, e_mask;
  logic [4:0]    e_f;
  logic [1:0]    e_ws, e_wt;
  logic [10:0]   e_n0w, e_n0h;
  logic [NG-1:0] e_rem, gm, lo1, n_rem;
  logic          n_k, n_lst;
  logic [4:0]    n_f;
  logic [1:0]    g, g_n;
  rwd_t          wd5;
  lvl_t          l0d, l1d;
  // the map's last fields , read a stage ahead (an array in here , read in R5 , was 400 registers and their mux in front of
  // the contexts' RAMs)
  rwd_t          wd4, rec_w;
  assign rec_w = '{rec_d.ok, rec_d.fmt, rec_d.tm, rec_d.keep, rec_d.ws, rec_d.wt};
  crl_mlab #(.W($bits(rwd_t)), .D(32)) u_wd (
    .clk(clk), .we(rec_v), .wa(b_idx), .wd(rec_w), .ra({q4.slot, q4.mi}), .rd(wd4)
  );
  always_ff @(posedge clk) if (ren) wd5 <= wd4;
  assign l0d = l05[0] ? lv_do : lv_de;
  assign l1d = l05[0] ? lv_de : lv_do;
  always_comb begin
    for (int i = 0; i < NG; i++) gm[i] = q5.mask[i * PIPES +: PIPES] != '0;
    lo1 = e_rem & (e_rem - NG'(1));
    // the word after this one: its pixels, k, f; wlast is registered from them
    n_rem = e_rem;
    n_k   = e_k;
    n_f   = e_f;
    if (e_take) begin
      n_rem = wd5.ok && gm != '0 ? gm : NG'(1);
      n_k   = 1'b0;
      n_f   = wd5.ok ? f5 : 5'd0;
    end else if (e_go) begin
      n_k = e_f != 5'd0 && !e_k;
      if (!n_k) n_rem = lo1;
    end
    n_lst = (n_rem & (n_rem - NG'(1))) == '0 && (n_k || n_f == 5'd0);
    // the word's group: e_rem's lowest , registered w/ it (g: the pixel stage's coordinate mux)
    g_n = '0;
    for (int i = NG - 1; i >= 0; i--)
      if (n_rem[i]) g_n = 2'(i);
  end
  assign e_go   = e_v && e_rdy;
  assign e_take = v5 && (!e_v || (e_go && wlast));
  assign ren    = !v5 || e_take;

  // the coordinates of a request by tag (M10K), read as E takes it and held
  logic [3:0][1:0][24:0] sq_d;
  (* ramstyle = "M10K" *) logic [3:0][1:0][24:0] sq [16];
  always_ff @(posedge clk) begin
    if (acc) sq[tg_w] <= rq_st;
    if (e_take) sq_d <= sq[q5.tag];
  end

  always_ff @(posedge clk) begin
    e_rem <= n_rem;
    g     <= g_n;
    e_k   <= n_k;
    e_f   <= n_f;
    wlast <= n_lst;
    if (e_take) begin
      e_tag  <= q5.tag;
      e_mask <= q5.mask;
      e_ok   <= wd5.ok;
      e_lin  <= lin5;
      e_l0   <= l05;
      e_ws   <= wd5.ws;
      e_wt   <= wd5.wt;
      e_n0w  <= {1'b0, l0d.wm1} + 11'd1;
      e_n0h  <= {1'b0, l0d.hm1} + 11'd1;
    end
    if (e_take) e_v <= 1'b1;
    else if (e_go && wlast) e_v <= 1'b0;
    if (rst) e_v <= 1'b0;
  end

`ifndef SYNTHESIS
  logic [31:0] dg_s;  // the records' diagonals
  rwd_t        wd_s [32];
  always_ff @(posedge clk)
    if (rec_v) begin
      dg_s[b_idx] <= rec_d.diag;
      wd_s[b_idx] <= rec_w;
    end
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  // the tag's coordinates stand as long as E holds it, a request's diagonal is its map's
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen) begin
      if (e_v && sq_d != sq[e_tag]) $error("crl_tex_addr: E's coordinates changed");
      if (acc && diag != dg_s[mr_a]) $error("crl_tex_addr: a request's diagonal");
      if (e_take && wd5 != wd_s[{q5.slot, q5.mi}]) $error("crl_tex_addr: a request's map fields");
      // what a stage holds of its tag is what the tag's RAM word says
      if (sv[0] && yb != cx_b[{1'b0, stg[0]}] || sv[1] && yc != cx_c[{1'b0, stg[1]}] || sv[2] && ye != cx_e[{1'b0, stg[2]}] ||
          sv[5] && xo != cx_o[{1'b0, stg[5]}])
        $error("crl_tex_addr: a stage's context");
    end
`endif

  // what the pixel stages read of a request, by tag (written as it enters E): both levels (0: l0, 1: l0 + 1)
  typedef struct packed {
    logic [9:0] wm0, hm0, wm1, hm1;
    logic [1:0] ws, wt;
  } cxb_t;
  typedef struct packed {
    logic       wl3, hl3;
    logic [8:0] p0, p1;
  } cxc_t;
  typedef struct packed {
    logic [20:0] a0, a1;
    logic [14:0] b0, b1;
    logic        tm, two;
  } cxe_t;
  typedef struct packed {
    logic [1:0] slot;
    logic [2:0] mi;
    logic       ind;
    logic [3:0] l0;
    logic       ok0, ok1, lin;
    logic [4:0] f;
    logic [3:0] fmt;
    logic       tm, two, keep, wl3;
  } cxo_t;
  (* ramstyle = "M10K" *) cxb_t cx_b [32];
  (* ramstyle = "M10K" *) cxc_t cx_c [32];
  (* ramstyle = "M10K" *) cxe_t cx_e [32];
  (* ramstyle = "M10K" *) cxo_t cx_o [32];
  logic [3:0] fmt5;
  assign fmt5 = wd5.fmt;
  always_ff @(posedge clk)
    if (e_take) begin
      cx_b[{1'b0, q5.tag}] <= '{l0d.wm1, l0d.hm1, l1d.wm1, l1d.hm1, wd5.ws, wd5.wt};
      cx_c[{1'b0, q5.tag}] <= '{fmt_wl3(fmt5), fmt_hl3(fmt5), l0d.p, l1d.p};
      cx_e[{1'b0, q5.tag}] <= '{l0d.a, l1d.a, l0d.b, l1d.b, wd5.tm, fmt5 == 4'd6};
      cx_o[{1'b0, q5.tag}] <= '{q5.slot, q5.mi, q5.ind, l05, wd5.ok && l0d.ok, wd5.ok && l1d.ok, lin5, wd5.ok ? f5 : 5'd0,
                        fmt5, wd5.tm, fmt5 == 4'd6, wd5.keep, fmt_wl3(fmt5)};
    end

  // ------------------------------------------------------------------------------------------------ pixels
  // stages P (the pixels' coordinates read), A .. E: valid, tag, k, last
  logic       sv [6];
  logic [3:0] stg [6];
  logic       sk [6], sl [6];
  assign pen  = !sv[5] || tp_rdy;
  assign tp_v = sv[5];
  assign fr   = sv[5] && tp_rdy && sl[5];

  // E's word , with its pixels' coordinates (>> 1, >> l0) and what stage A needs of the request ; registered (X: the shift is
  // long , the mux of the next two is kept off it) ; the one waiting (pw_s , one is there when e_rdy is low) ; stage P's
  typedef struct packed {
    logic [3:0]              tag;
    logic                    k, last, lin;
    logic [1:0]              ws, wt;
    logic [10:0]             n0w, n0h;
    logic [PIPES-1:0][19:0]  s, t;
    logic [PIPES-1:0]        pv;
    logic [PIPES-1:0][1:0]   px;
  } pw_t;
  pw_t  pw_e, pw_x, pw_s, pw_n, pw_p;
  logic x_v;
  assign pw_n = e_rdy ? pw_x : pw_s;
  always_ff @(posedge clk) begin
    if (e_rdy) begin
      pw_x <= pw_e;
      pw_s <= pw_x;
    end
    if (pen) pw_p <= pw_n;
    x_v   <= !rst && (e_rdy ? e_v : x_v);
    e_rdy <= rst || pen || (e_rdy && !x_v);
  end
  always_ff @(posedge clk) begin
    // (the valids w/o an enable: the reset in it was a level more behind tex_l1's ready)
    sv[0] <= !rst && (pen ? x_v || !e_rdy : sv[0]);
    for (int i = 1; i < 6; i++) sv[i] <= !rst && (pen ? sv[i - 1] : sv[i]);
    if (pen)
      for (int i = 1; i < 6; i++) begin
        stg[i] <= stg[i - 1];
        sk[i]  <= sk[i - 1];
        sl[i]  <= sl[i - 1];
      end
  end
  assign stg[0] = pw_p.tag;
  assign sk[0]  = pw_p.k;
  assign sl[0]  = pw_p.last;

  // the context of the word entering each stage, read as it enters by its tag and held (all pipes; pen is the reads'
  // enable and not in their addresses): B the word's level size and wraps, C the block shape and blocks a row (D's: C's,
  // a stage on), E the line bases (tmem a, b; ram a, a + 1: read a stage earlier, the + 1 from registers); the output's
  // from cx_o
  cxb_t        yb;
  cxc_t        yc;
  cxe_t        ye;
  cxo_t        xo;
  always_ff @(posedge clk)
    if (pen) begin
      yb <= cx_b[{1'b0, pw_n.tag}];
      yc <= cx_c[{1'b0, stg[0]}];
      ye <= cx_e[{1'b0, stg[1]}];
      xo <= cx_o[{1'b0, stg[4]}];
    end

  logic [9:0]  b_wm1, b_hm1;
  logic [10:0] b_w, b_h;
  logic [1:0]  b_ws, b_wt;
  logic        c_wl3, c_hl3, d_tm, d_two, e_tm, e_two;
  logic [8:0]  c_p, d_p;
  logic [20:0] d_a, e_a, e_a2;
  logic [14:0] d_b;
  always_ff @(posedge clk)
    if (pen) begin
      b_wm1 <= sk[0] ? yb.wm1 : yb.wm0;
      b_hm1 <= sk[0] ? yb.hm1 : yb.hm0;
      b_w   <= {1'b0, sk[0] ? yb.wm1 : yb.wm0} + 11'd1;
      b_h   <= {1'b0, sk[0] ? yb.hm1 : yb.hm0} + 11'd1;
      b_ws  <= yb.ws;
      b_wt  <= yb.wt;
      c_wl3 <= yc.wl3;
      c_hl3 <= yc.hl3;
      c_p   <= sk[1] ? yc.p1 : yc.p0;
      d_p   <= c_p;
      d_a   <= sk[2] ? ye.a1 : ye.a0;
      d_b   <= sk[2] ? ye.b1 : ye.b0;
      d_tm  <= ye.tm;
      d_two <= ye.two;
      e_a   <= d_a;
      e_a2  <= d_tm ? 21'(d_b) : d_a + 21'd1;
      e_tm  <= d_tm;
      e_two <= d_two;
    end

  // the tap word's common part
  always_comb begin
    tp_c.slot = xo.slot;
    tp_c.mi   = xo.mi;
    tp_c.ind  = xo.ind;
    tp_c.last = sl[5];
    tp_c.k    = sk[5];
    tp_c.lv   = xo.l0 + 4'(sk[5]);
    tp_c.ok   = sk[5] ? xo.ok1 : xo.ok0;
    tp_c.lin  = xo.lin;
    tp_c.f    = xo.f;
    tp_c.fmt  = xo.fmt;
    tp_c.tm   = xo.tm;
    tp_c.two  = xo.two;
    tp_c.keep = xo.keep;
  end

  // E's word (its pixels in g_px)
  assign pw_e.tag  = e_tag;
  assign pw_e.k    = e_k;
  assign pw_e.last = wlast;
  assign pw_e.lin  = e_lin;
  assign pw_e.ws   = e_ws;
  assign pw_e.wt   = e_wt;
  assign pw_e.n0w  = e_n0w;
  assign pw_e.n0h  = e_n0h;

  // h = st >> 1 >> l0 as crl_tex_addr_px takes it: {h < 0, h >> 18 == 0, h[17:0]}
  function automatic logic [19:0] lvsh(input logic [24:0] st, input logic [3:0] l);
    logic [23:0] x, h;
    logic [5:0]  hb;
    x  = st[24:1];
    h  = 24'($signed(x) >>> l);
    hb = x[23:18] >> l;
    return {x[23], !x[23] && hb == 6'd0, h[17:0]};
  endfunction

  // a pixel's coordinates by a case (sv2v's packed index sq_d[px] is a multiply by 50 , a DSP in quartus)
  function automatic logic [1:0][24:0] sqpx(input logic [3:0][1:0][24:0] d, input logic [1:0] p);
    case (p)
      2'd0: return d[0];
      2'd1: return d[1];
      2'd2: return d[2];
      default: return d[3];
    endcase
  endfunction
  genvar gv_i;
  generate
  for (gv_i = 0; gv_i < PIPES; gv_i++) begin : g_px
    logic [1:0]       px;
    logic [1:0][24:0] st;
    assign px = 2'(int'(g) * PIPES + gv_i);
    assign st = sqpx(sq_d, px);
    assign pw_e.s[gv_i]  = lvsh(st[0], e_l0);
    assign pw_e.t[gv_i]  = lvsh(st[1], e_l0);
    assign pw_e.pv[gv_i] = e_ok && e_mask[px];
    assign pw_e.px[gv_i] = px;
    crl_tex_addr_px u_px (
      .clk(clk), .en(pen), .s(pw_p.s[gv_i]), .t(pw_p.t[gv_i]), .pv(pw_p.pv[gv_i]), .px(pw_p.px[gv_i]), .k(sk[0]),
      .lin(pw_p.lin), .ws(pw_p.ws), .wt(pw_p.wt), .n0w(pw_p.n0w), .n0h(pw_p.n0h),
      .b_wm1(b_wm1), .b_w(b_w), .b_hm1(b_hm1), .b_h(b_h), .b_ws(b_ws), .b_wt(b_wt), .c_wl3(c_wl3), .c_hl3(c_hl3),
      .c_p(c_p), .d_p(d_p), .e_a(e_a), .e_a2(e_a2), .e_tm(e_tm), .e_two(e_two), .o_wl3(xo.wl3), .o(tp_p[gv_i])
    );
  end
  endgenerate
endmodule
