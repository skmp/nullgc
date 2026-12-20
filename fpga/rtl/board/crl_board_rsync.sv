// crl_board_rsync: a domain's reset (docs/fpga/RTL.md 6.14): the asynchronous request a through a 2-flop synchronizer,
// then held at least 16 clocks after it is seen low, so r asserts and deasserts on clk's edges.
module crl_board_rsync (
  input  logic clk,
  input  logic a,
  output logic r
);
  logic [1:0] s;
  logic [3:0] n;
  always_ff @(posedge clk) begin
    s <= {s[0], a};
    if (s[1]) n <= 4'd15;
    else if (n != 4'd0) n <= n - 1'b1;
    r <= s[1] || n != 4'd0;
  end
endmodule
