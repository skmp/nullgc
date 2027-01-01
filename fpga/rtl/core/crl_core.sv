// crl_core: every r0 unit in one clock (docs/fpga/RTL.md 6.15, 6.16): what the board instantiates and core_sim runs.
// The wiring of 6.15 and nothing else: the zb inverter (pe.zb = !isp_hsr.zb: tile 0 goes into the PE's buffer 1 and
// is SWAPped in), the idle ANDs (4.16), the invalidate mux (the copy's while it sends one, else the cp's) and the
// resets (every unit but mem and the cp: rst || srst, the cp's SOFT_RESET: srst only after its gate saw mem's idle,
// sgate holding tex_l1's and the copy's new bursts back till then; each unit's a register of its own).
//   the stream   cp -> isp_raster -> isp_hsr -> tsp_att -> tev -> fog -> pe; tsp_att -> tex_addr -> tex_l1 ->
//                tex_filt -> tev (texels), tex_filt -> tex_addr (itx), tev -> tex_addr (credits)
//   setup store  the cp's port A to isp_raster, B to tsp_att (PR_LAT 2)
//   state port   one broadcast from the cp; bp_h, st_isp, st_wmask to the units that take them
//   memory       mem's masters: 0 the VI (vi_*), 1 the tile engine (inside mem), 2 tex_l1, 3 the cp, 4 the copy
module crl_core #(
  parameter int LANES  = 2,                 // tev
  parameter int DIV    = 2,                 // tsp_att
  parameter int PIPES  = 2,                 // tex_addr , tex_l1 , tex_filt
  parameter int STRIPS = 0,                 // cp : strip records (1) , list records too (2)
  parameter int CPX    = 1,                 // copy PX (2: the plan's rate , an owner decision)
  parameter int RAM_SZ = 24 * 1024 * 1024   // tex_addr: GUEST_SIZE
) (
  input  logic         clk,
  input  logic         rst,
  // register port (4.15)
  input  logic [7:0]   rg_a,
  input  logic         rg_rd,
  input  logic         rg_wr,
  input  logic [31:0]  rg_wd,
  output logic         rg_wait,
  output logic         rg_rdv,
  output logic [31:0]  rg_rd_d,
  output logic         irq,
  // the F2SDRAM port (6.13): av_a the 16-byte word address
  output logic [27:0]  av_a,
  output logic [7:0]   av_n,
  output logic         av_rd,
  output logic         av_wr,
  output logic [127:0] av_wd,
  output logic [15:0]  av_be,
  input  logic         av_wait,
  input  logic         av_rv,
  input  logic [127:0] av_rd_d,
  // the board's VI (mem's master 0 , read only)
  input  logic         vi_rd,
  input  logic [31:0]  vi_a,
  input  logic [7:0]   vi_n,
  output logic         vi_wait,
  output logic         vi_rv,
  output logic [127:0] vi_d,
  output logic [31:0]  guest_top,
  output logic         guest_fwd,
  // the bench: a command started / retired
  output logic         dbg_ev_v,
  output logic [7:0]   dbg_ev_op,
  output logic         dbg_ev_end
);
  localparam int TYW = 5;
  localparam int TW  = 5 + TYW;
  localparam int NS  = PIPES * 4;

  logic srst /*verilator public_flat_rd*/, sgate;
  // a unit's reset: a register near it that nothing merges or moves (one net for all, its OR retimed into the units,
  // was the 100 MHz fit's critical path). A clock after rst / srst: srst is 16 clocks, and a unit that comes out a
  // clock after the cp is idle and takes nothing in that clock
  (* preserve, dont_merge, dont_retime *) logic r_isp, r_hsr, r_att, r_ta, r_l1, r_tf, r_tev, r_fog, r_pe, r_cpy, r_mem;
  always_ff @(posedge clk) begin
    r_isp <= rst || srst;
    r_hsr <= rst || srst;
    r_att <= rst || srst;
    r_ta  <= rst || srst;
    r_l1  <= rst || srst;
    r_tf  <= rst || srst;
    r_tev <= rst || srst;
    r_fog <= rst || srst;
    r_pe  <= rst || srst;
    r_cpy <= rst || srst;
    r_mem <= rst;
  end

  // ============================================================ cp
  logic          pf_v /*verilator public_flat_rd*/, pf_rdy /*verilator public_flat_rd*/;
  logic          pf_eot /*verilator public_flat_rd*/;
  logic          pf_flush /*verilator public_flat_rd*/;
  logic [5:0]    pf_prim;
  logic [1:0]    pf_slot;
  logic [TW-1:0] pf_tile /*verilator public_flat_rd*/;
  logic          pra_re, prb_re;
  logic [5:0]    pra_slot, pra_q, prb_slot, prb_q;
  logic [127:0]  pra_d, prb_d;
  logic          bp_v, bp_h;
  logic [1:0]    bp_slot;
  logic [31:0]   bp_d, st_isp;
  logic [23:0]   st_wmask;
  logic          tc_v /*verilator public_flat_rd*/, tc_rdy /*verilator public_flat_rd*/;
  logic          tc_swap /*verilator public_flat_rd*/, tc_cc, tc_zc, pe_busy;
  logic [23:0]   tc_cv, tc_zv;
  logic          te_v /*verilator public_flat_rd*/, te_rdy /*verilator public_flat_rd*/, te_c, te_z;
  logic          te_tbf /*verilator public_flat_rd*/, te_done /*verilator public_flat_rd*/, te_sc, te_sz;
  logic [1:0]    te_op /*verilator public_flat_rd*/;
  logic [8:0]    te_t /*verilator public_flat_rd*/;
  logic [23:0]   te_cm, te_cv, te_zv;
  logic          cy_v, cy_rdy, cy_done, cr_we, cr_re;
  logic [31:0]   cy_d, cr_wd, cr_rd;
  logic [8:0]    cr_a;
  logic [31:0]   efb_base, guest_size, tmem_base;
  logic          ts_re, ts_we, fl_v, fl_rdy, fl_done;
  logic [8:0]    ts_t, ts_wt, fl_t;
  logic [73:0]   ts_rd, ts_wd;
  logic          ci_v, ci_rdy, yi_v, yi_rdy, inv_v, inv_rdy;
  logic [2:0]    ci_kind, yi_kind, inv_kind;
  logic [31:0]   ci_lo, ci_hi, yi_lo, yi_hi, inv_lo, inv_hi;
  logic          tl_we;
  logic [11:0]   tl_a;
  logic [15:0]   tl_d;
  logic          ih_idb, batch_only;
  logic          front_idle, pipe_idle /*verilator public_flat_rd*/;
  // memory masters
  logic [4:0]          m_rd /*verilator public_flat_rd*/, m_wait /*verilator public_flat_rd*/;
  logic [4:0]          m_wr /*verilator public_flat_rd*/;
  logic [4:0]          m_rv;
  logic [4:0][31:0]    m_a;
  logic [4:0][7:0]     m_n;
  logic [4:0][127:0]   m_wd;
  logic [4:0][15:0]    m_be;
  logic [127:0]        m_rd_d;
  logic                wr_idle, mem_idle /*verilator public_flat_rd*/, mem_beat;

  logic          pt_v;       // the PE takes a quad , of setup slot pt_p (a tile's last one left out)
  logic [5:0]    pt_p;
  crl_cp #(.TYW(TYW), .STRIPS(STRIPS)) u_cp (
    .clk, .rst, .rg_a, .rg_rd, .rg_wr, .rg_wd, .rg_wait, .rg_rdv, .rg_rd_d, .irq,
    .m_rd(m_rd[3]), .m_wr(m_wr[3]), .m_a(m_a[3]), .m_n(m_n[3]), .m_wd(m_wd[3]), .m_be(m_be[3]), .m_wait(m_wait[3]),
    .m_rv(m_rv[3]), .m_rd_d, .wr_idle, .mem_idle, .m_beat(mem_beat), .sgate,
    .pf_v, .pf_rdy, .pf_prim, .pf_slot, .pf_tile, .pf_eot, .pf_flush,
    .pe_v(pt_v), .pe_p(pt_p), .pra_re, .pra_slot, .pra_q, .pra_d, .prb_re, .prb_slot, .prb_q, .prb_d,
    .bp_v, .bp_h, .bp_slot, .bp_d, .st_isp, .st_wmask,
    .tc_v, .tc_rdy, .tc_swap, .tc_cc, .tc_zc, .tc_cv, .tc_zv, .busy(pe_busy),
    .te_v, .te_rdy, .te_op, .te_t, .te_c, .te_z, .te_cm, .te_cv, .te_zv, .te_tbf, .te_done, .te_sc, .te_sz,
    .cy_v, .cy_rdy, .cy_d, .cy_done, .cr_we, .cr_re, .cr_a, .cr_wd, .cr_rd, .efb_base, .guest_top, .guest_size,
    .guest_fwd, .ts_re, .ts_t, .ts_rd, .ts_we, .ts_wt, .ts_wd, .fl_v, .fl_rdy, .fl_t, .fl_done,
    .inv_v(ci_v), .inv_rdy(ci_rdy), .inv_kind(ci_kind), .inv_lo(ci_lo), .inv_hi(ci_hi), .tmem_base, .tl_we, .tl_a,
    .tl_d, .front_idle, .pipe_idle, .batch_only, .srst, .dbg_ev_v, .dbg_ev_op, .dbg_ev_end
  );

  // ============================================================ isp
  logic          rb_v, rb_rdy, rb_first, rb_last, rb_eot, rb_flush;
  logic [5:0]    rb_prim;
  logic [1:0]    rb_slot;
  logic [TW-1:0] rb_tile;
  logic [3:0]    rb_r;
  logic [2:0]    rb_bx;
  logic [7:0]    rb_m;
  logic [191:0]  rb_z;
  logic          ir_idle /*verilator public_flat_rd*/, ih_idle /*verilator public_flat_rd*/;

  crl_isp_raster #(.PR_LAT(2), .TYW(TYW)) u_isp_raster (
    .clk, .rst(r_isp), .pf_v, .pf_rdy, .pf_prim, .pf_slot, .pf_tile, .pf_eot, .pf_flush, .pr_re(pra_re),
    .pr_slot(pra_slot), .pr_q(pra_q), .pr_d(pra_d), .rb_v, .rb_rdy, .rb_prim, .rb_slot, .rb_tile, .rb_r, .rb_bx, .rb_m,
    .rb_z, .rb_first, .rb_last, .rb_eot, .rb_flush, .idle(ir_idle)
  );

  logic          sp_v /*verilator public_flat_rd*/, sp_rdy /*verilator public_flat_rd*/;
  logic          sp_pez, sp_lastb, sp_eot, sp_lastp;
  logic [5:0]    sp_prim;
  logic [1:0]    sp_slot;
  logic [TW-1:0] sp_tile;
  logic [3:0]    sp_r;
  logic [63:0]   sp_mask, sp_fm;
  logic          zb /*verilator public_flat_rd*/, zr_re /*verilator public_flat_rd*/;
  logic [6:0]    zr_a, zw_a;
  logic [191:0]  zr_d, zw_d;
  logic [7:0]    zw_m /*verilator public_flat_rd*/;
  logic [9:0]    pez_rn;

  crl_isp_hsr #(.TYW(TYW)) u_isp_hsr (
    .clk, .rst(r_hsr), .rb_v, .rb_rdy, .rb_prim, .rb_slot, .rb_tile, .rb_r, .rb_bx, .rb_m, .rb_z, .rb_first, .rb_last,
    .rb_eot, .rb_flush, .bp_v, .bp_h, .bp_slot, .bp_d, .st_isp, .st_wmask, .pez_rn, .sp_v, .sp_rdy, .sp_prim,
    .sp_slot, .sp_tile, .sp_r, .sp_mask, .sp_pez, .sp_lastb, .sp_eot, .sp_lastp, .sp_fm, .zb, .zr_re, .zr_a, .zr_d,
    .zw_m, .zw_a, .zw_d, .idle_b(ih_idb), .idle(ih_idle)
  );

  // ============================================================ tsp
  logic          q_v /*verilator public_flat_rd*/, q_rdy /*verilator public_flat_rd*/, q_pez, q_eot, q_lp;
  logic [5:0]    q_prim;
  logic [1:0]    q_slot;
  logic [3:0]    q_qx, q_r, q_m, q_fm, q_sm;
  logic [TW-1:0] q_tile;
  logic [95:0]   q_z;
  logic [143:0]  q_zf;
  logic [255:0]  q_clr;
  logic          c_v /*verilator public_flat_rd*/, c_rdy /*verilator public_flat_rd*/, c_last;
  logic [199:0]  c_tc;
  logic [2:0]    c_idx;
  logic [5:0]    c_prim;
  logic [1:0]    c_slot;
  logic [3:0]    c_sm;
  logic          ta_idle /*verilator public_flat_rd*/;

  crl_tsp_att #(.DIV(DIV), .PR_LAT(2), .TYW(TYW)) u_tsp_att (
    .clk, .rst(r_att), .sp_v, .sp_rdy, .sp_prim, .sp_r, .sp_mask, .sp_pez, .sp_lastb, .sp_eot, .sp_lastp, .sp_fm,
    .sp_slot, .sp_tile, .pr_re(prb_re), .pr_slot(prb_slot), .pr_q(prb_q), .pr_d(prb_d), .bp_v, .bp_slot, .bp_d, .q_v,
    .q_rdy, .q_prim, .q_slot, .q_qx, .q_r, .q_tile, .q_m, .q_fm, .q_sm, .q_pez, .q_eot, .q_lastp(q_lp), .q_z, .q_zf,
    .q_clr, .c_v, .c_rdy, .c_tc, .c_idx, .c_last, .c_prim, .c_slot, .c_sm, .idle(ta_idle)
  );

  // ============================================================ texture
  crl_tex_addr_pkg::tpc_t             tp_c;
  crl_tex_addr_pkg::tpp_t [PIPES-1:0] tp_p;
  logic          tp_v /*verilator public_flat_rd*/, tp_rdy /*verilator public_flat_rd*/, itx_v, cr_v, tx_idle;
  logic [95:0]   itx_d;

  crl_tex_addr #(.PIPES(PIPES), .RAM_SZ(RAM_SZ)) u_tex_addr (
    .clk, .rst(r_ta), .bp_v, .bp_h, .bp_slot, .bp_d, .cd_v(c_v), .cd_rdy(c_rdy), .cd_tc(c_tc), .cd_i(c_idx),
    .cd_last(c_last), .cd_prim(c_prim), .cd_slot(c_slot), .cd_sm(c_sm), .itx_v, .itx_d, .cr_v, .tp_v, .tp_rdy, .tp_c,
    .tp_p, .idle(tx_idle)
  );

  // the taps (6.15): tap j of pipe p at 4 p + j , a tap only where the pixel has one (nearest: tap 0)
  logic [NS-1:0]        t_tv;
  logic [NS-1:0][20:0]  t_a, t_a2;
  logic [NS-1:0][5:0]   t_n;
  logic [63:0]          t_pl;
  logic [PIPES-1:0]     pl_pv;
  logic [PIPES*2-1:0]   pl_px;
  logic [PIPES*6-1:0]   pl_fu, pl_fv;
  always_comb
    for (int p = 0; p < PIPES; p++) begin
      pl_pv[p]          = tp_p[p].pv;
      pl_px[2*p +: 2]   = tp_p[p].px;
      pl_fu[6*p +: 6]   = tp_p[p].fu;
      pl_fv[6*p +: 6]   = tp_p[p].fv;
      for (int j = 0; j < 4; j++) begin
        t_tv[4*p + j] = tp_p[p].pv && tp_c.ok && (tp_c.lin || j == 0);
        t_a[4*p + j]  = tp_p[p].t[j].la;
        t_a2[4*p + j] = tp_p[p].t[j].la2;
        t_n[4*p + j]  = tp_p[p].t[j].n;
      end
    end
  assign t_pl = 64'({pl_fv, pl_fu, pl_px, pl_pv, tp_c.ind, tp_c.last, tp_c.f, tp_c.k, tp_c.lin, tp_c.ok, tp_c.mi,
                    tp_c.slot});

  logic                l1_idle, o_v, o_rdy, o_hi, o_tm, o_two, o_keep;
  logic [NS-1:0][63:0] o_d;
  logic [NS-1:0]       o_tv;
  logic [3:0]          o_fmt;
  logic [NS-1:0][5:0]  o_n;
  logic [63:0]         o_pl;

  crl_tex_l1 #(.PX(PIPES), .PLW(64)) u_tex_l1 (
    .clk, .rst(r_l1), .guest_top, .guest_fwd, .tmem_base, .t_v(tp_v), .t_rdy(tp_rdy), .t_tv, .t_tm(tp_c.tm),
    .t_two(tp_c.two), .t_keep(tp_c.keep), .t_fmt(tp_c.fmt), .t_a, .t_a2, .t_n, .t_pl, .inv_v, .inv_rdy, .inv_kind,
    .inv_lo, .inv_hi, .idle(l1_idle), .m_rd(m_rd[2]), .m_a(m_a[2]), .m_n(m_n[2]), .m_wait(m_wait[2]), .m_rv(m_rv[2]),
    .m_rd_d, .o_v, .o_rdy, .o_d, .o_hi, .o_tv, .o_tm, .o_two, .o_keep, .o_fmt, .o_n, .o_pl
  );
  assign m_wr[2] = 1'b0;
  assign m_wd[2] = '0;
  assign m_be[2] = '0;

  logic          f_v /*verilator public_flat_rd*/, f_rdy, f_ind, tf_idle;
  logic [127:0]  f_d;

  crl_tex_filt #(.PIPES(PIPES)) u_tex_filt (
    .clk, .rst(r_tf), .guest_fwd, .bp_v, .bp_slot, .bp_d, .tl_we, .tl_a, .tl_d, .i_v(o_v), .i_rdy(o_rdy), .i_g(o_d),
    .i_n(o_n), .i_fmt(o_fmt), .i_tm(o_tm), .i_hi(o_hi), .i_slot(o_pl[1:0]), .i_map(o_pl[4:2]), .i_ok(o_pl[5]),
    .i_lin(o_pl[6]), .i_k(o_pl[7]), .i_f(o_pl[12:8]), .i_last(o_pl[13]), .i_ind(o_pl[14]),
    .i_pv(o_pl[15 +: PIPES]), .i_pi(o_pl[15 + PIPES +: 2 * PIPES]), .i_fu(o_pl[15 + 3 * PIPES +: 6 * PIPES]),
    .i_fv(o_pl[15 + 9 * PIPES +: 6 * PIPES]), .o_v(f_v), .o_rdy(f_rdy), .o_ind(f_ind), .o_d(f_d), .itx_v, .itx_d,
    .idle(tf_idle)
  );

  // ============================================================ tev , fog , pe
  logic          t_v, t_rdy, t_pez, t_eot, t_lp, tv_idle;
  logic [5:0]    t_prim;
  logic [1:0]    t_slot;
  logic [3:0]    t_qx, t_r, t_mask;
  logic [TW-1:0] t_tile;
  logic [127:0]  t_c;
  logic [95:0]   t_z;
  logic [23:0]   t_zf;

  crl_tev #(.LANES(LANES), .TYW(TYW)) u_tev (
    .clk, .rst(r_tev), .bp_v, .bp_slot, .bp_d, .q_v, .q_rdy, .q_prim, .q_slot, .q_qx, .q_r, .q_tile, .q_m, .q_fm, .q_sm,
    .q_pez, .q_eot, .q_lp, .q_z, .q_zf, .q_clr, .tx_v(f_v), .tx_rdy(f_rdy), .tx_d(f_d), .tx_cr(cr_v), .o_v(t_v),
    .o_rdy(t_rdy), .o_prim(t_prim), .o_slot(t_slot), .o_qx(t_qx), .o_r(t_r), .o_tile(t_tile), .o_mask(t_mask),
    .o_pez(t_pez), .o_eot(t_eot), .o_lp(t_lp), .o_c(t_c), .o_z(t_z), .o_zf(t_zf), .idle(tv_idle)
  );

  logic          in_v /*verilator public_flat_rd*/, in_rdy /*verilator public_flat_rd*/, in_pez, in_lp, in_eot;
  logic          fg_idle;
  logic [5:0]    in_prim;
  logic [1:0]    in_slot;
  logic [3:0]    in_qx, in_r;
  logic [3:0]    in_m /*verilator public_flat_rd*/;
  logic [127:0]  in_c;
  logic [95:0]   in_z;
  logic [8:0]    in_f;

  crl_fog #(.TYW(TYW)) u_fog (
    .clk, .rst(r_fog), .bp_v, .bp_slot, .bp_d, .i_v(t_v), .i_rdy(t_rdy), .i_prim(t_prim), .i_slot(t_slot), .i_qx(t_qx),
    .i_r(t_r), .i_tile(t_tile), .i_mask(t_mask), .i_pez(t_pez), .i_eot(t_eot), .i_lp(t_lp), .i_c(t_c), .i_z(t_z),
    .i_zf(t_zf), .in_v, .in_rdy, .in_prim, .in_slot, .in_qx, .in_r, .in_m, .in_c, .in_z, .in_f, .in_pez, .in_lp,
    .in_eot, .idle(fg_idle)
  );

  logic          tb_re /*verilator public_flat_rd*/, tb_we /*verilator public_flat_rd*/;
  logic          tb_z /*verilator public_flat_rd*/, tb_cw, tb_zw, pe_rb /*verilator public_flat_rd*/, pe_idle;
  logic [7:0]    tb_a;
  logic [127:0]  tb_wd, tb_rd;

  crl_pe4 u_pe (
    .clk, .rst(r_pe), .in_v, .in_rdy, .in_prim, .in_slot, .in_qx, .in_r, .in_m, .in_c, .in_z, .in_f, .in_pez, .in_lp,
    .in_eot, .bp_v, .bp_h, .bp_slot, .bp_d, .st_wmask, .tc_v, .tc_rdy, .tc_swap, .tc_cc, .tc_zc, .tc_cv, .tc_zv,
    .rb(pe_rb), .busy(pe_busy), .zb(!zb), .zr_re, .zr_a, .zr_d, .zw_m, .zw_a, .zw_d, .pez_rn, .tb_re, .tb_we, .tb_z,
    .tb_a, .tb_wd, .tb_rd, .tb_cw, .tb_zw, .idle(pe_idle)
  );

  // ============================================================ copy
  crl_copy #(.PX(CPX)) u_copy (
    .clk, .rst(r_cpy), .cy_v, .cy_rdy, .cy_d, .cy_done, .cr_we, .cr_re, .cr_a, .cr_wd, .cr_rd, .efb_base, .guest_top,
    .guest_size, .guest_fwd, .ts_re, .ts_t, .ts_rd, .ts_we, .ts_wt, .ts_wd, .fl_v, .fl_rdy, .fl_t, .fl_done,
    .m_rd(m_rd[4]), .m_wr(m_wr[4]), .m_a(m_a[4]), .m_n(m_n[4]), .m_wd(m_wd[4]), .m_be(m_be[4]), .m_wait(m_wait[4]),
    .m_rv(m_rv[4]), .m_rd_d, .wr_idle, .inv_v(yi_v), .inv_rdy(yi_rdy), .inv_kind(yi_kind), .inv_lo(yi_lo),
    .inv_hi(yi_hi)
  );

  // tex_l1's invalidates: the copy's while it sends one (it runs alone: the cp sends none then), else the cp's
  assign inv_v    = yi_v || ci_v;
  assign inv_kind = yi_v ? yi_kind : ci_kind;
  assign inv_lo   = yi_v ? yi_lo : ci_lo;
  assign inv_hi   = yi_v ? yi_hi : ci_hi;
  assign yi_rdy   = inv_rdy;
  assign ci_rdy   = inv_rdy && !yi_v;

  // ============================================================ mem
  assign m_rd[0] = vi_rd;
  assign m_wr[0] = 1'b0;
  assign m_a[0]  = vi_a;
  assign m_n[0]  = vi_n;
  assign m_wd[0] = '0;
  assign m_be[0] = '0;
  assign vi_wait = m_wait[0];
  assign vi_rv   = m_rv[0];
  assign vi_d    = m_rd_d;
  // master 1 is the tile engine's , inside mem
  assign m_rd[1] = 1'b0;
  assign m_wr[1] = 1'b0;
  assign m_a[1]  = '0;
  assign m_n[1]  = '0;
  assign m_wd[1] = '0;
  assign m_be[1] = '0;

  crl_mem u_mem (
    .clk, .rst(r_mem), .m_rd, .m_wr, .m_a, .m_n, .m_wd, .m_be, .gate(sgate), .m_wait, .m_rv, .m_rd_d, .wr_idle, .idle(mem_idle),
    .beat(mem_beat), .efb_base, .te_v, .te_rdy, .te_op, .te_t, .te_c, .te_z, .te_cm, .te_cv, .te_zv, .te_tbf, .te_done,
    .te_sc, .te_sz, .tb_re, .tb_we, .tb_z, .tb_a, .tb_wd, .tb_rd, .tb_cw, .tb_zw, .av_a, .av_n, .av_rd, .av_wr, .av_wd,
    .av_be, .av_wait, .av_rv, .av_rd_d
  );

  always_ff @(posedge clk) begin
    pt_v <= !r_pe && in_v && in_rdy && !in_eot;
    pt_p <= in_prim;
  end
  // ============================================================ idle (4.16)
  assign front_idle = ir_idle && ih_idle && ta_idle;
  assign batch_only = ir_idle && ih_idb && ta_idle && tx_idle && l1_idle && tf_idle && tv_idle && fg_idle && pe_idle;
  assign pipe_idle  = front_idle && tx_idle && l1_idle && tf_idle && tv_idle && fg_idle && pe_idle;

`ifndef SYNTHESIS
  // in reset before the first clock: w/ random initial registers the units' checks would see them run
  initial {r_isp, r_hsr, r_att, r_ta, r_l1, r_tf, r_tev, r_fog, r_pe, r_cpy, r_mem} = '1;
  // the units' last clock of reset, the cp out of its own: nothing is offered to them (but the TLUT's clear, tl_we,
  // which is on through the reset and goes to registers w/o one)
  always_ff @(posedge clk)
    if (r_isp && !rst && !srst && (pf_v || bp_v || tc_v || te_v || cy_v || ci_v))
      $error("crl_core: a unit in reset is offered something");
`endif
endmodule
