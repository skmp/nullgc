#core_sim's ARM side is clipper-dumpload's (linux only) : no core bench w/o it
if(NOT TARGET clipper)
	message(STATUS "fpga/sim/core : no clipper (fpga/clipper-dumpload , linux only) , core_sim is not built")
	return()
endif()
#the whole core (docs/fpga/RTL.md 6.16 , 7.5) : core_sim runs crl_core against the golden vectors w/ the hps ddr3 in c
#(tb_ddr3) and the ARM's side (registers , ring , INIT through DBG) , every check bit for bit
set(core_rtl common/crl_fifo.sv common/crl_sdp.sv common/crl_skid.sv common/crl_mlab.sv
	cp/crl_cp_pkg.sv cp/crl_cp_ram.sv cp/crl_cp_bfifo.sv cp/crl_cp_mm.sv cp/crl_cp_ring.sv cp/crl_cp_list.sv
	su/crl_su_m27.sv su/crl_su_m18.sv su/crl_su_vc.sv su/crl_su_rd.sv
	su/crl_su_op.sv su/crl_su_geo.sv su/crl_su_pl.sv su/crl_su.sv
	cp/crl_cp_rec.sv cp/crl_cp_st.sv cp/crl_cp_iss.sv cp/crl_cp_seq.sv cp/crl_cp_reg.sv cp/crl_cp.sv
	isp_raster/crl_isp_raster_div.sv isp_raster/crl_isp_raster_mul.sv isp_raster/crl_isp_raster.sv
	isp_hsr/crl_isp_hsr_pkg.sv isp_hsr/crl_isp_hsr_ram.sv isp_hsr/crl_isp_hsr_zl.sv isp_hsr/crl_isp_hsr_tbuf.sv
	isp_hsr/crl_isp_hsr_cut.sv isp_hsr/crl_isp_hsr_spq.sv isp_hsr/crl_isp_hsr.sv
	tsp_att/crl_tsp_att_pkg.sv tsp_att/crl_tsp_att_smul.sv tsp_att/crl_tsp_att_div.sv tsp_att/crl_tsp_att_start.sv
	tsp_att/crl_tsp_att_quad.sv tsp_att/crl_tsp_att_dl.sv tsp_att/crl_tsp_att_tf.sv tsp_att/crl_tsp_att_tc.sv
	tsp_att/crl_tsp_att_mfifo.sv tsp_att/crl_tsp_att.sv
	tex_addr/crl_tex_addr_pkg.sv tex_addr/crl_tex_addr_lvl.sv tex_addr/crl_tex_addr_st.sv tex_addr/crl_tex_addr_ind.sv
	tex_addr/crl_tex_addr_plan.sv tex_addr/crl_tex_addr_px.sv tex_addr/crl_tex_addr.sv
	tex_l1/crl_tex_l1_fifo.sv tex_l1/crl_tex_l1_tag.sv tex_l1/crl_tex_l1_fill.sv tex_l1/crl_tex_l1_data.sv
	tex_l1/crl_tex_l1.sv
	tex_filt/crl_tex_filt_pkg.sv tex_filt/crl_tex_filt_dec.sv tex_filt/crl_tex_filt_dec2.sv
	tex_filt/crl_tex_filt_tlut.sv tex_filt/crl_tex_filt_bil.sv tex_filt/crl_tex_filt.sv
	tev/crl_tev.sv tev/crl_tev_alu.sv tev/crl_tev_lram.sv fog/crl_fog_rcp.sv fog/crl_fog.sv
	pe/crl_pe4_pkg.sv pe/crl_pe4_buf.sv pe/crl_pe4.sv
	copy/crl_copy_pkg.sv copy/crl_copy_ar.sv copy/crl_copy_fq.sv copy/crl_copy_gam.sv copy/crl_copy_walk.sv
	copy/crl_copy_fetch.sv copy/crl_copy_rf.sv copy/crl_copy_xfb.sv copy/crl_copy_tex.sv copy/crl_copy_clr.sv
	copy/crl_copy.sv
	mem/crl_mem_arb.sv mem/crl_mem_te.sv mem/crl_mem.sv core/crl_core.sv)
set(CORE_THREADS 2 CACHE STRING "core_sim's verilator threads (1 , 2 or 4 : RTL.md 7.5 ; 2 the fastest measured)")
#the verilated core w/ its io (core_io.cpp : the register port , tb_ddr3 , the ARM's io) , once for core_sim and
#nullGC_clipsim : crl_bench's flags , a library
set(core_vargs -O3 --threads ${CORE_THREADS})
list(TRANSFORM core_rtl PREPEND ${CRL_RTL}/ OUTPUT_VARIABLE core_rtl_abs)
foreach(st 0 2)
	#(_st2 : STRIPS 2 , nullGC_clipsim_st2's)
	set(l core_vl)
	if(st)
		set(l core_vl_st${st})
	endif()
	add_library(${l} STATIC core_io.cpp core_io.h)
	target_link_libraries(${l} PUBLIC clipper)
	target_include_directories(${l} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/fpga/sim)
	target_include_directories(${l} SYSTEM PUBLIC ${VERILATOR_ROOT}/include ${VERILATOR_ROOT}/include/vltstd)
	verilate(${l} SOURCES ${core_rtl_abs} TOP_MODULE crl_core PREFIX Vcrl_core
		VERILATOR_ARGS ${CRL_VFLAGS} --x-assign fast --x-initial fast -GSTRIPS=${st} ${core_vargs})
	get_target_property(core_srcs ${l} SOURCES)
	foreach(f ${core_srcs})
		if(NOT f MATCHES "core_io")
			set_source_files_properties(${f} TARGET_DIRECTORY ${l} PROPERTIES COMPILE_OPTIONS -w)
		endif()
	endforeach()
endforeach()
add_test(NAME core_lint COMMAND ${VERILATOR_BIN} --lint-only ${CRL_VFLAGS} ${core_vargs} --top-module crl_core ${core_rtl_abs}
	WORKING_DIRECTORY ${CRL_RTL})
set_tests_properties(core_lint PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120)
#the ARM's side : clipper-dumpload's (fpga/clipper-dumpload/clipper.cpp) , the same sequence as on the board
add_executable(core_sim core_tb.cpp)
target_link_libraries(core_sim PRIVATE core_vl clipper fpga_model)
target_include_directories(core_sim PRIVATE ${CMAKE_SOURCE_DIR}/fpga/model)

#core_lint is glue_lint's (fpga/sim/glue) for the whole core : every unit to unit port at the core's parameters ,
#fails on any warning
set_tests_properties(core_lint PROPERTIES FAIL_REGULAR_EXPRESSION "%Warning|%Error")

#crl_board w/ the real core (CORE_STUB 0) : the board's ports against crl_core's
add_test(NAME core_board_lint COMMAND ${VERILATOR_BIN} --lint-only ${CRL_VFLAGS} --top-module crl_board ${core_rtl_abs}
	board/crl_board_aud.sv board/crl_board_yuv.sv board/crl_board_lbuf.sv board/crl_board_vi.sv board/crl_board_vif.sv
	board/crl_board_lw.sv board/crl_board_cstub.sv board/crl_board.sv WORKING_DIRECTORY ${CRL_RTL})
set_tests_properties(core_board_lint PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120 FAIL_REGULAR_EXPRESSION "%Warning|%Error")

#random initial registers (the units' resets) : the unit vectors
crl_bench(core_xr TOP crl_core LINT core_xr_lint RTL ${core_rtl} SRCS core_tb.cpp core_io.cpp VARGS -O3 --x-initial unique
	--threads ${CORE_THREADS})
target_link_libraries(core_xr PRIVATE clipper)
#the tev at LANES 4 (the default is 2 , RTL.md 6.7) : it builds and passes the unit vectors ; its clocks to compare
crl_bench(core_sim4 TOP crl_core LINT core_lint4 RTL ${core_rtl} SRCS core_tb.cpp core_io.cpp VARGS -O3 -GLANES=4
	--threads ${CORE_THREADS})
target_link_libraries(core_sim4 PRIVATE clipper)

#the golden unit test's vectors (tests/gx_golden_test.cpp) : default ddr3 , a slow ddr3 , GUEST_FWD 1 , random initial
#registers ; a SOFT_RESET (then the vector again) in a copy's write burst on a ddr3 that holds its second beat , w/
#tex_l1's or the copy's reads in flight , and anywhere
foreach(c "unit|core_sim|" "unit4|core_sim4|" "unit_slow|core_sim|--ddr-lat 100:200 --ddr-wait 30 --ddr-bw 0.5" "unit_fwd|core_sim|--fwd 1"
		"xr|core_xr|--seed 3 +verilator+rand+reset+2 +verilator+seed+3"
		"sr_wr|core_sim|--sr 200000:0 --ddr-lat 150:400 --ddr-wait 70 --seed 6"
		"sr_rd|core_sim|--sr 1300000:1 --ddr-lat 150:400 --ddr-wait 50 --seed 4"
		"sr_any|core_sim|--sr 500000:2 --fwd 1 --seed 2")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 b)
	list(GET c 2 a)
	add_test(NAME core_${n} COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" \"$2\" -q $4" sh
		$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/core_${n}.ngv $<TARGET_FILE:${b}> "${a}")
	set_tests_properties(core_${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
		PASS_REGULAR_EXPRESSION "core_sim: .* checks , 0 mismatches" FAIL_REGULAR_EXPRESSION "core_sim: [^\n]* checks , [1-9][0-9]* mismatches")
endforeach()

#STRIPS (crl_cp_rec) : the same vectors w/ their prims made strip and list records (ngv_strips) : the same checks
crl_bench(core_st2 TOP crl_core LINT core_st2_lint RTL ${core_rtl} SRCS core_tb.cpp core_io.cpp VARGS -O3 -GSTRIPS=2 --x-initial unique
	--threads ${CORE_THREADS})
target_link_libraries(core_st2 PRIVATE clipper)
add_executable(ngv_strips ngv_strips.cpp)
target_link_libraries(ngv_strips PRIVATE fpga_model)
foreach(c "unit|--model" "unit_slow|--ddr-lat 100:200 --ddr-wait 30 --ddr-bw 0.5" "unit_fwd|--fwd 1" "unit_sr|--sr 500000:2 --seed 2")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 a)
	add_test(NAME core_st2_${n} COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2.c\" \"$1\" gx_golden > /dev/null && \"$5\" \"$2.c\" \"$2\" && \"$3\" \"$2\" -q $4" sh
		$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/core_st2_${n}.ngv $<TARGET_FILE:core_st2> "${a}" $<TARGET_FILE:ngv_strips>)
	set_tests_properties(core_st2_${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
		PASS_REGULAR_EXPRESSION "core_sim: .* checks , 0 mismatches" FAIL_REGULAR_EXPRESSION "core_sim: [^\n]* checks , [1-9][0-9]* mismatches")
endforeach()

#these streams in the c++ readers and model : the compact vector's triangles (gold_cmp -near) , the same pictures (gx_model , gold_replay) ;
#and homebrew's , the model beside the core
set(st2_rd "\"$1\" \"$2.c\" \"$2\" && \"$3\" -near \"$2.c\" \"$2\" && \"$4\" \"$2\" && \"$5\" \"$2\" -q")
add_test(NAME strips_unit COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2.c\" \"$6\" gx_golden > /dev/null && ${st2_rd} && echo strips: ok" sh
	$<TARGET_FILE:ngv_strips> ${CMAKE_CURRENT_BINARY_DIR}/strips_unit.ngv $<TARGET_FILE:gold_cmp> $<TARGET_FILE:gx_model> $<TARGET_FILE:gold_replay>
	$<TARGET_FILE:ngc_unit>)
add_test(NAME strips_wii COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_WII=\"$2.c\" \"$6\" gx_wii > /dev/null && ${st2_rd} && echo strips: ok; rm -f \"$2.c\" \"$2\"" sh
	$<TARGET_FILE:ngv_strips> ${CMAKE_CURRENT_BINARY_DIR}/strips_wii.ngv $<TARGET_FILE:gold_cmp> $<TARGET_FILE:gx_model> $<TARGET_FILE:gold_replay>
	$<TARGET_FILE:ngc_unit>)
set_tests_properties(strips_unit strips_wii PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900 PASS_REGULAR_EXPRESSION "strips: ok"
	FAIL_REGULAR_EXPRESSION "checks : [1-9][0-9]* mismatches")
foreach(c "cube_tex|opengx/cube_tex/cube_tex|31|20:2|--ddr-lat 20:200 --ddr-wait 20" "3D_Light1|grrlib/3D_Light1/3D_Light1|31|20:2|--model"
		"gl2gears|opengx/gl2gears/gl2gears|31|20:2|--model" "240p_menu|240p/240pSuite-1.10b|141|60:2|--fwd 1 --ddr-wait 30")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 dol)
	list(GET c 2 nf)
	list(GET c 3 fr)
	list(GET c 4 a)
	if(EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/${dol}.dol)
		add_test(NAME core_st2_${n} COMMAND sh -c "\"$6\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frames $8 --gx-prims compact --gx-golden \"$2.c\" --gx-golden-frames $9 \"$7\" > /dev/null && ${st2_rd} && \"\${10}\" \"$2\" -q \${11}" sh
			$<TARGET_FILE:ngv_strips> ${CMAKE_CURRENT_BINARY_DIR}/core_st2_${n}.ngv $<TARGET_FILE:gold_cmp> $<TARGET_FILE:gx_model> $<TARGET_FILE:gold_replay>
			$<TARGET_FILE:nullGC_headless> ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/${dol}.dol ${nf} ${fr} $<TARGET_FILE:core_st2> "${a}")
		set_tests_properties(core_st2_${n} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 1800
			PASS_REGULAR_EXPRESSION "core_sim: .* checks , 0 mismatches" FAIL_REGULAR_EXPRESSION "checks (,|:) [1-9][0-9]* mismatches")
	endif()
endforeach()

#the kinds and the cores , each wrong pair said and not run (the vector's kind : GV_SI_RECS) ; and what stops one that nobody checked
#(NGC_SIM_VERSION : a core that says another VERSION) : error 0x04 at the first SEGMENT , the run ends . then the start's probe : a trial
#that says 2 (auto , on) , the released core (on)
set(st2_v "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$4.c\" \"$1\" gx_golden > /dev/null && \"$2\" \"$4.c\" \"$4\" > /dev/null &&")
foreach(c "wrong_old|\"$3\" \"$4\" -q|core_sim|the vector has strip and list records , the core .VERSION 2. doesn't take them .* --gx-prims compact"
		"wrong_new|\"$3\" \"$4.c\" -q|core_st2|the vector has compact prims , the core .VERSION 3. doesn't take them .* --gx-prims strips"
		"stop_old|NGC_SIM_VERSION=3 \"$3\" \"$4\" -q|core_sim|error 0x04 .ERR_INFO"
		"stop_new|NGC_SIM_VERSION=2 \"$3\" \"$4.c\" -q|core_st2|error 0x04 .ERR_INFO"
		"trial_auto|NGC_SIM_VERSION=2 \"$3\" --dumpload \"$4\" -q|core_st2|VERSION 2 , --gx-prims strips.*clipper-dumpload: [^\n]* checks , 0 mismatches"
		"trial_on|NGC_SIM_VERSION=2 \"$3\" --dumpload \"$4\" -q --clipper-strips on|core_st2|VERSION 2 , --gx-prims strips .--clipper-strips on..*clipper-dumpload: [^\n]* checks , 0 mismatches"
		"dumpload|\"$3\" --dumpload --selftest && \"$3\" --dumpload \"$4\" -q|core_st2|selftest : [0-9]* checks , 0 mismatches.*VERSION 3 , --gx-prims strips.*clipper-dumpload: [^\n]* checks , 0 mismatches"
		"released_on|\"$3\" --dumpload \"$4.c\" -q --clipper-strips on|core_sim|this core has no strip and list records")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 s)
	list(GET c 2 b)
	list(GET c 3 p)
	add_test(NAME core_st2_${n} COMMAND sh -c "${st2_v} ${s}" sh $<TARGET_FILE:ngc_unit> $<TARGET_FILE:ngv_strips> $<TARGET_FILE:${b}>
		${CMAKE_CURRENT_BINARY_DIR}/core_st2_${n}.ngv)
	set_tests_properties(core_st2_${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "${p}")
endforeach()

#a vector of prim records on this core (VERSION 2) : said at its first SEGMENT , not run
add_test(NAME core_records COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" \"$2\" -q" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/core_records.ngv $<TARGET_FILE:core_sim>)
set_tests_properties(core_records PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "the vector has prim records , the core .VERSION 2. doesn't take them")

#a vector cut short fails (not "0 mismatches" on the checks before the cut) : cut inside a record (at half the file :
#records are far smaller) , the END dropped (its 40 bytes , the last record)
add_test(NAME core_cut COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && head -c $(($(wc -c < \"$2\") / 2)) \"$2\" > \"$2.a\" \
&& head -c -40 \"$2\" > \"$2.b\" && \"$3\" \"$2.a\" -q | grep 'ends inside a record' && \"$3\" \"$2.b\" -q | grep 'no END record'"
	sh $<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/core_cut.ngv $<TARGET_FILE:core_sim>)
set_tests_properties(core_cut PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900)

#homebrew frames (recorded at test time , never committed) w/ ddr3 timings and both guest byte orders : name , dol ,
#fields , golden frames , core_sim args
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(c "cube_tex|opengx/cube_tex/cube_tex|31|20:2|--ddr-lat 20:200 --ddr-wait 20" "fbo|opengx/fbo/fbo|31|20:2|--fwd 1"
		"3D_Light1|grrlib/3D_Light1/3D_Light1|31|20:2|--ddr-bw 0.5" "240p_menu|240p/240pSuite-1.10b|141|60:2|--fwd 1 --ddr-wait 30")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 dol)
	list(GET c 2 nf)
	list(GET c 3 fr)
	list(GET c 4 a)
	if(EXISTS ${NGC_HB}/${dol}.dol)
		add_test(NAME core_${n} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frames $5 --gx-prims compact --gx-golden \"$2\" --gx-golden-frames $6 \"$3\" > /dev/null && \"$4\" \"$2\" -q $7" sh
			$<TARGET_FILE:nullGC_headless> ${CMAKE_CURRENT_BINARY_DIR}/core_${n}.ngv ${NGC_HB}/${dol}.dol
			$<TARGET_FILE:core_sim> ${nf} ${fr} "${a}")
		set_tests_properties(core_${n} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 1800
			PASS_REGULAR_EXPRESSION "core_sim: .* checks , 0 mismatches" FAIL_REGULAR_EXPRESSION "core_sim: [^\n]* checks , [1-9][0-9]* mismatches")
	endif()
endforeach()

#clipper-dumpload's main (its options , --selftest , the frame waits , SOFT_RESET first , the VI writes) on the verilated
#core through core_sim --dumpload : the program proven here before the board . the unit vectors w/ a slow ddr3 , the
#selftest , a homebrew vector w/ its xfb dumps
set(dl_pass "clipper-dumpload: .* checks , 0 mismatches")
#ctest ignores the exit status once a pass regex is set : a failed step (an exit status , no xfb ppm) prints a fail line
set(dl_fail "clipper-dumpload: [^\n]* checks , [1-9][0-9]* mismatches;srst w/ mem busy;dumpload_sim: a step failed")
add_test(NAME dumpload_sim_unit COMMAND sh -c "(NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --ddr-lat 100:200 --ddr-wait 30 --dumpload \"$2\" -q) || echo dumpload_sim: a step failed" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/dumpload_unit.ngv $<TARGET_FILE:core_sim>)
add_test(NAME dumpload_sim_selftest COMMAND sh -c "\"$1\" --dumpload --selftest || echo dumpload_sim: a step failed" sh
	$<TARGET_FILE:core_sim>)
set_tests_properties(dumpload_sim_unit dumpload_sim_selftest PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
	PASS_REGULAR_EXPRESSION "${dl_pass}" FAIL_REGULAR_EXPRESSION "${dl_fail}")
if(EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	add_test(NAME dumpload_sim_cube_tex COMMAND sh -c "(\"$1\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frames 31 --gx-prims compact --gx-golden \"$2\" --gx-golden-frames 20:2 \"$3\" > /dev/null && mkdir -p \"$2.d\" && rm -f \"$2.d\"/xfb_*.ppm && \"$4\" --dumpload \"$2\" -q --dump \"$2.d\" && test -s \"$2.d/xfb_1.ppm\") || echo dumpload_sim: a step failed" sh
		$<TARGET_FILE:nullGC_headless> ${CMAKE_CURRENT_BINARY_DIR}/dumpload_cube_tex.ngv ${NGC_HB}/opengx/cube_tex/cube_tex.dol
		$<TARGET_FILE:core_sim>)
	set_tests_properties(dumpload_sim_cube_tex PROPERTIES LABELS "full;fpga;sim" TIMEOUT 1800
		PASS_REGULAR_EXPRESSION "${dl_pass}" FAIL_REGULAR_EXPRESSION "${dl_fail}")
endif()

#core_irq_sim : crl_core's interrupt as the emulator takes it (gc/host/fpga_irq.h) , w/ two threads
add_executable(core_irq_sim irq_tb.cpp)
target_link_libraries(core_irq_sim PRIVATE core_vl clipper ngc_core)
add_test(NAME core_irq COMMAND core_irq_sim)
set_tests_properties(core_irq PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "core_irq_sim: .* , 0 failures" FAIL_REGULAR_EXPRESSION "FAIL")

#nullGC_clipsim : nullGC w/ the clipper backend on the verilated core (--clipper-io sim , clipsim.cpp) , the only binary
#that links verilator . the frames it presents (--frame-crc) are the core's copies read back into guest ram : the sw
#backend's crcs at the same fields
add_executable(nullGC_clipsim ${CMAKE_SOURCE_DIR}/src/nullGC.cpp clipsim.cpp)
target_compile_definitions(nullGC_clipsim PRIVATE NGC_CLIPPER_SIM=1)
target_link_libraries(nullGC_clipsim core_vl ngc_core)
#the same w/ a core that takes strip and list records (VERSION 3 ; NGC_SIM_VERSION=2 : the first trial bitstream)
add_executable(nullGC_clipsim_st2 ${CMAKE_SOURCE_DIR}/src/nullGC.cpp clipsim.cpp)
target_compile_definitions(nullGC_clipsim_st2 PRIVATE NGC_CLIPPER_SIM=1)
target_link_libraries(nullGC_clipsim_st2 core_vl_st2 ngc_core)
#its frame crcs vs the sw backend's , every field (measured : 0.2-0.27 M core clocks a second alone , cube_tex 24.9 M
#clocks , 3D_Light1 19.7 M , fbo 89.3 M , 240p_menu 56.5 M) : name , dol , fields , label .
#the sim run's exit status 0 and no core error (the driver's 'stopped' , the backend's recovery) , not only the crcs : an
#error after the last crc , or in a segment drawn over , fails too
set(cs_cmp "o=$(\"$1\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frame-crc --frames $3 --gx-backend clipper --clipper-io sim $5 \"$4\"); s=$?; printf '%s\\n' \"$o\" | grep '^gx: clipper : guest ram'; a=$(printf '%s\\n' \"$o\" | grep 'vi: field'); e=$(printf '%s\\n' \"$o\" | grep -E ': stopped$|^gx: clipper : (the core|SOFT_RESET)'); b=$(\"$2\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frame-crc --frames $3 \"$4\" | grep 'vi: field'); if [ $s -ne 0 ] || [ -n \"$e\" ]; then printf '%s\\n' \"$e\"; echo \"clipsim: exit $s , differ\"; elif [ -n \"$a\" ] && [ \"$a\" = \"$b\" ]; then echo \"clipsim: $(echo \"$a\" | wc -l) fields the same\"; else echo 'clipsim: differ'; fi")
foreach(c "smoke|opengx/cube_tex/cube_tex|8|unit;fpga;sim" "cube_tex|opengx/cube_tex/cube_tex|31|full;fpga;sim"
		"3D_Light1|grrlib/3D_Light1/3D_Light1|31|full;fpga;sim" "fbo|opengx/fbo/fbo|31|full;fpga;sim"
		"240p_menu|240p/240pSuite-1.10b|141|full;fpga;sim")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 dol)
	list(GET c 2 nf)
	list(SUBLIST c 3 -1 lb)
	if(EXISTS ${NGC_HB}/${dol}.dol)
		add_test(NAME gx_clipper_sim_${n} COMMAND sh -c "${cs_cmp}" sh $<TARGET_FILE:nullGC_clipsim> $<TARGET_FILE:nullGC_headless>
			${nf} ${NGC_HB}/${dol}.dol "")
		set_tests_properties(gx_clipper_sim_${n} PROPERTIES LABELS "${lb}" TIMEOUT 1800
			PASS_REGULAR_EXPRESSION "clipsim: ${nf} fields the same" FAIL_REGULAR_EXPRESSION "clipsim: differ")
	endif()
endforeach()
#the core w/ strip and list records , as it says itself (VERSION 3) and as the first trial (2 , --clipper-strips on) : name , dol , fields ,
#more args , VERSION , label ; the trial needs no option (st2_auto)
foreach(c "st2_smoke|opengx/cube_tex/cube_tex|8||3|unit;fpga;sim" "st2_trial|opengx/cube_tex/cube_tex|8|--clipper-strips on|2|unit;fpga;sim"
		"st2_window|opengx/cube_tex/cube_tex|8|--clipper-mem window|3|unit;fpga;sim" "st2_3D_Light1|grrlib/3D_Light1/3D_Light1|31||3|full;fpga;sim"
		"st2_240p_menu|240p/240pSuite-1.10b|141||3|full;fpga;sim")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 dol)
	list(GET c 2 nf)
	list(GET c 3 x)
	list(GET c 4 v)
	list(SUBLIST c 5 -1 lb)
	if(EXISTS ${NGC_HB}/${dol}.dol)
		add_test(NAME gx_clipper_sim_${n} COMMAND sh -c "${cs_cmp}" sh $<TARGET_FILE:nullGC_clipsim_st2> $<TARGET_FILE:nullGC_headless>
			${nf} ${NGC_HB}/${dol}.dol "${x}")
		set_tests_properties(gx_clipper_sim_${n} PROPERTIES LABELS "${lb}" TIMEOUT 1800 ENVIRONMENT "NGC_SIM_VERSION=${v}"
			PASS_REGULAR_EXPRESSION "clipsim: ${nf} fields the same" FAIL_REGULAR_EXPRESSION "clipsim: differ")
	endif()
endforeach()
if(EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	add_test(NAME gx_clipper_sim_st2_auto COMMAND nullGC_clipsim_st2 --gx-inline --frames 1 --gx-backend clipper --clipper-io sim ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	set_tests_properties(gx_clipper_sim_st2_auto PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120 ENVIRONMENT "NGC_SIM_VERSION=2"
		PASS_REGULAR_EXPRESSION "gx: clipper : VERSION 2 , --gx-prims strips")
	add_test(NAME gx_clipper_sim_strips_on COMMAND nullGC_clipsim --gx-inline --frames 1 --gx-backend clipper --clipper-io sim --clipper-strips on ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	set_tests_properties(gx_clipper_sim_strips_on PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120
		PASS_REGULAR_EXPRESSION "gx: clipper : not started : --clipper-strips on : this core has no strip and list records")
endif()
#window mode (--clipper-mem window , DE10.md 3.1) : the model's ddr3 is guest ram's second view , not coherent w/ gmem
#(the cached one : only the guest's maintenance moves lines , core_io.cpp) , no uploads or read backs : the sw backend's
#crcs still ; on the jit too (the cache ops lifted to the interpreter , 0xC through the slow path) : name , dol ,
#fields , more args , label
foreach(c "smoke_window|opengx/cube_tex/cube_tex|8||unit;fpga;sim" "smoke_window_jit|opengx/cube_tex/cube_tex|8|--cpu jit|unit;fpga;sim;jit"
		"3D_Light1_window|grrlib/3D_Light1/3D_Light1|31||full;fpga;sim" "fbo_window|opengx/fbo/fbo|31||full;fpga;sim")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 dol)
	list(GET c 2 nf)
	list(GET c 3 x)
	list(SUBLIST c 4 -1 lb)
	if(EXISTS ${NGC_HB}/${dol}.dol AND (x STREQUAL "" OR NGC_JIT_RT))
		add_test(NAME gx_clipper_sim_${n} COMMAND sh -c "${cs_cmp}" sh $<TARGET_FILE:nullGC_clipsim> $<TARGET_FILE:nullGC_headless>
			${nf} ${NGC_HB}/${dol}.dol "--clipper-mem window ${x}")
		set_tests_properties(gx_clipper_sim_${n} PROPERTIES LABELS "${lb}" TIMEOUT 1800
			PASS_REGULAR_EXPRESSION "guest ram : the window.*clipsim: ${nf} fields the same"
			FAIL_REGULAR_EXPRESSION "clipsim: differ;guest ram : the mirror;--clipper-mem window :")
	endif()
endforeach()
#--fpga-irq async on the rtl : the core's fences and interrupts , two threads ; the strict run's pictures (tests/fence/)
foreach(c "smoke_async|opengx/cube_tex/cube_tex|8|irint|unit;fpga;sim" "3D_Light1_async|grrlib/3D_Light1/3D_Light1|31|jit|full;fpga;sim"
		"cube_tex_async|opengx/cube_tex/cube_tex|31|jit|full;fpga;sim" "fbo_async|opengx/fbo/fbo|31|jit|full;fpga;sim")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 dol)
	list(GET c 2 nf)
	list(GET c 3 cpu)
	list(SUBLIST c 4 -1 lb)
	if(EXISTS ${NGC_HB}/${dol}.dol AND Python3_Interpreter_FOUND AND (cpu STREQUAL "irint" OR NGC_JIT_RT))
		add_test(NAME gx_clipper_sim_${n} COMMAND ${CMAKE_SOURCE_DIR}/tests/fence/async_cmp.sh ${Python3_EXECUTABLE} $<TARGET_FILE:nullGC_headless>
			$<TARGET_FILE:nullGC_clipsim> ${nf} ${NGC_HB}/${dol}.dol ${CMAKE_CURRENT_BINARY_DIR}/${n} --cpu ${cpu})
		set_tests_properties(gx_clipper_sim_${n} PROPERTIES LABELS "${lb}" TIMEOUT 1800
			PASS_REGULAR_EXPRESSION "crc_seq: ok" FAIL_REGULAR_EXPRESSION "async_cmp: differ;crc_seq: differ")
	endif()
endforeach()
#a disc in the window : the ipl hle's runner invalidates what its reads wrote . the test's own checks 24 - 26 (a buffer
#stored to , read into by the di , no dcbi) see the cache , as a console's would
if(EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/bins/boot_disc.gcm)
	add_test(NAME gx_clipper_sim_disc_window COMMAND nullGC_clipsim --test --gx-inline --gx-backend clipper --clipper-io sim
		--clipper-mem window --disc ${CMAKE_SOURCE_DIR}/hw-tests/bins/boot_disc.gcm)
	set_tests_properties(gx_clipper_sim_disc_window PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
		PASS_REGULAR_EXPRESSION "test: total 37 " FAIL_REGULAR_EXPRESSION "fail id ([0-9]|1[0-9]|2[0-37-9]|3[0-9]):;guest ram : the mirror")
endif()
#the backend's tape (no core) is a vector core_sim runs : the guest ram it sends , the arenas , the ring , no error
if(EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	add_test(NAME gx_clipper_tape_core COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frames 8 --gx-prims compact --gx-backend clipper --clipper-io \"tape:$2\" \"$3\" > /dev/null && \"$4\" \"$2\" -q" sh
		$<TARGET_FILE:nullGC_headless> ${CMAKE_CURRENT_BINARY_DIR}/clipper_tape.ngv ${NGC_HB}/opengx/cube_tex/cube_tex.dol
		$<TARGET_FILE:core_sim>)
	set_tests_properties(gx_clipper_tape_core PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 900
		PASS_REGULAR_EXPRESSION "core_sim: .* checks , 0 mismatches" FAIL_REGULAR_EXPRESSION "core_sim: [^\n]* checks , [1-9][0-9]* mismatches")
endif()
