// crl_de10: the DE10-Nano top for Quartus (docs/fpga/RTL.md 6.14, the project in fpga/board/de10nano, BOARD.md 9),
// standalone (no MiSTer framework): the pins, the HPS interface atoms, the PLLs, the resets, and crl_board. Never
// synthesized by the yosys flow; linted against stub atoms (fpga/rtl/board/stub/, de10_lint).
//   clocks: clk CLK_FREQ or CLK_OC (a PLL off FPGA_CLK2_50, two outputs of one VCO, through the hard clock control
//   block's clkselect and clkena, switched by crl_de10_csw on FPGA_CLK2_50: crl_core, the bridge, the F2SDRAM port),
//   clk_hdmi 148.5 MHz (1080p60) or 27 (480p, 59.94 Hz; 576p, 50) off FPGA_CLK1_50 (one fractional PLL, two outputs of its 1188 MHz
//   VCO, a clock control block and a crl_de10_csw of their own on FPGA_CLK1_50: HDMI_MODE, BOARD.md 9.9), clk_aud 24.576 MHz off FPGA_CLK1_50 too (also the ADV7513's MCLK):
//   one pin for the picture's and the sound's PLL, so their ratio is the counters' and nothing drifts (BOARD.md 9.9),
//   FPGA_CLK1_50 itself for the ADV7513's I2C (crl_de10_adv), clk_dsp 90 MHz off FPGA_CLK3_50 (the audio DSP and its F2SDRAM
//   port: never switched).
//   resets: the loader's handshake on the HPS gp register (gp_out[31:30]: 01 asserts, 00 -> 10 releases), the HPS
//   h2f reset, a 2^21-clock power-on hold and the PLLs' lock, through crl_board_rsync into each domain; crl_core's
//   (rst_core: crl_core, the VI fetch, the F2SDRAM terminator) also while a clock switch runs, the raster's (rst_hdmi) while
//   the output's mode switches.
//   HPS: the lightweight bridge (0xFF200000: crl_board's AXI-3 slave), the FPGA-to-SDRAM port 0 (128 bits:
//   crl_board's av_*, through crl_de10_term so that a reset never cuts a burst; port 1 (64 bits, on clk_dsp): the audio
//   DSP's, crl_de10_dsp; port 2 configured as polly2's and idle), f2h interrupts 0-2 (GIC 72-74). The ADV7513's I2C is the FPGA's (crl_de10_adv), not the
//   HPS's.
// After polly2-rtl polly2-de10nano/rtl/sys_top.v (the pins, the handshake, the HDMI out, the interrupts),
// polly2-de10nano/rtl/hps_lw_bridge.sv (the bridge atom), mister/sysmem.sv (the clocks_resets and fpga2sdram atoms
// and their configuration) and polly2-de10nano/plls/ (the PLLs' settings).
module crl_de10 #(
  parameter int STRIPS = 0,             // crl_core's (build.sh --strips)
  parameter int CORE_STUB = 0,          // 1: crl_board w/ its core stub (de10_lint)
  parameter     CLK_FREQ  = "75.0 MHz",   // the base core clock (altera_pll's form); the SDC takes it from the PLL
  parameter     CLK_OC    = "105.0 MHz",  // the overclock (the same VCO; never timing closed)
  parameter logic [31:0] KHZ0 = 32'd75000, // the two in kHz (CLK_KHZ0 / 1: build.sh sets all four)
  parameter logic [31:0] KHZ1 = 32'd105000,
  parameter     CLK_DSP   = "90.0 MHz",   // the audio DSP's
  parameter logic [31:0] KHZ_DSP = 32'd90000
) (
  input  logic        FPGA_CLK1_50,
  input  logic        FPGA_CLK2_50,
  input  logic        FPGA_CLK3_50,
  output logic        HDMI_I2C_SCL,
  inout  wire         HDMI_I2C_SDA,
  output logic        HDMI_MCLK,
  output logic        HDMI_SCLK,
  output logic        HDMI_LRCLK,
  output logic        HDMI_I2S,
  output logic        HDMI_TX_CLK,
  output logic        HDMI_TX_DE,
  output logic [23:0] HDMI_TX_D,
  output logic        HDMI_TX_HS,
  output logic        HDMI_TX_VS,
  input  logic        HDMI_TX_INT,
  output logic [12:0] SDRAM_A,
  inout  wire  [15:0] SDRAM_DQ,
  output logic        SDRAM_DQML,
  output logic        SDRAM_DQMH,
  output logic        SDRAM_nWE,
  output logic        SDRAM_nCAS,
  output logic        SDRAM_nRAS,
  output logic        SDRAM_nCS,
  output logic [1:0]  SDRAM_BA,
  output logic        SDRAM_CLK,
  output logic        SDRAM_CKE,
  output logic [5:0]  VGA_R,
  output logic [5:0]  VGA_G,
  output logic [5:0]  VGA_B,
  inout  wire         VGA_HS,
  output logic        VGA_VS,
  input  logic        VGA_EN,
  output logic        AUDIO_L,
  output logic        AUDIO_R,
  output logic        AUDIO_SPDIF,
  inout  wire  [3:0]  SDIO_DAT,
  inout  wire         SDIO_CMD,
  output logic        SDIO_CLK,
  output logic        LED_USER,
  output logic        LED_HDD,
  output logic        LED_POWER,
  input  logic        BTN_USER,
  input  logic        BTN_OSD,
  input  logic        BTN_RESET,
  output logic        SD_SPI_CS,
  input  logic        SD_SPI_MISO,
  output logic        SD_SPI_CLK,
  output logic        SD_SPI_MOSI,
  inout  wire         SDCD_SPDIF,
  output logic        IO_SCL,
  inout  wire         IO_SDA,
  inout  wire  [6:0]  USER_IO,
  output logic        ADC_SCK,
  input  logic        ADC_SDO,
  output logic        ADC_SDI,
  output logic        ADC_CONVST,
  input  logic [1:0]  KEY,
  input  logic [3:0]  SW,
  output logic [7:0]  LED
);
  // unused board interfaces: parked (the port list stays whole so the QSF's pins resolve)
  assign SDRAM_A = '0;
  assign SDRAM_BA = '0;
  assign SDRAM_DQ = 16'bz;
  assign {SDRAM_DQML, SDRAM_DQMH, SDRAM_nWE, SDRAM_nCAS, SDRAM_nRAS, SDRAM_nCS} = '1;
  assign {SDRAM_CLK, SDRAM_CKE} = '0;
  assign {VGA_R, VGA_G, VGA_B} = 18'bz;
  assign VGA_VS = 1'bz;
  assign VGA_HS = 1'bz;   // stays z: the SD card detect on IO boards
  assign {AUDIO_L, AUDIO_R, AUDIO_SPDIF} = 3'bz;
  assign SDCD_SPDIF = 1'bz;
  assign SDIO_DAT = 4'bz;
  assign SDIO_CMD = 1'bz;
  assign SDIO_CLK = 1'bz;
  assign {SD_SPI_CS, SD_SPI_CLK, SD_SPI_MOSI} = 3'bz;
  assign IO_SCL = 1'bz;
  assign IO_SDA = 1'bz;
  assign USER_IO = 7'bz;
  assign {ADC_SCK, ADC_SDI, ADC_CONVST} = '0;
  assign {LED_USER, LED_HDD, LED_POWER} = 3'bz;

  // clocks: four PLLs (after polly2's, fractional for the video and audio rates, those two off one pin; the DSP's); the core's two
  // outputs into the clock control block (clkselect then clkena: one global clock), crl_de10_csw sequencing it; the video
  // PLL's two the same way
  logic clk, clk_hdmi, clk_aud, clk_dsp, lk, lk_hdmi, lk_aud, lk_dsp, locked, clk_m, csel, cena, cena_o, crq, cbusy, tq, clk_sel;
  logic [1:0] clk_pll, clk_vpll;
  logic       clk_vm, vid_busy, vcena, vcena_o, vrq, adv_off;
  logic       vid_en, vid_prog;
  logic [2:0] vid_sel, vcsel;   // the output's mode: 0 1080p, 1 480p, 3 576p, 5 480i / 240p, 7 576i / 288p (bit 0: the 27 MHz)
  altera_pll #(
    .fractional_vco_multiplier("false"), .reference_clock_frequency("50.0 MHz"), .operation_mode("direct"),
    .number_of_clocks(2), .output_clock_frequency0(CLK_FREQ), .phase_shift0("0 ps"), .duty_cycle0(50),
    .output_clock_frequency1(CLK_OC), .phase_shift1("0 ps"), .duty_cycle1(50), .pll_type("General"),
    .pll_subtype("General")
  ) u_pll (.rst(1'b0), .outclk(clk_pll), .locked(lk), .fbclk(1'b0), .refclk(FPGA_CLK2_50));
  // a clock select block takes PLL outputs on inclk 2 / 3 only (0 / 1 are clock pins)
  cyclonev_clkselect u_csel (.inclk({clk_pll, 2'b00}), .clkselect({1'b1, csel}), .outclk(clk_m));
  cyclonev_clkena #(
    .clock_type("Global Clock"), .ena_register_mode("falling edge"), .lpm_type("cyclonev_clkena")
  ) u_cena (.inclk(clk_m), .ena(cena), .enaout(cena_o), .outclk(clk));
  crl_de10_csw u_csw (
    .clk(FPGA_CLK2_50), .sel_a(clk_sel), .quiet_a(tq), .sel(csel), .ena(cena), .rq(crq), .busy(cbusy)
  );
  altera_pll #(
    .fractional_vco_multiplier("true"), .reference_clock_frequency("50.0 MHz"), .operation_mode("direct"),
    .number_of_clocks(2), .output_clock_frequency0("148.500000 MHz"), .phase_shift0("0 ps"), .duty_cycle0(50),
    .output_clock_frequency1("27.000000 MHz"), .phase_shift1("0 ps"), .duty_cycle1(50), .pll_type("General"),
    .pll_subtype("General")
  ) u_pll_hdmi (
    .rst(1'b0), .outclk(clk_vpll), .locked(lk_hdmi), .fbclk(1'b0), .refclk(FPGA_CLK1_50)
  );
  cyclonev_clkselect u_vsel (.inclk({clk_vpll, 2'b00}), .clkselect({1'b1, vcsel[0]}), .outclk(clk_vm));
  cyclonev_clkena #(
    .clock_type("Global Clock"), .ena_register_mode("falling edge"), .lpm_type("cyclonev_clkena")
  ) u_vena (.inclk(clk_vm), .ena(vcena), .enaout(vcena_o), .outclk(clk_hdmi));
  crl_de10_csw #(.N_RST(32), .N_OFF(16), .N_SEL(16), .N_ON(40), .W(3)) u_vcsw (
    .clk(FPGA_CLK1_50), .sel_a(vid_sel), .quiet_a(adv_off), .sel(vcsel), .ena(vcena), .rq(vrq), .busy(vid_busy)
  );
  altera_pll #(
    .fractional_vco_multiplier("true"), .reference_clock_frequency("50.0 MHz"), .operation_mode("direct"),
    .number_of_clocks(1), .output_clock_frequency0("24.576000 MHz"), .phase_shift0("0 ps"), .duty_cycle0(50),
    .pll_type("General"), .pll_subtype("General")
  ) u_pll_aud (.rst(1'b0), .outclk(clk_aud), .locked(lk_aud), .fbclk(1'b0), .refclk(FPGA_CLK1_50));
  altera_pll #(
    .fractional_vco_multiplier("false"), .reference_clock_frequency("50.0 MHz"), .operation_mode("direct"),
    .number_of_clocks(1), .output_clock_frequency0(CLK_DSP), .phase_shift0("0 ps"), .duty_cycle0(50),
    .pll_type("General"), .pll_subtype("General")
  ) u_pll_dsp (.rst(1'b0), .outclk(clk_dsp), .locked(lk_dsp), .fbclk(1'b0), .refclk(FPGA_CLK3_50));
  assign locked = lk && lk_hdmi && lk_aud && lk_dsp;

  // resets: the loader's gp handshake (FPGA_CLK2_50), the HPS reset, the power-on hold, the lock
  logic [31:0] gp_out;
  logic [1:0]  gd1, gd2;
  logic        rq, h2f_rst_n, ra, rst, rst_core, rst_hdmi, rst_aud, rst_dsp;
  logic [21:0] por;
  cyclonev_hps_interface_mpu_general_purpose h2f_gp (.gp_in(32'd0), .gp_out(gp_out));
  always_ff @(posedge FPGA_CLK2_50) begin
    gd1 <= gp_out[31:30];
    gd2 <= gd1;
    if (gd1 == 2'd1) rq <= 1'b1;
    if (gd1 == 2'd2 && gd2 == 2'd0) rq <= 1'b0;
  end
  always_ff @(posedge clk)
    if (!por[21]) por <= por + 1'b1;
  assign ra = rq || !h2f_rst_n || !por[21] || !locked;
  crl_board_rsync u_rs (.clk(clk), .a(ra), .r(rst));
  crl_board_rsync u_rsc (.clk(clk), .a(ra || crq), .r(rst_core));
  crl_board_rsync u_rsh (.clk(clk_hdmi), .a(ra || vrq), .r(rst_hdmi));
  crl_board_rsync u_rsa (.clk(clk_aud), .a(ra), .r(rst_aud));
  crl_board_rsync u_rsd (.clk(clk_dsp), .a(ra), .r(rst_dsp));

  // the lightweight bridge
  logic [11:0] awid, wid, bid, arid, rid;
  logic [20:0] awaddr, araddr;
  logic [3:0]  awlen, arlen, awcache, arcache, wstrb;
  logic [2:0]  awsize, arsize, awprot, arprot;
  logic [1:0]  awburst, arburst, awlock, arlock;
  logic [31:0] wdata, rdata;
  logic        awvalid, awready, wlast, wvalid, wready, bvalid, bready, arvalid, arready, rlast, rvalid, rready;
  cyclonev_hps_interface_hps2fpga_light_weight hps2fpga_light_weight (
    .clk(clk), .awid(awid), .awaddr(awaddr), .awlen(awlen), .awsize(awsize), .awburst(awburst), .awlock(awlock),
    .awcache(awcache), .awprot(awprot), .awvalid(awvalid), .awready(awready), .wid(wid), .wdata(wdata),
    .wstrb(wstrb), .wlast(wlast), .wvalid(wvalid), .wready(wready), .bid(bid), .bresp(2'b00), .bvalid(bvalid),
    .bready(bready), .arid(arid), .araddr(araddr), .arlen(arlen), .arsize(arsize), .arburst(arburst),
    .arlock(arlock), .arcache(arcache), .arprot(arprot), .arvalid(arvalid), .arready(arready), .rid(rid),
    .rdata(rdata), .rresp(2'b00), .rlast(rlast), .rvalid(rvalid), .rready(rready)
  );

  // crl_board
  logic [27:0]  av_a, f_a;
  logic [7:0]   av_n, f_n;
  logic         av_rd, av_wr, av_wait, av_rv, f_rd, f_wr, f_wait, f_rv;
  logic [127:0] av_wd, av_rd_d, f_wd, f_rd_d;
  logic [15:0]  av_be, f_be;
  logic [2:0]   f2h_irq;
  logic         d_v, d_we, d_ack, d_irq;
  logic [3:0]   d_a;
  logic [31:0]  d_d, d_q;
  logic [7:0]   d_st;
  logic [23:0]  hd;
  logic         hs, vs, de;
  logic         sclk, lrclk, sd;
  crl_board #(.CORE_STUB(CORE_STUB), .STRIPS(STRIPS), .KHZ0(KHZ0), .KHZ1(KHZ1), .DSP_KHZ(KHZ_DSP)) u_board (
    .clk(clk), .rst(rst), .rst_core(rst_core), .clk_sel(clk_sel), .clk_busy(cbusy), .clk_cur(csel),
    .vid_sel(vid_sel), .vid_busy(vid_busy), .vid_cur(vcsel), .vid_en(vid_en), .vid_prog(vid_prog), .clk_hdmi(clk_hdmi),
    .rst_hdmi(rst_hdmi), .clk_aud(clk_aud), .rst_aud(rst_aud),
    .awid(awid), .awaddr(awaddr), .awlen(awlen), .awvalid(awvalid), .awready(awready), .wdata(wdata),
    .wstrb(wstrb), .wvalid(wvalid), .wready(wready), .bid(bid), .bvalid(bvalid), .bready(bready), .arid(arid),
    .araddr(araddr), .arlen(arlen), .arvalid(arvalid), .arready(arready), .rid(rid), .rdata(rdata), .rlast(rlast),
    .rvalid(rvalid), .rready(rready), .av_a(av_a),
    .av_n(av_n), .av_rd(av_rd), .av_wr(av_wr), .av_wd(av_wd), .av_be(av_be), .av_wait(av_wait), .av_rv(av_rv),
    .av_rd_d(av_rd_d), .f2h_irq(f2h_irq), .dsp_v(d_v), .dsp_we(d_we), .dsp_a(d_a), .dsp_d(d_d), .dsp_ack(d_ack),
    .dsp_q(d_q), .dsp_irq(d_irq), .dsp_st(d_st), .hdmi_d(hd), .hdmi_hs(hs), .hdmi_vs(vs), .hdmi_de(de), .i2s_sclk(sclk),
    .i2s_lrclk(lrclk), .i2s_d(sd)
  );

  // the F2SDRAM port 0 through the terminator
  crl_de10_term u_term (
    .clk(clk), .rst(rst_core), .s_a(av_a), .s_n(av_n), .s_rd(av_rd), .s_wr(av_wr), .s_wd(av_wd), .s_be(av_be),
    .s_wait(av_wait), .s_rv(av_rv), .s_rd_d(av_rd_d), .m_a(f_a), .m_n(f_n), .m_rd(f_rd), .m_wr(f_wr), .m_wd(f_wd),
    .m_be(f_be), .m_wait(f_wait), .m_rv(f_rv), .m_rd_d(f_rd_d), .quiet(tq)
  );

  // the audio DSP, the F2SDRAM port 1
  logic [28:0] g_a;
  logic [7:0]  g_n, g_be;
  logic        g_rd, g_wr, g_rv;
  logic [63:0] g_wd, g_rd_d;
  logic        cr0, cr1, cr2;
  crl_de10_dsp u_dsp (
    .h_clk(clk), .h_rst(rst), .h_v(d_v), .h_we(d_we), .h_a(d_a), .h_d(d_d), .h_ack(d_ack), .h_q(d_q), .h_irq(d_irq),
    .h_st(d_st), .clk(clk_dsp), .rst(rst_dsp), .m_a(g_a), .m_n(g_n), .m_rd(g_rd), .m_wr(g_wr), .m_wd(g_wd), .m_be(g_be),
    .m_wait(!cr1), .m_rv(g_rv), .m_rd_d(g_rd_d)
  );

  // the HPS's clocks / resets and FPGA-to-SDRAM configuration (polly2's sysmem: port 0 128 bits, ports 1-2 64 bits,
  // 2 idle; port 0 has the read and write FIFOs 0 and 1, port 1 FIFO 2, port 2 FIFO 3)
  logic [63:0] rd3;
  logic        rv0, rv3;
  cyclonev_hps_interface_clocks_resets clocks_resets (
    .f2h_warm_rst_req_n(1'b1), .f2h_pending_rst_ack(1'b1), .f2h_dbg_rst_req_n(1'b1), .h2f_rst_n(h2f_rst_n),
    .f2h_cold_rst_req_n(1'b1)
  );
  cyclonev_hps_interface_dbg_apb debug_apb (.DBG_APB_DISABLE(1'b0), .P_CLK_EN(1'b0));
  cyclonev_hps_interface_tpiu_trace tpiu (.traceclk_ctl(1'b1));
  cyclonev_hps_interface_boot_from_fpga boot_from_fpga (
    .boot_from_fpga_ready(1'b0), .boot_from_fpga_on_failure(1'b0), .bsel_en(1'b0), .csel_en(1'b0), .csel(2'b01),
    .bsel(3'b001)
  );
  cyclonev_hps_interface_fpga2hps fpga2hps (.port_size_config(2'b11));
  cyclonev_hps_interface_hps2fpga hps2fpga (.port_size_config(2'b11));
  assign f_wait = !cr0;
  cyclonev_hps_interface_fpga2sdram f2sdram (
    .cfg_rfifo_cport_map(16'b0010000100000000), .cfg_wfifo_cport_map(16'b0010000100000000),
    .rd_ready_3(1'b1), .rd_ready_2(1'b1), .rd_ready_1(1'b1), .rd_ready_0(1'b1),
    .cmd_port_clk_2(clk), .cmd_port_clk_1(clk_dsp), .cmd_port_clk_0(clk),
    .wrack_ready_2(1'b1), .wrack_ready_1(1'b1), .wrack_ready_0(1'b1),
    .cmd_ready_2(cr2), .cmd_ready_1(cr1), .cmd_ready_0(cr0),
    .cfg_port_width(12'b000000010110),
    .rd_valid_3(rv3), .rd_valid_2(g_rv), .rd_valid_1(f_rv), .rd_valid_0(rv0),
    .rd_clk_3(clk), .rd_data_3(rd3), .rd_clk_2(clk_dsp), .rd_data_2(g_rd_d), .rd_clk_1(clk), .rd_data_1(f_rd_d[127:64]),
    .rd_clk_0(clk), .rd_data_0(f_rd_d[63:0]),
    .cfg_axi_mm_select(6'b000000),
    .cmd_valid_2(1'b0), .cmd_valid_1(g_rd || g_wr), .cmd_valid_0(f_rd || f_wr),
    .cfg_cport_rfifo_map(18'b000000000011010000),
    .wr_data_3(90'd0), .wr_data_2({2'b00, g_be, 16'd0, g_wd}),
    .wr_data_1({2'b00, f_be[15:8], 16'd0, f_wd[127:64]}),
    .cfg_cport_type(12'b000000111111),
    .wr_data_0({2'b00, f_be[7:0], 16'd0, f_wd[63:0]}),
    .cfg_cport_wfifo_map(18'b000000000011010000),
    .wr_clk_3(clk), .wr_clk_2(clk_dsp), .wr_clk_1(clk), .wr_clk_0(clk),
    .cmd_data_2(60'd0), .cmd_data_1({18'd0, g_n, 3'b000, g_a, g_wr, g_rd}),
    .cmd_data_0({18'd0, f_n, 4'b0000, f_a, f_wr, f_rd})
  );

  // f2h interrupts: 0 vsync, 1 crl_core, 2 the DSP
  cyclonev_hps_interface_interrupts interrupts (.irq({61'd0, f2h_irq}));

  // the ADV7513's I2C (open drain; the 50 MHz clock's own power-on reset)
  logic [3:0] ar = '0;
  logic       scl_lo, sda_lo, adv_busy;
  always_ff @(posedge FPGA_CLK1_50)
    if (ar != 4'hF) ar <= ar + 1'b1;
  crl_de10_adv u_adv (
    .clk(FPGA_CLK1_50), .rst(ar != 4'hF), .mode(vcsel), .sw(vrq), .en_a(vid_en), .prog_a(vid_prog), .off(adv_off), .scl_lo(scl_lo), .sda_lo(sda_lo), .busy(adv_busy)
  );
  assign HDMI_I2C_SCL = scl_lo ? 1'b0 : 1'bz;
  assign HDMI_I2C_SDA = sda_lo ? 1'b0 : 1'bz;

  // HDMI: two register stages to the pins, the pixel clock through a DDR output
  logic [23:0] hd1, hd2;
  logic [2:0]  hv1, hv2;
  always_ff @(posedge clk_hdmi) begin
    hd1 <= hd;
    hv1 <= {hs, vs, de};
    hd2 <= hd1;
    hv2 <= hv1;
  end
  assign HDMI_TX_D = hd2;
  assign {HDMI_TX_HS, HDMI_TX_VS, HDMI_TX_DE} = hv2;
  altddio_out #(
    .extend_oe_disable("OFF"), .intended_device_family("Cyclone V"), .invert_output("OFF"), .lpm_hint("UNUSED"),
    .lpm_type("altddio_out"), .oe_reg("UNREGISTERED"), .power_up_high("OFF"), .width(1)
  ) hdmiclk_ddr (
    .datain_h(1'b0), .datain_l(1'b1), .outclock(clk_hdmi), .dataout(HDMI_TX_CLK), .aclr(1'b0), .aset(1'b0),
    .oe(1'b1), .outclocken(1'b1), .sclr(1'b0), .sset(1'b0)
  );
  assign HDMI_MCLK = clk_aud;
  assign HDMI_SCLK = sclk;
  assign HDMI_LRCLK = lrclk;
  assign HDMI_I2S = sd;

  // LEDs: a heartbeat, the lock, the reset, the ADV7513 setup running, crl_core's irq, the overclock running,
  // the DSP running, the HDMI out not 1080p
  logic [25:0] hb;
  always_ff @(posedge clk) hb <= hb + 1'b1;
  assign LED = {vcsel[0], d_st[7], csel, f2h_irq[1], adv_busy, rst, !locked, hb[25]};
endmodule
