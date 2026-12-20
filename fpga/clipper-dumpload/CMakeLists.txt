#clipper-dumpload (README.md) : the ARM's side of a golden vector run (clipper.cpp , shared w/ core_sim) on the driver
#(clipper_drv.cpp : the ring , the waits ; clipper_hw.cpp : the board's io , /dev/mem) and the program . the driver is
#compiled into ngc_core (the clipper backend's , top level CMakeLists.txt) , linked from there . the armhf binary : the
#Makefile , or a cross build (cmake/toolchains/armhf-mister.cmake)
add_library(clipper STATIC clipper.cpp dumpload.cpp clipper.h clipper_drv.h clipper_regs.h)
#board/board_vi.h : the VI's yuv -> rgb for the dumps
target_include_directories(clipper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_SOURCE_DIR}/fpga/sim)
target_link_libraries(clipper PUBLIC gold_read ngc_core)
add_executable(clipper-dumpload main.cpp)
target_link_libraries(clipper-dumpload clipper)

#nullGC w/ --gx-backend clipper --clipper-io hw where there is no board (ci , qemu , a pc) : exits 2 w/ a line that says
#why (no /dev/mem , not root , or linux's ram over the window) , never touches memory
string(REPLACE ";" " " cl_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
if(EXISTS ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	add_test(NAME gx_clipper_hw_none COMMAND sh -c "$2 \"$1\" --gx-backend clipper --clipper-io hw --frames 1 \"$3\"; echo \"exit $?\"" sh
		$<TARGET_FILE:nullGC_headless> "${cl_emu}" ${NGC_HB}/opengx/cube_tex/cube_tex.dol)
	set_tests_properties(gx_clipper_hw_none PROPERTIES LABELS "unit;fpga" TIMEOUT 120
		PASS_REGULAR_EXPRESSION "gx: clipper : [^\n]*\n(.*\n)*exit 2" FAIL_REGULAR_EXPRESSION "exit [013-9]")
endif()
