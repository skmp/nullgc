// crl_board_cstub: crl_core's ports (docs/fpga/RTL.md 6.16) w/ a register stub behind them, for crl_board's
// CORE_STUB (synthesis: results/board.txt is the board alone; board_sim: the bench's core). Every output is a
// register fed by the inputs:
//   register port: wait states and a read latency from a 16-bit LFSR (a clock each: 25% waits, the data 1 or more
//   clocks after the read was taken); a write stores rg_wd in e; a read returns e ^ {4 {rg_a}}. CTRL (0x008: bit 2
//   GUEST_FWD, bit 4 IRQ_EN), IRQ_STATUS (0x028, plain RW here), IRQ_MASK (0x02C) and GUEST_TOP (0x030) are kept
//   too: irq = |(IRQ_STATUS & IRQ_MASK) && IRQ_EN, guest_top and guest_fwd to the VI.
//   memory: the VI master (vi_*) onto the F2SDRAM port (av_*) through a command register (a read every other clock
//   at most), its beats back a clock later; no writes.
module crl_board_cstub (
  input  logic         clk,
  input  logic         rst,
  input  logic [7:0]   rg_a,
  input  logic         rg_rd,
  input  logic         rg_wr,
  input  logic [31:0]  rg_wd,
  output logic         rg_wait,
  output logic         rg_rdv,
  output logic [31:0]  rg_rd_d,
  output logic         irq,
  output logic [27:0]  av_a,
  output logic [7:0]   av_n,
  output logic         av_rd,
  output logic         av_wr,
  output logic [127:0] av_wd,
  output logic [15:0]  av_be,
  input  logic         av_wait,
  input  logic         av_rv,
  input  logic [127:0] av_rd_d,
  input  logic         vi_rd,
  input  logic [31:0]  vi_a,
  input  logic [7:0]   vi_n,
  output logic         vi_wait,
  output logic         vi_rv,
  output logic [127:0] vi_d,
  output logic [31:0]  guest_top,
  output logic         guest_fwd,
  output logic         dbg_ev_v,
  output logic [7:0]   dbg_ev_op,
  output logic         dbg_ev_end
);
  logic [15:0] lf;
  logic [31:0] e, ist, imk;
  logic        ien, pend;
  logic [7:0]  pa;
  assign av_wr      = 1'b0;
  assign av_wd      = '0;
  assign av_be      = '0;
  assign dbg_ev_v   = 1'b0;
  assign dbg_ev_op  = '0;
  assign dbg_ev_end = 1'b0;
  assign vi_wait    = av_rd;

  always_ff @(posedge clk) begin
    if (rg_wr && !rg_wait) begin
      e <= rg_wd;
      case (rg_a)
        8'h02: {ien, guest_fwd} <= {rg_wd[4], rg_wd[2]};
        8'h0A: ist <= rg_wd;
        8'h0B: imk <= rg_wd;
        8'h0C: guest_top <= rg_wd;
        default: ;
      endcase
    end
    if (rg_rd && !rg_wait) pa <= rg_a;
    rg_rd_d <= e ^ {4 {pa}};
    irq <= |(ist & imk) && ien;
    if (!av_rd && vi_rd) begin
      av_a <= vi_a[31:4];
      av_n <= vi_n;
    end
    vi_d <= av_rd_d;
    if (rst) begin
      lf <= 16'h1;
      {rg_wait, rg_rdv, pend, av_rd, vi_rv, ien, guest_fwd} <= '0;
      {e, ist, imk, guest_top} <= '0;
    end else begin
      lf <= {lf[14:0], lf[15] ^ lf[13] ^ lf[12] ^ lf[10]};
      rg_wait <= lf[0] && lf[1];
      rg_rdv <= 1'b0;
      if (rg_rd && !rg_wait) pend <= 1'b1;
      else if (pend && lf[2]) begin
        pend <= 1'b0;
        rg_rdv <= 1'b1;
      end
      if (!av_rd && vi_rd) av_rd <= 1'b1;
      else if (!av_wait) av_rd <= 1'b0;
      vi_rv <= av_rv;
    end
  end
endmodule
