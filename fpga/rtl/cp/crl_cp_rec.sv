// crl_cp_rec: a segment's prims into the setup store (docs/fpga/RTL.md 4.1, 6.12; COMMANDS.md 5.4). A ref's compact prim (a
// beat: the bbox, the state header, 3 vertices) is read ahead (phase 1), then in ref order: a setup slot (ring order; a
// full ring asks the issuer for a setup drain), the state slot (crl_cp_st), the header's draw words once they are in, the
// checks, and the job for the setup unit (crl_su, docs/fpga/SETUP.md), which reads the vertices through its cache (the
// beats through the shared FIFO, dq) and writes the prim's quads (GX_PRIM_W_*) into store B (all 48) and store A (quads 0-5),
// halves of a quad on their own. The issuer has the ref already: it leaves when the prim's last quad is written (wr_cnt).
// Checks (error 0x04, ERR_DATA the ref): the prim not on 4 words or past PRIM_SIZE, the tile outside its bbox tiles,
// ncol > 2, ntex > 8, a vertex past PRIM_SIZE. All before the job: the unit runs only good prims.
module crl_cp_rec #(
  parameter  int SETUP_SLOTS = 64,
  parameter  int PRIM_OUT    = 8,   // phase 1 reads in flight (<= 8)
  parameter  int PR_LAT      = 2,
  localparam int BD          = SETUP_SLOTS * 48
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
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
  output logic [8:0]  sr_k,
  input  logic        sr_done,
  input  logic [1:0]  sr_slot,
  input  logic [28:0] dw [4],   // {ntex , ncol , qo , ofs_x , ofs_y}
  input  logic [3:0]  dw_v,
  input  logic [3:0]  tx,       // the state makes texture requests
  input  logic [3:0]  tx_v,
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
  if (PR_LAT != 2) begin : g_lat
    $error("crl_cp_rec: PR_LAT 2 (the M10K read and an output register)");
  end
  // ============================================================ phase 1 : the prims , read ahead
  logic [27:0] ra;
  logic [3:0]  pres;      // refs taken , not dispatched yet
  logic        pi_v, pi_full, rs_v, rs_full, pop;
  logic [48:0] pi_q;      // ref , k , xy , lr , lt
  logic [117:0] rs_q;     // the prim : vertices 63 , state header 15 , y1 x1 y0 x0 10 each
  assign ra     = prim_base[27:0] + {r_ref[25:0], 2'd0};
  assign p_rq_v = go && r_v && 5'(pres) < 5'(PRIM_OUT);
  assign r_rdy  = p_rq_v && p_rq_rdy;
  assign p_rq_a = {ra[27:4], 4'd0};
  assign p_rq_n = 6'd1;
  crl_fifo #(.W(49), .LG(3)) u_pi (.clk, .rst, .push(r_rdy), .d({r_ref, r_k, r_xy, r_lr, r_lt}), .full(pi_full),
    .pop, .v(pi_v), .q(pi_q));
  crl_fifo #(.W(118), .LG(3)) u_rs (.clk, .rst, .push(p_rv_v), .d({rv_d[126:64], rv_d[54:0]}), .full(rs_full), .pop,
    .v(rs_v), .q(rs_q));
  logic [27:0] d_ref;
  logic [8:0]  d_k;
  logic [9:0]  d_xy;
  logic        d_lr, d_lt;
  assign {d_ref, d_k, d_xy, d_lr, d_lt} = pi_q;

  // ============================================================ dispatch
  // D_IDLE a prim is there , its own checks registered ; D_SLOT a setup slot ; D_ST its state slot ; D_DW the draw words ;
  // D_LIM , D_CHK its vertices' bound ; D_JOB the unit takes it ; D_PUSH to the issuer
  typedef enum logic [2:0] {D_IDLE, D_SLOT, D_ST, D_DW, D_LIM, D_CHK, D_JOB, D_PUSH} ds_t;
  ds_t         ds;
  logic [6:0]  ap;
  logic [1:0]  dss;
  logic        full_s, j_rdy, d_bad, c_bad;
  logic [33:0] rend;
  logic [28:0] w;
  logic [21:0] pz;        // PRIM_SIZE in 8 byte units , at most 2^22 - 1 (a vertex ends before 2^21 + 15)
  logic [22:0] vlim;      // the last place a vertex can start , signed
  logic        j_tz;
  logic [3:0]  np;        // its pairs of words
  assign full_s = 7'(ap - fr_p) >= 7'(SETUP_SLOTS);
  assign rend   = {4'd0, d_ref, 2'd0} + 34'd16;
  assign sd_req = ds == D_SLOT && full_s && !d_bad;
  assign sr_v   = go && ds == D_ST;
  assign sr_st  = {17'd0, rs_q[54:40]};
  assign sr_k   = d_k;
  assign iq_v   = go && ds == D_PUSH && !iq_full;
  assign iq_d   = {6'(ap[5:0] & 6'(SETUP_SLOTS - 1)), dss, d_xy, d_k, d_lr, d_lt, 1'b0};
  assign pop    = iq_v;
  assign np     = 4'd2 + 4'(w[24]) + w[28:25] + (w[22] ? 4'((w[28:25] + 4'd1) >> 1) : 4'd0);
  always_ff @(posedge clk) begin
    pz    <= prim_size[31:25] != 0 ? 22'h3FFFFF : prim_size[24:3];
    d_bad <= d_ref[1:0] != 0 || rend > {2'd0, prim_size} ||
             d_xy[4:0] < rs_q[9:5] || d_xy[4:0] > rs_q[29:25] || d_xy[9:5] < rs_q[19:15] || d_xy[9:5] > rs_q[39:35];
    case (dss)  // not dw[dss] : a multiplier in quartus
      2'd0: w <= dw[0];
      2'd1: w <= dw[1];
      2'd2: w <= dw[2];
      default: w <= dw[3];
    endcase
    vlim  <= {1'b0, pz} - 23'(np);
    c_bad <= w[24:23] == 2'd3 || w[28:25] > 4'd8 || vlim[22] || {1'b0, rs_q[75:55]} > vlim[21:0] ||
             {1'b0, rs_q[96:76]} > vlim[21:0] || {1'b0, rs_q[117:97]} > vlim[21:0];
    j_tz  <= w[28:25] == 0 && tx[dss];
    if (rst) begin
      ds     <= D_IDLE;
      ap     <= '0;
      pres   <= '0;
      err_v  <= 1'b0;
    end else begin
      err_v <= 1'b0;
      pres  <= pres + 4'(r_rdy) - 4'(pop);
      case (ds)
        D_IDLE: if (rs_v && go) ds <= D_SLOT;
        D_SLOT:
          if (go) begin
            if (d_bad) err_v <= 1'b1;
            else if (!full_s) ds <= D_ST;
          end
        D_ST:
          if (sr_done) begin
            dss <= sr_slot;
            ds  <= D_DW;
          end
        D_DW: if (dw_v[dss]) ds <= D_LIM;
        // a prim w/o a coordinate: whether its state makes texture requests, known when the slot is loaded. Then it gets
        // one (tex_addr starts a quad's requests w/ its last coordinate: w/o any the TEV waits forever)
        D_LIM: if (w[28:25] != 0 || tx_v[dss]) ds <= D_CHK;
        D_CHK: ds <= D_JOB;
        D_JOB:
          if (go) begin
            if (c_bad) err_v <= 1'b1;
            else if (j_rdy) ds <= D_PUSH;
          end
        default:
          if (iq_v) begin
            ap <= ap + 7'd1;
            ds <= D_IDLE;
          end
      endcase
    end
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
  assign idle   = pres == 0 && ds == D_IDLE && su_idle;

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
  for (genvar h = 0; h < 2; h++) begin : g_h
    crl_cp_ram #(.W(64), .D(BD), .LAT(2)) u_b (.clk, .we(bw[h]), .wa($clog2(BD)'(wb)), .wd(wd[64*h+:64]), .re(pb_re),
      .ra($clog2(BD)'(pba)), .rd(pb_d[64*h+:64]));
    crl_cp_ram #(.W(64), .D(SETUP_SLOTS * 8), .LAT(2)) u_a (.clk, .we(aw[h]), .wa($clog2(SETUP_SLOTS * 8)'(waa)),
      .wd(wd[64*h+:64]), .re(pa_re), .ra($clog2(SETUP_SLOTS * 8)'(paa)), .rd(pa_d[64*h+:64]));
  end
endmodule
