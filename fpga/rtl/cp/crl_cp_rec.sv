// crl_cp_rec: prim records into the setup store (docs/fpga/RTL.md 4.1, 6.12; COMMANDS.md 5.4). A ref's record
// (packed: 21 fixed words, then 12 ncol + 18 ntex, from any word) is read twice: first the two beats that hold its
// words 11-14 (phase 1: flags -> ncol , ntex and the size, in two registered stages; word 13 the state header),
// then, in ref order, the whole
// record (2 .. 48 beats) once a setup slot is free (slots in ring order; a full ring asks the issuer for a setup
// drain) and the beats have room in the shared beat FIFO (dq). The unpacker turns the record's beats, a beat a
// clock, into gx_prim quads (GX_PRIM_W_*): bbox halves to words 0-3, 2-10 to 4-12, 11 to bias 13 and flags 15, 13 to
// st 14, z and colours + 1, tk[0] / tk[1] (12, 14) to 46 / 47, texcoords to 48 + ...; a quad a clock written whole
// into store B (all 48 quads, 39 M10K) and quads 0-5 into store A (7 M10K), for isp_raster and tsp_att.
// Checks (error 0x04, ERR_DATA the ref): the record past PRIM_SIZE, ncol > 2, ntex > 8 (raised in ref order by the
// dispatcher), the tile outside the prim's bbox tiles (the unpacker; the record is then not counted written).
// After polly2-rtl polly2-core/rtl/spanner/record_fetcher.sv (exact bursts, decoded as the beats stream in).
module crl_cp_rec #(
  parameter  int SETUP_SLOTS = 64,
  parameter  int PRIM_OUT    = 8,   // phase 1 reads in flight (<= 8)
  parameter  int PR_LAT      = 2,
  localparam int BD          = SETUP_SLOTS * 48
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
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
  // memory : phase 1 (client 2) , the record (client 3 , into dq)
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
  input  logic        dq_v,     // dq's head is a record beat
  input  logic [127:0] dq_d,
  output logic        dq_pop,
  // setup slots
  input  logic [6:0]  fr_p,     // slots freed (ring order , mod 128) , from the issuer
  output logic        sd_req,   // a fill waits for a busy slot
  // state slot of each ref
  output logic        sr_v,
  output logic [31:0] sr_st,
  output logic [8:0]  sr_k,
  input  logic        sr_done,
  input  logic [1:0]  sr_slot,
  // to the issuer
  output logic        iq_v,
  input  logic        iq_full,
  output logic [29:0] iq_d,     // {pslot 6 , sslot 2 , xy 10 , k 9 , lr , lt , 1'b0}
  output logic [7:0]  wr_cnt,   // records written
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
  // ============================================================ phase 1
  logic [27:0] ra;
  logic [3:0]  pres;      // refs in phase 1 and its results
  logic        pi_v;
  logic [48:0] pi_q;      // ref , k , xy , lr , lt
  logic        pb1;       // beat 1 of the pair next
  logic [127:0] pw0;
  assign ra     = prim_base[27:0] + {r_ref[25:0], 2'd0};
  assign p_rq_v = go && r_v && 5'(pres) < 5'(PRIM_OUT);
  assign r_rdy  = p_rq_v && p_rq_rdy;
  assign p_rq_a = {ra[27:4] + 24'(r_ref[1:0] != 0 ? 3 : 2), 4'd0};
  assign p_rq_n = 6'd2;
  logic pi_full, rs_full;
  crl_fifo #(.W(49), .LG(3)) u_pi (.clk, .rst, .push(r_rdy), .d({r_ref, r_k, r_xy, r_lr, r_lt}), .full(pi_full),
    .pop(p_rv_v && pb1), .v(pi_v), .q(pi_q));

  // the pair : words 8-15 (o 0) or 12-19 ; p11 at o + 11 - base , p13 at o + 13 - base
  logic [255:0] pw;
  logic [1:0]   po;
  logic [2:0]   i11, i13;
  logic [31:0]  p11;
  logic [1:0]   nc;
  logic [3:0]   nt;
  logic [8:0]   nw;       // record words 21 + 12 ncol + 18 ntex
  logic [33:0]  rend;
  logic         perr;
  logic [5:0]   nbeat;
  assign pw   = {rv_d, pw0};
  assign po   = pi_q[22:21];
  assign i11  = po == 0 ? 3'd3 : 3'(po) - 3'd1;
  assign i13  = po == 0 ? 3'd5 : 3'(po) + 3'd1;
  // two stages : the words (1) , the record's size (2) , then its bounds into u_rs
  logic        e1_v, e2_v;
  logic [48:0] e1_pi, e2_pi;
  logic [31:0] e1_p13, e2_p13;
  logic [1:0]  e2_nc;
  logic [3:0]  e2_nt;
  logic [8:0]  e2_nw;
  always_ff @(posedge clk) begin
    e1_v   <= !rst && p_rv_v && pb1;
    e1_pi  <= pi_q;
    p11    <= pw[32*i11+:32];
    e1_p13 <= pw[32*i13+:32];
    e2_v   <= !rst && e1_v;
    e2_pi  <= e1_pi;
    e2_p13 <= e1_p13;
    e2_nc  <= nc;
    e2_nt  <= nt;
    e2_nw  <= nw;
    nbeat  <= 6'((9'(e1_pi[22:21]) + nw - 9'd1) >> 2) + 6'd1;
  end
  assign nc   = p11[5:4];
  assign nt   = p11[3:0];
  assign nw   = 9'd21 + 9'({nc, 3'd0} + {nc, 2'd0}) + 9'({nt, 4'd0} + {nt, 1'b0});
  assign rend = {4'd0, e2_pi[48:21], 2'd0} + {23'd0, e2_nw, 2'd0};
  assign perr = e2_nc > 2'd2 || e2_nt > 4'd8 || rend > {2'd0, prim_size};

  logic        rs_v, rs_pop;
  logic [98:0] rs_q;      // ref 28 , k 9 , xy 10 , lr , lt , nc 2 , nt 4 , st 32 , nb 6 , err , 5'b0
  crl_fifo #(.W(99), .LG(3)) u_rs (.clk, .rst, .push(e2_v), .d({e2_pi, e2_nc, e2_nt, e2_p13, nbeat, perr, 5'd0}),
    .full(rs_full), .pop(rs_pop), .v(rs_v), .q(rs_q));
  logic [27:0] d_ref;
  logic [8:0]  d_k;
  logic [9:0]  d_xy;
  logic        d_lr, d_lt, d_err;
  logic [1:0]  d_nc;
  logic [3:0]  d_nt;
  logic [31:0] d_st;
  logic [5:0]  d_nb;
  assign {d_ref, d_k, d_xy, d_lr, d_lt, d_nc, d_nt, d_st, d_nb, d_err} = rs_q[98:5];

  // ============================================================ dispatch : slot , record read , state , issue
  typedef enum logic [1:0] {D_SLOT, D_RD, D_ST, D_PUSH} ds_t;
  ds_t        ds;
  logic [6:0] ap;
  logic [1:0] dss;
  logic [27:0] da;
  logic       full_s;
  logic       ud_full;
  assign full_s = 7'(ap - fr_p) >= 7'(SETUP_SLOTS);
  assign sd_req = rs_v && ds == D_SLOT && full_s && !d_err;
  assign da     = prim_base[27:0] + {d_ref[25:0], 2'd0};
  assign b_rq_v = go && rs_v && ds == D_RD && 9'(d_nb) <= dq_free && !ud_full;
  assign b_rq_a = {da[27:4], 4'd0};
  assign b_rq_n = d_nb;
  assign sr_v   = go && rs_v && ds == D_ST;
  assign sr_st  = d_st;
  assign sr_k   = d_k;
  assign iq_v   = go && rs_v && ds == D_PUSH && !iq_full;
  assign iq_d   = {6'(ap[5:0] & 6'(SETUP_SLOTS - 1)), dss, d_xy, d_k, d_lr, d_lt, 1'b0};
  assign rs_pop = iq_v;

  // the unpacker's records : slot , o , ncol , ntex , beats , tile , ref
  logic        ud_v, ud_pop;
  logic [63:0] ud_q;
  crl_fifo #(.W(64), .LG(3)) u_ud (.clk, .rst, .push(b_rq_v && b_rq_rdy), .d({6'(ap[5:0] & 6'(SETUP_SLOTS - 1)),
    d_ref[1:0], d_nc, d_nt, d_nb, d_xy, 6'd0, d_ref}), .full(ud_full), .pop(ud_pop), .v(ud_v), .q(ud_q));

  // ============================================================ the unpacker
  logic        ua;          // a record loaded
  logic [5:0]  us;
  logic [1:0]  uo, unc;
  logic [3:0]  unt;
  logic [5:0]  unb;
  logic [9:0]  ut;
  logic [27:0] uref;
  logic [5:0]  q, qn, qnn, hq, hn, cn;
  logic [5:0]  uce, ute;   // the record's last colour quad , last texcoord quad
  logic [1:0]  rq, rn;
  logic [127:0] w0, w1;
  logic [31:0] tk0, tk1;
  // gx quad q : its first word's stream index s0 = o + 4 q + d (d 0 , -2 , -1 , 12 ncol - 27 by region) , the beat of
  // its last word (s0 + 3) >> 2 ; quad 11 w/o colour 1 takes no beat (tk only)
  localparam logic [5:0] QD = 6'd63;
  function automatic logic [7:0] s0f(input logic [5:0] x, input logic [1:0] o, input logic [1:0] c);
    logic [7:0] b;
    b = {x, 2'd0} + 8'(o);
    if (x == 0) s0f = b;
    else if (x <= 6'd3) s0f = b - 8'd2;
    else if (x <= 6'd11) s0f = b - 8'd1;
    else s0f = b + 8'({c, 3'd0}) + 8'({c, 2'd0}) - 8'd27;
  endfunction
  function automatic logic [5:0] hif(input logic [5:0] x, input logic [1:0] o, input logic [1:0] c);
    logic [7:0] s;
    s   = s0f(x, o, c) + 8'd3;
    hif = x == 6'd11 && c != 2'd2 ? 6'd0 : x == QD ? 6'd0 : s[7:2];
  endfunction
  function automatic logic [5:0] cef(input logic [1:0] c);
    cef = c == 0 ? 6'd5 : c == 1 ? 6'd8 : 6'd10;
  endfunction
  function automatic logic [5:0] tef(input logic [3:0] t);
    tef = 6'd11 + 6'((8'({t, 4'd0}) + 8'({t, 1'b0}) + 8'd3) >> 2);
  endfunction
  function automatic logic [5:0] nxf(input logic [5:0] x, input logic [5:0] ce, input logic [5:0] te,
                                     input logic [3:0] t);
    if (x == QD) nxf = QD;
    else if (x == ce) nxf = 6'd11;
    else if (x == 6'd11) nxf = t != 0 ? 6'd12 : QD;
    else if (x == te) nxf = QD;
    else nxf = x + 6'd1;
  endfunction
  function automatic logic [1:0] rf(input logic [5:0] x, input logic [1:0] o);
    rf = x == 0 ? o : x <= 6'd3 ? o + 2'd2 : x <= 6'd11 ? o + 2'd3 : o + 2'd1;
  endfunction

  // a beat shifted in while quad q waits for its last beat (hq) , or , as q leaves , for q + 1's (hn) ; the compares
  // flops (f_hq cn <= hq , f_hn cn <= hn , f_shr cn < unb , qv q != QD , qnv qn != QD) , their next values from
  // compares of flops (hnn : hn's next , hif(qnn))
  logic rdy, adv, sh, shr, last, c_hq;
  logic f_hq, f_hn, f_shr, qv, qnv;
  logic [5:0] hnn, qn3;  // qn3 : nxf(qnn)
  assign c_hq = f_hq;
  assign rdy  = ua && qv && !c_hq;
  assign adv  = rdy;
  assign last = adv && !qnv;
  assign shr  = f_shr;
  assign sh   = ua && (!shr || dq_v) && (c_hq || (qv && qnv && f_hn));
  assign dq_pop = sh && shr;
  assign ud_pop = !ua && ud_v && go;

  // the quad : lane k from stream word s0 + k , in w0 (beat hq - 1) or w1 (beat hq) by the rotation r
  logic [3:0][31:0] rw, qd;
  always_comb begin
    for (int k = 0; k < 4; k++) begin
      if (rq == 0) rw[k] = w1[32*k+:32];
      else if (k + int'(rq) < 4) rw[k] = w0[32*(k+int'(rq))+:32];
      else rw[k] = w1[32*(k+int'(rq)-4)+:32];
    end
    qd = rw;
    if (q == 0) qd = {{16'd0, rw[1][31:16]}, {16'd0, rw[1][15:0]}, {16'd0, rw[0][31:16]}, {16'd0, rw[0][15:0]}};
    else if (q == 6'd3) qd = {{8'd0, rw[1][23:0]}, rw[3], {29'd0, rw[1][26:24]}, rw[0]};
    else if (q == 6'd11) qd = {tk1, tk0, rw[1], rw[0]};
  end
  // the bbox's tiles : (x0 , y0) , (x1 , y1) halves of words 0 , 1 : quad 0 as written (wd , a clock after)
  logic bbad, w0q;
  assign bbad = 11'(ut[4:0]) < wd[15:5] || 11'(ut[4:0]) > wd[79:69] || 11'(ut[9:5]) < wd[47:37] ||
                11'(ut[9:5]) > wd[111:101];

  logic        ww, wa_v;
  logic [11:0] wb;
  logic [8:0]  waa;
  logic [127:0] wd;
  logic        ubad;
  // stream word o + 12 / o + 14 (tk) in the beat shifted in
  logic [5:0]  b12, b14;
  assign b12 = 6'((6'(uo) + 6'd12) >> 2);
  assign b14 = 6'((6'(uo) + 6'd14) >> 2);
  logic [1:0]  l12, l14;
  assign l12 = uo;
  assign l14 = uo + 2'd2;

  always_ff @(posedge clk) begin
    ww   <= adv;
    w0q  <= adv && q == 0;
    wa_v <= adv && q <= 6'd5;
    wb   <= 12'({us, 5'd0}) + 12'({us, 4'd0}) + 12'(q);
    waa  <= {us, q[2:0]};
    wd   <= qd;
    if (ud_pop) begin
      {us, uo, unc, unt, unb, ut} <= ud_q[63:34];
      uref <= ud_q[27:0];
      q    <= '0;
      hq   <= hif(6'd0, ud_q[57:56], ud_q[55:54]);
      qn   <= 6'd1;
      qnn  <= 6'd2;           // nxf(1) : ce >= 5 , te >= 11
      hn   <= hif(6'd1, ud_q[57:56], ud_q[55:54]);
      hnn  <= hif(6'd2, ud_q[57:56], ud_q[55:54]);
      qn3  <= 6'd3;           // nxf(2)
      f_hq <= 1'b1;
      f_hn <= 1'b1;
      f_shr <= ud_q[49:44] != 0;
      qv   <= 1'b1;
      qnv  <= 1'b1;
      rq   <= rf(6'd0, ud_q[57:56]);
      rn   <= rf(6'd1, ud_q[57:56]);
      uce  <= cef(ud_q[55:54]);
      ute  <= tef(ud_q[53:50]);
      cn   <= '0;
    end else begin
      f_hq  <= adv ? (sh ? cn < hn : f_hn) : (sh ? cn < hq : f_hq);
      f_hn  <= adv ? (sh ? cn < hnn : cn <= hnn) : (sh ? cn < hn : f_hn);
      f_shr <= sh ? cn + 6'd1 < unb : f_shr;
      if (adv) begin
        q   <= qn;
        hq  <= hn;
        rq  <= rn;
        qn  <= qnn;
        qv  <= qnv;
        qnv <= qnn != QD;
        qnn <= qn3;
        qn3 <= nxf(qn3, uce, ute, unt);
        hn  <= hnn;
        hnn <= hif(qn3, uo, unc);
        rn  <= rf(qnn, uo);
      end
      if (sh) begin
        w0 <= w1;
        w1 <= dq_d;
        cn <= cn + 6'd1;
        if (cn == b12) tk0 <= dq_d[32*l12+:32];
        if (cn == b14) tk1 <= dq_d[32*l14+:32];
      end
    end
    if (rst) begin
      ds     <= D_SLOT;
      ap     <= '0;
      pres   <= '0;
      pb1    <= 1'b0;
      ua     <= 1'b0;
      ww     <= 1'b0;
      wa_v   <= 1'b0;
      wr_cnt <= '0;
      err_v  <= 1'b0;
      ubad   <= 1'b0;
    end else begin
      err_v <= 1'b0;
      if (p_rv_v) begin
        pb1 <= !pb1;
        if (!pb1) pw0 <= rv_d;
      end
      pres <= pres + 4'(r_rdy) - 4'(rs_pop);
      case (ds)
        D_SLOT:
          if (rs_v && go) begin
            if (d_err) begin
              err_v <= 1'b1;
              err_c <= 4'h4;
              err_d <= {4'd0, d_ref};
            end else if (!full_s) ds <= D_RD;
          end
        D_RD: if (b_rq_v && b_rq_rdy) ds <= D_ST;
        D_ST:
          if (sr_done) begin
            dss <= sr_slot;
            ds  <= D_PUSH;
          end
        D_PUSH:
          if (iq_v) begin
            ap <= ap + 7'd1;
            ds <= D_SLOT;
          end
        default: ds <= D_SLOT;
      endcase
      if (ud_pop) begin
        ua   <= 1'b1;
        ubad <= 1'b0;
      end
      // (the record's last quad comes 6 or more after quad 0 : ubad is set by then)
      if (w0q && bbad) begin
        ubad  <= 1'b1;
        err_v <= 1'b1;
        err_c <= 4'h4;
        err_d <= {4'd0, uref};
      end
      if (last) begin
        ua <= 1'b0;
        if (!ubad) wr_cnt <= wr_cnt + 8'd1;
      end
    end
  end
  assign idle = !ua && !ud_v && !rs_v && pres == 0 && ds == D_SLOT;

  // the stores
  logic [11:0] pba;
  logic [8:0]  paa;
  assign pba = 12'({pb_slot, 5'd0}) + 12'({pb_slot, 4'd0}) + 12'(pb_q);
  assign paa = {pa_slot, pa_q[2:0]};
  crl_cp_ram #(.W(128), .D(BD), .LAT(2)) u_b (.clk, .we(ww), .wa($clog2(BD)'(wb)), .wd(wd), .re(pb_re),
    .ra($clog2(BD)'(pba)), .rd(pb_d));
  crl_cp_ram #(.W(128), .D(SETUP_SLOTS * 8), .LAT(2)) u_a (.clk, .we(wa_v), .wa($clog2(SETUP_SLOTS * 8)'(waa)),
    .wd(wd), .re(pa_re), .ra($clog2(SETUP_SLOTS * 8)'(paa)), .rd(pa_d));
endmodule
