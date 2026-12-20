// crl_board_lbuf: the VI's two line buffers (docs/fpga/RTL.md 6.14), 256 x 128 bits, a write port on clk (the fetch,
// a 16-byte beat a clock) and a registered read port on clk_hdmi (the scan out): dual clock, 4 M10K (256 x 40 each,
// 32 bits used). Address {buffer, beat}. A read of a word being written returns either word (the scan out never
// reads the buffer the fetch writes).
module crl_board_lbuf (
  input  logic         wclk,
  input  logic         we,
  input  logic [7:0]   wa,
  input  logic [127:0] wd,
  input  logic         rclk,
  input  logic [7:0]   ra,
  output logic [127:0] rd
);
  (* ramstyle = "M10K" *) logic [127:0] mem [256];

  always_ff @(posedge wclk)
    if (we) mem[wa] <= wd;
  always_ff @(posedge rclk) rd <= mem[ra];
endmodule
