// crl_isp_hsr_spq: the span queue (COMMANDS.md 6.5), 2^LG spans of W bits in M10K (169 at TYW 5: 5 x 40 bits
// wide), in order. The word's top 15 bits are its pixel count as three terms of 5 bits: the queue counts the pixels it
// holds (polly2 r8's pixel credits, but freed as a span leaves the queue, not when the TSP is done w/ it as the model's
// emit: PX bounds the queue only, the units after it bound their own) and gives room while it holds fewer than PX
// pixels and more than 8 free words (the cutter has up to 4 spans in flight behind its issue). The output is a register
// (o_v / o_d never depend on o_rdy); a span a clock in and out, 2 clocks from push to o_v.
module crl_isp_hsr_spq #(
  parameter int W  = 169,
  parameter int LG = 8,
  parameter int PX = 512
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         push,
  input  logic [W-1:0] d,
  output logic         room,
  output logic         o_v,
  input  logic         o_rdy,
  output logic [W-1:0] o_d,
  output logic         emp   // no span in the ram , the read register or the output
);
  logic [LG:0]    wp, rp, n;
  logic [W-1:0]   q;
  logic           q_v, re, take, pop;
  logic [LG+1:0]  px;
  logic [6:0]     a_px, r_px;

  function automatic logic [6:0] cnt(input logic [14:0] t);
    return 7'(t[14:10]) + 7'(t[9:5]) + 7'(t[4:0]);
  endfunction

  assign pop  = o_v && o_rdy;
  assign take = q_v && (!o_v || pop);
  assign re   = wp != rp && (!q_v || take);
  assign n    = wp - rp;
  assign emp  = wp == rp && !q_v && !o_v;

  crl_isp_hsr_ram #(.W(W), .D(1 << LG)) u_m (
    .clk(clk), .we(push), .wa(wp[LG-1:0]), .wd(d), .re(re), .ra(rp[LG-1:0]), .rd(q));

  always_ff @(posedge clk) begin
    if (rst) begin
      wp   <= '0;
      rp   <= '0;
      q_v  <= 1'b0;
      o_v  <= 1'b0;
      px   <= '0;
      a_px <= '0;
      r_px <= '0;
      room <= 1'b0;
    end else begin
      if (push) wp <= wp + 1'b1;
      if (re) rp <= rp + 1'b1;
      q_v <= re || (q_v && !take);
      if (take) o_v <= 1'b1;
      else if (pop) o_v <= 1'b0;
      // the pixel count a clock late (registered counts in and out)
      a_px <= push ? cnt(d[W-1:W-15]) : '0;
      r_px <= pop ? cnt(o_d[W-1:W-15]) : '0;
      px   <= px + (LG + 2)'(a_px) - (LG + 2)'(r_px);
      // a clock late, and the cutter has up to 4 spans behind its issue: 8 words of slack (the pixels are a soft
      // limit, a few spans over it)
      room <= n < (LG + 1)'((1 << LG) - 8) && px < (LG + 2)'(PX);
    end
    if (take) o_d <= q;
  end
endmodule
