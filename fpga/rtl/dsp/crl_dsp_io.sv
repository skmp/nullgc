// crl_dsp_io: the hardware registers 0xFF00-0xFFFF (docs/hw/DSP.md), the DMA, the mailboxes and control register the CPU
// side sees, reset and boot. What the DSP writes is kept in a block RAM and read back from there; only what something
// uses all the time has registers of its own. A read takes 2 clocks (rd_go, then rd_ok w/ rd_d), one of ACDSAMP is over in
// its first when there is a sample. Writes come from W, one a clock. busy: hold every access back; the caller also keeps an access
// behind a write of YN2, DSBL or ACDRAW until that is through W.
module crl_dsp_io #(
  parameter int          SETS = 16,
  parameter logic [31:0] GUEST_TOP = 32'h35800000,
  parameter logic [31:0] ARAM_BASE = 32'h33000000
) (
  input  logic        clk,
  input  logic        rst,
  // CPU side: 16 bit registers, h_a: 0 1 mail to the DSP, 2 3 mail from it (h_re of 3 takes it), 5 CSR
  input  logic        h_we,
  input  logic        h_re,
  input  logic [2:0]  h_a,
  input  logic [15:0] h_d,
  output logic [15:0] h_q,      // h_a's, a clock later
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
  output logic        acc_end, // a sample read may raise an exception
  input  logic        w_v,
  input  logic [7:0]  w_a,
  input  logic [15:0] w_d,
  output logic        busy,
  output logic        m_busy,  // a DMA
  output logic        dp_v,
  output logic [7:0]  dp_a,
  output logic [7:0]  dp_e,
  output logic        dp_w,
  // data and instruction memory, a pair of words
  output logic        dm_v,
  input  logic        dm_rdy,
  output logic        dm_we,
  output logic        dm_i,
  output logic [10:0] dm_a,
  output logic [31:0] dm_d,
  input  logic [31:0] dm_q,
  // aram lines that others wrote go out of the cache (crl_dsp_cache)
  input  logic        iv,
  output logic        iv_rdy,
  input  logic [17:0] iv_a,
  input  logic [7:0]  iv_n,
  // memory (crl_dsp_port)
  output logic [31:3] mem_a,
  output logic [7:0]  mem_n,
  output logic        mem_rd,
  output logic        mem_wr,
  output logic [63:0] mem_wd,
  output logic [7:0]  mem_be,
  input  logic        mem_wait,
  input  logic        mem_rv,
  input  logic [63:0] mem_q,
  output logic        mem_last,
  // for the CPU side and the counters: a register read that found no mail (or the DSP's not taken yet), running, a DMA, the reset or
  // boot is still going on, the interrupt (before its mask), halted, a mail from the DSP, one to it
  output logic [7:0]  st
);
  // CPU side
  logic        c_v /*verilator public_flat_rw*/, d_v /*verilator public_flat_rw*/, hlt /*verilator public_flat_rw*/, bootrom, di /*verilator public_flat_rw*/, dimsk, res, hw_csr;
  // the mails: the CPU's w/ a copy for each reader, the DSP's
  logic [15:0] cq, cd, dq;
  logic [2:0]  hq;
  crl_dsp_ram #(.W(16), .D(256)) u_cc (.clk, .we(h_we && h_a[2:1] == 2'd0), .wa({7'h0, h_a[0]}), .wd(h_d), .re(1'b1), .ra({7'h0, h_a[0]}), .rd(cq));
  crl_dsp_ram #(.W(16), .D(256)) u_cd (.clk, .we(h_we && h_a[2:1] == 2'd0), .wa({7'h0, h_a[0]}), .wd(h_d), .re(1'b1), .ra({7'h0, rd_n[0]}), .rd(cd));
  crl_dsp_ram #(.W(16), .D(256)) u_dc (.clk, .we(w_v && w_a[7:1] == 7'h7E), .wa({7'h0, w_a[0]}), .wd(w_d), .re(1'b1), .ra({7'h0, h_a[0]}), .rd(dq));
  always_ff @(posedge clk) hq <= h_a;
  logic        take;
  typedef enum logic [2:0] { B_WAIT, B_CLR, B_HALT, B_DMA, B_DMAW, B_RUN } b_t;
  b_t          bs /*verilator public_flat_rw*/;
  logic [7:0]  bc;
  assign hw_csr = h_we && h_a == 3'd5;
  assign res    = hw_csr && h_d[0];
  assign h_irq  = di && dimsk;
  always_comb
    unique case (hq)
      3'd0: h_q = {c_v, cq[14:0]};
      3'd1: h_q = cq;
      3'd2: h_q = {d_v, dq[14:0]};
      3'd3: h_q = dq;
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
  logic        g_s, g_r, a_ok, a_busy, a_idle;
  logic [15:0] a_d, y1, y2;
  logic [27:0] ca;
  logic [6:0]  ps;
  logic [5:3]  ax;
  logic [63:0] rq;      // the port's read data, registered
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
        8'hFE: rd_d <= {c_v, cd[14:0]};
        8'hFF: rd_d <= cd;
        default: rd_d <= s_q;
      endcase
    if (rst) begin
      rd_ok <= 1'b0;
    end
  end
  assign take = rd_go && rd_a == 8'hFF;

  crl_dsp_acc #(.SETS(SETS)) u_acc (.clk, .rst(rst || bs == B_CLR), .w_v, .w_a, .w_d, .g_samp(g_s), .g_raw(g_r), .samp_ok, .samp, .at_end(acc_end), .raw_ok(a_ok), .raw(a_d), .busy(a_busy),
    .x(ax), .acca(ca), .yn1(y1), .yn2(y2), .ps, .s_re(a_re), .s_a(a_a), .s_q, .iv, .iv_rdy, .iv_a, .iv_n, .c_rd, .c_rdy,
    .c_a, .c_rv, .rq, .ar_v, .ar_rdy, .ar_a, .ar_d, .ar_idle(a_idle));
  assign x_set = {hw_csr && h_d[1] && !h_d[0] && bs == B_RUN && !h_d[2], 1'b0, ax & {3{ie}}, 3'b000};

  logic        start, m_boot, d_rd, d_wr, d_ar, d_rdy, d_last, d_rv, c_rd, c_rdy, c_rv, ar_v, ar_rdy;
  logic [25:3] d_a;
  logic [7:0]  d_n;
  logic [17:0] c_a;
  logic [22:0] ar_a;
  logic [15:0] ar_d;
  assign start  = w_v && w_a == 8'hCB;
  assign m_boot = bs == B_DMA || bs == B_DMAW;
  assign busy   = a_busy || m_re || start;
  crl_dsp_dma u_dma (.clk, .rst, .go(start || bs == B_DMA), .boot(m_boot), .len(m_boot ? 14'd256 : w_d[15:2]), .su(m_re), .su_a(m_a), .su_q(s_q),
    .busy(m_busy), .dp_v, .dp_a, .dp_e, .dp_w, .dm_v, .dm_rdy, .dm_we, .dm_i, .dm_a, .dm_d, .dm_q, .aw(ar_v), .aw_a(ar_a[1:0]), .aw_d(ar_d), .aw_rdy(ar_rdy), .rd(d_rd),
    .wr(d_wr), .ar(d_ar), .rdy(d_rdy), .a(d_a), .n(d_n), .wd(mem_wd), .be(mem_be), .rv(d_rv), .rq, .last(d_last));
  crl_dsp_port #(.GUEST_TOP(GUEST_TOP), .ARAM_BASE(ARAM_BASE)) u_port (.clk, .rst, .d_rd, .d_wr, .d_ar, .d_rdy, .d_a, .d_aa(ar_a[22:2]), .d_n,
    .d_last, .d_rv, .c_rd, .c_rdy, .c_a, .c_rv, .mem_a, .mem_n, .mem_rd, .mem_wr, .mem_wait, .mem_rv, .mem_q, .rq, .mem_last);

  logic poll;
  assign poll = rd_go && ((rd_a == 8'hFE && !c_v) || (rd_a == 8'hFC && d_v));
  assign st   = {poll, bs == B_RUN && !hlt, m_busy, bs != B_RUN && bs != B_HALT, di, hlt, d_v, c_v};

  always_ff @(posedge clk) begin
    if (h_we && h_a == 3'd1) c_v <= 1'b1;
    else if (take) c_v <= 1'b0;
    if (w_v && w_a == 8'hFD) d_v <= 1'b1;
    else if (h_re && h_a == 3'd3) d_v <= 1'b0;
    if (c_halt) hlt <= 1'b1;
    if (hw_csr) begin
      hlt     <= h_d[2];
      dimsk   <= h_d[8];
      bootrom <= h_d[11];
      if (h_d[7]) di <= 1'b0;
    end
    if (h_we && h_a == 3'd3) di <= 1'b0;   // the interrupt alone: a CSR write sets HALT too
    if (w_v && w_a == 8'hFB && w_d[0]) di <= 1'b1;
    // reset: what is on its way to and from memory comes to its end first
    bc <= bs == B_CLR ? bc + 1'b1 : 8'd0;
    unique case (bs)
      B_WAIT: if (a_idle) bs <= B_CLR;
      B_CLR: if (bc == 8'hFF && !m_busy) bs <= B_HALT;   // one may have started right at the reset
      B_HALT: if (!hlt) bs <= bootrom ? B_RUN : B_DMA;
      B_DMA: bs <= B_DMAW;
      B_DMAW: if (!m_busy) bs <= B_RUN;
      default: ;
    endcase
    if (bs == B_CLR) d_v <= 1'b0;   // one that was in the pipeline at the reset
    if (res) begin
      bs  <= B_WAIT;
      c_v <= 1'b0;
      d_v <= 1'b0;
    end
    if (rst) begin
      bs      <= B_WAIT;
      c_v     <= 1'b0;
      d_v     <= 1'b0;
      di      <= 1'b0;
      dimsk   <= 1'b0;
      hlt     <= 1'b1;
      bootrom <= 1'b1;
    end
  end
endmodule
