// crl_tsp_att_smul, timing stand-in (not for use): the products as the inputs' bits, same ports and output
// registers, so that a synth.sh --pnr run shows tsp_att's own paths (the harness maps the multstyle dsp modules to
// logic, RTL.md 3.5); with syn/crl_tsp_att_div.sv:
//   fpga/synth/synth.sh --pnr -o <dir> tsp_att_syn crl_tsp_att fpga/rtl/common/crl_fifo.sv fpga/rtl/tsp_att/crl_tsp_att_pkg.sv \
//     fpga/rtl/tsp_att/syn/crl_tsp_att_smul.sv fpga/rtl/tsp_att/syn/crl_tsp_att_div.sv \
//     fpga/rtl/tsp_att/crl_tsp_att_start.sv fpga/rtl/tsp_att/crl_tsp_att_quad.sv fpga/rtl/tsp_att/crl_tsp_att_dl.sv \
//     fpga/rtl/tsp_att/crl_tsp_att_tf.sv fpga/rtl/tsp_att/crl_tsp_att_tc.sv fpga/rtl/tsp_att/crl_tsp_att_mfifo.sv \
//     fpga/rtl/tsp_att/crl_tsp_att.sv
module crl_tsp_att_smul (
  input  logic               clk,
  input  logic               ce,
  input  logic [43:0]        a,
  input  logic signed [10:0] b,
  output logic signed [37:0] plo,
  output logic [17:0]        phi
);
  always_ff @(posedge clk) begin
    if (ce) begin
      plo <= {1'b0, a[25:0], b};
      phi <= a[43:26];
    end
  end
endmodule
