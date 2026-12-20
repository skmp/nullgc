#clipper-dumpload (README.md) : the ARM's side of a golden vector run (clipper.cpp , shared w/ core_sim) , the board's
#io (clipper_hw.cpp : /dev/mem) and the program . the armhf binary : the Makefile , or a cross build
#(cmake/toolchains/armhf-mister.cmake)
add_library(clipper STATIC clipper.cpp clipper_hw.cpp dumpload.cpp clipper.h clipper_regs.h)
#board/board_vi.h : the VI's yuv -> rgb for the dumps
target_include_directories(clipper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_SOURCE_DIR}/fpga/sim)
target_link_libraries(clipper PUBLIC gold_read)
add_executable(clipper-dumpload main.cpp)
target_link_libraries(clipper-dumpload clipper)
