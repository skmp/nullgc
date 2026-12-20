// crl_cp_ring: the command ring's reader (docs/fpga/RTL.md 6.12, COMMANDS.md 4.1). Reads the words from RING_BASE +
// fp up to RING_WPTR in bursts of up to 4 beats (never past a 64-byte group, so never past 4 KB or the ring's end)
// into a prefetch FIFO of 256 beats (4 M10K), and gives them a word a clock with each word's ring offset. fl (a
// JUMP, or the start) drops the prefetch, the beats in flight included, and restarts at fl_p. go low: no new burst.
// The next burst is worked out a clock ahead (registered; a clock after each burst taken or fl, a stale room or
// WPTR check only ever too low).
// After polly2-rtl polly2-core/rtl/lists/object_list_parser.sv (a line reader that runs ahead of the walker).
module crl_cp_ring
  import crl_cp_pkg::*;
(
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
  input  logic [31:0] base,   // RING_BASE (4 KB aligned)
  input  logic [23:0] mask,   // RING_SIZE - 1
  input  logic [23:0] wptr,
  input  logic        fl,
  input  logic [23:0] fl_p,
  // memory (client 0 of crl_cp_mm)
  output logic        rq_v,
  input  logic        rq_rdy,
  output logic [27:0] rq_a,
  output logic [5:0]  rq_n,
  input  logic        rv_v,   // a beat of this client
  input  logic [127:0] rv_d,
  // words
  output logic        w_v,
  output logic [31:0] w_d,
  output logic [23:0] w_p,    // its ring byte offset
  output logic [23:0] w_np,   // the next word's ((w_p + 4) & mask)
  output logic [3:0]  w_k,    // its decode as a header (crl_cp_pkg hdk)
  input  logic        w_pop
);
  logic        bi_full;
  logic [23:0] fp;
  logic [8:0]  infl, drop;
  logic [9:0]  rsv;      // beats in the FIFO and in flight (kept ones) ; a beat popped counted a clock late (dp)
  logic        dp;
  logic [3:0]  rd, id;   // id : infl's change       // rsv's change : a burst asked , less the beats popped / dropped
  assign id = 4'(rq_v && rq_rdy ? nb_r : 3'd0) - 4'(rv_v);
  assign rd = 4'(rq_v && rq_rdy ? nb_r : 3'd0) - 4'(dp) - 4'(rv_v && drop != 0);
  logic [9:0]  cnt;
  // the next burst
  logic [23:0] av;
  logic [4:0]  gw, nw;
  logic [1:0]  sw;
  logic [2:0]  nb;
  assign av = (wptr - fp) & mask;
  assign gw = 5'd16 - {1'b0, fp[5:2]};
  assign nw = av[23:2] < 22'(gw) ? av[6:2] : gw;
  assign sw = fp[3:2];
  assign nb = 3'((5'(sw) + nw + 5'd3) >> 2);
  logic       rq_r;
  logic [2:0] nb_r;
  logic [4:0] nw_r;
  logic [1:0] sw_r, ew_r;
  assign rq_v = rq_r && go && !fl;
  assign rq_n = {3'd0, nb_r};

  // per burst : first lane , last lane
  logic        bi_v;
  logic [3:0]  bi_q;
  logic [1:0]  bk;   // beat of the head burst
  logic [1:0]  ew;
  assign ew = 2'(5'(sw) + nw - 5'd1);
  always_ff @(posedge clk) begin
    // (room for the most beats a burst has)
    rq_r <= !rst && !fl && !(rq_v && rq_rdy) && ((wptr ^ fp) & mask) >> 2 != 0 && rsv <= 10'd252;
    rq_a <= {base[27:12] + 16'(fp[23:12]), fp[11:4], 4'd0};
    nb_r <= nb;
    nw_r <= nw;
    sw_r <= sw;
    ew_r <= ew;
  end
  logic        keep;
  assign keep = rv_v && drop == 0;
  logic [2:0]  bi_n;
  crl_fifo #(.W(7), .LG(4)) u_bi (.clk, .rst(rst || fl), .push(rq_v && rq_rdy), .d({nb_r, sw_r, ew_r}), .full(bi_full),
    .pop(keep && bk == 2'(bi_n - 3'd1)), .v(bi_v), .q({bi_n, bi_q}));

  logic [131:0] f_d;
  logic         f_v;
  logic [1:0]   fs, fe;
  assign fs = bk == 0 ? bi_q[3:2] : 2'd0;
  assign fe = bk == 2'(bi_n - 3'd1) ? bi_q[1:0] : 2'd3;
  logic       fresh, wl;
  logic [1:0] ln, cur;
  assign cur = fresh ? f_d[131:130] : ln;
  assign wl  = cur == f_d[129:128];
  // the word out through a register (o_*) : the next word taken when it is empty or popped
  logic        iv, ip, o_v;
  logic [23:0] wp;
  assign w_np = wp;
  assign iv = f_v && !fl;
  assign ip = iv && (!o_v || (w_pop && w_v));
  crl_cp_bfifo #(.W(132), .LG(8)) u_q (.clk, .rst, .clr(fl), .push(keep), .d({fs, fe, rv_d}), .o_v(f_v), .o_d(f_d),
    .pop(ip && wl), .cnt(cnt));
  assign w_v = o_v && !fl;
  always_ff @(posedge clk) begin
    if (rst || fl) o_v <= 1'b0;
    else if (!o_v || (w_pop && w_v)) o_v <= iv;
    if (ip) begin
      w_d <= f_d[32*cur+:32];
      w_k <= hdk(f_d[32*cur+:32]);
      w_p <= wp;
    end
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      fp    <= '0;
      infl  <= '0;
      rsv   <= '0;
      drop  <= '0;
      bk    <= '0;
      fresh <= 1'b1;
      ln    <= '0;
      wp    <= '0;
      dp    <= 1'b0;
    end else begin
      dp   <= ip && wl;
      infl <= infl + {{5{id[3]}}, id};
      rsv  <= fl ? 10'(infl - 9'(rv_v)) : rsv + {{6{rd[3]}}, rd};
      if (fl) begin
        fp    <= fl_p;
        wp    <= fl_p;
        drop  <= infl - 9'(rv_v);
        bk    <= '0;
        fresh <= 1'b1;
      end else begin
        if (rq_v && rq_rdy) fp <= (fp + 24'({nw_r, 2'd0})) & mask;
        if (rv_v && drop != 0) drop <= drop - 9'd1;
        if (keep) bk <= bk == 2'(bi_n - 3'd1) ? 2'd0 : bk + 2'd1;
        if (ip) begin
          wp    <= (wp + 24'd4) & mask;
          fresh <= wl;
          ln    <= cur + 2'd1;
        end
      end
    end
  end
endmodule
