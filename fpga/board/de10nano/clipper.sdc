# clipper-rtl-lite on the DE10-Nano (docs/fpga/BOARD.md 9): the clocks and the crossings.
# After polly2-rtl quartus/polly2/polly2.sdc.

# the board's three 50 MHz inputs; the PLLs' outputs from them: u_pll (clk, CLK_FREQ, off FPGA_CLK2_50), u_pll_hdmi
# (clk_hdmi 148.5 MHz, off FPGA_CLK1_50), u_pll_aud (clk_aud 24.576 MHz, off FPGA_CLK3_50). The ADV7513's I2C runs
# on FPGA_CLK1_50 itself (crl_de10_adv), the loader's reset handshake on FPGA_CLK2_50.
create_clock -name clk50_1 -period 20.0 [get_ports FPGA_CLK1_50]
create_clock -name clk50_2 -period 20.0 [get_ports FPGA_CLK2_50]
create_clock -name clk50_3 -period 20.0 [get_ports FPGA_CLK3_50]
derive_pll_clocks
derive_clock_uncertainty

set clk     [get_clocks {u_pll|*}]
set clk_hdmi [get_clocks {u_pll_hdmi|*}]
set clk_aud [get_clocks {u_pll_aud|*}]

# the crossings between clk and clk_hdmi / clk_aud (crl_board: docs/fpga/RTL.md 6.14) are all synchronized:
#   clk -> clk_hdmi: the line buffers (a dual clock M10K: the read side reads a line only after its done toggle),
#     the done and request toggles (2-flop synchronizers) and the payloads they carry (stable from a clock before
#     the toggle till the next one), the VI config (2-flop synchronizer and a stability filter);
#   clk_hdmi -> clk: the request toggle and its payload (the source line, first), the underrun toggle, the raster's
#     width latch (quasi-static: moves at line 1080, sampled w/ the frame's first request);
#   clk <-> clk_aud: the audio FIFO (dual clock M10K) and its pointers (Gray codes through 2-flop synchronizers).
# So no exact relation between the clocks is needed, only a bound on each crossing's delay (a Gray code or a
# payload must arrive within about a destination clock); hold across unrelated clocks means nothing.
set_max_delay -from $clk -to $clk_hdmi 6.0
set_max_delay -from $clk_hdmi -to $clk 6.0
set_max_delay -from $clk -to $clk_aud 10.0
set_max_delay -from $clk_aud -to $clk 10.0
set_min_delay -from $clk -to $clk_hdmi -10.0
set_min_delay -from $clk_hdmi -to $clk -10.0
set_min_delay -from $clk -to $clk_aud -10.0
set_min_delay -from $clk_aud -to $clk -10.0

# the resets: crl_de10's request (the gp handshake on FPGA_CLK2_50, the HPS h2f reset, the power-on hold on clk,
# the PLLs' lock) is asynchronous into each domain's crl_board_rsync (a 2-flop synchronizer, then held 16 clocks)
set_false_path -to [get_registers {*crl_board_rsync:*|s[0]}]
# the HPS gp register into the handshake's first flop (a 2-flop synchronizer on FPGA_CLK2_50: gd1, gd2)
set_false_path -to [get_registers {gd1[*]}]

# the HDMI outputs: the last register of each in its IO cell (FAST_OUTPUT_REGISTER), the pixel clock from a DDIO
# cell (inverted clk_hdmi): the ADV7513 samples half a clk_hdmi period after the data leave, which the IO cells
# fix; not timed here (as polly2)
set_false_path -to [get_ports {HDMI_TX_D[*] HDMI_TX_DE HDMI_TX_HS HDMI_TX_VS HDMI_TX_CLK}]
# slow or static outputs: I2S (3.072 MHz bit clock off clk_aud registers), MCLK (clk_aud itself), the ADV7513's I2C
# (100 kHz), the LEDs, and the parked pins
set_false_path -to [get_ports {HDMI_I2S HDMI_SCLK HDMI_LRCLK HDMI_MCLK HDMI_I2C_SCL HDMI_I2C_SDA LED[*]}]
set_false_path -to [get_ports {SDRAM_* VGA_* AUDIO_* SDIO_* LED_* SD_SPI_* SDCD_SPDIF IO_S* USER_IO[*] ADC_*}]
# inputs that nothing uses (KEY, SW, the buttons, HDMI_TX_INT, the parked inouts)
set_false_path -from [get_ports {KEY[*] SW[*] BTN_* HDMI_TX_INT VGA_EN SD_SPI_MISO ADC_SDO HDMI_I2C_SDA}]
set_false_path -from [get_ports {SDRAM_DQ[*] SDIO_* SDCD_SPDIF IO_SDA USER_IO[*] VGA_HS}]
