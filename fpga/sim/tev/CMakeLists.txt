#crl_tev (docs/fpga/RTL.md 6.7) : random tev states and quads vs mdl_tev_shade , texels w/ random delays , random
#stalls ; LANES 2 and 4 (the default) . tev_rate* : the issue rate (a quad of n stages in 4 / LANES x n clocks)
set(tev_rtl tev/crl_tev.sv tev/crl_tev_alu.sv tev/crl_tev_lram.sv common/crl_mlab.sv common/crl_sdp.sv)
crl_bench(tev_tb TOP crl_tev RTL ${tev_rtl} SRCS tev_tb.cpp VARGS -GLANES=2)
crl_bench(tev_tb4 TOP crl_tev LINT tev_lint4 RTL ${tev_rtl} SRCS tev_tb.cpp VARGS -GLANES=4)
add_test(NAME tev_fuzz COMMAND tev_tb --iters 40000)
add_test(NAME tev_fuzz4 COMMAND tev_tb4 --iters 40000 --seed 7)
add_test(NAME tev_rate COMMAND tev_tb --rate 2)
add_test(NAME tev_rate4 COMMAND tev_tb4 --rate 4)
set_tests_properties(tev_fuzz tev_fuzz4 tev_rate tev_rate4 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
                     PASS_REGULAR_EXPRESSION "crl_tev: .* : 0 failures")
#random initial registers and inputs
crl_bench(tev_xr TOP crl_tev LINT tev_xr_lint RTL ${tev_rtl} SRCS tev_tb.cpp VARGS --x-initial unique)
add_test(NAME tev_xr COMMAND tev_xr --iters 10000 --seed 2 +verilator+rand+reset+2 +verilator+seed+2)
set_tests_properties(tev_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "crl_tev: .* : 0 failures")
