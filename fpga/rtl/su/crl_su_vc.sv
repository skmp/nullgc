// crl_su_vc: the vertices of crl_su's jobs (docs/fpga/SETUP.md 3): a prim's 3 references looked up in VS tags, a miss
// takes the next slot in ring order no job in the queue needs and reads the vertex (2.2, up to 15 pairs of words from an 8
// byte address), a beat into the 64 bit wide store in 2 clocks. The job goes on to crl_su_rd w/ its 3 slots and the count
// of fills it has to see done. 2 clocks a vertex + 2.
// STRIPS: a job says too whether its prim is one of a strip or list record (j_new : the box is the scissor , crl_su_geo makes the
// real one) and its tile.
// inval: forget every vertex (a new segment), only while idle.
module crl_su_vc #(
  parameter  int VS = 16,
  parameter int STRIPS = 0,
  parameter int VL = $clog2(VS)
) (
  input  logic          clk,
  input  logic          rst,
  input  logic          inval,
  input  logic [27:0]   vbase,
  input  logic          j_v,
  output logic          j_rdy,
  input  logic [127:0]  j_p,
  input  logic [5:0]    j_slot,
  input  logic [1:0]    j_nc,
  input  logic [3:0]    j_nt,
  input  logic          j_tz,
  input  logic          j_qo,
  input  logic [10:0]   j_ox,
  input  logic [10:0]   j_oy,
  input  logic          j_new,
  input  logic [9:0]    j_xy,
  // memory: beats of 16 bytes, in order
  output logic          rq_v,
  input  logic          rq_rdy,
  output logic [27:0]   rq_a,
  output logic [5:0]    rq_n,
  input  logic          rv_v,
  output logic          rv_rdy,
  input  logic [127:0]  rv_d,
  // jobs to crl_su_rd: {slots , nc , nt , qo , fills}
  output logic            q_v,
  input  logic            q_pop,
  output logic [3*VL+12:0] q_d,
  output logic [5:0]      fd,      // fills done
  input  logic            rd_done, // a job's last read
  input  logic            fin,     // a job's last word is out
  // the prim's fields, by job number
  input  logic [2:0]    cx_a,
  output logic [98:0]   cx_d,      // (STRIPS) new , xy , tz , st , nc , nt , slot , oy / 2 , ox / 2 , y1 , x1 , y0 , x0
  input  logic [2:0]    sl_a,
  output logic [5:0]    sl_d,      // slot again
  // the store's read port, 2 clocks
  input  logic [VL+3:0] vr_a,
  output logic [63:0]   vr_d,
  output logic          idle
);
  typedef enum logic [1:0] {S_IDLE, S_TAG, S_ACT, S_PUSH} st_t;
  st_t            st;
  logic [20:0]    rf [3];           // rf[0] is looked up
  logic [87:0]    cx;
  logic [1:0]     nc, k;
  logic [3:0]     nt;
  logic           qo;
  logic [4:0]     np;
  logic [20:0]    tag [VS];
  logic [VS-1:0]  vld, hit;
  logic [3:0]     lu_ap;            // slot ap's last job
  logic [3:0]     jn, jd, jf;       // jobs : this one , read , out
  logic [VL-1:0]  ap, hs, sl0, sl1, sl2, sn;
  logic [24:0]    va;
  logic [5:0]     fi;               // fills asked for
  logic           busy, miss, go, adv, jq_full, fq_full, full;
  logic [3:0]     age;

  always_comb begin
    hs = '0;
    for (int i = 0; i < VS; i++) if (hit[i]) hs |= VL'(i);
  end
  assign age  = lu_ap - jd;
  assign busy = vld[ap] && age <= 4'(jn - jd);
  assign miss = st == S_ACT && hit == 0;
  // (not in the clock the last request is taken : the ready comes from crl_cp_mm , go has 150 loads ; a client's turn there comes
  // every 6 clocks , so the next request is up in time all the same)
  assign go   = miss && !busy && !rq_v && !fq_full;
  assign adv  = st == S_ACT && (hit != 0 || go);
  assign sn   = hit != 0 ? hs : ap;
  assign full = 4'(jn - jf) >= 4'd8;
  assign j_rdy = st == S_IDLE;

  logic push;
  assign push = st == S_PUSH && !jq_full && !full;
  always_ff @(posedge clk) begin
    if (j_v && j_rdy) begin
      {rf[2], rf[1], rf[0]} <= j_p[126:64];
      cx <= {j_tz, j_p[54:40], j_nc, j_nt[3:1], j_nt[0] | j_tz, j_slot, j_oy[10:1], j_ox[10:1], j_p[39:0]};
      nc <= j_nc;
      nt <= j_nt;
      qo <= j_qo;
      np <= 5'd2 + 5'(j_nc[1]) + 5'(j_nt) + (j_qo ? 5'((j_nt + 4'd1) >> 1) : 5'd0);
    end
    if (st == S_TAG) begin
      for (int i = 0; i < VS; i++) hit[i] <= vld[i] && tag[i] == rf[0];
      va <= vbase[27:3] + 25'(rf[0]);
    end
    if (adv) begin
      {rf[1], rf[0]}  <= {rf[2], rf[1]};
      {sl0, sl1, sl2} <= {sl1, sl2, sn};
    end
    // the slot's tag as soon as it is free , the request taken or not (its ready is far , a tag has 21 loads) : the miss
    // stays till go , no tag is looked at before that . not while busy : an old tag still stands for the slot's vertex
    if (miss && !busy) tag[ap] <= rf[0];
    if (go) begin
      rq_a <= {va[24:1], 4'd0};
      rq_n <= 6'((6'(np) + 6'(va[0]) + 6'd1) >> 1);
    end
    if (rst) begin
      st   <= S_IDLE;
      k    <= '0;
      vld  <= '0;
      jn   <= '0;
      jd   <= '0;
      jf   <= '0;
      ap   <= '0;
      fi   <= '0;
      rq_v <= 1'b0;
    end else begin
      case (st)
        S_IDLE: if (j_v) st <= S_TAG;
        S_TAG: st <= S_ACT;
        S_ACT:
          if (adv) begin
            k  <= k == 2'd2 ? 2'd0 : k + 2'd1;
            st <= k == 2'd2 ? S_PUSH : S_TAG;
          end
        default: if (push) st <= S_IDLE;
      endcase
      if (go) vld[ap] <= 1'b1;
      if (go || (miss && busy)) ap <= ap + 1'b1;
      if (go) fi <= fi + 6'd1;
      if (go) rq_v <= 1'b1;
      else if (rq_rdy) rq_v <= 1'b0;
      if (push) jn <= jn + 4'd1;
      if (rd_done) jd <= jd + 4'd1;
      if (fin) jf <= jf + 4'd1;
      if (inval) vld <= '0;
    end
  end
  crl_mlab #(.W(4), .D(VS)) u_lu (.clk, .we(adv), .wa(sn), .wd(jn), .ra(ap), .rd(lu_ap));
  crl_fifo #(.W(3 * VL + 13), .LG(3)) u_jq (.clk, .rst, .push, .d({sl0, sl1, sl2, nc, nt, qo, fi}), .full(jq_full),
    .pop(q_pop), .v(q_v), .q(q_d));
  generate
  if (STRIPS != 0) begin : g_cx
    logic [10:0] cn;
    always_ff @(posedge clk) if (j_v && j_rdy) cn <= {j_new, j_xy};
    crl_mlab #(.W(99), .D(8)) u_cx (.clk, .we(push), .wa(jn[2:0]), .wd({cn, cx}), .ra(cx_a), .rd(cx_d));
  end else begin : g_cx
    crl_mlab #(.W(88), .D(8)) u_cx (.clk, .we(push), .wa(jn[2:0]), .wd(cx), .ra(cx_a), .rd(cx_d[87:0]));
    assign cx_d[98:88] = '0;
  end
  endgenerate
  crl_mlab #(.W(6), .D(8)) u_sl (.clk, .we(push), .wa(jn[2:0]), .wd(cx[65:60]), .ra(sl_a), .rd(sl_d));

  // the fills: a pair a clock
  logic          f_v, half, fl;
  logic [VL-1:0] f_s;
  logic          f_o;
  logic [4:0]    f_n;
  logic [3:0]    fp;
  crl_fifo #(.W(VL + 6), .LG(3)) u_fq (.clk, .rst, .push(go), .d({ap, va[0], np}), .full(fq_full), .pop(rv_v && fl),
    .v(f_v), .q({f_s, f_o, f_n}));
  assign half   = f_o ^ fp[0];
  assign fl     = 5'(fp) + 5'd1 == f_n;
  assign rv_rdy = f_v && (half || fl);
  always_ff @(posedge clk)
    if (rst) begin
      fp <= '0;
      fd <= '0;
    end else if (rv_v && f_v) begin
      fp <= fl ? 4'd0 : fp + 4'd1;
      fd <= fd + 6'(fl);
    end
  crl_cp_ram #(.W(64), .D(VS * 16), .LAT(2)) u_vs (.clk, .we(rv_v && f_v), .wa({f_s, fp}),
    .wd(half ? rv_d[127:64] : rv_d[63:0]), .re(1'b1), .ra(vr_a), .rd(vr_d));
  assign idle = st == S_IDLE && jn == jf;
`ifndef SYNTHESIS
  // the tags as written by go alone
  logic [20:0] tag_g [VS];
  logic        seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk) begin
    if (rst) seen <= 1'b1;
    if (go) tag_g[ap] <= rf[0];
    if (!rst && seen && st == S_TAG)
      for (int i = 0; i < VS; i++)
        if (vld[i] && tag[i] != tag_g[i]) $error("crl_su_vc: a tag isn't its slot's vertex");
  end
`endif
endmodule
