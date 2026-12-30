#board (docs/fpga/RTL.md 6.14) : crl_board w/ its core stub , three clocks , the ddr3 model (tb_ddr3.h) on the
#f2sdram port ; the lightweight bridge , the vi (a frame of 1080p each) , audio , irq
set(BOARD_RTL board/crl_board_aud.sv board/crl_board_yuv.sv board/crl_board_lbuf.sv board/crl_board_vi.sv
	board/crl_board_vif.sv board/crl_board_lw.sv board/crl_board_cstub.sv board/crl_board.sv)
#the audio dsp's files (fpga/sim/dsp has the list , its directory comes later)
file(STRINGS ${CMAKE_SOURCE_DIR}/fpga/sim/dsp/CMakeLists.txt dsp_l)
string(REGEX MATCHALL "(common/crl_mlab|dsp/crl_dsp[a-z_]*)\\.sv" DSP_RTL "${dsp_l}")
list(REMOVE_DUPLICATES DSP_RTL)
#crl_de10's switch of clk_hdmi (its sequencer and the ADV7513's setup) next to crl_board in the board's benches
function(board_vsw name)
	foreach(m csw adv)
		set(g)
		if(m STREQUAL csw)
			set(g ${VCSW_ARGS})
		endif()
		verilate(${name} SOURCES ${CRL_RTL}/board/crl_de10_${m}.sv TOP_MODULE crl_de10_${m} PREFIX Vcrl_de10_${m}
			DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/${name}_${m}
			VERILATOR_ARGS ${CRL_VFLAGS} --x-assign fast --x-initial fast ${g})
	endforeach()
	get_target_property(srcs ${name} SOURCES)
	foreach(f ${srcs})
		if(f MATCHES "Vcrl_de10_")
			set_source_files_properties(${f} TARGET_DIRECTORY ${name} PROPERTIES COMPILE_OPTIONS -w)
		endif()
	endforeach()
endfunction()
#(crl_de10's u_vcsw)
set(VCSW_ARGS -GN_RST=32 -GN_OFF=16 -GN_SEL=16 -GN_ON=40 -GW=3)
#(nullGC's lock , --avlock)
set(AV_LOCK ${CMAKE_SOURCE_DIR}/src/gc/gx/clipper/cb_sync.cpp)
crl_bench(board_sim TOP crl_board RTL ${BOARD_RTL} SRCS board_tb.cpp board_vi.h ${AV_LOCK} VARGS -GCORE_STUB=1)
board_vsw(board_sim)
add_test(NAME board_lw COMMAND board_sim --lw --iters 20000 --stall 40)
add_test(NAME board_lw_nostall COMMAND board_sim --lw --iters 5000 --stall 0 --seed 2)
add_test(NAME board_irq COMMAND board_sim --irq)
#the vi : DDR3 latency 200 w/ 30 % waits (no underrun) ; widths 640 / 320 (and one not a multiple of 16 w/ a wider
#stride) , both guest byte orders , line double , a crop (576 lines)
foreach(c "640_f0|640:480:0:0|200:200|30" "640_f1|640:480:1:0|200:200|30" "320_f0_dbl|320:240:0:1|200:200|30"
	"320_f1|320:240:1:0|100:200|30" "f1_dbl|640:240:1:1|20:200|10" "f0_crop|338:576:0:0:1024|40:80|0")
	string(REPLACE "|" ";" c "${c}")
	list(GET c 0 n)
	list(GET c 1 vi)
	list(GET c 2 lat)
	list(GET c 3 wt)
	add_test(NAME board_vi_${n} COMMAND board_sim --vi ${vi} --lat ${lat} --wait ${wt} --seed 3)
endforeach()
add_test(NAME board_aud COMMAND board_sim --aud 2200)
#the stats band (VI_BAND , VI_CTRL bit 2) : above a 480 line xfb (lines 0-59 free) , over a 576 line one (cropped ,
#the band on top) , w/ line double and GUEST_FWD 1
add_test(NAME board_vi_band COMMAND board_sim --vi 640:480:0:0 --band --lat 200:200 --wait 30 --seed 8)
add_test(NAME board_vi_band_crop COMMAND board_sim --vi 338:576:0:0:1024 --band --lat 40:80 --seed 9)
add_test(NAME board_vi_band_dbl COMMAND board_sim --vi 320:240:1:1 --band --lat 100:200 --wait 30 --seed 10)
#the first xfb line under the band odd (the band's buffers flipped) , and shown on line 60 only (its next line's request
#waits for the band's reads)
add_test(NAME board_vi_band_odd COMMAND board_sim --vi 640:486:0:0 --band --lat 40:80 --seed 8)
add_test(NAME board_vi_band_late COMMAND board_sim --vi 640:487:0:0 --band --lat 200:200 --wait 30 --seed 5)
add_test(NAME board_vi_band_odd_dbl COMMAND board_sim --vi 320:262:1:1 --band --lat 100:200 --wait 30 --seed 11)
#alternating fields (VI_XFB bits 0-1) : upper and lower , 4x and 2x (288 lines) , cropped , under the band (never gated ; a
#second frame : in the first the bits come w/ the first request , line 58) , an underrun still seen ; the field and its
#address can't split (VI_XFB written around the frame's first request)
foreach(c "up_dbl|640:240:0:1|1" "low_dbl|640:240:1:1|3" "up|640:288:1:0:2560|1" "low|640:288:0:0|3" "low_crop|338:576:0:0:1024|3"
	"band_up|320:262:1:1|1|--band|--frames|2" "band_low|320:262:0:1|3|--band|--frames|2" "band_low_2x|640:487:0:0|3|--band|--frames|2")
	string(REPLACE "|" ";" c "${c}")
	list(POP_FRONT c n vi sc)
	add_test(NAME board_vi_scan_${n} COMMAND board_sim --vi ${vi} --scan ${sc} ${c} --lat 100:200 --wait 30 --seed 12)
	set_tests_properties(board_vi_scan_${n} PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
		PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
endforeach()
add_test(NAME board_vi_scan_urun COMMAND board_sim --vi 640:240:0:1 --scan 3 --urun --lat 6000:6000 --wait 50)
add_test(NAME board_vi_fields COMMAND board_sim --fields --lat 100:200 --wait 30 --seed 13)
set_tests_properties(board_vi_scan_urun board_vi_fields PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
set_tests_properties(board_vi_band board_vi_band_crop board_vi_band_dbl board_vi_band_odd board_vi_band_late
	board_vi_band_odd_dbl PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
set_tests_properties(board_lw board_lw_nostall board_irq board_vi_640_f0 board_vi_640_f1 board_vi_320_f0_dbl
	board_vi_320_f1 board_vi_f1_dbl board_vi_f0_crop board_aud PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
#random initial registers and inputs
crl_bench(board_xr TOP crl_board LINT board_xr_lint RTL ${BOARD_RTL} SRCS board_tb.cpp board_vi.h ${AV_LOCK}
	VARGS -GCORE_STUB=1 --x-initial unique)
board_vsw(board_xr)
add_test(NAME board_xr COMMAND board_xr --lw --irq --vi 320:240:0:1 --aud 300 --iters 3000 --seed 5 --lat 200:200
	--wait 30 +verilator+rand+reset+2 +verilator+seed+5)
set_tests_properties(board_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
#480p : each form of the picture (1:1 , 448 lines , 240 doubled , 574 and 576 cropped , a width not a multiple of 16) , both
#byte orders , the fields , the band (over the picture , above one , an odd first line , line double) , at DDR3 latency 200
#w/ 30 % waits (no underrun) ; the late lines , the frame's latch and restart as in 1080p
foreach(c "640_f0|640:480:0:0" "640_f1|640:480:1:0" "448|640:448:0:0" "240_dbl|640:240:0:1" "320_dbl|320:240:1:1" "crop|640:574:0:0"
	"crop_w|338:576:1:0:1024" "crop_dbl|640:288:0:1" "odd|640:487:0:0" "odd2|640:447:0:0" "odd3|638:241:1:0" "w2|2:480:0:0"
	"up|640:240:0:1|--scan|1" "low|640:240:1:1|--scan|3" "low_224|640:224:0:1|--scan|3" "low_crop|640:288:0:1|--scan|3"
	"low_1x|640:480:0:0|--scan|3" "band|640:480:0:0|--band" "band_448|640:448:1:0|--band" "band_446|640:446:0:0|--band"
	"band_422|640:422:0:0|--band" "band_420|640:420:0:0|--band" "band_418|640:418:0:0|--band" "band_dbl|640:240:0:1|--band"
	"band_dbl_226|320:226:1:1|--band" "band_dbl_227|640:227:0:1|--band" "band_low|640:226:0:1|--band|--scan|3|--frames|2")
	string(REPLACE "|" ";" c "${c}")
	list(POP_FRONT c n vi)
	add_test(NAME board_480p_${n} COMMAND board_sim --480p --vi ${vi} ${c} --lat 200:200 --wait 30 --seed 21)
	list(APPEND b480 board_480p_${n})
endforeach()
add_test(NAME board_480p_urun COMMAND board_sim --480p --vi 640:480:0:0 --lat 4000:4000 --wait 50 --urun)
add_test(NAME board_480p_hole COMMAND board_sim --480p --vi 640:480:0:0 --lat 200:200 --wait 30 --urun --hole 3000000:12000)
add_test(NAME board_480p_wchg COMMAND board_sim --480p --wchg --lat 200:200 --wait 30 --seed 4)
add_test(NAME board_480p_restart COMMAND board_sim --480p --restart --lat 40:80 --wait 0 --seed 6)
add_test(NAME board_480p_fields COMMAND board_sim --480p --fields --lat 100:200 --wait 30 --seed 13)
#576p : 574 , 480 , 448 and 446 lines whole , a field's 288 and 240 doubled , the fields , the band as in 480p (here over a
#picture's first lines and above it) , more lines than it has cropped ; and the totals off the standard's
foreach(c "576|640:576:0:0" "576_f1|640:576:1:0" "574|640:574:0:0" "480|640:480:1:0" "448|640:448:0:0" "446|640:446:0:0" "odd|640:487:0:0"
	"crop|640:600:0:0" "288_dbl|640:288:0:1" "240_dbl|640:240:0:1" "287_dbl|338:287:1:1:1024" "up|640:288:0:1|--scan|1" "low|640:288:1:1|--scan|3"
	"up_240|640:240:0:1|--scan|1" "low_240|640:240:0:1|--scan|3" "low_1x|640:576:0:0|--scan|3" "band|640:576:0:0|--band" "band_542|640:542:1:0|--band"
	"band_518|640:518:0:0|--band" "band_516|640:516:0:0|--band" "band_514|640:514:0:0|--band" "band_480|640:480:0:0|--band"
	"band_dbl|640:288:0:1|--band" "band_dbl_274|320:274:1:1|--band" "band_dbl_275|640:275:0:1|--band" "band_low|640:274:0:1|--band|--scan|3|--frames|2"
	"t624|640:576:0:0|--trim|0:-1" "tmax|640:576:0:0|--trim|3:3|--band" "tmin|640:576:0:0|--trim|-4:-4|--band")
	string(REPLACE "|" ";" c "${c}")
	list(POP_FRONT c n vi)
	add_test(NAME board_576p_${n} COMMAND board_sim --576p --vi ${vi} ${c} --lat 200:200 --wait 30 --seed 22)
	list(APPEND b480 board_576p_${n})
endforeach()
foreach(c "t526|640:240:0:1|0:1" "tmax|640:480:0:0|3:3" "tmin|640:480:0:0|-4:-4")
	string(REPLACE "|" ";" c "${c}")
	list(POP_FRONT c n vi t)
	add_test(NAME board_480p_${n} COMMAND board_sim --480p --vi ${vi} --trim ${t} --band --lat 200:200 --wait 30 --seed 23)
	list(APPEND b480 board_480p_${n})
endforeach()
add_test(NAME board_576p_urun COMMAND board_sim --576p --vi 640:480:0:0 --lat 4000:4000 --wait 50 --urun)
add_test(NAME board_576p_hole COMMAND board_sim --576p --vi 640:576:0:0 --lat 200:200 --wait 30 --urun --hole 3000000:12000)
add_test(NAME board_576p_wchg COMMAND board_sim --576p --wchg --lat 200:200 --wait 30 --seed 4)
add_test(NAME board_576p_restart COMMAND board_sim --576p --restart --lat 40:80 --wait 0 --seed 6)
add_test(NAME board_576p_fields COMMAND board_sim --576p --fields --lat 100:200 --wait 30 --seed 13)
#the totals changed while a picture is shown ; the sound's frames (AUD_CNT , AUD_VS)
add_test(NAME board_totals COMMAND board_sim --totals 40 --lat 200:200 --wait 30 --seed 1)
add_test(NAME board_totals_s2 COMMAND board_sim --totals 40 --lat 40:300 --wait 10 --seed 2)
add_test(NAME board_lock COMMAND board_sim --lock 60 --lat 40:80 --seed 1)
add_test(NAME board_lock_xr COMMAND board_xr --lock 30 --lat 40:80 --seed 3 +verilator+rand+reset+2 +verilator+seed+9)
list(APPEND b480 board_576p_urun board_576p_hole board_576p_wchg board_576p_restart board_576p_fields board_totals board_totals_s2
	board_lock board_lock_xr)
#15 kHz (--k15) : 480i , 240p (263 and 262 lines) , 576i , 288p (312 , 313 , 314) , both fields' every pin against CEA-861's figures ;
#the two fields in one frame buffer or two , the picture's place , fewer lines and more , the band , composite sync , odd totals
foreach(c "480i|60|640:240:0:0" "480i_two|60|640:240:1:3|--two" "480i_224|60|640:224:0:0" "480i_crop|60|640:243:0:0" "480i_w|60|338:239:1:-31:1024|--two"
	"480i_left|60|638:240:0:-32" "480i_right|60|576:240:0:31" "480i_band|60|640:240:0:0|--band" "480i_csync|60|640:240:0:0|--csync" "240p|60|640:240:0:3|--trim|0:1"
	"240p_262|60|320:240:1:0|--trim|0:-1|--two" "240p_csync|60|640:224:0:3|--trim|0:1|--csync|--band" "480i_tmax|60|640:240:0:0|--trim|3:2" "480i_tmin|60|640:240:0:0|--trim|-4:-4|--csync"
	"576i|50|640:288:0:0" "576i_two|50|640:288:1:0|--two" "576i_240|50|640:240:0:-5" "576i_287|50|640:287:0:0" "576i_band|50|640:288:0:0|--band|--two" "576i_csync|50|640:288:0:0|--csync"
	"288p|50|640:288:0:0|--trim|0:-1" "288p_313|50|640:288:0:0|--trim|0:1|--csync" "288p_314|50|320:240:1:0|--trim|0:3" "576i_tmin|50|640:288:0:0|--trim|-4:-2|--csync")
	string(REPLACE "|" ";" c "${c}")
	list(POP_FRONT c n hz vi)
	add_test(NAME board_15k_${n} COMMAND board_sim --k15 ${hz} --vi ${vi} ${c} --lat 200:200 --wait 30 --seed 31)
	list(APPEND b480 board_15k_${n})
endforeach()
#the fields' two addresses (a slow game's too) ; the totals and the sync changed while it runs ; what a 15 kHz display gets from the
#bitstream's load to its unload
add_test(NAME board_15k_fields COMMAND board_sim --k15fields 80 --lat 100:200 --wait 30 --seed 1)
add_test(NAME board_15k_totals COMMAND board_sim --k15totals 24 --lat 200:200 --wait 30 --seed 1)
add_test(NAME board_15k_avlock COMMAND board_sim --avlock 90 --lat 40:80 --seed 1)
add_test(NAME board_15k_safe COMMAND board_sim --k15safe 14 --lat 40:80 --seed 1)
add_test(NAME board_15k_safe_xr COMMAND board_xr --k15safe 5 --lat 40:80 --seed 3 +verilator+rand+reset+2 +verilator+seed+9)
list(APPEND b480 board_15k_fields board_15k_totals board_15k_avlock board_15k_safe board_15k_safe_xr)
#the output's mode switched while it runs
add_test(NAME board_switch COMMAND board_sim --switch 48 --lat 200:200 --wait 30 --seed 1)
add_test(NAME board_switch_s2 COMMAND board_sim --switch 48 --lat 40:300 --wait 10 --seed 2)
add_test(NAME board_switch_xr COMMAND board_xr --switch 12 --lat 100:200 --wait 30 --seed 3
	+verilator+rand+reset+2 +verilator+seed+9)
set_tests_properties(${b480} board_480p_urun board_480p_hole board_480p_wchg board_480p_restart board_480p_fields board_switch
	board_switch_s2 board_switch_xr PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
#crl_de10 (quartus only) against the stub atoms
add_test(NAME de10_lint COMMAND ${VERILATOR_BIN} --lint-only ${CRL_VFLAGS} -GCORE_STUB=1 --top-module crl_de10
	board/stub/crl_de10_stub.sv board/crl_board_rsync.sv board/crl_de10_term.sv board/crl_de10_adv.sv
	board/crl_de10_csw.sv ${BOARD_RTL} ${DSP_RTL} board/crl_de10_dsp.sv
	board/crl_de10.sv WORKING_DIRECTORY ${CRL_RTL})
set_tests_properties(de10_lint PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 120)
#the underrun : DDR3 latency 40 us , VI_STATUS bit 16 must be set , and cleared by a read
add_test(NAME board_vi_urun COMMAND board_sim --vi 640:480:0:0 --lat 4000:4000 --wait 50 --urun)
set_tests_properties(board_vi_urun PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
#a 120 us hole in the port mid frame : a few lines late (flagged) , the rest of the frame right
add_test(NAME board_vi_hole COMMAND board_sim --vi 640:480:0:0 --lat 200:200 --wait 30 --urun --hole 2400000:12000)
set_tests_properties(board_vi_hole PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
#VI_SIZE's width changed after the raster's frame latch : the fetch and the window agree each frame
add_test(NAME board_vi_wchg COMMAND board_sim --wchg --lat 200:200 --wait 30 --seed 4)
#VI_XFB moved , then the frame's line 0 request dropped (a hole across the frame start) : line 1 restarts the frame
#at the new xfb , line 0 flagged , clean frames after it flag nothing
add_test(NAME board_vi_restart COMMAND board_sim --restart --lat 40:80 --wait 0 --seed 6)
set_tests_properties(board_vi_wchg board_vi_restart PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
#a homebrew frame on the vi : golden vectors recorded at test time (never committed) , their last xfb copy scanned
#out w/ both guest byte orders (the second w/ line double when it is 288 lines or less)
set(NGC_HB ${CMAKE_SOURCE_DIR}/hw-tests/homebrew/bins)
foreach(e "cube_tex|opengx/cube_tex/cube_tex.dol|31|20:2" "240p_menu|240p/240pSuite-1.10b.dol|141|60:2")
	string(REPLACE "|" ";" e "${e}")
	list(GET e 0 t)
	list(GET e 1 dol)
	list(GET e 2 nf)
	list(GET e 3 fr)
	if(EXISTS ${NGC_HB}/${dol})
		add_test(NAME board_xfb_${t} COMMAND sh -c "\"$1\" --gx-inline --rtc 0 --halt-on-invalid --frames $2 --gx-golden \"$3\" --gx-golden-frames $4 \"$5\" > /dev/null && \"$6\" --xfb \"$3\" --lat 200:200 --wait 30" sh
			$<TARGET_FILE:nullGC_headless> ${nf} ${CMAKE_CURRENT_BINARY_DIR}/board_xfb_${t}.ngv ${fr} ${NGC_HB}/${dol} $<TARGET_FILE:board_sim>)
		set_tests_properties(board_xfb_${t} PROPERTIES LABELS "full;fpga;sim" TIMEOUT 600 PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
	endif()
endforeach()
#crl_de10's own parts : the f2sdram terminator under random resets , the ADV7513's I2C setup
crl_bench(term_sim TOP crl_de10_term RTL board/crl_de10_term.sv SRCS term_tb.cpp)
#the dsp's : 64 bits
crl_bench(term64_sim TOP crl_de10_term RTL board/crl_de10_term.sv SRCS term_tb.cpp VARGS -GAW=29 -GDW=64)
target_compile_definitions(term64_sim PRIVATE TERM_64=1)
add_test(NAME de10_term64 COMMAND term64_sim --iters 300000 --stall 30 --seed 3)
set_tests_properties(de10_term64 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "term_sim: .* : 0 failures")
#crl_board w/ the audio dsp's registers : each access crosses once , in order , bursts too
crl_bench(board_dsp_sim TOP crl_board RTL ${BOARD_RTL} SRCS board_tb.cpp board_vi.h ${AV_LOCK} VARGS -GCORE_STUB=1 -GDSP_KHZ=90000 --public-flat-rw)
board_vsw(board_dsp_sim)
target_compile_definitions(board_dsp_sim PRIVATE BOARD_DSP=1)
add_test(NAME board_dsp_lw COMMAND board_dsp_sim --lw --iters 20000 --stall 30)
add_test(NAME board_dsp_lw_nostall COMMAND board_dsp_sim --lw --iters 20000 --stall 0 --seed 5)
#AUD_CNT over its end
add_test(NAME board_dsp_lock COMMAND board_dsp_sim --lock 20 --lat 40:80 --seed 2)
set_tests_properties(board_dsp_lw board_dsp_lw_nostall board_dsp_lock PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 600
	PASS_REGULAR_EXPRESSION "board_sim: .* : 0 failures")
add_test(NAME de10_term COMMAND term_sim --iters 300000 --stall 30)
set_tests_properties(de10_term PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "term_sim: .* : 0 failures")
#long waits: a command still waiting when a short reset ends and nothing else is due
add_test(NAME de10_term_wait COMMAND term_sim --iters 300000 --stall 90 --seed 6)
set_tests_properties(de10_term_wait PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "term_sim: .* : 0 failures")
add_test(NAME de10_term_nostall COMMAND term_sim --iters 100000 --stall 0 --seed 7)
set_tests_properties(de10_term_nostall PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "term_sim: .* : 0 failures")
#the core clock's switch sequencer against a model of the clock control block (clkselect + clkena) and the
#terminator's quiet bit
crl_bench(csw_sim TOP crl_de10_csw RTL board/crl_de10_csw.sv SRCS csw_tb.cpp)
add_test(NAME de10_csw COMMAND csw_sim --iters 300)
add_test(NAME de10_csw_s2 COMMAND csw_sim --iters 300 --seed 2)
set_tests_properties(de10_csw de10_csw_s2 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "csw_sim: .* : 0 failures")
#clk_hdmi's : its two clocks and crl_de10's waits for it
crl_bench(vcsw_sim TOP crl_de10_csw RTL board/crl_de10_csw.sv SRCS csw_tb.cpp VARGS ${VCSW_ARGS})
target_compile_definitions(vcsw_sim PRIVATE CSW_HDMI=1)
add_test(NAME de10_vcsw COMMAND vcsw_sim --iters 60)
add_test(NAME de10_vcsw_s2 COMMAND vcsw_sim --iters 60 --seed 2)
set_tests_properties(de10_vcsw de10_vcsw_s2 PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300
	PASS_REGULAR_EXPRESSION "csw_sim: .* : 0 failures")
#the raster alone : its config's bits a clock apart around the frame's latch
crl_bench(vi_sim TOP crl_board_vi RTL board/crl_board_vi.sv board/crl_board_yuv.sv SRCS vi_tb.cpp)
add_test(NAME board_vi_skew COMMAND vi_sim --iters 80)
set_tests_properties(board_vi_skew PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "vi_sim: .* : 0 failures")
crl_bench(adv_sim TOP crl_de10_adv RTL board/crl_de10_adv.sv SRCS adv_tb.cpp)
add_test(NAME de10_adv COMMAND adv_sim)
set_tests_properties(de10_adv PROPERTIES LABELS "unit;fpga;sim" TIMEOUT 300 PASS_REGULAR_EXPRESSION "adv_sim: .* : 0 failures")
