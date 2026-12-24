// crl_tsp_att_mfifo: a show-ahead FIFO on an M10K, crl_fifo's ports: the RAM's read register is the head word q
// (v while it holds one), refilled as it is taken, so a word is at the head 2 clocks after its push (crl_fifo: 1).
// 2^LG words in the RAM + the head. For the wide queues of tsp_att, which crl_fifo would put in MLAB (half an ALM a
// 32x1 cell) or emulate on an M10K w/ a bypass (its async read). ML: the words in an MLAB (crl_mlab) and the head
// a register after it, for a shallow one (Quartus made the 8 deep M10K one registers: an asynchronous read).
module crl_tsp_att_mfifo #(
  parameter int W  = 96,
  parameter int LG = 4,
  parameter bit ML = 1'b0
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
  logic [LG:0] wp, rp;
  logic        re;
  assign full = (wp[LG] != rp[LG]) && (wp[LG-1:0] == rp[LG-1:0]);
  // refill the head when it is free or taken (never the word written in the clock: wp != rp , and no push when full)
  assign re   = wp != rp && (!v || pop);
  generate
  if (ML) begin : g_ml
    logic [W-1:0] rd;
    crl_mlab #(.W(W), .D(1 << LG)) u_m (
      .clk(clk), .we(push && !full), .wa(wp[LG-1:0]), .wd(d), .ra(rp[LG-1:0]), .rd(rd)
    );
    always_ff @(posedge clk)
      if (re) q <= rd;
  end else begin : g_m10k
    (* ramstyle = "M10K" *) logic [W-1:0] mem [1 << LG];
    always_ff @(posedge clk) begin
      if (push && !full) mem[wp[LG-1:0]] <= d;
      if (re) q <= mem[rp[LG-1:0]];
    end
  end
  endgenerate
  always_ff @(posedge clk) begin
    if (rst) begin
      wp <= '0;
      rp <= '0;
      v  <= 1'b0;
    end else begin
      if (push && !full) wp <= wp + 1'b1;
      if (re) rp <= rp + 1'b1;
      if (re) v <= 1'b1;
      else if (pop) v <= 1'b0;
    end
  end
endmodule
