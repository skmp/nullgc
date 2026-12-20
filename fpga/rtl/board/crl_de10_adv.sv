// crl_de10_adv: the ADV7513 HDMI transmitter's setup over its I2C (docs/fpga/BOARD.md 9): a write-only I2C master
// (100 kHz off the board's 50 MHz, open drain: scl_lo / sda_lo pull the line low) that writes the table below to
// device 0x39 (address byte 0x72) after reset and again every 2^26 clocks (1.3 s), so a monitor plugged in later (the
// part powers down w/ HPD low) is set up again within that. No ACK is checked (the next pass writes it all again).
// The table: power up, the fixed registers the part needs, HPD forced high, 24-bit RGB 4:4:4 in w/ separate syncs,
// RGB out, HDMI mode, 16:9, audio I2S 16-bit 48 kHz (N 6144, CTS measured by the part).
// polly2-rtl's sys_top left this to the ARM over the HPS I2C (minicast's setup_hdmi); this board does it in the FPGA
// so that no Linux side tool is needed. Register values from the ADV7513 programming guide.
module crl_de10_adv (
  input  logic clk,       // 50 MHz
  input  logic rst,
  output logic scl_lo,
  output logic sda_lo,
  output logic busy
);
  localparam int N = 21;
  function automatic logic [15:0] tab(input logic [4:0] i);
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
      5'd12: tab = 16'h17_02;   // syncs high, 16:9
      5'd13: tab = 16'h18_46;   // colour space converter off
      5'd14: tab = 16'hAF_06;   // HDMI mode
      5'd15: tab = 16'h55_00;   // AVI: RGB
      5'd16: tab = 16'h01_00;   // N 6144 (48 kHz)
      5'd17: tab = 16'h02_18;
      5'd18: tab = 16'h03_00;
      5'd19: tab = 16'h0A_00;   // I2S, CTS automatic
      5'd20: tab = 16'h14_02;   // 16-bit words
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
  logic        v;
  wire  [15:0] e = tab(i);
  wire  [26:0] sh = {8'h72, 1'b1, e[15:8], 1'b1, e[7:0], 1'b1};

  always_comb begin
    nph = ph + 1'b1;
    nb = ph == 2'd3 ? (b == 5'd28 ? 5'd0 : b + 1'b1) : b;
    nd = ph == 2'd3 && b == 5'd28 && i == 5'(N - 1);
    v = nb == 5'd0 || nb == 5'd28 ? 1'b0 : sh[5'd27 - nb];
  end

  always_ff @(posedge clk) begin
    t <= t + 1'b1;
    if (rst) begin
      {q, ph, b, i, t, busy, scl_lo, sda_lo} <= '0;
    end else if (!busy) begin
      {scl_lo, sda_lo} <= '0;
      {q, ph, b, i} <= '0;
      if (t == 26'd0) busy <= 1'b1;
    end else begin
      q <= q == 7'd124 ? 7'd0 : q + 1'b1;
      if (q == 7'd124) begin
        ph <= nph;
        b <= nb;
        if (ph == 2'd3 && b == 5'd28) i <= i + 1'b1;
        if (nd) busy <= 1'b0;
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
