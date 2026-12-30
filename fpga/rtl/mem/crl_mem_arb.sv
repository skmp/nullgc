// crl_mem_arb: the F2SDRAM port's arbiter (docs/fpga/RTL.md 4.11, 6.13). NM Avalon-MM-like masters onto the one
// 128-bit port, a command or write beat at a time through a register stage (av_*: one clock to the port). Master 0
// (the VI) first whenever it asks; the others round robin at burst grain; a write burst keeps its grant until its
// last beat (lock). A read's (master, beats) goes into the route FIFO (RQ bursts) and the port's beats, in order,
// go back to that master a clock later (m_rv / m_rd_d registered, no data buffering: masters take every beat).
// m_wait is low only for the granted master in a clock the stage is free. The grant is a register, decided from the
// requests of the clock before (a request waits a clock at least), so m_wait is av_wait and flops only. wr_idle: no
// write beat held here and no write burst open; nv_idle (below); beat: a
// beat moved on the port the clock before (PERF 31). Only the masters in WRM write (the others' m_wr is ignored).
// gate (the cp's SOFT_RESET): the masters in GM get no new burst (a write burst they are inside goes on to its last
// beat); nv_idle: no read burst of a master but 0 outstanding and its last beat given (the VI's run on).
// after polly2-rtl polly2-core/rtl/peel_core.sv (the order FIFO that routes beats by issue order)
module crl_mem_arb #(
  parameter  int           NM  = 5,
  parameter  int           RQ  = 16,
  parameter  logic [NM-1:0] WRM = 5'b11010,
  parameter  logic [NM-1:0] GM  = 5'b10100,
  parameter int           MW  = $clog2(NM)
) (
  input  logic                   clk,
  input  logic                   rst,
  input  logic [NM-1:0]          m_rd,
  input  logic [NM-1:0]          m_wr,
  input  logic [NM-1:0][31:0]    m_a,
  input  logic [NM-1:0][7:0]     m_n,
  input  logic [NM-1:0][127:0]   m_wd,
  input  logic [NM-1:0][15:0]    m_be,
  input  logic                   gate,
  output logic [NM-1:0]          m_wait,
  output logic [NM-1:0]          m_rv,
  output logic [127:0]           m_rd_d,
  output logic                   wr_idle,
  output logic                   nv_idle,
  output logic                   beat,
  output logic [NM-1:0]          o_mw,     // the stage holds a write beat of master i
  output logic [27:0]            av_a,
  output logic [7:0]             av_n,
  output logic                   av_rd,
  output logic                   av_wr,
  output logic [127:0]           av_wd,
  output logic [15:0]            av_be,
  input  logic                   av_wait,
  input  logic                   av_rv,
  input  logic [127:0]           av_rd_d
);
  logic          rf_full, rf_v, rf_pop;
  logic [MW+4:0] rf_q;
  logic          lock, lk;
  logic [MW-1:0] lm, rr, om, gi, rn;
  logic [4:0]    left, bc;
  logic [$clog2(RQ):0] rq;
  logic          free, take, tw, room;
  logic [NM-1:0] gr, rqv, ok, g, gm, lmo;
  logic [$clog2(RQ):0] nq;

  // gr / gi: this clock's grant, decided the clock before (m_wait from flops and av_wait only); gm: the gated
  // masters but the one inside its write burst (gate a flop)
  always_comb for (int i = 0; i < NM; i++) lmo[i] = lock && lm == MW'(i);
  assign gm     = {NM{gate}} & GM & ~lmo;
  assign free   = !(av_rd || av_wr) || !av_wait;
  assign rqv    = ((m_wr & WRM) | (m_rd & ~m_wr)) & ~gm;
  assign take   = free && |(gr & rqv);
  assign tw     = |(gr & m_wr & WRM);
  assign m_wait = ~(gr & {NM{free}} & ~gm);

  // the next grant: the locked writer, else the VI, else the first asking after the last winner (this clock's
  // included: ga if this clock's grant is taken, gb if not) ; a read only w/ room in the route FIFO (and a master
  // taken this clock only w/ room: its next request may be a read)
  function automatic logic [NM-1:0] rrp(input logic [NM-1:0] q, input logic [MW-1:0] b);
    logic [NM-1:0] r;
    logic          f;
    r = '0;
    f = 1'b0;
    if (q[0]) r[0] = 1'b1;
    else
      for (int x = 1; x < NM; x++)
        if (b == MW'(x))
          for (int k = 1; k < NM; k++)
            if (!f && q[(x + k - 1) % (NM - 1) + 1]) begin
              f = 1'b1;
              r[(x + k - 1) % (NM - 1) + 1] = 1'b1;
            end
    return r;
  endfunction
  logic [NM-1:0] ga, gb;
  assign lk   = lock ? !(take && left == 5'd1) : take && tw && n1(m_n[gi]) != 5'd0;
  assign room = rq < ($clog2(RQ) + 1)'(RQ - 1);
  assign ok   = ((m_wr & WRM) | (m_rd & ~m_wr & {NM{room}})) & ~({NM{gate}} & GM);
  assign rn   = take && gi != '0 ? gi : rr;
  assign ga   = rrp(ok & ~(gr & {NM{!room}}), gi != '0 ? gi : rr);
  assign gb   = rrp(ok, rr);
  always_comb begin
    g = '0;
    if (lk) g[lock ? lm : gi] = 1'b1;
    else g = take ? ga : gb;
  end
  always_ff @(posedge clk) begin
    if (rst) begin
      gr <= '0;
      gi <= '0;
    end else begin
      gr <= g;
      gi <= '0;
      for (int i = 0; i < NM; i++) if (g[i]) gi <= MW'(i);
    end
  end

  // the register stage
  always_ff @(posedge clk) begin
    if (free) begin
      logic [127:0] wd;
      logic [15:0]  be;
      logic [27:0]  a;
      logic [7:0]   n;
      wd = '0;
      be = '0;
      a  = '0;
      n  = '0;
      for (int i = 0; i < NM; i++) begin
        a |= {28{gr[i]}} & m_a[i][31:4];
        n |= {8{gr[i]}} & m_n[i];
        if (WRM[i]) begin
          wd |= {128{gr[i]}} & m_wd[i];
          be |= {16{gr[i]}} & m_be[i];
        end
      end
      av_a  <= a;
      av_n  <= n;
      av_wd <= wd;
      av_be <= be;
      om    <= gi;
    end
    if (rst) begin
      av_rd <= 1'b0;
      av_wr <= 1'b0;
      lock  <= 1'b0;
      rr    <= MW'(NM - 1);
      rq    <= '0;
      nq    <= '0;
    end else begin
      if (free) begin
        av_rd <= take && !tw;
        av_wr <= take && tw;
      end
      lock <= lk;
      rr   <= rn;
      rq   <= rq + ($clog2(RQ) + 1)'(take && !tw) - ($clog2(RQ) + 1)'(rf_pop);
      nq   <= nq + ($clog2(RQ) + 1)'(take && !tw && gi != '0) - ($clog2(RQ) + 1)'(rf_pop && rf_q[MW+4:5] != '0);
      // lm , left : looked at only w/ lock , so they follow the grant till it is set
      if (!lock) begin
        lm   <= gi;
        left <= n1(m_n[gi]);
      end else if (take) left <= left - 1'b1;
    end
  end

  function automatic logic [4:0] n1(input logic [7:0] n);
    return 5'(n - 8'd1);
  endfunction

  assign wr_idle = !av_wr && !lock;
  assign nv_idle = nq == '0 && m_rv[NM-1:1] == '0;
  always_comb for (int i = 0; i < NM; i++) o_mw[i] = av_wr && om == MW'(i);

  // the route FIFO: a read's master and beats - 1, popped by its last beat
  crl_fifo #(.W(MW + 5), .LG($clog2(RQ))) u_rf (
    .clk(clk), .rst(rst), .push(take && !tw), .d({gi, n1(m_n[gi])}), .full(rf_full), .pop(rf_pop),
    .v(rf_v), .q(rf_q)
  );
  assign rf_pop = av_rv && bc == rf_q[4:0];
  always_ff @(posedge clk) begin
    m_rd_d <= av_rd_d;
    if (rst) begin
      bc   <= '0;
      m_rv <= '0;
      beat <= 1'b0;
    end else begin
      beat <= av_rv || (av_wr && !av_wait);
      for (int i = 0; i < NM; i++) m_rv[i] <= av_rv && rf_q[MW+4:5] == MW'(i);
      if (av_rv) bc <= rf_pop ? 5'd0 : bc + 1'b1;
    end
  end

`ifndef SYNTHESIS
  always_ff @(posedge clk)
    if (!rst && av_rv && !rf_v) $error("crl_mem_arb: a read beat with no burst outstanding");
    else if (!rst && take && !tw && rf_full) $error("crl_mem_arb: a read taken w/ the route FIFO full");
`endif
endmodule
