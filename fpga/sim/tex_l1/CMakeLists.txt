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

#the lines of cube_tex's frames (the model's tsp , a recording sampler) : the dut's hit rate within 3 % of the
#model's 32 kb 2 way , every group and fill vs the model in the dut's order
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
if(EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	add_test(NAME tex_l1_cube_tex COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames 31 --gx-golden \"$2\" --gx-golden-frames 20:2 \"$3\" > /dev/null && \"$4\" --trace \"$2\"" sh
		$<TARGET_FILE:nullGC_headless> ${CMAKE_CURRENT_BINARY_DIR}/tex_l1_cube_tex.ngv ${NGC_HB}/opengx/cube_tex/cube_tex.dol
		$<TARGET_FILE:tex_l1>)
	set_tests_properties(tex_l1_cube_tex PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600
		PASS_REGULAR_EXPRESSION "tex_l1 trace: .* : 0 failures")
endif()
