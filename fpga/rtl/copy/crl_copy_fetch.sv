// crl_copy_fetch: the copy's source rows (docs/fpga/RTL.md 6.11; mdl_copy.cpp filt, src_c). Ahead of the walker, in
// its order, each filtered grid row gets a decision: the row file slots of its taps p, c, n and, on the last row of an
// odd height w/ the stale line, line sl (filt's rows: the clamps to the rect, yp = y - 2, yn = y, then the EFB's).
// A tap's row not in a slot is loaded into the next slot (round robin; 4 slots hold every row a decision needs):
// the strip's 16 source pixels and the 2 before (pair 0: the pixel before the strip, the XFB chroma's left) from x0 +
// 16 g - 2, clamped to the EFB, as 1 or 2 bursts (a tile edge) of 5 beats at most. A load record tells the row file
// writer the slot, the beats, the tile state set to merge with (the pending clear of the 2 tiles a row spans, read
// through ts_* into one of 2 sets) and the last decision that reads the slot's old row. In stg mode (a box filter
// copy staged in DDR3) loads stay inside the walker's tile, so the FIFO holds no source beats at a tile's output
// phase.
module crl_copy_fetch
  import crl_copy_pkg::*;
(
  input  logic         clk,
  input  logic         rst,
  input  cfg_t         cfg,
  input  logic         go,
  // decisions to the walker
  output logic         dq_v,
  output logic [15:0]  dq_d,
  input  logic         dq_pop,
  input  logic [7:0]   w_dseq,
  input  logic [7:0]   w_tile,
  // load records to the row file writer
  output logic         lr_v,
  output logic [34:0]  lr_d,       // {wait_v, wait 8, set, slot 2, nb 3, fb 8, xs - 2 (12, signed)}
  input  logic         lr_pop,
  input  logic [7:0]   rf_lseq,
  // tile state sets (the writer's merge)
  output logic [1:0][95:0] sets,   // {VB, MB, VA, MA}
  // tile state reads
  output logic         ts_re,
  output logic [8:0]   ts_t,
  input  logic [73:0]  ts_rd,
  // reads
  output logic         rq_v,
  output logic [21:0]  rq_a,       // EFB offset
  output logic [5:0]   rq_n,
  input  logic         rq_ack
);
  typedef enum logic [3:0] {F_IDLE, F_ROW, F_CHK, F_SET, F_SETW, F_RD1, F_RD2, F_DEC, F_NXT, F_DONE} fs_t;
  fs_t         fs;
  logic [5:0]  g;
  logic [10:0] i;
  logic [7:0]  ftile, lseq, dseq;
  logic [1:0]  k;
  logic [3:0][9:0] tag;
  logic [3:0]  tv;
  logic [1:0]  nxt;
  logic [3:0][7:0] lastd;
  logic [3:0]  lastv;
  logic [3:0][1:0] slot;
  logic [3:0]  sv;                 // the decision's taps that have a slot
  // sets
  logic [1:0]       stv, sused;
  logic [1:0][4:0]  sty;
  logic [1:0][5:0]  sg;
  logic [1:0][7:0]  slast;
  logic             mru;

  // the strip's span , registered (g moves in F_NXT , the span is read from F_CHK's second clock on)
  logic [11:0] xm;                 // its pair 0: x - 2 (-2 .. 2045)
  logic [9:0]  fb0;
  logic [4:0]  ca, cb;
  logic [2:0]  nb, n1;
  always_ff @(posedge clk) begin
    logic [11:0] x;
    logic [12:0] xm2;
    logic [9:0]  b, e;
    x   = 12'(cfg.x0) + {2'd0, g, 4'd0};
    xm2 = 13'(x) - 13'd2;
    if ($signed(xm2) < 0) b = 10'd0;
    else if (xm2 > 13'd639) b = 10'd636;
    else b = {xm2[9:2], 2'b00};
    e   = (x + 12'd15 > 12'd639) ? 10'd639 : {x[9:2] + 8'(x[1:0] == 2'd0 ? 3 : 4), 2'b11};
    xm  <= 12'(xm2);
    fb0 <= b;
    ca  <= b[9:5];
    cb  <= e[9:5];
    nb  <= 3'(e[9:2] - b[9:2] + 8'd1);
    n1  <= (b[9:5] == e[9:5]) ? 3'(e[9:2] - b[9:2] + 8'd1) : 3'(4'd8 - {1'b0, b[4:2]});
  end

  // the rows of grid row i (13 bits signed before the EFB clamp)
  logic [12:0] y, rr [4];
  logic [3:0]  rv;
  logic        last;
  logic [9:0]  row_c, row;         // tap k's row, clamped; registered (rk: a clock after k moves)
  logic        rk;
  always_comb begin
    y    = 13'(cfg.y0) + 13'(i);
    last = i == cfg.hsz;
    rr[1] = y;
    rr[0] = (cfg.ct && i == 11'd0) ? y : y - 13'd1;
    if (cfg.st && i == cfg.ts && cfg.cb && !cfg.t0) rr[0] = y - 13'd2;
    rr[2] = (cfg.cb && last) ? y : y + 13'd1;
    if (cfg.st && last && cfg.t0) rr[2] = y;
    rr[3] = cfg.sl;
    rv    = {cfg.sn && last, 3'b111};
    if ($signed(rr[k]) < 0) row_c = 10'd0;
    else if (rr[k] > 13'd527) row_c = 10'd527;
    else row_c = rr[k][9:0];
  end

  logic       hit;
  logic [1:0] hs;
  logic       shit, sk;
  always_comb begin
    hit = 1'b0;
    hs  = '0;
    for (int s = 0; s < 4; s++)
      if (tv[s] && tag[s] == row) begin
        hit = 1'b1;
        hs  = 2'(s);
      end
    shit = 1'b0;
    sk   = 1'b0;
    for (int s = 0; s < 2; s++)
      if (stv[s] && sty[s] == row[9:5] && sg[s] == g) begin
        shit = 1'b1;
        sk   = 1'(s);
      end
  end

  // the burst addresses
  logic [8:0]  tA, tB;
  logic [21:0] base, aA, aB;
  always_comb begin
    tA   = {row[9:5], 4'd0} + {2'd0, row[9:5], 2'd0} + 9'(ca);
    tB   = {row[9:5], 4'd0} + {2'd0, row[9:5], 2'd0} + 9'(cb);
    base = {cfg.z, 9'd0, row[4:0], 7'd0};
    aA   = base + {tA, 12'd0} + {15'd0, fb0[4:0], 2'd0};
    aB   = base + {tB, 12'd0};
  end

  // decision and load record FIFOs
  logic        dpush, dfull, lpush, lfull;
  logic [15:0] dd;
  logic [34:0] ld;
  crl_fifo #(.W(16), .LG(2)) u_dq (.clk(clk), .rst(rst || go), .push(dpush), .d(dd), .full(dfull), .pop(dq_pop),
    .v(dq_v), .q(dq_d));
  // the load record's head in a register: the writer's x and the beats' pop start at it, not at the FIFO's MLAB
  logic        lh_v;
  logic [34:0] lh_d;
  crl_fifo #(.W(35), .LG(3)) u_lr (.clk(clk), .rst(rst || go), .push(lpush), .d(ld), .full(lfull), .pop(!lr_v || lr_pop),
    .v(lh_v), .q(lh_d));
  always_ff @(posedge clk) begin
    if (rst || go) lr_v <= 1'b0;
    else if (!lr_v || lr_pop) lr_v <= lh_v;
    if (!lr_v || lr_pop) lr_d <= lh_d;
  end
  always_comb begin
    dd = {lseq, slot[3], slot[2], slot[1], slot[0]};
    ld = {lastv[nxt], lastd[nxt], sk, nxt, nb, fb0[9:2], xm};
  end

  logic        scmp, cmp, gate, tile_end;
  assign scmp     = {1'b0, g, 4'd0} < cfg.cw;
  assign cmp      = scmp && i < cfg.h;
  assign gate     = cfg.stg && ftile != w_tile;
  assign tile_end = i[3:0] == 4'hf || i == cfg.gh - 11'd1;

  // tile state reads: A then B, data TS_LAT (2) clocks after
  logic [1:0] tq, tw;              // capture pipe, which half
  logic       ts_b;                // the read out is B's
  always_ff @(posedge clk) begin
    tq <= {tq[0], ts_re};
    tw <= {tw[0], ts_b};
  end

  always_comb begin
    dpush = fs == F_DEC && !dfull;
    lpush = (fs == F_RD1 && rq_ack && n1 == nb) || (fs == F_RD2 && rq_ack);
  end

  logic [1:0] sc;                  // the set being filled
  logic [2:0] tsc;
  always_ff @(posedge clk) begin
    if (rst) begin
      fs    <= F_IDLE;
      rq_v  <= 1'b0;
      ts_re <= 1'b0;
      ts_b  <= 1'b0;
    end else begin
      ts_re <= 1'b0;
      ts_b  <= 1'b0;
      rk    <= 1'b1;
      // a slot's last decision past S0, a set's last load written: free (no sequence wraps under a wait)
      for (int s = 0; s < 4; s++)
        if (lastv[s] && $signed(w_dseq - lastd[s]) > 0) lastv[s] <= 1'b0;
      for (int s = 0; s < 2; s++)
        if (sused[s] && $signed(rf_lseq - slast[s]) > 0) sused[s] <= 1'b0;
      case (fs)
        F_IDLE, F_DONE:
          if (go) begin
            fs    <= F_ROW;
            g     <= '0;
            i     <= '0;
            ftile <= '0;
            lseq  <= '0;
            dseq  <= '0;
            tv    <= '0;
            nxt   <= '0;
            lastv <= '0;
            stv   <= '0;
            sused <= '0;
            mru   <= 1'b0;
          end
        F_ROW:
          if (!gate) begin
            if (cmp) begin
              fs <= F_CHK;
              k  <= '0;
              rk <= 1'b0;
              sv <= '0;
            end else fs <= F_NXT;
          end
        F_CHK:
          if (!rk) ;
          else if (!rv[k]) begin
            if (k == 2'd3) fs <= F_DEC;
            k  <= k + 2'd1;
            rk <= 1'b0;
          end else if (hit) begin
            slot[k] <= hs;
            sv[k]   <= 1'b1;
            if (k == 2'd3) fs <= F_DEC;
            k  <= k + 2'd1;
            rk <= 1'b0;
          end else if (!shit) begin
            // a set for the row's tiles: the one not used last, once no load in flight merges with it
            if (!sused[!mru]) begin
              fs    <= F_SET;
              sc    <= {1'b0, !mru};
              stv[!mru] <= 1'b0;
            end
          end else if (!lfull) begin
            fs   <= F_RD1;
            rq_v <= 1'b1;
            rq_a <= aA;
            rq_n <= 6'(n1);
          end
        F_SET: begin
          ts_re <= 1'b1;
          ts_t  <= tA;
          fs    <= F_SETW;
          tsc   <= '0;
        end
        F_SETW: begin
          tsc <= tsc + 3'd1;
          if (tsc == 3'd0) begin
            ts_re <= 1'b1;
            ts_b  <= 1'b1;
            ts_t  <= tB;
          end
          if (tsc == 3'd4) begin
            stv[sc[0]] <= 1'b1;
            sty[sc[0]] <= row[9:5];
            sg[sc[0]]  <= g;
            sused[sc[0]] <= 1'b0;
            fs <= F_CHK;
          end
        end
        F_RD1:
          if (rq_ack) begin
            if (n1 == nb) begin
              rq_v <= 1'b0;
              fs   <= F_CHK;
            end else begin
              rq_a <= aB;
              rq_n <= 6'(nb - n1);
              fs   <= F_RD2;
            end
          end
        F_RD2:
          if (rq_ack) begin
            rq_v <= 1'b0;
            fs   <= F_CHK;
          end
        F_DEC:
          if (!dfull) begin
            for (int s = 0; s < 4; s++)
              if (sv[s]) begin
                lastd[slot[s]] <= dseq;
                lastv[slot[s]] <= 1'b1;
              end
            dseq <= dseq + 8'd1;
            fs   <= F_NXT;
          end
        F_NXT: begin
          fs <= F_ROW;
          if (tile_end) ftile <= ftile + 8'd1;
          if (i != cfg.gh - 11'd1) i <= i + 11'd1;
          else begin
            i  <= '0;
            g  <= g + 6'd1;
            tv <= '0;
            if ({g, 4'd0} + 11'd16 >= cfg.gw) fs <= F_DONE;
          end
        end
        default: fs <= F_IDLE;
      endcase
      // a load's reads went out: the slot takes the row
      if (lpush) begin
        tag[nxt]     <= row;
        tv[nxt]      <= 1'b1;
        slot[k]      <= nxt;
        sv[k]        <= 1'b1;
        nxt          <= nxt + 2'd1;
        lseq         <= lseq + 8'd1;
        slast[sk]    <= lseq;
        sused[sk]    <= 1'b1;
        mru          <= sk;
        if (k == 2'd3) fs <= F_DEC;
        k  <= k + 2'd1;
        rk <= 1'b0;
      end
    end
  end

  always_ff @(posedge clk)
    row <= row_c;

  // set capture: colour M = CPEND ? CMASK : 0, V = CVAL; z M = ZPEND ? all : 0, V = ZVAL
  logic [47:0] mv;
  always_comb
    if (cfg.z) mv = {ts_rd[73:50], ts_rd[1] ? 24'hffffff : 24'd0};
    else mv = {ts_rd[49:26], ts_rd[0] ? ts_rd[25:2] : 24'd0};
  always_ff @(posedge clk)
    if (tq[1] && fs == F_SETW) begin
      if (tw[1]) sets[sc[0]][95:48] <= mv;
      else sets[sc[0]][47:0] <= mv;
    end

`ifndef SYNTHESIS
  logic trc;
  initial trc = $test$plusargs("trace");
  always_ff @(posedge clk) begin
    if (trc && lpush)
      $display("fetch: load %0d g %0d i %0d k %0d row %0d slot %0d set %0d nb %0d n1 %0d fb %0d wait %0d %0d", lseq, g,
               i, k, row, nxt, sk, nb, n1, fb0, lastv[nxt], lastd[nxt]);
    if (trc && fs == F_SET) $display("fetch: set %0d <- tiles %0d %0d (g %0d i %0d)", sc[0], tA, tB, g, i);
    if (trc && dpush)
      $display("fetch: dec %0d g %0d i %0d slots %0d %0d %0d %0d", dseq, g, i, slot[0], slot[1], slot[2], slot[3]);
  end
  // round robin never evicts a row the decision being built reads
  always_ff @(posedge clk)
    if (!rst && lpush)
      for (int s = 0; s < 4; s++)
        if (sv[s] && slot[s] == nxt && s < k) $error("crl_copy_fetch: slot %0d evicted under its decision", nxt);
`endif
endmodule
