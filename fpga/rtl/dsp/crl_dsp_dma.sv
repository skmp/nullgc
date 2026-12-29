// crl_dsp_dma: the DMA between main memory and the DSP's memories, and the accelerator's writes: bursts of up to 128 beats
// of 8 bytes, a buffer (2 M10K) for each way between the port and the DSP's side. Guest RAM is in DDR3 from its end down,
// its bytes reversed (docs/fpga/COMMANDS.md 3.3, GUEST_FWD 0): a burst is the last word first there. The DSP's side goes from
// the first word up and starts within 8 clocks (programs write behind a DMA they have just started), so a burst's data is all in the buffer
// before the other side starts. What is past the 24 MB reads as 0 and isn't written.
module crl_dsp_dma (
  input  logic        clk,
  input  logic        rst,
  // go: read the registers (su: su_a, in su_q a clock later). boot: they are all 0, 1024 bytes from 0x01000000 to IRAM
  input  logic        go,
  input  logic        boot,
  input  logic [13:0] len,     // words of 32 bits
  output logic        su,
  output logic [7:0]  su_a,
  input  logic [15:0] su_q,
  output logic        busy,
  // DRAM that is still to be moved: crl_dsp_mem
  output logic        dp_v,
  output logic [7:0]  dp_a,
  output logic [7:0]  dp_e,
  output logic        dp_w,
  // the DSP's memories, a pair of words; dm_q a clock after
  output logic        dm_v,
  input  logic        dm_rdy,
  output logic        dm_we,
  output logic        dm_i,
  output logic [10:0] dm_a,
  output logic [31:0] dm_d,
  input  logic [31:0] dm_q,
  // the accelerator's write, 16 bits, held till aw_rdy. it waits for the end of a DMA
  input  logic        aw,
  input  logic [1:0]  aw_a,
  input  logic [15:0] aw_d,
  output logic        aw_rdy,
  // the port: rd, wr held till rdy (wr: each beat's), a from the end of guest RAM, n beats. ar: the accelerator's address
  // instead of a
  output logic        rd,
  output logic        wr,
  output logic        ar /*verilator public_flat_rd*/,
  input  logic        rdy,
  output logic [25:3] a,
  output logic [7:0]  n,
  output logic [63:0] wd,
  output logic [7:0]  be,
  input  logic        rv,
  input  logic [63:0] rq,
  output logic        last     // beat of n
);
  typedef enum logic [3:0] { M_IDLE, M_S1, M_S2, M_S3, M_S4, M_NEXT, M_SUB, M_SET, M_REQ, M_RD, M_MOVE, M_LOAD, M_WR, M_AW, M_AQ } m_t;
  m_t          s /*verilator public_flat_rd*/;
  logic [25:2] x, xo;          // words from the end of guest RAM: a beat's
  logic [10:0] at /*verilator public_flat_rd*/;
  logic [7:0]  c;              // words of this burst
  logic [13:0] left;
  logic [8:0]  p, pn, lp, e /*verilator public_flat_rd*/;   // places in the buffer (words): the DSP side's, from the end
                               // down, the end
  logic [7:0]  k, k1, kw;      // the port's (beats), the one after it, the one of a write to read
  logic        dir, im, pv, lw, mv, ov, ovq, big, fin, rs;
  logic [31:0] bh, bl;
  assign busy = s != M_IDLE && !ar;
  assign su   = go || s == M_S1 || s == M_S2 || s == M_S3;
  assign su_a = s == M_IDLE ? 8'hCE : s == M_S1 ? 8'hCF : s == M_S2 ? 8'hCD : 8'hC9;
  assign ov   = !x[25] || (!x[24] && !x[23]);
  assign n    = e[8:1] + 8'(e[0]);
  assign a    = x[25:3];
  assign rd   = s == M_REQ;
  assign wr   = s == M_WR;
  assign last = k == n - 8'd1;
  // rdy and rv come from the port late: they pick or enable, nothing is added up behind them
  assign k1   = k + 8'd1;
  assign kw   = wr && rdy ? k1 : k;
  assign mv   = dm_v && dm_rdy;
  assign pn   = p - 9'(mv || rs);
  assign fin  = p == (s == M_LOAD ? {8'h0, x[2]} : {9{!x[2]}});

  logic [15:0] as;
  assign as     = {aw_d[7:0], aw_d[15:8]};
  assign aw_rdy = ar && wr && rdy;
  assign be     = ar ? 8'h03 << {aw_a, 1'b0} : {{4{!(last && e[0]) && !ov}}, {4{!(k == '0 && x[2]) && !ov}}};
  crl_dsp_ram #(.W(33), .D(256)) u_rh (.clk, .we(rv), .wa(k), .wd({ov, rq[63:32]}), .re(1'b1), .ra(pn[8:1]), .rd({ovq, bh}));
  crl_dsp_ram #(.W(32), .D(256)) u_rl (.clk, .we(rv), .wa(k), .wd(rq[31:0]), .re(1'b1), .ra(pn[8:1]), .rd(bl));
  crl_dsp_ram #(.W(32), .D(256)) u_wh (.clk, .we(s == M_AW || (lw && lp[0])), .wa(lp[8:1]), .wd(ar ? {as, as} : dm_q), .re(1'b1), .ra(kw), .rd(wd[63:32]));
  crl_dsp_ram #(.W(32), .D(256)) u_wl (.clk, .we(s == M_AW || (lw && !lp[0])), .wa(lp[8:1]), .wd(ar ? {as, as} : dm_q), .re(1'b1), .ra(kw), .rd(wd[31:0]));
  logic act, lz;
  assign lz   = left == '0;
  assign dp_v = act && !lz;
  assign dp_a = at[10:3];
  assign dm_v  = pv || (s == M_LOAD && !fin);
  assign dm_we = !dir;
  assign dm_i  = im;
  assign dm_a  = at;
  assign dm_d  = (p[0] ? bh : bl) & {32{!ovq}};

  assign xo  = s == M_NEXT ? {15'h7FFF, ~n, 1'b1} : s == M_SUB || s == M_S4 ? {16'hFFFF, ~c} : {23'h0, s != M_S3};
  assign big = left[13:8] != '0;
  always_ff @(posedge clk) begin
    if (s == M_S3 || s == M_S4 || s == M_NEXT || s == M_SUB || rv || (wr && rdy)) x <= x + xo + 1'b1;
    if (mv) at <= at + 1'b1;
    if (mv) left <= left - 1'b1;
    p  <= pn;
    if (rv || (wr && rdy)) k <= k1;
    rs <= s == M_REQ && rdy;   // in M_RD's first clock: p is looked at from M_MOVE on
    pv <= s == M_MOVE && pn != {9{!x[2]}};
    lw <= mv && dir;
    if (mv) lp <= pn;
    unique case (s)
      M_IDLE: begin
        k  <= '0;
        lp <= '0;
        if (go) begin
          left <= len;
          s    <= len == '0 ? M_IDLE : M_S1;
        end else if (aw) begin
          ar <= 1'b1;
          e  <= 9'd2;
          s  <= M_AW;
        end
      end
      M_S1: begin x[25:16] <= ~{su_q[9], su_q[8] || boot, su_q[7:0]}; s <= M_S2; end
      M_S2: begin x[15:2] <= ~su_q[15:2]; s <= M_S3; end
      // x back to this burst's first, then down by the next one's words
      M_S3: begin
        at <= su_q[11:1];
        c  <= big ? 8'd254 : left[7:0];
        s  <= M_S4;
      end
      M_S4: begin
        {im, dir} <= {su_q[1] || boot, su_q[0]};
        act <= !(su_q[1] || boot);
        {dp_w, dp_e} <= {1'b0, at[10:3]} + {left[13:11] != '0, left[10:3]} + 9'd1;
        s   <= M_SET;
      end
      M_NEXT: begin
        c <= big ? 8'd254 : left[7:0];
        s <= lz ? M_IDLE : M_SUB;
        if (lz) act <= 1'b0;
      end
      M_SUB: s <= M_SET;
      M_SET: begin
        k <= '0;
        p <= {1'b0, c} + 9'(x[2]);
        e <= {1'b0, c} + 9'(x[2]);
        s <= dir ? M_LOAD : M_REQ;
      end
      M_REQ: if (rdy) s <= M_RD;
      M_RD: if (rv && last) s <= M_MOVE;
      M_MOVE: if (fin) s <= M_NEXT;
      M_LOAD: if (fin && !lw) s <= M_WR;
      M_WR: if (rdy && last) begin
        ar <= 1'b0;
        s  <= ar ? M_IDLE : M_NEXT;
      end
      M_AW: s <= M_AQ;
      M_AQ: s <= M_WR;
      default: s <= M_IDLE;
    endcase
    if (rst) begin
      s   <= M_IDLE;
      ar  <= 1'b0;
      pv  <= 1'b0;
      act <= 1'b0;
      lw  <= 1'b0;
      dir <= 1'b0;
      rs  <= 1'b0;
    end
  end
`ifndef SYNTHESIS
  always_ff @(posedge clk) if (!rst && rs && s != M_RD) $error("crl_dsp_dma: the buffer's place moves outside of M_RD");
`endif
endmodule
