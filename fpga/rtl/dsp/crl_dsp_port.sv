// crl_dsp_port: the DSP's one memory port, 64 bits, an F2SDRAM port's rules (docs/fpga/BOARD.md 6.2): a command stays as it is
// till mem_wait is low, a write's beats follow each other, never 0 beats. DMA and accelerator writes (d_*) and the
// cache's lines (c_*, first) share it; each has one read at most on its way and the data comes in their order. The read data
// and its valid are registered first (the F2SDRAM block is far, its outputs late): nothing is behind them, they can't be held.
module crl_dsp_port #(
  parameter logic [31:0] GUEST_TOP = 32'h35800000,  // a multiple of 8 MB
  parameter logic [31:0] ARAM_BASE = 32'h33000000   // of 16 MB
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        d_rd,
  input  logic        d_wr,
  input  logic        d_ar,
  output logic        d_rdy,
  input  logic [25:3] d_a,
  input  logic [22:2] d_aa,
  input  logic [7:0]  d_n,
  input  logic        d_last,
  output logic        d_rv,
  input  logic        c_rd,
  output logic        c_rdy,
  input  logic [17:0] c_a,
  output logic        c_rv,
  output logic [31:3] mem_a,
  output logic [7:0]  mem_n,
  output logic        mem_rd,
  output logic        mem_wr,
  input  logic        mem_wait,
  input  logic        mem_rv,
  input  logic [63:0] mem_q,
  output logic [63:0] rq,         // w/ d_rv, c_rv
  output logic        mem_last    // a read's last beat, a clock after the port gave it
);
  logic       sc, lc, ld, od, oc, fc, fl;
  logic       rvq;
  logic [2:0] cb;
  assign sc     = lc || (c_rd && !ld);
  assign mem_rd = sc ? c_rd : d_rd;
  assign mem_wr = !sc && d_wr;
  assign mem_n  = sc ? 8'd8 : d_n;
  assign mem_a  = sc ? {ARAM_BASE[31:24], c_a, 3'b000} : d_ar ? {ARAM_BASE[31:24], d_aa} : {GUEST_TOP[31:23] + {6'h3F, d_a[25:23]}, d_a[22:3]};
  assign d_rdy  = !sc && !mem_wait;
  assign c_rdy  = sc && !mem_wait;
  assign d_rv   = rvq && !fc;
  assign c_rv   = rvq && fc;
  assign mem_last = fl;
  assign fl     = rvq && (fc ? cb == 3'd7 : d_last);
  always_ff @(posedge clk) begin
    rvq <= mem_rv;
    rq  <= mem_q;
    lc  <= sc && c_rd && mem_wait;
    ld  <= !sc && (d_rd || d_wr) && (mem_wait || (d_wr && !d_last));
    if (d_rd && d_rdy) od <= 1'b1;
    else if (fl && !fc) od <= 1'b0;
    if (c_rd && c_rdy) oc <= 1'b1;
    else if (fl && fc) oc <= 1'b0;
    if (fl) fc <= !fc;
    else if (!od && !oc) fc <= sc;
    if (c_rv) cb <= cb + 1'b1;
    if (rst) begin
      rvq <= 1'b0;
      lc  <= 1'b0;
      ld  <= 1'b0;
      od  <= 1'b0;
      oc  <= 1'b0;
      cb  <= '0;
    end
  end
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && rvq && !(fc ? oc : od)) $error("crl_dsp_port: read data that nobody asked for");
`endif
endmodule
