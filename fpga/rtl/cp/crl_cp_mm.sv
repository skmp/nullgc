// crl_cp_mm: the cp's memory master (docs/fpga/RTL.md 4.11, 6.12). NR read clients ask for (a, n) bursts of up to 63
// 16-byte beats from any 16-byte aligned address; one write client (the executor) gives beats of bursts it keeps inside
// 4 KB. A request is taken whole and cut into commands of at most 32 beats that do not cross 4 KB; the beats come back
// in command order (m_rv, no back pressure) and leave on rv_* with the client's number, from a route FIFO of (client,
// beats) a request, a clock after the port (registered). Clients reserve room for their beats before they ask. The
// write client first, then the read client the token points at (it moves a client a clock: a client's rq_rdy is its
// turn, flops only; taken w/ its rq_v). Every output to the port is a flop; a command or beat holds while m_wait.
// Addresses are 28 bits: r0's DDR3 window 0x30000000 - 0x3FFFFFFF (RTL.md 4.10), m_a's bits 28-31 are 3.
// After polly2-rtl polly2-core/rtl/spanner/record_fetcher.sv (a client asks for whole bursts, decodes beats as they
// stream in).
module crl_cp_mm #(
  parameter  int NR = 6,
  parameter int CW = $clog2(NR)
) (
  input  logic               clk,
  input  logic               rst,
  input  logic               hold,    // take no new write burst (soft reset) ; the read clients ask for nothing meanwhile
  input  logic [NR-1:0]      rq_v,
  output logic [NR-1:0]      rq_rdy,  // the request (rq_v) is taken this clock
  input  logic [NR-1:0][27:0] rq_a,
  input  logic [NR-1:0][5:0] rq_n,
  input  logic               wq_v,    // a write beat (the burst's first beat carries the command)
  output logic               wq_rdy,
  input  logic [27:0]        wq_a,
  input  logic [5:0]         wq_n,    // 1 .. 32
  input  logic [127:0]       wq_d,
  input  logic [15:0]        wq_be,
  output logic               rv_v,
  output logic [CW-1:0]      rv_c,
  output logic [127:0]       rv_d,
  output logic               idle,    // no read in flight, no burst open
  output logic               beat,    // a beat moved on the port (PERF 31)
  output logic               m_rd,
  output logic               m_wr,
  output logic [31:0]        m_a,
  output logic [7:0]         m_n,
  output logic [127:0]       m_wd,
  output logic [15:0]        m_be,
  input  logic               m_wait,
  input  logic               m_rv,
  input  logic [127:0]       m_rd_d
);
  // the read beats registered first (mem's arbiter is far: a route of 9.5 ns in a 100 MHz fit)
  logic         m_rvq;
  logic [127:0] m_rdq;
  always_ff @(posedge clk) begin
    m_rvq <= !rst && m_rv;
    m_rdq <= m_rd_d;
  end

  // a request being cut
  logic        cv;
  logic [27:0] ca;
  logic [27:4] ma;
  assign m_a = {4'h3, ma, 4'd0};
  logic [5:0]  cn;
  // a write burst open: beats left
  logic [5:0]  wl;
  // route fifo
  logic        rf_full, rf_v;
  logic [CW+5:0] rf_q;
  logic [5:0]  rb;
  logic        tk, fr;
  logic [CW-1:0] sel;
  assign tk = (m_rd || m_wr) && !m_wait;
  assign fr = !(m_rd || m_wr) || tk;
  // a new request when nothing is being cut, no write burst is open and the route fifo has room
  // a write first : its wq_v a clock old (wq_vr) holds the reads back , and its first beat waits for it (a read
  // taken in that clock goes first)
  logic idle_c, wq_vr;
  logic wl0;  // wl == 0 , a flop
  assign idle_c = !cv && wl0;
  // the route fifo's room registered : rf_n entries , a request taken when 2 are free (one may be taken meanwhile)
  // a client's rq_rdy is its turn (registers only) ; taken (tkr) w/ its rq_v
  logic       rq_ok, rf_ok, tkr;
  logic [4:0] rf_n;
  assign rq_ok = idle_c && !wq_vr && rf_ok;
  assign tkr   = rq_ok && rq_v[sel];
  always_comb
    for (int i = 0; i < NR; i++) rq_rdy[i] = rq_ok && sel == CW'(i);
  assign wq_rdy = fr && wq_v && (!wl0 || (idle_c && !hold && wq_vr));

  // the clients' requests unpacked: sel picks by a mux (sv2v's packed index is a multiply by the width)
  logic [27:0] rqa [NR];
  logic [5:0]  rqn [NR];
  always_comb
    for (int i = 0; i < NR; i++) begin
      rqa[i] = rq_a[i];
      rqn[i] = rq_n[i];
    end

  // the command : n = min(cn , 32 , beats to the 4 KB boundary)
  logic [8:0] to4k;
  logic [5:0] nc;
  assign to4k = 9'd256 - {1'b0, ca[11:4]};
  always_comb begin
    nc = cn;
    if (nc > 6'd32) nc = 6'd32;
    if ({3'd0, nc} > to4k) nc = to4k[5:0];
  end

  always_ff @(posedge clk) begin
    // (a write's loaded whether it is taken (wq_rdy : m_wr) or not : the port's ready is late , m_wd wide)
    if (fr) begin
      if (cv) begin
        ma  <= ca[27:4];
        m_n <= {2'd0, nc};
      end else begin
        ma   <= wq_a[27:4];
        m_n  <= {2'd0, wq_n};
        m_wd <= wq_d;
        m_be <= wq_be;
      end
    end
    // the turn's request loaded whenever none is being cut , taken (tkr : cv) or not : nobody looks at ca , cn w/o cv
    if (!cv) begin
      ca <= rqa[sel];
      cn <= rqn[sel];
    end else if (fr) begin
      ca[27:4] <= ca[27:4] + 24'(nc);
      cn <= cn - nc;
    end
    if (rst) begin
      cv   <= 1'b0;
      wl   <= '0;
      m_rd <= 1'b0;
      m_wr <= 1'b0;
      rb   <= '0;
      sel  <= '0;
      wq_vr <= 1'b0;
      wl0   <= 1'b1;
      rf_n  <= '0;
      rf_ok <= 1'b1;
      idle  <= 1'b1;
    end else begin
      rf_n  <= rf_n + 5'(tkr) - 5'(m_rvq && rb + 6'd1 == rf_q[5:0]);
      rf_ok <= rf_n + 5'(tkr) <= 5'd14;
      // idle : the next clock's (a request or write taken now : not idle) ; it rises a clock late
      idle  <= !cv && wl0 && !rf_v && !m_rd && !m_wr && !rv_v && !tkr && !wq_rdy;
      wq_vr <= wq_v;
      sel <= sel == CW'(NR - 1) ? '0 : sel + 1'b1;
      if (fr) begin
        m_rd <= cv;
        m_wr <= !cv && wq_rdy;
      end
      if (tkr) cv <= 1'b1;
      else if (cv && fr && cn == nc) cv <= 1'b0;
      if (wq_rdy) begin
        wl  <= (!wl0 ? wl : wq_n) - 6'd1;
        wl0 <= (!wl0 ? wl : wq_n) == 6'd1;
      end
      if (m_rvq) rb <= (rb + 6'd1 == rf_q[5:0]) ? 6'd0 : rb + 6'd1;
    end
  end

  crl_fifo #(.W(CW + 6), .LG(4)) u_rf (.clk, .rst, .push(tkr), .d({sel, rqn[sel]}), .full(rf_full),
    .pop(m_rvq && rb + 6'd1 == rf_q[5:0]), .v(rf_v), .q(rf_q));

  always_ff @(posedge clk) begin
    rv_v <= !rst && m_rvq;
    rv_c <= rf_q[CW+5:6];
    rv_d <= m_rdq;
  end

  assign beat = m_rv || (m_wr && !m_wait);
`ifndef SYNTHESIS
  // hold isn't in rq_rdy (it would be in front of every client's take) : the clients' valid has it , as their go
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && hold && rq_v != '0) $error("crl_cp_mm: a read asked for under hold");
`endif
endmodule
