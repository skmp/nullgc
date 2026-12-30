// crl_dsp_top: crl_dsp, the counters (crl_dsp_cnt) and the CPU side's clock crossing: what an integration instantiates (docs/fpga/DSP.md 6). rst is
// of clk, h_rst of h_clk: both sides are reset together, and not while a memory command waits or a read is on its way
// (a terminator as crl_de10_term takes care of that; the control register's reset needs none).
module crl_dsp_top #(
  parameter int          SETS = 16,
  parameter logic [31:0] GUEST_TOP = 32'h35800000,
  parameter logic [31:0] ARAM_BASE = 32'h33000000
) (
  input  logic        h_clk,
  input  logic        h_rst,
  input  logic        h_v,
  input  logic        h_we,
  input  logic [3:0]  h_a,
  input  logic [31:0] h_d,
  output logic        h_ack,
  output logic [31:0] h_q,
  output logic        h_irq,
  output logic [7:0]  h_st,       // 0 a mail to the DSP waits, 1 one from it, 2 halted, 3 its interrupt, 4 in reset, 5 a DMA, 6 idle, 7 running
  input  logic        clk,
  input  logic        rst,
  output logic [31:3] mem_a,
  output logic [7:0]  mem_n,
  output logic        mem_rd,
  output logic        mem_wr,
  output logic [63:0] mem_wd,
  output logic [7:0]  mem_be,
  input  logic        mem_wait,
  input  logic        mem_rv,
  input  logic [63:0] mem_q
);
  logic        we, re, ld_we, iv, iv_rdy, irq, last, idle, c_rd, c_rdy, c_clr, c_dl;
  logic [7:0]  st;
  logic [3:0]  sq;       // the ones that are logic: a register before the crossing
  logic [31:0] c_q;
  logic [2:0]  a /*verilator public_flat_rd*/;
  logic [15:0] q;
  logic [31:0] d /*verilator public_flat_rd*/;
  always_ff @(posedge clk) sq <= {st[6], idle, st[5:4]};
  crl_dsp_cdc u_cdc (.h_clk, .h_rst, .h_v, .h_we, .h_a, .h_d, .h_ack, .h_q, .h_irq, .h_st, .clk, .rst, .we, .re, .ld_we, .iv, .iv_rdy, .a, .d, .q, .irq,
    .st({sq, st[3:0]}), .c_rd, .c_rdy, .c_q, .c_clr, .c_dl);
  crl_dsp #(.SETS(SETS), .GUEST_TOP(GUEST_TOP), .ARAM_BASE(ARAM_BASE)) u_dsp (.clk, .rst, .h_we(we), .h_re(re), .h_a(a), .h_d(d[15:0]), .h_q(q),
    .h_irq(irq), .ld_we, .ld_c(d[28]), .ld_a(d[27:16]), .ld_d(d[15:0]), .iv, .iv_rdy, .iv_a(d[17:0]), .iv_n(d[31:24]), .mem_a, .mem_n,
    .mem_rd, .mem_wr, .mem_wd, .mem_be, .mem_wait, .mem_rv, .mem_q, .mem_last(last), .st);
  // what the port did, a clock old: its ready and valid are late, the counting is long (last is that old already)
  logic        n_rd, n_wait, n_rv, n_wr;
  always_ff @(posedge clk) begin
    n_rd   <= !rst && mem_rd && !mem_wait;
    n_wait <= !rst && (mem_rd || mem_wr) && mem_wait;
    n_rv   <= !rst && mem_rv;
    n_wr   <= !rst && mem_wr && !mem_wait;
  end
  crl_dsp_cnt u_cnt (.clk, .rst, .i_rd(n_rd), .i_wait(n_wait), .i_rv(n_rv), .i_last(last), .i_wr(n_wr),
    .i_run(st[6]), .i_poll(st[7]), .idle, .clr(c_clr), .dl_we(c_dl), .dl_d(d[9:0]), .c_rd, .c_a(d[4:0]), .c_rdy, .c_q);
endmodule
