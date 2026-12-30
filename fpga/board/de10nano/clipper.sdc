# clipper-rtl-lite on the DE10-Nano (docs/fpga/BOARD.md 9): the clocks and the crossings.
# After polly2-rtl quartus/polly2/polly2.sdc.

# the board's three 50 MHz inputs; the PLLs' outputs from them: u_pll (clk: CLK_FREQ, output 0, and CLK_OC, output 1,
# off FPGA_CLK2_50, both through the clock control block's clkselect + clkena onto one global clock), u_pll_hdmi
# (clk_hdmi: 148.5 MHz, output 0, and 27, output 1, off FPGA_CLK1_50, a clkselect + clkena and a global clock of their
# own), u_pll_aud (clk_aud 24.576 MHz, off FPGA_CLK1_50 as u_pll_hdmi: the picture and the sound from one pin), u_pll_dsp (clk_dsp 90 MHz, off
# FPGA_CLK3_50). The ADV7513's I2C runs
# on FPGA_CLK1_50 itself (crl_de10_adv), the loader's reset handshake on FPGA_CLK2_50.
create_clock -name clk50_1 -period 20.0 [get_ports FPGA_CLK1_50]
create_clock -name clk50_2 -period 20.0 [get_ports FPGA_CLK2_50]
create_clock -name clk50_3 -period 20.0 [get_ports FPGA_CLK3_50]
derive_pll_clocks
derive_clock_uncertainty

# clk is signed off at the base clock only: both PLL outputs reach every clk register through the clkselect, and
# TimeQuest would time each (and the two against each other); the overclock is not timing closed by design (CLK
# selects it at the owner's risk: it may glitch or hang, a reset brings the base back), so every path from or to it
# is false and it never drives the fit's timing goals. The base's own numbers are what build.sh reports.
set clk     [get_clocks {u_pll|general\[0\]*divclk}]
set clk_oc  [get_clocks {u_pll|general\[1\]*divclk}]
set_false_path -from $clk_oc
set_false_path -to $clk_oc
# the fitter alone: 0.2 ns more hold on clk (0.15 on clk_dsp). It places an MLAB's write address right by its register and routed two of
# three seeds of the full core 0.05 - 0.06 ns short at the slow 0 C corner; w/ 0.1 one of six was 0.005 short (a DSP) , w/ 0.15
# three of six up to 0.08 and two of four of the later core 0.04 - 0.06. The sign off (quartus_sta) has none of it
if {$::quartus(nameofexecutable) eq "quartus_fit"} {
  set_clock_uncertainty -add -hold -from $clk -to $clk 0.20
  set_clock_uncertainty -add -hold -from [get_clocks {u_pll_dsp|*divclk}] -to [get_clocks {u_pll_dsp|*divclk}] 0.15
}
# clk_hdmi: both outputs are signed off (1080p's 148.5 MHz, 480p's and 576p's 27: every clk_hdmi register at each), never against
# each other: only one of the two is on the net at a time, and it changes behind the clkena's shut gate
set clk_1080 [get_clocks {u_pll_hdmi|general\[0\]*divclk}]
set clk_480  [get_clocks {u_pll_hdmi|general\[1\]*divclk}]
set_clock_groups -logically_exclusive -group $clk_1080 -group $clk_480
set clk_hdmi [get_clocks {u_pll_hdmi|*}]
set clk_aud [get_clocks {u_pll_aud|*}]
set clk_dsp [get_clocks {u_pll_dsp|*}]

# the crossings between clk and clk_hdmi / clk_aud (crl_board: docs/fpga/RTL.md 6.14) are all synchronized:
#   clk -> clk_hdmi: the line buffers (a dual clock M10K: the read side reads a line only after its done toggle),
#     the done and request toggles (2-flop synchronizers) and the payloads they carry (stable from a clock before
#     the toggle till the next one), the VI config, the picture's place, the sync's kind and the totals' trim (2-flop synchronizer and a stability filter), a signal
#     wanted and its mode running (ven, vrn: 2 flops each),
#     the frame's alternating fields bits (2-flop synchronizers: they move w/ the frame's first request, two lines before
#     its window);
#   clk_hdmi -> clk: the request toggle and its payload (the source line, first), the underrun toggle, the raster's
#     width latch (quasi-static: moves at the first blank line, sampled w/ the frame's first request), 15 kHz's field (a
#     2-flop synchronizer: moves there too);
#   clk <-> clk_aud: the audio FIFO (dual clock M10K) and its pointers (Gray codes through 2-flop synchronizers);
#   clk_aud's lrclk and clk_hdmi's vsync -> clk: AUD_CNT and AUD_VS (2-flop synchronizers, their edges counted / taken on clk).
#   clk <-> clk_dsp (crl_dsp_cdc): a request's toggle and its answer's through 3-flop synchronizers, the payloads stable
#     from the toggle till the answer and used 2 clocks or more after it; the DSP's levels through 2-flop synchronizers. The DSP's
#     memory port is on clk_dsp as a whole, the F2SDRAM atom's FIFOs cross to the DDR3 controller's clock.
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
set_max_delay -from $clk -to $clk_dsp 10.0
set_max_delay -from $clk_dsp -to $clk 10.0
set_min_delay -from $clk -to $clk_dsp -10.0
set_min_delay -from $clk_dsp -to $clk -10.0

# the resets: crl_de10's request (the gp handshake on FPGA_CLK2_50, the HPS h2f reset, the power-on hold on clk,
# the PLLs' lock) is asynchronous into each domain's crl_board_rsync (a 2-flop synchronizer, then held 16 clocks)
set_false_path -to [get_registers {*crl_board_rsync:*|s[0]}]
# the HPS gp register into the handshake's first flop (a 2-flop synchronizer on FPGA_CLK2_50: gd1, gd2)
set_false_path -to [get_registers {gd1[*]}]
# the clock switch (crl_de10_csw on FPGA_CLK2_50): CLK's select and the terminator's quiet bit into its 2-flop
# synchronizers, its busy and running select back into crl_board_lw's (cb, cc); its select and enable into the clock
# control block are static while the clkena's gate is shut (the enable register is the clkena's own, falling edge)
set_false_path -to [get_registers {*crl_de10_csw:*|s1[*] *crl_de10_csw:*|qs[0]}]
set_false_path -to [get_registers {*crl_board_lw:*|cb[0] *crl_board_lw:*|cc[0]}]
set_false_path -from [get_registers {*crl_de10_csw:*|sel[*] *crl_de10_csw:*|ena}]
# clk_hdmi's switch (the second crl_de10_csw, on FPGA_CLK1_50): the same, HDMI_MODE's select, its busy and running mode back
# (mb, mc1); its sel is the mode in the raster, the fetch and crl_de10_adv too: it moves w/ the raster in reset, its clock
# gated and the ADV7513's writes stopped
set_false_path -to [get_registers {*crl_board_lw:*|mb[0] *crl_board_lw:*|mc1[*]}]
# a signal wanted and 240p's / 288p's VIC into crl_de10_adv's 2-flop synchronizers (es, ps): levels, taken at any clock
set_false_path -to [get_registers {*crl_de10_adv:*|es[0] *crl_de10_adv:*|ps[0]}]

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
