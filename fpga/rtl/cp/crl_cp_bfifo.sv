// crl_cp_bfifo: a show-ahead FIFO in M10K (docs/fpga/RTL.md 6.12): 2^LG words of W bits, the block's registered read
// and an output register, so o_d comes from a flop. The writer never overflows it (the cp's readers reserve room
// before a DDR3 read is issued: m_rv has no back pressure); cnt counts the words in it, the two read stages included.
module crl_cp_bfifo #(
  parameter int W  = 130,
  parameter int LG = 8
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         clr,  // drop every word (a JUMP)
  input  logic         push,
  input  logic [W-1:0] d,
  output logic         o_v,
  output logic [W-1:0] o_d,
  input  logic         pop,
  output logic [LG+1:0] cnt
);
  (* ramstyle = "M10K" *) logic [W-1:0] mem [1 << LG];
  logic [LG:0]  wp, rp;
  logic [W-1:0] r1;
  logic         r1_v, mv, rd;
  assign mv = r1_v && (!o_v || pop);
  assign rd = wp != rp && (!r1_v || mv);

  always_ff @(posedge clk) begin
    if (push) mem[wp[LG-1:0]] <= d;
    if (rd) r1 <= mem[rp[LG-1:0]];
    if (mv) o_d <= r1;
    if (rst || clr) begin
      wp   <= '0;
      rp   <= '0;
      r1_v <= 1'b0;
      o_v  <= 1'b0;
      cnt  <= '0;
    end else begin
      if (push) wp <= wp + 1'b1;
      if (rd) rp <= rp + 1'b1;
      r1_v <= rd || (r1_v && !mv);
      o_v  <= mv || (o_v && !pop);
      cnt  <= cnt + (LG + 2)'(push) - (LG + 2)'(pop && o_v);
    end
  end
endmodule
