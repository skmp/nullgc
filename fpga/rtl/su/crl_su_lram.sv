// crl_su_lram: a 32 word (or fewer) LUT RAM of crl_su (docs/fpga/SETUP.md): one write port, a combinational read. A
// word is never read in the clock it is written.
module crl_su_lram #(
  parameter  int W = 20,
  parameter  int D = 32,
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
  always_ff @(posedge clk) if (we) mem[wa] <= wd;
  assign rd = mem[ra];
endmodule
