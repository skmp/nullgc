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
//
// STRIPS (0: off, the above). 1: a ref is a record's place (bits 8-27, 16 byte units from PRIM_BASE) and a bit for each of its 8
// triangles that is in this tile and drawn (bits 0-7, not 0; a prim is a record of one). A strip record (bit 63) of 16 bytes: bits
// 0-7 the triangles whose first two vertices are the other way around, 40-54 the state header, 64-84 v0 (v1 is behind it), 85-105 v2 (the
// rest behind it): triangle k is places k , k + 1 , k + 2 of these 10. 2: a list record (bit 62, and bit 28 of its refs) of 32 bytes too:
// bits 0-20 the first vertex, 40-54 the state header, then 3 bytes a triangle, vertices from the first one on. Neither has a box:
// crl_su_geo makes it from the positions and the scissor, which is in the state header's free bits: x0 word 6 bits 9-18, y0 19-28, y1
// 29-31 , 6-7 and word 5 bits 27-31, x1 word 7 bits 11-15 , 27-31 (inclusive, efb pixels). A ref's bits go one after the other
// through the dispatch, lowest first; its fifo entry leaves w/ the last one. The places: 3 indices in 3 clocks, times the vertex's
// size, plus their base. Checks: no triangle, a kind the ref doesn't say, bits a prim doesn't have (all 0x04); the box is empty or
// not in the tile: 0x09, ERR_DATA the state header's offset << 10 | ty << 5 | tx (nothing of that prim is drawn, the refs behind it may be read).
module crl_cp_rec #(
  parameter  int SETUP_SLOTS = 64,
  parameter  int PRIM_LG     = 8,   // prims read ahead , 2^n (an M10K's depth)
  parameter  int PRIM_OUT    = 8,   // phase 1 reads in flight (<= 8 : a header's read queues behind them)
  parameter  int PR_LAT      = 2,
  parameter  int STRIPS      = 0,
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
  input  logic [28:0] r_ref,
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
  localparam bit SN = STRIPS != 0, LN = STRIPS == 2;
  localparam int PW = LN ? 50 : 49, SW = LN ? 128 : SN ? 120 : 118;
  // ============================================================ phase 1 : the prims , read ahead
  logic [27:0] ra;        // the head ref's prim , registered : ra_v once it is the head's (a clock after the head moves ; a
  logic        ra_v;      // client's turn at crl_cp_mm comes every 6)
  logic [PRIM_LG:0] pres; // refs taken , not dispatched yet
  logic        pi_v, rs_v, pop;
  logic [PW-1:0] pi_q;    // ref , k , xy , lr , lt
  logic        rl;        // ra's is a list record : 2 beats
  logic        rpop;      // a beat of the records is done with
  logic [127:0] rb;       // the head beat (STRIPS)
  logic [117:0] rs_q;     // the prim : vertices 63 , state header 15 , y1 x1 y0 x0 10 each
  always_ff @(posedge clk) begin
    ra   <= prim_base[27:0] + (SN ? {4'd0, r_ref[27:8], 4'd0} : {r_ref[25:0], 2'd0});
    rl   <= LN && r_ref[28];
    ra_v <= !rst && r_v && !r_rdy;
  end
  logic        hrq, hw, hrv;      // a header asked for , waited for , its beat
  logic [3:0]  po, hl;            // prim beats on their way , those ahead of the header's
  logic [27:0] hra;
  assign p_rq_v = go && (hrq || ra_v && !pres[PRIM_LG] && !(LN && &pres[PRIM_LG-1:1]) && 5'(po) < 5'(PRIM_OUT - int'(LN)));
  assign r_rdy  = !hrq && p_rq_v && p_rq_rdy;
  assign p_rq_a = hrq ? hra : {ra[27:4], 4'd0};
  assign hrv    = p_rv_v && hw && hl == 0;
  assign p_rq_n = LN && rl && !hrq ? 6'd2 : 6'd1;
  logic [PRIM_LG+1:0] pi_n, rs_n;
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && ra_v && (!r_v || ra != prim_base[27:0] + (SN ? {4'd0, r_ref[27:8], 4'd0} : {r_ref[25:0], 2'd0})))
      $error("crl_cp_rec: ra isn't the head ref's");
`endif
  crl_cp_bfifo #(.W(PW), .LG(PRIM_LG)) u_pi (.clk, .rst, .clr(1'b0), .push(r_rdy), .d({r_ref[PW-22:0], r_k, r_xy, r_lr, r_lt}),
    .o_v(pi_v), .o_d(pi_q), .pop, .cnt(pi_n));
  logic [SW-1:0] rs_i, rs_o;
  crl_cp_bfifo #(.W(SW), .LG(PRIM_LG)) u_rs (.clk, .rst, .clr(1'b0), .push(p_rv_v && !hrv), .d(rs_i),
    .o_v(rs_v), .o_d(rs_o), .pop(rpop), .cnt(rs_n));
  generate
  if (LN) begin : g_rs
    assign rs_i = rv_d;
    assign rb   = rs_o;
    assign rs_q = {rb[126:64], rb[54:0]};
  end else if (SN) begin : g_rs
    assign rs_i = {rv_d[126:62], rv_d[54:0]};
    assign rb   = {1'b0, rs_o[119:55], 7'd0, rs_o[54:0]};
    assign rs_q = {rb[126:64], rb[54:0]};
  end else begin : g_rs
    assign rs_i = {rv_d[126:64], rv_d[54:0]};
    assign rb   = '0;
    assign rs_q = rs_o;
  end
  endgenerate
  wire _unused_n = &{1'b0, pi_n, rs_n, pi_v};
  logic [PW-22:0] d_ref;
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
  assign hdw  = {rv_d[67:64], rv_d[69:68], rv_d[72], rv_d[106:96], rv_d[122:112]};
  assign hc_we = swp || hrv || txl;
  // (the word's select by the state alone : txl is in the write enable)
  assign hc_d = swp ? '0 : {1'b1, dst[14:8], ds == D_TX ? w : hdw, ds == D_TX, tx[dss]};
  crl_cp_ram #(.W(39), .D(256), .LAT(1)) u_hc (.clk, .we(hc_we), .wa(swp ? swa : dst[7:0]), .wd(hc_d), .re(1'b1), .ra(rs_q[47:40]), .rd(hc_q));

  // ============================================================ dispatch
  // D_IDLE a prim is there ; D_LK its header looked up ; D_SLOT a setup slot ; D_HRQ , D_HW its header read ; D_LIM , D_CHK
  // its vertices' bound ; D_TX (no coordinate) its state resolved ; D_JOB the unit takes it ; D_PUSH to the resolver ; D_PL (STRIPS)
  // the vertices' places
  typedef enum logic [3:0] {D_IDLE, D_LK, D_SLOT, D_HRQ, D_HW, D_LIM, D_CHK, D_TX, D_TXW, D_JOB, D_PUSH, D_STOP, D_PL} ds_t;
  ds_t         ds;
  logic [6:0]  ap;
  logic        full_s, j_rdy, d_bad, c_bad, hit, psh, s_none;
  logic [33:0] rend;
  logic [21:0] pz;        // PRIM_SIZE in 8 byte units , at most 2^22 - 1 (a vertex ends before 2^21 + 15)
  logic [22:0] vlim;      // the last place a vertex can start , signed
  logic        j_tz;
  logic [3:0]  np;        // its pairs of words
  assign full_s = 7'(ap - fr_p) >= 7'(SETUP_SLOTS);
  assign rend   = {4'd0, d_ref[27:0], 2'd0} + 34'd16;
  assign sd_req = ds == D_SLOT && full_s && !d_bad;
  assign hrq    = ds == D_HRQ;
  assign hw     = ds == D_HW;
  assign np     = 4'd2 + 4'(w[24]) + w[28:25] + (w[22] ? 4'((w[28:25] + 4'd1) >> 1) : 4'd0);
  logic         qp;
  assign qp     = go && ds == D_PUSH;
  logic         tdn;      // the triangle is dispatched
  assign tdn    = qp && !(d_bad || c_bad || w[28:25] == 0 && !tk) || go && ds == D_JOB && j_rdy && psh;
  always_ff @(posedge clk) begin
    pz    <= prim_size[31:25] != 0 ? 22'h3FFFFF : prim_size[24:3];
    hra   <= {state_base[27:5] + 23'(dst), 5'd16};
    if (!SN) d_bad <= d_ref[1:0] != 0 || rend > {2'd0, prim_size} || xmis;
    else if (ds == D_LK) d_bad <= s_bad;
    vlim  <= {1'b0, pz} - 23'(np);
    c_bad <= w[24:23] == 2'd3 || w[28:25] > 4'd8 || vlim[22] || {1'b0, vtx[20:0]} > vlim[21:0] ||
             {1'b0, vtx[41:21]} > vlim[21:0] || {1'b0, vtx[62:42]} > vlim[21:0] || vo;
    j_tz  <= w[28:25] == 0 && tk_x;
    hit   <= hc_q[38] && hc_q[37:31] == rs_q[54:48];
    if (ds == D_SLOT && (!SN || fst)) {w, tk, tk_x} <= hc_q[30:0];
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
      pres  <= pres + (LN ? (PRIM_LG + 1)'({r_rdy && rl, r_rdy && !rl}) : (PRIM_LG + 1)'(r_rdy)) - (PRIM_LG + 1)'(rpop);
      po    <= po + (LN ? 4'({r_rdy && rl, r_rdy && !rl}) : 4'(r_rdy)) - 4'(p_rv_v && !hrv);
      if (hrq) hl <= po - 4'(p_rv_v);
      else if (p_rv_v && hl != 0) hl <= hl - 4'd1;
      case (ds)
        D_IDLE: if (rs_v && go && !swp && !seg && !xp) ds <= D_LK;
        D_LK:   ds <= D_SLOT;
        D_SLOT:
          if (go) begin
            if (d_bad) ds <= D_PUSH;
            else if (!full_s) ds <= hit || SN && !fst ? D_LIM : D_HRQ;
          end
        D_HRQ: if (p_rq_v && p_rq_rdy) ds <= D_HW;
        D_HW:  if (hrv) ds <= D_LIM;
        D_LIM: ds <= isn ? D_PL : D_CHK;
        D_PL:  if (pl_e) ds <= D_CHK;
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
              ds  <= !psh ? D_PUSH : tl ? D_IDLE : D_SLOT;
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
              ds <= tl ? D_IDLE : D_SLOT;
            end
          end
        default: ;
      endcase
    end
  end

  // ============================================================ a ref's triangles (STRIPS)
  logic         xmis;     // the tile is outside the prim's box
  logic [62:0]  vtx;      // the triangle's vertices
  logic         vo;       // one is past 16 MB
  logic         s_bad, isn, pl_e, tl, fst, xp;
  logic [39:0]  jbx;      // the job's box (a strip's , a list's : the scissor)
  logic         b_err;
  logic [24:0]  b_errd;
  assign xmis = d_xy[4:0] < rs_q[9:5] || d_xy[4:0] > rs_q[29:25] || d_xy[9:5] < rs_q[19:15] || d_xy[9:5] > rs_q[39:35];
  generate
  if (SN) begin : g_sn
    logic [1:0]  ty;      // the record's kind : bit 1 strip , 0 list
    logic [7:0]  m;       // triangles left
    logic [2:0]  k, kn;   // the lowest
    logic        fl, lst; // it is flipped ; the ref says a list record
    logic [20:0] sz;      // PRIM_SIZE in records , at most 2^20 ; less a list record's second one
    logic [20:0] szl;
    logic [1:0]  j;       // the vertex
    logic        jn, v1, v2, e1, e2, lo, sec, wt;
    logic [3:0]  q;
    logic [4:0]  bi;
    logic [7:0]  ix, by;
    logic [3:0]  npq;
    logic [11:0] pr;
    logic [20:0] bs;
    logic [21:0] sm;
    assign sm = 22'(bs) + 22'(pr);
    assign isn = ty != 0;
    assign lst = LN && d_ref[PW-22];
    assign s_bad = d_ref[7:0] == 0 || {1'b0, d_ref[27:8]} >= szl || rb[62] != lst || rb[63] && rb[62] ||
                   rb[63:62] == 0 && (d_ref[7:1] != 0 || xmis);
    always_comb begin
      kn = '0;
      for (int i = 7; i >= 0; i--) if (m[i]) kn = 3'(i);
    end
    // a step : the index of vertex j . a strip's : k , k + 1 (or the other way) , k + 2 ; its first two are from v0 on , the
    // others from v2 . a list's : a byte , of the record's first beat (8 of them) or its second
    assign q  = 4'(k) + (j == 2'd2 ? 4'd2 : {3'd0, j[0] ^ fl});
    assign bi = 5'({k, 1'b0}) + 5'(k) + 5'(j);
    assign wt = LN && ty[0] && (bi >= 5'd8 && !sec || !rs_v);  // for the second beat
    assign jn = (ds == D_LIM && isn || ds == D_PL) && j != 2'd3 && !wt;
    always_ff @(posedge clk) begin
      sz  <= prim_size[31:24] != 0 ? 21'h100000 : {1'b0, prim_size[23:4]};
      szl <= sz - 21'(lst);
      k   <= kn;
      fl  <= rb[{4'd0, k}];
      npq <= np;
      if (ds == D_IDLE) begin
        ty <= rb[63:62];
        m  <= d_ref[7:0];
      end
      if (ds == D_CHK) begin
        m  <= m & (m - 8'd1);
        tl <= (m & (m - 8'd1)) == 0;
      end
      if (ds == D_SLOT) j <= '0;
      else if (jn) j <= j + 2'd1;
      v1 <= jn;
      e1 <= j == 2'd2;
      v2 <= v1;
      e2 <= e1;
      ix <= LN && ty[0] ? by : {4'd0, q < 4'd2 ? q : q - 4'd2};
      lo <= q < 4'd2;
      pr <= 12'(ix * npq);
      if (ds == D_LIM && !isn) vtx <= rs_q[117:55];
      else if (v2) vtx <= {sm[20:0], vtx[62:21]};
      if (ds == D_SLOT) vo <= 1'b0;
      else if (v2 && sm[21]) vo <= 1'b1;
      if (rst || ds == D_IDLE) fst <= 1'b1;
      else if (ds == D_CHK) fst <= 1'b0;
    end
    assign pl_e = v2 && e2;
    if (LN) begin : g_ln
      logic [14:0] st;
      logic        nx;    // the second beat's turn
      assign by   = rb[{bi[3] ^ 1'b1, bi[2:0], 3'd0}+:8];
      assign nx   = (ds == D_LIM || ds == D_PL) && ty[0] && j != 2'd3 && bi >= 5'd8 && !sec;
      assign rpop = nx || pop || ds == D_IDLE && xp && rs_v;
      assign dst  = st;
      always_ff @(posedge clk) begin
        if (ds == D_IDLE) st <= rs_q[54:40];
        // (a list's base stays : its beat goes)
        if (ds == D_LK) bs <= rb[20:0];
        else if (!ty[0]) bs <= lo ? rb[84:64] : rb[105:85];
        if (rst || pop) sec <= 1'b0;
        else if (nx) sec <= 1'b1;
        if (rst) xp <= 1'b0;
        else if (pop) xp <= ty[0] && !sec;
        else if (rs_v) xp <= 1'b0;
      end
    end else begin : g_ln
      assign by   = '0;
      assign sec  = 1'b0;
      assign rpop = pop;
      assign xp   = 1'b0;
      assign dst  = rs_q[54:40];
      always_ff @(posedge clk) bs <= lo ? rb[84:64] : rb[105:85];
    end
    // the scissors , beside the header cache (its bit says which are there)
    logic [39:0] sc;
    crl_cp_ram #(.W(40), .D(256), .LAT(2)) u_hs (.clk, .we(hrv), .wa(dst[7:0]), .wd({rv_d[63:59], rv_d[71:70], rv_d[95:93],
      rv_d[127:123], rv_d[111:107], rv_d[92:83], rv_d[82:73]}), .re(!sec), .ra(rs_q[47:40]), .rd(sc));
    assign jbx = isn ? sc : rs_q[39:0];
  end else begin : g_sn
    assign isn   = 1'b0;
    assign pl_e  = 1'b0;
    assign tl    = 1'b1;
    assign fst   = 1'b1;
    assign vo    = 1'b0;
    assign xp    = 1'b0;
    assign s_bad = 1'b0;
    assign rpop  = pop;
    assign dst   = rs_q[54:40];
    assign vtx   = rs_q[117:55];
    assign jbx   = rs_q[39:0];
  end
  endgenerate
  assign pop = tdn && tl;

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
    d_k, d_lr && tl, d_lt}), .o_v(q_v), .o_d(qd), .pop(q_pop), .cnt(q_n));
  assign q_b    = qd[36];
  assign sr_v   = go && ss == S_REQ && q_v && !q_b;
  assign sr_st  = {17'd0, qd[35:21]};
  assign iq_v   = go && ss == S_PUSH && !iq_full;
  assign iq_d   = {6'(rk[5:0] & 6'(SETUP_SLOTS - 1)), dss, qd[20:2], qd[1:0], 1'b0};
  assign q_pop  = iq_v;
  assign s_none = q_n == 0 && ss == S_REQ;
  assign sr_go  = s_none;
  logic be, be_r;         // a box missed its tile , since the reset (no prim counts as written after it)
  assign be = SN && b_err;
  always_ff @(posedge clk) begin
    err_v <= be;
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
  generate
  if (SN) begin : g_err
    always_ff @(posedge clk) be_r <= !rst && (be_r || be);
    assign err_c = be_r ? 4'h9 : 4'h4;
    assign err_d = be_r ? 32'(b_errd) : 32'(d_ref);
  end else begin : g_err
    assign be_r  = 1'b0;
    assign err_c = 4'h4;
    assign err_d = {4'd0, d_ref[27:0]};
  end
  endgenerate

  // ============================================================ the setup unit
  logic         v_rq_v, v_rdy, o_v, o_last, su_idle;
  logic [5:0]   o_slot, o_q;
  logic [1:0]   o_we;
  logic [127:0] o_d;
  crl_su #(.STRIPS(STRIPS)) u_su (.clk, .rst, .inval(seg), .vbase(prim_base[27:0]), .j_v(go && ds == D_JOB && !c_bad), .j_rdy,
    .j_p({1'b0, vtx, 9'd0, dst, jbx}), .j_new(isn), .j_xy(d_xy), .b_err, .b_errd, .j_slot(6'(ap[5:0] & 6'(SETUP_SLOTS - 1))), .j_nc(w[24:23]),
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
    else if (o_v && o_last && !be_r) wr_cnt <= wr_cnt + 8'd1;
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
