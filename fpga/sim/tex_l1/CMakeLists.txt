#tex_l1 (docs/fpga/RTL.md 6.5) : the texture l1 vs the model's line cache , random taps , invalidates , copies , a
#ddr3 model w/ random latency and wait states
crl_bench(tex_l1 TOP crl_tex_l1
	RTL common/crl_sdp.sv tex_l1/crl_tex_l1_fifo.sv tex_l1/crl_tex_l1_tag.sv tex_l1/crl_tex_l1_fill.sv
	tex_l1/crl_tex_l1_data.sv tex_l1/crl_tex_l1.sv
	SRCS tex_l1_tb.cpp)
foreach(c "1|25" "2|0" "3|60" "4|90")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 seed)
	list(GET c 1 st)
	add_test(NAME tex_l1_s${seed} COMMAND tex_l1 --iters 30000 --seed ${seed} --stall ${st})
	set_tests_properties(tex_l1_s${seed} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
		PASS_REGULAR_EXPRESSION "tex_l1: .* : 0 failures")
endforeach()

add_test(NAME tex_l1_rate COMMAND tex_l1 --rate)
add_test(NAME tex_l1_directed COMMAND tex_l1 --directed)
set_tests_properties(tex_l1_rate tex_l1_directed PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "tex_l1 [a-z]*: .* 0 failures")

#the lines and invalidates of a homebrew's frames (the model's tsp , a recording sampler) : the dut's fills = the
#model's 32 kb 2 way misses , every group and fill vs the model in its order ; cube_tex (fits) , fbo and 3D_sample3
#(efb copies to textures : range invalidates , misses) , guest byte order both ways
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(c "opengx/cube_tex/cube_tex|1" "opengx/fbo/fbo|0" "grrlib/3D_sample3/3D_sample3|1")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 dol)
	list(GET c 1 fwd)
	get_filename_component(n ${dol} NAME)
	if(EXISTS ${NGC_HB}/${dol}.dol)
		add_test(NAME tex_l1_${n} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames 31 --gx-golden \"$2\" --gx-golden-frames 20:2 \"$3\" > /dev/null && \"$4\" --trace \"$2\" --fwd $5" sh
			$<TARGET_FILE:nullGC_headless> ${CMAKE_CURRENT_BINARY_DIR}/tex_l1_${n}.ngv ${NGC_HB}/${dol}.dol
			$<TARGET_FILE:tex_l1> ${fwd})
		set_tests_properties(tex_l1_${n} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 900
			PASS_REGULAR_EXPRESSION "tex_l1 trace: .* : 0 failures")
	endif()
endforeach()
#random initial registers and inputs
crl_bench(tex_l1_xr TOP crl_tex_l1 LINT tex_l1_xr_lint
	RTL common/crl_sdp.sv tex_l1/crl_tex_l1_fifo.sv tex_l1/crl_tex_l1_tag.sv tex_l1/crl_tex_l1_fill.sv
	tex_l1/crl_tex_l1_data.sv tex_l1/crl_tex_l1.sv
	SRCS tex_l1_tb.cpp VARGS --x-initial unique)
add_test(NAME tex_l1_xr COMMAND tex_l1_xr --iters 10000 --seed 2 +verilator+rand+reset+2 +verilator+seed+2)
add_test(NAME tex_l1_xr_directed COMMAND tex_l1_xr --directed --seed 5 +verilator+rand+reset+2 +verilator+seed+5)
set_tests_properties(tex_l1_xr tex_l1_xr_directed PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "tex_l1[a-z ]*: .* 0 failures")
