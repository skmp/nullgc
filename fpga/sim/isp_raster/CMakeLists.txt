#isp_raster (docs/fpga/RTL.md 6.1) : crl_isp_raster vs the model's walker , at its default parameters (5 tile y bits ,
#ty 0 .. 16) ; builds w/ a setup store latency of 5 and of 1 (the least)
set(isp_raster_rtl isp_raster/crl_isp_raster_div.sv isp_raster/crl_isp_raster_mul.sv isp_raster/crl_isp_raster.sv)
crl_bench(isp_raster TOP crl_isp_raster RTL ${isp_raster_rtl} SRCS isp_raster_tb.cpp)
crl_bench(isp_raster_l5 TOP crl_isp_raster LINT isp_raster_l5_lint RTL ${isp_raster_rtl} SRCS isp_raster_tb.cpp VARGS -GPR_LAT=5)
target_compile_definitions(isp_raster_l5 PRIVATE PR_LAT=5)
crl_bench(isp_raster_l1 TOP crl_isp_raster LINT isp_raster_l1_lint RTL ${isp_raster_rtl} SRCS isp_raster_tb.cpp VARGS -GPR_LAT=1)
target_compile_definitions(isp_raster_l1 PRIVATE PR_LAT=1)
#--lat : the first block PR_LAT + 14 clocks after a ref w/ nothing in flight (README)
add_test(NAME isp_raster COMMAND isp_raster --iters 150000 --stall 30 --lat 16)
add_test(NAME isp_raster_full_rate COMMAND isp_raster --iters 150000 --stall 0 --seed 2 --lat 16)
add_test(NAME isp_raster_l5 COMMAND isp_raster_l5 --iters 100000 --stall 50 --seed 3 --lat 19)
add_test(NAME isp_raster_l1 COMMAND isp_raster_l1 --iters 100000 --stall 20 --seed 4 --lat 15)
set_tests_properties(isp_raster isp_raster_full_rate isp_raster_l5 isp_raster_l1 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "isp_raster: .* : 0 failures")

#the golden unit test's vectors (tests/gx_golden_test.cpp) : every tile's prims
add_test(NAME isp_raster_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --gold \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/isp_raster_unit.ngv $<TARGET_FILE:isp_raster>)
set_tests_properties(isp_raster_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "isp_raster gold .* : 0 failures")

#program vectors made at test time (never committed)
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(e "cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2" "3D_Light1|grrlib/3D_Light1/3D_Light1.dol|31|20:2")
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(EXISTS ${NGC_HB}/${dol})
		add_test(NAME isp_raster_${t} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 --gx-golden \"$3\" --gx-golden-frames $4 \"$5\" > /dev/null && \"$6\" --gold \"$3\"" sh
			$<TARGET_FILE:nullGC_headless> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/isp_raster_${t}.ngv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:isp_raster>)
		set_tests_properties(isp_raster_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600
			PASS_REGULAR_EXPRESSION "isp_raster gold .* : 0 failures")
	endif()
endforeach()
#random initial registers and inputs
crl_bench(isp_raster_xr TOP crl_isp_raster LINT isp_raster_xr_lint RTL ${isp_raster_rtl} SRCS isp_raster_tb.cpp
	VARGS --x-initial unique)
add_test(NAME isp_raster_xr COMMAND isp_raster_xr --iters 30000 --stall 30 --seed 2 --lat 16 +verilator+rand+reset+2 +verilator+seed+2)
set_tests_properties(isp_raster_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "isp_raster: .* : 0 failures")
