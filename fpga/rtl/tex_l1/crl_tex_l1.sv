// crl_tex_l1: the r0 texture L1 (docs/fpga/RTL.md 6.5, CACHES.md 6): 32 KB, 2-way, 32-byte lines (one GX block),
// 8 data banks, 4 tag banks, a lookahead queue and DDR3 line fills. Not GameCube exact: what it must keep is the
// data, the bytes of each line as mdl_tex.cpp line_rd gives them (memory at fill time, a kept line across a range
// invalidate) and the order. After polly2-rtl polly2-core/rtl/tsp/tex/tex_fetch4_ob.sv and tex_cache_4p_1c.sv (a
// request queue whose misses are issued at once, hits behind misses served, results in order), rebuilt around a
// tag pass that runs ahead of the data (tags at entry, data writes at the head).
//
// In: tap words (RTL.md 4.7), PX pixels x 4 taps: tap valid tv, per tap the line a (guest pa >> 5 or tmem offset
// >> 5, space tm), the RGBA8 second line a2, the texel index n in its block (n, with fmt, picks the 8-byte group:
// 4 bit n >> 4, 8 bit n >> 3, 16 bit / RGBA8 n >> 2, CMPR (n[5], n[2])), the map's keep, two (RGBA8) and a payload
// pl passed through. Out: a word a pass in tap order: the group (64 bits, DDR3 byte order: byte j at bits 8j) of
// each tap's line holding its texel, the input's fields; RGBA8 words come out twice, o_hi 0 the a groups, 1 the a2
// groups. Guest RAM lines are byte reversed in DDR3 unless guest_fwd (COMMANDS.md 3.3): the group taken is then
// 3 - g, its bytes reversed (tex_filt swaps them back). TMEM lines are in guest order.
//
// Invalidate: inv_kind as mdl_tc_drop (0 RAM, 1 TMEM, 2 all, 3 RAM lines over [inv_lo, inv_hi) w/o keep, the kept
// ones stale, 4 the stale ones), taken while inv_rdy (the tag side idle); taps wait while inv_v is up. idle: nothing
// in flight (a copy waits for it before it writes memory).
//
// Order: the cache state and the groups equal the model's (mdl_tex.cpp fetch: tap by tap, a then a2, every tap)
// when an RGBA8 word's sets hold a lines only or a2 lines only (guest RAM: a2 = a + 1, the a lines of one parity),
// or each tap's a2 is in its a's set and no two a lines share one (TMEM w/ the odd lines a multiple of 16 KB from
// the even ones); RTL.md 6.5. A word w/ two lines in one set runs its passes w/o dedup (each tap its own tag op, in
// tap order per set); otherwise a pass's lines go once (repeats of the one line of a set don't change it).
//
// Rates: a pass a clock when its distinct lines fall in distinct tag banks (a round) and its groups in distinct data
// banks; a round a clock more a bank conflict (crl_tex_l1_tag's hb; tex_l1 --rate). The fill credits come back 2
// clocks after a round's issue: NFILL 8 keeps all-hit rounds of 4 lines at a clock. Hit latency 9 clocks from the
// accept to the output word (W, P, tag read, T1, T2, queue write, H load, bank read, O). Misses: NFILL lines in
// flight, the ring slots reserved by the round that misses; the queue (QD rounds) keeps hits flowing behind them.
module crl_tex_l1 #(
  parameter  int PX    = 2,
  parameter  int PLW   = 64,
  parameter  int KB    = 32,
  parameter  int WAYS  = 2,
  parameter  int BANKS = 8,
  parameter  int NFILL = 8,
  parameter  int QD    = 32,
  parameter int NS    = PX * 4,
  parameter int SL    = $clog2(NS),
  parameter int LA    = 21,
  parameter int SB    = $clog2(KB * 1024 / 32 / 2),
  parameter int NFL   = $clog2(NFILL),
  parameter int QA    = $clog2(QD),
  parameter int SF    = SB + 4 + SL,
  parameter int EW    = NS * SF + 7,
  parameter int PW    = NS + NS * 6 + 7 + PLW
) (
  input  logic                    clk,
  input  logic                    rst,
  input  logic [31:0]             guest_top,
  input  logic                    guest_fwd,
  input  logic [31:0]             tmem_base,
  // taps
  input  logic                    t_v,
  output logic                    t_rdy,
  input  logic [NS-1:0]           t_tv,
  input  logic                    t_tm,
  input  logic                    t_two,
  input  logic                    t_keep,
  input  logic [3:0]              t_fmt,
  input  logic [NS-1:0][LA-1:0]   t_a,
  input  logic [NS-1:0][LA-1:0]   t_a2,
  input  logic [NS-1:0][5:0]      t_n,
  input  logic [PLW-1:0]          t_pl,
  // invalidate
  input  logic                    inv_v,
  output logic                    inv_rdy,
  input  logic [2:0]              inv_kind,
  input  logic [31:0]             inv_lo,
  input  logic [31:0]             inv_hi,
  output logic                    idle,
  // memory
  output logic                    m_rd,
  output logic [31:0]             m_a,
  output logic [7:0]              m_n,
  input  logic                    m_wait,
  input  logic                    m_rv,
  input  logic [127:0]            m_rd_d,
  // texel groups
  output logic                    o_v,
  input  logic                    o_rdy,
  output logic [NS-1:0][63:0]     o_d,
  output logic                    o_hi,
  output logic [NS-1:0]           o_tv,
  output logic                    o_tm,
  output logic                    o_two,
  output logic                    o_keep,
  output logic [3:0]              o_fmt,
  output logic [NS-1:0][5:0]      o_n,
  output logic [PLW-1:0]          o_pl
);
  // the group of a tap's texel (COMMANDS.md 10.1 block tiling) , DDR3 order
  logic [NS-1:0][1:0] pg;
  always_comb begin
    for (int s = 0; s < NS; s++) begin
      logic [1:0] g;
      case (t_fmt)
        4'd0, 4'd8: g = t_n[s][5:4];
        4'd1, 4'd2, 4'd9: g = t_n[s][4:3];
        4'd14: g = {t_n[s][5], t_n[s][2]};
        default: g = t_n[s][3:2];
      endcase
      pg[s] = t_tm || guest_fwd ? g : ~g;
    end
  end

  // payload: every field but the addresses , one a word , popped with its last output word ; written a clock after
  // the accept (pq_*: t_go doesn't reach the FIFO , the output is 9 clocks away)
  logic          p_v, p_pop, t_go, tg_rdy, pq_v;
  logic [PW-1:0] p_q, pq_d;
  logic [QA:0]   p_cnt;
  // pn: payload words held and the one in pq (a counter , not the FIFO's pointer difference: t_rdy stays shallow)
  logic [QA:0] pn;
  // room for one more: pn and pq_v never pass QD (a power of 2: no adder on t_rdy's way)
  logic        t_ok;
  assign t_ok  = QD == (1 << QA) ? !(pn[QA] || (pq_v && &pn[QA-1:0])) : pn + (QA + 1)'(pq_v) != (QA + 1)'(QD);
  assign t_go  = t_v && tg_rdy;
  assign t_rdy = tg_rdy;
  always_ff @(posedge clk) begin
    if (t_go) pq_d <= {t_tv, t_tm, t_two, t_keep, t_fmt, t_n, t_pl};
    if (rst) begin
      pq_v <= 1'b0;
      pn   <= '0;
    end else begin
      pq_v <= t_go;
      pn   <= pn + (QA + 1)'(pq_v) - (QA + 1)'(p_pop);
    end
  end
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && (pn + (QA + 1)'(pq_v) > (QA + 1)'(QD) || t_ok != (pn + (QA + 1)'(pq_v) != (QA + 1)'(QD))))
      $error("crl_tex_l1: the payload's room");
`endif
  crl_tex_l1_fifo #(.W(PW), .D(QD), .FWD(0)) u_pl (
    .clk(clk), .rst(rst), .push(pq_v), .d(pq_d), .pop(p_pop), .v(p_v), .q(p_q), .cnt(p_cnt)
  );
  assign {o_tv, o_tm, o_two, o_keep, o_fmt, o_n, o_pl} = p_q;
  assign p_pop = o_v && o_rdy && (o_hi || !o_two);

  // tags -> queue -> data ; fills
  logic                q_push, q_v, q_pop, h_rdy, h_way, h_re, h_beat, h_free, tbusy, fbusy, dbusy;
  logic [EW-1:0]       q_d, q_q;
  logic [QA:0]         q_cnt;
  logic [3:0]          a_miss, a_way;
  logic [3:0][LA:0]    a_key;
  logic [LA:0]         h_key;
  logic [127:0]        h_d;

  crl_tex_l1_tag #(.PX(PX), .SB(SB), .NFL(NFL), .QA(QA), .QD(QD)) u_tag (
    .clk(clk), .rst(rst), .t_v(t_v), .t_rdy(tg_rdy), .t_ok(t_ok), .t_tv(t_tv), .t_tm(t_tm),
    .t_two(t_two), .t_keep(t_keep), .t_a(t_a), .t_a2(t_a2), .t_pg(pg), .f_ret(h_free), .q_ret(q_pop),
    .inv_v(inv_v), .inv_rdy(inv_rdy), .inv_kind(inv_kind), .inv_lo(inv_lo), .inv_hi(inv_hi), .m_miss(a_miss),
    .m_key(a_key), .m_way(a_way), .e_push(q_push), .e_d(q_d), .busy(tbusy)
  );
  crl_tex_l1_fifo #(.W(EW), .D(QD), .FWD(0)) u_q (
    .clk(clk), .rst(rst), .push(q_push), .d(q_d), .pop(q_pop), .v(q_v), .q(q_q), .cnt(q_cnt)
  );
  crl_tex_l1_fill #(.NFILL(NFILL)) u_fill (
    .clk(clk), .rst(rst), .guest_top(guest_top), .guest_fwd(guest_fwd), .tmem_base(tmem_base), .a_miss(a_miss),
    .a_key(a_key), .a_way(a_way), .h_rdy(h_rdy), .h_key(h_key), .h_way(h_way), .h_re(h_re),
    .h_beat(h_beat), .h_d(h_d), .h_free(h_free), .busy(fbusy), .m_rd(m_rd), .m_a(m_a), .m_n(m_n), .m_wait(m_wait),
    .m_rv(m_rv), .m_rd_d(m_rd_d)
  );
  crl_tex_l1_data #(.PX(PX), .SB(SB)) u_data (
    .clk(clk), .rst(rst), .h_v(q_v), .h_d(q_q), .h_pop(q_pop), .f_rdy(h_rdy), .f_key(h_key), .f_way(h_way),
    .f_re(h_re), .f_beat(h_beat), .f_d(h_d), .f_free(h_free), .o_v(o_v), .o_rdy(o_rdy), .o_d(o_d), .o_hi(o_hi),
    .busy(dbusy)
  );
  assign idle = !tbusy && !fbusy && !dbusy && !p_v && !pq_v && !q_v && inv_rdy;

`ifndef SYNTHESIS
  // at elaboration (lint too) ; NFILL >= 4: a round can miss 4 lines (its credits , the ring's slot match)
  generate
  if (WAYS != 2 || BANKS != 8 || SB < 9 || NFILL < 4 || NFILL != (1 << NFL) || QD != (1 << QA)) begin : g_bad
    $fatal(1, "crl_tex_l1: unsupported geometry");
  end
  endgenerate
`endif
endmodule
