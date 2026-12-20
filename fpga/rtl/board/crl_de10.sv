// crl_de10: the DE10-Nano top for Quartus (docs/fpga/RTL.md 6.14), standalone (no MiSTer framework): the pins, the
// HPS interface atoms, the PLLs, the resets, and crl_board. Never synthesized by the yosys flow; linted against stub
// atoms (fpga/rtl/board/stub/, de10_lint).
//   clocks: clk 100 MHz from pll (outclk_2 of polly2's 75 / 90 / 100 / 112.5 MHz PLL, no clock mux), clk_hdmi 148.5
//   MHz from pll_hdmi (1080p60), clk_aud 24.576 MHz from pll_audio (also the ADV7513's MCLK).
//   resets: the loader's handshake on the HPS gp register (gp_out[31:30]: 01 asserts, 00 -> 10 releases), the HPS
//   h2f reset, a 2^21-clock power-on hold and the PLL lock, through crl_board_rsync into each domain.
//   HPS: the lightweight bridge (0xFF200000: crl_board's AXI-3 slave), the FPGA-to-SDRAM port 0 (128 bits:
//   crl_board's av_*, through f2sdram_safe_terminator so that a reset never cuts a burst; ports 1 and 2 configured as
//   polly2's and idle), f2h interrupts 0-1 (GIC 72-73), the HPS I2C pass through for the ADV7513 (the ARM sets it up).
//   f2sdram_safe_terminator (polly2-rtl mister/, bellwood420's) is added to the Quartus project as it is, not copied
//   here; so are polly2's PLL IP (pll, pll_hdmi, pll_audio).
// After polly2-rtl polly2-de10nano/rtl/sys_top.v (the pins, the handshake, the HDMI out, the I2C, the interrupts),
// polly2-de10nano/rtl/hps_lw_bridge.sv (the bridge atom) and mister/sysmem.sv (the clocks_resets and fpga2sdram
// atoms and their configuration).
module crl_de10 #(
  parameter int CORE_STUB = 0   // 1: crl_board w/ its core stub (de10_lint, until crl_core exists)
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

  // clocks
  logic clk, clk_hdmi, clk_aud, locked;
  logic c75, c90, c112;
  pll u_pll (
    .refclk(FPGA_CLK2_50), .rst(1'b0), .outclk_0(c75), .outclk_1(c90), .outclk_2(clk), .outclk_3(c112),
    .locked(locked)
  );
  logic [63:0] hrc;
  pll_hdmi u_pll_hdmi (
    .refclk(FPGA_CLK1_50), .rst(1'b0), .reconfig_to_pll(64'd0), .reconfig_from_pll(hrc), .outclk_0(clk_hdmi)
  );
  pll_audio u_pll_audio (.refclk(FPGA_CLK3_50), .rst(1'b0), .outclk_0(clk_aud));

  // resets: the loader's gp handshake (FPGA_CLK2_50), the HPS reset, the power-on hold, the lock
  logic [31:0] gp_out;
  logic [1:0]  gd1, gd2;
  logic        rq, h2f_rst_n, ra, rst, rst_hdmi, rst_aud;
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
  crl_board_rsync u_rsh (.clk(clk_hdmi), .a(ra), .r(rst_hdmi));
  crl_board_rsync u_rsa (.clk(clk_aud), .a(ra), .r(rst_aud));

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
  logic [1:0]   f2h_irq;
  logic [23:0]  hd;
  logic         hs, vs, de;
  logic         sclk, lrclk, sd;
  crl_board #(.CORE_STUB(CORE_STUB)) u_board (
    .clk(clk), .rst(rst), .clk_hdmi(clk_hdmi), .rst_hdmi(rst_hdmi), .clk_aud(clk_aud), .rst_aud(rst_aud),
    .awid(awid), .awaddr(awaddr), .awlen(awlen), .awvalid(awvalid), .awready(awready), .wdata(wdata),
    .wstrb(wstrb), .wvalid(wvalid), .wready(wready), .bid(bid), .bvalid(bvalid), .bready(bready), .arid(arid),
    .araddr(araddr), .arlen(arlen), .arvalid(arvalid), .arready(arready), .rid(rid), .rdata(rdata), .rlast(rlast),
    .rvalid(rvalid), .rready(rready), .av_a(av_a),
    .av_n(av_n), .av_rd(av_rd), .av_wr(av_wr), .av_wd(av_wd), .av_be(av_be), .av_wait(av_wait), .av_rv(av_rv),
    .av_rd_d(av_rd_d), .f2h_irq(f2h_irq), .hdmi_d(hd), .hdmi_hs(hs), .hdmi_vs(vs), .hdmi_de(de), .i2s_sclk(sclk),
    .i2s_lrclk(lrclk), .i2s_d(sd)
  );

  // the F2SDRAM port 0 through the terminator
  f2sdram_safe_terminator #(128, 8) u_term (
    .clk(clk), .rst_req_sync(rst), .waitrequest_slave(av_wait), .burstcount_slave(av_n), .address_slave(av_a),
    .readdata_slave(av_rd_d), .readdatavalid_slave(av_rv), .read_slave(av_rd), .writedata_slave(av_wd),
    .byteenable_slave(av_be), .write_slave(av_wr), .waitrequest_master(f_wait), .burstcount_master(f_n),
    .address_master(f_a), .readdata_master(f_rd_d), .readdatavalid_master(f_rv), .read_master(f_rd),
    .writedata_master(f_wd), .byteenable_master(f_be), .write_master(f_wr)
  );

  // the HPS's clocks / resets and FPGA-to-SDRAM configuration (polly2's sysmem: port 0 128 bits, ports 1-2 64 bits
  // idle)
  logic        cr0, cr1, cr2, h2f_clk;
  logic [63:0] rd2, rd3;
  logic        rv0, rv2, rv3;
  cyclonev_hps_interface_clocks_resets clocks_resets (
    .f2h_warm_rst_req_n(1'b1), .f2h_pending_rst_ack(1'b1), .f2h_dbg_rst_req_n(1'b1), .h2f_rst_n(h2f_rst_n),
    .f2h_cold_rst_req_n(1'b1), .h2f_user0_clk(h2f_clk)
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
    .cmd_port_clk_2(clk), .cmd_port_clk_1(clk), .cmd_port_clk_0(clk),
    .wrack_ready_2(1'b1), .wrack_ready_1(1'b1), .wrack_ready_0(1'b1),
    .cmd_ready_2(cr2), .cmd_ready_1(cr1), .cmd_ready_0(cr0),
    .cfg_port_width(12'b000000010110),
    .rd_valid_3(rv3), .rd_valid_2(rv2), .rd_valid_1(f_rv), .rd_valid_0(rv0),
    .rd_clk_3(clk), .rd_data_3(rd3), .rd_clk_2(clk), .rd_data_2(rd2), .rd_clk_1(clk), .rd_data_1(f_rd_d[127:64]),
    .rd_clk_0(clk), .rd_data_0(f_rd_d[63:0]),
    .cfg_axi_mm_select(6'b000000),
    .cmd_valid_2(1'b0), .cmd_valid_1(1'b0), .cmd_valid_0(f_rd || f_wr),
    .cfg_cport_rfifo_map(18'b000000000011010000),
    .wr_data_3(90'd0), .wr_data_2(90'd0),
    .wr_data_1({2'b00, f_be[15:8], 16'd0, f_wd[127:64]}),
    .cfg_cport_type(12'b000000111111),
    .wr_data_0({2'b00, f_be[7:0], 16'd0, f_wd[63:0]}),
    .cfg_cport_wfifo_map(18'b000000000011010000),
    .wr_clk_3(clk), .wr_clk_2(clk), .wr_clk_1(clk), .wr_clk_0(clk),
    .cmd_data_2(60'd0), .cmd_data_1(60'd0),
    .cmd_data_0({18'd0, f_n, 4'b0000, f_a, f_wr, f_rd})
  );

  // f2h interrupts: 0 vsync, 1 crl_core
  cyclonev_hps_interface_interrupts interrupts (.irq({62'd0, f2h_irq}));

  // the ADV7513's I2C: the HPS I2C owns the bus
  logic scl_en, sda_en;
  assign HDMI_I2C_SCL = scl_en ? 1'b0 : 1'bz;
  assign HDMI_I2C_SDA = sda_en ? 1'b0 : 1'bz;
  cyclonev_hps_interface_peripheral_i2c hdmi_i2c (
    .out_clk(scl_en), .scl(HDMI_I2C_SCL), .out_data(sda_en), .sda(HDMI_I2C_SDA)
  );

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

  // LEDs: a heartbeat, the lock, the reset
  logic [25:0] hb;
  always_ff @(posedge clk) hb <= hb + 1'b1;
  assign LED = {5'd0, rst, !locked, hb[25]};
endmodule
