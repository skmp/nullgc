#crl_fog (docs/fpga/RTL.md 6.10) : random fog states and quads vs mdl_fog_factor , slots reloaded between quads ,
#random gaps and back pressure ; fog_press : every short pattern of back pressure , no quad lost , no clock
#w/o one at the output ; fog_rate : a quad a clock w/o stalls ; fog_xr : random initial registers and inputs ;
#fog_unit : the golden unit test's vectors (its fog quads w/o a z texture) through the model and the unit
set(fog_rtl fog/crl_fog_rcp.sv fog/crl_fog.sv)
crl_bench(fog_tb TOP crl_fog LINT fog_lint RTL ${fog_rtl} SRCS fog_tb.cpp)
add_test(NAME fog_fuzz COMMAND fog_tb --iters 4000000)
add_test(NAME fog_fuzz_stall COMMAND fog_tb --iters 1000000 --stall 70 --seed 7)
add_test(NAME fog_fuzz_nostall COMMAND fog_tb --iters 1000000 --stall 0 --seed 3)
add_test(NAME fog_rate COMMAND fog_tb --rate)
add_test(NAME fog_press COMMAND fog_tb --press)
set_tests_properties(fog_fuzz fog_fuzz_stall fog_fuzz_nostall fog_rate fog_press PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
                     PASS_REGULAR_EXPRESSION "crl_fog: .* : 0 failures")
add_test(NAME fog_unit COMMAND sh -c "NGC_GOLD_OUT=\"$2\" \"$1\" gx_golden > /dev/null && \"$3\" --ngv \"$2\"" sh
	$<TARGET_FILE:ngc_unit> ${CMAKE_CURRENT_BINARY_DIR}/fog_unit.ngv $<TARGET_FILE:fog_tb>)
set_tests_properties(fog_unit PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "crl_fog: .* : 0 failures")
crl_bench(fog_xr TOP crl_fog LINT fog_xr_lint RTL ${fog_rtl} SRCS fog_tb.cpp VARGS --x-initial unique)
foreach(s 1 2)
	add_test(NAME fog_xr_s${s} COMMAND fog_xr --iters 1000000 --seed ${s} +verilator+rand+reset+2 +verilator+seed+${s})
	set_tests_properties(fog_xr_s${s} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "crl_fog: .* : 0 failures")
endforeach()
