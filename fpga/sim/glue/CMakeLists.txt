#the unit to unit wiring (crl_glue_lint.sv) : tsp_att -> tev -> fog -> pe at the default parameters , lint only (fails on any
#warning : a width one unit changes alone) ; the whole core's wiring : core_lint (fpga/sim/core)
set(glue_rtl common/crl_fifo.sv common/crl_sdp.sv tsp_att/crl_tsp_att_pkg.sv tsp_att/crl_tsp_att_smul.sv
	tsp_att/crl_tsp_att_div.sv tsp_att/crl_tsp_att_start.sv tsp_att/crl_tsp_att_quad.sv tsp_att/crl_tsp_att_dl.sv
	tsp_att/crl_tsp_att_tf.sv tsp_att/crl_tsp_att_tc.sv tsp_att/crl_tsp_att_mfifo.sv tsp_att/crl_tsp_att.sv tev/crl_tev.sv
	tev/crl_tev_alu.sv tev/crl_tev_lram.sv common/crl_mlab.sv fog/crl_fog_rcp.sv fog/crl_fog.sv pe/crl_pe4_pkg.sv
	pe/crl_pe4_buf.sv pe/crl_pe4.sv)
add_test(NAME glue_lint COMMAND ${VERILATOR_BIN} --lint-only ${CRL_VFLAGS} --top-module crl_glue_lint ${glue_rtl}
	${CMAKE_CURRENT_SOURCE_DIR}/crl_glue_lint.sv WORKING_DIRECTORY ${CRL_RTL})
set_tests_properties(glue_lint PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120 FAIL_REGULAR_EXPRESSION "%Warning|%Error")
