#c model of the tile engine (docs/fpga/MODEL.md) : gx_model runs golden vectors (fpga/common , GOLDEN.md) through it
#and compares every expected output . it links the register decode of tev and fog and the reciprocal tables from
#ngc_core (COMMANDS.md 13) , the fuzz the functions it compares with , nothing else of the emulator
add_library(fpga_model STATIC mdl.h mdl_num.h mdl_cmd.cpp mdl_pl.cpp mdl_su.cpp mdl_suc.h mdl_suc.cpp mdl_isp.cpp mdl_tsp.cpp mdl_tev.cpp mdl_fog.cpp mdl_tex.cpp mdl_copy.cpp mdl_fuzz.cpp)
target_link_libraries(fpga_model PUBLIC gold_read ngc_core)
target_include_directories(fpga_model PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
add_executable(gx_model gx_model.cpp)
target_link_libraries(gx_model fpga_model)

#vectors made at test time (never committed) : record 2 frames of a program , then run them through the model .
#name : dol , fields , golden frames (skip:count , in xfb copies)
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
string(REPLACE ";" " " mdl_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
set(mdl_progs
	"cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2"
	"fbo|opengx/fbo/fbo.dol|31|20:2"
	"gl2gears|opengx/gl2gears/gl2gears.dol|31|20:2"
	"3D_Light1|grrlib/3D_Light1/3D_Light1.dol|31|20:2"
	"3D_sample3|grrlib/3D_sample3/3D_sample3.dol|31|20:2"
	"240p_menu|240p/240pSuite-1.10b.dol|141|60:2"
)
#_compact : w/ compact prims (--gx-prims compact) , set up by the model's crl_su (mdl_suc.cpp)
foreach(e ${mdl_progs})
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	foreach(cp records compact)
		set(n model_${t})
		if(cp STREQUAL compact)
			set(n model_${t}_compact)
		endif()
		if(EXISTS ${NGC_HB}/${dol})
			set(out ${CMAKE_CURRENT_BINARY_DIR}/${n}.ngv)
			add_test(NAME ${n} COMMAND sh -c "$2 \"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $3 --gx-prims $8 --gx-golden \"$4\" --gx-golden-frames $5 \"$6\" > /dev/null && $2 \"$7\" \"$4\"" sh
				$<TARGET_FILE:nullGC_headless> "${mdl_emu}" ${nf} ${out} ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:gx_model> ${cp})
			set_tests_properties(${n} PROPERTIES LABELS "full;fpga" TIMEOUT 600
				PASS_REGULAR_EXPRESSION "gx_model: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "gx_model: [^\n]* : [1-9][0-9]* mismatches")
		endif()
	endforeach()
endforeach()

#the prims the xf makes on neon (xf/xc.h , src/gc/gx/xf) through the model : the recorder's checks , the clipper backend's
#commands and arenas (gold_cmp -mix) . near : words a tile that may differ
if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm")
	foreach(e "cube_tex|opengx/cube_tex/cube_tex.dol|8|40" "fbo|opengx/fbo/fbo.dol|8|0" "3D_Light1|grrlib/3D_Light1/3D_Light1.dol|6|0" "240p_menu|240p/240pSuite-1.10b.dol|20|0")
		string(REPLACE "|" ";" e "${e}")
		list(GET e 0 t)
		list(GET e 1 dol)
		list(GET e 2 nf)
		list(GET e 3 nr)
		if(EXISTS ${NGC_HB}/${dol})
			set(out ${CMAKE_CURRENT_BINARY_DIR}/neon_${t})
			add_test(NAME model_neon_${t} COMMAND sh -c "$2 \"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $3 --gx-prims compact --gx-golden \"$4.gold\" --gx-golden-frames 0:0 \"$5\" > /dev/null && $2 \"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $3 --gx-prims compact --gx-backend clipper --clipper-io \"tape:$4.tape\" \"$5\" > /dev/null && $2 \"$6\" -mix \"$4.gold\" \"$4.tape\" \"$4.ngv\" && $2 \"$7\" \"$4.ngv\" -q --near $8; r=$?; rm -f \"$4.gold\" \"$4.tape\" \"$4.ngv\"; exit $r" sh
				$<TARGET_FILE:nullGC_headless> "${mdl_emu}" ${nf} ${out} ${NGC_HB}/${dol} $<TARGET_FILE:gold_cmp> $<TARGET_FILE:gx_model> ${nr})
			set_tests_properties(model_neon_${t} PROPERTIES LABELS "unit;fpga" TIMEOUT 600
				PASS_REGULAR_EXPRESSION "gx_model: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "gx_model: [^\n]* : [1-9][0-9]* mismatches")
		endif()
	endforeach()
endif()

#the golden unit test's vectors (tmem loads , ci / preloaded maps , blending , late z , copy feedback , ZDEAD ,
#peek/poke , reset) through the model
add_test(NAME model_unit COMMAND sh -c "NGC_GOLD_OUT=\"$3\" $2 \"$1\" gx_golden > /dev/null && $2 \"$4\" \"$3\"" sh
	$<TARGET_FILE:ngc_unit> "${mdl_emu}" ${CMAKE_CURRENT_BINARY_DIR}/model_unit.ngv $<TARGET_FILE:gx_model>)
set_tests_properties(model_unit PROPERTIES LABELS "unit;fpga" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "gx_model: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "gx_model: [^\n]* : [1-9][0-9]* mismatches")
add_test(NAME model_unit_compact COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_OUT=\"$3\" $2 \"$1\" gx_golden > /dev/null && $2 \"$4\" \"$3\"" sh
	$<TARGET_FILE:ngc_unit> "${mdl_emu}" ${CMAKE_CURRENT_BINARY_DIR}/model_unit_compact.ngv $<TARGET_FILE:gx_model>)
set_tests_properties(model_unit_compact PROPERTIES LABELS "unit;fpga" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "gx_model: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "gx_model: [^\n]* : [1-9][0-9]* mismatches")

#the scenes captured on a wii (tests/gx_wii_test.cpp : clipped and tiny triangles , slivers , lines , perspective texture
#coordinates , mips) through the model
add_test(NAME model_wii COMMAND sh -c "NGC_GOLD_WII=\"$3\" $2 \"$1\" gx_wii > /dev/null && $2 \"$4\" \"$3\" ; r=$? ; rm -f \"$3\" ; exit $r" sh
	$<TARGET_FILE:ngc_unit> "${mdl_emu}" ${CMAKE_CURRENT_BINARY_DIR}/model_wii.ngv $<TARGET_FILE:gx_model>)
set_tests_properties(model_wii PROPERTIES LABELS "unit;fpga" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "gx_model: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "gx_model: [^\n]* : [1-9][0-9]* mismatches")
add_test(NAME model_wii_compact COMMAND sh -c "NGC_GOLD_COMPACT=1 NGC_GOLD_WII=\"$3\" $2 \"$1\" gx_wii > /dev/null && $2 \"$4\" \"$3\" ; r=$? ; rm -f \"$3\" ; exit $r" sh
	$<TARGET_FILE:ngc_unit> "${mdl_emu}" ${CMAKE_CURRENT_BINARY_DIR}/model_wii_compact.ngv $<TARGET_FILE:gx_model>)
set_tests_properties(model_wii_compact PROPERTIES LABELS "unit;fpga" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "gx_model: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "gx_model: [^\n]* : [1-9][0-9]* mismatches")

#differential fuzz of the setup unit and the planes vs setup.cpp , the texture unit , pe and copy unit vs the sw renderer
#(every format and mode , the parts the homebrew vectors don't reach)
add_test(NAME model_fuzz COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:gx_model> --fuzz 400)
set_tests_properties(model_fuzz PROPERTIES LABELS "unit;fpga" TIMEOUT 600 PASS_REGULAR_EXPRESSION "gx_model fuzz: .* : 0 failures")
