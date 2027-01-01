// crl_cp: the command processor (docs/fpga/RTL.md 6.12; COMMANDS.md 2, 4, 5, 7, 9, 11). The ring (crl_cp_ring) gives
// command words; the executor below decodes them (NW 0x02, OP 0x01, address bytes 0x03, ZDEAD 0x05, JUMP 0x08)
// and runs them one after another: a SEGMENT through the tile list walker (crl_cp_list), the record path
// (crl_cp_rec, the setup unit crl_su: setup stores), the state slots (crl_cp_st), the ref issue (crl_cp_iss) and the tile sequencer
// (crl_cp_seq); PRELOAD / TLUT_LOAD as TMEM line copies (guest line, reversed for GUEST_FWD 0, pre_nib's nibbles);
// TEX_INVAL / EFB_RESET / FENCE / MARK / NOP / JUMP here; COPY handed to the copy w/ its tile state port served.
// Between commands the aperture and DBG accesses (the register port waits). One memory master (crl_cp_mm) for all
// of it; the beats of the vertex, state and executor reads share one in-order FIFO (dq, 256 x 130, 4 M10K).
// SOFT_RESET: the gate (no new request of the cp, no new tile engine op or COPY hand over, sgate: mem gives tex_l1
// and the copy no new burst), wait for mem's idle (every burst of masters 1-4 finished) and the cp's reads, then 16
// clocks of reset (srst, the units' too), then the pass of power-on (the tile states pending as EFB_RESET, the TLUT
// zeroed, tex_l1 invalidated).
module crl_cp
  import crl_cp_pkg::*;
#(
  parameter int SETUP_SLOTS = 64,
  parameter int PRIM_OUT    = 8,
  parameter int PR_LAT      = 2,
  parameter int TS_LAT      = 2,
  parameter int TYW         = 5,
  parameter int STRIPS      = 0   // refs and records of strips (1) , of lists too (2) : crl_cp_rec
) (
  input  logic          clk,
  input  logic          rst,
  // register port (4.15)
  input  logic [7:0]    rg_a,
  input  logic          rg_rd,
  input  logic          rg_wr,
  input  logic [31:0]   rg_wd,
  output logic          rg_wait,
  output logic          rg_rdv,
  output logic [31:0]   rg_rd_d,
  output logic          irq,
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
  input  logic          mem_idle,
  input  logic          m_beat,
  output logic          sgate,
  // prim refs (6.1)
  output logic          pf_v,
  input  logic          pf_rdy,
  output logic [5:0]    pf_prim,
  output logic [1:0]    pf_slot,
  output logic [4+TYW:0] pf_tile,
  output logic          pf_eot,
  output logic          pf_flush,
  // setup store (4.1) : A isp_raster , B tsp_att
  input  logic          pra_re,
  input  logic [5:0]    pra_slot,
  input  logic [5:0]    pra_q,
  output logic [127:0]  pra_d,
  input  logic          pe_v,
  input  logic [5:0]    pe_p,
  input  logic          prb_re,
  input  logic [5:0]    prb_slot,
  input  logic [5:0]    prb_q,
  output logic [127:0]  prb_d,
  // state port (4.2)
  output logic          bp_v,
  output logic          bp_h,
  output logic [1:0]    bp_slot,
  output logic [31:0]   bp_d,
  output logic [31:0]   st_isp,
  output logic [23:0]   st_wmask,
  // pe tile commands (4.9)
  output logic          tc_v,
  input  logic          tc_rdy,
  output logic          tc_swap,
  output logic          tc_cc,
  output logic          tc_zc,
  output logic [23:0]   tc_cv,
  output logic [23:0]   tc_zv,
  input  logic          busy,
  // tile engine (4.12)
  output logic          te_v,
  input  logic          te_rdy,
  output logic [1:0]    te_op,
  output logic [8:0]    te_t,
  output logic          te_c,
  output logic          te_z,
  output logic [23:0]   te_cm,
  output logic [23:0]   te_cv,
  output logic [23:0]   te_zv,
  input  logic          te_tbf,
  input  logic          te_done,
  input  logic          te_sc,
  input  logic          te_sz,
  // copy (4.13 , 4.14)
  output logic          cy_v,
  input  logic          cy_rdy,
  output logic [31:0]   cy_d,
  input  logic          cy_done,
  output logic          cr_we,
  output logic          cr_re,
  output logic [8:0]    cr_a,
  output logic [31:0]   cr_wd,
  input  logic [31:0]   cr_rd,
  output logic [31:0]   efb_base,
  output logic [31:0]   guest_top,
  output logic [31:0]   guest_size,
  output logic          guest_fwd,
  input  logic          ts_re,
  input  logic [8:0]    ts_t,
  output logic [73:0]   ts_rd,
  input  logic          ts_we,
  input  logic [8:0]    ts_wt,
  input  logic [73:0]   ts_wd,
  input  logic          fl_v,
  output logic          fl_rdy,
  input  logic [8:0]    fl_t,
  output logic          fl_done,
  // tex_l1 , tex_filt
  output logic          inv_v,
  input  logic          inv_rdy,
  output logic [2:0]    inv_kind,
  output logic [31:0]   inv_lo,
  output logic [31:0]   inv_hi,
  output logic [31:0]   tmem_base,
  output logic          tl_we,
  output logic [11:0]   tl_a,
  output logic [15:0]   tl_d,
  // idle (4.16) , soft reset (6.15)
  input  logic          front_idle,
  input  logic          pipe_idle,
  input  logic          batch_only, // nothing in the pipe but the isp's open batch
  output logic          srst,
  // bench
  output logic          dbg_ev_v,
  output logic [7:0]    dbg_ev_op,
  output logic          dbg_ev_end
);
  generate
  if (TS_LAT != 2) begin : g_lat
    
`ifndef SYNTHESIS
    $error("crl_cp: TS_LAT 2");
`endif

  end
  endgenerate
  // ============================================================ registers
  logic        run, sr_w, sr_clr, irq_en;
  logic [31:0] ring_base, fence_addr, aper, dbg;
  logic [23:0] ring_mask, wptr, rptr;
  logic        sl_v, sl_wr, sl_dbg, sl_done;
  logic [31:0] sl_wd, sl_rd;
  logic [31:0] fence_done, err_info, err_data;
  logic [7:0]  err;
  logic [1:0]  irq_set;
  logic [9:0]  pv;
  logic        st_busy, st_idle;
  crl_cp_reg #(.VER(STRIPS == 2 ? 3 : 2)) u_reg (.clk, .rst, .rg_a, .rg_rd, .rg_wr, .rg_wd, .rg_wait, .rg_rdv, .rg_rd_d, .irq, .run, .sr(sr_w),
    .sr_clr, .fwd(guest_fwd), .irq_en, .ring_base, .ring_mask, .wptr, .fence_addr, .guest_top, .guest_size,
    .tmem_base, .efb_base, .aper, .dbg, .sl_v, .sl_wr, .sl_dbg, .sl_wd, .sl_done, .sl_rd, .rptr, .fence_done,
    .busy(st_busy), .idle(st_idle), .err, .err_info, .err_data, .irq_set, .pv);

  // ============================================================ soft reset
  // 0 none , 1 gate (no new request ; sgate ; wait for the reads and writes in flight) , 2 reset (16 clocks)
  logic [1:0] sr_s;
  logic [8:0] sr_n;
  (* preserve, dont_merge, dont_retime *) logic ir;  // the units' reset , a flop (a clock after) left alone (crl_core)
  logic       mm_idle, hold;
  logic       all_q;      // mm_idle && mem_idle , a clock old (hold stands 256 clocks by then : they don't fall any more)
  always_ff @(posedge clk) all_q <= mm_idle && mem_idle;
  (* preserve, dont_merge, dont_retime *) logic ir_st;  // ir again , for the state slots alone
  always_ff @(posedge clk) begin
    ir    <= rst || sr_s == 2'd2;
    ir_st <= rst || sr_s == 2'd2;
  end
  always_ff @(posedge clk) srst <= !rst && sr_s == 2'd2;
  // hold : sr_s != 0 a flop (set w/ the request , cleared a clock after sr_s)
  // sgate : hold again , a flop of its own (the arbiter and tex_l1's fill behind it are far from the cp)
  (* dont_merge *) logic sg;
  assign sgate = sg;
  always_ff @(posedge clk) begin
    hold <= !rst && (sr_s != 2'd0 || sr_w);
    sg   <= !rst && (sr_s != 2'd0 || sr_w);
  end
`ifndef SYNTHESIS
  logic seen_g;  // a reset was (the registers are random before it)
  initial seen_g = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen_g <= 1'b1;
    else if (seen_g && sg != hold) $error("crl_cp: sgate isn't hold");
  always_ff @(posedge clk)
    if (seen_g && ir_st != ir) $error("crl_cp: the state slots' reset isn't ir");
`endif
  always_ff @(posedge clk) begin
    sr_clr <= 1'b0;
    if (rst) begin
      sr_s <= '0;
      sr_n <= '0;
    end else
      case (sr_s)
        2'd0:
          if (sr_w) begin
            sr_s <= 2'd1;
            sr_n <= '0;
          end
        2'd1: begin
          if (!sr_n[8]) sr_n <= sr_n + 9'd1;
          if (sr_n[8] && all_q) begin
            sr_s <= 2'd2;
            sr_n <= '0;
          end
        end
        default: begin
          sr_n <= sr_n + 9'd1;
          if (sr_n == 9'd15) begin
            sr_s   <= 2'd0;
            sr_clr <= 1'b1;
          end
        end
      endcase
  end

  // ============================================================ memory master
  // clients : 0 list , 1 prims , 2 state , 3 vertices , 4 executor , 5 ring ; 2-4 into dq
  logic [5:0]       rq_v, rq_rdy;
  logic [5:0][27:0] rq_a;
  logic [5:0][5:0]  rq_n;
  logic             wq_v, wq_rdy, rv_v, mbeat;
  logic [27:0]      wq_a;
  logic [5:0]       wq_n;
  logic [127:0]     wq_d, rv_d;
  logic [15:0]      wq_be;
  logic [2:0]       rv_c;
  crl_cp_mm #(.NR(6)) u_mm (.clk, .rst(ir), .hold, .rq_v, .rq_rdy, .rq_a, .rq_n, .wq_v, .wq_rdy, .wq_a, .wq_n, .wq_d,
    .wq_be, .rv_v, .rv_c, .rv_d, .idle(mm_idle), .beat(mbeat), .m_rd, .m_wr, .m_a, .m_n, .m_wd, .m_be, .m_wait, .m_rv,
    .m_rd_d);

  // dq : the beats of clients 2-4 in order , tag 0 state , 1 vertex , 2 executor
  logic         dq_ov, dq_pop, dq_pop_s, dq_pop_r, dq_pop_x;
  logic [129:0] dq_od;
  logic [9:0]   dq_cnt;
  logic [8:0]   dq_free;
  logic [1:0]   dq_tag;
  logic         dq_acc;
  assign dq_pop  = dq_pop_s || dq_pop_r || dq_pop_x;
  assign dq_tag  = dq_od[129:128];
  assign dq_acc  = |(rq_v[4:2] & rq_rdy[4:2]);
  logic [9:0]   dq_fr;    // 256 - beats in dq - beats asked for and not in yet
  // the requests taken counted a clock late (dq_an) , the clients see it registered , less 128 (the two requests
  // taken meanwhile fit)
  logic [5:0]   dq_an;
  logic         dq_pq;    // a pop , counted a clock late (the free count only ever low)
  logic         dq_fr1, dq_fr2;  // dq_free >= 1 , >= 2 (the executor's reads)
  always_ff @(posedge clk) begin
    dq_free <= dq_fr >= 10'd128 ? 9'(dq_fr - 10'd128) : 9'd0;
    dq_fr1  <= dq_fr >= 10'd129;
    dq_fr2  <= dq_fr >= 10'd130;
  end
  crl_cp_bfifo #(.W(130), .LG(8)) u_dq (.clk, .rst(ir), .clr(1'b0), .push(rv_v && rv_c >= 3'd2 && rv_c <= 3'd4),
    .d({2'(rv_c - 3'd2), rv_d}), .o_v(dq_ov), .o_d(dq_od), .pop(dq_pop), .cnt(dq_cnt));
  always_ff @(posedge clk) begin
    logic [5:0] an;
    an = 6'd0;
    for (int i = 2; i <= 4; i++) if (rq_v[i] && rq_rdy[i]) an = rq_n[i];  // (one turn a clock)
    dq_an <= dq_acc ? an : 6'd0;
    dq_pq <= dq_pop;
    if (ir) begin
      dq_fr <= 10'd256;
      dq_an <= '0;
      dq_pq <= 1'b0;
    end else dq_fr <= dq_fr - 10'(dq_an) + 10'(dq_pq);
  end
`ifndef SYNTHESIS
  always_ff @(posedge clk)
    if (seen_g && !ir && 10'(dq_an) > dq_fr) $error("crl_cp: more asked for than dq has room");
`endif

  // ============================================================ executor state (declared here , used below)
  typedef enum logic [4:0] {
    E_INIT, E_INITW, E_IDLE, E_PL, E_PLX, E_JMP, E_FEN, E_FENW, E_SEG, E_SEGW, E_TM, E_INV, E_CPY0, E_CPY1, E_CPY2,
    E_CPYW, E_RET, E_ERR, E_SL, E_SLR, E_SLW, E_FL, E_FLW, E_FLT, E_FLD, E_FLC
  } es_t;
  es_t         es;
  logic        go, errs;
  (* dont_merge *) logic go_r, go_s;  // go again , for the list and the prims , for the sequencer (long nets to the tile engine)
  logic        rgo;
  assign errs = err != 0;

  // ============================================================ ring
  logic        w_v, w_pop, r_fl;
  logic [31:0] w_d;
  logic [23:0] w_p, w_np, r_flp;
  logic [3:0]  w_k;     // the ring's decode of w_d as a header (crl_cp_pkg hdk)
  assign rgo = go && run;
  crl_cp_ring u_ring (.clk, .rst(ir), .go(rgo), .base(ring_base), .mask(ring_mask), .wptr, .fl(r_fl), .fl_p(r_flp),
    .rq_v(rq_v[5]), .rq_rdy(rq_rdy[5]), .rq_a(rq_a[5]), .rq_n(rq_n[5]), .rv_v(rv_v && rv_c == 3'd5), .rv_d,
    .w_v, .w_d, .w_p, .w_np, .w_k, .w_pop);

  // ============================================================ segment
  logic        seg_go, seg_on;
  (* dont_merge *) logic seg_gw;  // seg_go for E_SEGW alone (merged , one flop of fan-out 122 went across the die and back : -0.3 ns)
  logic [31:0] s_pb, s_ps, s_sb, s_ss, s_tt;
  logic [8:0]  s_nt;
  logic        s_zd;
  logic [9:0]  s_zx0, s_zy0, s_zx1, s_zy1;
  // list
  logic        l_err_v, l_pre_ok;
  logic [3:0]  l_err_c;
  logic [31:0] l_err_d;
  logic        tq_v, tq_pop, tq_last;
  logic [8:0]  tq_t;
  logic [9:0]  tq_xy;
  logic        lr_v, lr_rdy, lr_lr, lr_lt;
  logic [28:0] lr_ref;
  logic [8:0]  lr_k;
  logic [9:0]  lr_xy;
  crl_cp_list #(.RW(STRIPS == 2 ? 29 : 28)) u_list (.clk, .rst(ir), .go(go_r), .start(seg_go), .tt_i(s_tt), .nt_i(s_nt), .pre_ok(l_pre_ok),
    .err_v(l_err_v), .err_c(l_err_c), .err_d(l_err_d), .rq_v(rq_v[0]), .rq_rdy(rq_rdy[0]), .rq_a(rq_a[0]),
    .rq_n(rq_n[0]), .rv_v(rv_v && rv_c == 3'd0), .rv_d, .tq_v, .tq_pop, .tq_t, .tq_xy, .tq_last, .r_v(lr_v),
    .r_rdy(lr_rdy),
    .r_ref(lr_ref), .r_k(lr_k), .r_xy(lr_xy), .r_lr(lr_lr), .r_lt(lr_lt));
  // prims
  logic [3:0]  st_tx;
  logic [6:0]  fr_p;
  logic [3:0]  loading;
  logic        sd_req, sr_v, sr_done, iq_v, iq_full, rc_idle, r_err_v;
  logic [31:0] sr_st;
  logic        sr_go;
  logic [7:0]  dn;
  logic [1:0]  sr_slot;
  logic [29:0] iq_d;
  logic [7:0]  wr_cnt;
  logic [3:0]  r_err_c;
  logic [31:0] r_err_d;
  crl_cp_rec #(.SETUP_SLOTS(SETUP_SLOTS), .PRIM_OUT(PRIM_OUT), .PR_LAT(PR_LAT), .STRIPS(STRIPS)) u_rec (.clk, .rst(ir), .go(go_r),
    .seg(seg_go), .state_base(s_sb), .loading, .sr_go, .tx(st_tx),
    .prim_base(s_pb), .prim_size(s_ps), .r_v(lr_v), .r_rdy(lr_rdy), .r_ref(lr_ref), .r_k(lr_k), .r_xy(lr_xy),
    .r_lr(lr_lr), .r_lt(lr_lt), .p_rq_v(rq_v[1]), .p_rq_rdy(rq_rdy[1]), .p_rq_a(rq_a[1]), .p_rq_n(rq_n[1]),
    .p_rv_v(rv_v && rv_c == 3'd1), .rv_d, .b_rq_v(rq_v[3]), .b_rq_rdy(rq_rdy[3]), .b_rq_a(rq_a[3]),
    .b_rq_n(rq_n[3]), .dq_free, .dq_v(dq_ov && dq_tag == 2'd1), .dq_d(dq_od[127:0]), .dq_pop(dq_pop_r), .fr_p,
    .sd_req, .sr_v, .sr_st, .sr_done, .sr_slot, .iq_v, .iq_full, .iq_d, .wr_cnt, .idle(rc_idle),
    .err_v(r_err_v), .err_c(r_err_c), .err_d(r_err_d), .pa_re(pra_re), .pa_slot(pra_slot), .pa_q(pra_q),
    .pa_d(pra_d), .pb_re(prb_re), .pb_slot(prb_slot), .pb_q(prb_q), .pb_d(prb_d));
  // states
  logic [9:0]  n_sw, ld_cnt;
  logic        dr_req, s_err_v, sp_drain, sp_dclk, st_ldidle;
  logic [3:0]  s_err_c;
  logic [31:0] s_err_d;
  crl_cp_st #(.STRIPS(STRIPS)) u_st (.clk, .rst(ir_st), .go, .seg(seg_go), .state_base(s_sb), .state_size(s_ss), .sr_v, .sr_st,
    .sr_done, .sr_slot, .dn, .dr_req, .rq_v(rq_v[2]), .rq_rdy(rq_rdy[2]), .rq_a(rq_a[2]),
    .rq_n(rq_n[2]), .dq_free, .dq_v(dq_ov && dq_tag == 2'd0), .dq_d(dq_od[127:0]), .dq_pop(dq_pop_s), .tx(st_tx), .loading,
    .idle(st_ldidle), .bp_v, .bp_h, .bp_slot, .bp_d, .st_isp, .st_wmask, .p_drain(sp_drain), .p_dclk(sp_dclk),
    .err_v(s_err_v), .err_c(s_err_c), .err_d(s_err_d));
  // issue
  logic        is_idle, pidle, ip_ref, ip_sdrain, ip_dclk;
  crl_cp_iss #(.SETUP_SLOTS(SETUP_SLOTS), .TYW(TYW)) u_iss (.clk, .rst(ir), .go, .iq_v, .iq_d, .iq_full, .wr_cnt,
    .loading, .ld_cnt, .pf_v, .pf_rdy, .pf_prim, .pf_slot, .pf_tile, .pf_eot, .pf_flush, .front_idle, .pipe_idle, .batch_only,
    .sd_req, .fr_p, .dr_req, .sr_go, .sb_re(prb_re), .sb_p(prb_slot), .pe_v, .pe_p, .dn, .pidle, .idle(is_idle), .p_ref(ip_ref), .p_sdrain(ip_sdrain), .p_dclk(ip_dclk));
  // tile sequencer
  logic        q_ts_re, q_ts_we, q_te_v, q_te_c, q_te_z, q_done, q_tile;
  logic [8:0]  q_ts_ra, q_ts_wa, q_te_t;
  logic [73:0] ts_q, tsx;
  logic [1:0]  q_ts_wd, q_te_op;
  crl_cp_seq u_seq (.clk, .rst(ir), .go(go_s), .start(seg_go), .zdead(s_zd), .zx0(s_zx0), .zy0(s_zy0), .zx1(s_zx1),
    .zy1(s_zy1), .tq_v, .tq_pop, .tq_t, .tq_xy, .tq_last, .ts_re(q_ts_re), .ts_ra(q_ts_ra), .ts_rd(tsx), .ts_we(q_ts_we),
    .ts_wa(q_ts_wa), .ts_wd(q_ts_wd), .tc_v, .tc_rdy, .tc_swap, .tc_cc, .tc_zc, .tc_cv, .tc_zv, .busy, .te_v(q_te_v),
    .te_rdy, .te_op(q_te_op), .te_t(q_te_t), .te_c(q_te_c), .te_z(q_te_z), .te_tbf, .te_done, .te_sc, .te_sz, .ld_cnt,
    .n_sw, .done(q_done), .p_tile(q_tile));

  // ============================================================ tile state ram : the sequencer (segment) , the copy
  // (its port , while a COPY runs) , the executor (the passes , DBG , the flushes) . 4 RAMs , a field each ({ZPEND ,
  // CPEND} , CMASK , CVAL , ZVAL) w/ its own write enable : the sequencer's STORE and a flush write the pending bits ,
  // DBG a field , w/o a read first
  logic        cmode;
  logic        x_re, x_we, x_rgo, x_wgo;
  logic [8:0]  x_ra, x_wa;
  logic [73:0] x_wd;
  logic [3:0]  x_wf;
  logic        t_re;
  logic [3:0]  t_we;
  logic [8:0]  t_ra, t_wa;
  logic [73:0] t_wd;
  assign x_rgo = x_re && !seg_on && !(cmode && ts_re);
  assign x_wgo = x_we && !seg_on && !(cmode && ts_we);
  always_comb begin
    t_re = x_rgo;
    t_ra = x_ra;
    t_we = x_wgo ? x_wf : 4'd0;
    t_wa = x_wa;
    t_wd = x_wd;
    if (seg_on) begin
      t_re = q_ts_re;
      t_ra = q_ts_ra;
      t_we = {3'd0, q_ts_we};
      t_wa = q_ts_wa;
      t_wd = {72'd0, q_ts_wd};
    end else if (cmode) begin
      if (ts_re) begin
        t_re = 1'b1;
        t_ra = ts_t;
      end
      if (ts_we) begin
        t_we = 4'hF;
        t_wa = ts_wt;
        t_wd = ts_wd;
      end
    end
  end
  crl_cp_ram #(.W(2), .D(512), .LAT(2)) u_tsp (.clk, .we(t_we[0]), .wa(t_wa), .wd(t_wd[1:0]), .re(t_re), .ra(t_ra),
    .rd(ts_q[1:0]));
  crl_cp_ram #(.W(24), .D(512), .LAT(2)) u_tsm (.clk, .we(t_we[1]), .wa(t_wa), .wd(t_wd[25:2]), .re(t_re), .ra(t_ra),
    .rd(ts_q[25:2]));
  crl_cp_ram #(.W(24), .D(512), .LAT(2)) u_tsc (.clk, .we(t_we[2]), .wa(t_wa), .wd(t_wd[49:26]), .re(t_re), .ra(t_ra),
    .rd(ts_q[49:26]));
  crl_cp_ram #(.W(24), .D(512), .LAT(2)) u_tsz (.clk, .we(t_we[3]), .wa(t_wa), .wd(t_wd[73:50]), .re(t_re), .ra(t_ra),
    .rd(ts_q[73:50]));
  assign ts_rd = ts_q;
  // tsx : the state of the last read that wasn't the copy's , a clock after ts_q (the sequencer's tile , the flushed
  // tile ; the copy may read while a flush runs)
  logic [1:0] t_own;
  always_ff @(posedge clk) begin
    t_own <= {t_own[0], t_re && (seg_on || !(cmode && ts_re))};
    if (t_own[1]) tsx <= ts_q;
  end

  // tile engine : the sequencer in a segment , else the executor's FLUSH ; the values from tsx
  logic        x_te_v;
  logic [8:0]  x_te_t;
  assign te_v  = seg_on ? q_te_v : x_te_v;
  assign te_op = seg_on ? q_te_op : 2'd2;
  assign te_t  = seg_on ? q_te_t : x_te_t;
  assign te_c  = seg_on ? q_te_c : tsx[0];
  assign te_z  = seg_on ? q_te_z : tsx[1];
  assign te_cm = tsx[0] ? tsx[25:2] : 24'd0;
  assign te_cv = tsx[49:26];
  assign te_zv = tsx[73:50];

  // ============================================================ the executor
  logic [7:0]  op;
  logic [7:0]  fl8;
  logic [15:0] nw1, wi;   // NW - 1 , the payload word
  logic        lw11;      // the last payload word's bit 11 (COPY : the clear)
  logic [23:0] cp_off;
  logic        zd_pend;
  logic        abad;
  logic [31:0] adat, hdr;
  logic        pc12z, pc10z;  // COPY's ZMODE update (word 12 bit 4) , its PE_CTRL format Z24 (word 10 bits 0-2 3)
  // payload ram (COPY's 14 words)
  logic        pl_re;
  logic [3:0]  pl_ra;
  logic [31:0] pl_q;
  crl_cp_ram #(.W(32), .D(16), .LAT(1)) u_pl (.clk, .we(es == E_PL && w_v && w_pop), .wa(wi[3:0]), .wd(w_d),
    .re(pl_re), .ra(pl_ra), .rd(pl_q));

  // the expected address byte of payload word i of op (COMMANDS.md 4.3 , 7.3) ; 0 : not checked
  function automatic logic [8:0] xbyte(input logic [7:0] o, input logic [3:0] i);
    case (o)
      8'h20: xbyte = {1'b1, 8'h60 + 8'(i)};
      8'h21: xbyte = {1'b1, 8'h64 + 8'(i)};
      8'h22: xbyte = {1'b1, 8'h66};
      8'h30:
        case (i)
          4'd0: xbyte = {1'b1, 8'h49};
          4'd1: xbyte = {1'b1, 8'h4A};
          4'd2: xbyte = {1'b1, 8'h4B};
          4'd3: xbyte = {1'b1, 8'h4D};
          4'd4: xbyte = {1'b1, 8'h4E};
          4'd5: xbyte = {1'b1, 8'h4F};
          4'd6: xbyte = {1'b1, 8'h50};
          4'd7: xbyte = {1'b1, 8'h51};
          4'd8: xbyte = {1'b1, 8'h53};
          4'd9: xbyte = {1'b1, 8'h54};
          4'd10: xbyte = {1'b1, 8'h43};
          4'd11: xbyte = {1'b1, 8'h41};
          4'd12: xbyte = {1'b1, 8'h40};
          default: xbyte = {1'b1, 8'h52};
        endcase
      default: xbyte = 9'd0;
    endcase
  endfunction

  logic        h_zbad, x_last;
  logic [8:0]  xb;       // payload word wi's address byte (bit 8 : checked) , registered as wi moves
  assign h_zbad = zd_pend && !w_k[2];
  assign x_last = wi == nw1;
  assign w_pop  = w_v && go && run && (es == E_PL || (es == E_IDLE && !sl_v));  // sl_v : held a clock after sl_done

  // error capture : the first one
  logic        e_v;
  logic [7:0]  e_c;
  logic [31:0] e_d;
  logic        x_err_v;
  logic [7:0]  x_err_c;
  logic [31:0] x_err_d;
  always_comb begin
    e_v = 1'b0;
    e_c = '0;
    e_d = '0;
    if (x_err_v) begin
      e_v = 1'b1;
      e_c = x_err_c;
      e_d = x_err_d;
    end else if (l_err_v) begin
      e_v = 1'b1;
      e_c = {4'd0, l_err_c};
      e_d = l_err_d;
    end else if (r_err_v) begin
      e_v = 1'b1;
      e_c = {4'd0, r_err_c};
      e_d = r_err_d;
    end else if (s_err_v) begin
      e_v = 1'b1;
      e_c = {4'd0, s_err_c};
      e_d = s_err_d;
    end
  end

  // go registered : low from the clock after an error is seen (as err != 0) or a soft reset starts
  always_ff @(posedge clk) begin
    go   <= !ir && !errs && !hold && !e_v && !sr_w;
    go_r <= !ir && !errs && !hold && !e_v && !sr_w;
    go_s <= !ir && !errs && !hold && !e_v && !sr_w;
  end

  // ------------------------------------------------------------ TMEM line copies (PRELOAD , TLUT_LOAD)
  // lines : PRELOAD type 3 : 2 cnt (even / odd lines from 64 byte steps , each its own RAM check) , else cnt from pa ;
  // TLUT : ((n - 1) & 0x3FF) + 1 lines , entry e of 16 a line ; a line not in RAM reads 0 . guest addresses are
  // PA_MASK'd (26 bits) , GUEST_SIZE saturated at 2^27 - 1 (gsz) . TMEM_BASE is 1 MB aligned in r0 (RTL.md 4.10)
  logic        tm_tl;      // TLUT_LOAD
  logic [1:0]  tm_ty;
  logic [16:0] tm_n, rj, wj;
  logic        rje, wje, rz, jbad;  // rj == tm_n , wj == tm_n , rj == 0 (flops)
  logic [25:0] tm_pm;
  logic [19:0] tm_ev, tm_od;
  logic [9:0]  tm_r;
  logic        tm_ok;      // the whole range in RAM (type 0-2 , TLUT)
  logic [27:0] tm_end;
  logic [26:0] gsz;
  // reader : line rj -> src , dst (stage 1) , ok and the guest line's DDR3 address (stage 2) , the read (stage 3)
  logic [1:0]  rs;
  logic [26:0] r_src;
  logic [19:0] r_dst;
  logic        r_ok;
  logic        li_v, li_full, li_pop, li_ok;
  logic [19:0] li_dst;
  logic        x_rq;
  logic [27:0] x_rqa;
  logic [5:0]  x_rqn;
  // the writer : a guest beat at dq's head a write (type 0 : two , each half the bytes of both TMEM beats) , TLUT : 8
  // entries a beat (a TMEM line of 16 copies and a TLUT word each) ; a line not in RAM as zero beats
  typedef enum logic [2:0] {W_IDLE, W_PB, W_TL0, W_TL1, W_NX} ws_t;
  ws_t          ws;
  logic [19:0]  w_dst;
  logic [9:0]   w_rl;      // TLUT : the line's entries' TMEM line / 16 (tm_r + line)
  logic         w_ok, wb, wk, wlast;
  logic [2:0]   w_i;
  logic         wg, w_in;
  // the PRELOAD's type , set as E_TM starts (t0 w/ w_ok : type 0 and the line in RAM) : they pick each byte of a beat
  logic         t0, t1, t3, ty0;
  logic [27:0]  ga;        // the guest line's DDR3 address
  logic [27:0]  gbs;       // GUEST_TOP , GUEST_FWD 0 : GUEST_TOP - 32 (registered , the bases are static)
  logic [26:0]  gs32;      // gsz - 32 (gs_lo : gsz < 32)
  logic         gs_lo;
  always_ff @(posedge clk) begin
    gbs   <= guest_top[27:0] - (guest_fwd ? 28'd0 : 28'd32);
    gsz   <= guest_size[31:27] != 0 ? 27'h7FFFFFF : guest_size[26:0];
    gs32  <= gsz - 27'd32;
    gs_lo <= gsz < 27'd32;
  end
  // the guest beat in guest byte order : DDR3 beat wb of the line is guest beat wg (GUEST_FWD 0 : the line reversed)
  logic [127:0] gq, px;
  (* dont_merge *) logic fwd_x;  // guest_fwd again , for the data alone (static while a load runs)
  always_ff @(posedge clk) fwd_x <= guest_fwd;
  assign wg   = w_ok && !guest_fwd ? !wb : wb;
  assign w_in = !w_ok || (dq_ov && dq_tag == 2'd2);
  always_comb begin
    for (int b = 0; b < 16; b++) gq[8*b+:8] = !w_ok ? 8'd0 : fwd_x ? dq_od[8*b+:8] : dq_od[8*(15-b)+:8];
    // pre_nib's nibbles (mdl_cmd.cpp tmem_load) , nibble s at byte s >> 1 , high when s even : type 1 inside the beat ;
    // type 0 : TMEM beat wk's nibbles h (both halves) from the beat's {h[2] , wk , h[3] , h[1:0]}
    for (int n = 0; n < 32; n++) begin
      logic [4:0] q;
      if (t1) q = 5'((n & 16) | (n >> 1 & 7) | (n & 1) << 3);
      else if (t0) q = {n[2], wk, n[3], n[1:0]};
      else q = 5'(n);
      px[8*(n>>1)+(n[0] ? 0 : 4)+:4] = q[0] ? gq[8*q[4:1]+:4] : gq[8*q[4:1]+4+:4];
    end
  end

`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (ir) seen <= 1'b1;
    else if (seen && es == E_TM && (t3 != (!tm_tl && tm_ty == 2'd3) || (!tm_tl && t1 != (tm_ty == 2'd1)) ||
        (ws != W_IDLE && t0 != (!tm_tl && tm_ty == 2'd0 && w_ok)))) $error("crl_cp: the TMEM load's type flags");
`endif

  // ------------------------------------------------------------ init pass , EFB_RESET
  logic [12:0] ic;       // tile states 0-339 , TLUT entries 0-4095
  logic        in_tm;    // the TMEM image zeroed too (EFB_RESET)
  logic [11:0] tz;       // TMEM bursts of 32 beats asked , beats of the open one
  logic [4:0]  tzb;
  logic        inv_tk;   // the invalidate taken (tex_l1's ready , far away , goes into this flop alone) : inv_v falls a clock later , tex_l1 is busy w/ it then

  // ------------------------------------------------------------ the aperture , DBG , flushes
  logic [9:0]  ax, ay;
  logic        az, aout;
  logic [8:0]  at;
  logic [27:0] aa;
  logic [1:0]  xrc;      // ram read wait
  logic        a_beat;
  logic [31:0] a_w;
  logic [8:0]  flt;      // the copy's flush tile
  logic [1:0]  wq_q;     // clocks since the last write beat taken
  logic        wdone;    // every write of the cp taken by mem and mem's wr_idle settled
  logic        fl_cp;    // the flush is the copy's
  logic [3:0]  dtg;
  logic [15:0] dix;
  assign ax   = aper[9:0];
  assign ay   = aper[19:10];
  assign az   = aper[20];
  // registered (aper changes only at a register write or an access's end , clocks before the next access uses them) ;
  // EFB_BASE is 4 MB aligned in r0 (RTL.md 4.10)
  always_ff @(posedge clk) begin
    at   <= 9'({ay[9:5], 4'd0}) + 9'({ay[9:5], 2'd0}) + 9'(ax[9:5]);
    aout <= ax >= 10'd640 || ay >= 10'd528;
  end
  assign aa = {efb_base[27:22], az, at, ay[4:0], ax[4:0], 2'd0};
  assign dtg  = dbg[31:28];
  assign a_w  = dq_od[32*ax[1:0]+:32];
  // wr_idle a clock old : it falls a clock after the beat is taken (wq_q 3) , wr_iq two
  logic         wr_iq;
  always_ff @(posedge clk) wr_iq <= !ir && wr_idle;
  assign wdone = mm_idle && wr_iq && wq_q == 0;
`ifndef SYNTHESIS
  logic w_own;  // a beat of the cp's taken , mem not idle since
  logic seen_w;
  initial seen_w = 1'b0;
  always_ff @(posedge clk) begin
    if (ir) seen_w <= 1'b1;
    w_own <= !ir && ((m_wr && !m_wait) || (w_own && !wr_idle));
    if (seen_w && !ir && wdone && w_own) $error("crl_cp: wdone w/ the cp's write in mem");
  end
`endif
  // (a COPY takes pipe_idle a clock old , pidle : the last ref went out more than a clock before E_CPY0 (its SEGMENT's E_RET , E_IDLE))
  // the SEGMENT's end registered : every part of it idle in one clock (they stay so till the next one) , not in seg_go's (seg_gw) , whose
  // clock they still show the last one's end
  logic        seg_end;
  always_ff @(posedge clk) seg_end <= seg_on && !seg_gw && q_done && is_idle && rc_idle;
  always_ff @(posedge clk)
    if (ir) wq_q <= '0;
    else if (m_wr && !m_wait) wq_q <= 2'd3;
    else if (wq_q != 0) wq_q <= wq_q - 2'd1;
  assign dix  = dbg[15:0];

  // executor read client 4 : TMEM lines , the aperture's beat
  logic        a_rq;
  assign x_rq  = es == E_TM && rs == 2'd2 && r_ok && !li_full && dq_fr2 && go;
  assign a_rq  = es == E_SLR && xrc == 2'd0 && !sl_wr && !sl_dbg && dq_fr1 && go;
  // (by the state alone : looked at only w/ x_rq or a_rq)
  assign x_rqa = es == E_SLR ? {aa[27:4], 4'd0} : {ga[27:4], 4'd0};
  assign x_rqn = es == E_SLR ? 6'd1 : 6'd2;
  assign rq_v[4] = x_rq || a_rq;
  assign rq_a[4] = x_rqa;
  assign rq_n[4] = x_rqn;
  crl_fifo #(.W(21), .LG(4)) u_li (.clk, .rst(ir), .push(es == E_TM && rs == 2'd2 && (!r_ok || rq_rdy[4]) && !li_full
    && go && (!r_ok || x_rq)), .d({r_ok, r_dst}), .full(li_full), .pop(li_pop), .v(li_v), .q({li_ok, li_dst}));
  assign dq_pop_x = dq_ov && dq_tag == 2'd2 && go && ((ws == W_NX && w_ok) || (es == E_SLR && xrc == 2'd3));
  assign li_pop   = ws == W_IDLE && li_v && es == E_TM && go;

  // the write client : TMEM line (2 beats) , TLUT entry (2 beats) , TMEM zero (32) , the fence word , the aperture
  // the data : a word in its lane (FENCE's value , the aperture's) , a TLUT entry's , a TMEM beat (0 w/o w_ok : a line
  // not in RAM , EFB_RESET's zeroes)
  assign wq_d = es == E_FEN ? {4{s_pb}} : es == E_SLW ? {4{8'd0, sl_wd[23:0]}} : tm_tl ? {8{gq[16*w_i+:16]}} : px;
  always_comb begin
    wq_v  = 1'b0;
    wq_a  = {tmem_base[27:20], w_dst[19:5], t0 ? wk : wg, 4'd0};
    wq_n  = 6'd1;
    wq_be = t0 ? (wg ? 16'hFF00 : 16'h00FF) : 16'hFFFF;
    if (es == E_TM && ws == W_PB) wq_v = go && w_in;
    else if (es == E_TM && (ws == W_TL0 || ws == W_TL1)) begin
      wq_v  = go && w_in;
      wq_a  = {tmem_base[27:20], 1'b1, w_rl, wg, w_i, 5'd0};
      wq_n  = 6'd2;
      wq_be = 16'hFFFF;
    end else if ((es == E_INITW || es == E_INIT) && in_tm && !tz[11]) begin  // (tz stops at 2048)
      wq_v  = 1'b1;
      wq_a  = {tmem_base[27:20], tz[10:0], 9'd0};
      wq_n  = 6'd32;
      wq_be = 16'hFFFF;
    end else if (es == E_FEN && fence_addr != 0) begin
      wq_v  = go && wdone;
      wq_a  = {fence_addr[27:4], 4'd0};
      wq_be = 16'hF << {fence_addr[3:2], 2'd0};
    end else if (es == E_SLW && xrc == 2'd2 && !a_beat) begin
      wq_v  = go;
      wq_a  = {aa[27:4], 4'd0};
      wq_be = 16'hF << {ax[1:0], 2'd0};
    end
  end

  // the TLUT port : the init pass , DBG , TLUT_LOAD entries
  always_comb begin
    tl_we = 1'b0;
    tl_a  = ic[11:0];
    tl_d  = '0;
    if ((es == E_INIT || es == E_INITW) && !ic[12]) tl_we = 1'b1;
    else if (es == E_SL && sl_dbg && sl_wr && dtg == 4'd1) begin
      tl_we = 1'b1;
      tl_a  = dix[11:0];
      tl_d  = sl_wd[15:0];
    end else if (es == E_TM && ws == W_TL0) begin
      tl_we = wq_rdy;  // the address and data w/o the ready (the memory's : the copies' write registers' worst path)
      tl_a  = {w_rl[7:0], wg, w_i};
      tl_d  = {gq[16*w_i+:8], gq[16*w_i+8+:8]};  // the entry's big-endian halfword (the TMEM line's data , wq_d's)
    end
  end

  assign cr_we  = es == E_SL && sl_dbg && dtg == 4'd0 && sl_wr;
  assign cr_re  = es == E_SL && sl_dbg && dtg == 4'd0 && !sl_wr;
  assign cr_a   = dix[8:0];
  assign cr_wd  = sl_wd;
  assign fl_rdy = es == E_CPYW && !cy_done;
  assign inv_lo = '0;
  assign inv_hi = '0;
  assign pl_re  = es == E_CPY1;
  assign pl_ra  = wi[3:0];
  assign cy_v   = es == E_CPY2 && !hold;
  assign cy_d   = pl_q;
  assign seg_on = es == E_SEGW;
  assign cmode  = es == E_CPYW || ((es == E_FL || es == E_FLW || es == E_FLT || es == E_FLD || es == E_FLC) && fl_cp);
  assign x_te_v = es == E_FLT && !hold;
  assign x_te_t = fl_cp ? flt : at;

  // the executor's ram port
  always_comb begin
    x_re = 1'b0;
    x_ra = at;
    x_we = 1'b0;
    x_wa = at;
    x_wf = 4'b0001;
    x_wd = {sl_wd[23:0], sl_wd[23:0], sl_wd[23:0], es == E_FLC ? 2'b00 : sl_wd[1:0]};
    if (es == E_INIT || es == E_INITW) begin
      x_we = ic < 13'd340;
      x_wa = ic[8:0];
      x_wf = 4'hF;
      x_wd = {24'd0, 24'd0, 24'hFFFFFF, 1'b1, 1'b1};
    end else if (es == E_SL && sl_dbg && dtg == 4'd2) begin
      x_re = !sl_wr;
      x_ra = dix[10:2];
      x_we = sl_wr;
      x_wa = dix[10:2];
      x_wf = 4'b0001 << dix[1:0];
    end else if (es == E_SL && !sl_dbg && !aout) x_re = 1'b1;
    else if (es == E_FL) x_re = 1'b1;
    else if (es == E_FLC) x_we = 1'b1;
    if (es == E_FL || es == E_FLC) begin
      x_ra = fl_cp ? flt : at;
      x_wa = fl_cp ? flt : at;
    end
  end

  // perf
  logic busy_c;
  assign busy_c  = !(es == E_IDLE || es == E_ERR || es == E_SL || es == E_SLR || es == E_SLW ||
                   ((es == E_FL || es == E_FLW || es == E_FLT || es == E_FLD || es == E_FLC) && !fl_cp));
  assign st_busy = busy_c || sr_s != 2'd0;
  assign pv[0]   = busy_c;
  assign pv[2]   = q_tile;
  assign pv[3]   = ip_ref;
  assign pv[6]   = ip_sdrain;
  assign pv[7]   = sp_drain;
  assign pv[8]   = ip_dclk || sp_dclk;
  assign pv[9]   = m_beat;
  assign st_idle = rptr == wptr && es == E_IDLE && !sl_v && wr_idle && mm_idle && sr_s == 2'd0 && !sr_w;

  logic        p_seg, p_cpy, p_tm;
  assign pv[1] = p_seg;
  assign pv[4] = p_cpy;
  assign pv[5] = p_tm;

  always_ff @(posedge clk) inv_tk <= !ir && inv_v && inv_rdy;
`ifndef SYNTHESIS
  always_ff @(posedge clk)
    if (seen && !ir) begin
      if (inv_tk && inv_v && inv_rdy) $error("crl_cp: an invalidate taken twice");
      if (seg_end && es == E_SEGW && !(q_done && is_idle && rc_idle)) $error("crl_cp: a SEGMENT's end w/ work left");
    end
`endif

  // segment parse (gold_seg_parse)
  logic seg_bad;  // (registered at E_PLX)

  always_ff @(posedge clk) begin
    x_err_v  <= 1'b0;
    seg_go   <= 1'b0;
    seg_gw   <= 1'b0;
    r_fl     <= 1'b0;
    sl_done  <= 1'b0;
    fl_done  <= 1'b0;
    dbg_ev_v <= 1'b0;
    p_seg    <= 1'b0;
    p_cpy    <= 1'b0;
    p_tm     <= 1'b0;
    irq_set  <= '0;
    if (ir) begin
      es       <= E_INIT;
      ic       <= '0;
      in_tm    <= 1'b0;
      tz       <= '0;
      tzb      <= '0;
      inv_v    <= 1'b0;
      err      <= '0;
      rptr     <= '0;
      zd_pend  <= 1'b0;
      rs       <= '0;
      ws       <= W_IDLE;
      fl_cp    <= 1'b0;
      a_beat   <= 1'b0;
      xrc      <= '0;
      if (rst) fence_done <= '0;
    end else begin
      // the copy's flush requests
      if (es == E_CPYW && fl_v && fl_rdy) begin
        fl_cp <= 1'b1;
        flt   <= fl_t;
        xrc   <= '0;
        es    <= E_FL;
      end
      case (es)
        // ---------------------------------------------------- the pass of power-on / SOFT_RESET , EFB_RESET
        E_INIT, E_INITW: begin
          if (!ic[12]) ic <= ic + 13'd1;
          if (wq_v && wq_rdy) begin
            tzb <= tzb + 5'd1;
            if (tzb == 5'd31) tz <= tz + 12'd1;
          end
          if (ic[12] && (!in_tm || tz[11]) && wdone) begin
            inv_v    <= 1'b1;
            inv_kind <= 3'd2;
          end
          if (inv_tk) begin
            inv_v <= 1'b0;
            if (es == E_INITW) begin
              es <= E_RET;
            end else es <= E_IDLE;
          end
        end
        // ---------------------------------------------------- a command's header
        E_IDLE:
          if (sl_v && !sl_done) begin
            es  <= E_SL;
            xrc <= '0;
            a_beat <= 1'b0;
          end else if (w_pop) begin
            hdr      <= w_d;
            op       <= w_d[31:24];
            fl8      <= w_d[23:16];
            nw1      <= w_d[15:0] - 16'd1;
            xb       <= xbyte(w_d[31:24], 4'd0);
            cp_off   <= w_p;
            wi       <= '0;
            abad     <= 1'b0;
            dbg_ev_v <= 1'b1;
            dbg_ev_op <= w_d[31:24];
            dbg_ev_end <= 1'b0;
            if (w_k[3]) rptr <= w_np;
            if (h_zbad) begin
              x_err_v <= 1'b1;
              es      <= E_ERR;
              x_err_c <= 8'h05;
              x_err_d <= w_d;
              cp_off  <= w_p;
            end else if (w_k[0]) begin
              x_err_v <= 1'b1;
              es      <= E_ERR;
              x_err_c <= 8'h01;
              x_err_d <= w_d;
            end else if (w_k[1]) begin
              x_err_v <= 1'b1;
              es      <= E_ERR;
              x_err_c <= 8'h02;
              x_err_d <= w_d;
            end else if (!w_k[3]) es <= E_PL;
            else if (w_d[31:24] == 8'h40) begin
              // EFB_RESET
              es    <= E_INITW;
              ic    <= '0;
              in_tm <= 1'b1;
              tz    <= '0;
              tzb   <= '0;
              w_ok  <= 1'b0;
              t0    <= 1'b0;
            end else es <= E_RET;  // NOP w/o payload
          end
        // ---------------------------------------------------- the payload
        E_PL:
          if (w_pop) begin
            wi <= wi + 16'd1;
            xb <= xbyte(op, wi[3:0] + 4'd1);
            case (wi)
              16'd0: s_pb <= w_d;
              16'd1: s_ps <= w_d;
              16'd2: s_sb <= w_d;
              16'd3: s_ss <= w_d;
              16'd4: s_tt <= w_d;
              16'd5: s_nt <= w_d[8:0];
              16'd6: begin s_zd <= w_d[31]; s_zx0 <= w_d[9:0]; s_zy0 <= w_d[19:10]; end
              16'd7: begin s_zx1 <= w_d[9:0]; s_zy1 <= w_d[19:10]; end
              default: ;
            endcase
            if (wi == 16'd10) pc10z <= w_d[2:0] == 3'd3;
            if (wi == 16'd12) pc12z <= w_d[4];
            if (xb[8] && w_d[31:24] != xb[7:0] && !abad) begin
              abad <= 1'b1;
              adat <= w_d;
            end
            if (x_last) begin
              rptr <= w_np;
              lw11 <= w_d[11];
              es   <= E_PLX;
            end
          end
        // ---------------------------------------------------- the payload's checks (abad : a word's address byte)
        E_PLX:
          // ZDEAD : this COPY clears (bit 11) , writes z (ZMODE bit 4) , not Z24
          if (zd_pend) begin
            zd_pend <= 1'b0;
            if (!(lw11 && pc12z && !pc10z)) begin
              x_err_v <= 1'b1;
              es      <= E_ERR;
              x_err_c <= 8'h05;
              x_err_d <= hdr;
            end else if (abad) begin
              x_err_v <= 1'b1;
              es      <= E_ERR;
              x_err_c <= 8'h03;
              x_err_d <= adat;
            end else es <= E_CPY0;
          end else if (abad) begin
            x_err_v <= 1'b1;
            es      <= E_ERR;
            x_err_c <= 8'h03;
            x_err_d <= adat;
          end else
            case (op)
              8'h01: es <= E_JMP;
              8'h02: es <= E_FEN;
              8'h10: es <= E_SEG;
              8'h20, 8'h21: begin
                es    <= E_TM;
                tm_tl <= op == 8'h21;
                ty0   <= op == 8'h20 && tm_ty == 2'd0;
                t1    <= tm_ty == 2'd1;
                t3    <= op == 8'h20 && tm_ty == 2'd3;
              end
              8'h22: begin
                es       <= E_INV;
                inv_kind <= 3'd0;
              end
              8'h30: es <= E_CPY0;
              default: es <= E_RET;  // NOP , MARK
            endcase
        // ---------------------------------------------------- JUMP
        E_JMP:
          if (jbad) begin
            x_err_v <= 1'b1;
            es      <= E_ERR;
            x_err_c <= 8'h08;
            x_err_d <= s_pb;
          end else begin
            r_fl  <= 1'b1;
            r_flp <= s_pb[23:0];
            rptr  <= s_pb[23:0];
            es    <= E_RET;
          end
        // ---------------------------------------------------- FENCE
        E_FEN:
          if (fence_addr == 0 || (wq_v && wq_rdy)) es <= E_FENW;
        E_FENW:
          if (wdone && !m_wr) begin
            fence_done <= s_pb;
            if (fl8[0] && irq_en) irq_set <= 2'b01;
            es <= E_RET;
          end
        // ---------------------------------------------------- SEGMENT
        E_SEG:
          if (seg_bad) begin
            x_err_v <= 1'b1;
            es      <= E_ERR;
            x_err_c <= 8'h04;
            x_err_d <= hdr;
          end else begin
            seg_go <= 1'b1;
            seg_gw <= 1'b1;
            p_seg  <= 1'b1;
            es     <= E_SEGW;
          end
        E_SEGW:
          if (seg_end) begin
            zd_pend <= s_zd;
            es      <= E_RET;
          end
        // ---------------------------------------------------- PRELOAD , TLUT_LOAD
        E_TM: begin
          // reader
          case (rs)
            2'd0:
              if (!rje) begin
                // the guest line pa + 32 rj (type 3 : PA_MASK'd , below) ; dst : ev / od + 32 (rj >> 1) , else ev + 32 rj
                r_src <= 27'(tm_pm) + {5'd0, rj[16:0], 5'd0};
                r_dst <= tm_tl ? 20'(rj) : (t3 && rj[0] ? tm_od : tm_ev) + (t3 ? {rj[15:1], 5'd0} : {rj[14:0], 5'd0});
                rs    <= 2'd1;
              end
            2'd1: begin
              // GUEST_FWD 0 : GUEST_TOP - 32 - src as GUEST_TOP - 32 + ~src + 1
              ga   <= gbs + (28'(t3 ? {1'b0, r_src[25:0]} : r_src) ^ {28{!guest_fwd}}) + 28'(!guest_fwd);
              r_ok <= t3 ? !gs_lo && {1'b0, r_src[25:0]} <= gs32 : tm_ok;
              rs   <= 2'd2;
            end
            default:
              if (go && !li_full && (!r_ok || x_rq) && (!r_ok || rq_rdy[4])) begin
                rj  <= rj + 17'd1;
                rje <= rj + 17'd1 == tm_n;
                rz  <= 1'b0;
                rs  <= 2'd0;
              end
          endcase
          // writer : a line's 2 guest beats ; W_NX pops the beat written (a clock after its last write)
          case (ws)
            W_IDLE:
              if (li_pop) begin
                w_dst <= li_dst;
                w_rl  <= tm_r + li_dst[9:0];
                w_ok  <= li_ok;
                t0    <= ty0 && li_ok;
                wb    <= 1'b0;
                wk    <= 1'b0;
                w_i   <= '0;
                ws    <= tm_tl ? W_TL0 : W_PB;
              end else if (wje && rje && wdone && !m_wr) begin
                // done : invalidate the TMEM lines
                es       <= E_INV;
                inv_kind <= 3'd1;
                p_tm     <= 1'b1;
              end
            W_PB:
              if (wq_rdy) begin
                wk <= !wk;
                if (!t0 || wk) begin
                  wlast <= wb;
                  ws    <= W_NX;
                end
              end
            W_TL0: if (wq_rdy) ws <= W_TL1;
            W_TL1:
              if (wq_rdy) begin
                w_i <= w_i + 3'd1;
                ws  <= W_TL0;
                if (w_i == 3'd7) begin
                  wlast <= wb;
                  ws    <= W_NX;
                end
              end
            default: begin
              // W_NX : the beat popped (dq_pop_x) , the next beat or the line done
              wb <= 1'b1;
              ws <= tm_tl ? W_TL0 : W_PB;
              if (wlast) begin
                ws <= W_IDLE;
                wj  <= wj + 17'd1;
                wje <= wj + 17'd1 == tm_n;
              end
            end
          endcase
        end
        // ---------------------------------------------------- invalidates : TEX_INVAL (0) , after a TMEM load (1)
        E_INV: begin
          inv_v <= !inv_tk;
          if (inv_tk) es <= E_RET;
        end
        // ---------------------------------------------------- COPY
        E_CPY0:
          if (wdone && pidle) begin
            wi <= '0;
            es <= E_CPY1;
          end
        E_CPY1: es <= E_CPY2;
        E_CPY2:
          if (cy_rdy && !hold) begin
            wi <= wi + 16'd1;
            es <= wi == 16'd13 ? E_CPYW : E_CPY1;
          end
        E_CPYW:
          if (cy_done) begin
            p_cpy <= 1'b1;
            es    <= E_RET;
          end
        // ---------------------------------------------------- retire : every write taken
        E_RET:
          if (wdone && !m_wr) begin
            dbg_ev_v   <= 1'b1;
            dbg_ev_op  <= op;
            dbg_ev_end <= 1'b1;
            es         <= E_IDLE;
          end
        E_ERR: if (sl_v && !sl_done) es <= E_SL;  // the aperture and DBG still answer
        // ---------------------------------------------------- the aperture and DBG
        E_SL: begin
          xrc <= '0;
          if (sl_dbg)
            case (dtg)
              4'd0: begin
                if (sl_wr) begin
                  sl_done <= 1'b1;
                  es      <= E_IDLE;
                end else es <= E_SLR;
              end
              4'd2:
                if (sl_wr) begin
                  // DBG tile state word : the field written (x_wgo : no copy , no segment now)
                  sl_done <= 1'b1;
                  es      <= E_IDLE;
                end else es <= E_SLR;
              default: begin
                sl_rd   <= '0;
                sl_done <= 1'b1;
                es      <= E_IDLE;
              end
            endcase
          else if (aout) begin
            sl_rd   <= '0;
            sl_done <= 1'b1;
            es      <= E_IDLE;
          end else if (x_rgo) es <= sl_wr ? E_SLW : E_SLR;
          a_beat <= 1'b0;
        end
        E_SLR: begin
          // DBG ring 2 clocks , DBG tile state 2 clocks , the aperture : the state and the beat
          if (sl_dbg) begin
            xrc <= xrc + 2'd1;
            if (xrc == 2'd1) begin
              sl_rd   <= dtg == 4'd0 ? cr_rd : dix[1:0] == 0 ? {30'd0, ts_q[1:0]} : dix[1:0] == 2'd1 ?
                         {8'd0, ts_q[25:2]} : dix[1:0] == 2'd2 ? {8'd0, ts_q[49:26]} : {8'd0, ts_q[73:50]};
              sl_done <= 1'b1;
              es      <= E_IDLE;
            end
          end else begin
            if (xrc == 2'd0) begin
              if (a_rq && rq_rdy[4]) xrc <= 2'd3;
            end else if (dq_pop_x) begin
              sl_rd   <= {8'd0, az ? (ts_q[1] ? ts_q[73:50] : a_w[23:0]) :
                         ts_q[0] ? (a_w[23:0] & ~ts_q[25:2]) | (ts_q[49:26] & ts_q[25:2]) : a_w[23:0]};
              sl_done <= 1'b1;
              es      <= E_IDLE;
            end
          end
        end
        E_SLW: begin
          // the aperture : a tile w/ pending state is flushed first (E_FLT a clock later : tsx) , then the word
          if (xrc != 2'd2) xrc <= xrc + 2'd1;
          if (xrc == 2'd1 && ts_q[1:0] != 0) begin
            fl_cp <= 1'b0;
            es    <= E_FLT;
          end
          if (wq_v && wq_rdy) a_beat <= 1'b1;
          if (a_beat && mm_idle && !m_wr) begin
            sl_done <= 1'b1;
            es      <= E_IDLE;
          end
        end
        // ---------------------------------------------------- a flush (the copy's fl_v , an aperture write) : its
        // state , FLUSH when pending , the state written w/o CPEND / ZPEND
        E_FL: if (x_rgo) es <= E_FLW;
        E_FLW: begin
          xrc <= xrc + 2'd1;
          if (xrc == 2'd1) begin
            if (ts_q[1:0] == 0) begin
              fl_done <= 1'b1;
              fl_cp   <= 1'b0;
              es      <= E_CPYW;
            end else es <= E_FLT;
          end
        end
        E_FLT: if (te_rdy && !hold) es <= E_FLD;
        E_FLD:
          if (te_done) es <= E_FLC;
        E_FLC:
          if (x_wgo) begin
            if (fl_cp) begin
              fl_done <= 1'b1;
              fl_cp   <= 1'b0;
              es      <= E_CPYW;
            end else begin
              es  <= E_SLW;
              xrc <= 2'd2;
            end
          end
        default: es <= E_IDLE;
      endcase
      // errors : stop , the code , the command's offset , ERR_DATA , IRQ_STATUS bit 1
      if (e_v && !errs) begin
        err      <= e_c;
        err_info <= {8'd0, cp_off};
        err_data <= e_d;
        irq_set  <= 2'b10;
        es       <= E_ERR;
      end
      // TMEM load parameters (at the payload's end)
      if (es == E_PL && w_pop && x_last) begin
        rj <= '0;
        wj <= '0;
        rs <= '0;
        tm_pm <= {s_pb[20:0], 5'd0};
        if (op == 8'h21) begin
          tm_r  <= w_d[9:0];
          tm_n  <= w_d[20:10] == 0 ? 17'd0 : 17'(11'(w_d[20:10] - 11'd1) & 11'h3FF) + 17'd1;
        end else begin
          tm_ev <= {s_ps[14:0], 5'd0};
          tm_od <= {s_sb[14:0], 5'd0};
          tm_ty <= w_d[16:15];
          tm_n  <= w_d[16:15] == 2'd3 ? 17'({w_d[14:0], 1'b0}) : {2'd0, w_d[14:0]};
        end
      end
      // the range check of type 0-2 and TLUT (one clock after the parameters)
      if (es == E_PLX) begin
        jbad   <= s_pb[1:0] != 0 || (s_pb & ~{8'd0, ring_mask}) != 0;  // JUMP's target (RING_SIZE a power of 2)
        seg_bad <= hdr != 32'h10010008 || s_pb[4:0] != 0 || s_sb[4:0] != 0 || s_tt[4:0] != 0 || s_nt == 0 ||
                   s_nt > 9'd340;
        tm_end <= 28'(tm_pm) + {6'd0, tm_n, 5'd0};
        rje    <= tm_n == 0;
        wje    <= tm_n == 0;
        rz     <= 1'b1;
      end
      if (es == E_TM && rz && rs == 2'd0) tm_ok <= tm_end <= 28'(gsz);
    end
  end
endmodule
