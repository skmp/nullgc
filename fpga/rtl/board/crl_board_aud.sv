// crl_board_aud: the board's audio (docs/fpga/RTL.md 6.14): AUDIO_DATA's 2048 x 32 sample FIFO (dual clock, M10K)
// drained a sample a 48 kHz frame by an I2S serializer on clk_aud (24.576 MHz: sclk /8 = 3.072 MHz (64 fs), lrclk
// /512 = 48 kHz, low = left, MSB first, data a sclk after each lrclk edge, changing on sclk's falling edge, 16-bit
// words). A sample is {right, left} (left bits 0-15). An empty FIFO repeats the last sample. Pointers cross as Gray
// codes through 2-flop synchronizers; full and level are the write side's view (pessimistic), empty the read side's.
// level is registered (a clock behind a push). Each side has its own synchronous reset (rst, rst_aud).
// After polly2-rtl polly2-de10nano/rtl/audio_i2s.sv (as it is, w/ resets, the buffer in M10K, level registered).
module crl_board_aud (
  input  logic        clk,
  input  logic        rst,
  input  logic        wr,       // push wd; ignored while full
  input  logic [31:0] wd,
  output logic        full,
  output logic [11:0] level,    // samples queued, 0 .. 2048
  input  logic        clk_aud,
  input  logic        rst_aud,
  output logic        sclk,
  output logic        lrclk,
  output logic        sdata
);
  function automatic logic [11:0] b2g(input logic [11:0] b);
    return b ^ (b >> 1);
  endfunction
  function automatic logic [11:0] g2b(input logic [11:0] g);
    logic [11:0] b;
    b[11] = g[11];
    for (int i = 10; i >= 0; i--) b[i] = b[i + 1] ^ g[i];
    return b;
  endfunction

  (* ramstyle = "M10K" *) logic [31:0] mem [2048];

  // write side
  logic [11:0] wb, wg, rg1, rg2, rbw;
  logic [11:0] rg;
  assign full = wg == {~rg2[11:10], rg2[9:0]};
  always_ff @(posedge clk)
    if (wr && !full) mem[wb[10:0]] <= wd;
  always_ff @(posedge clk) begin
    rg1 <= rg;
    rg2 <= rg1;
    rbw <= g2b(rg2);
    level <= wb - rbw;
    if (rst) begin
      wb <= '0;
      wg <= '0;
      rg1 <= '0;
      rg2 <= '0;
      rbw <= '0;
      level <= '0;
    end else if (wr && !full) begin
      wb <= wb + 1'b1;
      wg <= b2g(wb + 1'b1);
    end
  end

  // read side and the serializer: adiv[2] sclk, adiv[8] lrclk
  logic [11:0] rb, wg1, wg2;
  logic [8:0]  adiv, an;
  logic [31:0] rq, smp;
  logic        empty, pop, got;
  logic [4:0]  slot, bi;
  logic [15:0] ch;
  assign empty = rg == wg2;
  assign pop   = adiv == 9'd384 && !empty;
  assign an    = adiv + 1'b1;
  assign sclk  = adiv[2];
  assign lrclk = adiv[8];
  assign slot  = an[7:3];
  assign ch    = an[8] ? smp[31:16] : smp[15:0];
  assign bi    = 5'd16 - slot;
  // pop mid right half; the next frame's sample lands on lrclk's falling edge (slot 0 carries no data); silence
  // until the first pop
  always_ff @(posedge clk_aud)
    if (pop) rq <= mem[rb[10:0]];
  always_ff @(posedge clk_aud) begin
    wg1 <= wg;
    wg2 <= wg1;
    if (adiv == 9'h1FF) smp <= got ? rq : 32'd0;
    if (adiv[2:0] == 3'b111) sdata <= slot >= 5'd1 && slot <= 5'd16 ? ch[bi[3:0]] : 1'b0;
    if (rst_aud) begin
      rb <= '0;
      rg <= '0;
      wg1 <= '0;
      wg2 <= '0;
      adiv <= '0;
      got <= 1'b0;
      smp <= '0;
      sdata <= 1'b0;
    end else begin
      adiv <= an;
      if (pop) begin
        got <= 1'b1;
        rb <= rb + 1'b1;
        rg <= b2g(rb + 1'b1);
      end
    end
  end
endmodule
