// crl_tsp_att_tc: tsp_att's texcoord path, the coordinates of a quad for one texcoord t (a task) (mdl_att_quad's
// texcoord part: pl_quad, pl_px from a covered pixel c0, then the divide lanes). A task's 3 planes (s, t, q; TCA's q
// and TC0's planes are read and not used) go through NF fronts (crl_tsp_att_tf, a plane a clock each: plane j in
// front j % NF at the task's clock j / NF, from its own bank of the store), so they take P = 3 / NF clocks (rounded
// up); then its 4 pixels go DIV a clock (a group) into the lanes (crl_tsp_att_dl): group 0 in q's clock (q's pixels
// straight out of its front, s's and t's held in S, T unless they come in that clock too), the others from S, T, Q.
// A task comes every PER clocks:
//   PER = max(NG, P, P + NG - 2)   NG = 4 / DIV groups; the last term: the next task's s may not land in S before
//   this one's last group has left. DIV 1: NF 1, PER 5; DIV 2: NF 2, PER 2; DIV 4: NF 3, PER 1
// The lanes' outputs fill the coordinate word, pushed with the task's fields (a small FIFO) w/ its last group.
// Fixed latency, no stalls (the caller holds the credits): a coordinate word 4 + P + NG + 13 clocks after its task
// (21 at DIV 2).
(* multstyle = "logic" *)
module crl_tsp_att_tc #(
  parameter  int DIV = 2,
  parameter  int NTC = 8,
  parameter  int CTX = 8,
  parameter int CW  = $clog2(CTX),
  parameter int TW  = $clog2(NTC),
  parameter int NG  = 4 / DIV,
  parameter int NF  = (3 + NG - 1) / NG,
  parameter int P   = (3 + NF - 1) / NF,
  parameter int OW  = 200 + 3 + 1 + 6 + 2 + 4
) (
  input  logic          clk,
  input  logic          rst,
  // tasks, one every PER clocks at most (crl_tsp_att's issue)
  input  logic          t_v,
  input  logic [CW-1:0] t_ctx,
  input  logic [2:0]    t_t,
  input  logic [3:0]    t_qx,
  input  logic [3:0]    t_r,
  input  logic [1:0]    t_c0,
  input  logic [3:0]    t_tks,
  input  logic [3:0]    t_tkt,
  input  logic [1:0]    t_mode,
  input  logic          t_last,
  input  logic [5:0]    t_prim,
  input  logic [1:0]    t_slot,
  input  logic [3:0]    t_sm,
  // a task's last store read: the context it read
  output logic          u_v,
  output logic [CW-1:0] u_ctx,
  // texcoord plane writes from the start unit, address {ctx, t, j}: the steps (m2), v (m4)
  input  logic          tw_v,
  input  logic [CW+TW+1:0] tw_a,
  input  logic [173:0]  tw_d,
  input  logic          tv_v,
  input  logic [CW+TW+1:0] tv_a,
  input  logic [43:0]   tv_d,
  // coordinate words: {sm, slot, prim, last, idx, tc[4][2] 25 bits}
  output logic          c_push,
  output logic [OW-1:0] c_d
);
  // ------------------------------------------------------------------------------------------------ planes
  // the task's planes after its first clock: kq the clocks since the issue
  localparam int KW = $clog2(P + 1);

  logic          tk_v;
  logic [KW-1:0] kq;
  logic [CW-1:0] tk_ctx;
  logic [2:0]    tk_t;
  logic [3:0]    tk_qx, tk_r;
  logic [1:0]    tk_c0, tk_mode;
  logic [3:0]    tk_s, tk_tt;

  always_ff @(posedge clk) begin
    if (rst) begin
      tk_v <= 1'b0;
      kq   <= '0;
    end else if (t_v) begin
      tk_v <= P > 1;
      kq   <= KW'(1);
    end else if (tk_v) begin
      tk_v <= 32'(kq) + 1 < P;
      kq   <= kq + 1'b1;
    end
    if (t_v) {tk_ctx, tk_t, tk_qx, tk_r, tk_c0, tk_mode, tk_s, tk_tt} <=
               {t_ctx, t_t, t_qx, t_r, t_c0, t_mode, t_tks, t_tkt};
  end

  // a plane's tag: j, the task's last read (u), its context, mode and shifts
  typedef struct packed {
    logic [1:0]    j;
    logic          u;
    logic [CW-1:0] ctx;
    logic [1:0]    mode;
    logic [3:0]    tks;
    logic [3:0]    tkt;
  } tag_t;
  localparam int TGW = $bits(tag_t);

  logic           f_v [NF];
  tag_t           ft [NF];
  logic [183:0]   f_px [NF];
  logic           u_f [NF];
  logic [CW-1:0]  u_c [NF];

  genvar gv_f, gv_l;
  generate
  for (gv_f = 0; gv_f < NF; gv_f++) begin : g_f
    // front f's planes j = f + NF k, at the task's clock k (0: the issue's inputs, later: the task's registers); c0 a
    // clock later from the task's register (it changes w/ the next task, PER >= P clocks on)
    localparam int NK = (3 - gv_f + NF - 1) / NF;
    logic          rv, ru;
    logic [1:0]    rj;
    logic [CW-1:0] rc;
    logic [2:0]    rt;
    logic [3:0]    rqx, rr;
    always_comb begin
      rv = t_v;
      rj = 2'(gv_f);
      if (!t_v)
        for (int k = 1; k < NK; k++)
          if (tk_v && 32'(kq) == k) begin
            rv = 1'b1;
            rj = 2'(gv_f + NF * k);
          end
      {rc, rt, rqx, rr} = t_v ? {t_ctx, t_t, t_qx, t_r} : {tk_ctx, tk_t, tk_qx, tk_r};
      // q (j 2) is the task's last plane
      ru = rj == 2'd2;
    end
    // the tag's context, mode and shifts are looked at in q's tag alone: from where the task is in q's clock (the issue's
    // valid stays out of them)
    logic [CW+9:0]  rx;
    assign rx = 2 / NF == 0 ? {t_ctx, t_mode, t_tks, t_tkt} : {tk_ctx, tk_mode, tk_s, tk_tt};
    logic [TGW-1:0] ot;
    crl_tsp_att_tf #(.AW(CW + TW + 2), .TGW(TGW)) tf (
      .clk, .rst,
      .tw_v(tw_v && 32'(tw_a[1:0]) % NF == gv_f), .tw_a, .tw_d,
      .tv_v(tv_v && 32'(tv_a[1:0]) % NF == gv_f), .tv_a, .tv_d,
      .r_v(rv), .r_a({rc, TW'(rt), rj}), .r_qx(rqx), .r_r(rr), .a_c0(tk_c0), .r_tag({rj, ru, rx}),
      .o_v(f_v[gv_f]), .o_tag(ot), .o_px(f_px[gv_f])
    );
    assign ft[gv_f] = ot;
    // the offsets' read (a plane's last) is 2 clocks after its first
    logic          u1, u2;
    logic [CW-1:0] c1, c2;
    always_ff @(posedge clk) begin
      if (rst) {u1, u2} <= '0;
      else {u1, u2} <= {rv && ru, u1};
      {c1, c2} <= {rc, c1};
    end
    assign u_f[gv_f] = u2;
    assign u_c[gv_f] = c2;
  end
  endgenerate

  // plane j is in front j % NF
  localparam int FS = 0, FT = 1 % NF, FQ = 2 % NF;
  assign u_v   = u_f[FQ];
  assign u_ctx = u_c[FQ];

  // ------------------------------------------------------------------------------------------------ groups
  // S, T: the s and t planes' pixels; Q the q plane's for the groups after 0. A front's pixel i at bits 46 i
  logic        s_in, t_in, q_in;
  logic [45:0] sv [4], tv [4], qv [4], gs [4], gt_ [4], gq [4];
  tag_t        tq, gt;
  logic [1:0]  gk, gk_n;
  logic        g_go;

  assign s_in = f_v[FS] && ft[FS].j == 2'd0;
  assign t_in = f_v[FT] && ft[FT].j == 2'd1;
  assign q_in = f_v[FQ] && ft[FQ].j == 2'd2;

  always_ff @(posedge clk) begin
    if (s_in) for (int i = 0; i < 4; i++) sv[i] <= f_px[FS][i*46 +: 46];
    if (t_in) for (int i = 0; i < 4; i++) tv[i] <= f_px[FT][i*46 +: 46];
    if (q_in) begin
      for (int i = DIV; i < 4; i++) qv[i] <= f_px[FQ][i*46 +: 46];
      tq <= ft[FQ];
    end
    if (rst) gk <= 2'd0;
    else if (g_go) gk <= 2'(32'(gk_n) + 1 == NG ? 0 : 32'(gk_n) + 1);
  end

  // group k: at q's clock (k 0, from the front), then one a clock
  assign g_go = q_in || gk != 2'd0;
  assign gk_n = q_in ? 2'd0 : gk;
  assign gt   = q_in ? ft[FQ] : tq;
  always_comb
    for (int i = 0; i < 4; i++) begin
      // group 0's pixels (i < DIV) only ever come w/ q
      gq[i]  = q_in || i < DIV ? f_px[FQ][i*46 +: 46] : qv[i];
      // s and t w/ q (NF 3): the same task's (a later task's s may come w/ this one's groups after 0)
      gs[i]  = q_in && s_in ? f_px[FS][i*46 +: 46] : sv[i];
      gt_[i] = q_in && t_in ? f_px[FT][i*46 +: 46] : tv[i];
    end

  // the lanes' inputs (x), a group a clock
  logic        x_v;
  tag_t        xt;
  logic [1:0]  x_k;
  logic        x_neg [DIV];
  logic [44:0] x_n [DIV];
  logic [45:0] x_s [DIV], x_t [DIV];

  always_ff @(posedge clk) begin
    if (rst) x_v <= 1'b0;
    else x_v <= g_go;
    xt  <= gt;
    x_k <= gk_n;
    for (int l = 0; l < DIV; l++) begin
      automatic int          i = 32'(gk_n) * DIV + l;
      automatic logic [45:0] q = gq[i];
      x_neg[l] <= gt.mode == 2'd0 && q[45];
      x_n[l]   <= q[45] ? ~q[44:0] : q[44:0];
      x_s[l]   <= gs[i];
      x_t[l]   <= gt_[i];
    end
  end

  // ------------------------------------------------------------------------------------------------ lanes
  logic        o_v [DIV];
  logic [1:0]  o_k [DIV];
  logic [24:0] o_s [DIV], o_t [DIV];
  generate
  for (gv_l = 0; gv_l < DIV; gv_l++) begin : g_lane
    crl_tsp_att_dl dl (
      .clk, .rst, .i_v(x_v), .i_mode(xt.mode), .i_neg(x_neg[gv_l]), .i_n(x_n[gv_l]), .i_s(x_s[gv_l]), .i_t(x_t[gv_l]),
      .i_tks(xt.tks), .i_tkt(xt.tkt), .i_k(x_k), .o_v(o_v[gv_l]), .o_k(o_k[gv_l]), .o_s(o_s[gv_l]), .o_t(o_t[gv_l])
    );
  end
  endgenerate

  // ------------------------------------------------------------------------------------------------ words
  logic         if_v, if_full;
  logic [15:0]  if_q;
  logic [DIV*50-1:0] go_d;
  logic         done;
  crl_fifo #(.W(16), .LG(4)) inf (
    .clk, .rst, .push(t_v), .d({t_sm, t_slot, t_prim, t_last, t_t}), .full(if_full), .pop(done), .v(if_v),
    .q(if_q)
  );

  // a group's pixels; the word goes out w/ the last group (the earlier ones wait in w)
  always_comb begin
    for (int l = 0; l < DIV; l++) go_d[l*50 +: 50] = {o_t[l], o_s[l]};
    done = o_v[0] && 32'(o_k[0]) == NG - 1;
  end
  assign c_push = done;

  generate
  if (NG > 1) begin : g_w
    logic [(NG-1)*DIV*50-1:0] w;
    always_ff @(posedge clk)
      for (int k = 0; k < NG - 1; k++)
        if (o_v[0] && 32'(o_k[0]) == k) w[k*DIV*50 +: DIV*50] <= go_d;
    assign c_d = {if_q, go_d, w};
  end else begin : g_nw
    assign c_d = {if_q, go_d};
  end
  endgenerate
endmodule
