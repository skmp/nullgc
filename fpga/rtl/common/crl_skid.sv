// crl_skid: a stream register slice (docs/fpga/RTL.md 3). Cuts both the payload and the ready path: i_rdy is a flop,
// so a chain of units never has a combinational ready path longer than one stage. Two words of storage; full rate
// (one word a clock) when o_rdy stays high.
module crl_skid #(
  parameter int W = 32
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         i_v,
  output logic         i_rdy,
  input  logic [W-1:0] i_d,
  output logic         o_v,
  input  logic         o_rdy,
  output logic [W-1:0] o_d
);
  logic         s_v;
  logic [W-1:0] s_d;

  always_ff @(posedge clk) begin
    if (rst) begin
      o_v   <= 1'b0;
      s_v   <= 1'b0;
      i_rdy <= 1'b1;
    end else begin
      if (o_rdy || !o_v) begin
        // the output takes the skid word first, then the input
        o_v <= s_v || (i_v && i_rdy);
        if (s_v) o_d <= s_d;
        else if (i_v && i_rdy) o_d <= i_d;
        s_v   <= 1'b0;
        i_rdy <= 1'b1;
      end else if (i_v && i_rdy) begin
        // output stalled: park the input word
        s_v   <= 1'b1;
        s_d   <= i_d;
        i_rdy <= 1'b0;
      end
    end
  end
endmodule
