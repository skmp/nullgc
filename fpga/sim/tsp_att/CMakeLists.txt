#fpga/rtl/tsp_att : spans -> quads (z , fog z , colours) and texcoords w/ the divide , vs mdl_att_start / mdl_att_quad .
#tsp_att : the default params (DIV 1 , NCOL 1) ; tsp_att_d2n2 : DIV 2 , NCOL 2
set(tsp_att_rtl common/crl_fifo.sv tsp_att/crl_tsp_att_pkg.sv tsp_att/crl_tsp_att_smul.sv
	tsp_att/crl_tsp_att_div.sv tsp_att/crl_tsp_att_start.sv tsp_att/crl_tsp_att_quad.sv tsp_att/crl_tsp_att_dl.sv
	tsp_att/crl_tsp_att_tc.sv tsp_att/crl_tsp_att.sv)
crl_bench(tsp_att TOP crl_tsp_att RTL ${tsp_att_rtl} SRCS tsp_att_tb.cpp)
crl_bench(tsp_att_d2n2 TOP crl_tsp_att RTL ${tsp_att_rtl} SRCS tsp_att_tb.cpp VARGS -GDIV=2 -GNCOL=2)
foreach(s 1 2 3)
	add_test(NAME tsp_att_s${s} COMMAND tsp_att --iters 1000 --seed ${s} --stall 30)
	set_tests_properties(tsp_att_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tsp_att_tb: .* 0 failures")
endforeach()
add_test(NAME tsp_att_d2n2 COMMAND tsp_att_d2n2 --iters 600 --seed 4 --stall 30)
set_tests_properties(tsp_att_d2n2 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tsp_att_tb: .* 0 failures")
#the golden unit test's vectors : every span the model walks
add_test(NAME tsp_att_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --ngv \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/tsp_att_unit.ngv $<TARGET_FILE:tsp_att>)
set_tests_properties(tsp_att_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "tsp_att_tb: .* 0 failures")
#program vectors (made at test time , never committed) : perspective texturing , lit geometry
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(e "cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2" "3D_Light1|grrlib/3D_Light1/3D_Light1.dol|31|20:2")
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(EXISTS ${NGC_HB}/${dol})
		add_test(NAME tsp_att_${t} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 --gx-golden \"$3\" --gx-golden-frames $4 \"$5\" > /dev/null && \"$6\" --ngv \"$3\"" sh
			$<TARGET_FILE:nullGC_headless> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/tsp_att_${t}.ngv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:tsp_att>)
		set_tests_properties(tsp_att_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "tsp_att_tb: .* 0 failures")
	endif()
endforeach()
