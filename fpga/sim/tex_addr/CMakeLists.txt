#fpga/rtl/tex_addr : fetch plan , indirect chain , lod , pick , wrap and texel lines vs the model (docs/fpga/RTL.md 6.4) .
#the default build (PIPES 2 , 32 credits) , one pipe , the fewest credits a quad needs (TEV_FETCH_MAX)
set(ta_rtl tex_addr/crl_tex_addr_pkg.sv common/crl_sdp.sv common/crl_mlab.sv tex_addr/crl_tex_addr_lvl.sv tex_addr/crl_tex_addr_st.sv
	tex_addr/crl_tex_addr_ind.sv tex_addr/crl_tex_addr_plan.sv tex_addr/crl_tex_addr_px.sv tex_addr/crl_tex_addr.sv)
crl_bench(tex_addr TOP crl_tex_addr RTL ${ta_rtl} SRCS tex_addr_tb.cpp)
crl_bench(tex_addr_p1 TOP crl_tex_addr LINT tex_addr_p1_lint RTL ${ta_rtl} SRCS tex_addr_tb.cpp VARGS -GPIPES=1)
target_compile_definitions(tex_addr_p1 PRIVATE TA_PIPES=1)
crl_bench(tex_addr_cr20 TOP crl_tex_addr LINT tex_addr_cr20_lint RTL ${ta_rtl} SRCS tex_addr_tb.cpp VARGS -GCREDITS=20)
#the limit on the tags in flight : lower than the stages hold
crl_bench(tex_addr_tg6 TOP crl_tex_addr LINT tex_addr_tg6_lint RTL ${ta_rtl} SRCS tex_addr_tb.cpp VARGS -GTAGS=6)
target_compile_definitions(tex_addr_tg6 PRIVATE TA_TAGS=6)
#random initial registers and inputs (the 4 clock reset must clear every valid)
crl_bench(tex_addr_xr TOP crl_tex_addr LINT tex_addr_xr_lint RTL ${ta_rtl} SRCS tex_addr_tb.cpp VARGS --x-initial unique)
foreach(s 1 2 5 102 105)
	add_test(NAME tex_addr_xr_s${s} COMMAND tex_addr_xr --iters 2000 --seed ${s} +verilator+rand+reset+2 +verilator+seed+${s})
	set_tests_properties(tex_addr_xr_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "tex_addr: .* : 0 failures")
endforeach()
foreach(t "tex_addr|--iters 20000 --stall 25" "tex_addr_nostall|--iters 10000 --stall 0 --seed 7"
		"tex_addr_stall|--iters 10000 --stall 60 --seed 3" "tex_addr_p1|--iters 10000 --stall 30 --seed 5"
		"tex_addr_cr20|--iters 10000 --stall 30 --seed 9" "tex_addr_tg6|--iters 10000 --stall 30 --seed 4")
	string(REPLACE "|" ";" t "${t}")
	list(GET t 0 n)
	list(GET t 1 args)
	separate_arguments(args)
	string(REPLACE "_nostall" "" exe ${n})
	string(REPLACE "_stall" "" exe ${exe})
	add_test(NAME ${n} COMMAND ${exe} ${args})
	set_tests_properties(${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "tex_addr: .* : 0 failures")
endforeach()
