#cp (docs/fpga/RTL.md 6.12) : crl_cp alone , everything below it in c (cp_tb.cpp) : the golden vectors through mdl_cmd ,
#random segments , the directed tests (errors , ring , soft reset , aperture , DBG)
set(cp_rtl cp/crl_cp_pkg.sv common/crl_fifo.sv cp/crl_cp_ram.sv cp/crl_cp_bfifo.sv common/crl_mlab.sv su/crl_su_m27.sv su/crl_su_m18.sv su/crl_su_vc.sv su/crl_su_rd.sv
	su/crl_su_op.sv su/crl_su_geo.sv su/crl_su_pl.sv su/crl_su.sv
	cp/crl_cp_mm.sv cp/crl_cp_ring.sv
	cp/crl_cp_list.sv cp/crl_cp_rec.sv cp/crl_cp_st.sv cp/crl_cp_iss.sv cp/crl_cp_seq.sv cp/crl_cp_reg.sv cp/crl_cp.sv)
crl_bench(cp_sim TOP crl_cp LINT cp_lint RTL ${cp_rtl} SRCS cp_tb.cpp)

#the memory master alone : its early loads (ca , cn , the write's registers) under random waitrequest , gaps and hold
crl_bench(cp_mm TOP crl_cp_mm RTL common/crl_fifo.sv cp/crl_cp_mm.sv SRCS cp_mm_tb.cpp VARGS --x-initial unique)
foreach(c "4|0" "1|25" "2|60" "3|90")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 s)
	list(GET c 1 p)
	add_test(NAME cp_mm_rand_s${s} COMMAND cp_mm --iters 20000 --seed ${s} --stall ${p} +verilator+rand+reset+2 +verilator+seed+${s})
	set_tests_properties(cp_mm_rand_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_mm: .* : 0 failures"
		FAIL_REGULAR_EXPRESSION "Error|Assertion")
endforeach()

#the golden unit test's vectors (tests/gx_golden_test.cpp) , w/ compact prims : the core takes nothing else
add_test(NAME cp_unit COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/cp_unit.ngv $<TARGET_FILE:cp_sim>)
set_tests_properties(cp_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_tb gold .* : 0 failures")

#random segments : stalls , long pipe / tile engine delays , ddr3 latency 20-200 w/ 30 % wait states , the guest byte
#order forward and a small ring , big segments (340 tiles , many refs)
foreach(c "s1|--rand 500 --seed 1 --stall 30" "long|--rand 200 --seed 2 --long" "biglong|--rand 30 --seed 5 --big --long" "far|--rand 6 --seed 6 --big --far" "lat|--rand 300 --seed 3 --lat 20:200 --wait 30"
		"fwd|--rand 300 --seed 4 --fwd --ring 4096" "big|--rand 40 --seed 5 --big")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 a)
	separate_arguments(a)
	add_test(NAME cp_rand_${n} COMMAND cp_sim ${a})
	set_tests_properties(cp_rand_${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_tb rand: .* : 0 failures")
endforeach()
add_test(NAME cp_directed COMMAND cp_sim --directed)
add_test(NAME cp_directed_lat COMMAND cp_sim --directed --seed 7 --stall 20 --lat 20:200 --wait 30)
set_tests_properties(cp_directed cp_directed_lat PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "cp_tb directed: .* : 0 failures")

#8 setup slots (the slot ring wraps , setup drains often)
crl_bench(cp_s8 TOP crl_cp LINT cp_s8_lint RTL ${cp_rtl} SRCS cp_tb.cpp VARGS -GSETUP_SLOTS=8)
target_compile_definitions(cp_s8 PRIVATE SETUP_SLOTS=8)
add_test(NAME cp_s8_rand COMMAND cp_s8 --rand 300 --seed 8 --stall 20)
add_test(NAME cp_s8_stall COMMAND cp_s8 --rand 200 --seed 103 --stall 75 --lat 1:3)
set_tests_properties(cp_s8_rand cp_s8_stall PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_tb rand: .* : 0 failures")
add_test(NAME cp_s8_unit COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\" --lat 20:200 --wait 30" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/cp_s8_unit.ngv $<TARGET_FILE:cp_s8>)
set_tests_properties(cp_s8_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_tb gold .* : 0 failures")

#STRIPS (crl_cp_rec) : strip records , list records too : what their triangles give vs gx_prim_setup's (the box as xc_test makes it)
foreach(s 1 2)
	crl_bench(cp_st${s} TOP crl_cp LINT cp_st${s}_lint RTL ${cp_rtl} SRCS cp_tb.cpp VARGS -GSTRIPS=${s} --x-initial unique)
	target_compile_definitions(cp_st${s} PRIVATE STRIPS=${s})
	foreach(c "s1|--rand 300 --seed 1 --stall 30" "s2|--rand 200 --seed 2 --stall 0" "long|--rand 100 --seed 2 --long" "big|--rand 20 --seed 5 --big" "lat|--rand 200 --seed 3 --lat 20:200 --wait 30"
			"s80|--rand 60 --seed 101 --stall 80" "bw|--rand 60 --seed 4 --bw 0.12")
		string(REPLACE "|" ";" c "${c}")
		list(GET c 0 n)
		list(GET c 1 a)
		separate_arguments(a)
		add_test(NAME cp_st${s}_${n} COMMAND cp_st${s} ${a} +verilator+rand+reset+2 +verilator+seed+${s})
		set_tests_properties(cp_st${s}_${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_tb rand: .* : 0 failures")
	endforeach()
	add_test(NAME cp_st${s}_directed COMMAND cp_st${s} --directed --seed 7 --stall 20)
	set_tests_properties(cp_st${s}_directed PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "cp_tb directed: .* : 0 failures")
endforeach()

#random initial registers and inputs
crl_bench(cp_xr TOP crl_cp LINT cp_xr_lint RTL ${cp_rtl} SRCS cp_tb.cpp VARGS --x-initial unique)
add_test(NAME cp_xr COMMAND cp_xr --rand 150 --seed 9 --stall 20 +verilator+rand+reset+2 +verilator+seed+9)
add_test(NAME cp_xr_s101 COMMAND cp_xr --rand 50 --seed 101 --stall 80 +verilator+rand+reset+2 +verilator+seed+101)
add_test(NAME cp_xr_directed COMMAND cp_xr --directed --seed 10 +verilator+rand+reset+2 +verilator+seed+10)
set_tests_properties(cp_xr cp_xr_s101 cp_xr_directed PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "cp_tb [a-z]*: .* : 0 failures")

#homebrew frames through mdl_cmd (recorded at test time) : cube_tex , fbo (efb copies) , 3D_Light1 (many refs a tile) ,
#the 240p suite's menu (many small segments)
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(c "opengx/cube_tex/cube_tex|31|20:2|" "opengx/fbo/fbo|31|20:2|--fwd" "grrlib/3D_Light1/3D_Light1|31|20:2|--lat 20:200 --wait 30"
		"240p/240pSuite-1.10b|141|60:2|--stall 20")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 dol)
	list(GET c 1 nf)
	list(GET c 2 fr)
	list(GET c 3 a)
	get_filename_component(n ${dol} NAME)
	if(EXISTS ${NGC_HB}/${dol}.dol)
		add_test(NAME cp_${n} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $5 --gx-prims compact --gx-golden \"$2\" --gx-golden-frames $6 \"$3\" > /dev/null && \"$4\" --gold \"$2\" $7" sh
			$<TARGET_FILE:nullGC_headless> ${CMAKE_CURRENT_BINARY_DIR}/cp_${n}.ngv ${NGC_HB}/${dol}.dol
			$<TARGET_FILE:cp_sim> ${nf} ${fr} "${a}")
		set_tests_properties(cp_${n} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 1200 PASS_REGULAR_EXPRESSION "cp_tb gold .* : 0 failures")
	endif()
endforeach()
