// crl_fifo: the command FIFO in front of the tile engine (docs/fpga/SIM.md). Show-ahead: q is the head word while v is
// set; pop takes it. Depth 2^LG. Small and read combinationally, so it maps to MLAB/LUT RAM, not M10K.
module crl_fifo #(
  parameter int W  = 96,
  parameter int LG = 4
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         push,
  input  logic [W-1:0] d,
  output logic         full,
  input  logic         pop,
  output logic         v,
  output logic [W-1:0] q
);
  logic [W-1:0] mem [1 << LG];
  logic [LG:0]  wp, rp;

  assign v    = wp != rp;
  assign full = (wp[LG] != rp[LG]) && (wp[LG-1:0] == rp[LG-1:0]);
  assign q    = mem[rp[LG-1:0]];

  always_ff @(posedge clk) begin
    if (push && !full) mem[wp[LG-1:0]] <= d;
    if (rst) begin
      wp <= '0;
      rp <= '0;
    end else begin
      if (push && !full) wp <= wp + 1'b1;
      if (pop && v) rp <= rp + 1'b1;
    end
  end
endmodule
