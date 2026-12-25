#unit tests , every tests/*.cpp goes into one ngc_unit executable
#unit_main.cpp does gc_init/gc_reset once and runs the registered tests (ngc_unit [name..])
file(GLOB NGC_UNIT_SRC CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/*.h)
add_executable(ngc_unit ${NGC_UNIT_SRC})
target_link_libraries(ngc_unit fpga_model gold_read gxt_read ngc_core)
target_compile_definitions(ngc_unit PRIVATE NGC_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
add_test(NAME ngc_unit COMMAND ngc_unit)
set_tests_properties(ngc_unit PROPERTIES LABELS unit)
#the dynarec (src/gc/jit) : nir core , the op / sequence / program differential fuzz (interpreter vs lift + irint) of the
#int/br/ls lifters , then the cpu core tests and the whole runner again on --cpu irint
add_test(NAME jit_fuzz COMMAND ngc_unit nir jit_fuzz jit_int jit_brls jit_ssa jit_region jit_fp)
set_tests_properties(jit_fuzz PROPERTIES LABELS "unit;jit")
add_test(NAME ngc_unit_irint COMMAND ngc_unit --cpu irint)
set_tests_properties(ngc_unit_irint PROPERTIES LABELS "unit;jit;irint")
#P2 : the host level core , the modules (ra , the x86-64 encoder / select / emit , the runtime) , every host (the code
#generator is host independent , the runtime tests skip w/o translated code) ; the whole runner on --cpu jit (NGC_JIT_RT
#hosts)
add_test(NAME jit_p2 COMMAND ngc_unit jit_core jit_ra jit_x64 jit_rt)
#a region that falls back to irint (a compile failure : 'jit : N x <reason>' at exit) fails them
set_tests_properties(jit_p2 PROPERTIES LABELS "unit;jit" FAIL_REGULAR_EXPRESSION "jit : [0-9]+ x ")
#P4 (docs/dynarec/A32.md) : the A32 encoder / kA32 / its rows , select / emit , the runtime , fastmem , every host
add_test(NAME jit_p4 COMMAND ngc_unit jit_a32 jit_a32_sel jit_rt jit_fm jit_a32_mem)
set_tests_properties(jit_p4 PROPERTIES LABELS "unit;jit" FAIL_REGULAR_EXPRESSION "jit : [0-9]+ x ")
if(NGC_JIT_RT)
	add_test(NAME ngc_unit_jit COMMAND ngc_unit --cpu jit)
	set_tests_properties(ngc_unit_jit PROPERTIES LABELS "unit;jit;${NGC_JIT_LABEL}" FAIL_REGULAR_EXPRESSION "jit : [0-9]+ x ")
	if(CMAKE_CROSSCOMPILING_EMULATOR)
		#on ci 15-30 min
		set_tests_properties(ngc_unit_jit PROPERTIES TIMEOUT 5400 COST 5000)
	endif()
	#the runtime w/ the tcb in an rwx mmap (the .text remap's fallback)
	add_test(NAME jit_rt_mmap COMMAND ngc_unit jit_rt)
	set_tests_properties(jit_rt_mmap PROPERTIES LABELS "unit;jit;${NGC_JIT_LABEL}" ENVIRONMENT NGC_RT_MMAP=1 FAIL_REGULAR_EXPRESSION "jit : [0-9]+ x ")
	#and w/ anonymous pages over it , for perf
	add_test(NAME jit_rt_perfmap COMMAND ngc_unit jit_rt)
	set_tests_properties(jit_rt_perfmap PROPERTIES LABELS "unit;jit;${NGC_JIT_LABEL}" ENVIRONMENT NGC_JIT_PERFMAP=1 FAIL_REGULAR_EXPRESSION "jit : [0-9]+ x ;no anonymous memory")
endif()
if(NGC_GX_WEBGPU)
	#the webgpu backend's unit tests alone (skip w/o an adapter) , for the webgpu label
	add_test(NAME ngc_unit_webgpu COMMAND ngc_unit gx_webgpu gx_wgpu_raster gx_wgpu_tev gx_wgpu_tex gx_wgpu_copy gx_wii)
	set_tests_properties(ngc_unit_webgpu PROPERTIES LABELS webgpu SKIP_REGULAR_EXPRESSION "no adapter , skipped")
endif()
#nullGC_fencesim : --fpga-irq async at the sw renderer's speed (fence/fencesim.cpp) ; the pictures are the strict run's
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
	add_executable(nullGC_fencesim ${CMAKE_SOURCE_DIR}/src/nullGC.cpp fence/fencesim.cpp)
	target_compile_definitions(nullGC_fencesim PRIVATE NGC_CLIPPER_SIM=1)
	target_link_libraries(nullGC_fencesim ngc_core)
endif()
