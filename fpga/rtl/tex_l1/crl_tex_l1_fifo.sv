// crl_tex_l1_fifo: a show-ahead FIFO over a crl_sdp (M10K) for tex_l1's queue and payload. The RAM reads the word
// after the head every clock (the address is the next read pointer), so the head is the RAM's registered output; a
// word pushed in the clock before is not in that read yet (old word rule) and comes from the last-push register
// instead (FWD 1; after polly2-rtl polly2-core/rtl/tsp/tex/tex_fetch4_ob.sv, its pre-cache FIFO's fq_pw_*). FWD 0
// has no forward: a word shows a clock after its push (its write is in the RAM by the read that clock), the head
// straight off the RAM's read register.
// pop and push in one clock are fine; cnt counts the words held.
module crl_tex_l1_fifo #(
  parameter  int W   = 32,
  parameter  int D   = 32,
  parameter  bit FWD = 1,
  parameter int A   = $clog2(D)
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         push,
  input  logic [W-1:0] d,
  input  logic         pop,
  output logic         v,
  output logic [W-1:0] q,
  output logic [A:0]   cnt
);
  logic [A:0]   wp, wq, rp, rp1, rn;
  logic [W-1:0] rd;

  assign cnt = wp - rp;
  assign rn  = pop && v ? rp1 : rp;

  crl_sdp #(.W(W), .D(D)) u_ram (
    .clk(clk), .we(push), .wa(wp[A-1:0]), .wd(d), .re(1'b1), .ra(rn[A-1:0]), .rd(rd)
  );

  always_ff @(posedge clk) begin
    if (rst) begin
      wp  <= '0;
      wq  <= '0;
      rp  <= '0;
      rp1 <= (A + 1)'(1);
    end else begin
      if (push) wp <= wp + 1'b1;
      wq <= wp;
      rp <= rn;
      if (pop && v) rp1 <= rp1 + 1'b1;
    end
  end

  generate
  if (FWD) begin : g_fwd
    logic [W-1:0] pw_d;
    logic [A-1:0] pw_a;
    logic         pw_v;
    assign v = wp != rp;
    assign q = pw_v && pw_a == rp[A-1:0] ? pw_d : rd;
    always_ff @(posedge clk) begin
      pw_d <= d;
      pw_a <= wp[A-1:0];
      pw_v <= !rst && push;
    end
  end else begin : g_nofwd
    // wq: the write pointer a clock late: a word is read (rn) the clock after it is written
    assign v = wq != rp;
    assign q = rd;
  end
  endgenerate
endmodule
