// crl_mlab: a small RAM, one write port and one asynchronous read port (an MLAB). A read in the clock of a write
// returns the old word, a read in the clock after it the new one (the fitter times the MLAB's write to read path:
// MLAB_ADD_TIMING_CONSTRAINTS_FOR_MIXED_PORT_FEED_THROUGH_MODE_SETTING_DONT_CARE in the project).
// Quartus: only a memory outside a generate block takes the ramstyle, and only w/ no_rw_check is an asynchronous read
// an MLAB (else registers, or an M10K w/ the read address absorbed when it is a register); copies that share the
// write port are merged into one memory of NR read ports (registers) unless each is its own instance.
module crl_mlab #(
  parameter int W = 8,
  parameter int D = 32,
  localparam int A = $clog2(D)
) (
  input  logic         clk,
  input  logic         we,
  input  logic [A-1:0] wa,
  input  logic [W-1:0] wd,
  input  logic [A-1:0] ra,
  output logic [W-1:0] rd
);
  (* ramstyle = "MLAB, no_rw_check" *) logic [W-1:0] mem [D];

  always_ff @(posedge clk)
    if (we) mem[wa] <= wd;
  assign rd = mem[ra];
endmodule
