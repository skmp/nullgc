// crl_isp_hsr_ram: crl_sdp's shape (one write port, one registered read port, a read of the word written in the same
// clock returns the old word) with the M10K asked for: the tag buffer's 32-word copies would go to MLAB otherwise.
module crl_isp_hsr_ram #(
  parameter int W = 40,
  parameter int D = 32,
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
  (* ramstyle = "M10K", ram_style = "block" *) logic [W-1:0] mem [D];

  always_ff @(posedge clk) begin
    if (we) mem[wa] <= wd;
    if (re) rd <= mem[ra];
  end
endmodule
