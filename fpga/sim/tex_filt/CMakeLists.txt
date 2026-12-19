#fpga/rtl/tex_filt : texel decode , TLUT , bilinear and mip blend vs the model (docs/fpga/RTL.md 6.6) . the default
#build (PIPES 2 , TLUT 4 simple dual port copies , no output fifo) , the true dual port TLUT , one pipe , and the
#output fifo w/ back pressure
set(tf_rtl common/crl_sdp.sv common/crl_fifo.sv tex_filt/crl_tex_filt_pkg.sv tex_filt/crl_tex_filt_dec.sv
	tex_filt/crl_tex_filt_dec2.sv tex_filt/crl_tex_filt_tlut.sv tex_filt/crl_tex_filt_bil.sv tex_filt/crl_tex_filt.sv)
crl_bench(tex_filt TOP crl_tex_filt RTL ${tf_rtl} SRCS tex_filt_tb.cpp)
crl_bench(tex_filt_tdp TOP crl_tex_filt LINT tex_filt_tdp_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GTLUT_PORTS=2)
crl_bench(tex_filt_p1 TOP crl_tex_filt LINT tex_filt_p1_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GPIPES=1)
target_compile_definitions(tex_filt_p1 PRIVATE TF_PIPES=1)
crl_bench(tex_filt_fifo TOP crl_tex_filt LINT tex_filt_fifo_lint RTL ${tf_rtl} SRCS tex_filt_tb.cpp VARGS -GFLG=4)
target_compile_definitions(tex_filt_fifo PRIVATE TF_FLG=4)
foreach(t "tex_filt|--iters 20000 --stall 25" "tex_filt_nostall|--iters 10000 --stall 0 --seed 7"
		"tex_filt_tdp|--iters 10000 --stall 30 --seed 3" "tex_filt_p1|--iters 10000 --stall 30 --seed 5"
		"tex_filt_fifo|--iters 10000 --stall 40 --seed 9")
	string(REPLACE "|" ";" t "${t}")
	list(GET t 0 n)
	list(GET t 1 args)
	separate_arguments(args)
	string(REPLACE "_nostall" "" exe ${n})
	add_test(NAME ${n} COMMAND ${exe} ${args})
	set_tests_properties(${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "tex_filt: .* : 0 failures")
endforeach()
