// crl_dsp_ram: a block RAM of D words of W bits, one write and one read port, registered read. A read in the clock of a
// write to the word isn't defined (no_rw_check): the callers forward, or don't do it. In
// simulation it is garbage.
module crl_dsp_ram #(
  parameter  int W = 16,
  parameter  int D = 1024,
  localparam int A = $clog2(D)
) (
  input  logic         clk,
  input  logic         we,
  input  logic [A-1:0] wa,
  input  logic [W-1:0] wd,
  input  logic         re,
  input  logic [A-1:0] ra,
  output logic [W-1:0] rd
);
  (* ramstyle = "M10K, no_rw_check" *) logic [W-1:0] mem [D] /*verilator public_flat_rw*/;
  always_ff @(posedge clk) begin
    if (we) mem[wa] <= wd;
    if (re) rd <= mem[ra];
`ifndef SYNTHESIS
    if (re && we && wa == ra) rd <= W'({3{32'h9E3779B9}}) ^ ~mem[ra];
`endif
  end
endmodule
