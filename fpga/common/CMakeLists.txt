#golden vectors (--gx-golden , docs/fpga/GOLDEN.md) : the reader library the c model / verilator bench link , and
#gold_replay , which runs the vectors through the reference functions the way the fpga runs them and checks every
#expected output (the vectors are complete and exact)
add_library(gold_read STATIC gold_read.cpp gold_read.h)
target_include_directories(gold_read PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
add_executable(gold_replay gold_replay.cpp)
#(fpga_model : the setup unit , for vectors w/ compact prims)
target_link_libraries(gold_replay fpga_model gold_read ngc_core)
#gold_cmp : two vectors' command streams (CMD , DDR) the same (the clipper backend's tape vs the recorder)
add_executable(gold_cmp gold_cmp.cpp)
target_link_libraries(gold_cmp gold_read)

#vectors are made at test time (never committed) : record 2 frames of a homebrew program (the frame crcs must not
#change) , then replay them . name : dol , fields , golden frames (skip:count , in xfb copies) , crc pass regex
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
#the cross emulator is a list (qemu ; -L ; sysroot) , one word string for sh , word split there
string(REPLACE ";" " " gv_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
set(gv_progs
	"cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2|vi: field 29 crc 0xD08AD573\n(.*\n)*vi: field 30 crc 0x12CCB04D\n"
	"fbo|opengx/fbo/fbo.dol|31|20:2|vi: field 29 crc 0x3886AE59\n(.*\n)*vi: field 30 crc 0x17B6A813\n"
	"3D_Light1|grrlib/3D_Light1/3D_Light1.dol|31|20:2|vi: field 29 crc 0x3DF4B910\n(.*\n)*vi: field 30 crc 0xCC12E561\n"
	"240p_menu|240p/240pSuite-1.10b.dol|141|60:2|vi: field 139 crc 0xBEDA1B93\n(.*\n)*vi: field 140 crc 0xBEDA1B93\n"
)
#_compact : the same w/ compact prims (--gx-prims compact , COMMANDS.md 5.4) , set up by the model's unit
#(--xf-exact --fp exact : the crc is the exact transform's , arm32 runs the fast one)
foreach(e ${gv_progs})
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	list(GET e 4 crc)
	foreach(cp "" "_compact")
	if(EXISTS ${NGC_HB}/${dol})
		set(t0 ${t})
		set(t ${t}${cp})
		set(prims records)
		if(cp)
			set(prims compact)
		endif()
		set(out ${CMAKE_CURRENT_BINARY_DIR}/gold_${t}.ngv)
		add_test(NAME gold_${t} COMMAND sh -c "$2 \"$1\" --gx-inline --rtc 0 --xf-exact --fp exact --halt-on-invalid --frame-crc --frames $3 --gx-prims $8 --gx-golden \"$4\" --gx-golden-frames $5 \"$6\" && $2 \"$7\" \"$4\" -q" sh
			$<TARGET_FILE:nullGC_headless> "${gv_emu}" ${nf} ${out} ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:gold_replay> ${prims})
		set_tests_properties(gold_${t} PROPERTIES LABELS "full;fpga" TIMEOUT 600
			PASS_REGULAR_EXPRESSION "${crc}(.*\n)*gold_replay: .* : 0 mismatches"
			FAIL_REGULAR_EXPRESSION "not implemented;gold_replay: [^\n]* : [1-9][0-9]* mismatches")
		set(t ${t0})
	endif()
	endforeach()
endforeach()

#the unit test's vectors (tests/gx_golden_test.cpp : tmem loads , conflicts , ci / preloaded maps , blending , copy
#feedback , ZDEAD , peek/poke , reset) replayed
add_test(NAME gold_unit COMMAND sh -c "NGC_GOLD_OUT=\"$3\" $2 \"$1\" gx_golden && $2 \"$4\" \"$3\"" sh
	$<TARGET_FILE:ngc_unit> "${gv_emu}" ${CMAKE_CURRENT_BINARY_DIR}/gold_unit.ngv $<TARGET_FILE:gold_replay>)
set_tests_properties(gold_unit PROPERTIES LABELS "unit;fpga" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "== gx_golden : ok(.*\n)*gold_replay: .* : 0 mismatches"
	FAIL_REGULAR_EXPRESSION "FAIL;gold_replay: [^\n]* : [1-9][0-9]* mismatches")

add_test(NAME gold_unit_compact COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$3\" $2 \"$1\" gx_golden && $2 \"$4\" \"$3\"" sh
	$<TARGET_FILE:ngc_unit> "${gv_emu}" ${CMAKE_CURRENT_BINARY_DIR}/gold_unit_compact.ngv $<TARGET_FILE:gold_replay>)
set_tests_properties(gold_unit_compact PROPERTIES LABELS "unit;fpga" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "== gx_golden : ok(.*\n)*gold_replay: .* : 0 mismatches"
	FAIL_REGULAR_EXPRESSION "FAIL;gold_replay: [^\n]* : [1-9][0-9]* mismatches")

#the recorder's vectors byte for byte what they were before the encoder left it (gx/clipper/crl_enc , docs/de10/DE10.md 2) :
#the unit test's vector , its sha256 as of 44eadf8 + bit 23 of the konst words (the only difference) + the draws w/o a texcoord (2026-12) : the same on x86-64 and armhf (gx_golden_test.cpp draws its random
#vertices in a fixed order : V()'s arguments were evaluated right to left on x86-64 , left to right on arm) . only on gcc
#x86-64 and armhf , where it was checked (not i686 , -m32 : x87) ; elsewhere gold_unit and the gx_clipper tests cover
#the encoder
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND (CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" OR
	(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$" AND CMAKE_SIZEOF_VOID_P EQUAL 8)))
	add_test(NAME gold_unit_sha COMMAND sh -c "NGC_GOLD_OUT=\"$3\" $2 \"$1\" gx_golden > /dev/null && $4 -E sha256sum \"$3\"" sh
		$<TARGET_FILE:ngc_unit> "${gv_emu}" ${CMAKE_CURRENT_BINARY_DIR}/gold_unit_sha.ngv ${CMAKE_COMMAND})
	set_tests_properties(gold_unit_sha PROPERTIES LABELS "unit;fpga" TIMEOUT 300
		PASS_REGULAR_EXPRESSION "^e814e77bc4560e0781916fe22f2f5aa86dfb8f01104c4ced137203b96020b42e ")
endif()

#the clipper backend (gx/clipper/ , --gx-backend clipper) w/o a core : its tape (--clipper-io tape:) has the recorder's
#commands and arenas (CMD , DDR) of the same run , every frame (--gx-golden-frames 0:0) . the vectors are big (the
#recorder's checks) : removed after
#(on arm the backend's prims come from the xf's neon code : near)
set(gv_near "")
set(gv_same "gold_cmp: [1-9][0-9]* CMD , [0-9]+ DDR records , the same")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm")
	set(gv_near "-near")
	set(gv_same "gold_cmp: near : [1-9][0-9]* CMD records , [1-9][0-9]* segments , [1-9][0-9]* prims")
endif()
foreach(e ${gv_progs})
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	foreach(cp records compact)
	if(EXISTS ${NGC_HB}/${dol})
		set(n tape_${t})
		if(cp STREQUAL compact)
			set(n tape_${t}_compact)
		endif()
		set(out ${CMAKE_CURRENT_BINARY_DIR}/${n})
		add_test(NAME gx_clipper_${n} COMMAND sh -c "$2 \"$1\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frames $3 --gx-prims $7 --gx-golden \"$4.gold.ngv\" --gx-golden-frames 0:0 \"$5\" > /dev/null && $2 \"$1\" --gx-inline --rtc 0 --halt-on-invalid --xf-exact --fp exact --frames $3 --gx-prims $7 --gx-backend clipper --clipper-io \"tape:$4.tape.ngv\" \"$5\" > /dev/null && $2 \"$6\" $8 \"$4.gold.ngv\" \"$4.tape.ngv\"; r=$?; rm -f \"$4.gold.ngv\" \"$4.tape.ngv\"; exit $r" sh
			$<TARGET_FILE:nullGC_headless> "${gv_emu}" ${nf} ${out} ${NGC_HB}/${dol} $<TARGET_FILE:gold_cmp> ${cp} ${gv_near})
		set_tests_properties(gx_clipper_${n} PROPERTIES LABELS "full;fpga" TIMEOUT 600
			PASS_REGULAR_EXPRESSION "${gv_same}" FAIL_REGULAR_EXPRESSION "differs;ends")
	endif()
	endforeach()
endforeach()
