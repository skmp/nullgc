// crl_su_rd: reads the vertices of a job (docs/fpga/SETUP.md 3): pair 0 of v0 v1 v2 v0 (positions to crl_su_geo), then
// triples of pairs, 4 clocks each: colour 0 / iw, colour 1, and for each coordinate its W (QO) and s / t. Every triple goes
// into a buffer of 8 for crl_su_op, w/ an entry of what it is and the largest of bits 30-23 of its words (W: the exponent;
// s , t: g in the top 3).
module crl_su_rd #(
  parameter  int VS = 8,
  localparam int VL = $clog2(VS)
) (
  input  logic            clk,
  input  logic            rst,
  input  logic            q_v,
  output logic            q_pop,
  input  logic [3*VL+12:0] q_d,
  input  logic [5:0]      fd,
  output logic            rd_done,
  output logic [VL+3:0]   vr_a,
  input  logic [63:0]     vr_d,
  // crl_su_geo: ready for a job ; the positions 0-3 (v0 v1 v2 v0) in 4 clocks
  input  logic            g_rdy,
  output logic            g_st,
  output logic            g_v,
  output logic [1:0]      g_i,
  // crl_su_op: the buffer and its entries
  output logic            m_v,
  output logic [13:0]     m_d,     // last , kind 2 , hi , c1 , col , largest 8
  input  logic            m_pop,
  input  logic [1:0]      t_v,
  output logic [63:0]     t_d
);
  localparam logic [1:0] K_Z = 2'd0, K_C = 2'd1, K_W = 2'd2, K_T = 2'd3;
  logic [VL-1:0] s0, s1, s2, sv;
  logic [1:0]    nc;
  logic [3:0]    nt;
  logic          qo;
  logic [5:0]    need, dn;
  assign {s0, s1, s2, nc, nt, qo, need} = q_d;
  assign dn = fd - need;

  // the walk: kind , coordinate , vertex
  logic       run, go, c1, last;
  logic [1:0] kd, v;
  logic [2:0] ti;
  logic [3:0] tw, tr, pr, tb;
  logic       room;
  assign tb   = nc[1] ? 4'd3 : 4'd2;
  assign go   = run && (v != 0 || room);
  assign last = (kd == K_T && 4'(ti) + 4'd1 == nt) || (kd == K_C && nt == 0 && (c1 || !nc[1]));
  assign g_st = q_v && !run && g_rdy && !dn[5] && room;
  assign rd_done = go && v == 2'd3 && last;
  assign q_pop   = rd_done;
  always_comb begin
    case (kd)
      K_Z: pr = 4'd0;
      K_C: pr = c1 ? 4'd2 : 4'd1;
      K_W: pr = tb + nt + 4'(ti[2:1]);
      default: pr = tb + 4'(ti);
    endcase
    sv = v == 2'd1 ? s1 : v == 2'd2 ? s2 : s0;
  end
  assign vr_a = {sv, pr};
  always_ff @(posedge clk) begin
    room <= 4'(tw - tr) < 4'd7;
    if (rst) begin
      run <= 1'b0;
      tw  <= '0;
      tr  <= '0;
      v   <= '0;
    end else begin
      if (g_st) run <= 1'b1;
      else if (rd_done) run <= 1'b0;
      if (go) v <= v + 2'd1;
      if (go && v == 0) tw <= tw + 4'd1;
      if (m_pop) tr <= tr + 4'd1;
    end
    if (g_st) begin
      kd <= K_Z;
      c1 <= 1'b0;
      ti <= '0;
    end else if (go && v == 2'd3) begin
      c1 <= kd == K_C && !c1 && nc[1];
      kd <= kd == K_Z || (kd == K_C && !c1 && nc[1]) ? K_C : kd != K_W && qo ? K_W : K_T;
      if (kd == K_T) ti <= ti + 3'd1;
    end
  end

  // the store's 2 clocks
  typedef struct packed {
    logic       last;
    logic [1:0] kd;
    logic       hi, c1, col;
    logic [1:0] v;
  } tg_t;
  tg_t        a1, a2;
  logic       v1, v2;
  always_ff @(posedge clk) begin
    a1 <= '{last: last, kd: kd, hi: kd != K_W || ti[0], c1: c1, col: nc != 0, v: v};
    a2 <= a1;
    if (rst) {v1, v2} <= '0;
    else {v1, v2} <= {go, v1};
  end
  assign g_v = v2 && a2.kd == K_Z;
  assign g_i = a2.v;

  // the largest: both words', a triple's first word starts it
  logic [7:0] ml, mh;
  always_ff @(posedge clk)
    if (v2) begin
      if (a2.v == 0 || vr_d[30:23] > ml) ml <= vr_d[30:23];
      if (a2.v == 0 || vr_d[62:55] > mh) mh <= vr_d[62:55];
    end
  logic [2:0] bw;
  logic       mp, mf;
  assign mp = v2 && a2.v == 2'd3;
  always_ff @(posedge clk)
    if (rst) bw <= '0;
    else if (mp) bw <= bw + 3'd1;
  crl_su_lram #(.W(64)) u_tb (.clk, .we(v2 && a2.v != 2'd3), .wa({bw, a2.v}), .wd(vr_d), .ra({tr[2:0], t_v}), .rd(t_d));
  crl_fifo #(.W(14), .LG(3)) u_m (.clk, .rst, .push(mp), .d({a2.last, a2.kd, a2.hi, a2.c1, a2.col,
    a2.kd == K_T ? {ml[7:5], 2'd0, mh[7:5]} : a2.hi ? mh : ml}), .full(mf), .pop(m_pop), .v(m_v), .q(m_d));
endmodule
