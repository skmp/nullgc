#fpga/rtl/tex_filt : texel decode , TLUT , bilinear and mip blend vs the model (docs/fpga/RTL.md 6.6) . the default
#build (PIPES 2 , TLUT 4 simple dual port copies , no output fifo) , the true dual port TLUT , one pipe , and the
#output fifo w/ back pressure , a mip lane a pipe (MIPL 2) ; the decode a tap at a time (tb_tex_filt_tap) ; a TLUT w/ too few ports must not build
set(tf_rtl common/crl_sdp.sv common/crl_fifo.sv tex_filt/crl_tex_filt_pkg.sv tex_filt/crl_tex_filt_dec.sv
	tex_filt/crl_tex_filt_dec2.sv tex_filt/crl_tex_filt_tlut.sv tex_filt/crl_tex_filt_bil.sv tex_filt/crl_tex_filt.sv)
crl_bench(tex_filt TOP crl_tex_filt RTL ${tf_rtl} SRCS tex_filt_tb.cpp)
crl_bench(tex_filt_tdp TOP crl_tex_filt LINT tex_filt_tdp_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GTLUT_PORTS=2)
crl_bench(tex_filt_p1 TOP crl_tex_filt LINT tex_filt_p1_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GPIPES=1)
target_compile_definitions(tex_filt_p1 PRIVATE TF_PIPES=1)
crl_bench(tex_filt_fifo TOP crl_tex_filt LINT tex_filt_fifo_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GFLG=4)
target_compile_definitions(tex_filt_fifo PRIVATE TF_FLG=4)
crl_bench(tex_filt_m2 TOP crl_tex_filt LINT tex_filt_m2_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GMIPL=2)
crl_bench(tex_filt_tap TOP tb_tex_filt_tap RTL tex_filt/crl_tex_filt_pkg.sv tex_filt/crl_tex_filt_dec.sv
	tex_filt/crl_tex_filt_dec2.sv ../sim/tex_filt/tb_tex_filt_tap.sv SRCS tex_filt_tap_tb.cpp)
foreach(t "tex_filt|--iters 20000 --stall 25" "tex_filt_nostall|--iters 10000 --stall 0 --seed 7"
		"tex_filt_tdp|--iters 10000 --stall 30 --seed 3" "tex_filt_p1|--iters 10000 --stall 30 --seed 5"
		"tex_filt_fifo|--iters 10000 --stall 40 --seed 9" "tex_filt_m2|--iters 10000 --stall 30 --seed 11")
	string(REPLACE "|" ";" t "${t}")
	list(GET t 0 n)
	list(GET t 1 args)
	separate_arguments(args)
	string(REPLACE "_nostall" "" exe ${n})
	add_test(NAME ${n} COMMAND ${exe} ${args})
	set_tests_properties(${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tex_filt: .* : 0 failures")
endforeach()
add_test(NAME tex_filt_tap COMMAND tex_filt_tap --iters 2000000)
set_tests_properties(tex_filt_tap PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tex_filt_tap: .* : 0 failures")
#TLUT_COPIES 2 : bilinear CI would read ports that don't exist ; the elaboration check stops it
add_test(NAME tex_filt_c2_lint COMMAND ${VERILATOR_BIN} --lint-only ${CRL_VFLAGS} -GTLUT_COPIES=2 --top-module crl_tex_filt
	${tf_rtl} WORKING_DIRECTORY ${CRL_RTL})
set_tests_properties(tex_filt_c2_lint PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120
	PASS_REGULAR_EXPRESSION "TLUT_COPIES x TLUT_PORTS must be >= 4")
#random initial registers and inputs
crl_bench(tex_filt_xr TOP crl_tex_filt LINT tex_filt_xr_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS --x-initial unique)
add_test(NAME tex_filt_xr COMMAND tex_filt_xr --iters 5000 --seed 2 +verilator+rand+reset+2 +verilator+seed+2)
set_tests_properties(tex_filt_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tex_filt: .* : 0 failures")
