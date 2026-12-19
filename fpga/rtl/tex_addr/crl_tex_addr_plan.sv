// crl_tex_addr_plan: the fetch plan of one quad at a time (tev_fetch_plan's order, mdl_tev_shade's sampler calls, bit
// exact): the indirect fetches (map IND_REF, coordinate tc >> IND_SCALE, mask 15), then for every TEV stage the
// ind_px chain (IND_CMD wrap, matrix offset, add previous) and, for a stage with a texture, a request (map and
// coordinate of TEV_ORDER, mask sm). A quad with sm 0 makes none.
//
// The quad's coordinates (the stream of docs/fpga/RTL.md 4.7, a word a texcoord, the ones not sent are 0) are kept
// in an MLAB, two quads deep. A step is a clock when its IND_CMD offset is 0 and it doesn't add the previous
// stage's and has no IND_CMD wrap (the coordinate itself, for all 4 pixels at once) and for an indirect fetch w/o
// a scale; otherwise a component a clock (8 clocks through crl_tex_addr_ind, 5 more to drain). A step generator
// reads the plan's state a step a clock (and a clock a quad for the slot's), ahead of the steps (a 2 record
// queue). A stage whose offset uses an indirect texel waits for it (itx, from tex_filt, kept in an 8-entry ring until
// the quad is done).
// Every request takes a credit (a free word of the TEV's texel FIFO, returned by cr_v), an indirect one also a
// place in the itx ring; the request leaves on rq, its coordinates are prev (the chain's register, also the
// scratch of the indirect fetches), so the next step waits until it is taken: a request every 2 clocks at most.
module crl_tex_addr_plan #(
  parameter int CREDITS = 32
) (
  input  logic                   clk,
  input  logic                   rst,
  // coordinates
  input  logic                   cd_v,
  output logic                   cd_rdy,
  input  logic [3:0][1:0][24:0]  cd_tc,
  input  logic [2:0]             cd_i,
  input  logic                   cd_last,
  input  logic [5:0]             cd_prim,
  input  logic [1:0]             cd_slot,
  input  logic [3:0]             cd_sm,
  // indirect texels, credits
  input  logic                   itx_v,
  input  logic [3:0][23:0]       itx_d,
  input  logic                   cr_v,
  // state (crl_tex_addr_st)
  output logic [1:0]             ps_slot,
  input  logic [3:0]             ps_n,
  input  logic [2:0]             ps_nind,
  input  logic [23:0]            ps_iref,
  input  logic [15:0]            ps_isc0,
  input  logic [15:0]            ps_isc1,
  output logic [5:0]             ss_a,
  input  logic [6:0]             ss_ord,
  input  logic [20:0]            ss_ic,
  output logic [3:0]             mx_a,
  input  logic [71:0]            mx_d,
  // requests
  output logic                   rq_v,
  input  logic                   rq_take,
  output logic [2:0]             rq_mi,
  output logic [1:0]             rq_slot,
  output logic                   rq_ind,
  output logic [3:0]             rq_mask,
  output logic [3:0][1:0][24:0]  rq_st      // prev: held while rq_v
);
  localparam int CW = $clog2(CREDITS + 1);

  // ------------------------------------------------------------------------------------------------ coordinates
  (* ramstyle = "MLAB" *) logic [199:0] cmem [16];
  logic [1:0]   cb_full, cb_slot [2];
  logic [3:0]   cb_sm [2];
  logic [7:0]   cb_rcv [2];
  logic         wb;
  logic         rel /*verilator public_flat_rd*/;   // a quad done (the bench counts them)
  logic [1:0]   cb_gen;
  logic         rel_b;
  assign cd_rdy = !cb_full[wb];
  always_ff @(posedge clk) begin
    if (cd_v && cd_rdy) begin
      cmem[{wb, cd_i}]   <= cd_tc;
      cb_rcv[wb][cd_i]   <= 1'b1;
      if (cd_last) begin
        cb_full[wb] <= 1'b1;
        cb_slot[wb] <= cd_slot;
        cb_sm[wb]   <= cd_sm;
        wb          <= !wb;
      end
    end
    if (rel) begin
      cb_full[rel_b] <= 1'b0;
      cb_rcv[rel_b]  <= '0;
    end
    if (rst) begin
      cb_full <= '0;
      cb_rcv  <= '{default: '0};
      wb      <= 1'b0;
    end
  end

  // ------------------------------------------------------------------------------------------------ steps
  // a step's record: the quad (buffer, slot, sm, indirect stages; nop: sm 0, no step), last of the quad, indirect
  // fetch or stage (s0 the first stage), map, coordinate, texture, IND_CMD, the indirect scales; own (the offset
  // uses one of the quad's indirect texels), triv (a clock for all 4 pixels: the coordinate itself)
  typedef struct packed {
    logic        b;
    logic [1:0]  slot;
    logic [3:0]  sm;
    logic [2:0]  nind;
    logic        nop, first, last, ind, s0, tex, own, triv;
    logic [2:0]  mi, co;
    logic [20:0] ic;
    logic [3:0]  ss, ts;
  } rec_t;

  // the generator: buffer g_b, step g_j of the quad (g_s its stage); a clock to take the quad's slot state (gq)
  logic        g_b, g_on, g_init, g_push, gq_v;
  logic [4:0]  g_j, g_last;
  logic [3:0]  g_s;
  logic [1:0]  k, gq_slot;
  logic [3:0]  gq_sm;
  logic [2:0]  gq_nind;
  logic [23:0] gq_iref;
  logic [15:0] gq_isc0, gq_isc1;
  logic [7:0]  isc;
  rec_t        g;
  assign ps_slot = cb_slot[g_b];
  assign k       = g_j[1:0];
  assign ss_a    = {gq_slot, g_s};
  assign isc     = k[1] ? (k[0] ? gq_isc1[15:8] : gq_isc1[7:0]) : (k[0] ? gq_isc0[15:8] : gq_isc0[7:0]);
  assign g_on    = cb_full[g_b] && !cb_gen[g_b];
  assign g_init  = g_on && !gq_v;
  always_comb begin
    g       = '0;
    g.b     = g_b;
    g.slot  = gq_slot;
    g.sm    = gq_sm;
    g.nind  = gq_nind;
    g.nop   = gq_sm == 4'd0;
    g.first = g_j == 5'd0;
    g.last  = g.nop || g_j == g_last;
    g.ind   = g_j < 5'(gq_nind);
    g.s0    = g_j == 5'(gq_nind);
    if (g.ind) begin
      g.mi  = gq_iref[6 * k +: 3];
      g.co  = gq_iref[6 * k + 3 +: 3];
      g.tex = 1'b1;
      g.ss  = isc[3:0];
      g.ts  = isc[7:4];
    end else begin
      g.mi  = ss_ord[2:0];
      g.co  = ss_ord[5:3];
      g.tex = ss_ord[6];
      g.ic  = ss_ic;
    end
    g.own  = !g.ind && g.ic[10:9] != 2'd0 && g.ic[12:11] != 2'd3 && 3'(g.ic[1:0]) < g.nind;
    g.triv = g.ind ? g.ss == 4'd0 && g.ts == 4'd0
                   : (g.ic[10:9] == 2'd0 || g.ic[12:11] == 2'd3) && g.ic[20:13] == '0;
  end

  // the record queue: r (the step), n (the next)
  rec_t        r, n;
  logic        r_v, n_v, sd;
  assign g_push = g_on && gq_v && (!n_v || sd);

  always_ff @(posedge clk) begin
    if (g_init) begin
      gq_v    <= 1'b1;
      gq_slot <= cb_slot[g_b];
      gq_sm   <= cb_sm[g_b];
      gq_nind <= ps_nind;
      gq_iref <= ps_iref;
      gq_isc0 <= ps_isc0;
      gq_isc1 <= ps_isc1;
      g_last  <= 5'(ps_nind) + 5'(ps_n);
      g_j     <= '0;
      g_s     <= '0;
    end
    if (g_push) begin
      g_j <= g_j + 5'd1;
      if (!g.ind) g_s <= g_s + 4'd1;
      if (g.last) begin
        cb_gen[g_b] <= 1'b1;
        g_b         <= !g_b;
        gq_v        <= 1'b0;
      end
    end
    if (rel) cb_gen[rel_b] <= 1'b0;
    // r takes n, else the generator's
    if (!r_v || sd) begin
      r_v <= n_v || g_push;
      r   <= n_v ? n : g;
      n_v <= n_v && g_push;
      if (n_v && g_push) n <= g;
    end else if (g_push) begin
      n_v <= 1'b1;
      n   <= g;
    end
    if (rst) begin
      g_b    <= 1'b0;
      gq_v   <= 1'b0;
      cb_gen <= '0;
      r_v    <= 1'b0;
      n_v    <= 1'b0;
    end
  end

  // ------------------------------------------------------------------------------------------------ the step
  logic [CW-1:0] crd;
  logic          cnz;   // crd != 0, registered
  logic [3:0]  ia, iarr, idn, q_ib, ida;
  (* ramstyle = "MLAB" *) logic [95:0] imem [8];
  logic [1:0]  mid, bt;
  logic        ap, arr, ring;
  logic [3:0]  ra;
  logic [199:0] trow;
  logic [24:0] tc [4][2];
  logic [95:0] itr;
  logic [2:0]  ita;
  logic [3:0]  ia1;
  logic        q_ld;
  assign ia1  = ia + 4'd1;
  assign q_ld = (!r_v || sd) && (n_v ? n.first : g_push && g.first);
  assign mid  = r.ic[10:9];
  assign bt   = r.ic[1:0];
  assign ap   = r.ic[20];
  // arrived: iarr is past q_ib + bt (behind q_ib, by up to 8, while an earlier quad's texels are still coming);
  // ida = iarr - q_ib kept in a register, and arv[j] = ida > j (both candidates, a new quad's or this one's, made
  // before q_ld picks one)
  logic [3:0] ida_a, ida_b, arv, arv_a, arv_b;
  assign ida_a = iarr - ia + 4'(itx_v);
  assign ida_b = ida + 4'(itx_v);
  always_comb
    for (int j = 0; j < 4; j++) begin
      arv_a[j] = !ida_a[3] && ida_a > 4'(j);
      arv_b[j] = !ida_b[3] && ida_b > 4'(j);
    end
  assign arr  = arv[bt];
  assign ra   = r_v ? {r.b, r.co} : 4'd0;
  assign trow = cb_rcv[r.b][r.co] ? cmem[ra] : '0;
  assign ita  = 3'(q_ib + 4'(bt));
  assign itr  = 3'(bt) < r.nind ? imem[ita] : '0;
  assign mx_a = {r.slot, mid - 2'd1};
  always_comb
    for (int p = 0; p < 4; p++)
      for (int c = 0; c < 2; c++) tc[p][c] = trow[50 * p + 25 * c +: 25];

  // the component sequence (x_c), its drain (x_o)
  logic [24:0] prev [4][2];
  always_comb
    for (int p = 0; p < 4; p++)
      for (int c = 0; c < 2; c++) rq_st[p][c] = prev[p][c];
  logic        x_run, x_dr;
  logic [3:0]  x_c, x_o;
  logic        i_ov;
  logic [2:0]  i_otag;
  logic [24:0] i_os, pv;
  logic [4:0]  ie;
  logic [23:0] mw [3];
  logic [32:0] mrow;
  logic [1:0]  xp;
  logic        xr, x_v1;
  logic [2:0]  x_c1;
  logic [24:0] x_tc, x_pv;
  logic [23:0] x_it;
  assign xp = x_c[2:1];
  assign xr = x_c[0];
  always_comb begin
    for (int c = 0; c < 3; c++) mw[c] = mx_d[24 * c +: 24];
    ie = {mw[2][22], mw[1][23:22], mw[0][23:22]};
    for (int c = 0; c < 3; c++) mrow[11 * c +: 11] = x_c1[0] ? mw[c][21:11] : mw[c][10:0];
  end

  // X0: the component's coordinate, previous value and indirect texel registered (the rest of the step's state holds)
  crl_tex_addr_ind u_ind (
    .clk(clk), .en(1'b1), .i_v(x_v1), .i_tag(x_c1), .tc(x_tc), .it(x_it), .mrow(mrow), .ie(ie),
    .ic(r.ic), .r(x_c1[0]), .ind(r.ind), .sc(x_c1[0] ? r.ts : r.ss), .pv(x_pv), .o_v(i_ov), .o_tag(i_otag), .o_s(i_os)
  );
  // the previous stage's coordinate (the first stage's is 0), read before this step writes it
  assign pv = ap && !r.s0 && !r.ind ? prev[xp][xr] : 25'd0;
  always_ff @(posedge clk) begin
    x_v1 <= x_run;
    x_c1 <= x_c[2:0];
    x_tc <= tc[xp][xr];
    x_pv <= pv;
    x_it <= itr[24 * x_c[2:1] +: 24];
    if (rst) x_v1 <= 1'b0;
  end

  // what the step does this clock: prev (the request's coordinates while rq_v) is written only w/o a request out
  logic can, cnr, s_ok, s_triv, s_go, s_fin, tk_cr, tk_it, ld;
  always_comb begin
    can    = cnz && (!r.ind || ring);
    cnr    = !r.tex || can;
    s_ok   = r_v && !r.nop && !rq_v && (!r.own || arr);
    s_triv = s_ok && r.triv && cnr;
    s_go   = s_ok && !r.triv && !x_dr;
    s_fin  = s_ok && !r.triv && x_dr && !x_run && x_o == 4'd8 && cnr;
    sd     = (r_v && r.nop) || s_triv || s_fin;
    ld     = (s_triv || s_fin) && r.tex;
    tk_cr  = ld;
    tk_it  = ld && r.ind;
  end
  assign rel   = sd && r.last;
  assign rel_b = r.b;

  always_ff @(posedge clk) begin
    if (rq_take) rq_v <= 1'b0;
    if (ld) begin
      rq_v    <= 1'b1;
      rq_mi   <= r.mi;
      rq_slot <= r.slot;
      rq_ind  <= r.ind;
      rq_mask <= r.ind ? 4'd15 : r.sm;
    end
    for (int p = 0; p < 4; p++)
      for (int c = 0; c < 2; c++)
        if (s_triv) prev[p][c] <= tc[p][c];
        else if (i_ov && i_otag == 3'(2 * p + c)) prev[p][c] <= i_os;
    if (s_go) begin
      x_run <= 1'b1;
      x_dr  <= 1'b1;
      x_c   <= '0;
      x_o   <= '0;
    end else if (x_run) begin
      x_c <= x_c + 4'd1;
      if (x_c == 4'd7) x_run <= 1'b0;
    end
    if (i_ov) x_o <= x_o + 4'd1;
    if (s_fin) x_dr <= 1'b0;
    // a quad's first step: its itx base
    // a quad's last step is a stage (tk_it 0), so its next quad's base is ia
    if (q_ld) q_ib <= ia;
    ida <= q_ld ? ida_a : ida_b;
    arv <= q_ld ? arv_a : arv_b;
    if (rel) idn <= ia;
    // room in the itx ring for an indirect request: ia - iarr, ia - idn < 8 next clock
    ring <= 4'((tk_it ? ia1 : ia) - (itx_v ? iarr + 4'd1 : iarr)) < 4'd8 &&
            4'((tk_it ? ia1 : ia) - (rel ? ia : idn)) < 4'd8;
    if (itx_v) begin
      imem[iarr[2:0]] <= itx_d;
      iarr            <= iarr + 4'd1;
    end
    if (cr_v != tk_cr) crd <= cr_v ? crd + CW'(1) : crd - CW'(1);
    cnz <= cr_v != tk_cr ? cr_v || crd != CW'(1) : crd != '0;
    if (tk_it) ia <= ia1;
    if (rst) begin
      rq_v  <= 1'b0;
      x_run <= 1'b0;
      x_dr  <= 1'b0;
      crd   <= CW'(CREDITS);
      cnz   <= CREDITS != 0;
      ia    <= '0;
      iarr  <= '0;
      idn   <= '0;
      ida   <= '0;
      arv   <= '0;
      q_ib  <= '0;
      ring  <= 1'b1;
    end
  end
endmodule
