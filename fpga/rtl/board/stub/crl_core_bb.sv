// crl_core_bb: crl_core's ports (docs/fpga/RTL.md 6.16) as a yosys blackbox, only for the board's synthesis
// (results/board.txt: crl_board w/ CORE_STUB 1). yosys elaborates crl_board's default (CORE_STUB 0) too before it
// derives the harness' instance, and that one names crl_core, which is the core agent's (fpga/rtl/core/). Not for
// lint or simulation, and never w/ the real crl_core.
(* blackbox *)
module crl_core (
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
endmodule
