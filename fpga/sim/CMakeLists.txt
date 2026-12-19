#verilator bench (docs/fpga/SIM.md) : crl_sim drives the first dut (rtl/ : command fifo , tile buffer clear / fill /
#store , pe) w/ golden vectors through the c model , and w/ random ops vs the model's pe . built only when verilator is
#found (native builds) , ctest labels fpga ; sim
#verilator's config caches VERILATOR_ROOT , which reconfigures warn about w/o this
if(POLICY CMP0144)
	cmake_policy(SET CMP0144 NEW)
endif()
find_package(verilator HINTS $ENV{VERILATOR_ROOT} QUIET)
if(NOT verilator_FOUND)
	message(STATUS "fpga/sim : verilator not found , the bench is not built")
	return()
endif()
message(STATUS "fpga/sim : verilator ${verilator_VERSION}")

#the rtl lives in fpga/rtl/<unit>/ (docs/fpga/RTL.md 7) . crl_bench(name TOP top RTL unit/file.sv ... SRCS bench.cpp ...
#[LINT test] [VARGS verilator args]) : a verilated bench linked w/ the c model (fpga/model) and tb.h , plus its rtl lint
#ctest (<name>_lint unless LINT , labels unit;fpga;sim) , which fails on any warning . the verilator flags are
#polly2-rtl's : UNUSEDSIGNAL and UNUSEDPARAM off , since bp words carry bits a unit doesn't use
set(CRL_RTL ${CMAKE_SOURCE_DIR}/fpga/rtl)
set(CRL_VFLAGS -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM)
function(crl_bench name)
	cmake_parse_arguments(B "" "TOP;LINT" "RTL;SRCS;VARGS" ${ARGN})
	set(rtl)
	foreach(f ${B_RTL})
		list(APPEND rtl ${CRL_RTL}/${f})
	endforeach()
	add_executable(${name} ${B_SRCS})
	target_link_libraries(${name} PRIVATE fpga_model)
	target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/fpga/model ${CMAKE_SOURCE_DIR}/fpga/sim)
	#verilator's headers as system headers : their warnings aren't ours (5.032's trip -Wsign-compare)
	target_include_directories(${name} SYSTEM PRIVATE ${VERILATOR_ROOT}/include ${VERILATOR_ROOT}/include/vltstd)
	verilate(${name} SOURCES ${rtl} TOP_MODULE ${B_TOP} PREFIX V${B_TOP}
		VERILATOR_ARGS ${CRL_VFLAGS} --x-assign fast --x-initial fast ${B_VARGS})
	#verilator's runtime and the verilated c++ are not ours : no warnings for them (ours keep -Wall / -Werror)
	get_target_property(srcs ${name} SOURCES)
	foreach(f ${srcs})
		if(NOT f IN_LIST B_SRCS)
			set_source_files_properties(${f} TARGET_DIRECTORY ${name} PROPERTIES COMPILE_OPTIONS -w)
		endif()
	endforeach()
	if(NOT B_LINT)
		set(B_LINT ${name}_lint)
	endif()
	add_test(NAME ${B_LINT} COMMAND ${VERILATOR_BIN} --lint-only ${CRL_VFLAGS} ${B_VARGS} --top-module ${B_TOP} ${rtl}
		WORKING_DIRECTORY ${CRL_RTL})
	set_tests_properties(${B_LINT} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120)
endfunction()

crl_bench(crl_sim TOP crl_tpe LINT sim_lint RTL common/crl_fifo.sv pe/crl_pe.sv pe/crl_tpe.sv
	SRCS sim.h sim_main.cpp sim_dut.cpp sim_fuzz.cpp)

#random ops vs the model's pe
add_test(NAME sim_fuzz COMMAND crl_sim --fuzz 3000)
set_tests_properties(sim_fuzz PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "crl_sim fuzz: .* : 0 failures")

#the golden unit test's vectors (tests/gx_golden_test.cpp) through the model + dut
add_test(NAME sim_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/sim_unit.ngv $<TARGET_FILE:crl_sim>)
set_tests_properties(sim_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "crl_sim: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "crl_sim: [^\n]* : [1-9][0-9]* mismatches")

#vectors made at test time (never committed) : record 2 frames of a program , run them through the model + dut .
#name : dol , fields , golden frames (skip:count , in xfb copies)
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
set(sim_progs
	"cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2"
	"fbo|opengx/fbo/fbo.dol|31|20:2"
	"3D_Light1|grrlib/3D_Light1/3D_Light1.dol|31|20:2"
	"240p_menu|240p/240pSuite-1.10b.dol|141|60:2"
)
foreach(e ${sim_progs})
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(EXISTS ${NGC_HB}/${dol})
		add_test(NAME sim_${t} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 --gx-golden \"$3\" --gx-golden-frames $4 \"$5\" > /dev/null && \"$6\" \"$3\"" sh
			$<TARGET_FILE:nullGC_headless> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/sim_${t}.ngv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:crl_sim>)
		set_tests_properties(sim_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600
			PASS_REGULAR_EXPRESSION "crl_sim: .* : 0 mismatches" FAIL_REGULAR_EXPRESSION "crl_sim: [^\n]* : [1-9][0-9]* mismatches")
	endif()
endforeach()

#the module benches : every fpga/sim/<unit>/CMakeLists.txt , so module branches add theirs w/o touching a shared list
file(GLOB crl_units LIST_DIRECTORIES true CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*)
foreach(d ${crl_units})
	if(IS_DIRECTORY ${d} AND EXISTS ${d}/CMakeLists.txt)
		add_subdirectory(${d})
	endif()
endforeach()
