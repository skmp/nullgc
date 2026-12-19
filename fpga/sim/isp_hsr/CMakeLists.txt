#crl_isp_hsr (docs/fpga/RTL.md 6.2) : the model's isp vs the dut on random tiles , and the golden unit vector tile by
#tile (sim_unit.ngv , the only vector w/ every z function)
#isp_hsr : the defaults ; isp_hsr_lat2 : ZR_LAT 2 , ZR_IN 0 , BATCH_MAX 5 , TYW 4 (no ty 16)
foreach(lat 1 2)
	if(lat EQUAL 1)
		set(n isp_hsr)
		set(bm 32)
		set(zi 1)
		set(ty 5)
	else()
		set(n isp_hsr_lat${lat})
		set(bm 5)
		set(zi 0)
		set(ty 4)
	endif()
	crl_bench(${n} TOP crl_isp_hsr LINT ${n}_lint RTL isp_hsr/crl_isp_hsr_pkg.sv common/crl_skid.sv isp_hsr/crl_isp_hsr_ram.sv
		isp_hsr/crl_isp_hsr_zl.sv isp_hsr/crl_isp_hsr_tbuf.sv isp_hsr/crl_isp_hsr_cut.sv isp_hsr/crl_isp_hsr_spq.sv
		isp_hsr/crl_isp_hsr.sv SRCS hsr_tb.cpp VARGS -GZR_LAT=${lat} -GZR_IN=${zi} -GBATCH_MAX=${bm} -GTYW=${ty})
	target_compile_definitions(${n} PRIVATE ZR_LAT=${lat} BATCH_MAX=${bm} TYW=${ty})
endforeach()
#random initial registers and inputs
crl_bench(isp_hsr_xr TOP crl_isp_hsr LINT isp_hsr_xr_lint RTL isp_hsr/crl_isp_hsr_pkg.sv common/crl_skid.sv
	isp_hsr/crl_isp_hsr_ram.sv isp_hsr/crl_isp_hsr_zl.sv isp_hsr/crl_isp_hsr_tbuf.sv isp_hsr/crl_isp_hsr_cut.sv
	isp_hsr/crl_isp_hsr_spq.sv isp_hsr/crl_isp_hsr.sv SRCS hsr_tb.cpp VARGS --x-initial unique)
target_compile_definitions(isp_hsr_xr PRIVATE ZR_LAT=1 BATCH_MAX=32 TYW=5)
add_test(NAME isp_hsr_xr COMMAND isp_hsr_xr --iters 300 --stall 30 --seed 1 +verilator+rand+reset+2 +verilator+seed+1)
set_tests_properties(isp_hsr_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "hsr_tb: .* : 0 failures")
add_test(NAME isp_hsr COMMAND isp_hsr --iters 1000 --stall 30)
set_tests_properties(isp_hsr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "hsr_tb: .* : 0 failures")
add_test(NAME isp_hsr_lat2 COMMAND isp_hsr_lat2 --iters 500 --seed 7 --stall 30)
set_tests_properties(isp_hsr_lat2 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "hsr_tb: .* : 0 failures")
add_test(NAME isp_hsr_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/hsr_unit.ngv $<TARGET_FILE:isp_hsr>)
set_tests_properties(isp_hsr_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "hsr_tb gold: .* : 0 failures")
