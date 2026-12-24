// crl_cp_ram: a simple dual port RAM in M10K (crl_sdp's shape, docs/fpga/RTL.md 3.4) w/ the block's registered read
// and, at LAT 2, an output register: rd is the word read LAT clocks earlier. A read in the clock of a write to the same
// word returns the old word.
module crl_cp_ram #(
  parameter  int W   = 32,
  parameter  int D   = 1024,
  parameter  int LAT = 2,
  parameter int A   = $clog2(D)
) (
  input  logic         clk,
  input  logic         we,
  input  logic [A-1:0] wa,
  input  logic [W-1:0] wd,
  input  logic         re,
  input  logic [A-1:0] ra,
  output logic [W-1:0] rd
);
  (* ramstyle = "M10K" *) logic [W-1:0] mem [D];
  logic [W-1:0] q;
  always_ff @(posedge clk) begin
    if (we) mem[wa] <= wd;
    if (re) q <= mem[ra];
  end
  generate
  if (LAT == 2) begin : g_o
    always_ff @(posedge clk) rd <= q;
  end else begin : g_n
    assign rd = q;
  end
  endgenerate
endmodule
