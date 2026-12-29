// crl_de10_adv: the ADV7513 HDMI transmitter's setup over its I2C (docs/fpga/BOARD.md 9): a write-only I2C master
// (100 kHz off the board's 50 MHz, open drain: scl_lo / sda_lo pull the line low) that writes the table below to
// device 0x39 (address byte 0x72) after reset and again every 2^26 clocks (1.3 s), so a monitor plugged in later (the
// part powers down w/ HPD low) is set up again within that. No ACK is checked (the next pass writes it all again).
// The output's mode (mode: 0 1080p, 1 480p, 3 576p): the picture's aspect (16:9; 4:3 in the other two) in the input's
// description and in the AVI infoframe, and the VIC it sends: 1080p's (16) the part finds itself from the raster and the aspect; 480p's
// and 576p's (2, 17) are given (0x3B's manual mode, no repetition; 0x3C): the raster's totals may be the game's, a line
// or two off the standard's, which the part doesn't have to know, and the infoframe must not change w/ them. The syncs'
// polarity goes through as it comes (0x17 bits 5-6 0), N is the same at 27 MHz, the fixed registers don't know the clock.
// A mode switch (sw, crl_de10_csw's reset request): the write under way ends, the part is powered down (no TMDS, so no
// sink sees the clock change), off says so and lets the clock switch; when it is over (sw low, mode the new one, static
// since) the whole table is written, the power up first, and the passes count from there.
// 15 kHz (mode bit 2): each pixel comes twice, 0x3B's manual mode w/ the PLL x1 (the clock is the TMDS clock already) and the repetition x2 said to the
// sink, the VIC 6 / 8 (480i, 240p) or 21 / 23 (576i, 288p; prog_a, the raster's own bit, asynchronous here: when it moves the
// table is written again at once), and the infoframe says full range RGB (0x57), which is what goes through in every mode.
// No signal (en_a low, asynchronous here): powered down as for a switch, from the first write after the FPGA's
// configuration on (the raster is in its power-on reset 20 ms longer) and again every 2^26 clocks, till it's wanted. The
// VIC, the repetition, the aspect and the range are then put back to their reset values (np: the table's last four in
// 1080p's form, the part still down): what comes next (an older bitstream, MiSTer) may not write them.
// The table: power up, the fixed registers the part needs, HPD forced high, 24-bit RGB 4:4:4 in w/ separate syncs,
// RGB out, HDMI mode, the aspect, audio I2S 16-bit 48 kHz (N 6144, CTS measured by the part).
// polly2-rtl's sys_top left this to the ARM over the HPS I2C (minicast's setup_hdmi); this board does it in the FPGA
// so that no Linux side tool is needed. Register values from the ADV7513 programming guide.
module crl_de10_adv (
  input  logic clk,       // 50 MHz
  input  logic rst,
  input  logic [2:0] mode, // moves only while sw is high
  input  logic sw,        // a mode switch runs
  input  logic en_a,      // a signal wanted
  input  logic prog_a,
  output logic off,       // the part is powered down
  output logic scl_lo,
  output logic sda_lo,
  output logic busy
);
  localparam int N = 25;
  localparam logic [4:0] PD = 5'd31;   // the entry that powers down
  localparam logic [4:0] NP = 5'd21;   // np's first
  function automatic logic [15:0] tab(input logic [4:0] i, input logic m, input logic m5, input logic k, input logic pr);
    case (i)
      5'd0: tab = 16'h41_10;    // power up (bit 6 0)
      5'd1: tab = 16'hD6_C0;    // HPD always high
      5'd2: tab = 16'h98_03;    // fixed
      5'd3: tab = 16'h9A_E0;
      5'd4: tab = 16'h9C_30;
      5'd5: tab = 16'h9D_61;
      5'd6: tab = 16'hA2_A4;
      5'd7: tab = 16'hA3_A4;
      5'd8: tab = 16'hE0_D0;
      5'd9: tab = 16'hF9_00;
      5'd10: tab = 16'h15_20;   // 48 kHz, input id 0: 24-bit RGB 4:4:4, separate syncs
      5'd11: tab = 16'h16_30;   // 4:4:4 out, 8 bits a component, RGB
      5'd12: tab = m ? 16'h17_00 : 16'h17_02;   // syncs as they come, 4:3 or 16:9
      5'd13: tab = 16'h18_46;   // colour space converter off
      5'd14: tab = 16'hAF_06;   // HDMI mode
      5'd15: tab = 16'h55_00;   // AVI: RGB
      5'd16: tab = 16'h01_00;   // N 6144 (48 kHz)
      5'd17: tab = 16'h02_18;
      5'd18: tab = 16'h03_00;
      5'd19: tab = 16'h0A_00;   // I2S, CTS automatic
      5'd20: tab = 16'h14_02;   // 16-bit words
      5'd21: tab = m ? 16'h56_18 : 16'h56_00;   // AVI: the picture 4:3; 1080p: not said (the reset value: VIC 16 is 16:9)
      5'd22: tab = k ? 16'h3B_42 : m ? 16'h3B_40 : 16'h3B_00;   // the VIC as given, no pixel repetition (15 kHz: x2); 1080p: found (the reset values)
      5'd23: tab = k ? (m5 ? (pr ? 16'h3C_17 : 16'h3C_15) : pr ? 16'h3C_08 : 16'h3C_06) : m ? (m5 ? 16'h3C_11 : 16'h3C_02) : 16'h3C_00;
      5'd24: tab = k ? 16'h57_08 : 16'h57_00;   // AVI: full range RGB; else not said (the reset value)
      PD: tab = 16'h41_50;      // power down
      default: tab = 16'h41_10;
    endcase
  endfunction

  // a bit is 4 quarters of 125 clocks; a write is start (b 0), 3 bytes w/ their ACK slots (b 1-27, 1s: the line
  // released), stop (b 28). The lines for the quarter (b, ph): start H/H, H/L, H/L, L/L (scl/sda); a bit L/v, H/v,
  // H/v, L/v; stop L/L, H/L, H/H, H/H.
  logic [6:0]  q;          // clocks in the quarter
  logic [1:0]  ph, nph;    // quarter
  logic [4:0]  b, nb;      // bit
  logic [4:0]  i;          // table entry
  logic [25:0] t;          // the next pass
  logic        nd;         // the pass ends w/ this quarter
  logic        v, stop, po, np, nw;    // np: the reset values' pass runs, nw: it's due
  logic [1:0]  es, ps;
  wire  [15:0] e = tab(i, mode[0] && !np, mode[1], mode[2] && !np, ps[1]);
  assign stop = sw || !es[1];
  wire  [26:0] sh = {8'h72, 1'b1, e[15:8], 1'b1, e[7:0], 1'b1};

  always_comb begin
    nph = ph + 1'b1;
    nb = ph == 2'd3 ? (b == 5'd28 ? 5'd0 : b + 1'b1) : b;
    nd = ph == 2'd3 && b == 5'd28 && (i == 5'(N - 1) || i == PD);
    v = nb == 5'd0 || nb == 5'd28 ? 1'b0 : sh[5'd27 - nb];
  end

  always_ff @(posedge clk) begin
    t <= t + 1'b1;
    es <= {es[0], en_a};
    ps <= {ps[0], prog_a};
    if (rst) begin
      {q, ph, b, i, t, busy, scl_lo, sda_lo, off, po, np, nw} <= '0;
    end else if (!busy) begin
      {scl_lo, sda_lo} <= '0;
      {q, ph, b, i, np} <= '0;
      if (stop) begin
        if (!off || t == 26'd0) begin
          i <= PD;
          busy <= 1'b1;
        end else if (nw && !sw) begin
          i <= NP;
          busy <= 1'b1;
          np <= 1'b1;
          nw <= 1'b0;
        end
      end else if (off || t == 26'd0 || mode[2] && po != ps[1]) begin
        po <= ps[1];
        off <= 1'b0;
        busy <= 1'b1;
        t <= 26'd1;
      end
    end else begin
      q <= q == 7'd124 ? 7'd0 : q + 1'b1;
      if (q == 7'd124) begin
        ph <= nph;
        b <= nb;
        if (ph == 2'd3 && b == 5'd28) i <= stop && !np ? PD : i + 1'b1;
        if (nd) busy <= 1'b0;
        if (nd && i == PD) {off, nw} <= 2'b11;
        if (nb == 5'd0) begin
          scl_lo <= nph == 2'd3;
          sda_lo <= nph != 2'd0;
        end else if (nb == 5'd28) begin
          scl_lo <= nph == 2'd0;
          sda_lo <= nph <= 2'd1;
        end else begin
          scl_lo <= nph == 2'd0 || nph == 2'd3;
          sda_lo <= !v;
        end
        if (nd) {scl_lo, sda_lo} <= '0;
      end
    end
  end
endmodule
