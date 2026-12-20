// crl_board_yuv: the VI's YUV -> RGB (docs/fpga/RTL.md 6.14), BT.601 in integers, the products by constants as
// shifts and adds (no DSP block, no soft multiplier):
//   c = y - 16, d = u - 128, e = v - 128
//   r = clamp((298 c + 409 e + 128) >> 8), g = clamp((298 c - 100 d - 208 e + 128) >> 8),
//   b = clamp((298 c + 516 d + 128) >> 8)
// board_yuv_rgb (fpga/sim/board/board_vi.h) is the same function in C (the bench's and core_sim's dump). m low gives
// black. Latency 5 (an adder tree of 2-input adds a stage, for clk_hdmi's 148.5 MHz).
module crl_board_yuv (
  input  logic       clk,
  input  logic       rst,
  input  logic       m,
  input  logic [7:0] y,
  input  logic [7:0] u,
  input  logic [7:0] v,
  output logic [7:0] r,
  output logic [7:0] g,
  output logic [7:0] b
);
  function automatic logic [7:0] clamp(input logic signed [19:0] x);
    return x[19] ? 8'd0 : |x[18:16] ? 8'd255 : x[15:8];
  endfunction

  logic               m1, m2, m3, m4;
  logic signed [19:0] c, d, e;
  logic signed [19:0] a0, a1, r0, r1, g0, g1, b0;
  logic signed [19:0] cy, rr, gg, bb;
  logic signed [19:0] rs, gs, bs;
  always_ff @(posedge clk)
    if (rst) {m1, m2, m3, m4} <= '0;
    else {m1, m2, m3, m4} <= {m, m1, m2, m3};
  always_ff @(posedge clk) begin
    c <= 20'(y) - 20'sd16;
    d <= 20'(u) - 20'sd128;
    e <= 20'(v) - 20'sd128;
    // 298 = 256 + 32 + 8 + 2, 409 = 256 + 128 + 16 + 8 + 1, 100 = 64 + 32 + 4, 208 = 128 + 64 + 16, 516 = 512 + 4
    a0 <= (c <<< 8) + (c <<< 5);
    a1 <= (c <<< 3) + (c <<< 1) + 20'sd128;
    r0 <= (e <<< 8) + (e <<< 7);
    r1 <= (e <<< 4) + (e <<< 3) + e;
    g0 <= (d <<< 6) + (d <<< 5) + (d <<< 2);
    g1 <= (e <<< 7) + (e <<< 6) + (e <<< 4);
    b0 <= (d <<< 9) + (d <<< 2);
    cy <= a0 + a1;
    rr <= r0 + r1;
    gg <= g0 + g1;
    bb <= b0;
    rs <= cy + rr;
    gs <= cy - gg;
    bs <= cy + bb;
    r <= m4 ? clamp(rs) : 8'd0;
    g <= m4 ? clamp(gs) : 8'd0;
    b <= m4 ? clamp(bs) : 8'd0;
  end
endmodule
