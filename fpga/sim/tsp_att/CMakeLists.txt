#fpga/rtl/tsp_att : spans -> quads (z , fog z , colours) and texcoords w/ the divide , vs mdl_att_start / mdl_att_quad .
#tsp_att : the default params (DIV 2 , NCOL 1) ; tsp_att_d1 : DIV 1 w/ the small queues , 4 contexts , PR_LAT 1 ;
#tsp_att_d4n2 : DIV 4 , NCOL 2 , 16 contexts , PR_LAT 3 , TYW 4 ; tsp_att_xr : the default w/ random initial registers ;
#tsp_att_dl : the divide lane alone
set(tsp_att_rtl common/crl_fifo.sv tsp_att/crl_tsp_att_pkg.sv tsp_att/crl_tsp_att_smul.sv
	tsp_att/crl_tsp_att_div.sv tsp_att/crl_tsp_att_start.sv tsp_att/crl_tsp_att_quad.sv tsp_att/crl_tsp_att_dl.sv
	tsp_att/crl_tsp_att_tf.sv tsp_att/crl_tsp_att_tc.sv tsp_att/crl_tsp_att_mfifo.sv tsp_att/crl_tsp_att.sv
	common/crl_mlab.sv)
crl_bench(tsp_att TOP crl_tsp_att RTL ${tsp_att_rtl} SRCS tsp_att_tb.cpp)
crl_bench(tsp_att_d1 TOP crl_tsp_att RTL ${tsp_att_rtl} SRCS tsp_att_tb.cpp
	VARGS -GDIV=1 -GPR_LAT=1 -GCTX=4 -GLG_SQ=1 -GLG_CF=2)
target_compile_definitions(tsp_att_d1 PRIVATE TSP_PRLAT=1 TSP_DIV=1)
crl_bench(tsp_att_d4n2 TOP crl_tsp_att RTL ${tsp_att_rtl} SRCS tsp_att_tb.cpp
	VARGS -GDIV=4 -GNCOL=2 -GPR_LAT=3 -GCTX=16 -GTYW=4)
target_compile_definitions(tsp_att_d4n2 PRIVATE TSP_PRLAT=3 TSP_TYW=4 TSP_DIV=4 TSP_NCOL=2)
crl_bench(tsp_att_xr TOP crl_tsp_att RTL ${tsp_att_rtl} SRCS tsp_att_tb.cpp VARGS --x-initial unique)
crl_bench(tsp_att_dl TOP crl_tsp_att_dl RTL tsp_att/crl_tsp_att_pkg.sv tsp_att/crl_tsp_att_div.sv
	tsp_att/crl_tsp_att_dl.sv SRCS tsp_att_dl_tb.cpp)
function(tsp_att_test name)
	add_test(NAME ${name} COMMAND ${ARGN})
	set_tests_properties(${name} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tsp_att_(dl_)?tb: .* 0 failures")
endfunction()
#fuzz : stalls on every stream at 30 % , and at 90 % (the control hazards : a context reused while its stores are
#still read , the coordinate credits)
foreach(s 1 2 3)
	tsp_att_test(tsp_att_s${s} tsp_att --iters 1000 --seed ${s} --stall 30)
endforeach()
tsp_att_test(tsp_att_s90 tsp_att --iters 400 --seed 5 --stall 90)
tsp_att_test(tsp_att_d1 tsp_att_d1 --iters 600 --seed 4 --stall 30)
tsp_att_test(tsp_att_d1_s90 tsp_att_d1 --iters 300 --seed 6 --stall 90)
tsp_att_test(tsp_att_d4n2 tsp_att_d4n2 --iters 600 --seed 4 --stall 30)
tsp_att_test(tsp_att_d4n2_s90 tsp_att_d4n2 --iters 300 --seed 7 --stall 90)
tsp_att_test(tsp_att_xr tsp_att_xr --iters 300 --seed 8 --stall 30 +verilator+rand+reset+2 +verilator+seed+8)
#(seeds that start w/ valids up)
foreach(s 7013 7019)
	tsp_att_test(tsp_att_xr_s${s} tsp_att_xr --iters 100 --seed ${s} --stall 30 +verilator+rand+reset+2 +verilator+seed+${s})
endforeach()
tsp_att_test(tsp_att_dl tsp_att_dl --iters 2000000 --seed 1)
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
