#crl_dsp , the audio dsp (docs/fpga/DSP.md) vs the c++ lle core (src/gc/dsp) . no other unit instantiates it
#dsp_rec : nullGC_headless that records what the dsp gets from outside , for local runs of real ucodes (never committed)
add_executable(dsp_rec ${CMAKE_SOURCE_DIR}/src/nullGC.cpp dsp_rec.cpp dsp_env.h)
target_link_libraries(dsp_rec PRIVATE ngc_core)
foreach(s _Z8dsp_execR13dsp_lle_state _Z11dsp_dmem_wrR13dsp_lle_statett _Z17dsp_lle_stats_aidv _Z10g_copy_outPvjj)
	target_link_options(dsp_rec PRIVATE -Wl,--wrap=${s})
endforeach()

set(dsp_rtl common/crl_mlab.sv dsp/crl_dsp_pkg.sv dsp/crl_dsp_ram.sv dsp/crl_dsp_dp.sv dsp/crl_dsp_stk.sv dsp/crl_dsp_dec.sv
	dsp/crl_dsp_step.sv dsp/crl_dsp_agu.sv dsp/crl_dsp_mem.sv dsp/crl_dsp_sh.sv dsp/crl_dsp_alu.sv dsp/crl_dsp_seq.sv dsp/crl_dsp_cache.sv dsp/crl_dsp_acc.sv
	dsp/crl_dsp_dma.sv dsp/crl_dsp_port.sv dsp/crl_dsp_io.sv dsp/crl_dsp.sv
	dsp/crl_dsp_cdc.sv dsp/crl_dsp_top.sv)
set(dsp_src dsp_tb.cpp dsp_rand.cpp dsp_prog.cpp dsp_replay.cpp dsp_dut.h dsp_env.h)
#dsp_tb<n> : n sets of the accelerator's cache (4 and 8 M10K of data) , for comparisons , not built by itself
foreach(b "dsp_tb|16" "dsp_tb32|32" "dsp_tb64|64")
	string(REPLACE "|" ";" b "${b}")
	list(GET b 0 t)
	list(GET b 1 n)
	crl_bench(${t} TOP crl_dsp RTL ${dsp_rtl} SRCS ${dsp_src} VARGS -O3 -GSETS=${n})
	target_link_options(${t} PRIVATE -Wl,--wrap=_Z11dsp_dmem_wrR13dsp_lle_statett)
	if(NOT n EQUAL 16)
		set_target_properties(${t} PROPERTIES EXCLUDE_FROM_ALL ON)
	endif()
endforeach()

#the cpu side behind its clock crossing
crl_bench(dsp_cdc_tb TOP crl_dsp_top RTL ${dsp_rtl} SRCS dsp_cdc_tb.cpp VARGS -O3)
