// crl_isp_hsr_tbuf: the batch tag buffer (COMMANDS.md 6.2 - 6.3), two buffers: one fills while the cutter reads the
// other. A pixel is 10 bits, {fog bits of its quad (4), batch index (5), valid (1)}; a word 4 pixels, x = 4 bx .. +3
// of pixel row py of quad row r. Two copies, both written by the filler only (a block, 2 words, a clock):
//   x  16 RAMs of 32 x 40 (word w = py * 8 + bx at {buf, r}): the cutter reads a quad row's 64 pixels a clock;
//   y  256 x 80 (the block's 2 words at {buf, r, bx}): the filler's read-modify-write (no byte enables).
// No clear walk: a block's words count only while its touched bit is set (2 x 128 flops), all of a buffer's bits
// cleared in one clock when a fill starts (polly2's fast invalidate). Reads are registered (1 clock), the touched
// bits come with the data.
// after polly2-rtl polly2-core/rtl/buffers/taginvw_tile_buffer.sv (banked tags, invalidate, one write port)
module crl_isp_hsr_tbuf (
  input  logic         clk,
  input  logic         rst,
  // a fill starts: buffer inv_b's touched bits cleared
  input  logic         inv,
  input  logic         inv_b,
  // filler read: block (f_r, f_bx) of buffer f_b
  input  logic         f_re,
  input  logic         f_b,
  input  logic [3:0]   f_r,
  input  logic [2:0]   f_bx,
  output logic [79:0]  f_rd,
  output logic         f_t,
  // filler write: the block's 2 words (py 0 low)
  input  logic         w_e,
  input  logic         w_b,
  input  logic [3:0]   w_r,
  input  logic [2:0]   w_bx,
  input  logic [79:0]  w_d,
  // cutter read: quad row c_r of buffer c_b, word w at [40 w +: 40], the 8 blocks' touched bits
  input  logic         c_re,
  input  logic         c_b,
  input  logic [3:0]   c_r,
  output logic [639:0] c_rd,
  output logic [7:0]   c_t
);
  logic [127:0] t [2];
  logic         s_e, s_b;
  logic [6:0]   s_a;

  // a write sets its touched bit a clock later (the decode to 256 flops from flops): the filler reads a block at
  // least 3 clocks after any write to it (crl_isp_hsr's tag prim spacing)
  always_ff @(posedge clk) begin
    s_b <= w_b;
    s_a <= {w_r, w_bx};
    if (rst) begin
      t[0] <= '0;
      t[1] <= '0;
      s_e  <= 1'b0;
    end else begin
      s_e <= w_e;
      for (int i = 0; i < 2; i++)
        if (inv && inv_b == 1'(i)) t[i] <= '0;
      if (s_e) t[s_b][s_a] <= 1'b1;
    end
    if (f_re) f_t <= t[f_b][{f_r, f_bx}];
    if (c_re) c_t <= t[c_b][{c_r, 3'd0} +: 8];
  end

  genvar gv_w;
  generate
  for (gv_w = 0; gv_w < 16; gv_w++) begin : g_x
    crl_isp_hsr_ram #(.W(40), .D(32)) u_x (
      .clk(clk), .we(w_e && w_bx == 3'(gv_w & 7)), .wa({w_b, w_r}), .wd(w_d[40 * (gv_w >> 3) +: 40]),
      .re(c_re), .ra({c_b, c_r}), .rd(c_rd[40 * gv_w +: 40]));
  end
  endgenerate

  crl_isp_hsr_ram #(.W(80), .D(256)) u_y (
    .clk(clk), .we(w_e), .wa({w_b, w_r, w_bx}), .wd(w_d), .re(f_re), .ra({f_b, f_r, f_bx}), .rd(f_rd));
endmodule
