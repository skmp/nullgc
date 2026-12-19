// crl_tsp_att_tc: tsp_att's texcoord path, the coordinates of a quad for one texcoord t (a task) (mdl_att_quad's
// texcoord part: pl_quad, pl_px from a covered pixel c0, then the divide lanes). One plane unit does a plane a clock
// (s, t, then q), so a task comes every PER clocks (5 at DIV 1, 3 at DIV 2); its 4 pixels go DIV a clock through the
// lanes (crl_tsp_att_dl) and come out as one coordinate word.
// Per plane (a name ends in the clock after the plane's read: rd at a):
//   a  the store's word {sy, sx (58 bits), k >> 3 (44)} (one M10K store, {ctx, t, j}); sx 3 (i + qx), sy 3 (j + r)
//      in (2 crl_tsp_att_smul, dsp)
//   b  the products; c their sums (plo + phi << 26); d s = k >> 3 + the sx one, 12 sx >> 14, 12 sy >> 14 (pl_ofs_t:
//      the offsets X, Y, X + Y, their low 14 bits dropped); e b = s + the sy one (the quad's value, mod 2^44),
//      X + Y; f P = (b << 3 + o[c0]) mod 2^47 bits 46-14; g D = sx47(P) - o[c0] (bits 59-14); h pixel i: D + o[i]
//      (pl_px w/ c0, 60 bits, bits 59-8 kept)
// Per task: the s and t planes' pixels wait (S, T) for q's; then DIV pixels a clock enter the lanes: |q >> 14|, the
// lanes' s and t (>> 14, TCA >> 8), two (s or t over 27 bits: mul_sr's second pass): such a group enters twice, ce
// holds everything in front of the lanes for that clock. The lanes' outputs fill the coordinate word, pushed with the
// task's fields (a small FIFO) when its last group is out.
(* multstyle = "logic" *)
module crl_tsp_att_tc #(
  parameter  int DIV = 1,
  parameter  int NTC = 8,
  parameter  int CTX = 8,
  localparam int CW  = $clog2(CTX),
  localparam int TW  = $clog2(NTC),
  localparam int NG  = 4 / DIV,
  localparam int OW  = 200 + 3 + 1 + 6 + 2 + 4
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
  input  logic [10:0]   t_i3,
  input  logic [10:0]   t_j3,
  input  logic [3:0]    t_tks,
  input  logic [3:0]    t_tkt,
  input  logic [1:0]    t_mode,
  input  logic          t_last,
  input  logic [5:0]    t_prim,
  input  logic [1:0]    t_slot,
  input  logic [3:0]    t_sm,
  output logic          t_ce,
  // a task's last store read: the context it read
  output logic          u_v,
  output logic [CW-1:0] u_ctx,
  // texcoord plane writes from the start unit
  input  logic          tw_v,
  input  logic [CW+TW+1:0] tw_a,
  input  logic [159:0]  tw_d,
  // coordinate words: {sm, slot, prim, last, idx, tc[4][2] 25 bits}
  output logic          c_push,
  output logic [OW-1:0] c_d
);
  logic ce;
  assign t_ce = ce;

  // ------------------------------------------------------------------------------------------------ planes
  // the task's planes: s at the issue, t and q in the next 2 clocks
  logic          tk_v;
  logic [1:0]    pn;
  logic [CW-1:0] tk_ctx;
  logic [2:0]    tk_t;
  logic [10:0]   mi, mj;
  logic [1:0]    tk_c0, tk_mode;
  logic [3:0]    tk_s, tk_tt;

  // a plane's tag down the pipe
  typedef struct packed {
    logic       v;
    logic [1:0] j;
    logic [1:0] c0;
    logic [1:0] mode;
    logic [3:0] tks;
    logic [3:0] tkt;
  } tag_t;

  localparam int SD = CTX * NTC * 4;
  logic [159:0]          tm [SD];
  logic [159:0]          rd;
  logic                  re;
  logic [CW+TW+1:0]      ra;
  tag_t                  ta, tb, tc, td, te, tf, tg, th;

  always_comb begin
    re = ce && (t_v || pn != 2'd0);
    ra = pn == 2'd0 ? {t_ctx, TW'(t_t), 2'd0} : {tk_ctx, TW'(tk_t), pn};
  end
  assign u_v   = ce && pn == 2'd2;
  assign u_ctx = tk_ctx;

  always_ff @(posedge clk) begin
    if (tw_v) tm[tw_a] <= tw_d;
    if (re) rd <= tm[ra];
    if (rst) pn <= 2'd0;
    else if (ce) pn <= pn == 2'd0 ? (t_v ? 2'd1 : 2'd0) : pn == 2'd2 ? 2'd0 : pn + 2'd1;
    if (ce && t_v) begin
      tk_ctx  <= t_ctx;
      tk_t    <= t_t;
      mi      <= t_i3 + 11'(t_qx) + {6'd0, t_qx, 1'b0};
      mj      <= t_j3 + 11'(t_r) + {6'd0, t_r, 1'b0};
      tk_c0   <= t_c0;
      tk_mode <= t_mode;
      tk_s    <= t_tks;
      tk_tt   <= t_tkt;
    end
    if (rst) ta <= '0;
    else if (ce) begin
      ta.v <= t_v || pn != 2'd0;
      ta.j <= pn;
      if (pn == 2'd0) begin
        ta.c0   <= t_c0;
        ta.mode <= t_mode;
        ta.tks  <= t_tks;
        ta.tkt  <= t_tkt;
      end
    end
  end

  // the products: a's word, the task's 3 (i + qx), 3 (j + r)
  logic signed [37:0] xlo, ylo;
  logic [17:0]        xhi, yhi;
  crl_tsp_att_smul smx (.clk, .ce, .a(rd[87:44]), .b(mi), .plo(xlo), .phi(xhi));
  crl_tsp_att_smul smy (.clk, .ce, .a(rd[145:102]), .b(mj), .plo(ylo), .phi(yhi));

  function automatic logic [43:0] comb(input logic signed [37:0] lo, input logic [17:0] hi);
    return 44'({{6{lo[37]}}, lo}) + {hi, 26'd0};
  endfunction
  // 12 s, 60 bits: bits 59-14 and the 12 bits below them that can carry (the 2 lowest are 0)
  function automatic logic [57:0] twelve(input logic [57:0] s);
    logic [59:0] v;
    v = {s, 2'd0} + {s[56:0], 3'd0};
    return v[59:2];
  endfunction

  logic [43:0] kb, kc, pxc, pyc, sd, pyd, be;
  logic [57:0] sxb, syb, sxc, syc;
  logic [57:0] xd, yd;
  logic [45:0] xe, ye, xye, oce, xf, yf, xyf, ocf, xg, yg, xyg, dg;
  logic [32:0] pf;
  logic [5:0]  lf, lg;
  logic [51:0] pv [4];
  logic [45:0] oc;

  always_comb
    case (te.c0)
      2'd0: oc = 46'd0;
      2'd1: oc = xe;
      2'd2: oc = ye;
      default: oc = xye;
    endcase

  always_ff @(posedge clk) begin
    if (rst) {tb, tc, td, te, tf, tg, th} <= '0;
    else if (ce) {tb, tc, td, te, tf, tg, th} <= {ta, tb, tc, td, te, tf, tg};
    if (ce) begin
      kb  <= rd[43:0];
      sxb <= rd[101:44];
      syb <= rd[159:102];
      // c
      kc  <= kb;
      sxc <= sxb;
      syc <= syb;
      pxc <= comb(xlo, xhi);
      pyc <= comb(ylo, yhi);
      // d
      sd  <= kc + pxc;
      pyd <= pyc;
      xd  <= twelve(sxc);
      yd  <= twelve(syc);
      // e: X + Y w/ the carry of the low bits
      be  <= sd + pyd;
      xe  <= xd[57:12];
      ye  <= yd[57:12];
      xye <= xd[57:12] + yd[57:12] + 46'(13'({1'b0, xd[11:0]} + {1'b0, yd[11:0]}) >> 12);
      // f
      pf  <= be[43:11] + oc[32:0];
      lf  <= be[10:5];
      ocf <= oc;
      {xf, yf, xyf} <= {xe, ye, xye};
      // g
      dg  <= {{13{pf[32]}}, pf} - ocf;
      lg  <= lf;
      {xg, yg, xyg} <= {xf, yf, xyf};
      // h: bits 59-8 of pixel i
      pv[0] <= {dg, lg};
      pv[1] <= {dg + xg, lg};
      pv[2] <= {dg + yg, lg};
      pv[3] <= {dg + xyg, lg};
    end
  end

  function automatic logic fits27(input logic [45:0] v);
    return v[45:26] == {20{v[26]}};
  endfunction
  // a lane's s / t: the plane value >> 14 (divide), >> 8 (TCA)
  function automatic logic [45:0] lv(input logic [51:0] v, input logic aff);
    return aff ? v[45:0] : v[51:6];
  endfunction

  // ------------------------------------------------------------------------------------------------ groups
  // S and T keep the s and t planes' pixels; the q plane's are in pv (group 0) and Q (the later groups)
  // the lanes' s / t (lv, by the coordinate's mode) and q (bits 51-6)
  logic [45:0] sv [4], tv [4], qv [4];
  logic [3:0]  sw, tw;
  logic [1:0]  gk;
  logic        g_go;
  tag_t        tq;

  always_ff @(posedge clk) begin
    // sw / tw: a pixel's s / t too wide for one pass (TC0's never are)
    if (ce && th.v && th.j == 2'd0) begin
      for (int i = 0; i < 4; i++) sv[i] <= lv(pv[i], th.mode == 2'd1);
      for (int i = 0; i < 4; i++) sw[i] <= th.mode != 2'd2 && !fits27(lv(pv[i], th.mode == 2'd1));
    end
    if (ce && th.v && th.j == 2'd1) begin
      for (int i = 0; i < 4; i++) tv[i] <= lv(pv[i], th.mode == 2'd1);
      for (int i = 0; i < 4; i++) tw[i] <= th.mode != 2'd2 && !fits27(lv(pv[i], th.mode == 2'd1));
    end
    if (ce && th.v && th.j == 2'd2) begin
      for (int i = 0; i < 4; i++) qv[i] <= pv[i][51:6];
      tq <= th;
    end
    if (rst) gk <= 2'd0;
    else if (ce && g_go) gk <= 2'(32'(gk_n) + 1 == NG ? 0 : 32'(gk_n) + 1);
  end

  // group k: at q's clock (k 0, from pv), then one a clock (from qv)
  logic [1:0] gk_n;
  tag_t       gt;
  logic [45:0] gq [4];
  assign g_go = (th.v && th.j == 2'd2) || gk != 2'd0;
  assign gk_n = th.v && th.j == 2'd2 ? 2'd0 : gk;
  assign gt   = th.v && th.j == 2'd2 ? th : tq;
  always_comb for (int i = 0; i < 4; i++) gq[i] = th.v && th.j == 2'd2 ? pv[i][51:6] : qv[i];

  // the lanes' inputs (x), a group a clock; x_pass: the group's second entry
  logic        x_v, x_pass, x_dup;
  tag_t        xt;
  logic [1:0]  x_k;
  logic        x_two [DIV], x_neg [DIV];
  logic [44:0] x_n [DIV];
  logic [45:0] x_s [DIV], x_t [DIV];

  always_ff @(posedge clk) begin
    if (rst) begin
      x_v    <= 1'b0;
      x_pass <= 1'b0;
    end else if (ce) begin
      x_v    <= g_go;
      x_pass <= 1'b0;
    end else x_pass <= 1'b1;
    if (ce) begin
      xt    <= gt;
      x_k   <= gk_n;
      x_dup <= 1'b0;
      for (int l = 0; l < DIV; l++) begin
        automatic int          i = 32'(gk_n) * DIV + l;
        automatic logic [45:0] q = gq[i];
        automatic logic [45:0] s = sv[i];
        automatic logic [45:0] t = tv[i];
        automatic logic        w = sw[i] || tw[i];
        x_neg[l] <= gt.mode == 2'd0 && q[45];
        x_n[l]   <= q[45] ? ~q[44:0] : q[44:0];
        x_s[l]   <= s;
        x_t[l]   <= t;
        x_two[l] <= w;
        if (g_go && w) x_dup <= 1'b1;
      end
    end
  end

  // a group w/ two: hold the front a clock, the lanes see it twice
  assign ce = !(x_v && x_dup && !x_pass);

  // ------------------------------------------------------------------------------------------------ lanes
  logic        o_v [DIV];
  logic [1:0]  o_k [DIV];
  logic [24:0] o_s [DIV], o_t [DIV];
  for (genvar l = 0; l < DIV; l++) begin : g_lane
    crl_tsp_att_dl dl (
      .clk, .rst, .i_v(x_v), .i_pass(x_pass), .i_fin(!x_dup || x_pass), .i_two(x_two[l]), .i_mode(xt.mode),
      .i_neg(x_neg[l]), .i_n(x_n[l]), .i_s(x_s[l]), .i_t(x_t[l]), .i_tks(xt.tks), .i_tkt(xt.tkt), .i_k(x_k),
      .o_v(o_v[l]), .o_k(o_k[l]), .o_s(o_s[l]), .o_t(o_t[l])
    );
  end

  // ------------------------------------------------------------------------------------------------ words
  logic         if_v, if_full;
  logic [15:0]  if_q;
  logic [DIV*50-1:0] go_d;
  logic         done;
  crl_fifo #(.W(16), .LG(4)) inf (
    .clk, .rst, .push(t_v && ce), .d({t_sm, t_slot, t_prim, t_last, t_t}), .full(if_full), .pop(done), .v(if_v),
    .q(if_q)
  );

  // a group's pixels; the word goes out w/ the last group (the earlier ones wait in w)
  always_comb begin
    for (int l = 0; l < DIV; l++) go_d[l*50 +: 50] = {o_t[l], o_s[l]};
    done = o_v[0] && 32'(o_k[0]) == NG - 1;
  end
  assign c_push = done;

  if (NG > 1) begin : g_w
    logic [(NG-1)*DIV*50-1:0] w;
    always_ff @(posedge clk)
      for (int k = 0; k < NG - 1; k++)
        if (o_v[0] && 32'(o_k[0]) == k) w[k*DIV*50 +: DIV*50] <= go_d;
    assign c_d = {if_q, go_d, w};
  end else begin : g_nw
    assign c_d = {if_q, go_d};
  end
endmodule
