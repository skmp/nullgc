// crl_dsp_cnt: what the DSP's memory port and the DSP do, counted for the CPU side (docs/fpga/DSP.md 9): 32 counters of 32 bits
// in a block RAM (a second one for the CPU side's reads), one adder. Small counts collect in registers and go into the RAM
// in turns, one in 2 clocks; a read that got its first beat goes first (its latency's bin).
//   0 reads   1 their latency, summed: clocks from a read taken to its first beat   2 clocks a command waited   3 beats, both ways
//   4 clocks busy (running, not waiting for a mail)   5 clocks running   6 busy clocks past the deadline   7 busy stretches that went past it
//   8 the longest latency (12 bits)   9 the longest busy stretch, 24 bits   16-31 reads by latency: 16 clocks a bin, the last one's open
// Waiting for a mail: two register reads that found none (or found the CPU hadn't taken the DSP's) within 32 clocks, and till
// there was none for 32. So a stretch is what the DSP does from a mail on: an audio buffer's work. The deadline is set by the CPU
// side (dl, in 1024 clocks).
module crl_dsp_cnt (
  input  logic        clk,
  input  logic        rst,
  input  logic        i_rd,      // a read is taken
  input  logic        i_wait,    // a command waits
  input  logic        i_rv,      // a read's beat, its last
  input  logic        i_last,
  input  logic        i_wr,      // a write's beat is taken
  input  logic        i_run,
  input  logic        i_poll,
  output logic        idle,
  // the CPU side (crl_dsp_cdc): clr and dl_we for a clock; c_rd held till c_rdy, c_q w/ it
  input  logic        clr,
  input  logic        dl_we,
  input  logic [9:0]  dl_d,
  input  logic        c_rd,
  input  logic [4:0]  c_a,
  output logic        c_rdy,
  output logic [31:0] c_q
);
  // the reads on their way w/o a beat, two at most, in order
  logic [11:0] t, t0, t1, lat, lmax;
  logic [1:0]  nv;
  logic        mid, first;
  assign first = i_rv && !mid;
  assign lat   = t - t0;
  always_ff @(posedge clk) begin
    t <= t + 1'b1;
    if (i_rv) mid <= !i_last;
    if (first) t0 <= t1;
    if (i_rd) begin
      t1 <= t;
      if (nv == 2'd0 || (nv == 2'd1 && first)) t0 <= t;
    end
    nv <= nv + 2'(i_rd) - 2'(first);
    if (rst) begin
      nv  <= '0;
      mid <= 1'b0;
    end
  end

  // busy
  logic [4:0]  pt;
  logic        ps, busy, bq, late, cl;   // cl: the counters are being cleared
  logic [23:0] sc;
  logic [9:0]  dl;
  assign busy = i_run && !ps;
  assign idle = !busy;
  always_ff @(posedge clk) begin
    if (i_poll) pt <= '1;
    else if (pt != '0) pt <= pt - 1'b1;
    if (i_poll && pt != '0) ps <= 1'b1;
    else if (pt == '0) ps <= 1'b0;
    bq <= busy;
    if (busy) sc <= bq ? sc + 1'b1 : 24'd1;
    late <= busy && bq && (late || (sc[23:20] == '0 && sc[19:10] == dl));
    if (clr || cl) sc <= '0;   // a stretch that goes on counts from here
    if (dl_we) dl <= dl_d;
    if (rst) begin
      pt <= '0;
      ps <= 1'b0;
      bq <= 1'b0;
      dl <= '1;
    end
  end

  // what collects till its turn: 24 clocks at most, up to 2 a clock
  logic [5:0]  a [8];
  logic [1:0]  in [8];
  logic        lq;
  assign in[0] = {1'b0, i_rd};
  assign in[1] = nv;
  assign in[2] = {1'b0, i_wait};
  assign in[3] = 2'(i_rv) + 2'(i_wr);
  assign in[4] = {1'b0, busy};
  assign in[5] = {1'b0, i_run};
  assign in[6] = {1'b0, late};
  assign in[7] = {1'b0, late && !lq};

  // an operation: ph 0 reads the RAM, ph 1 writes the sum (or the larger)
  logic        ph, ev, mx, we;
  logic [1:0]  en;          // bins that wait
  logic [3:0]  e0, e1, sl, bin;
  logic [4:0]  ad, wa;
  logic [23:0] iv;
  logic [31:0] q, wd;
  assign bin = lat[11:8] != '0 ? 4'hF : lat[7:4];
  assign ev  = en != 2'd0;
  assign ad  = ev ? {1'b1, e0} : {1'b0, sl};
  assign we  = cl || ph;
  assign wd  = cl ? 32'h0 : mx ? (q[23:0] > iv ? q : {8'h0, iv}) : q + {8'h0, iv};
  crl_dsp_ram #(.W(32), .D(32)) u_r (.clk, .we, .wa, .wd, .re(!ph && !cl), .ra(ad), .rd(q));
  always_ff @(posedge clk) begin
    lq <= late;
    for (int i = 0; i < 8; i++) a[i] <= (!ph && !ev && sl == 4'(i) ? 6'd0 : a[i]) + 6'(in[i]);
    if (first && lat > lmax) lmax <= lat;
    ph <= !ph;
    if (!ph) begin
      wa <= ad;
      mx <= !ev && sl[3];
      iv <= ev ? 24'd1 : sl[3] ? (sl[0] ? sc : {12'h0, lmax}) : {18'h0, a[sl[2:0]]};
      if (!ev) sl <= sl == 4'd9 ? 4'd0 : sl + 1'b1;
      if (ev) e0 <= e1;
    end
    en <= en + 2'(first) - 2'(!ph && ev);
    if (first) begin
      if (en == 2'(!ph && ev)) e0 <= bin;
      e1 <= bin;
    end
    if (cl) begin
      wa <= wa + 1'b1;
      if (wa == '1) cl <= 1'b0;
    end
    if (clr || rst || cl) begin
      ph   <= 1'b0;
      sl   <= '0;
      en   <= '0;
      lmax <= '0;
      for (int i = 0; i < 8; i++) a[i] <= '0;
    end
    if (clr || rst) begin
      cl <= 1'b1;
      wa <= '0;
    end
  end

  // the CPU side's copy: its address is registered here first; again when the word was being written
  logic       r1;
  logic [4:0] ra;
  crl_dsp_ram #(.W(32), .D(32)) u_c (.clk, .we, .wa, .wd, .re(1'b1), .ra, .rd(c_q));
  always_ff @(posedge clk) begin
    if (c_rd) ra <= c_a;
    r1    <= c_rd && !c_rdy;
    c_rdy <= c_rd && r1 && !c_rdy && !(we && wa == ra);
  end
endmodule
