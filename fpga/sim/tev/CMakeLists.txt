#crl_tev (docs/fpga/RTL.md 6.7) : random tev states and quads vs mdl_tev_shade , texels w/ random delays , random
#stalls ; the default lanes (2) and 4
set(tev_rtl tev/crl_tev.sv tev/crl_tev_alu.sv tev/crl_tev_lram.sv common/crl_sdp.sv)
crl_bench(tev_tb TOP crl_tev RTL ${tev_rtl} SRCS tev_tb.cpp)
crl_bench(tev_tb4 TOP crl_tev LINT tev_lint4 RTL ${tev_rtl} SRCS tev_tb.cpp VARGS -GLANES=4)
add_test(NAME tev_fuzz COMMAND tev_tb --iters 40000)
add_test(NAME tev_fuzz4 COMMAND tev_tb4 --iters 40000 --seed 7)
set_tests_properties(tev_fuzz tev_fuzz4 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "crl_tev: .* : 0 failures")
