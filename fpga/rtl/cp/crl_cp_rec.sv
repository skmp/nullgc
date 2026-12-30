// crl_cp_rec: a segment's prims into the setup store (docs/fpga/RTL.md 4.1, 6.12; COMMANDS.md 5.4). A ref's compact prim (a
// beat: the bbox, the state header, 3 vertices) is read ahead (phase 1), then in ref order: the header's draw words, a setup
// slot (ring order), the checks, and the job for the setup unit (crl_su, docs/fpga/SETUP.md), which reads the vertices
// through its cache (the beats through the shared FIFO, dq) and writes the prim's quads (GX_PRIM_W_*) into store B (all 48)
// and store A (quads 0-5), halves of a quad on their own. None of it waits for a state slot, nor for the tile: the setup runs
// up to a ring ahead of the pipe, into the next tiles. The resolver behind it (a FIFO of the refs dispatched) gets each ref its
// state slot (crl_cp_st), in ref order, and gives it to the issuer: it leaves when the prim's last quad is written (wr_cnt).
// The draw words come from a cache of the headers' second beats, read through phase 1's client on a miss. A prim w/o a
// coordinate needs to know whether its state makes texture requests, seen only as the state loads: the first such prim of a
// header goes to the resolver before its job and waits, the header's entry then keeps the answer.
// Checks (error 0x04, ERR_DATA the ref): the prim not on 4 words or past PRIM_SIZE, the tile outside its bbox tiles,
// ncol > 2, ntex > 8, a vertex past PRIM_SIZE. All before the job: the unit runs only good prims. A bad ref is the last one
// dispatched; the resolver raises its error once the states of the refs before it are loaded (their errors come first, as in
// the model), without its own state. A header past STATE_SIZE is crl_cp_st's error.
module crl_cp_rec #(
  parameter  int SETUP_SLOTS = 64,
  parameter  int PRIM_LG     = 8,   // prims read ahead , 2^n (an M10K's depth)
  parameter  int PRIM_OUT    = 8,   // phase 1 reads in flight (<= 8 : a header's read queues behind them)
  parameter  int PR_LAT      = 2,
  parameter int BD          = SETUP_SLOTS * 48
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
  input  logic [31:0] state_base,
  input  logic        seg,      // a SEGMENT starts (idle) : no vertex of the last one
  input  logic [31:0] prim_base,
  input  logic [31:0] prim_size,
  // refs
  input  logic        r_v,
  output logic        r_rdy,
  input  logic [27:0] r_ref,
  input  logic [8:0]  r_k,
  input  logic [9:0]  r_xy,     // {ty , tx}
  input  logic        r_lr,
  input  logic        r_lt,
  // memory : phase 1 (client 1) , the vertices (client 3 , into dq)
  output logic        p_rq_v,
  input  logic        p_rq_rdy,
  output logic [27:0] p_rq_a,
  output logic [5:0]  p_rq_n,
  input  logic        p_rv_v,
  input  logic [127:0] rv_d,
  output logic        b_rq_v,
  input  logic        b_rq_rdy,
  output logic [27:0] b_rq_a,
  output logic [5:0]  b_rq_n,
  input  logic [8:0]  dq_free,
  input  logic        dq_v,     // dq's head is a vertex beat
  input  logic [127:0] dq_d,
  output logic        dq_pop,
  // setup slots
  input  logic [6:0]  fr_p,     // slots freed (ring order , mod 128) , from the issuer
  output logic        sd_req,   // a fill waits for a busy slot
  // state slot of each ref , the slots' draw words
  output logic        sr_v,
  output logic [31:0] sr_st,
  output logic        sr_go,    // the resolver has nothing : every ref dispatched is with the issuer
  input  logic        sr_done,
  input  logic [1:0]  sr_slot,
  input  logic [3:0]  loading,
  input  logic [3:0]  tx,       // the slot's state makes texture requests (loaded : known)
  // to the issuer
  output logic        iq_v,
  input  logic        iq_full,
  output logic [29:0] iq_d,     // {pslot 6 , sslot 2 , xy 10 , k 9 , lr , lt , 1'b0}
  output logic [7:0]  wr_cnt,   // prims written
  output logic        idle,
  output logic        err_v,
  output logic [3:0]  err_c,
  output logic [31:0] err_d,
  // the setup store's read ports
  input  logic        pa_re,
  input  logic [5:0]  pa_slot,
  input  logic [5:0]  pa_q,
  output logic [127:0] pa_d,
  input  logic        pb_re,
  input  logic [5:0]  pb_slot,
  input  logic [5:0]  pb_q,
  output logic [127:0] pb_d
);
  genvar gv_h;
  generate
  if (PR_LAT != 2) begin : g_lat
    
`ifndef SYNTHESIS
    $error("crl_cp_rec: PR_LAT 2 (the M10K read and an output register)");
`endif

  end
  endgenerate
  // ============================================================ phase 1 : the prims , read ahead
  logic [27:0] ra;        // the head ref's prim , registered : ra_v once it is the head's (a clock after the head moves ; a
  logic        ra_v;      // client's turn at crl_cp_mm comes every 6)
  logic [PRIM_LG:0] pres; // refs taken , not dispatched yet
  logic        pi_v, rs_v, pop;
  logic [48:0] pi_q;      // ref , k , xy , lr , lt
  logic [117:0] rs_q;     // the prim : vertices 63 , state header 15 , y1 x1 y0 x0 10 each
  always_ff @(posedge clk) begin
    ra   <= prim_base[27:0] + {r_ref[25:0], 2'd0};
    ra_v <= !rst && r_v && !r_rdy;
  end
  logic        hrq, hw, hrv;      // a header asked for , waited for , its beat
  logic [3:0]  po, hl;            // prim beats on their way , those ahead of the header's
  logic [27:0] hra;
  assign p_rq_v = go && (hrq || ra_v && !pres[PRIM_LG] && 5'(po) < 5'(PRIM_OUT));
  assign r_rdy  = !hrq && p_rq_v && p_rq_rdy;
  assign p_rq_a = hrq ? hra : {ra[27:4], 4'd0};
  assign hrv    = p_rv_v && hw && hl == 0;
  assign p_rq_n = 6'd1;
  logic [PRIM_LG+1:0] pi_n, rs_n;
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && ra_v && (!r_v || ra != prim_base[27:0] + {r_ref[25:0], 2'd0}))
      $error("crl_cp_rec: ra isn't the head ref's");
`endif
  crl_cp_bfifo #(.W(49), .LG(PRIM_LG)) u_pi (.clk, .rst, .clr(1'b0), .push(r_rdy), .d({r_ref, r_k, r_xy, r_lr, r_lt}),
    .o_v(pi_v), .o_d(pi_q), .pop, .cnt(pi_n));
  crl_cp_bfifo #(.W(118), .LG(PRIM_LG)) u_rs (.clk, .rst, .clr(1'b0), .push(p_rv_v && !hrv), .d({rv_d[126:64], rv_d[54:0]}),
    .o_v(rs_v), .o_d(rs_q), .pop, .cnt(rs_n));
  wire _unused_n = &{1'b0, pi_n, rs_n, pi_v};
  logic [27:0] d_ref;
  logic [8:0]  d_k;
  logic [9:0]  d_xy;
  logic        d_lr, d_lt;
  assign {d_ref, d_k, d_xy, d_lr, d_lt} = pi_q;

  // ============================================================ the headers' draw words
  // a direct mapped cache of the state headers' second beats , {valid , header 14:8 , ntex , ncol , qo , ofs_x , ofs_y} ,
  // emptied at a SEGMENT (256 clocks , nothing dispatched)
  logic         swp, hc_we;
  logic [7:0]   swa;
  logic [38:0]  hc_q, hc_d;
  logic         tk, tk_x, txl;  // the header's state makes texture requests (tk_x) , known (tk) : its state was loaded once
  logic [28:0]  hdw;
  logic [14:0]  dst;
  logic [28:0] w;
  logic [1:0]  dss;
  assign dst  = rs_q[54:40];
  assign hdw  = {rv_d[67:64], rv_d[69:68], rv_d[72], rv_d[106:96], rv_d[122:112]};
  assign hc_we = swp || hrv || txl;
  // (the word's select by the state alone : txl is in the write enable)
  assign hc_d = swp ? '0 : {1'b1, dst[14:8], ds == D_TX ? w : hdw, ds == D_TX, tx[dss]};
  crl_cp_ram #(.W(39), .D(256), .LAT(1)) u_hc (.clk, .we(hc_we), .wa(swp ? swa : dst[7:0]), .wd(hc_d), .re(1'b1), .ra(dst[7:0]), .rd(hc_q));

  // ============================================================ dispatch
  // D_IDLE a prim is there ; D_LK its header looked up ; D_SLOT a setup slot ; D_HRQ , D_HW its header read ; D_LIM , D_CHK
  // its vertices' bound ; D_TX (no coordinate) its state resolved ; D_JOB the unit takes it ; D_PUSH to the resolver
  typedef enum logic [3:0] {D_IDLE, D_LK, D_SLOT, D_HRQ, D_HW, D_LIM, D_CHK, D_TX, D_TXW, D_JOB, D_PUSH, D_STOP} ds_t;
  ds_t         ds;
  logic [6:0]  ap;
  logic        full_s, j_rdy, d_bad, c_bad, hit, psh, s_none;
  logic [33:0] rend;
  logic [21:0] pz;        // PRIM_SIZE in 8 byte units , at most 2^22 - 1 (a vertex ends before 2^21 + 15)
  logic [22:0] vlim;      // the last place a vertex can start , signed
  logic        j_tz;
  logic [3:0]  np;        // its pairs of words
  assign full_s = 7'(ap - fr_p) >= 7'(SETUP_SLOTS);
  assign rend   = {4'd0, d_ref, 2'd0} + 34'd16;
  assign sd_req = ds == D_SLOT && full_s && !d_bad;
  assign hrq    = ds == D_HRQ;
  assign hw     = ds == D_HW;
  assign np     = 4'd2 + 4'(w[24]) + w[28:25] + (w[22] ? 4'((w[28:25] + 4'd1) >> 1) : 4'd0);
  logic         qp;
  assign qp     = go && ds == D_PUSH;
  assign pop    = qp && !(d_bad || c_bad || w[28:25] == 0 && !tk) || go && ds == D_JOB && j_rdy && psh;
  always_ff @(posedge clk) begin
    pz    <= prim_size[31:25] != 0 ? 22'h3FFFFF : prim_size[24:3];
    hra   <= {state_base[27:5] + 23'(dst), 5'd16};
    d_bad <= d_ref[1:0] != 0 || rend > {2'd0, prim_size} ||
             d_xy[4:0] < rs_q[9:5] || d_xy[4:0] > rs_q[29:25] || d_xy[9:5] < rs_q[19:15] || d_xy[9:5] > rs_q[39:35];
    vlim  <= {1'b0, pz} - 23'(np);
    c_bad <= w[24:23] == 2'd3 || w[28:25] > 4'd8 || vlim[22] || {1'b0, rs_q[75:55]} > vlim[21:0] ||
             {1'b0, rs_q[96:76]} > vlim[21:0] || {1'b0, rs_q[117:97]} > vlim[21:0];
    j_tz  <= w[28:25] == 0 && tk_x;
    hit   <= hc_q[38] && hc_q[37:31] == dst[14:8];
    if (ds == D_SLOT) {w, tk, tk_x} <= hc_q[30:0];
    if (hrv) {w, tk} <= {hdw, 1'b0};
    if (txl) {tk, tk_x} <= {1'b1, tx[dss]};
    if (rst) begin
      ds     <= D_IDLE;
      ap     <= '0;
      pres   <= '0;
      po     <= '0;
      swp    <= 1'b0;
      psh    <= 1'b0;
    end else begin
      if (seg) begin
        swp <= 1'b1;
        swa <= '0;
      end else if (swp) begin
        swa <= swa + 8'd1;
        if (swa == 8'hFF) swp <= 1'b0;
      end
      pres  <= pres + (PRIM_LG + 1)'(r_rdy) - (PRIM_LG + 1)'(pop);
      po    <= po + 4'(r_rdy) - 4'(p_rv_v && !hrv);
      if (hrq) hl <= po - 4'(p_rv_v);
      else if (p_rv_v && hl != 0) hl <= hl - 4'd1;
      case (ds)
        D_IDLE: if (rs_v && go && !swp && !seg) ds <= D_LK;
        D_LK:   ds <= D_SLOT;
        D_SLOT:
          if (go) begin
            if (d_bad) ds <= D_PUSH;
            else if (!full_s) ds <= hit ? D_LIM : D_HRQ;
          end
        D_HRQ: if (p_rq_v && p_rq_rdy) ds <= D_HW;
        D_HW:  if (hrv) ds <= D_LIM;
        D_LIM: ds <= D_CHK;
        D_CHK: ds <= w[28:25] == 0 && !tk ? D_PUSH : D_JOB;
        // a prim w/o a coordinate: whether its state makes texture requests, known when the slot is loaded. Then it gets
        // one (tex_addr starts a quad's requests w/ its last coordinate: w/o any the TEV waits forever) . It went to the
        // resolver first
        D_TX: if (txl) ds <= D_TXW;
        D_TXW: ds <= D_JOB;
        D_JOB:
          if (go) begin
            if (c_bad) ds <= D_PUSH;
            else if (j_rdy) begin
              ds  <= psh ? D_IDLE : D_PUSH;
              psh <= 1'b0;
              if (psh) ap <= ap + 7'd1;
            end
          end
        D_PUSH:
          if (qp) begin
            if (d_bad || c_bad) ds <= D_STOP;
            else if (w[28:25] == 0 && !tk) begin
              ds  <= D_TX;
              psh <= 1'b1;
            end else begin
              ap <= ap + 7'd1;
              ds <= D_IDLE;
            end
          end
        default: ;
      endcase
    end
  end

  // ============================================================ the resolver : the refs' state slots , in ref order
  // a ref in it holds a setup slot (but a bad one , the last) : it never fills
  logic        q_v, q_pop;
  logic [7:0]  q_n;
  logic [36:0] qd;
  logic        q_b;       // the ref failed a check
  logic [6:0]  rk;
  typedef enum logic [1:0] {S_REQ, S_PUSH, S_ERR, S_STOP} ss_t;
  ss_t         ss;
  crl_cp_bfifo #(.W(37), .LG(6)) u_rq (.clk, .rst, .clr(1'b0), .push(qp), .d({d_bad || c_bad, dst, d_xy,
    d_k, d_lr, d_lt}), .o_v(q_v), .o_d(qd), .pop(q_pop), .cnt(q_n));
  assign q_b    = qd[36];
  assign sr_v   = go && ss == S_REQ && q_v && !q_b;
  assign sr_st  = {17'd0, qd[35:21]};
  assign iq_v   = go && ss == S_PUSH && !iq_full;
  assign iq_d   = {6'(rk[5:0] & 6'(SETUP_SLOTS - 1)), dss, qd[20:2], qd[1:0], 1'b0};
  assign q_pop  = iq_v;
  assign s_none = q_n == 0 && ss == S_REQ;
  assign sr_go  = s_none;
  always_ff @(posedge clk) begin
    err_v <= 1'b0;
    // the state D_TX waits for is loaded : a flop (a clock more , once a header) ; the slot stays the ref's , it isn't issued yet
    txl <= !rst && ds == D_TX && !txl && s_none && !loading[dss];
    if (rst) begin
      ss <= S_REQ;
      rk <= '0;
    end else
      case (ss)
        S_REQ:
          if (q_v && go && q_b) ss <= S_ERR;
          else if (sr_v && sr_done) begin
            dss <= sr_slot;
            ss  <= S_PUSH;
          end
        S_PUSH:
          if (iq_v) begin
            rk <= rk + 7'd1;
            ss <= S_REQ;
          end
        S_ERR:
          if (go && loading == 0) begin
            err_v <= 1'b1;
            ss    <= S_STOP;
          end
        default: ;
      endcase
  end
  assign err_c = 4'h4;
  assign err_d = {4'd0, d_ref};

  // ============================================================ the setup unit
  logic         v_rq_v, v_rdy, o_v, o_last, su_idle;
  logic [5:0]   o_slot, o_q;
  logic [1:0]   o_we;
  logic [127:0] o_d;
  crl_su u_su (.clk, .rst, .inval(seg), .vbase(prim_base[27:0]), .j_v(go && ds == D_JOB && !c_bad), .j_rdy,
    .j_p({1'b0, rs_q[117:55], 9'd0, rs_q[54:0]}), .j_slot(6'(ap[5:0] & 6'(SETUP_SLOTS - 1))), .j_nc(w[24:23]),
    .j_nt(w[28:25]), .j_tz, .j_qo(w[22]), .j_ox(w[21:11]), .j_oy(w[10:0]), .rq_v(v_rq_v), .rq_rdy(b_rq_v && b_rq_rdy),
    .rq_a(b_rq_a), .rq_n(b_rq_n), .rv_v(dq_v), .rv_rdy(v_rdy), .rv_d(dq_d), .o_v, .o_rdy(1'b1), .o_slot, .o_q, .o_we,
    .o_d, .o_last, .idle(su_idle));
  assign b_rq_v = go && v_rq_v && 9'(b_rq_n) <= dq_free;
  assign dq_pop = dq_v && v_rdy;
  assign idle   = pres == 0 && ds == D_IDLE && su_idle && s_none && !swp;

  // ============================================================ the stores
  logic [1:0]   bw, aw;
  logic [11:0]  wb, pba;
  logic [8:0]   waa, paa;
  logic [127:0] wd;
  always_ff @(posedge clk) begin
    bw  <= o_v && !rst ? o_we : 2'd0;
    aw  <= o_v && !rst && o_q <= 6'd5 ? o_we : 2'd0;
    wb  <= 12'({o_slot, 5'd0}) + 12'({o_slot, 4'd0}) + 12'(o_q);
    waa <= {o_slot, o_q[2:0]};
    wd  <= o_d;
    if (rst) wr_cnt <= '0;
    else if (o_v && o_last) wr_cnt <= wr_cnt + 8'd1;
  end
  assign pba = 12'({pb_slot, 5'd0}) + 12'({pb_slot, 4'd0}) + 12'(pb_q);
  assign paa = {pa_slot, pa_q[2:0]};
  generate
  for (gv_h = 0; gv_h < 2; gv_h++) begin : g_h
    crl_cp_ram #(.W(64), .D(BD), .LAT(2)) u_b (.clk, .we(bw[gv_h]), .wa($clog2(BD)'(wb)), .wd(wd[64*gv_h+:64]), .re(pb_re),
      .ra($clog2(BD)'(pba)), .rd(pb_d[64*gv_h+:64]));
    crl_cp_ram #(.W(64), .D(SETUP_SLOTS * 8), .LAT(2)) u_a (.clk, .we(aw[gv_h]), .wa($clog2(SETUP_SLOTS * 8)'(waa)),
      .wd(wd[64*gv_h+:64]), .re(pa_re), .ra($clog2(SETUP_SLOTS * 8)'(paa)), .rd(pa_d[64*gv_h+:64]));
  end
  endgenerate
`ifndef SYNTHESIS
  logic seen_x;  // a reset was (the registers are random before it)
  initial seen_x = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen_x <= 1'b1;
    else if (seen_x) begin
      if (txl && !(ds == D_TX && s_none && !loading[dss])) $error("crl_cp_rec: a header's answer w/o its state");
      if (hrv && ds == D_TX) $error("crl_cp_rec: a header read while one waits for its state");
    end
`endif
endmodule
