// crl_copy: the r0 copy unit (docs/fpga/RTL.md 6.11, interfaces 4.10, 4.11, 4.13, 4.14; COMMANDS.md 7.3, 9.2). EFB
// copies to the XFB and to textures and the clears after them, bit exact w/ mdl_copy (fpga/model/mdl_copy.cpp:
// copy_xfb, copy_tex, ring_walk, filt, xfb_row, tex_px, copy_clear; mdl_efb_rd, mdl_efb_dec / enc, gv_wmask, the
// mdl_tc_drop kinds 3 and 4). A COPY's 14 BP words come in ring order on cy_*; the unit then
//   setup   decodes them (crl_copy_pkg cfg_t), writes the filter's nibble tables, counts the texture rows in RAM and,
//           for an XFB copy, drops the stale texture lines (invalidate kind 4)
//   run     walks the source grid (crl_copy_walk) on rows the fetcher loads (crl_copy_fetch, crl_copy_rf) and writes
//           XFB lines (crl_copy_xfb) or texture blocks (crl_copy_tex) through the line writer
//   clear   (BP_COPY bit 11) crl_copy_clr
//   drop    a texture copy's written rows (invalidate kind 3 each)
// and pulses cy_done once every write was taken by the port (wr_idle). The memory master (4.11): reads into a 32 beat
// FIFO (issued only w/ room for all their beats), writes from the line writer (a 32-byte line as a 2-beat burst, or a
// clear's beat). Guest RAM lines: GUEST_FWD 0 at guest_top - 32 - L, bytes reversed (COMMANDS.md 3.3). The ring
// (2 tiles of 16 x 16 pixels, 2 M10K banks by x & 1) has its debug port cr_* while the unit is idle.
// Params: PX grid pixels a clock (1, 2), LL lerps a clock (1, 2, 4). No polly2 source (polly2 has no copy unit).
(* multstyle = "logic" *)
module crl_copy
  import crl_copy_pkg::*;
#(
  parameter int PX = 1,
  parameter int LL = 2
) (
  input  logic          clk,
  input  logic          rst,
  // copy command port (4.14)
  input  logic          cy_v,
  output logic          cy_rdy,
  input  logic [31:0]   cy_d,
  output logic          cy_done,
  input  logic          cr_we,
  input  logic          cr_re,
  input  logic [8:0]    cr_a,
  input  logic [31:0]   cr_wd,
  output logic [31:0]   cr_rd,
  input  logic [31:0]   efb_base,
  input  logic [31:0]   guest_top,
  input  logic [31:0]   guest_size,
  input  logic          guest_fwd,
  // tile state port (4.13)
  output logic          ts_re,
  output logic [8:0]    ts_t,
  input  logic [73:0]   ts_rd,
  output logic          ts_we,
  output logic [8:0]    ts_wt,
  output logic [73:0]   ts_wd,
  output logic          fl_v,
  input  logic          fl_rdy,
  output logic [8:0]    fl_t,
  input  logic          fl_done,
  // memory master (4.11)
  output logic          m_rd,
  output logic          m_wr,
  output logic [31:0]   m_a,
  output logic [7:0]    m_n,
  output logic [127:0]  m_wd,
  output logic [15:0]   m_be,
  input  logic          m_wait,
  input  logic          m_rv,
  input  logic [127:0]  m_rd_d,
  input  logic          wr_idle,
  // tex_l1 invalidates (6.5)
  output logic          inv_v,
  input  logic          inv_rdy,
  output logic [2:0]    inv_kind,
  output logic [31:0]   inv_lo,
  output logic [31:0]   inv_hi
);
  // ---- the command's words (the bits the unit reads)
  typedef enum logic [3:0] {P_IDLE, P_WD, P_WH, P_NB, P_SET, P_PRE, P_RUN, P_CLR, P_INV, P_FIN} ps_t;
  ps_t         ps;
  logic [3:0]  wi;
  logic [19:0] w_src, w_size;
  logic [20:0] w_dst;
  logic [9:0]  w_str;
  logic [8:0]  w_ys;
  logic [15:0] w_ar, w_gb;
  logic [23:0] w_z, w_f0;
  logic [17:0] w_f1;
  logic [2:0]  w_pc;
  logic [1:0]  w_bl;
  logic [4:0]  w_zm;
  logic [16:0] w_cp;
  assign cy_rdy = ps == P_IDLE;
  // a word is taken into a register first (it comes out of the cp's RAM), a clock later it is in its place
  logic        cd_v;
  logic [3:0]  cd_i;
  logic [31:0] cd;
  always_ff @(posedge clk) begin
    cd_v <= !rst && cy_v && cy_rdy;
    cd_i <= wi;
    cd   <= cy_d;
  end
  always_ff @(posedge clk)
    if (cd_v)
      case (cd_i)
        4'd0: w_src <= cd[19:0];
        4'd1: w_size <= cd[19:0];
        4'd2: w_dst <= cd[20:0];
        4'd3: w_str <= cd[9:0];
        4'd4: w_ys <= cd[8:0];
        4'd5: w_ar <= cd[15:0];
        4'd6: w_gb <= cd[15:0];
        4'd7: w_z <= cd[23:0];
        4'd8: w_f0 <= cd[23:0];
        4'd9: w_f1 <= cd[17:0];
        4'd10: w_pc <= cd[2:0];
        4'd11: w_bl <= cd[4:3];
        4'd12: w_zm <= cd[4:0];
        default: w_cp <= cd[16:0];
      endcase

  // ---- the static state: the output size (registered in P_WH), the blocks (P_NB), the rest (P_SET)
  cfg_t cfg, cn;
  logic [10:0] ow, oh, ow_r, oh_r;
  logic [8:0]  nbx, nby, nbx_r, nby_r;
  always_ff @(posedge clk) begin
    ow_r  <= ow;
    oh_r  <= oh;
    nbx_r <= nbx;
    nby_r <= nby;
  end
  logic [14:0] rowb, rowb_r;       // a texture block row's bytes (registered at setup)
  always_comb begin
    logic [10:0] w0, h0;
    logic [9:0]  sx;
    sx = w_src[9:0];
    w0 = 11'(w_size[9:0]) + 11'd1;
    h0 = 11'(w_size[19:10]) + 11'd1;
    cn.fmt    = w_pc;
    cn.z      = w_pc == 3'd3;
    cn.xfb    = w_cp[14];
    cn.half   = w_cp[9];
    cn.tf     = w_cp[6:4];
    cn.inten  = w_pc != 3'd3 && w_cp[6:4] <= 3'd3 && !w_cp[3];
    cn.gam    = w_cp[8:7] != 2'd0;
    cn.g22    = w_cp[8:7] != 2'd1;
    cn.ct     = w_cp[0];
    cn.cb     = w_cp[1];
    cn.fm     = w_cp[13:12];
    cn.x0     = {sx[9:1], 1'b0};
    cn.y0     = w_src[19:10];
    cn.hsz    = 11'(w_size[19:10]);
    cn.w      = w0;
    cn.h      = h0;
    cn.wp     = 7'(w_f0[5:0]) + 7'(w_f0[11:6]);
    cn.wc     = 8'(w_f0[17:12]) + 8'(w_f0[23:18]) + 8'(w_f1[5:0]);
    cn.wn     = 7'(w_f1[11:6]) + 7'(w_f1[17:12]);
    cn.s      = !w_cp[10] || w_ys == 9'd0 ? 9'd256 : w_ys;
    cn.dst    = {w_dst, 5'd0};
    cn.stride = {w_str, 5'd0};
    cn.bwl    = (w_cp[6:4] == 3'd0 || w_cp[6:4] == 3'd1 || w_cp[6:4] == 3'd2 || w_cp[6:4] == 3'd7) ? 2'd3 : 2'd2;
    cn.bhl    = w_cp[6:4] == 3'd0 ? 2'd3 : 2'd2;
    cn.b64    = w_cp[6:4] == 3'd6;
    ow        = w_cp[9] ? (w0 + 11'd1) >> 1 : w0;
    oh        = w_cp[9] ? (h0 + 11'd1) >> 1 : h0;
    nbx       = 9'((ow_r + (11'd1 << cn.bwl) - 11'd1) >> cn.bwl);
    nby       = 9'((oh_r + (11'd1 << cn.bhl) - 11'd1) >> cn.bhl);
    cn.nbx    = nbx_r;
    cn.nby    = nby_r;
    rowb      = 15'(nbx_r) << (3'd5 + 3'(cn.b64));
    if (w_cp[14]) begin
      cn.gw = (w0 + 11'd15) & ~11'd15;
      cn.gh = h0;
      cn.cw = (w0 + 11'd1) & ~11'd1;
    end else begin
      cn.gw = 11'((12'(nbx_r) << cn.bwl) << w_cp[9]);
      cn.gh = 11'((12'(nby_r) << cn.bhl) << w_cp[9]);
      cn.cw = w0;
    end
    cn.oxv    = sx[0];
    cn.ox     = w0 < 11'd16 ? 4'(w0 - 11'd1) : 4'd15;
    cn.st     = w_pc != 3'd3 && h0[0] && (cn.wp != 7'd0 || cn.wn != 7'd0);
    cn.ts     = {1'b0, w_size[19:14], 4'd0};
    cn.n      = 4'((5'(w_size[13:10]) + 5'd2) >> 1);
    cn.t0     = w_cp[0] && w_size[19:14] == 6'd0;
    cn.sn     = cn.st && !cn.t0 && !cn.n[0];
    cn.sl     = 13'(w_src[19:10]) + 13'(cn.ts) - (w_cp[1] ? 13'd2 : 13'd1);
    cn.stg    = !w_cp[14] && w_cp[9] && 15'({w_str, 5'd0}) < rowb;
  end

  // ---- setup: filter tables, rows in RAM, the XFB invalidate
  logic [4:0]  ta;
  logic [11:0] ap, ac, an;
  logic [8:0]  nr;
  logic [27:0] ra;
  logic [32:0] re_r;               // the rows' ends in two steps, a row a clock: the sum, its compare
  logic        re_v, rk_r, rk_v;
  logic        nr_done, go_run, go_clr;
  logic        i4;                 // the kind 4 invalidate is out
  logic        walk_done, clr_done;
  logic        lr_empty, m_idle;
  always_ff @(posedge clk) begin
    if (rst) begin
      ps      <= P_IDLE;
      wi      <= '0;
      cy_done <= 1'b0;
      inv_v   <= 1'b0;
      go_run  <= 1'b0;
      go_clr  <= 1'b0;
    end else begin
      cy_done <= 1'b0;
      go_run  <= 1'b0;
      go_clr  <= 1'b0;
      if (inv_v && inv_rdy) inv_v <= 1'b0;
      case (ps)
        P_IDLE:
          if (cy_v) begin
            wi <= wi + 4'd1;
            if (wi == 4'd13) begin
              wi <= '0;
              ps <= P_WD;
            end
          end
        P_WD: ps <= P_WH;  // the last word goes in its place
        P_WH: ps <= P_NB;
        P_NB: ps <= P_SET;
        P_SET: begin
          cfg     <= cn;
          rowb_r  <= rowb;
          ta      <= '0;
          ap      <= '0;
          ac      <= '0;
          an      <= '0;
          nr      <= '0;
          re_v    <= 1'b0;
          rk_v    <= 1'b0;
          ra      <= {2'd0, cn.dst};
          nr_done <= cn.xfb;
          i4      <= !cn.xfb;
          ps      <= P_PRE;
        end
        P_PRE: begin
          if (!ta[4]) begin
            ta <= ta + 5'd1;
            ap <= ap + 12'(cfg.wp);
            ac <= ac + 12'(cfg.wc);
            an <= an + 12'(cfg.wn);
          end
          if (!nr_done) begin
            re_v <= 1'b1;
            re_r <= {5'd0, ra} + 33'(rowb_r);
            ra   <= ra + 28'(cfg.stride);
            rk_v <= re_v;
            rk_r <= re_r <= {1'b0, guest_size};
            // row nr's; the rows behind it are dropped at the last one (ra is set again for the invalidates)
            if (rk_v) begin
              if (nr != cfg.nby && rk_r) nr <= nr + 9'd1;
              else nr_done <= 1'b1;
            end
          end
          if (!i4 && !inv_v) begin
            inv_v    <= 1'b1;
            inv_kind <= 3'd4;
            inv_lo   <= '0;
            inv_hi   <= '0;
            i4       <= 1'b1;
          end
          if (ta[4] && nr_done && i4 && !inv_v) begin
            ps     <= P_RUN;
            go_run <= 1'b1;
          end
        end
        P_RUN:
          if (walk_done && !go_run) begin
            ps     <= w_cp[11] ? P_CLR : P_INV;
            go_clr <= w_cp[11];
            ra     <= {2'd0, cfg.dst};
            nr_done <= cfg.xfb || nr == 9'd0;
          end
        P_CLR:
          if (clr_done && !go_clr) ps <= P_INV;
        P_INV:
          // a texture copy's rows: [dst + r stride, + nbx bsz) each
          if (nr_done && !inv_v) ps <= P_FIN;
          else if (!inv_v) begin
            inv_v    <= 1'b1;
            inv_kind <= 3'd3;
            inv_lo   <= {4'd0, ra};
            inv_hi   <= {4'd0, ra} + 32'(rowb_r);
            ra       <= ra + 28'(cfg.stride);
            nr       <= nr - 9'd1;
            nr_done  <= nr == 9'd1;
          end
        P_FIN:
          if (wr_idle && lr_empty && m_idle) begin
            ps      <= P_IDLE;
            cy_done <= 1'b1;
          end
        default: ps <= P_IDLE;
      endcase
    end
  end

  // ---- the parts
  logic        dq_v, dq_pop, lr_v, lr_pop;
  logic [15:0] dq_d;
  logic [34:0] lr_d;
  logic [7:0]  rf_lseq, w_dseq, w_tile;
  logic [1:0][95:0] sets;
  logic [2:0][5:0]  rf_a;
  logic [2:0][47:0] rf_d;
  logic        f_ts_re, c_ts_re;
  logic [8:0]  f_ts_t, c_ts_t;
  logic        f_rq_v, t_rq_v, c_rq_v, f_ack, t_ack, c_ack;
  logic [21:0] f_rq_a, t_rq_a, c_rq_a;
  logic [5:0]  f_rq_n, t_rq_n, c_rq_n;
  logic        fq_v, r_fq_pop, t_fq_pop, c_fq_pop;
  logic [127:0] fq_d;
  logic        rg_re, t_re;
  logic [7:0]  rg_ra, t_ra, rg_wa;
  logic [1:0]  rg_we;
  logic [63:0] rg_wd;
  logic [31:0] rde, rdo;
  logic        lb_we;
  logic [4:0]  lb_wa;
  logic [31:0] lb_wd;
  logic [10:0] lb_rows;
  logic [11:0] le4;
  logic        ls_v, ls_done, tt_v, tt_par, tt_done, t_busy;
  logic [5:0]  ls_g, tt_g;
  logic [6:0]  tt_ty;
  logic        tw_we;
  logic        xg_v, tg_v, cg_v, xg_last, tg_last, cg_last, tg_guest, lr_rdy, wq_idle;
  logic [31:0] xg_d, tg_d, cg_d;
  logic [25:0] xg_a, tg_a;
  logic [21:0] cg_a;
  logic [15:0] cg_be;

  assign tw_we = ps == P_PRE && !ta[4];

  crl_copy_walk #(.PX(PX)) u_walk (
    .clk(clk), .rst(rst), .cfg(cfg), .go(go_run), .done(walk_done),
    .dq_v(dq_v), .dq_d(dq_d), .dq_pop(dq_pop), .rf_lseq(rf_lseq), .w_dseq(w_dseq), .w_tile(w_tile),
    .rf_a(rf_a), .rf_d(rf_d),
    .tw_we(tw_we), .tw_a(ta[3:0]), .tw_p(ap), .tw_c(ac), .tw_n(an),
    .rg_re(rg_re), .rg_ra(rg_ra), .rg_rde(rde), .rg_rdo(rdo), .rg_we(rg_we), .rg_wa(rg_wa), .rg_wd(rg_wd),
    .lb_we(lb_we), .lb_wa(lb_wa), .lb_wd(lb_wd), .lb_rows(lb_rows), .le4(le4),
    .ls_v(ls_v), .ls_g(ls_g), .ls_done(ls_done),
    .tt_v(tt_v), .tt_g(tt_g), .tt_ty(tt_ty), .tt_par(tt_par), .tt_done(tt_done));

  crl_copy_fetch u_fetch (
    .clk(clk), .rst(rst), .cfg(cfg), .go(go_run),
    .dq_v(dq_v), .dq_d(dq_d), .dq_pop(dq_pop), .w_dseq(w_dseq), .w_tile(w_tile),
    .lr_v(lr_v), .lr_d(lr_d), .lr_pop(lr_pop), .rf_lseq(rf_lseq), .sets(sets),
    .ts_re(f_ts_re), .ts_t(f_ts_t), .ts_rd(ts_rd),
    .rq_v(f_rq_v), .rq_a(f_rq_a), .rq_n(f_rq_n), .rq_ack(f_ack));

  crl_copy_rf u_rf (
    .clk(clk), .rst(rst), .go(go_run), .lr_v(lr_v), .lr_d(lr_d), .lr_pop(lr_pop), .sets(sets),
    .fq_v(fq_v), .fq_d(fq_d), .fq_pop(r_fq_pop), .w_dseq(w_dseq), .rf_lseq(rf_lseq), .ra(rf_a), .rd(rf_d));

  crl_copy_xfb #(.LL(LL)) u_xfb (
    .clk(clk), .rst(rst), .cfg(cfg), .guest_size(guest_size), .fwd(guest_fwd),
    .ls_v(ls_v), .ls_g(ls_g), .ls_done(ls_done),
    .lb_we(lb_we), .lb_wa(lb_wa), .lb_wd(lb_wd), .lb_rows(lb_rows), .le4(le4),
    .g_v(xg_v), .g_d(xg_d), .g_last(xg_last), .g_a(xg_a), .g_rdy(lr_rdy));

  crl_copy_tex u_tex (
    .clk(clk), .rst(rst), .cfg(cfg), .fwd(guest_fwd), .nr(nr), .wq_idle(wq_idle),
    .tt_v(tt_v), .tt_g(tt_g), .tt_ty(tt_ty), .tt_par(tt_par), .tt_done(tt_done), .busy(t_busy),
    .r_re(t_re), .r_ra(t_ra), .r_rde(rde), .r_rdo(rdo),
    .rq_v(t_rq_v), .rq_a(t_rq_a), .rq_n(t_rq_n), .rq_ack(t_ack),
    .fq_v(fq_v), .fq_d(fq_d), .fq_pop(t_fq_pop),
    .g_v(tg_v), .g_d(tg_d), .g_last(tg_last), .g_a(tg_a), .g_guest(tg_guest), .g_rdy(lr_rdy));

  crl_copy_clr u_clr (
    .clk(clk), .rst(rst), .go(go_clr), .done(clr_done),
    .sx(w_src[9:0]), .sy(w_src[19:10]), .wsz(w_size[9:0]), .hsz(w_size[19:10]), .cb(w_cp[1]),
    .ar(w_ar), .gb(w_gb), .zv(w_z), .fmt(w_pc), .bl(w_bl), .zm(w_zm),
    .ts_re(c_ts_re), .ts_t(c_ts_t), .ts_rd(ts_rd), .ts_we(ts_we), .ts_wt(ts_wt), .ts_wd(ts_wd),
    .fl_v(fl_v), .fl_rdy(fl_rdy), .fl_t(fl_t), .fl_done(fl_done),
    .rq_v(c_rq_v), .rq_a(c_rq_a), .rq_n(c_rq_n), .rq_ack(c_ack),
    .fq_v(fq_v), .fq_d(fq_d), .fq_pop(c_fq_pop),
    .g_v(cg_v), .g_d(cg_d), .g_last(cg_last), .g_a(cg_a), .g_be(cg_be), .g_rdy(lr_rdy));

  assign ts_re = f_ts_re || c_ts_re;
  assign ts_t  = c_ts_re ? c_ts_t : f_ts_t;

  // ---- the ring: even / odd banks, the walker's, the texture engine's or the debug port
  logic        idle_p;
  logic        re;
  logic [7:0]  rra;
  logic [1:0]  we;
  logic [7:0]  wa;
  logic [63:0] wd;
  logic        cr_x, cr_v;
  assign idle_p = ps == P_IDLE;
  always_comb begin
    if (idle_p) begin
      re  = cr_re;
      rra = cr_a[8:1];
      we  = {cr_we && cr_a[0], cr_we && !cr_a[0]};
      wa  = cr_a[8:1];
      wd  = {cr_wd, cr_wd};
    end else begin
      re  = t_busy ? t_re : rg_re;
      rra = t_busy ? t_ra : rg_ra;
      we  = rg_we;
      wa  = rg_wa;
      wd  = rg_wd;
    end
  end
  crl_sdp #(.W(32), .D(256)) u_rge (.clk(clk), .we(we[0]), .wa(wa), .wd(wd[31:0]), .re(re), .ra(rra), .rd(rde));
  crl_sdp #(.W(32), .D(256)) u_rgo (.clk(clk), .we(we[1]), .wa(wa), .wd(wd[63:32]), .re(re), .ra(rra), .rd(rdo));
  always_ff @(posedge clk) begin
    cr_x <= cr_a[0];
    cr_v <= cr_re;
    if (cr_v) cr_rd <= cr_x ? rdo : rde;
  end

  // ---- read FIFO
  crl_copy_fq u_fq (.clk(clk), .rst(rst), .push(m_rv), .d(m_rd_d), .pop(r_fq_pop || t_fq_pop || c_fq_pop), .v(fq_v),
    .q(fq_d));

  // ---- the line writer: 8 groups (32 bytes) a line, then a write
  logic [255:0] lr;
  logic [3:0]   lr_cnt;
  logic [31:0]  ld_a;
  logic         ld_n1;
  logic [15:0]  ld_be;
  logic         g_v, g_last, g_guest, g_n1;
  logic [31:0]  g_d;
  logic [25:0]  g_a;
  logic [15:0]  g_be;
  logic         lr_take;
  always_comb begin
    g_v     = xg_v || tg_v || cg_v;
    g_d     = (xg_v ? xg_d : 32'd0) | (tg_v ? tg_d : 32'd0) | (cg_v ? cg_d : 32'd0);
    g_last  = (xg_v && xg_last) || (tg_v && tg_last) || (cg_v && cg_last);
    g_a     = (xg_v ? xg_a : 26'd0) | (tg_v ? tg_a : 26'd0) | (cg_v ? {4'd0, cg_a} : 26'd0);
    g_guest = xg_v || (tg_v && tg_guest);
    g_n1    = cg_v;
    g_be    = cg_v ? cg_be : 16'hffff;
    lr_rdy  = lr_cnt != 4'd8;
    lr_empty = lr_cnt == 4'd0;
  end
  always_ff @(posedge clk) begin
    if (rst) lr_cnt <= '0;
    else if (lr_take) lr_cnt <= '0;
    else if (g_v && lr_rdy) lr_cnt <= lr_cnt + 4'd1;
    if (g_v && lr_rdy) begin
      lr <= {g_d, lr[255:32]};
      if (g_last) begin
        // guest: GUEST_FWD 1 top + pa, 0 top - 32 - pa; else an EFB offset (EFB_BASE is 4 MB aligned)
        ld_a  <= g_guest ? guest_top + (guest_fwd ? {6'd0, g_a} : ~{6'd0, g_a} - 32'd31) : {efb_base[31:22], g_a[21:0]};
        ld_n1 <= g_n1;
        ld_be <= g_be;
      end
    end
  end

  // ---- the memory master: a write burst from the line writer first, else a read w/ room in the FIFO. A read request is
  // held here first (nq): its client's ack is a register (the port's ready comes late and has the clients' states and the
  // fetcher's tags behind it), and a request waits for the port or the room here while its client goes on. W/ no command
  // at the port (registers only) the request goes straight there: no clock for the hold
  logic [5:0]   out;               // beats read and not yet popped
  logic [127:0] wb2;
  logic         wbt, taken, last, free, grant, two, rq, dir;
  logic         nq_v;
  logic [21:0]  nq_a;
  logic [5:0]   nq_n, gn;
  logic [21:0]  ga;
  always_comb begin
    taken   = (m_rd || m_wr) && !m_wait;
    last    = m_rd || (m_wr && (wbt || m_n == 8'd1));
    free    = !(m_rd || m_wr) || (taken && last);
    lr_take = free && lr_cnt == 4'd8;
    rq      = f_rq_v || t_rq_v || c_rq_v;
    ga      = nq_v ? nq_a : f_rq_v ? f_rq_a : t_rq_v ? t_rq_a : c_rq_a;
    gn      = nq_v ? nq_n : f_rq_v ? f_rq_n : t_rq_v ? t_rq_n : c_rq_n;
    dir     = !nq_v && rq && !(m_rd || m_wr) && lr_cnt != 4'd8 && 7'(out) + 7'(gn) <= 7'd32;
    grant   = nq_v ? free && !lr_take && 7'(out) + 7'(gn) <= 7'd32 : dir;
    f_ack   = !nq_v && f_rq_v;
    t_ack   = !nq_v && !f_rq_v && t_rq_v;
    c_ack   = !nq_v && !f_rq_v && !t_rq_v && c_rq_v;
    two     = m_wr && !wbt && m_n != 8'd1;  // a line's second beat is to come (wb2)
    m_idle  = !(m_rd || m_wr);
    wq_idle = wr_idle && lr_empty && m_idle;
  end
  logic [5:0] popn;
  assign popn = 6'(r_fq_pop || t_fq_pop || c_fq_pop);
  always_ff @(posedge clk) begin
    if (rst) begin
      m_rd <= 1'b0;
      m_wr <= 1'b0;
      out  <= '0;
      nq_v <= 1'b0;
    end else begin
      nq_v <= nq_v ? !grant : rq && !dir;
      out <= out + (grant ? gn : 6'd0) - popn;
      if (free) begin
        m_rd <= grant;
        m_wr <= lr_take;
        wbt  <= 1'b0;
        if (lr_take) begin
          m_a  <= ld_a;
          m_n  <= ld_n1 ? 8'd1 : 8'd2;
          m_be <= ld_be;
        end else begin
          m_a <= {efb_base[31:22], ga};
          m_n <= 8'(gn);
        end
      end else if (taken && m_wr) wbt <= 1'b1;
    end
    if (!nq_v) begin
      nq_a <= ga;
      nq_n <= gn;
    end
    // the write data: which beat from registers, the port's ready only holds it
    if (!m_wr || !m_wait) m_wd <= two ? wb2 : lr[127:0];
    if (!two) wb2 <= lr[255:128];
  end

`ifndef SYNTHESIS
  // the blocks from the words themselves
  logic [10:0] c_ow, c_oh;
  always_comb begin
    c_ow = w_cp[9] ? (11'(w_size[9:0]) + 11'd2) >> 1 : 11'(w_size[9:0]) + 11'd1;
    c_oh = w_cp[9] ? (11'(w_size[19:10]) + 11'd2) >> 1 : 11'(w_size[19:10]) + 11'd1;
  end
  always_ff @(posedge clk)
    if (!rst && ps == P_SET && (cd_v || nbx_r != 9'((c_ow + (11'd1 << cn.bwl) - 11'd1) >> cn.bwl) ||
                                nby_r != 9'((c_oh + (11'd1 << cn.bhl) - 11'd1) >> cn.bhl)))
      $error("crl_copy: %0d x %0d blocks", nbx_r, nby_r);
  // the rows in RAM: row nr's end
  always_ff @(posedge clk)
    if (!rst && ps == P_PRE && !nr_done && rk_v &&
        rk_r != (33'(cfg.dst) + 33'(nr) * 33'(cfg.stride) + 33'(rowb_r) <= {1'b0, guest_size}))
      $error("crl_copy: row %0d's end", nr);
  // a copy ends w/ no read held or on its way, and its data held while the port waits
  logic         h_q;
  logic [127:0] h_d;
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk) begin
    if (rst) seen <= 1'b1;
    h_q <= !rst && m_wr && m_wait;
    h_d <= m_wd;
    if (seen && !rst && cy_done && (nq_v || out != 6'd0)) $error("crl_copy: done w/ a read held or beats to come");
    if (seen && !rst && 2'(f_ack) + 2'(t_ack) + 2'(c_ack) > 2'd1) $error("crl_copy: two clients acked");
    if (seen && !rst && h_q && m_wd != h_d) $error("crl_copy: the write data moved while the port waits");
  end
`endif

endmodule
