// crl_copy_ar: an async read memory (MLAB), one write port and one read port: the copy unit's row file and filter
// tables, a copy a read port (docs/fpga/RTL.md 6.11). Its own module: Quartus infers an async read MLAB from ramstyle,
// but not for a memory in a generate loop (it leaves that in registers), nor for one w/ more than 2 read ports.
module crl_copy_ar #(
  parameter int W = 32,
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
