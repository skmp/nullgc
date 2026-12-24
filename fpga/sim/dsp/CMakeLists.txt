#crl_dsp , the audio dsp (docs/fpga/DSP.md) vs the c++ lle core (src/gc/dsp) , on its own (w/ the renderer : fpga/sim/ff)
#dsp_rec : nullGC_headless that records what the dsp gets from outside , for local runs of real ucodes (never committed)
add_executable(dsp_rec ${CMAKE_SOURCE_DIR}/src/nullGC.cpp dsp_rec.cpp dsp_env.h)
target_link_libraries(dsp_rec PRIVATE ngc_core)
foreach(s _Z8dsp_execR13dsp_lle_state _Z11dsp_dmem_wrR13dsp_lle_statett _Z17dsp_lle_stats_aidv _Z10g_copy_outPvjj)
	target_link_options(dsp_rec PRIVATE -Wl,--wrap=${s})
endforeach()

set(dsp_rtl common/crl_mlab.sv dsp/crl_dsp_pkg.sv dsp/crl_dsp_ram.sv dsp/crl_dsp_dp.sv dsp/crl_dsp_stk.sv dsp/crl_dsp_dec.sv
	dsp/crl_dsp_step.sv dsp/crl_dsp_agu.sv dsp/crl_dsp_mem.sv dsp/crl_dsp_sh.sv dsp/crl_dsp_alu.sv dsp/crl_dsp_seq.sv dsp/crl_dsp_cache.sv dsp/crl_dsp_acc.sv
	dsp/crl_dsp_dma.sv dsp/crl_dsp_port.sv dsp/crl_dsp_io.sv dsp/crl_dsp.sv
	dsp/crl_dsp_cdc.sv dsp/crl_dsp_cnt.sv dsp/crl_dsp_top.sv)
set(dsp_src dsp_tb.cpp dsp_rand.cpp dsp_prog.cpp dsp_replay.cpp dsp_dut.h dsp_env.h)
#dsp_tb<n> : n sets of the accelerator's cache (2 : 4 lines ; 32 , 64 : 4 and 8 M10K of data) , for comparisons , not built by itself
foreach(b "dsp_tb|16" "dsp_tb2|2" "dsp_tb32|32" "dsp_tb64|64")
	string(REPLACE "|" ";" b "${b}")
	list(GET b 0 t)
	list(GET b 1 n)
	crl_bench(${t} TOP crl_dsp RTL ${dsp_rtl} SRCS ${dsp_src} VARGS -O3 -GSETS=${n})
	target_link_options(${t} PRIVATE -Wl,--wrap=_Z11dsp_dmem_wrR13dsp_lle_statett)
	if(NOT n EQUAL 16)
		set_target_properties(${t} PROPERTIES EXCLUDE_FROM_ALL ON)
	endif()
endforeach()

#random initial registers
crl_bench(dsp_xr TOP crl_dsp LINT dsp_xr_lint RTL ${dsp_rtl} SRCS ${dsp_src} VARGS -O3 --x-initial unique)
target_link_options(dsp_xr PRIVATE -Wl,--wrap=_Z11dsp_dmem_wrR13dsp_lle_statett)
#the cpu side behind its clock crossing
crl_bench(dsp_cdc_tb TOP crl_dsp_top RTL ${dsp_rtl} SRCS dsp_cdc_tb.cpp VARGS -O3)
crl_bench(dsp_cdc_xr TOP crl_dsp_top RTL ${dsp_rtl} SRCS dsp_cdc_tb.cpp VARGS -O3 --x-initial unique)

set(dsp_tests)
macro(dsp_test name re)
	add_test(NAME ${name} COMMAND ${ARGN})
	set_tests_properties(${name} PROPERTIES PASS_REGULAR_EXPRESSION "${re}")
	list(APPEND dsp_tests ${name})
endmacro()
#each opcode by itself , in 16 parts : random state , all of it compared
foreach(i RANGE 15)
	dsp_test(dsp_single_${i} "dsp-single: 0 failures" dsp_tb --single ${i}/16 --iters 150 --seed ${i})
endforeach()
#random programs : loops , stacks , exceptions , registers ; what each has to have covered
set(all "dsp-random: 0 failures.*instructions 125 of 125 , parallel halves 25 of 25 , pairs 1574 of 1574")
dsp_test(dsp_random_1 "${all}" dsp_tb --random --iters 50000 --seed 1 --cover)
dsp_test(dsp_random_2 "${all}" dsp_tb --random --iters 50000 --seed 2 --lat 100 --stall 50 --cover)
dsp_test(dsp_random_3 "${all}" dsp_tb --random --iters 50000 --seed 3 --lat 0 --stall 0 --cover)
dsp_test(dsp_random_4 "${all}" dsp_tb --random --iters 200000 --len 40 --seed 4 --cover)
dsp_test(dsp_vectors "dsp-vectors: 0 failures" dsp_tb --vectors ${CMAKE_SOURCE_DIR}/tests/data/dsp_wii_ops.bin)
#our own programs : mails , interrupts , dma , reset , what follows a dma , the clocks things take
dsp_test(dsp_prog "dsp-programs: 0 failures" dsp_tb --programs)
dsp_test(dsp_prog_slow "dsp-programs: 0 failures" dsp_tb --programs --lat 150 --stall 60 --seed 2)
set(xr +verilator+rand+reset+2 +verilator+seed+5)
dsp_test(dsp_xr_single "dsp-single: 0 failures" dsp_xr --single 5/16 --iters 50 --seed 30 ${xr})
dsp_test(dsp_xr_random "dsp-random: 0 failures" dsp_xr --random --iters 30000 --seed 5 ${xr})
dsp_test(dsp_xr_prog "dsp-programs: 0 failures" dsp_xr --programs --seed 3 ${xr})
dsp_test(dsp_cdc "dsp-cdc: .* : 0 failures" dsp_cdc_tb --iters 100)
dsp_test(dsp_cdc_xr "dsp-cdc: .* : 0 failures" dsp_cdc_xr --iters 40 --seed 2 ${xr})
set_tests_properties(${dsp_tests} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300)
