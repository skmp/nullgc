#nullGC
#cmake -B build && cmake --build build -j && ctest --test-dir build
cmake_minimum_required(VERSION 3.16)
project(nullGC C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

find_package(SDL2 QUIET)
find_program(NGC_PPC_GCC NAMES powerpc64-linux-gnu-gcc powerpc-linux-gnu-gcc powerpc-eabi-gcc
	HINTS $ENV{DEVKITPPC}/bin)
find_package(Python3 COMPONENTS Interpreter)

set(NGC_SDL_DEFAULT OFF)
if(SDL2_FOUND)
	set(NGC_SDL_DEFAULT ON)
endif()
set(NGC_HW_TESTS_DEFAULT OFF)
if(NGC_PPC_GCC AND Python3_Interpreter_FOUND)
	set(NGC_HW_TESTS_DEFAULT ON)
endif()

option(NGC_DYNAREC "build rec_v1 + il (x86-32 msvc only, does not build yet)" OFF)
option(NGC_FRONTEND_SDL "SDL2 frontend (nullGC)" ${NGC_SDL_DEFAULT})
option(NGC_HW_TESTS "build hw-tests/ DOLs, needs a ppc cross gcc" ${NGC_HW_TESTS_DEFAULT})
#AUTO: the hw-tests/bins DOLs when not building them , re-checked every configure
get_property(ngc_t CACHE NGC_HW_TESTS_PREBUILT PROPERTY TYPE)
if(ngc_t STREQUAL "BOOL")
	set(NGC_HW_TESTS_PREBUILT AUTO CACHE STRING "" FORCE)	#was an option
endif()
set(NGC_HW_TESTS_PREBUILT AUTO CACHE STRING "run the hw_ tests on the hw-tests/bins DOLs (AUTO/ON/OFF)")
set_property(CACHE NGC_HW_TESTS_PREBUILT PROPERTY STRINGS AUTO ON OFF)
set(NGC_HW_BINS ${CMAKE_SOURCE_DIR}/hw-tests/bins)
set(NGC_HW_PREBUILT OFF)
if(NGC_HW_TESTS_PREBUILT STREQUAL "AUTO")
	if(NOT NGC_HW_TESTS AND EXISTS ${NGC_HW_BINS}/smoke_alu.dol)
		set(NGC_HW_PREBUILT ON)
	endif()
elseif(NGC_HW_TESTS_PREBUILT)
	set(NGC_HW_PREBUILT ON)
endif()
set(NGC_FASTMEM_DEFAULT ON)
if(PSL1GHT OR EMSCRIPTEN)
	set(NGC_FASTMEM_DEFAULT OFF)
endif()
option(NGC_FASTMEM_WINDOW "reserve the 512MB guest physical window (needs mmap PROT_NONE)" ${NGC_FASTMEM_DEFAULT})
#whole program analysis for ahead of time code (docs/dynarec/AOT.md , src/gc/aot , nullGC --analyze) : the ir holds whole
#functions . off : the jit as it is
option(NGC_AOT "nullGC --analyze , ir capacities for whole functions" OFF)
#only what runs such code (docs/dynarec/AOT-FILE.md 9) , the ir's sizes stay the jit's . NGC_AOT has it too
option(NGC_AOT_RUN "ahead of time code runs , w/o the analyser" OFF)
#tools for the gx thread's speed (src/gc/gx/meas) , compiled out else : a recorder in it and gxreplay , which runs a recording again
option(NGC_GX_REC "record what the gx thread does (--gx-rec) , tools/gxreplay" OFF)
#counters in it (vertex reuse , draws) , --gx-count . not for a build that takes times
option(NGC_GX_COUNT "gx vertex reuse / draw counters (--gx-count)" OFF)
option(NGC_WERROR "warnings are errors (ci)" OFF)
#webgpu gx backend (src/gc/gx/webgpu , --gx-backend webgpu / sw+webgpu) , fetches wgpu-native (cmake/wgpu.cmake)
option(NGC_GX_WEBGPU "webgpu gx backend (wgpu-native , linux x86-64 only)" OFF)

#no fma contraction : gekko fp results must not depend on the host having fma (ppc64 , armv8)
add_compile_options(-Wall -fno-strict-aliasing -ffp-contract=off)
if(NGC_WERROR)
	add_compile_options(-Werror)
endif()

file(GLOB_RECURSE NGC_CORE_SRC CONFIGURE_DEPENDS
	src/gc/*.cpp src/gc/*.h src/platform/*.cpp src/platform/*.h)
list(FILTER NGC_CORE_SRC EXCLUDE REGEX "/gc/gekko/rec_v1/")
if(NOT NGC_AOT)
	set(ngc_aot_run ${NGC_CORE_SRC})
	list(FILTER ngc_aot_run INCLUDE REGEX "/gc/aot/aot_(run|file|sha|ccall|regs|patch)\\.")
	list(FILTER NGC_CORE_SRC EXCLUDE REGEX "/gc/aot/")
	if(NGC_AOT_RUN)
		list(APPEND NGC_CORE_SRC ${ngc_aot_run})
	endif()
endif()
if(NOT NGC_GX_WEBGPU)
	list(FILTER NGC_CORE_SRC EXCLUDE REGEX "/gc/gx/webgpu/")
endif()
list(APPEND NGC_CORE_SRC src/stdclass.cpp src/stdclass.h src/types.h src/basic_types.h)
#the clipper backend's driver (gx/clipper/ , fpga/clipper-dumpload/clipper_drv.cpp : the ring , the waits ;
#clipper_hw.cpp : /dev/mem) , linux : compiled in here , so the armhf release needs no fpga/ subdirectory
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	set(ngc_clip_dir ${CMAKE_SOURCE_DIR}/fpga/clipper-dumpload)
	list(APPEND NGC_CORE_SRC ${ngc_clip_dir}/clipper_drv.cpp ${ngc_clip_dir}/clipper_hw.cpp)
	file(GLOB ngc_clip_src CONFIGURE_DEPENDS src/gc/gx/clipper/*.cpp)
	#the dsp's fpga core talks through its io too , the interrupts come from it
	list(APPEND ngc_clip_src src/gc/dsp/dsp_fpga.cpp src/gc/host/fpga_irq.cpp)
	set_source_files_properties(${ngc_clip_src} PROPERTIES INCLUDE_DIRECTORIES ${ngc_clip_dir} COMPILE_DEFINITIONS NGC_CLIPPER_DRV=1)
endif()

#ipl rom fonts (tools/iplfont) , the committed yay0 blobs as c arrays , under the fonts' licenses (NOTICE)
set(f_note_ansi "DejaVu Sans 2.37 , (c) 2003 Bitstream , Inc. , Bitstream Vera license (tools/iplfont/LICENSE.DejaVu)")
set(f_note_sjis "Noto Sans JP 2.004 , (c) 2014-2021 Adobe , SIL OFL 1.1 (tools/iplfont/LICENSE.NotoSansJP) , + 1 DejaVu Sans glyph (U+2252 , LICENSE.DejaVu)")
foreach(f ansi sjis)
	set(f_bin ${CMAKE_SOURCE_DIR}/src/gc/exi/iplfont_${f}.bin)
	set(f_cpp ${CMAKE_BINARY_DIR}/gen/iplfont_${f}.cpp)
	add_custom_command(OUTPUT ${f_cpp}
		COMMAND ${CMAKE_COMMAND} -DIN=${f_bin} -DOUT=${f_cpp} -DNAME=iplfont_${f} "-DNOTE=font data , not MIT (see NOTICE) : ${f_note_${f}}" -P ${CMAKE_SOURCE_DIR}/cmake/bin2c.cmake
		DEPENDS ${f_bin} ${CMAKE_SOURCE_DIR}/cmake/bin2c.cmake
		COMMENT "iplfont_${f}.cpp" VERBATIM)
	list(APPEND NGC_CORE_SRC ${f_cpp})
endforeach()

#the version of the aot's code generator , out of its sources at every build
if(NGC_AOT OR NGC_AOT_RUN)
	set(ngc_aot_ver ${CMAKE_BINARY_DIR}/gen/aot_version.cpp)
	add_custom_target(ngc_aot_version
		COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/src -DOUT=${ngc_aot_ver} -DLIST=${CMAKE_BINARY_DIR}/gen/aot_version.txt -P ${CMAKE_SOURCE_DIR}/cmake/aot_version.cmake
		BYPRODUCTS ${ngc_aot_ver} COMMENT "aot_version.cpp" VERBATIM)
	list(APPEND NGC_CORE_SRC ${ngc_aot_ver})
endif()

#webgpu backend shaders : one source , the module files in this order (wgsl/common.wgsl explains the split)
if(NGC_GX_WEBGPU)
	set(w_names common raster tex tev pe copy main)
	set(w_files)
	foreach(n ${w_names})
		list(APPEND w_files ${CMAKE_SOURCE_DIR}/src/gc/gx/webgpu/wgsl/${n}.wgsl)
	endforeach()
	string(REPLACE ";" "|" w_in "${w_files}")
	set(w_cpp ${CMAKE_BINARY_DIR}/gen/wg_wgsl.cpp)
	add_custom_command(OUTPUT ${w_cpp}
		COMMAND ${CMAKE_COMMAND} "-DIN=${w_in}" -DOUT=${w_cpp} -DNAME=wg_wgsl -P ${CMAKE_SOURCE_DIR}/cmake/wgsl2c.cmake
		DEPENDS ${w_files} ${CMAKE_SOURCE_DIR}/cmake/wgsl2c.cmake ${CMAKE_SOURCE_DIR}/cmake/bin2c.cmake
		COMMENT "wg_wgsl.cpp" VERBATIM)
	list(APPEND NGC_CORE_SRC ${w_cpp})
	include(cmake/wgpu.cmake)
endif()

if(NGC_DYNAREC)
	message(WARNING "NGC_DYNAREC: rec_v1/il are still x86-32 msvc code and will not build")
	file(GLOB NGC_REC_SRC src/gc/gekko/rec_v1/*.cpp src/il/*.cpp)
	list(APPEND NGC_CORE_SRC ${NGC_REC_SRC})
endif()

find_package(Threads REQUIRED)

add_library(ngc_core STATIC ${NGC_CORE_SRC})
if(NGC_AOT OR NGC_AOT_RUN)
	add_dependencies(ngc_core ngc_aot_version)
endif()
target_include_directories(ngc_core PUBLIC src)
target_link_libraries(ngc_core PUBLIC Threads::Threads)
#armv7 (gcc , gnu ld) : the xf's kernels w/o gcc's array prefetch (it unrolls every loop for it) and its scheduling before the
#registers are given out (it spills half of them) ; what the gx thread runs in every draw in one place (cmake/gx_hot.ld)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND CMAKE_SIZEOF_VOID_P EQUAL 4 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	set_property(SOURCE src/gc/gx/xf/xf_fast.cpp APPEND PROPERTY COMPILE_OPTIONS -fno-schedule-insns -fno-prefetch-loop-arrays)
	set_property(SOURCE src/gc/gx/xf/xf_fast.cpp src/gc/gx/gx_cp.cpp src/gc/gx/gx_fifo.cpp src/gc/gx/vtx/vtx.cpp src/gc/gx/setup/setup.cpp
		src/gc/gx/clipper/crl_enc.cpp src/gc/gx/clipper/be_clipper.cpp APPEND PROPERTY COMPILE_OPTIONS -ffunction-sections)
	target_link_options(ngc_core INTERFACE -Wl,-T,${CMAKE_SOURCE_DIR}/cmake/gx_hot.ld)
	set_property(TARGET ngc_core APPEND PROPERTY INTERFACE_LINK_DEPENDS ${CMAKE_SOURCE_DIR}/cmake/gx_hot.ld)
endif()
if(NGC_DYNAREC)
	target_compile_definitions(ngc_core PUBLIC NGC_DYNAREC=1)
endif()
#0 or 1 everywhere (nir.h sizes the ir w/ it)
target_compile_definitions(ngc_core PUBLIC NGC_AOT=$<BOOL:${NGC_AOT}> NGC_AOT_RUN=$<OR:$<BOOL:${NGC_AOT}>,$<BOOL:${NGC_AOT_RUN}>>)
if(NGC_GX_REC)
	target_compile_definitions(ngc_core PUBLIC NGC_GX_REC=1)
	#(meas/gx_ideal.h : a clipper_io)
	target_include_directories(ngc_core PUBLIC ${CMAKE_SOURCE_DIR}/fpga/clipper-dumpload)
endif()
if(NGC_GX_COUNT)
	target_compile_definitions(ngc_core PUBLIC NGC_GX_COUNT=1)
endif()
if(NGC_FASTMEM_WINDOW)
	target_compile_definitions(ngc_core PUBLIC NGC_FASTMEM_WINDOW=1)
endif()
if(NGC_GX_WEBGPU)
	target_compile_definitions(ngc_core PUBLIC NGC_GX_WEBGPU=1)
	target_link_libraries(ngc_core PUBLIC ngc_wgpu)
endif()

#dsp assembler / disassembler
add_executable(dspasm tools/dspasm/dspasm.cpp)
target_link_libraries(dspasm ngc_core)

add_executable(nullGC_headless src/nullGC.cpp)
target_link_libraries(nullGC_headless ngc_core)

#a recording (nullGC --gx-rec) through the gx thread's code , timed
if(NGC_GX_REC AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_executable(gxreplay tools/gxreplay/gxreplay.cpp)
	target_link_libraries(gxreplay ngc_core)
endif()

if(NGC_FRONTEND_SDL)
	if(NOT SDL2_FOUND)
		message(FATAL_ERROR "NGC_FRONTEND_SDL needs SDL2")
	endif()
	add_executable(nullGC src/nullGC.cpp src/frontend/sdl/sdl_frontend.cpp src/frontend/sdl/sdl_frontend.h)
	target_compile_definitions(nullGC PRIVATE NGC_FRONTEND_SDL=1)
	if(TARGET SDL2::SDL2)
		target_link_libraries(nullGC ngc_core SDL2::SDL2)
	else()
		target_include_directories(nullGC PRIVATE ${SDL2_INCLUDE_DIRS})
		target_link_libraries(nullGC ngc_core ${SDL2_LIBRARIES})
	endif()
endif()

#the jit (src/gc/jit) runs translated code on x86-64 hosts and (P4 , docs/dynarec/A32.md) armv7 A32 linux hosts : the
#--cpu jit / lockstep tests are registered there (the code generator and its unit tests build and run everywhere)
set(NGC_JIT_X64 OFF)
#(and not windows : jit.h's NGC_JIT_X64 , the same gate)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT WIN32)
	set(NGC_JIT_X64 ON)
endif()
#jit.h's NGC_JIT_A32 (arm state , vfp + neon , hard float : the armhf toolchains' flags)
set(NGC_JIT_A32 OFF)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND CMAKE_SIZEOF_VOID_P EQUAL 4 AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
	set(NGC_JIT_A32 ON)
endif()
#the A32 runtime runs blocks : rt flips it (w/ jit.h's NGC_JIT_A32_RT) when rt_a32.cpp is complete
set(NGC_JIT_A32_RT ON)
#translated code runs here : the jit tests are registered , labelled x64 / a32
set(NGC_JIT_RT OFF)
set(NGC_JIT_LABEL x64)
if(NGC_JIT_X64 OR (NGC_JIT_A32 AND NGC_JIT_A32_RT))
	set(NGC_JIT_RT ON)
endif()
if(NGC_JIT_A32)
	set(NGC_JIT_LABEL a32)
endif()

#tests
enable_testing()

if(Python3_Interpreter_FOUND)
	add_test(NAME ovh_check COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/ovh/ovh.py --check)
	set_tests_properties(ovh_check PROPERTIES LABELS "full;lint")
	#reference models behind hw-test expectations (frame crcs etc) , hw-tests/tools/*_ref.py --check
	file(GLOB NGC_REF_PY CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/hw-tests/tools/*_ref.py)
	foreach(r ${NGC_REF_PY})
		get_filename_component(n ${r} NAME_WE)
		add_test(NAME ${n} COMMAND ${Python3_EXECUTABLE} ${r} --check)
		set_tests_properties(${n} PROPERTIES LABELS "full;lint")
	endforeach()
	#ipl fonts : yay0 , the committed blobs (+ fresh renders w/ the pinned pillow and fonts , skipped otherwise)
	add_test(NAME iplfont_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/iplfont/test_iplfont.py)
	set_tests_properties(iplfont_test PROPERTIES LABELS "full;lint")
	#disc images from dols : tools/mkgcm (our apploader , the image layout ; the blob against a fresh build w/ clang)
	add_test(NAME mkgcm_test COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/mkgcm/test_mkgcm.py)
	set_tests_properties(mkgcm_test PROPERTIES LABELS unit)
	#the wii runner refuses the tests that can hang a console
	add_test(NAME wii_run_guard COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/hw-tests/wii/test_wiimon.py)
	set_tests_properties(wii_run_guard PROPERTIES LABELS "full;lint")
endif()

#clang-format check , only w/ the pinned 23.1.5
find_program(NGC_CLANG_FORMAT NAMES clang-format)
if(NGC_CLANG_FORMAT)
	execute_process(COMMAND ${NGC_CLANG_FORMAT} --version OUTPUT_VARIABLE ngc_cf_ver)
	if(ngc_cf_ver MATCHES " 23\\.1\\.5")
		add_test(NAME format_check COMMAND sh ${CMAKE_SOURCE_DIR}/scripts/format_check.sh ${NGC_CLANG_FORMAT})
		set_tests_properties(format_check PROPERTIES LABELS "full;lint")
	endif()
endif()

#unit tests , tests/*.cpp -> ngc_unit
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
	add_subdirectory(tests)
endif()

#fpga prep (fpga/ , docs/fpga/) : trace reader , texture study , golden vectors , c model
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
	add_subdirectory(fpga/trace)
	add_subdirectory(fpga/study)
	add_subdirectory(fpga/common)
	add_subdirectory(fpga/model)
	#clipper-dumpload : the board's test program (linux , /dev/mem) , its run shared w/ core_sim
	if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
		add_subdirectory(fpga/clipper-dumpload)
	endif()
endif()
#the verilator bench (fpga/sim) : host builds only , skipped w/o verilator
if(NOT CMAKE_CROSSCOMPILING)
	add_subdirectory(fpga/sim)
endif()

#decoder fuzz vs linear scan, built w/ the target compiler
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
	add_executable(ovh_test_decode ovh/test_decode.c)
	target_include_directories(ovh_test_decode PRIVATE src/gc/gekko)
	add_test(NAME ovh_decode COMMAND ovh_test_decode 1000000)
	set_tests_properties(ovh_decode PROPERTIES LABELS smoke)
endif()

#a number option w/ no number (or out of range) prints the usage , a good one gets to the (missing) dol
if(NOT WIN32 AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME cli_numbers COMMAND sh -c "for o in '--disc-speed abc' '--disc-speed 0' '--disc-speed 1001' '--speed-log abc' '--speed-log 5x' '--scanlines on' '--deinterlace on' '--audio-stretch 1' '--av-lock 1' '--dsp-sync on' ; do \"$0\" $o /nonexistent.dol | grep -q '^usage' || { echo \"$o : taken\" ; exit 1 ; } ; done ; ! \"$0\" --disc-speed 16 --speed-log 5 --scanlines fields --deinterlace off --audio-stretch off --av-lock off --dsp-sync strict /nonexistent.dol | grep -q '^usage'" $<TARGET_FILE:nullGC_headless>)
	set_tests_properties(cli_numbers PROPERTIES LABELS smoke)
	#the audio dsp's : a rom image of the wrong size , a trace that can't be written , options that do nothing are said
	add_test(NAME cli_dsp COMMAND sh -c "f=cli_dsp.rom ; e=\"$0 --dsp lle --dsp-rom $f\" ; dd if=/dev/zero of=$f bs=8193 count=1 2>/dev/null ; $e /nonexistent.dol | grep -q \"^dsp: $f isn't a 8192\" || { echo 'a long rom : taken' ; exit 1 ; } ; dd if=/dev/zero of=$f bs=8192 count=1 2>/dev/null ; ! $e /nonexistent.dol | grep -q \"isn't\" || { echo 'a rom : not taken' ; exit 1 ; } ; $e --dsp-trace /nonexistent/t /nonexistent.dol | grep -q '^dsp: /nonexistent/t can' || { echo 'the trace : not said' ; exit 1 ; } ; \"$0\" --dsp-stats /nonexistent.dol | grep -q 'do nothing w/o --dsp'" $<TARGET_FILE:nullGC_headless>)
	set_tests_properties(cli_dsp PROPERTIES LABELS smoke)
endif()

#hw-tests DOLs , built from source or the prebuilt ones in the hw-tests/bins submodule
if(NGC_HW_TESTS)
	add_subdirectory(hw-tests)
endif()
if(NGC_HW_PREBUILT)
	file(GLOB NGC_HW_TEST_DOLS CONFIGURE_DEPENDS ${NGC_HW_BINS}/*.dol)
endif()
if(NOT NGC_HW_TEST_DOLS)
	message(STATUS "no hw_ tests: needs a ppc cross gcc or hw-tests/bins (git submodule update --init)")
endif()
#nullGC --analyze end to end (docs/dynarec/AOT.md) : the form , the same bytes twice , tools/aot_diff.py
if(NGC_AOT AND NGC_HW_TEST_DOLS AND Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
	set(NGC_AOT_DOLS)
	foreach(d ${NGC_HW_TEST_DOLS})
		if(d MATCHES "/(br_crops|ps_quant|int_div)\\.dol$")
			list(APPEND NGC_AOT_DOLS ${d})
		endif()
	endforeach()
	if(EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/opengx/cube_tex/cube_tex.dol)
		list(APPEND NGC_AOT_DOLS ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/opengx/cube_tex/cube_tex.dol)
	endif()
	add_test(NAME cli_aot COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_run.py $<TARGET_FILE:nullGC_headless> ${CMAKE_SOURCE_DIR}/tools/aot_diff.py ${NGC_AOT_DOLS})
	set_tests_properties(cli_aot PROPERTIES LABELS "full;jit;aot")
	foreach(d ${NGC_HW_TEST_DOLS})
		if(d MATCHES "/int_div\\.dol$")
			add_test(NAME cli_aot_file COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_file_cli.py $<TARGET_FILE:nullGC_headless> ${CMAKE_SOURCE_DIR} ${CMAKE_COMMAND} ${d})
			set_tests_properties(cli_aot_file PROPERTIES LABELS "full;jit;aot")
		endif()
	endforeach()
	#programs all of has to compile . the repository's , and what this has (nbench , .. : dols or disc images)
	set(NGC_AOT_PROGRAMS "" CACHE STRING "more programs for cli_aot_compiles")
	set(NGC_AOT_ALL ${NGC_AOT_PROGRAMS})
	if(EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/grrlib/3D_sample5/3D_sample5.dol)
		list(APPEND NGC_AOT_ALL ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/grrlib/3D_sample5/3D_sample5.dol)
	endif()
	if(NGC_AOT_ALL)
		add_test(NAME cli_aot_compiles COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_compiles.py $<TARGET_FILE:nullGC_headless> ${NGC_AOT_ALL})
		set_tests_properties(cli_aot_compiles PROPERTIES LABELS "full;jit;aot")
	endif()
endif()
#homebrew by its aot file next to the interpreter and the jit , on ARM or under the emulator . the file by a pc's build of the same
#sources (NGC_AOT_BUILDER , minutes less) or by this one
if(NGC_AOT AND Python3_Interpreter_FOUND AND CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND (NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR))
	set(NGC_AOT_BUILDER "" CACHE FILEPATH "a pc's nullGC_headless of these sources , makes the files for hb_aot_*")
	set(bld $<TARGET_FILE:nullGC_headless>)
	if(NGC_AOT_BUILDER)
		set(bld ${NGC_AOT_BUILDER})
	endif()
	#(3D_sample5 : interrupts , threads ; cube_tex : it prints , a function that jumps out w/ its frame there)
	foreach(d grrlib/3D_sample5/3D_sample5 opengx/cube_tex/cube_tex)
		get_filename_component(n ${d} NAME)
		if(EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/${d}.dol)
			add_test(NAME hb_aot_${n} COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_run2.py ${bld} $<TARGET_FILE:nullGC_headless>
				${CMAKE_CROSSCOMPILING_EMULATOR} -- ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/${d}.dol 31)
			set_tests_properties(hb_aot_${n} PROPERTIES LABELS "full;jit;aot" TIMEOUT 3000)
		endif()
	endforeach()
	#(3D_Light1 : draws enough at once for a vertex kernel)
	set(d ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/grrlib/3D_Light1/3D_Light1.dol)
	if(EXISTS ${d})
		add_test(NAME hb_aot_vert COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_vert.py ${bld} $<TARGET_FILE:nullGC_headless>
			${CMAKE_CROSSCOMPILING_EMULATOR} -- ${d} 40)
		set_tests_properties(hb_aot_vert PROPERTIES LABELS "full;jit;aot" TIMEOUT 3000)
		if(NGC_AOT_BUILDER)
			add_test(NAME hb_aot_same_vert COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_same.py ${NGC_AOT_BUILDER} $<TARGET_FILE:nullGC_headless>
				${CMAKE_CROSSCOMPILING_EMULATOR} -- ${d})
			set_tests_properties(hb_aot_same_vert PROPERTIES LABELS "full;jit;aot" TIMEOUT 3000)
		endif()
	endif()
	set(d ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins/grrlib/3D_sample5/3D_sample5.dol)
	if(EXISTS ${d})
		#(the launcher's other choice , its code is another one)
		add_test(NAME hb_aot_options COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_run2.py --with "--gx-sync strict"
			${bld} $<TARGET_FILE:nullGC_headless> ${CMAKE_CROSSCOMPILING_EMULATOR} -- ${d} 31)
		set_tests_properties(hb_aot_options PROPERTIES LABELS "full;jit;aot" TIMEOUT 3000)
		if(NGC_AOT_BUILDER)
			add_test(NAME hb_aot_same COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_same.py ${NGC_AOT_BUILDER} $<TARGET_FILE:nullGC_headless>
				${CMAKE_CROSSCOMPILING_EMULATOR} -- ${d})
			set_tests_properties(hb_aot_same PROPERTIES LABELS "full;jit;aot" TIMEOUT 3000)
		endif()
	endif()
	#a benchmark , by the jit and by its file (docs/dynarec/AOT.md) : on an ARM it may not be slower than the jit , under an emulator only
	#that it runs and says the same is looked at
	set(NGC_NBENCH "" CACHE STRING "nbench's dols (nbench-gc.dol , nbenchf-gc.dol) for bench_aot")
	if(NGC_NBENCH)
		if(CMAKE_CROSSCOMPILING)
			set(o --cycles 2000000000)
		else()
			set(o --rounds 3 --most 1)
		endif()
		if(NGC_AOT_BUILDER)
			list(APPEND o --build ${bld})
		endif()
		add_test(NAME bench_aot COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/tests/aot_bench.py ${o} $<TARGET_FILE:nullGC_headless>
			${CMAKE_CROSSCOMPILING_EMULATOR} -- ${NGC_NBENCH})
		set_tests_properties(bench_aot PROPERTIES LABELS "bench;jit;aot" TIMEOUT 3000 RUN_SERIAL TRUE)
	endif()
endif()
#the wii probe of the pe interrupt register (docs/hw/PE.md) on nullGC
if(NGC_HW_TESTS AND Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
	find_program(NGC_WII_GCC NAMES powerpc64-linux-gnu-gcc)
	find_program(NGC_WII_OBJCOPY NAMES powerpc64-linux-gnu-objcopy)
	if(NGC_WII_GCC AND NGC_WII_OBJCOPY)
		add_test(NAME wii_pe COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/hw-tests/wii/pe.py $<TARGET_FILE:nullGC_headless>)
		add_test(NAME wii_pe_inline COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/hw-tests/wii/pe.py
			$<TARGET_FILE:nullGC_headless> --gx-inline)
		set_tests_properties(wii_pe wii_pe_inline PROPERTIES LABELS full)
		#the dsp probes (docs/hw/DSP.md) on the lle core , against a wii's answers
		add_test(NAME wii_dsp_prog COMMAND ${CMAKE_COMMAND} -E env NGC_DSPASM=$<TARGET_FILE:dspasm>
			${Python3_EXECUTABLE} -B ${CMAKE_SOURCE_DIR}/hw-tests/wii/dsp_prog.py --check $<TARGET_FILE:nullGC_headless>)
		set_tests_properties(wii_dsp_prog PROPERTIES LABELS full)
	endif()
endif()
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
	#one hw_<t> per DOL , markers in hw-tests/tests/<t>.S (see hw-tests/CMakeLists.txt) , one per line:
	#  //ngc-known-fail: ids        known failing checks (or NGC_KNOWN_<t> here) , the run fails if the set changes
	#  //ngc-disabled               registered but not run
	#  //ngc-args: <args>           extra nullGC_headless args (several lines add up)
	#  //ngc-expect-stdout: <re>    the output must match the (cmake) regex , each line one more regex
	#  //ngc-frame-crc: <field> <crc>  w/ --frame-crc , field <field> must have crc <crc> (several lines ok)
	#  //ngc-gcm: [args]            boots <t>.gcm (built next to the DOL) w/ --disc instead of the DOL
	#  //ngc-gcm-with-dol           ngc-gcm , but boot the DOL w/ the disc inserted
	#the last four run through hw-tests/run_test.cmake , the exit code still has to be the --test pass (0)
	foreach(dol ${NGC_HW_TEST_DOLS})
		get_filename_component(t ${dol} NAME_WE)
		get_filename_component(t_dir ${dol} DIRECTORY)
		set(t_src ${CMAKE_SOURCE_DIR}/hw-tests/tests/${t}.S)
		set(t_known ${NGC_KNOWN_${t}})
		set(t_disabled)
		set(t_wrap)
		set(t_gcm)
		set(t_gcm_dol)
		#the dsp ones on the lle core too
		if(t MATCHES "^dsp_")
			add_test(NAME hw_${t}_lle COMMAND nullGC_headless --test --dsp lle ${dol})
			set_tests_properties(hw_${t}_lle PROPERTIES TIMEOUT 120)
		endif()
		if(EXISTS ${t_src})
			file(STRINGS ${t_src} t_kf REGEX "^[ \t]*//ngc-known-fail:")
			foreach(l ${t_kf})
				string(REGEX MATCH "//ngc-known-fail:[ \t]*([0-9,]*)" l "${l}")
				set(l "${CMAKE_MATCH_1}")
				if(t_known AND l)
					set(t_known "${t_known},${l}")
				elseif(l)
					set(t_known "${l}")
				endif()
			endforeach()
			file(STRINGS ${t_src} t_disabled REGEX "^[ \t]*//ngc-disabled")
			file(STRINGS ${t_src} t_wrap REGEX "^[ \t]*//ngc-(args|expect-stdout|frame-crc|gcm)")
			file(STRINGS ${t_src} t_gcm REGEX "^[ \t]*//ngc-gcm(:|$)")
			file(STRINGS ${t_src} t_gcm_dol REGEX "^[ \t]*//ngc-gcm-with-dol")
		endif()
		if(t_gcm_dol)
			set(t_gcm ON)
		endif()
		#disc image missing (no mkgcm.py / not in bins) : registered , disabled
		if(t_gcm AND NOT EXISTS ${t_dir}/${t}.gcm AND NOT NGC_HW_TESTS)
			set(t_disabled ON)
		elseif(t_gcm AND NGC_HW_TESTS AND NOT EXISTS ${CMAKE_SOURCE_DIR}/hw-tests/tools/mkgcm.py)
			set(t_disabled ON)
		endif()
		if(t_wrap)
			string(REPLACE ";" "|" t_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
			set(t_disc)
			if(t_gcm)
				set(t_disc ${t_dir}/${t}.gcm)
			endif()
			add_test(NAME hw_${t} COMMAND ${CMAKE_COMMAND} -DNGC_EXE=$<TARGET_FILE:nullGC_headless> "-DNGC_EMU=${t_emu}"
				-DNGC_SRC=${t_src} -DNGC_DOL=${dol} -DNGC_DISC=${t_disc} -DNGC_DISC_DOL=${t_gcm_dol} -DNGC_KNOWN=${t_known}
				-P ${CMAKE_SOURCE_DIR}/hw-tests/run_test.cmake)
		elseif(t_known)
			add_test(NAME hw_${t} COMMAND nullGC_headless --test --known-fail ${t_known} ${dol})
		else()
			add_test(NAME hw_${t} COMMAND nullGC_headless --test ${dol})
		endif()
		if(t_disabled)
			set_tests_properties(hw_${t} PROPERTIES DISABLED TRUE LABELS full)
		else()
			set_tests_properties(hw_${t} PROPERTIES LABELS smoke)
		endif()
		#every hw test again on --cpu irint (gc/jit , the dynarec's ir interpreter) , same expectations
		if(NOT t_disabled)
			if(t_wrap)
				string(REPLACE ";" "|" t_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
				set(t_disc)
				if(t_gcm)
					set(t_disc ${t_dir}/${t}.gcm)
				endif()
				add_test(NAME hw_${t}_irint COMMAND ${CMAKE_COMMAND} -DNGC_EXE=$<TARGET_FILE:nullGC_headless> "-DNGC_EMU=${t_emu}"
					-DNGC_SRC=${t_src} -DNGC_DOL=${dol} -DNGC_DISC=${t_disc} -DNGC_DISC_DOL=${t_gcm_dol} -DNGC_KNOWN=${t_known}
					"-DNGC_XARGS=--cpu|irint" -P ${CMAKE_SOURCE_DIR}/hw-tests/run_test.cmake)
			elseif(t_known)
				add_test(NAME hw_${t}_irint COMMAND nullGC_headless --test --cpu irint --known-fail ${t_known} ${dol})
			else()
				add_test(NAME hw_${t}_irint COMMAND nullGC_headless --test --cpu irint ${dol})
			endif()
			set_tests_properties(hw_${t}_irint PROPERTIES LABELS "smoke;irint;jit")
		endif()
		#and on --cpu jit (NGC_JIT_RT hosts) , and under --jit-lockstep (every block against the interpreter)
		if(NOT t_disabled AND NGC_JIT_RT)
			foreach(v jit lockstep)
				set(va --cpu jit)
				if(v STREQUAL lockstep)
					set(va --jit-lockstep)
				endif()
				if(t_wrap)
					string(REPLACE ";" "|" t_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
					set(t_disc)
					if(t_gcm)
						set(t_disc ${t_dir}/${t}.gcm)
					endif()
					string(REPLACE ";" "|" vx "${va}")
					add_test(NAME hw_${t}_${v} COMMAND ${CMAKE_COMMAND} -DNGC_EXE=$<TARGET_FILE:nullGC_headless> "-DNGC_EMU=${t_emu}"
						-DNGC_SRC=${t_src} -DNGC_DOL=${dol} -DNGC_DISC=${t_disc} -DNGC_DISC_DOL=${t_gcm_dol} -DNGC_KNOWN=${t_known}
						"-DNGC_XARGS=${vx}" -P ${CMAKE_SOURCE_DIR}/hw-tests/run_test.cmake)
				elseif(t_known)
					add_test(NAME hw_${t}_${v} COMMAND nullGC_headless --test ${va} --known-fail ${t_known} ${dol})
				else()
					add_test(NAME hw_${t}_${v} COMMAND nullGC_headless --test ${va} ${dol})
				endif()
				set_tests_properties(hw_${t}_${v} PROPERTIES LABELS "smoke;jit;${NGC_JIT_LABEL}" FAIL_REGULAR_EXPRESSION "jit-lockstep: diverged;jit : [0-9]+ x ")
				#lockstep under an emulator (qemu cortex-a9 , on ci : vi_timing 52-75 min , over 90 on a slow runner , vi_xfb
				#17-40) : full and long , w/ the room for it , and started first (COST)
				if(v STREQUAL lockstep AND CMAKE_CROSSCOMPILING_EMULATOR)
					set_tests_properties(hw_${t}_${v} PROPERTIES LABELS "full;long;jit;${NGC_JIT_LABEL}" TIMEOUT 10800 COST 10000)
				endif()
			endforeach()
		endif()
		#webgpu builds : every gx test again on the webgpu backend (_webgpu) and the compare backend (_cmp , efbs
		#compared after every draw/op/sync) , same expectations , skipped w/o an adapter
		if(NGC_GX_WEBGPU AND t MATCHES "^gx_" AND NOT t_disabled)
			foreach(wb webgpu cmp)
				set(wa webgpu)
				if(wb STREQUAL cmp)
					set(wa sw+webgpu --gx-compare every)
				endif()
				if(t_wrap)
					string(REPLACE ";" "|" wx "${wa}")
					add_test(NAME hw_${t}_${wb} COMMAND ${CMAKE_COMMAND} -DNGC_EXE=$<TARGET_FILE:nullGC_headless> "-DNGC_EMU=${t_emu}"
						-DNGC_SRC=${t_src} -DNGC_DOL=${dol} -DNGC_DISC=${t_disc} -DNGC_DISC_DOL=${t_gcm_dol} -DNGC_KNOWN=${t_known}
						"-DNGC_XARGS=--gx-backend|${wx}" -P ${CMAKE_SOURCE_DIR}/hw-tests/run_test.cmake)
				elseif(t_known)
					add_test(NAME hw_${t}_${wb} COMMAND nullGC_headless --test --known-fail ${t_known} --gx-backend ${wa} ${dol})
				else()
					add_test(NAME hw_${t}_${wb} COMMAND nullGC_headless --test --gx-backend ${wa} ${dol})
				endif()
				set_tests_properties(hw_${t}_${wb} PROPERTIES LABELS webgpu SKIP_REGULAR_EXPRESSION "gx: webgpu: no adapter"
					FAIL_REGULAR_EXPRESSION "gx-compare: first mismatch;gx: webgpu: error;gx: webgpu: device lost")
			endforeach()
		endif()
	endforeach()

	#homebrew (hw-tests/homebrew/bins submodule) , runs N cycles w/ --trace-mmio , passes if the last hw register access
	#before the end is the expected one (a stable spin) and nothing invalid/unimplemented ran ; a crash or non zero exit fails
	#240p : libogc init (pi/exi/dsp/ar/si) , vi init , si poll setup (0x6430 , ~24M cycles) , then the main thread is silent
	#while the vi retrace handler runs every field (di1 ack) ; checked at 32M after a full retrace following the si setup.
	#later (~140M , field 17) gx init ends with a draw done (bp 0x45 = 2 via the gather pipe) , the gx consumer raises pe finish
	#and it goes on drawing frames (draw done + pe isr each frame) ; inline here , hb_240p_menu_threaded runs the gx thread
	set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
	#the same programs booted from a disc image (tools/mkgcm , --disc : nullGC's ipl hle runs our apploader) : the dol's
	#field 29/30 crcs show up later (the disc reads take dvd time : cube_tex +24 fields , 3D_Light1 +35)
	if(Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
		foreach(e "cube_tex opengx/cube_tex/cube_tex.dol 60 0xD08AD573 0x12CCB04D"
				"3D_Light1 grrlib/3D_Light1/3D_Light1.dol 70 0x3DF4B910 0xCC12E561")
			string(REPLACE " " ";" e "${e}")
			list(GET e 0 t)
			list(GET e 1 dol)
			list(GET e 2 nf)
			list(GET e 3 c1)
			list(GET e 4 c2)
			#checked by grep : a failing (.*\n)* pass regex backtracks for minutes in ctest
			add_test(NAME hb_${t}_iso COMMAND sh -c "${Python3_EXECUTABLE} -I $1 $2 $3 || exit 1 ; c1=$4 ; c2=$5 ; shift 5 ; \"$@\" > $0.log 2>&1 ; r=$? ; grep -q '^boot: disc N01E00 , apploader' $0.log && grep -A1 \"crc $c1\" $0.log | grep -q \"crc $c2\" && [ $r = 0 ] && echo 'iso: the dol frames' || { tail -5 $0.log ; echo \"iso: fail , exit $r\" ; }"
				${CMAKE_CURRENT_BINARY_DIR}/hb_${t}_iso ${CMAKE_SOURCE_DIR}/tools/mkgcm/mkgcm.py ${NGC_HB}/${dol}
				${CMAKE_CURRENT_BINARY_DIR}/hb_${t}.iso ${c1} ${c2} $<TARGET_FILE:nullGC_headless> --gx-inline --gx-sw-threads 2
				--rtc 0 --halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf} --disc ${CMAKE_CURRENT_BINARY_DIR}/hb_${t}.iso)
			set_tests_properties(hb_${t}_iso PROPERTIES LABELS full TIMEOUT 300
				PASS_REGULAR_EXPRESSION "iso: the dol frames" FAIL_REGULAR_EXPRESSION "iso: fail")
		endforeach()
	endif()
	#a screenshot in a run (tests/shot_run.py) : the png has the field's lines , the run's crcs are those w/o it
	if(Python3_Interpreter_FOUND AND EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
		add_test(NAME hb_shot COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tests/shot_run.py ${NGC_HB}/opengx/cube_tex/cube_tex.dol 30
			${CMAKE_CURRENT_BINARY_DIR}/hb_shot ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> --xf-exact --fp exact)
		set_tests_properties(hb_shot PROPERTIES LABELS full TIMEOUT 600)
	endif()
	set(NGC_HB_240p 240p/240pSuite-1.10b.dol 32000000 "mmio: w32 0xCC006430 = 0xF60280\n.*\nmmio: w16 0xCC002034 = 0x1001\nmmio: r16 0xCC002038 = 0x0\nmmio: r16 0xCC00203C = 0x0\nmmio: r16 0xCC00203C = 0x0")
	foreach(t 240p)
		list(GET NGC_HB_${t} 0 dol)
		list(GET NGC_HB_${t} 1 cycles)
		list(GET NGC_HB_${t} 2 stop)
		if(EXISTS ${NGC_HB}/${dol})
			#PASS_REGULAR_EXPRESSION ignores the exit code , the wrapper prints it
			add_test(NAME hb_${t} COMMAND sh -c "\"$@\"; r=$?; [ $r = 0 ] || echo \"hb: exit $r\"" sh
				${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> --gx-inline --trace-mmio --halt-on-invalid --max-cycles ${cycles} ${NGC_HB}/${dol})
			set_tests_properties(hb_${t} PROPERTIES LABELS full TIMEOUT 60
				PASS_REGULAR_EXPRESSION "\n${stop}\ncpu thread term" FAIL_REGULAR_EXPRESSION "hb: exit;not implemented")
			add_test(NAME hb_${t}_irint COMMAND sh -c "\"$@\"; r=$?; [ $r = 0 ] || echo \"hb: exit $r\"" sh
				${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> --cpu irint --gx-inline --trace-mmio --halt-on-invalid --max-cycles ${cycles} ${NGC_HB}/${dol})
			set_tests_properties(hb_${t}_irint PROPERTIES LABELS "full;jit" TIMEOUT 120
				PASS_REGULAR_EXPRESSION "\n${stop}\ncpu thread term" FAIL_REGULAR_EXPRESSION "hb: exit;not implemented")
			#jit , and the whole libogc init under lockstep
			if(NGC_JIT_RT)
				foreach(v jit lockstep)
					set(va --cpu jit)
					if(v STREQUAL lockstep)
						set(va --jit-lockstep)
					endif()
					add_test(NAME hb_${t}_${v} COMMAND sh -c "\"$@\"; r=$?; [ $r = 0 ] || echo \"hb: exit $r\"" sh
						${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> ${va} --gx-inline --trace-mmio --halt-on-invalid --max-cycles ${cycles} ${NGC_HB}/${dol})
					set_tests_properties(hb_${t}_${v} PROPERTIES LABELS "full;jit;${NGC_JIT_LABEL}" TIMEOUT 300
						PASS_REGULAR_EXPRESSION "\n${stop}\ncpu thread term" FAIL_REGULAR_EXPRESSION "hb: exit;not implemented;jit-lockstep: diverged;jit : [0-9]+ x ")
					#qemu cortex-a9 : the lockstep init ~200 s
					if(CMAKE_CROSSCOMPILING_EMULATOR)
						set_tests_properties(hb_${t}_${v} PROPERTIES TIMEOUT 900)
					endif()
				endforeach()
			endif()
		endif()
	endforeach()
	#rendered through gx (sw backend) , frame crcs at given fields (tens of seconds native , minutes under qemu or a sanitizer) .
	#the threaded run must give the same fields at the same numbers (the cpu syncs w/ the gx thread at every point it can
	#observe it) , webgpu builds run both again on the webgpu backend (_webgpu) and the compare backend (_cmp , efbs compared
	#after every draw/op/sync)
	#240p : field 120 is the "presents" fade , the menu is up and still from field 139
	#swiss : loader stub (gc check : the pi bus error on 0x10000000) , rfi to real mode , dsp reset , the lzma unpack
	#(~300M cycles) , then dsp/si/vi init , the ui draw thread (its title bar reads the cpu temperature through the tau) ,
	#device probes (dvd reset) ; the device selection screen is up from field 125 (both fields of a frame , the clock ticks at
	#185) . --rtc 0 : swiss shows its build time for a clock that is behind it , the same on every host
	#(the native timeout has room for loaded machines , the runs are ~15-40 s on one)
	set(t_tmo 180)
	set(w_tmo 600)
	set(hb_slow OFF)
	if(CMAKE_CROSSCOMPILING_EMULATOR OR CMAKE_CXX_FLAGS MATCHES "sanitize")
		set(t_tmo 600)
		set(w_tmo 3600)
		set(hb_slow ON)
	endif()
	#name : dol , fields , extra args (| separated) , pass regex , modes (inline|threaded) , webgpu compare mode ,
	#modes w/ the webgpu runs
	set(NGC_HBF_240p_menu 240p/240pSuite-1.10b.dol 141 ""
		"vi: field 120 crc 0xB1AC8DD3\n(.*\n)*vi: field 139 crc 0xBEDA1B93\n(.*\n)*vi: field 140 crc 0xBEDA1B93\n"
		"inline|threaded" every "inline|threaded")
	set(NGC_HBF_swiss swiss/swiss_r2174.dol 128 "--rtc|0"
		"vi: field 125 crc 0x08F68A83\n(.*\n)*vi: field 126 crc 0xCAD44015\n(.*\n)*vi: field 127 crc 0x08F68A83\n"
		"inline|threaded" every "inline|threaded")
	set(hbf 240p_menu swiss)
	#3d demos (grrlib/opengx , see hw-tests/homebrew) : two fields of the 3d scene , the first ~30 fields in (everything is
	#up by field 12) ; unlimited3d's 2d intro fades for ~380 fields , its cube trail is checked at 399/400 (no threaded run ,
	#25-60 s native depending on the host load , above the ~30 s the others keep to) . the heavy ones compare at syncs only
	#(copies , draw done) , every draw is ~10x slower there . webgpu runs inline only (the threaded sw run already shows
	#the threaded consumer gives the same fields) . under qemu or a sanitizer (~20x slower) the demos run inline only and
	#unlimited3d not at all
	set(hb3d
		"3D_CubedTileDemo grrlib/3D_CubedTileDemo/3D_CubedTileDemo.dol 31 29 0xF09281A8 30 0xF4D04A90 inline|threaded sync"
		"3D_Light1 grrlib/3D_Light1/3D_Light1.dol 31 29 0x3DF4B910 30 0xCC12E561 inline|threaded every"
		"3D_Light2 grrlib/3D_Light2/3D_Light2.dol 31 29 0x0B97CCD7 30 0x9F938FF4 inline|threaded every"
		"3D_Light3 grrlib/3D_Light3/3D_Light3.dol 31 29 0xB864D9C1 30 0xD1A680CA inline|threaded every"
		"3D_Light4 grrlib/3D_Light4/3D_Light4.dol 31 29 0xBDA1873B 30 0x04B1F74B inline|threaded every"
		"3D_sample1 grrlib/3D_sample1/3D_sample1.dol 31 29 0x1CECB7CD 30 0x8226E57A inline|threaded every"
		"3D_sample2 grrlib/3D_sample2/3D_sample2.dol 31 29 0x8DA69798 30 0x39EF91E2 inline|threaded every"
		"3D_sample3 grrlib/3D_sample3/3D_sample3.dol 31 29 0x6A305C41 30 0xF2819981 inline|threaded sync"
		"3D_sample4 grrlib/3D_sample4/3D_sample4.dol 31 29 0x897D183B 30 0x1F845109 inline|threaded every"
		"3D_sample5 grrlib/3D_sample5/3D_sample5.dol 31 29 0xFFA1EB0F 30 0x84663823 inline|threaded every"
		"unlimited3d grrlib/unlimited3d/unlimited3d.dol 401 399 0x8F5B6A7A 400 0x64569D41 inline sync"
		"cube_tex opengx/cube_tex/cube_tex.dol 31 29 0xD08AD573 30 0x12CCB04D inline|threaded every"
		"fbo opengx/fbo/fbo.dol 31 29 0x3886AE59 30 0x17B6A813 inline|threaded every"
		"gl2gears opengx/gl2gears/gl2gears.dol 31 29 0xCF3C9B38 30 0x600404B0 inline|threaded every"
	)
	foreach(e ${hb3d})
		string(REPLACE " " ";" e "${e}")
		list(GET e 0 t)
		list(GET e 1 dol)
		list(GET e 2 nf)
		list(GET e 3 f1)
		list(GET e 4 c1)
		list(GET e 5 f2)
		list(GET e 6 c2)
		list(GET e 7 md)
		list(GET e 8 cm)
		if(hb_slow)
			if(nf GREATER 200)
				continue()
			endif()
			set(md inline)
		endif()
		set(NGC_HBF_${t} ${dol} ${nf} "--rtc|0" "vi: field ${f1} crc ${c1}\n(.*\n)*vi: field ${f2} crc ${c2}\n" "${md}" ${cm} inline)
		list(APPEND hbf ${t})
	endforeach()
	#pad input : 3D_Light1 w/ A+B held from field 20 (both point lights ; grrlib's lights have the spot off and their
	#dir words unset , stack garbage up to ~1e35 , see light() in gx/xf/xf.cpp) , 3D_Light3 w/ A held (shininess 90)
	set(md "inline|threaded")
	if(hb_slow)
		set(md inline)
	endif()
	set(NGC_HBF_3D_Light1_ab grrlib/3D_Light1/3D_Light1.dol 102 "--rtc|0|--input|inline:20 a+b"
		"vi: field 40 crc 0x54ACF99C\n(.*\n)*vi: field 100 crc 0x6A9AFE2B\n" "${md}" every inline)
	set(NGC_HBF_3D_Light3_a grrlib/3D_Light3/3D_Light3.dol 102 "--rtc|0|--input|inline:20 a"
		"vi: field 100 crc 0x21F099A0\n(.*\n)*vi: field 101 crc 0x52B16269\n" "${md}" every inline)
	list(APPEND hbf 3D_Light1_ab 3D_Light3_a)
	#fast paths vs generic (_swcmp) : 2d (240p : copies , flat quads) and the 3d demos (opengx's clear quad , lighting ,
	#textures , efb copies to textures)
	set(hb_swcmp 240p_menu gl2gears cube_tex fbo 3D_CubedTileDemo 3D_Light1 3D_sample3 3D_sample5)
	#the gx profiler (--gx-profile , gx/prof/prf.h) changes no field , and records frames (_prof)
	set(hb_prof 240p_menu cube_tex fbo 3D_sample3)
	foreach(t ${hbf})
		list(GET NGC_HBF_${t} 0 dol)
		list(GET NGC_HBF_${t} 1 nf)
		list(GET NGC_HBF_${t} 2 xa)
		list(GET NGC_HBF_${t} 3 pass)
		list(GET NGC_HBF_${t} 4 md)
		list(GET NGC_HBF_${t} 5 cm)
		list(GET NGC_HBF_${t} 6 wmd)
		string(REPLACE "|" ";" xa "${xa}")
		string(REPLACE "|" ";" md "${md}")
		string(REPLACE "|" ";" wmd "${wmd}")
		if(NOT EXISTS ${NGC_HB}/${dol})
			continue()
		endif()
		#2 sw raster threads (not the host's default : ctest -j runs many of these at once , the _swthr tests pick their own)
		foreach(m ${md})
			set(n hb_${t})
			set(a --gx-inline --gx-sw-threads 2)
			if(m STREQUAL threaded)
				set(n hb_${t}_threaded)
				set(a --gx-sw-threads 2)
			endif()
			add_test(NAME ${n} COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> ${a} ${xa}
				--halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf} ${NGC_HB}/${dol})
			set_tests_properties(${n} PROPERTIES LABELS full TIMEOUT ${t_tmo}
				PASS_REGULAR_EXPRESSION "${pass}" FAIL_REGULAR_EXPRESSION "not implemented")
			#the same fields on --cpu irint (the dynarec's ir interpreter , fp/ps through interp nodes) , inline , native
			#only
			if(m STREQUAL inline AND NOT hb_slow)
				add_test(NAME ${n}_irint COMMAND $<TARGET_FILE:nullGC_headless> --cpu irint ${a} ${xa}
					--halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf} ${NGC_HB}/${dol})
				set_tests_properties(${n}_irint PROPERTIES LABELS "full;jit" TIMEOUT ${t_tmo}
					PASS_REGULAR_EXPRESSION "${pass}" FAIL_REGULAR_EXPRESSION "not implemented")
			endif()
			#and on --cpu jit (NGC_JIT_RT hosts , inline : native , or under the emulator w/ the hb_slow list) and under
			#--jit-lockstep (every block against the interpreter , ~3-5x the jit run) , but swiss (the lzma unpack , ~40
			#minutes)
			if(m STREQUAL inline AND NGC_JIT_RT AND (NOT hb_slow OR CMAKE_CROSSCOMPILING_EMULATOR))
				set(l_tmo 600)
				if(hb_slow)
					set(l_tmo 3600)
				endif()
				add_test(NAME ${n}_jit COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> --cpu jit ${a} ${xa}
					--halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf} ${NGC_HB}/${dol})
				set_tests_properties(${n}_jit PROPERTIES LABELS "full;jit;${NGC_JIT_LABEL}" TIMEOUT ${t_tmo}
					PASS_REGULAR_EXPRESSION "${pass}" FAIL_REGULAR_EXPRESSION "not implemented;jit : [0-9]+ x ")
				if(NOT t STREQUAL swiss)
					add_test(NAME ${n}_lockstep COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:nullGC_headless> --jit-lockstep ${a} ${xa}
						--halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf} ${NGC_HB}/${dol})
					set_tests_properties(${n}_lockstep PROPERTIES LABELS "full;jit;${NGC_JIT_LABEL}" TIMEOUT ${l_tmo}
						PASS_REGULAR_EXPRESSION "${pass}" FAIL_REGULAR_EXPRESSION "not implemented;jit-lockstep: diverged;jit : [0-9]+ x ")
					#qemu cortex-a9 : 2-18 min (Light1_ab , 240p_menu , CubedTileDemo the longest)
					if(hb_slow)
						set_tests_properties(${n}_lockstep PROPERTIES LABELS "full;long;jit;${NGC_JIT_LABEL}")
					endif()
				endif()
			endif()
			#the sw renderer's fast paths against --gx-sw-generic (gx/sw/sw_raster.cpp) : every field's crc the same , inline ,
			#native only
			if(m STREQUAL inline AND NOT hb_slow AND t IN_LIST hb_swcmp)
				add_test(NAME ${n}_swcmp COMMAND sh -c "d=$1; shift; a=$(\"$@\" \"$d\" | grep 'vi: field'); b=$(\"$@\" --gx-sw-generic \"$d\" | grep 'vi: field'); if [ -n \"$a\" ] && [ \"$a\" = \"$b\" ]; then echo \"swcmp: $(echo \"$a\" | wc -l) fields the same\"; else echo 'swcmp: differ'; fi" sh
					${NGC_HB}/${dol} $<TARGET_FILE:nullGC_headless> ${a} ${xa} --halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf})
				set_tests_properties(${n}_swcmp PROPERTIES LABELS full TIMEOUT ${t_tmo}
					PASS_REGULAR_EXPRESSION "swcmp: [0-9]+ fields the same" FAIL_REGULAR_EXPRESSION "swcmp: differ")
			endif()
			#the deferred tile parallel rasterization (gx/sw/sw_par.cpp , --gx-sw-threads) against the serial path : every
			#field's crc the same , 1 thread vs 4 , inline and threaded , native only
			if(NOT hb_slow AND t IN_LIST hb_swcmp)
				add_test(NAME ${n}_swthr COMMAND sh -c "d=$1; shift; a=$(\"$@\" --gx-sw-threads 1 \"$d\" | grep 'vi: field'); b=$(\"$@\" --gx-sw-threads 4 \"$d\" | grep 'vi: field'); if [ -n \"$a\" ] && [ \"$a\" = \"$b\" ]; then echo \"swthr: $(echo \"$a\" | wc -l) fields the same\"; else echo 'swthr: differ'; fi" sh
					${NGC_HB}/${dol} $<TARGET_FILE:nullGC_headless> ${a} ${xa} --halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf})
				set_tests_properties(${n}_swthr PROPERTIES LABELS full TIMEOUT ${t_tmo}
					PASS_REGULAR_EXPRESSION "swthr: [0-9]+ fields the same" FAIL_REGULAR_EXPRESSION "swthr: differ")
			endif()
			if(m STREQUAL inline AND NOT hb_slow AND t IN_LIST hb_prof)
				set(pf ${CMAKE_CURRENT_BINARY_DIR}/${n}_prof.txt)
				#fbo : 90 fields , the hooks go on (field 15 , 30 before the window) and off (70) inside the run
				set(pw "--gx-profile-from 10")
				set(pn ${nf})
				if(t STREQUAL fbo)
					set(pw "--gx-profile-from 45 --gx-profile-to 70")
					set(pn 90)
				endif()
				add_test(NAME ${n}_prof COMMAND sh -c "p=$1; d=$2; shift 2; a=$(\"$@\" \"$d\" | grep 'vi: field'); b=$(\"$@\" --gx-profile \"$p\" ${pw} \"$d\" | grep 'vi: field'); if [ -n \"$a\" ] && [ \"$a\" = \"$b\" ] && grep -Eq ' [1-9][0-9]* frames recorded' \"$p\"; then echo \"prof: $(echo \"$a\" | wc -l) fields the same\"; else echo 'prof: differ'; fi" sh
					${pf} ${NGC_HB}/${dol} $<TARGET_FILE:nullGC_headless> ${a} ${xa} --halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${pn})
				set_tests_properties(${n}_prof PROPERTIES LABELS full TIMEOUT ${t_tmo}
					PASS_REGULAR_EXPRESSION "prof: [0-9]+ fields the same" FAIL_REGULAR_EXPRESSION "prof: differ")
			endif()
			if(NGC_GX_WEBGPU AND m IN_LIST wmd)
				foreach(wb webgpu cmp)
					set(wa webgpu)
					if(wb STREQUAL cmp)
						set(wa sw+webgpu --gx-compare ${cm})
					endif()
					add_test(NAME ${n}_${wb} COMMAND $<TARGET_FILE:nullGC_headless> ${a} ${xa} --gx-backend ${wa}
						--halt-on-invalid --xf-exact --fp exact --frame-crc --frames ${nf} ${NGC_HB}/${dol})
					set_tests_properties(${n}_${wb} PROPERTIES LABELS webgpu TIMEOUT ${w_tmo}
						PASS_REGULAR_EXPRESSION "${pass}"
						FAIL_REGULAR_EXPRESSION "not implemented;gx-compare: first mismatch;gx: webgpu: error;gx: webgpu: device lost" SKIP_REGULAR_EXPRESSION "gx: webgpu: no adapter")
				endforeach()
			endif()
		endforeach()
	endforeach()
	#gx thread handoffs (gl2gears syncs ~500 times a field) : condvars only (--gx-spin 0) , both threads on one cpu
	#w/ the spin forced on (the spinner yields to the other side) , and the jit producing , the same fields as inline
	find_program(NGC_TASKSET taskset)
	if(EXISTS ${NGC_HB}/opengx/gl2gears/gl2gears.dol AND NOT hb_slow)
		list(GET NGC_HBF_gl2gears 3 pass)
		set(g ${NGC_HB}/opengx/gl2gears/gl2gears.dol)
		set(hbx nospin)
		set(hbx_nospin $<TARGET_FILE:nullGC_headless> --gx-spin 0)
		if(NGC_TASKSET)
			#the first cpu of the own affinity mask
			list(APPEND hbx 1cpu)
			set(hbx_1cpu sh -c "c=$(${NGC_TASKSET} -pc $$ | sed -e 's/.*: //' -e 's/[,-].*//') && exec ${NGC_TASKSET} -c $c \"$@\"" sh
				$<TARGET_FILE:nullGC_headless> --gx-spin 50)
		endif()
		if(NGC_JIT_RT)
			list(APPEND hbx jit)
			set(hbx_jit $<TARGET_FILE:nullGC_headless> --cpu jit)
		endif()
		foreach(v ${hbx})
			add_test(NAME hb_gl2gears_threaded_${v} COMMAND ${hbx_${v}} --rtc 0 --halt-on-invalid --xf-exact --fp exact --frame-crc --frames 31 ${g})
			set_tests_properties(hb_gl2gears_threaded_${v} PROPERTIES LABELS full TIMEOUT ${t_tmo}
				PASS_REGULAR_EXPRESSION "${pass}" FAIL_REGULAR_EXPRESSION "not implemented")
		endforeach()
	endif()
	#--fpga-irq async : the sw renderer behind fences that retire late (tests/fence/) , the strict run's pictures ; one w/o
	#interrupts is the old way : name , dol , fields , cpu , a drawing's us , label
	if(TARGET nullGC_fencesim AND Python3_Interpreter_FOUND AND NGC_JIT_RT)
		foreach(c "cube_tex|opengx/cube_tex/cube_tex|60|jit|2000|unit" "cube_tex_interp|opengx/cube_tex/cube_tex|60|interp|2000|full"
				"cube_tex_irint|opengx/cube_tex/cube_tex|60|irint|100|full" "fbo|opengx/fbo/fbo|60|jit|3000|full"
				"3D_Light1|grrlib/3D_Light1/3D_Light1|100|jit|20000|full" "3D_sample3|grrlib/3D_sample3/3D_sample3|100|jit|500|full"
				"gl2gears|opengx/gl2gears/gl2gears|60|jit|50|full" "240p_menu|240p/240pSuite-1.10b|141|jit|2000|full")
			string(REPLACE "|" ";" c "${c}")
			list(GET c 0 n)
			list(GET c 1 dol)
			list(GET c 2 nf)
			list(GET c 3 cpu)
			list(GET c 4 us)
			list(GET c 5 lb)
			if(EXISTS ${NGC_HB}/${dol}.dol)
				add_test(NAME gx_async_${n} COMMAND ${CMAKE_SOURCE_DIR}/tests/fence/async_cmp.sh ${Python3_EXECUTABLE} $<TARGET_FILE:nullGC_headless>
					$<TARGET_FILE:nullGC_fencesim> ${nf} ${NGC_HB}/${dol}.dol ${CMAKE_CURRENT_BINARY_DIR}/gx_async_${n} --cpu ${cpu})
				set_tests_properties(gx_async_${n} PROPERTIES LABELS "${lb}" TIMEOUT 600 ENVIRONMENT "NGC_FENCE_US=${us}"
					PASS_REGULAR_EXPRESSION "crc_seq: ok" FAIL_REGULAR_EXPRESSION "async_cmp: differ;crc_seq: differ")
			endif()
		endforeach()
	endif()
endif()
add_subdirectory(mister)
