// crl_tex_l1_tag: tex_l1's front and tags (docs/fpga/RTL.md 6.5). A tap word (PX pixels x 4 taps) becomes a pass
// (RGBA8: two, the a lines then the a2 lines); a pass's lines are deduplicated (a leader a distinct line, the
// followers point at it; a group leader a distinct line and group), then its leaders go to the 4 tag banks, one a
// bank a clock (a round). A round is one queue entry: the lines it resolved, their ways, its fills. The tags are the
// cache's future: a miss takes its way at once (the fill ring gets the line), so later rounds hit it, and the data
// banks are written in queue order at the head, where every older entry has read the line the fill replaces.
//
// Geometry: 32-byte lines, 2^SB sets x 2 ways (the model's set = line & (2^SB - 1), mdl_tex.cpp line_rd), LRU with
// an empty way first (way 1 when both are). Tag bank = line[1:0] ^ hb(line[SB-1:2]), its index line[SB-1:2]; a bank word
// is {mru, way 1, way 0}, a way {v, tag, keep, stale}, the tag {space, line[20:SB]}. Each tap rewrites its line's
// keep (map keep, 0 in tmem) and the set's mru, as line_rd does.
//
// Stages: W (the word) -> [pass, dedup] -> P -> [a round: the first pending leader of each bank] -> tag read ->
// T1 [compare, victim] -> T2 [way, write back, misses, entry] -> queue. A round issues only with room for its worst
// case: queue space and a free fill slot for each of its lines, so a committed round never fails (no replay). A
// bank op forwards the writes of the two ops before it (the one in T2 now , the one written as its read was issued:
// the old word rule, RTL.md 3.4).
//
// Invalidate (mdl_tc_drop's kinds): 0 RAM lines, 1 TMEM lines, 2 all, 3 RAM lines overlapping [lo, hi) (dropped, or
// marked stale when keep), 4 the stale lines. Taken when the tag side is idle (the queue and the fills may still
// run: invalidates touch only the tags). Kinds 0 1 2 4 walk the 2^(SB-2) bank words, all banks at once; kind 3
// runs the range's lines through the tag pipeline, 4 a clock (4 aligned lines are in the 4 banks), as lookups that
// drop or mark what they hit. Reset runs kind 2.
//
// Credits (cr , qn) are counters: a round reserves a fill slot a line at issue, its hits come back from T2 (t2_nh,
// counted by that clock's go: a 2 clock loop , 2 rounds of 4 lines in flight w/ NFILL 8 keep the rate when they
// hit), a slot comes back when the head has written its line; the queue count goes up at issue and down at the pop.
// Copies must wait for the top's idle before they write memory: a fill in flight reads memory.
module crl_tex_l1_tag #(
  parameter  int PX  = 2,
  parameter  int SB  = 9,
  parameter  int NFL = 2,
  parameter  int QA  = 5,
  parameter  int QD  = 32,
  parameter int NS  = PX * 4,
  parameter int NF  = 1 << NFL,
  parameter int SL  = $clog2(NS),
  parameter int LA  = 21,
  parameter int TW  = 1 + LA - SB,
  parameter int BI  = SB - 2,
  parameter int WW  = TW + 3,
  parameter int BW  = 2 * WW + 1,
  parameter int SF  = SB + 4 + SL,
  parameter int EW  = NS * SF + 7
) (
  input  logic                     clk,
  input  logic                     rst,
  // tap words (addresses only; the rest went to the payload FIFO)
  input  logic                     t_v,
  output logic                     t_rdy,
  input  logic                     t_ok,
  input  logic [NS-1:0]            t_tv,
  input  logic                     t_tm,
  input  logic                     t_two,
  input  logic                     t_keep,
  input  logic [NS-1:0][LA-1:0]    t_a,
  input  logic [NS-1:0][LA-1:0]    t_a2,
  input  logic [NS-1:0][1:0]       t_pg,
  // credits back: a fill slot freed , a queue word popped
  input  logic                     f_ret,
  input  logic                     q_ret,
  // invalidate
  input  logic                     inv_v,
  output logic                     inv_rdy,
  input  logic [2:0]               inv_kind,
  input  logic [31:0]              inv_lo,
  input  logic [31:0]              inv_hi,
  // misses -> the fill ring (bank order)
  output logic [3:0]               m_miss,
  output logic [3:0][LA:0]         m_key,
  output logic [3:0]               m_way,
  // entries -> the queue
  output logic                     e_push,
  output logic [EW-1:0]            e_d,
  output logic                     busy
);
  // the lowest set bit of x , and x has two or more: in halves of 4 (a LUT level each , then one for the halves ; a
  // prefix chain would be NS levels deep)
  function automatic logic [3:0] low4(logic [3:0] x);
    low4 = {x[3] && x[2:0] == '0, x[2] && x[1:0] == '0, x[1] && !x[0], x[0]};
  endfunction
  function automatic logic two4(logic [3:0] x);
    two4 = (x[0] && x[1]) || (x[0] && x[2]) || (x[0] && x[3]) || (x[1] && x[2]) || (x[1] && x[3]) || (x[2] && x[3]);
  endfunction
  // how many of 4 bits are set , one hot ; more than 0 , 1 , 2 , 3 (a LUT a bit)
  function automatic logic [4:0] one5(logic [3:0] x);
    for (int k = 0; k < 5; k++) one5[k] = 3'(x[0]) + 3'(x[1]) + 3'(x[2]) + 3'(x[3]) == 3'(k);
  endfunction
  function automatic logic [3:0] more4(logic [3:0] x);
    for (int k = 0; k < 4; k++) more4[k] = 3'(x[0]) + 3'(x[1]) + 3'(x[2]) + 3'(x[3]) > 3'(k);
  endfunction
  function automatic logic [NS-1:0] lowest(logic [NS-1:0] x);
    for (int h = 0; h < NS / 4; h++) lowest[h*4+:4] = (x & ((NS'(1) << (h * 4)) - 1'b1)) == '0 ? low4(x[h*4+:4]) : 4'b0;
  endfunction
  function automatic logic two(logic [NS-1:0] x);
    logic [NS/4-1:0] a, t;
    for (int h = 0; h < NS / 4; h++) begin
      a[h] = |x[h*4+:4];
      t[h] = two4(x[h*4+:4]);
    end
    two = |t || two4(4'(a));
  endfunction
  // the tag bank of a line: line[1:0] ^ a hash of its index line[SB-1:2] (x) , searched over 2 x 2 footprints (16
  // bit corners , rgba8's a lines , pitches 1-256 , powers of 2 weighted): 1.32 rounds a footprint , 1.64 w/ x[1:0]
  function automatic logic [1:0] hb(logic [BI-1:0] x);
    hb = {x[4] ^ x[6], x[1] ^ x[3] ^ x[4] ^ x[5] ^ x[6]};
  endfunction

  // ------------------------------------------------------------------------------------------------ W
  logic                  w_v, w_ps, w_tm, w_two, w_keep;
  logic [NS-1:0]         w_tv;
  logic [NS-1:0][LA-1:0] w_a, w_a2;
  logic [NS-1:0][1:0]    w_pg;
  logic [NS-1:0][NS-1:0] w_eq, t_eq;
  logic [NS-1:0]         w_lead, t_lead;
  logic                  t_cf;
  logic [NS-1:0][3:0]    w_bo, w_bo2, t_bo, t_bo2;
  logic                  p_load, w_last, inv_busy, c_ok, q_ok, p_v, p_last;

  // line equality , computed as the word comes in: a pass's lines are equal when their a lines are (a2 is a + 1 in
  // guest RAM and the odd base + the same block offset in TMEM , mdl_tex_addr)
  // a set conflict (t_cf): two lines of the word in one set ; the passes then run w/o dedup (below)
  always_comb begin
    t_eq = '0;
    t_cf = 1'b0;
    for (int s = 0; s < NS; s++)
      for (int j = 0; j < s; j++) begin
        logic se, he;
        se        = t_a[j][SB-1:0] == t_a[s][SB-1:0];
        he        = t_a[j][LA-1:SB] == t_a[s][LA-1:SB];
        t_eq[s][j] = t_tv[j] && se && he;
        t_cf      = t_cf || (t_tv[j] && t_tv[s] && se && !he);
      end
    // the leaders and their tag banks (one hot , both passes)
    for (int s = 0; s < NS; s++) begin
      t_lead[s] = t_tv[s] && t_eq[s] == '0;
      t_bo[s]   = 4'(1) << (t_a[s][1:0] ^ hb(t_a[s][SB-1:2]));
      t_bo2[s]  = 4'(1) << (t_a2[s][1:0] ^ hb(t_a2[s][SB-1:2]));
    end
  end

  assign w_last = p_load && w_ps == w_two;
  // (!w_v || w_last) && t_ok && !inv_v && !inv_busy: go's c_ok , the late one , goes in last (rdy0: a word w/o a round
  // leaving , rdy1: w/ one) , behind it are tex_addr's pixel stages
  (* keep *) logic rdy0, rdy1;
  assign rdy0   = t_ok && !inv_v && !inv_busy && (!w_v || (w_ps == w_two && !p_v));
  assign rdy1   = t_ok && !inv_v && !inv_busy && w_ps == w_two && p_v && p_last && q_ok;
  assign t_rdy  = rdy0 || (rdy1 && c_ok);

  always_ff @(posedge clk) begin
    if (t_v && t_rdy) begin
      w_tv   <= t_tv;
      w_tm   <= t_tm;
      w_two  <= t_two;
      w_keep <= t_keep && !t_tm;
      w_a    <= t_a;
      w_a2   <= t_a2;
      w_pg   <= t_pg;
      w_eq   <= t_cf ? '0 : t_eq;
      w_lead <= t_cf ? t_tv : t_lead;
      w_bo   <= t_bo;
      w_bo2  <= t_bo2;
    end
    if (rst) begin
      w_v  <= 1'b0;
      w_ps <= 1'b0;
    end else if (t_v && t_rdy) begin
      w_v  <= 1'b1;
      w_ps <= 1'b0;
    end else if (w_last) w_v <= 1'b0;
    else if (p_load) w_ps <= 1'b1;
  end

  // ------------------------------------------------------------------------------------------------ pass + dedup
  logic [NS-1:0][LA-1:0] n_la;
  logic [NS-1:0][SL-1:0] n_ld, n_gl;
  always_comb begin
    for (int s = 0; s < NS; s++) n_la[s] = w_ps ? w_a2[s] : w_a[s];
    for (int s = 0; s < NS; s++) begin
      n_ld[s]   = SL'(s);
      n_gl[s]   = SL'(s);
      for (int j = s - 1; j >= 0; j--)
        if (w_eq[s][j]) begin
          n_ld[s]   = SL'(j);
          if (w_pg[j] == w_pg[s]) n_gl[s] = SL'(j);
        end
    end
  end

  // ------------------------------------------------------------------------------------------------ P
  // the pass being issued ; what the next round needs (its banks , its lines , whether it is the last) is
  // registered with the pending leaders , so the issue decision is a few levels off flops
  logic                  p_tm, p_keep, p_hi, p_first;
  logic [NS-1:0]         p_sv;
  logic [3:0][NS-1:0]    p_pb;
  logic [NS-1:0][LA-1:0] p_la;
  logic [NS-1:0][1:0]    p_pg, p_tb;
  logic [NS-1:0][SL-1:0] p_ld, p_gl;
  logic [3:0]            p_bv;
  logic [2:0]            p_lc;

  // a round: per bank the first pending leader (sel , registered: the lowest set bit , x & -x , of the next state)
  logic [3:0][NS-1:0] sel, a_sel, b_sel, n_sel;
  logic [NS-1:0]      iss, srv;
  logic               go;
  always_comb begin
    iss = '0;
    for (int b = 0; b < 4; b++) iss = iss | sel[b];
    for (int s = 0; s < NS; s++) srv[s] = p_sv[s] && iss[p_ld[s]];
  end
  // room for the worst case: every line of the round and of the one committing; a queue word for each
  // credits: cr fill slots not taken or reserved (a round reserves a slot a line , its hits come back from T2 ,
  // counted by the go of that clock) , qn
  // queue words issued and not popped
  // cr is a thermometer (cr[k]: more than k slots) , so go's test and the update are muxes , no carry chains . the
  // test is a sum of products: the round's lines one hot (p_l1) , the hits back a thermometer (t2_ht[k]: more than k)
  // besides p_lc and t2_nh (go stalls all of tex_addr)
  logic [NF-1:0]  cr, cru;
  logic [4:0]     p_l1;
  logic [3:0]     t2_ht;
  logic [QA:0]    qn;
  logic [2:0]     t2_nh, cu;
  always_comb begin
    // cru: w/ the hits back this clock and the slot freed (the update before the take)
    cu  = t2_nh + 3'(f_ret);
    cru = (cr << cu) | ((NF'(1) << cu) - 1'b1);
    // slots + hits back >= the round's lines
    c_ok = p_l1[0] || (p_l1[1] && (t2_ht[0] || cr[0])) || (p_l1[2] && (t2_ht[1] || cr[1] || (t2_ht[0] && cr[0]))) ||
           (p_l1[3] && (t2_ht[2] || cr[2] || (t2_ht[1] && cr[0]) || (t2_ht[0] && cr[1]))) ||
           (p_l1[4] && (t2_ht[3] || cr[3] || (t2_ht[2] && cr[0]) || (t2_ht[1] && cr[1]) || (t2_ht[0] && cr[2])));
    // (qn never passes QD: a power of 2 is its top bit)
    q_ok = QD == (1 << QA) ? !qn[QA] : qn != (QA + 1)'(QD);
  end
  assign go     = p_v && !inv_busy && c_ok && q_ok;
`ifndef SYNTHESIS
  logic [NF-1:0] crt;
  assign crt = (cr << t2_nh) | ((NF'(1) << t2_nh) - 1'b1);
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && p_v && (c_ok != (p_lc == '0 || crt[NFL'(p_lc - 1'b1)]) || q_ok != (qn != (QA + 1)'(QD))))
      $error("crl_tex_l1_tag: a round's room");
    else if (seen && t_rdy != ((!w_v || w_last) && t_ok && !inv_v && !inv_busy)) $error("crl_tex_l1_tag: t_rdy");
`endif
  assign p_load = w_v && (!p_v || (go && p_last));

  // the next round's banks , lines and last , for a new pass (a) and for what this round leaves (b) ; go and p_load
  // only pick
  logic [3:0][NS-1:0] a_pb, b_pb, n_pb;
  logic [NS-1:0][1:0] a_tb;
  logic [3:0]         a_bv, b_bv, n_bv;
  logic [2:0]         a_lc, b_lc, n_lc;
  logic               a_last, b_last, n_last;
  logic [3:0]         a_two, b_two;
  always_comb begin
    for (int s = 0; s < NS; s++) a_tb[s] = n_la[s][1:0] ^ hb(n_la[s][SB-1:2]);
    a_lc   = '0;
    b_lc   = '0;
    for (int b = 0; b < 4; b++) begin
      // a bank's pending leaders: the new pass's , or the ones this round leaves (only its pick goes)
      logic [NS-1:0] ca, cb;
      for (int s = 0; s < NS; s++) ca[s] = w_lead[s] && (w_ps ? w_bo2[s][b] : w_bo[s][b]);
      cb       = p_pb[b] & ~sel[b];
      a_pb[b]  = ca;
      b_pb[b]  = cb;
      a_bv[b]  = |ca;
      b_bv[b]  = |cb;
      a_sel[b] = lowest(ca);
      b_sel[b] = lowest(cb);
      a_lc    = a_lc + {2'b0, a_bv[b]};
      b_lc    = b_lc + {2'b0, b_bv[b]};
      // two or more pending in a bank: not the last round
      a_two[b] = two(ca);
      b_two[b] = two(cb);
    end
    a_last = a_two == '0;
    b_last = b_two == '0;
    n_pb   = p_load ? a_pb : go ? b_pb : p_pb;
    n_sel  = p_load ? a_sel : go ? b_sel : sel;
    n_bv   = p_load ? a_bv : go ? b_bv : p_bv;
    n_lc   = p_load ? a_lc : go ? b_lc : p_lc;
    n_last = p_load ? a_last : go ? b_last : p_last;
  end

  always_ff @(posedge clk) begin
    if (p_load) begin
      p_tm   <= w_tm;
      p_keep <= w_keep;
      p_hi   <= w_ps;
      p_sv   <= w_tv;
      p_la   <= n_la;
      p_pg   <= w_pg;
      p_ld   <= n_ld;
      p_gl   <= n_gl;
      p_tb   <= a_tb;
    end
    p_pb   <= n_pb;
    sel    <= n_sel;
    p_bv   <= n_bv;
    p_lc   <= n_lc;
    p_l1   <= p_load ? one5(a_bv) : go ? one5(b_bv) : p_l1;
    p_last <= n_last;
    if (rst) begin
      p_v     <= 1'b0;
      p_first <= 1'b0;
      p_pb    <= '0;
      sel     <= '0;
    end else if (p_load) begin
      p_v     <= 1'b1;
      p_first <= 1'b1;
    end else if (go) begin
      p_first <= 1'b0;
      if (p_last) p_v <= 1'b0;
    end
  end

  // ------------------------------------------------------------------------------------------------ banks
  // T0: an op a bank , a round's leader or a line of a range invalidate (iv3: 4 lines a clock , the aligned 4 are in
  // the 4 banks)
  logic [3:0]            o_v;
  logic [3:0][BI-1:0]    o_set;
  logic [3:0][TW-1:0]    o_tag;
  logic [3:0]            t1_v;
  logic [3:0][BI-1:0]    t1_set;
  logic [3:0][TW-1:0]    t1_tag;
  logic                  t1_go, t1_keep, t1_first, t1_last, t1_hi, t1_iv;
  logic [NS-1:0]         t1_srv;
  logic [NS-1:0][SB-1:0] t1_sset;
  logic [NS-1:0][1:0]    t1_pg, t1_tb;
  logic [NS-1:0][SL-1:0] t1_gl;
  // the bank RAMs
  logic [3:0]            r_we;
  logic [3:0][BI-1:0]    r_wa, r_ra;
  logic [3:0][BW-1:0]    r_wd, r_rd;
  // invalidate: the walk over the bank words (kinds 0 1 2 4) , the range walk (kind 3)
  logic                  iv_rd, iv_wr, iv3, iv_w, iv_f, iv_l;  // iv_f , iv_l: the range's first , last 4 lines
  logic [BI-1:0]         iv_i, iv_wi;
  logic [2:0]            iv_k;
  logic [LA-3:0]         iv_c, iv_e;
  logic [1:0]            iv_lo, iv_hi;

  always_comb begin
    for (int b = 0; b < 4; b++) begin
      logic [1:0] j;
      j = 2'(b) ^ hb(iv_c[BI-1:0]);
      if (iv3) begin
        o_v[b]   = !(iv_f && j < iv_lo) && !(iv_l && j > iv_hi);
        o_set[b] = iv_c[BI-1:0];
        o_tag[b] = {1'b0, iv_c[LA-3:BI]};
      end else begin
        o_v[b]   = go && p_bv[b];
        o_set[b] = '0;
        o_tag[b] = '0;
        for (int s = 0; s < NS; s++)
          if (sel[b][s]) begin
            o_set[b] = o_set[b] | p_la[s][SB-1:2];
            o_tag[b] = o_tag[b] | {p_tm, p_la[s][LA-1:SB]};
          end
      end
      r_ra[b] = iv_rd ? iv_i : o_set[b];
    end
  end

  genvar gv_b;
  generate
  for (gv_b = 0; gv_b < 4; gv_b++) begin : g_bank
    crl_sdp #(.W(BW), .D(1 << BI)) u_ram (
      .clk(clk), .we(r_we[gv_b]), .wa(r_wa[gv_b]), .wd(r_wd[gv_b]), .re(1'b1), .ra(r_ra[gv_b]), .rd(r_rd[gv_b])
    );
  end
  endgenerate

  // T1: the compares (on the RAM word , or the word the op ahead writes now (f2 , nd) , or the one written the clock
  // before (fz , wz_d): the RAM's read was issued then and gives the old word) , the victim , registered for T2
  logic [3:0]            t2_v, t2_h0, t2_h1, t2_v1, f2, fz;
  logic [3:0][BI-1:0]    t2_set;
  logic [3:0][TW-1:0]    t2_tag;
  logic [3:0][BW-1:0]    t2_e, wz_d, nd, ivd;
  logic                  t2_go, t2_iv, t2_keep, t2_first, t2_last, t2_hi, t2_r1;
  logic [2:0]            t1_nh;
  logic [3:0]            t1_hb;
  logic [NS-1:0]         t2_srv;
  logic [NS-1:0][SB-1:0] t2_sset;
  logic [NS-1:0][1:0]    t2_pg, t2_tb;
  logic [NS-1:0][SL-1:0] t2_gl;
  logic [3:0] hit, way;
  logic [3:0]            h0, h1, v1;
  logic [3:0][BW-1:0]    e;
  always_comb begin
    t1_nh = '0;
    for (int b = 0; b < 4; b++) begin
      e[b] = f2[b] ? nd[b] : fz[b] ? wz_d[b] : r_rd[b];
      // the hits on nd (the op in T2) off its registers: a way it writes holds its tag , the other its old word (a
      // range invalidate drops what it hit w/o keep)
      for (int k = 0; k < 2; k++) begin
        logic [WW-1:0] x, z, r;
        logic          ha, hz, hr;
        x  = t2_e[b][k*WW+:WW];
        z  = wz_d[b][k*WW+:WW];
        r  = r_rd[b][k*WW+:WW];
        ha = !t2_iv && way[b] == k[0] ? t2_tag[b] == t1_tag[b] :
             x[WW-1] && !(t2_iv && (k == 1 ? t2_h1[b] : t2_h0[b]) && !x[1]) && x[WW-2:2] == t1_tag[b];
        hz = z[WW-1] && z[WW-2:2] == t1_tag[b];
        hr = r[WW-1] && r[WW-2:2] == t1_tag[b];
        if (k == 0) h0[b] = f2[b] ? ha : fz[b] ? hz : hr;
        else h1[b] = f2[b] ? ha : fz[b] ? hz : hr;
      end
      // way 1 the victim: empty , or way 0 in use and the mru
      v1[b] = !e[b][2*WW-1] || (e[b][WW-1] && !e[b][BW-1]);
      t1_hb[b] = t1_go && t1_v[b] && (h0[b] || h1[b]);
      t1_nh = t1_nh + 3'(t1_hb[b]);
    end
  end

  // T2: the way , the new bank word (written now) , the misses (-> the fill ring) and the round's entry (-> the queue)
  always_comb begin
    for (int b = 0; b < 4; b++) begin
      logic [WW-1:0] w0, w1, nw;
      w0 = t2_e[b][WW-1:0];
      w1 = t2_e[b][2*WW-1:WW];
      hit[b] = t2_h0[b] || t2_h1[b];
      way[b] = t2_h1[b] || (!t2_h0[b] && t2_v1[b]);
      // a miss refills: stale 0 ; a hit keeps it
      nw = {1'b1, t2_tag[b], t2_keep, (t2_h0[b] && w0[0]) || (t2_h1[b] && w1[0])};
      // a range invalidate's line: dropped , or stale when kept
      if (t2_iv)
        nd[b] = {t2_e[b][BW-1], t2_h1[b] ? (w1[1] ? {w1[WW-1:1], 1'b1} : {1'b0, w1[WW-2:0]}) : w1,
                 t2_h0[b] ? (w0[1] ? {w0[WW-1:1], 1'b1} : {1'b0, w0[WW-2:0]}) : w0};
      else nd[b] = {way[b], way[b] ? nw : w1, way[b] ? w0 : nw};
      // the walk: per way , drop
      ivd[b] = r_rd[b];
      for (int k = 0; k < 2; k++) begin
        logic [WW-1:0] x;
        logic          d;
        x = r_rd[b][k*WW+:WW];
        case (iv_k)
          3'd0: d = !x[WW-2];
          3'd1: d = x[WW-2];
          3'd4: d = x[0];
          default: d = 1'b1;
        endcase
        if (d) ivd[b][k*WW+WW-1] = 1'b0;
      end
      r_we[b]   = t2_v[b] || iv_wr;
      r_wa[b]   = iv_wr ? iv_wi : t2_set[b];
      r_wd[b]   = iv_wr ? ivd[b] : nd[b];
      m_miss[b] = t2_go && t2_v[b] && !hit[b];
      m_key[b]  = {t2_tag[b][TW-1], t2_tag[b][TW-2:0], t2_set[b], 2'(b) ^ hb(t2_set[b])};
      m_way[b]  = way[b];
    end
  end

  // r1: the groups to read are in distinct data banks (crl_tex_l1_data's bank of a group) , one read round
  logic                  r1;
  logic [NS-1:0][NS-1:0] r1c;
  logic [2:0]            m_nf;
  always_comb begin
    for (int s = 0; s < NS; s++)
      for (int j = 0; j < NS; j++)
        r1c[s][j] = j < s && t1_srv[s] && t1_srv[j] && t1_gl[s] == SL'(s) && t1_gl[j] == SL'(j) &&
                    t1_pg[s][0] == t1_pg[j][0] && t1_sset[s][0] == t1_sset[j][0] &&
                    (t1_pg[s][1] ^ t1_sset[s][1]) == (t1_pg[j][1] ^ t1_sset[j][1]);
    r1 = r1c == '0;
    m_nf = '0;
    for (int b = 0; b < 4; b++) m_nf = m_nf + {2'b0, m_miss[b]};
    e_push = t2_go;
    // {r1 , nf , first , last , hi , slots} , a slot {srv , set , group , way , group leader}
    e_d[EW-1-:7] = {t2_r1, m_nf, t2_first, t2_last, t2_hi};
    for (int s = 0; s < NS; s++) e_d[s*SF+:SF] = {t2_srv[s], t2_sset[s], t2_pg[s], way[t2_tb[s]], t2_gl[s]};
  end

  always_ff @(posedge clk) begin
    t1_v   <= o_v;
    t1_set <= o_set;
    t1_tag <= o_tag;
    // the forwards of the op entering T1: the one entering T2 (written the clock after) and the one in T2 (written
    // now , its word kept in wz_d)
    for (int b = 0; b < 4; b++) begin
      f2[b] <= t1_v[b] && t1_set[b] == o_set[b];
      fz[b] <= t2_v[b] && t2_set[b] == o_set[b];
    end
    wz_d     <= nd;
    t1_go    <= go;
    t1_iv    <= iv3;
    t1_keep  <= p_keep;
    t1_first <= p_first;
    t1_last  <= p_last;
    t1_hi    <= p_hi;
    t1_srv   <= go ? srv : '0;
    t1_pg    <= p_pg;
    t1_tb    <= p_tb;
    t1_gl    <= p_gl;
    for (int s = 0; s < NS; s++) t1_sset[s] <= p_la[s][SB-1:0];
    t2_v     <= t1_v;
    t2_set   <= t1_set;
    t2_tag   <= t1_tag;
    t2_e     <= e;
    t2_h0    <= h0;
    t2_h1    <= h1;
    t2_v1    <= v1;
    t2_go    <= t1_go;
    t2_nh    <= t1_nh;
    t2_ht    <= more4(t1_hb);
    t2_iv    <= t1_iv;
    t2_keep  <= t1_keep;
    t2_first <= t1_first;
    t2_last  <= t1_last;
    t2_hi    <= t1_hi;
    t2_r1    <= r1;
    t2_srv   <= t1_srv;
    t2_sset  <= t1_sset;
    t2_pg    <= t1_pg;
    t2_tb    <= t1_tb;
    t2_gl    <= t1_gl;
    if (rst) begin
      t1_v  <= '0;
      t1_go <= 1'b0;
      t1_iv <= 1'b0;
      t2_v  <= '0;
      t2_go <= 1'b0;
      t2_nh <= '0;
      t2_ht <= '0;
      t2_iv <= 1'b0;
      cr    <= '1;
      qn    <= '0;
    end else begin
      cr <= go ? cru >> p_lc : cru;
      qn <= qn + (QA + 1)'(go) - (QA + 1)'(q_ret);
    end
  end
  assign busy = w_v || p_v || t1_go || t2_go;

  // ------------------------------------------------------------------------------------------------ invalidate
  // the request is registered (iq_*) , its range set up the clock after (iv_s) , the range walk a clock later (iv_w):
  // iv_l is looked up a clock ahead , the compare in front of the bank hash was too long
  // [lo , hi) in lines : lo >> 5 <= line <= (hi - 1) >> 5 , nothing when hi is 0 , clamped to the 2^21 lines
  logic        iv_s;
  logic [2:0]  iq_k;
  logic [31:0] iq_lo, iq_hi;
  logic [26:0] lo_l, hi_l;
  logic        iv_none;
  logic [LA-3:0] iv_n;
  assign iv_n = iv_c + (LA - 2)'(iv3);
  always_comb begin
    lo_l = iq_lo[31:5];
    hi_l = 27'((iq_hi - 32'd1) >> 5);
    if (hi_l > 27'((1 << LA) - 1)) hi_l = 27'((1 << LA) - 1);
    iv_none = iq_hi == 0 || lo_l > hi_l;
  end
  assign inv_rdy = !inv_busy && !w_v && !p_v && !t1_go && !t2_go;
  always_ff @(posedge clk) begin
    iv_wr <= iv_rd;
    iv_wi <= iv_i;
    iv_l  <= iv_n == iv_e;
    if (inv_v && inv_rdy) begin
      iq_k  <= inv_kind;
      iq_lo <= inv_lo;
      iq_hi <= inv_hi;
    end
    if (rst) begin
      inv_busy <= 1'b1;
      iv_rd    <= 1'b1;
      iv3      <= 1'b0;
      iv_w     <= 1'b0;
      iv_s     <= 1'b0;
      iv_i     <= '0;
      iv_k     <= 3'd2;
    end else if (inv_v && inv_rdy) begin
      inv_busy <= 1'b1;
      iv_s     <= 1'b1;
    end else if (iv_s) begin
      iv_s  <= 1'b0;
      iv_k  <= iq_k;
      iv_i  <= '0;
      iv_c  <= lo_l[LA-1:2];
      iv_e  <= hi_l[LA-1:2];
      iv_lo <= lo_l[1:0];
      iv_hi <= hi_l[1:0];
      iv_f  <= 1'b1;
      if (iq_k == 3'd3) begin
        inv_busy <= !iv_none;
        iv_w     <= !iv_none;
      end else iv_rd <= 1'b1;
    end else if (iv_w) begin
      iv_w <= 1'b0;
      iv3  <= 1'b1;
    end else if (iv3) begin
      iv_c <= iv_n;
      iv_f <= 1'b0;
      if (iv_l) iv3 <= 1'b0;
    end else if (iv_rd) begin
      iv_i <= iv_i + 1'b1;
      if (&iv_i) iv_rd <= 1'b0;
    end else if (iv_wr || t1_iv || t2_iv) inv_busy <= 1'b0;
  end
`ifndef SYNTHESIS
  always_ff @(posedge clk)
    if (!rst && seen && iv3 && iv_l != (iv_c == iv_e)) $error("crl_tex_l1_tag: the range's last lines");
`endif
endmodule
