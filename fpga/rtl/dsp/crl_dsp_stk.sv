// crl_dsp_stk: one of the four stacks: a ring of N values, the top one in a register (dsp_exec.cpp push, pop). A push or a
// pop leaves the old top where it was. A push and a pop never come together. err: one too many, or a pop of none.
module crl_dsp_stk #(
  parameter  int N = 4,
  localparam int L = $clog2(N)
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        push,
  input  logic        pop,
  input  logic        set,     // top = d, no push
  input  logic [15:0] d,
  input  logic [15:0] old,     // what a pop leaves behind
  output logic [15:0] top,
  output logic        some,
  output logic        err
);
  logic [15:0]  t /*verilator public_flat_rw*/;
  logic [L-1:0] p /*verilator public_flat_rw*/;
  logic [L:0]   n /*verilator public_flat_rw*/;
  logic [L-1:0] pm;
  logic [15:0]  u;
  assign top  = t;
  assign some = n != 0;
  assign err  = (push && n[L]) || (pop && !some);
  assign pm   = p - 1'b1;
  crl_mlab #(.W(16), .D(N)) u_m (.clk, .we(push || pop), .wa(p), .wd(pop ? old : t), .ra(pm), .rd(u));
  always_ff @(posedge clk) begin
    if (push || set) t <= d;
    else if (pop) t <= u;
    if (push) begin
      p <= p + 1'b1;
      if (!n[L]) n <= n + 1'b1;
    end else if (pop) begin
      p <= pm;
      if (some) n <= n - 1'b1;
    end
    if (rst) begin
      t <= '0;
      p <= '0;
      n <= '0;
    end
  end
endmodule
