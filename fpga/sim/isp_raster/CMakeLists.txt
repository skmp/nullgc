#isp_raster (docs/fpga/RTL.md 6.1) : crl_isp_raster vs the model's walker . the bench's dut has 5 tile y bits (tile row 16 ,
#y 512-527) ; a second build w/ a setup store latency of 5
set(isp_raster_rtl isp_raster/crl_isp_raster_div.sv isp_raster/crl_isp_raster_mul.sv isp_raster/crl_isp_raster.sv)
crl_bench(isp_raster TOP crl_isp_raster RTL ${isp_raster_rtl} SRCS isp_raster_tb.cpp VARGS -GTYW=5)
crl_bench(isp_raster_l5 TOP crl_isp_raster LINT isp_raster_l5_lint RTL ${isp_raster_rtl} SRCS isp_raster_tb.cpp VARGS -GTYW=5 -GPR_LAT=5)
target_compile_definitions(isp_raster_l5 PRIVATE PR_LAT=5)
add_test(NAME isp_raster COMMAND isp_raster --iters 20000 --stall 30)
add_test(NAME isp_raster_full_rate COMMAND isp_raster --iters 20000 --stall 0 --seed 2)
add_test(NAME isp_raster_l5 COMMAND isp_raster_l5 --iters 10000 --stall 50 --seed 3)
set_tests_properties(isp_raster isp_raster_full_rate isp_raster_l5 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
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
