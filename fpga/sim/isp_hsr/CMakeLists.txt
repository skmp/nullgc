#crl_isp_hsr (docs/fpga/RTL.md 6.2) : the model's isp vs the dut on random tiles , and the golden unit vector tile by
#tile (sim_unit.ngv , the only vector w/ every z function)
#isp_hsr : the defaults ; isp_hsr_lat2 : ZR_LAT 2 , ZR_IN 0 , BATCH_MAX 5 , TYW 4 (no ty 16) ; isp_hsr_l1 , _l3 : the
#shortest and the longest z read (ZR_LAT + ZR_IN 1 , 3 ; the forwards' compares look at other stages)
foreach(c "isp_hsr|1|1|32|5" "isp_hsr_lat2|2|0|5|4" "isp_hsr_l1|1|0|32|5" "isp_hsr_l3|2|1|32|5")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 lat)
	list(GET c 2 zi)
	list(GET c 3 bm)
	list(GET c 4 ty)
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
add_test(NAME isp_hsr_l1 COMMAND isp_hsr_l1 --iters 500 --seed 8 --stall 30)
add_test(NAME isp_hsr_l3 COMMAND isp_hsr_l3 --iters 500 --seed 9 --stall 30)
set_tests_properties(isp_hsr_lat2 isp_hsr_l1 isp_hsr_l3 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "hsr_tb: .* : 0 failures")
add_test(NAME isp_hsr_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/hsr_unit.ngv $<TARGET_FILE:isp_hsr>)
set_tests_properties(isp_hsr_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "hsr_tb gold: .* : 0 failures")
