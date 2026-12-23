// crl_dsp_io: the hardware registers 0xFF00-0xFFFF (docs/hw/DSP.md), the DMA, the mailboxes and control register the CPU
// side sees, reset and boot. What the DSP writes is kept in a block RAM and read back from there; only what something
// uses all the time has registers of its own. A read takes 2 clocks (rd_go, then rd_ok w/ rd_d), one of ACDSAMP is over in
// its first when there is a sample. Writes come from W, one a clock. busy: hold every access back; the caller also keeps an access
// behind a write of YN2, DSBL or ACDRAW until that is through W.
module crl_dsp_io (
  input  logic        clk,
  input  logic        rst,
  // CPU side: 16 bit registers, h_a: 0 1 mail to the DSP, 2 3 mail from it (h_re of 3 takes it), 5 CSR
  input  logic        h_we,
  input  logic        h_re,
  input  logic [2:0]  h_a,
  input  logic [15:0] h_d,
  output logic [15:0] h_q,      // combinational
  output logic        h_irq,    // the DSP's interrupt, enabled
  // the core
  output logic        c_rst,
  output logic [15:0] c_boot,
  output logic        c_run,
  input  logic        c_halt,
  input  logic        ie,
  output logic [7:0]  x_set,
  // the DSP's accesses
  input  logic        rd_go,
  input  logic [7:0]  rd_n,    // rd_a a clock before rd_go
  input  logic [7:0]  rd_a,
  output logic        rd_ok,
  output logic [15:0] rd_d,
  output logic        samp_ok, // ACDSAMP's: earlier
  output logic [15:0] samp,
  input  logic        w_v,
  input  logic [7:0]  w_a,
  input  logic [15:0] w_d,
  output logic        busy,
  // data and instruction memory, a pair of words
  output logic        dm_v,
  input  logic        dm_rdy,
  output logic        dm_we,
  output logic        dm_i,
  output logic [10:0] dm_a,
  output logic [31:0] dm_d,
  input  logic [31:0] dm_q,
  // main memory: bursts of up to 8 words of 32 bits, bits 31:16 first, that don't cross 32 bytes
  output logic        mm_v,
  input  logic        mm_rdy,
  output logic        mm_we,
  output logic [25:2] mm_a,
  output logic [3:0]  mm_n,
  output logic        mm_wv,
  input  logic        mm_wrdy,
  output logic [31:0] mm_wd,
  input  logic        mm_rv,
  output logic        mm_rrdy,
  input  logic [31:0] mm_rd,
  // aram
  input  logic        ar_inv,
  output logic        ar_v,
  input  logic        ar_rdy,
  output logic        ar_we,
  output logic [22:0] ar_a,
  output logic [15:0] ar_d,
  input  logic        ar_rv,
  input  logic [31:0] ar_q
);
  // CPU side
  logic        c_v /*verilator public_flat_rw*/, d_v /*verilator public_flat_rw*/, hlt /*verilator public_flat_rw*/, bootrom, di /*verilator public_flat_rw*/, dimsk, res, hw_csr;
  logic [31:0] cm /*verilator public_flat_rw*/, dmb /*verilator public_flat_rw*/;
  logic        take;
  typedef enum logic [2:0] { B_WAIT, B_CLR, B_HALT, B_DMA, B_DMAW, B_RUN } b_t;
  b_t          bs /*verilator public_flat_rw*/;
  logic [7:0]  bc;
  assign hw_csr = h_we && h_a == 3'd5;
  assign res    = hw_csr && h_d[0];
  assign h_irq  = di && dimsk;
  always_comb
    unique case (h_a)
      3'd0: h_q = {c_v, cm[30:16]};
      3'd1: h_q = cm[15:0];
      3'd2: h_q = {d_v, dmb[30:16]};
      3'd3: h_q = dmb[15:0];
      default: h_q = {4'h0, bootrom, 2'b00, dimsk, di, 4'h0, hlt, 1'b0, bs == B_WAIT || bs == B_CLR};
    endcase
  assign c_rst  = bs != B_RUN;
  assign c_boot = {bootrom, 15'h0};
  assign c_run  = !hlt;

  // the registers' RAM
  logic        sw, a_re, m_re, stored;
  logic [7:0]  s_a, a_a, m_a;
  logic [15:0] s_q, sm;
  always_comb begin
    sm     = 16'hFFFF;
    stored = 1'b1;
    unique case (w_a)
      8'hC9: sm = 16'h0003;
      8'hD1: sm = 16'h003F;
      8'hD4, 8'hD6: sm = 16'h07FF;
      8'hD8: sm = 16'h87FF;
      8'hDA: sm = 16'h007F;
      8'hEF: sm = 16'h0001;
      8'hD3, 8'hDD, 8'hFB, 8'hFE, 8'hFF: stored = 1'b0;
      default: ;
    endcase
  end
  assign sw   = bs == B_CLR || (w_v && stored);
  assign s_a  = m_re ? m_a : a_re ? a_a : rd_n;
  crl_dsp_ram #(.W(16), .D(256)) u_sh (.clk, .we(sw), .wa(bs == B_CLR ? bc : w_a), .wd(bs == B_CLR ? 16'h0 : w_d & sm),
    .re(1'b1), .ra(s_a), .rd(s_q));

  // reads
  logic        g_s, g_r, a_ok, a_busy, a_idle, m_busy;
  logic [15:0] a_d, y1, y2;
  logic [27:0] ca;
  logic [6:0]  ps;
  logic [5:3]  ax;
  assign g_s = rd_go && rd_a == 8'hDD;
  assign g_r = rd_go && rd_a == 8'hD3;
  always_ff @(posedge clk) begin
    rd_ok <= (rd_go && !g_s && !g_r) || a_ok;
    if (a_ok) rd_d <= a_d;
    else
      unique case (rd_a)
        8'hC9: rd_d <= {13'h0, m_busy, s_q[1:0]};
        8'hCB: rd_d <= m_busy ? s_q : 16'h0;
        8'hD8: rd_d <= {ca[27], 4'h0, ca[26:16]};
        8'hD9: rd_d <= ca[15:0];
        8'hDA: rd_d <= {9'h0, ps};
        8'hDB: rd_d <= y1;
        8'hDC: rd_d <= y2;
        8'hFC: rd_d <= {d_v, s_q[14:0]};
        8'hFE: rd_d <= {c_v, cm[30:16]};
        8'hFF: rd_d <= cm[15:0];
        default: rd_d <= s_q;
      endcase
    if (rst) begin
      rd_ok <= 1'b0;
    end
  end
  assign take = rd_go && rd_a == 8'hFF;

  crl_dsp_acc u_acc (.clk, .rst(rst || bs == B_CLR), .w_v, .w_a, .w_d, .g_samp(g_s), .g_raw(g_r), .samp_ok, .samp, .raw_ok(a_ok), .raw(a_d), .busy(a_busy),
    .x(ax), .acca(ca), .yn1(y1), .yn2(y2), .ps, .s_re(a_re), .s_a(a_a), .s_q, .inv(ar_inv), .ar_v, .ar_rdy, .ar_we, .ar_a, .ar_d,
    .ar_rv, .ar_q, .ar_idle(a_idle));
  assign x_set = {hw_csr && h_d[1] && !h_d[0] && bs == B_RUN && !h_d[2], 1'b0, ax & {3{ie}}, 3'b000};

  // dma: words of 32 bits. req: asked for, mov: moved on the DSP's side, out: given to main memory
  typedef enum logic [2:0] { M_IDLE, M_S0, M_S1, M_S2, M_S3, M_S4, M_RUN } m_t;
  m_t          ms /*verilator public_flat_rd*/;
  logic [25:2] ma;
  logic [10:0] at;
  logic [13:0] req, mov, wou;
  logic [4:0]  fill;       // words of the fifo that are spoken for
  logic        dir, im, rq, mv, f_push, f_v, f_full, start;
  logic [3:0]  bn;
  logic [31:0] f_q;
  assign start  = w_v && w_a == 8'hCB;
  assign m_busy = ms != M_IDLE;
  assign m_re   = ms == M_S0 || ms == M_S1 || ms == M_S2 || ms == M_S3;
  always_comb
    unique case (ms)
      M_S0: m_a = 8'hCE;
      M_S1: m_a = 8'hCF;
      M_S2: m_a = 8'hCD;
      default: m_a = 8'hC9;
    endcase
  assign busy = a_busy || (m_busy && ms != M_RUN) || start;
  assign bn    = 4'd8 - {1'b0, ma[4:2]};
  assign mm_v  = ms == M_RUN && req != 0;
  assign mm_we = dir;
  assign mm_a  = ma;
  assign mm_n  = req < {10'h0, bn} ? req[3:0] : bn;
  assign rq    = mm_v && mm_rdy;
  assign dm_v  = ms == M_RUN && mov != 0 && (dir ? !fill[4] : f_v);
  assign dm_we = !dir;
  assign dm_i  = im;
  assign dm_a  = at;
  assign dm_d  = f_q;
  assign mv    = dm_v && dm_rdy;
  // one fifo both ways
  logic [31:0] f_d;
  logic        f_pop;
  assign f_d     = dir ? dm_q : mm_rd;
  assign mm_rrdy = !dir && !f_full;
  assign mm_wv   = dir && f_v;
  assign mm_wd   = f_q;
  assign f_pop   = dir ? mm_wv && mm_wrdy : mv;
  crl_fifo #(.W(32), .LG(4)) u_f (.clk, .rst(rst || ms == M_IDLE), .push(dir ? f_push : mm_rv), .d(f_d), .full(f_full),
    .pop(f_pop), .v(f_v), .q(f_q));
  always_ff @(posedge clk) begin
    f_push <= dir && mv;
    if (rq) begin
      ma  <= ma + 24'(mm_n);
      req <= req - 14'(mm_n);
    end
    if (mv) begin
      at  <= at + 1'b1;
      mov <= mov - 1'b1;
    end
    fill <= fill + 5'(dir && mv) - 5'(dir && f_pop);
    if (dir && f_pop) wou <= wou - 1'b1;
    unique case (ms)
      M_IDLE: begin
        fill <= '0;
        if (start) begin
          ms  <= M_S0;
          req <= w_d[15:2];
          mov <= w_d[15:2];
          wou <= w_d[15:2];
        end
        if (bs == B_DMA) begin
          ms  <= M_RUN;
          ma  <= 24'h400000;
          at  <= '0;
          req <= 14'd256;
          mov <= 14'd256;
          dir <= 1'b0;
          im  <= 1'b1;
        end
      end
      M_S0: ms <= M_S1;
      M_S1: begin ma[25:16] <= s_q[9:0]; ms <= M_S2; end
      M_S2: begin ma[15:2] <= s_q[15:2]; ms <= M_S3; end
      M_S3: begin at <= s_q[11:1]; ms <= M_S4; end
      M_S4: begin {im, dir} <= s_q[1:0]; ms <= M_RUN; end
      default: if (mov == 0 && (!dir || wou == 0)) ms <= M_IDLE;
    endcase
    if (rst) begin
      ms     <= M_IDLE;
      f_push <= 1'b0;
      dir    <= 1'b0;
    end
  end

  always_ff @(posedge clk) begin
    if (h_we && h_a == 3'd0) cm[31:16] <= h_d;
    if (h_we && h_a == 3'd1) cm[15:0] <= h_d;
    if (h_we && h_a == 3'd1) c_v <= 1'b1;
    else if (take) c_v <= 1'b0;
    if (w_v && w_a == 8'hFC) dmb[31:16] <= w_d;
    if (w_v && w_a == 8'hFD) dmb[15:0] <= w_d;
    if (w_v && w_a == 8'hFD) d_v <= 1'b1;
    else if (h_re && h_a == 3'd3) d_v <= 1'b0;
    if (c_halt) hlt <= 1'b1;
    if (hw_csr) begin
      hlt     <= h_d[2];
      dimsk   <= h_d[8];
      bootrom <= h_d[11];
      if (h_d[7]) di <= 1'b0;
    end
    if (w_v && w_a == 8'hFB && w_d[0]) di <= 1'b1;
    // reset: what is on its way to and from memory comes to its end first
    bc <= bs == B_CLR ? bc + 1'b1 : 8'd0;
    unique case (bs)
      B_WAIT: if (!m_busy && a_idle) bs <= B_CLR;
      B_CLR: if (bc == 8'hFF) bs <= B_HALT;
      B_HALT: if (!hlt) bs <= bootrom ? B_RUN : B_DMA;
      B_DMA: bs <= B_DMAW;
      B_DMAW: if (!m_busy) bs <= B_RUN;
      default: ;
    endcase
    if (res) begin
      bs  <= B_WAIT;
      c_v <= 1'b0;
      d_v <= 1'b0;
    end
    if (rst) begin
      bs      <= B_WAIT;
      cm      <= '0;
      dmb     <= '0;
      c_v     <= 1'b0;
      d_v     <= 1'b0;
      di      <= 1'b0;
      dimsk   <= 1'b0;
      hlt     <= 1'b1;
      bootrom <= 1'b1;
    end
  end
endmodule
