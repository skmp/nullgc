#the whole of the fpga's side (docs/fpga/BOARD.md 9) but the hps atoms and the plls : crl_ff.sv . ff_sim : the renderer and the
#audio dsp at once on one ddr3 ; ff_dsp_sim : w/ the core's stub , the dsp alone (fast)
if(NOT TARGET clipper)
	return()
endif()
get_directory_property(core_rtl DIRECTORY ../core DEFINITION core_rtl)
get_directory_property(CORE_THREADS DIRECTORY ../core DEFINITION CORE_THREADS)
get_directory_property(dsp_rtl DIRECTORY ../dsp DEFINITION dsp_rtl)
get_directory_property(board_rtl DIRECTORY ../board DEFINITION BOARD_RTL)
set(ff_rtl ${core_rtl} ${board_rtl} board/crl_de10_term.sv ${dsp_rtl} board/crl_de10_dsp.sv ../sim/ff/crl_ff.sv)
list(REMOVE_DUPLICATES ff_rtl)
crl_bench(ff_sim TOP crl_ff RTL ${ff_rtl} SRCS ff_tb.cpp ff_io.cpp ff_io.h VARGS -O3 --threads ${CORE_THREADS})
crl_bench(ff_dsp_sim TOP crl_ff RTL ${ff_rtl} SRCS ff_tb.cpp ff_io.cpp ff_io.h VARGS -O3 -GCORE_STUB=1)
foreach(t ff_sim ff_dsp_sim)
	target_link_libraries(${t} PRIVATE clipper ngc_core)
	target_include_directories(${t} PRIVATE ${CMAKE_SOURCE_DIR}/fpga/sim)
endforeach()

set(ff_tests)
macro(ff_test name)
	add_test(NAME ${name} COMMAND ${ARGN})
	list(APPEND ff_tests ${name})
endmacro()
ff_test(ff_dsp_jobs ff_dsp_sim --jobs 60)
#the jobs' ends by the dsp's interrupt
ff_test(ff_dsp_irq ff_dsp_sim --jobs 60 --irq --seed 5)
ff_test(ff_dsp_jobs_slow ff_dsp_sim --jobs 40 --seed 2 --dsp-lat 80:200 --ddr-wait 50 --ddr-bw 0.3)
ff_test(ff_dsp_resets ff_dsp_sim --jobs 10 --resets 60 --seed 3)
#the golden unit test's vectors next to the dsp's jobs
foreach(c "unit|--jobs 20" "unit_slow|--jobs 20 --seed 2 --ddr-lat 100:200 --ddr-wait 30 --ddr-bw 0.5 --dsp-lat 60:120"
		"resets|--jobs 10 --resets 5 --seed 3" "resets_slow|--jobs 10 --resets 5 --seed 4 --ddr-lat 150:400 --ddr-wait 50 --dsp-lat 60:200")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 x)
	add_test(NAME ff_${n} COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" \"$2\" -q ${x}" sh
		$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/ff_${n}.ngv $<TARGET_FILE:ff_sim>)
	list(APPEND ff_tests ff_${n})
endforeach()
set_tests_properties(${ff_tests} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
	PASS_REGULAR_EXPRESSION "ff_sim: .* , 0 failures" FAIL_REGULAR_EXPRESSION "FAIL")

#--dsp fpga (src/gc/dsp/dsp_fpga.cpp) w/o a board . ff_emu_sim : against --dsp lle , a ucode and a boot loader of ours
crl_bench(ff_emu_sim TOP crl_ff RTL ${ff_rtl} SRCS ff_emu_tb.cpp ff_io.cpp ff_io.h VARGS -O3 -GCORE_STUB=1)
#nullGC on it : the dsp alone (--gx-backend clipper is the sw renderer behind late fences , tests/fence : both interrupts , games
#run) ; the renderer too
crl_bench(nullGC_dspsim TOP crl_ff RTL ${ff_rtl} SRCS ${CMAKE_SOURCE_DIR}/src/nullGC.cpp ${CMAKE_SOURCE_DIR}/tests/fence/fencesim.cpp ff_null.cpp ff_io.cpp ff_io.h VARGS -O3 -GCORE_STUB=1)
target_compile_definitions(nullGC_dspsim PRIVATE FF_STUB=1 NGC_CLIPPER_SIM=1)
crl_bench(nullGC_ffsim TOP crl_ff RTL ${ff_rtl} SRCS ${CMAKE_SOURCE_DIR}/src/nullGC.cpp ff_null.cpp ff_io.cpp ff_io.h VARGS -O3 --threads ${CORE_THREADS})
target_compile_definitions(nullGC_ffsim PRIVATE NGC_CLIPPER_SIM=1)
foreach(t ff_emu_sim nullGC_dspsim nullGC_ffsim)
	target_link_libraries(${t} PRIVATE clipper ngc_core)
endforeach()
set(ff_boot ${CMAKE_CURRENT_SOURCE_DIR}/boot.s)
set(ff_emu)
#(irq : --fpga-irq async)
foreach(c "1|1|20:40" "2|2|60:200" "3|3|5:10" "pace|8|20:40|--pace" "irq_1|4|20:40|--irq" "irq_2|5|60:200|--irq" "irq_3|6|5:10|--irq" "irq_lost|7|20:40|--irq-lost"
		"irq_sig|9|20:40|--irq|--sig" "loose|10|20:40|--loose" "pace_loose|11|20:40|--pace|--loose" "irq_loose_1|4|20:40|--irq|--loose" "irq_loose_2|5|60:200|--irq|--loose"
		"irq_loose_sig|12|5:10|--irq|--sig|--loose" "irq_loose_lost|7|20:40|--irq-lost|--loose")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 s)
	list(GET c 2 l)
	set(x)
	if(n MATCHES "irq|pace|loose")
		list(SUBLIST c 3 -1 x)
	endif()
	add_test(NAME ff_emu_${n} COMMAND ff_emu_sim ${ff_boot} --iters 1500 --seed ${s} --dsp-lat ${l} ${x})
	list(APPEND ff_emu ff_emu_${n})
endforeach()
set_tests_properties(${ff_emu} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "ff_emu_sim: .* , 0 failures" FAIL_REGULAR_EXPRESSION "FAIL")

#what is missing is said , the hle core goes on : no board , no roms , a bitstream (the plain core's sim) w/o a dsp
if(EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	set(ct ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	add_test(NAME dsp_fpga_none COMMAND nullGC_headless --gx-inline --frames 3 --dsp fpga ${ct})
	set_tests_properties(dsp_fpga_none PROPERTIES PASS_REGULAR_EXPRESSION "needs --gx-backend clipper on the board ; the hle core")
	add_test(NAME dsp_fpga_no_rom COMMAND nullGC_dspsim --gx-inline --frames 3 --dsp fpga ${ct})
	set_tests_properties(dsp_fpga_no_rom PROPERTIES PASS_REGULAR_EXPRESSION "--dsp-rom and --dsp-coef , both ; the hle core")
	add_test(NAME dsp_fpga_no_dsp COMMAND nullGC_clipsim --gx-inline --frames 1 --gx-backend clipper --clipper-io sim --clipper-mem window --dsp fpga ${ct})
	set_tests_properties(dsp_fpga_no_dsp PROPERTIES PASS_REGULAR_EXPRESSION "has no audio dsp .* ; the hle core")
	set_tests_properties(dsp_fpga_none dsp_fpga_no_rom dsp_fpga_no_dsp PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300)
	#all of it at once : the frames of the renderer w/ --dsp fpga are the sw backend's
	add_test(NAME ff_nullgc_smoke COMMAND sh -c "\"$1\" --roms \"$2\" ff_smoke && \"$3\" --gx-inline --rtc 0 --halt-on-invalid --frame-crc --frames 8 --gx-backend clipper --clipper-io sim --clipper-mem window --dsp fpga --dsp-rom ff_smoke.rom --dsp-coef ff_smoke.coef \"$5\" > ff_smoke.txt; \"$4\" --gx-inline --rtc 0 --halt-on-invalid --frame-crc --frames 8 \"$5\" | grep 'vi: field' > ff_smoke.ref; grep 'vi: field' ff_smoke.txt | cmp - ff_smoke.ref && grep '^dsp: fpga : all of it' ff_smoke.txt && test $(wc -l < ff_smoke.ref) = 8 && grep ', 0 errors on the ports' ff_smoke.txt" sh
		$<TARGET_FILE:ff_emu_sim> ${ff_boot} $<TARGET_FILE:nullGC_ffsim> $<TARGET_FILE:nullGC_headless> ${ct})
	set_tests_properties(ff_nullgc_smoke PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION ", 0 errors on the ports")
endif()
#the hw-tests' dsp programs , a cpu that runs (interp and jit) next to it
foreach(t dsp_mail_aram dsp_aidma)
	if(EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/bins/${t}.dol)
		foreach(cpu interp jit)
			if(cpu STREQUAL "interp" OR NGC_JIT_RT)
				add_test(NAME hw_${t}_fpga_${cpu} COMMAND sh -c "\"$1\" --roms \"$2\" ff_$5 && \"$3\" --test --gx-inline --cpu $6 --dsp fpga --dsp-rom ff_$5.rom --dsp-coef ff_$5.coef \"$4\" && echo passed" sh
					$<TARGET_FILE:ff_emu_sim> ${ff_boot} $<TARGET_FILE:nullGC_dspsim> ${CMAKE_SOURCE_DIR}/hw-tests/bins/${t}.dol ${t}_${cpu} ${cpu})
				set_tests_properties(hw_${t}_fpga_${cpu} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "aram at 0x33000000.*passed")
			endif()
		endforeach()
	endif()
endforeach()
