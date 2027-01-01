#crl_su , the setup unit (docs/fpga/SETUP.md) : on its own (in the core it is inside crl_cp_rec) . vs gx_prim_setup
set(su_rtl common/crl_fifo.sv cp/crl_cp_ram.sv common/crl_mlab.sv su/crl_su_m27.sv su/crl_su_m18.sv su/crl_su_vc.sv su/crl_su_rd.sv
	su/crl_su_op.sv su/crl_su_geo.sv su/crl_su_pl.sv su/crl_su.sv)
crl_bench(su TOP crl_su RTL ${su_rtl} SRCS su_tb.cpp su_vec.cpp su_vec.h)
add_test(NAME su COMMAND su --iters 100000 --stall 30)
add_test(NAME su_full_rate COMMAND su --iters 100000 --stall 0 --seed 2)
add_test(NAME su_slow COMMAND su --iters 20000 --stall 80 --seed 3)
#random initial registers
crl_bench(su_xr TOP crl_su LINT su_xr_lint RTL ${su_rtl} SRCS su_tb.cpp su_vec.cpp su_vec.h VARGS --x-initial unique)
add_test(NAME su_xr COMMAND su_xr --iters 20000 --stall 30 --seed 4 +verilator+rand+reset+2 +verilator+seed+4)
set_tests_properties(su su_full_rate su_slow su_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "su: 0 failures")
#STRIPS : the boxes made by the unit
crl_bench(su_st TOP crl_su LINT su_st_lint RTL ${su_rtl} SRCS su_tb.cpp su_vec.cpp su_vec.h VARGS -GSTRIPS=1 --x-initial unique)
target_compile_definitions(su_st PRIVATE STRIPS=1)
add_test(NAME su_st COMMAND su_st --iters 100000 --stall 30 --seed 5 +verilator+rand+reset+2 +verilator+seed+5)
add_test(NAME su_st_full_rate COMMAND su_st --iters 100000 --stall 0 --seed 6 +verilator+rand+reset+2 +verilator+seed+6)
set_tests_properties(su_st su_st_full_rate PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "su: 0 failures")
add_test(NAME su_rate COMMAND su --rate)
set_tests_properties(su_rate PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 60 PASS_REGULAR_EXPRESSION "su rate: 0 failures")

#programs : their triangles recorded at test time (never committed) , a prim once for each tile it touches
add_executable(su_rec ${CMAKE_SOURCE_DIR}/src/nullGC.cpp su_rec.cpp su_vec.h)
target_link_libraries(su_rec PRIVATE fpga_model)
target_include_directories(su_rec PRIVATE ${CMAKE_SOURCE_DIR}/fpga/model)
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(e "cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2" "fbo|opengx/fbo/fbo.dol|31|20:2" "3D_Light1|grrlib/3D_Light1/3D_Light1.dol|31|20:2" "240p_menu|240p/240pSuite-1.10b.dol|141|60:2")
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(EXISTS ${NGC_HB}/${dol})
		add_test(NAME su_${t} COMMAND sh -c "NGC_SU_OUT=\"$3\" NGC_SU_FRAMES=$4 \"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 \"$5\" > /dev/null && \"$6\" --suv \"$3\" && \"$6\" --stat \"$3\"" sh
			$<TARGET_FILE:su_rec> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/su_${t}.suv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:su>)
		set_tests_properties(su_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "su: 0 failures")
	endif()
endforeach()
