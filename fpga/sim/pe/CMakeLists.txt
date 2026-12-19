#fpga/rtl/pe : crl_pe4 , the r0 pe (docs/fpga/RTL.md 6.8) . pe_fuzz : random quads , z port and tile buffer traffic in
#lockstep w/ the model's pe ; pe_sim : crl_sim's flow (sim_main.cpp , sim_fuzz.cpp , unchanged) w/ crl_pe4 behind its
#op api (pe_dut.cpp) : the golden vectors through the model + dut , and the op fuzz
set(pe_rtl common/crl_sdp.sv pe/crl_pe4_pkg.sv pe/crl_pe4_buf.sv pe/crl_pe4.sv)
crl_bench(pe_fuzz TOP crl_pe4 LINT pe_lint RTL ${pe_rtl} SRCS pe_fuzz.cpp)
crl_bench(pe_sim TOP crl_pe4 RTL ${pe_rtl} SRCS ../sim.h ../sim_main.cpp ../sim_fuzz.cpp pe_dut.cpp)

add_test(NAME pe_fuzz COMMAND pe_fuzz --iters 3000)
add_test(NAME pe_fuzz_stall COMMAND pe_fuzz --iters 1000 --stall 60 --seed 7)
add_test(NAME pe_fuzz_nostall COMMAND pe_fuzz --iters 1000 --stall 0 --seed 3)
set_tests_properties(pe_fuzz pe_fuzz_stall pe_fuzz_nostall PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "pe_fuzz: .* : 0 failures")

add_test(NAME pe_sim_fuzz COMMAND pe_sim --fuzz 3000)
set_tests_properties(pe_sim_fuzz PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "crl_sim fuzz: .* : 0 failures")

add_test(NAME pe_sim_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/pe_sim_unit.ngv $<TARGET_FILE:pe_sim>)
set_tests_properties(pe_sim_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "crl_sim: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "crl_sim: [^\n]* : [1-9][0-9]* mismatches")

#the program vectors (recorded at test time , never committed) : as fpga/sim's sim_<name> tests
foreach(e ${sim_progs})
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(EXISTS ${NGC_HB}/${dol})
		add_test(NAME pe_sim_${t} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 --gx-golden \"$3\" --gx-golden-frames $4 \"$5\" > /dev/null && \"$6\" \"$3\"" sh
			$<TARGET_FILE:nullGC_headless> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/pe_sim_${t}.ngv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:pe_sim>)
		set_tests_properties(pe_sim_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600
			PASS_REGULAR_EXPRESSION "crl_sim: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "crl_sim: [^\n]* : [1-9][0-9]* mismatches")
	endif()
endforeach()
#random initial registers and inputs
crl_bench(pe_fuzz_xr TOP crl_pe4 LINT pe_xr_lint RTL ${pe_rtl} SRCS pe_fuzz.cpp VARGS --x-initial unique)
foreach(s 1 2)
	add_test(NAME pe_fuzz_xr_s${s} COMMAND pe_fuzz_xr --iters 3000 --seed ${s} +verilator+rand+reset+2 +verilator+seed+${s})
	set_tests_properties(pe_fuzz_xr_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "pe_fuzz: .* : 0 failures")
endforeach()
