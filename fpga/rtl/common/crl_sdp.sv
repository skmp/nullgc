// crl_sdp: simple dual-port RAM, one write port and one read port, registered read (the M10K shape; p2_tbuf's
// pattern in polly2-rtl). A read of the word written in the same clock returns the old word: forward in the caller
// when it matters (crl_tpe's stage B forward). D words of W bits.
module crl_sdp #(
  parameter int W = 32,
  parameter int D = 1024,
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
  logic [W-1:0] mem [D];

  always_ff @(posedge clk) begin
    if (we) mem[wa] <= wd;
    if (re) rd <= mem[ra];
  end
endmodule
