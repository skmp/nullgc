#mem (docs/fpga/RTL.md 6.13) : the f2sdram arbiter and the tile engine vs tb_ddr3 , four c masters and a c model of the
#pe's other buffer ; no golden vectors (mem has no model function : bytes move unchanged)
set(mem_rtl common/crl_fifo.sv mem/crl_mem_arb.sv mem/crl_mem_te.sv mem/crl_mem.sv)
crl_bench(mem_fuzz TOP crl_mem LINT mem_lint RTL ${mem_rtl} SRCS mem_tb.cpp)
foreach(c "1|0" "2|20" "3|50" "4|35" "5|10")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 seed)
	list(GET c 1 st)
	add_test(NAME mem_fuzz_s${seed} COMMAND mem_fuzz --iters 3000 --seed ${seed} --stall ${st})
	set_tests_properties(mem_fuzz_s${seed} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
		PASS_REGULAR_EXPRESSION "mem: .* : 0 failures")
endforeach()
#the route fifo full most of the time (latency 150-200 , every master asking every clock)
foreach(s 1 2)
	add_test(NAME mem_deep_s${s} COMMAND mem_fuzz --deep --iters 1000 --seed ${s})
	set_tests_properties(mem_deep_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
		PASS_REGULAR_EXPRESSION "mem: .* : 0 failures")
endforeach()
#the bench's own check : a stray ddr3 write into a tile is seen as its next op starts
add_test(NAME mem_stray COMMAND mem_fuzz --stray --iters 400 --seed 1)
set_tests_properties(mem_stray PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "at the op's start")
add_test(NAME mem_rate COMMAND mem_fuzz --rate)
set_tests_properties(mem_rate PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "mem rate: .* : 0 failures")
#random initial registers and inputs
crl_bench(mem_fuzz_xr TOP crl_mem LINT mem_xr_lint RTL ${mem_rtl} SRCS mem_tb.cpp VARGS --x-initial unique)
foreach(s 1 2)
	add_test(NAME mem_xr_s${s} COMMAND mem_fuzz_xr --iters 1000 --seed ${s} --stall 25 +verilator+rand+reset+2 +verilator+seed+${s})
	set_tests_properties(mem_xr_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "mem: .* : 0 failures")
endforeach()
