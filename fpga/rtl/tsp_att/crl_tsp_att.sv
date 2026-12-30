// crl_tsp_att: the TSP's front (docs/fpga/RTL.md 6.3): spans -> quads with z, the fog z and the colours (a quad a
// clock) and the texture coordinates with the divide (a coordinate of a quad every PER clocks: 2 at DIV 2, the plan's
// 4 / DIV; 1 at DIV 4; 5 at DIV 1, whose one texcoord front takes 3 clocks for a task's planes, crl_tsp_att_tc). The
// bits are those of mdl_att_start + mdl_att_quad (fpga/model/mdl_pl.cpp) for the quad walk of mdl_tsp_span: the quads
// of a span with a mask bit, in qx order.
//   lookup  a span's prim gets a context (CTX of them: a prim's planes started for the tile): a hit, or the next one
//           round robin (when no queued span uses it) and a start job. Contexts are dropped at eot and last_batch,
//           a prim's at its last_prim (its setup slot may then be reused).
//   start   crl_tsp_att_start: the record from the setup store (4.1), the planes started (dsp), into the stores;
//           jobs overlap (the next one's reads while the last one's planes are in its pipe)
//   queue   SQ spans wait for their context, in order (the quads of a tile go out in the order of its spans: the
//           pe blends in that order)
//   issue   a span's quads, each max(entries, coordinates x PER) clocks: a quad entry (crl_tsp_att_quad; with
//           NCOL 1 a 2 colour prim takes 2) and a task per coordinate (crl_tsp_att_tc), against the credits of both
//   out     the quad stream (4.6) from crl_tsp_att_quad, the coordinate stream (4.7) from a FIFO
// A span with an empty mask (end of tile) gives one quad word w/ m 0 and eot. eot and last_prim ride on a span's last
// quad. The state port gives the fog type and the z texture op of each state slot: sm = fm when both, else m.
// Latency: a quad 6 clocks after its issue, its coordinates 21 (DIV 2); a span's first quad about 11 clocks after it
// is taken when its context is started; a start is 2 clocks a plane + about 5.
module crl_tsp_att #(
  parameter  int DIV    = 2,
  parameter  int NCOL   = 1,
  parameter  int NTC    = 8,
  parameter  int PR_LAT = 2,
  parameter  int CTX    = 8,
  parameter  int LG_SQ  = 3,
  parameter  int LG_CF  = 4,
  parameter  int TYW    = 5,
  parameter int CW     = $clog2(CTX),
  parameter int TW     = $clog2(NTC),
  parameter int NG     = 4 / DIV,
  parameter int NF     = (3 + NG - 1) / NG,
  parameter int P      = (3 + NF - 1) / NF,
  parameter int PER    = NG > P + NG - 2 ? (NG > P ? NG : P) : (P + NG - 2 > P ? P + NG - 2 : P)
) (
  input  logic          clk,
  input  logic          rst,
  // span stream (4.4): COMMANDS.md 6.5's item + slot + tile
  input  logic          sp_v,
  output logic          sp_rdy,
  input  logic [5:0]    sp_prim,
  input  logic [3:0]    sp_r,
  input  logic [63:0]   sp_mask,
  input  logic          sp_pez,
  input  logic          sp_lastb,
  input  logic          sp_eot,
  input  logic          sp_lastp,
  input  logic [63:0]   sp_fm,
  input  logic [1:0]    sp_slot,
  input  logic [4+TYW:0] sp_tile,
  // setup store read port (4.1)
  output logic          pr_re,
  output logic [5:0]    pr_slot,
  output logic [5:0]    pr_q,
  input  logic [127:0]  pr_d,
  // state port (4.2): BP_FOG0 + 3 (0xF1) and BP_ZTEX1 (0xF5) are kept
  input  logic          bp_v,
  input  logic [1:0]    bp_slot,
  input  logic [31:0]   bp_d,
  // quad stream (4.6)
  output logic          q_v,
  input  logic          q_rdy,
  output logic [5:0]    q_prim,
  output logic [1:0]    q_slot,
  output logic [3:0]    q_qx,
  output logic [3:0]    q_r,
  output logic [4+TYW:0] q_tile,
  output logic [3:0]    q_m,
  output logic [3:0]    q_fm,
  output logic [3:0]    q_sm,
  output logic          q_pez,
  output logic          q_eot,
  output logic          q_lastp,
  output logic [95:0]   q_z,
  output logic [143:0]  q_zf,
  output logic [255:0]  q_clr,
  // coordinate stream (4.7): tc[i][j] at (i * 2 + j) * 25
  output logic          c_v,
  input  logic          c_rdy,
  output logic [199:0]  c_tc,
  output logic [2:0]    c_idx,
  output logic          c_last,
  output logic [5:0]    c_prim,
  output logic [1:0]    c_slot,
  output logic [3:0]    c_sm,
  // RTL.md 4.16: no span in the input , the queue or the issue , no quad entry or coordinate task in flight
  output logic          idle
);
  // ------------------------------------------------------------------------------------------------ state
  logic [3:0] fogon, zt;
  always_ff @(posedge clk) begin
    if (rst) begin
      fogon <= '0;
      zt    <= '0;
    end else begin
      if (bp_v && bp_d[31:24] == 8'hF1) fogon[bp_slot] <= bp_d[23:21] != 3'd0;
      if (bp_v && bp_d[31:24] == 8'hF5) zt[bp_slot] <= bp_d[3:2] != 2'd0;
    end
  end

  // ------------------------------------------------------------------------------------------------ lookup
  typedef struct packed {
    logic [5:0]  prim;
    logic [3:0]  r;
    logic [63:0] mask;
    logic        pez;
    logic        lastb;
    logic        eot;
    logic        lastp;
    logic [63:0] fm;
    logic [1:0]  slot;
    logic [4+TYW:0] tile;
    logic        empty;
  } span_t;

  typedef struct packed {
    logic [5:0]    prim;
    logic [3:0]    r;
    logic [63:0]   mask;
    logic          pez;
    logic          eot;
    logic          lastp;
    logic [63:0]   fm;
    logic [1:0]    slot;
    logic [4+TYW:0] tile;
    logic          empty;
    logic [CW-1:0] ctx;
    logic [15:0]   qm;
    logic [3:0]    qx;
  } sq_t;

  // the input: crl_skid's slice inline (sp_rdy a flop, a parked word sd), its output ls w/ the tag matches lm of the
  // word it loads
  span_t          si, sd, ls, ln;
  logic           sd_v, l_v, l_rdy, l_ld;
  logic [CTX-1:0] lm;
  assign si = {sp_prim, sp_r, sp_mask, sp_pez, sp_lastb, sp_eot, sp_lastp, sp_fm, sp_slot, sp_tile, sp_mask == 64'd0};
  assign l_ld = l_rdy || !l_v;
  assign ln   = sd_v ? sd : si;

  logic [5:0]    tag [CTX];
  logic [CTX-1:0] vld, ready;
  // a context's users: its spans queued or issuing and its store reads in flight
  logic [5:0]    refc [CTX];
  logic [3:0]    refd [CTX];      // what the clock before's events add to it (-3 .. 3) , not in it yet
  logic          uq_v, ut_v;
  logic [CW-1:0] uq_ctx, ut_ctx;
  logic [CW-1:0] rr, hc, lc;
  logic          hit, empty, alloc, sq_full, j_rdy, acc, fin, vfree;
  logic [CW-1:0] fin_ctx;
  // the counters move two clocks late (from registered events , their sum in a register: refd); the victim's freedom is
  // from the clock before, w/ the late increment of a span that hit it then
  logic          inc_r, dec_r, vfree_r;
  logic [CW-1:0] inc_c, dec_c, vfree_c, u_c;
  logic [1:0]    u_n;
  logic          dn_v;
  logic [CW-1:0] dn_ctx;

  // lm: an alloc of the clock bypassed. A prim has one valid context at most: the hit is an OR
  always_ff @(posedge clk) begin
    if (rst) begin
      l_v    <= 1'b0;
      sd_v   <= 1'b0;
      sp_rdy <= 1'b1;
    end else if (l_ld) begin
      l_v    <= sd_v || sp_v && sp_rdy;
      sd_v   <= 1'b0;
      sp_rdy <= 1'b1;
    end else if (sp_v && sp_rdy) begin
      sd_v   <= 1'b1;
      sp_rdy <= 1'b0;
    end
    if (!l_ld && sp_v && sp_rdy) sd <= si;
    if (l_ld) begin
      ls <= ln;
      for (int c = 0; c < CTX; c++) lm[c] <= acc && alloc && rr == CW'(c) ? ls.prim == ln.prim : tag[c] == ln.prim;
    end
  end

  sq_t          s;
  logic         go, q_need, t_need, last_slot, last_q, ld, qe_full;
  logic         two_n, ntz_n;     // the next span's two , ntz
  logic [5:0]   nsl_n;            // and its nsl1
  always_comb begin
    hit = |(lm & vld);
    hc  = '0;
    for (int c = 0; c < CTX; c++) hc = hc | (lm[c] && vld[c] ? CW'(c) : CW'(0));
    empty = ls.empty;
    alloc = !empty && !hit;
    vfree = vfree_r && vfree_c == rr && !(inc_r && inc_c == rr);
    l_rdy = !sq_full && (empty || hit || (vfree && j_rdy));
    acc   = l_v && l_rdy;
    lc    = hit ? hc : rr;
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      vld   <= '0;
      ready <= '0;
      rr    <= '0;
      for (int c = 0; c < CTX; c++) begin
        refc[c] <= 6'd0;
        refd[c] <= 4'd0;
      end
    end else begin
      if (acc && alloc) begin
        tag[rr]   <= ls.prim;
        vld[rr]   <= 1'b1;
        ready[rr] <= 1'b0;
        rr        <= rr + 1'b1;
      end
      if (acc && (ls.eot || ls.lastb)) vld <= '0;
      else if (acc && !empty && ls.lastp) vld[lc] <= 1'b0;
      if (dn_v) ready[dn_ctx] <= 1'b1;
      // a context's count moves by -3 .. 3 a clock: the small sum first , into a register
      for (int c = 0; c < CTX; c++) begin
        refd[c] <= 4'(inc_r && inc_c == CW'(c)) + (u_c == CW'(c) ? 4'(u_n) : 4'd0) -
                   4'(dec_r && dec_c == CW'(c)) - 4'(uq_v && uq_ctx == CW'(c)) - 4'(ut_v && ut_ctx == CW'(c));
        refc[c] <= refc[c] + {{2{refd[c][3]}}, refd[c]};
      end
    end
    inc_r   <= !rst && acc && !empty;
    inc_c   <= lc;
    dec_r   <= !rst && fin;
    dec_c   <= fin_ctx;
    u_n     <= rst ? 2'd0 : 2'(go && q_need) + 2'(go && t_need);
    u_c     <= s.ctx;
    vfree_r <= refc[rr] == 6'd0 && refd[rr] == 4'd0 && !(inc_r && inc_c == rr);
    vfree_c <= rr;
  end

  // ------------------------------------------------------------------------------------------------ start
  logic          ew_v, ow_v, vw_v, tw_v, tv_v, mw_v;
  logic [3:0]    ew_p, ow_p, vw_p;
  logic [CW-1:0] ew_ctx, ow_ctx, vw_ctx, mw_ctx;
  logic [128:0]  ew_d;
  logic [127:0]  ow_d;
  logic [42:0]   vw_d;
  logic [CW+TW+1:0] tw_a, tv_a;
  logic [173:0]  tw_d;
  logic [43:0]   tv_d;
  logic [85:0]   mw_d;

  crl_tsp_att_start #(.NTC(NTC), .CTX(CTX), .PR_LAT(PR_LAT), .TYW(TYW)) st (
    .clk, .rst, .j_v(acc && alloc), .j_rdy, .j_prim(ls.prim), .j_ctx(rr), .j_tile(ls.tile), .pr_re, .pr_slot, .pr_q,
    .pr_d, .ew_v, .ow_v, .vw_v, .ew_p, .ow_p, .vw_p, .ew_ctx, .ow_ctx, .vw_ctx, .ew_d, .ow_d, .vw_d, .tw_v, .tw_a,
    .tw_d, .tv_v, .tv_a, .tv_d, .mw_v, .mw_ctx, .mw_d, .dn_v, .dn_ctx
  );

  // meta: {tk_t, tk_s, tca, tc0, ntex, ncol}, read when a span is issued
  logic [85:0] meta [CTX];
  always_ff @(posedge clk) if (mw_v) meta[mw_ctx] <= mw_d;

  // a span's quads (16 of 2x2), the first of them
  function automatic logic [15:0] quads(input logic [63:0] m);
    for (int q = 0; q < 16; q++) quads[q] = |{m[32 + q*2 +: 2], m[q*2 +: 2]};
  endfunction
  function automatic logic [3:0] ctz16(input logic [15:0] m);
    logic [3:0] r;
    r = 4'd0;
    for (int q = 15; q >= 0; q--)
      if (m[q]) r = 4'(q);
    return r;
  endfunction

  // ------------------------------------------------------------------------------------------------ queue
  logic sq_v, sq_pop;
  sq_t  sq;
  crl_tsp_att_mfifo #(.W($bits(sq_t)), .LG(LG_SQ), .ML(1'b1)) sqf (
    .clk, .rst, .push(acc),
    .d({ls.prim, ls.r, ls.mask, ls.pez, ls.eot, ls.lastp, ls.fm, ls.slot, ls.tile, ls.empty, lc,
        ls.empty ? 16'd0 : quads(ls.mask) & (quads(ls.mask) - 16'd1), ls.empty ? 4'd0 : ctz16(quads(ls.mask))}),
    .full(sq_full),
    .pop(sq_pop), .v(sq_v), .q(sq)
  );

  // ------------------------------------------------------------------------------------------------ issue
  // s: the span issuing (its first quad found as it was queued). A quad's slots: sc of max(entries, ntex x PER) (its
  // entries at 0 and 1 w/ two, its tasks every PER: ph 0 of coordinate tt). The flags are from registers (two: 2
  // entries, ntz: no coordinates, ntm1: the last coordinate, nsl1: the last slot) ; what go looks at
  // too, set w/ the slot they are for: q_need (an entry in this slot), t_need (a task), last_slot, last_q (the last quad)
  logic         s_v;
  logic [15:0]  qm;
  logic [3:0]   qx;
  logic [2:0]   ph;
  logic [5:0]   sc, nsl1;
  logic [1:0]   ncol;
  logic         two, ntz;
  logic [2:0]   ntm1;
  logic [3:0]   ntex;
  logic [85:0]  mrd;
  logic [79:0]  sm;
  logic [7:0]   tc0, tca;
  logic [31:0]  tks, tkt;
  logic [3:0]   m4, fm4, sm4;
  logic [1:0]   c0;
  logic [2:0]   tt;
  logic [LG_CF:0] cf_cnt;
  logic         cf_pop;


  assign {tkt, tks, tca, tc0} = sm;

  always_comb begin
    m4     = {s.mask[32 + qx*2 +: 2], s.mask[qx*2 +: 2]};
    fm4    = s.fm[qx*4 +: 4];
    sm4    = fogon[s.slot] && zt[s.slot] ? fm4 : m4;
    c0     = m4[0] ? 2'd0 : m4[1] ? 2'd1 : m4[2] ? 2'd2 : 2'd3;
    go     = s_v && !(q_need && qe_full) && !(t_need && cf_cnt[LG_CF]);
    fin    = go && last_slot && last_q && !s.empty;
    fin_ctx = s.ctx;
    // the next span: when none is issued or this one ends now
    ld     = sq_v && (sq.empty || ready[sq.ctx]) && (!s_v || (go && last_slot && last_q));
    sq_pop = ld;
    mrd    = meta[sq.ctx];
    two_n  = NCOL == 1 && !sq.empty && mrd[1:0] == 2'd2;
    ntz_n  = sq.empty || mrd[5:2] == 4'd0;
    // max(1 + two, ntex PER) - 1
    nsl_n  = sq.empty ? 6'd0 : 6'(mrd[5:2]) * 6'(PER) > 6'(NCOL == 1 && mrd[1:0] == 2'd2 ? 2 : 1) ?
             6'(mrd[5:2]) * 6'(PER) - 6'd1 : 6'(NCOL == 1 && mrd[1:0] == 2'd2 ? 1 : 0);
  end

  always_ff @(posedge clk) begin
    if (rst) s_v <= 1'b0;
    else if (ld) s_v <= 1'b1;
    else if (go && last_slot && last_q) s_v <= 1'b0;
    if (ld) begin
      s    <= sq;
      qm   <= sq.qm;
      qx   <= sq.qx;
      ph   <= 3'd0;
      tt   <= 3'd0;
      sc   <= 6'd0;
      ncol <= sq.empty ? 2'd0 : mrd[1:0];
      two  <= two_n;
      ntz  <= ntz_n;
      q_need    <= 1'b1;
      t_need    <= !ntz_n;
      last_slot <= !two_n && (ntz_n || (PER == 1 && mrd[5:2] == 4'd1));  // nsl_n 0
      last_q    <= sq.qm == 16'd0;
      ntex <= sq.empty ? 4'd0 : mrd[5:2];
      ntm1 <= 3'(mrd[5:2] - 4'd1);
      nsl1 <= nsl_n;
      sm   <= mrd[85:6];
    end else if (go) begin
      if (last_slot) begin
        ph <= 3'd0;
        tt <= 3'd0;
        sc <= 6'd0;
        qm <= qm & (qm - 16'd1);
        qx <= ctz16(qm);
        q_need    <= 1'b1;
        t_need    <= !ntz;
        last_slot <= nsl1 == 6'd0;
        last_q    <= (qm & (qm - 16'd1)) == 16'd0;
      end else begin
        sc <= sc + 6'd1;
        q_need    <= two && sc == 6'd0;
        t_need    <= !ntz && ph == 3'(PER - 1) && {1'b0, 3'(tt + 3'd1)} < ntex;
        last_slot <= sc + 6'd1 == nsl1;
        if (ph == 3'(PER - 1)) begin
          ph <= 3'd0;
          tt <= tt + 3'd1;
        end else ph <= ph + 3'd1;
      end
    end
  end

`ifndef SYNTHESIS
  // the flags are the slot's
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && s_v && (q_need != (sc == 6'd0 || (two && sc == 6'd1)) || last_slot != (sc == nsl1) ||
        t_need != (!ntz && ph == 3'd0 && {1'b0, tt} < ntex) || last_q != (qm == 16'd0)))
      $error("crl_tsp_att: a slot's flags");
  // refc and refd against the count the clock's events are in at once , the victim's freedom against that count's
  logic [5:0] refo [CTX];
  logic       vfo;
  always_ff @(posedge clk) begin
    vfo <= refo[rr] == 6'd0 && !(inc_r && inc_c == rr);
    if (seen && !rst && l_v && vfree_r && !vfo) $error("crl_tsp_att: a victim with users");
    for (int c = 0; c < CTX; c++) begin
      refo[c] <= rst ? 6'd0 : refo[c] + 6'(inc_r && inc_c == CW'(c)) + (u_c == CW'(c) ? 6'(u_n) : 6'd0) -
                 6'(dec_r && dec_c == CW'(c)) - 6'(uq_v && uq_ctx == CW'(c)) - 6'(ut_v && ut_ctx == CW'(c));
      if (seen && !rst && 6'(refc[c] + {{2{refd[c][3]}}, refd[c]}) != refo[c])
        $error("crl_tsp_att: a context's users");
    end
  end
`endif

  // quad entries: {ctx 5, pass, fin, qx, r, m, fm, sm, {pez, eot, lastp}, prim, slot, tile, ncol}
  crl_tsp_att_quad #(.NCOL(NCOL), .CTX(CTX), .TYW(TYW)) qd (
    .clk, .rst, .e_push(go && q_need),
    .e_d({5'(s.ctx), sc[0], sc[0] == two, qx, s.r, m4, fm4, sm4, {s.pez, s.eot && last_q, s.lastp && last_q}, s.prim,
          s.slot, s.tile, ncol}),
    .e_full(qe_full), .ew_v, .ow_v, .vw_v, .ew_p, .ow_p, .vw_p, .ew_ctx, .ow_ctx, .vw_ctx, .ew_d, .ow_d, .vw_d, .q_v,
    .q_rdy, .q_prim,
    .q_slot, .q_qx, .q_r, .q_tile, .q_m,
    .q_fm, .q_sm, .q_pez, .q_eot, .q_lastp, .q_z, .q_zf, .q_clr, .u_v(uq_v), .u_ctx(uq_ctx)
  );

  // texcoord tasks
  logic        c_push;
  logic [215:0] c_d, cq;
  logic         cf_full;
  crl_tsp_att_tc #(.DIV(DIV), .NTC(NTC), .CTX(CTX)) tcp (
    .clk, .rst, .t_v(go && t_need), .t_ctx(s.ctx), .t_t(tt), .t_qx(qx), .t_r(s.r), .t_c0(c0),
    .t_tks(tks[tt*4 +: 4]), .t_tkt(tkt[tt*4 +: 4]), .t_mode(tc0[tt] ? 2'd2 : tca[tt] ? 2'd1 : 2'd0),
    .t_last(tt == ntm1), .t_prim(s.prim), .t_slot(s.slot), .t_sm(sm4), .u_v(ut_v), .u_ctx(ut_ctx),
    .tw_v, .tw_a, .tw_d, .tv_v, .tv_a, .tv_d, .c_push, .c_d
  );

  // coordinate words, credits for the tasks in flight
  // the coordinates and their info (216 bits, M10K)
  crl_tsp_att_mfifo #(.W(216), .LG(LG_CF)) cf (
    .clk, .rst, .push(c_push), .d(c_d), .full(cf_full), .pop(cf_pop), .v(c_v), .q(cq)
  );
  assign cf_pop = c_v && c_rdy;
  assign {c_sm, c_slot, c_prim, c_last, c_idx, c_tc} = cq;
  always_ff @(posedge clk) begin
    if (rst) cf_cnt <= '0;
    else cf_cnt <= cf_cnt + (LG_CF + 1)'(go && t_need) - (LG_CF + 1)'(cf_pop);
  end

  // idle: the spans queued (sq_n) and the quads whose last entry was issued and not taken at q (q_n) counted
  logic [LG_SQ+1:0] sq_n;
  logic [4:0]       q_n;
  always_ff @(posedge clk) begin
    if (rst) begin
      sq_n <= '0;
      q_n  <= '0;
    end else begin
      sq_n <= sq_n + (LG_SQ + 2)'(acc) - (LG_SQ + 2)'(sq_pop);
      q_n  <= q_n + 5'(go && q_need && sc[0] == two) - 5'(q_v && q_rdy);
    end
  end
  assign idle = !l_v && !sd_v && sq_n == '0 && !s_v && q_n == 5'd0 && cf_cnt == '0;
endmodule
