// crl_de10_stub: port-only stand-ins for what crl_de10 instantiates and Quartus provides (the Cyclone V HPS interface
// atoms, altera_pll, altddio_out), so that de10_lint can check crl_de10's wiring (docs/fpga/RTL.md 6.14). Lint only:
// the outputs are tied off, nothing here is a model. The atoms' port lists are those polly2-rtl's sys_top.v,
// sysmem.sv and hps_lw_bridge.sv use; Quartus checks them in the board build (fpga/board/de10nano).
/* verilator lint_off DECLFILENAME */
/* verilator lint_off UNUSEDSIGNAL */
/* verilator lint_off UNDRIVEN */
module cyclonev_hps_interface_hps2fpga_light_weight (
  input  logic clk,
  output logic [11:0] awid, output logic [20:0] awaddr, output logic [3:0] awlen, output logic [2:0] awsize,
  output logic [1:0] awburst, output logic [1:0] awlock, output logic [3:0] awcache, output logic [2:0] awprot,
  output logic awvalid, input logic awready,
  output logic [11:0] wid, output logic [31:0] wdata, output logic [3:0] wstrb, output logic wlast,
  output logic wvalid, input logic wready,
  input logic [11:0] bid, input logic [1:0] bresp, input logic bvalid, output logic bready,
  output logic [11:0] arid, output logic [20:0] araddr, output logic [3:0] arlen, output logic [2:0] arsize,
  output logic [1:0] arburst, output logic [1:0] arlock, output logic [3:0] arcache, output logic [2:0] arprot,
  output logic arvalid, input logic arready,
  input logic [11:0] rid, input logic [31:0] rdata, input logic [1:0] rresp, input logic rlast, input logic rvalid,
  output logic rready
);
  assign {awid, awaddr, awlen, awsize, awburst, awlock, awcache, awprot, awvalid} = '0;
  assign {wid, wdata, wstrb, wlast, wvalid, bready} = '0;
  assign {arid, araddr, arlen, arsize, arburst, arlock, arcache, arprot, arvalid, rready} = '0;
endmodule
module cyclonev_hps_interface_clocks_resets (
  input logic f2h_warm_rst_req_n, input logic f2h_pending_rst_ack, input logic f2h_dbg_rst_req_n,
  output logic h2f_rst_n, input logic f2h_cold_rst_req_n
);
  assign h2f_rst_n = 1'b0;
endmodule
module cyclonev_hps_interface_dbg_apb (input logic DBG_APB_DISABLE, input logic P_CLK_EN);
endmodule
module cyclonev_hps_interface_tpiu_trace (input logic traceclk_ctl);
endmodule
module cyclonev_hps_interface_boot_from_fpga (
  input logic boot_from_fpga_ready, input logic boot_from_fpga_on_failure, input logic bsel_en, input logic csel_en,
  input logic [1:0] csel, input logic [2:0] bsel
);
endmodule
module cyclonev_hps_interface_fpga2hps (input logic [1:0] port_size_config);
endmodule
module cyclonev_hps_interface_hps2fpga (input logic [1:0] port_size_config);
endmodule
module cyclonev_hps_interface_fpga2sdram (
  input logic [15:0] cfg_rfifo_cport_map, input logic [15:0] cfg_wfifo_cport_map,
  input logic rd_ready_3, input logic rd_ready_2, input logic rd_ready_1, input logic rd_ready_0,
  input logic cmd_port_clk_2, input logic cmd_port_clk_1, input logic cmd_port_clk_0,
  input logic wrack_ready_2, input logic wrack_ready_1, input logic wrack_ready_0,
  output logic cmd_ready_2, output logic cmd_ready_1, output logic cmd_ready_0,
  input logic [11:0] cfg_port_width,
  output logic rd_valid_3, output logic rd_valid_2, output logic rd_valid_1, output logic rd_valid_0,
  input logic rd_clk_3, output logic [63:0] rd_data_3, input logic rd_clk_2, output logic [63:0] rd_data_2,
  input logic rd_clk_1, output logic [63:0] rd_data_1, input logic rd_clk_0, output logic [63:0] rd_data_0,
  input logic [5:0] cfg_axi_mm_select,
  input logic cmd_valid_2, input logic cmd_valid_1, input logic cmd_valid_0,
  input logic [17:0] cfg_cport_rfifo_map,
  input logic [89:0] wr_data_3, input logic [89:0] wr_data_2, input logic [89:0] wr_data_1,
  input logic [11:0] cfg_cport_type,
  input logic [89:0] wr_data_0,
  input logic [17:0] cfg_cport_wfifo_map,
  input logic wr_clk_3, input logic wr_clk_2, input logic wr_clk_1, input logic wr_clk_0,
  input logic [59:0] cmd_data_2, input logic [59:0] cmd_data_1, input logic [59:0] cmd_data_0
);
  assign {cmd_ready_2, cmd_ready_1, cmd_ready_0, rd_valid_3, rd_valid_2, rd_valid_1, rd_valid_0} = '0;
  assign {rd_data_3, rd_data_2, rd_data_1, rd_data_0} = '0;
endmodule
module cyclonev_hps_interface_mpu_general_purpose (input logic [31:0] gp_in, output logic [31:0] gp_out);
  assign gp_out = '0;
endmodule
module cyclonev_hps_interface_interrupts (input logic [63:0] irq);
endmodule
module altera_pll #(
  parameter fractional_vco_multiplier = "false", parameter reference_clock_frequency = "50.0 MHz",
  parameter operation_mode = "direct", parameter int number_of_clocks = 1,
  parameter output_clock_frequency0 = "100.0 MHz", parameter phase_shift0 = "0 ps", parameter int duty_cycle0 = 50,
  parameter output_clock_frequency1 = "0 MHz", parameter phase_shift1 = "0 ps", parameter int duty_cycle1 = 50,
  parameter pll_type = "General", parameter pll_subtype = "General"
) (
  input logic rst, output logic [number_of_clocks-1:0] outclk, output logic locked, input logic fbclk,
  input logic refclk
);
  assign {outclk, locked} = '0;
endmodule
module cyclonev_clkselect #(parameter lpm_type = "cyclonev_clkselect") (
  input logic [3:0] inclk, input logic [1:0] clkselect, output logic outclk
);
  assign outclk = inclk[clkselect];
endmodule
module cyclonev_clkena #(
  parameter clock_type = "auto", parameter ena_register_mode = "always enabled", parameter lpm_type = "cyclonev_clkena",
  parameter ena_register_power_up = "high", parameter disable_mode = "low", parameter test_syn = "high"
) (
  input logic inclk, input logic ena, output logic enaout, output logic outclk
);
  assign {enaout, outclk} = {ena, inclk && ena};
endmodule
module altddio_out #(
  parameter extend_oe_disable = "OFF", parameter intended_device_family = "Cyclone V",
  parameter invert_output = "OFF", parameter lpm_hint = "UNUSED", parameter lpm_type = "altddio_out",
  parameter oe_reg = "UNREGISTERED", parameter power_up_high = "OFF", parameter int width = 1
) (
  input logic [width-1:0] datain_h, input logic [width-1:0] datain_l, input logic outclock,
  output logic [width-1:0] dataout, input logic aclr, input logic aset, input logic oe, input logic outclocken,
  input logic sclr, input logic sset
);
  assign dataout = '0;
endmodule
/* verilator lint_on UNDRIVEN */
/* verilator lint_on UNUSEDSIGNAL */
/* verilator lint_on DECLFILENAME */
