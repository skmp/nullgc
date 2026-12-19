#crl_isp_hsr (docs/fpga/RTL.md 6.2) : the model's isp vs the dut on random tiles , and the golden unit vector tile by
#tile (sim_unit.ngv , the only vector w/ every z function)
#isp_hsr : the defaults ; isp_hsr_lat2 : ZR_LAT 2 , BATCH_MAX 5
foreach(lat 1 2)
	if(lat EQUAL 1)
		set(n isp_hsr)
		set(bm 32)
	else()
		set(n isp_hsr_lat${lat})
		set(bm 5)
	endif()
	crl_bench(${n} TOP crl_isp_hsr LINT ${n}_lint RTL isp_hsr/crl_isp_hsr_pkg.sv common/crl_skid.sv isp_hsr/crl_isp_hsr_ram.sv
		isp_hsr/crl_isp_hsr_zl.sv isp_hsr/crl_isp_hsr_tbuf.sv isp_hsr/crl_isp_hsr_cut.sv isp_hsr/crl_isp_hsr_spq.sv
		isp_hsr/crl_isp_hsr.sv SRCS hsr_tb.cpp VARGS -GZR_LAT=${lat} -GBATCH_MAX=${bm})
	target_compile_definitions(${n} PRIVATE ZR_LAT=${lat} BATCH_MAX=${bm})
endforeach()
add_test(NAME isp_hsr COMMAND isp_hsr --iters 1000 --stall 30)
set_tests_properties(isp_hsr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "hsr_tb: .* : 0 failures")
add_test(NAME isp_hsr_lat2 COMMAND isp_hsr_lat2 --iters 500 --seed 7 --stall 30)
set_tests_properties(isp_hsr_lat2 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "hsr_tb: .* : 0 failures")
add_test(NAME isp_hsr_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/hsr_unit.ngv $<TARGET_FILE:isp_hsr>)
set_tests_properties(isp_hsr_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "hsr_tb gold: .* : 0 failures")
