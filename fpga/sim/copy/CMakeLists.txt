#fpga/rtl/copy : crl_copy , the r0 copy unit (docs/fpga/RTL.md 6.11) . copy_fuzz : random copies , the corner cases and
#the golden vectors' copies in lockstep w/ the model's copy unit (mdl_copy) , GUEST_FWD 1 and 0
set(copy_rtl common/crl_sdp.sv common/crl_fifo.sv copy/crl_copy_pkg.sv copy/crl_copy_ar.sv copy/crl_copy_fq.sv copy/crl_copy_gam.sv copy/crl_copy_walk.sv
	copy/crl_copy_fetch.sv copy/crl_copy_rf.sv copy/crl_copy_xfb.sv copy/crl_copy_tex.sv copy/crl_copy_clr.sv copy/crl_copy.sv)
crl_bench(copy_fuzz TOP crl_copy LINT copy_lint RTL ${copy_rtl} SRCS copy_fuzz.cpp)

foreach(f 1 0)
	add_test(NAME copy_fuzz_f${f} COMMAND copy_fuzz --iters 300 --fwd ${f} --seed ${f}1)
	add_test(NAME copy_dir_f${f} COMMAND copy_fuzz --directed --fwd ${f} --seed ${f}2)
	set_tests_properties(copy_fuzz_f${f} copy_dir_f${f} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
		PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures")
endforeach()
add_test(NAME copy_fuzz_nostall COMMAND copy_fuzz --iters 100 --stall 0 --seed 5)
set_tests_properties(copy_fuzz_nostall PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures")

#copies back to back , the next one's words offered while one runs
add_test(NAME copy_chain COMMAND copy_fuzz --iters 120 --chain 4 --seed 21)
add_test(NAME copy_chain_dir COMMAND copy_fuzz --directed --chain 7 --stall 0 --fwd 0 --seed 22)
set_tests_properties(copy_chain copy_chain_dir PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures")

#a reset in the middle of a copy , then a whole one ; a small guest ram and a short ddr3 latency
add_test(NAME copy_reset COMMAND copy_fuzz --iters 150 --reset 100 --seed 31)
add_test(NAME copy_small_ram COMMAND copy_fuzz --iters 300 --ram 65536 --lat 1:3 --stall 0 --chain 3 --fwd 0 --seed 32)
set_tests_properties(copy_reset copy_small_ram PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures")

#PX 2 (the plan's rate : RTL.md 6.11) and LL 4
crl_bench(copy_fuzz_px2 TOP crl_copy LINT copy_px2_lint RTL ${copy_rtl} SRCS copy_fuzz.cpp VARGS -GPX=2 -GLL=4)
add_test(NAME copy_fuzz_px2 COMMAND copy_fuzz_px2 --iters 150 --seed 13)
add_test(NAME copy_dir_px2 COMMAND copy_fuzz_px2 --directed --fwd 0 --seed 14)
set_tests_properties(copy_fuzz_px2 copy_dir_px2 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures")

#random initial registers and inputs
crl_bench(copy_fuzz_xr TOP crl_copy LINT copy_xr_lint RTL ${copy_rtl} SRCS copy_fuzz.cpp VARGS --x-initial unique)
foreach(s 1 2)
	add_test(NAME copy_fuzz_xr_s${s} COMMAND copy_fuzz_xr --iters 60 --seed ${s} +verilator+rand+reset+2 +verilator+seed+${s})
	set_tests_properties(copy_fuzz_xr_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures")
endforeach()

#the golden vectors (recorded at test time , never committed) : gold_unit , and fbo / cube_tex (fpga/sim's sim_progs)
add_test(NAME copy_gold_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\" && \"$3\" --gold \"$2\" --fwd 0" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/copy_gold_unit.ngv $<TARGET_FILE:copy_fuzz>)
set_tests_properties(copy_gold_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
	PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures" FAIL_REGULAR_EXPRESSION "copy_fuzz: [^\n]* : [1-9][0-9]* failures")
foreach(e ${sim_progs})
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(t MATCHES "^(fbo|cube_tex)$" AND EXISTS ${NGC_HB}/${dol})
		add_test(NAME copy_gold_${t} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 --gx-golden \"$3\" --gx-golden-frames $4 \"$5\" > /dev/null && \"$6\" --gold \"$3\"" sh
			$<TARGET_FILE:nullGC_headless> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/copy_gold_${t}.ngv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:copy_fuzz>)
		set_tests_properties(copy_gold_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 900
			PASS_REGULAR_EXPRESSION "copy_fuzz: .* : 0 failures" FAIL_REGULAR_EXPRESSION "copy_fuzz: [^\n]* : [1-9][0-9]* failures")
	endif()
endforeach()
