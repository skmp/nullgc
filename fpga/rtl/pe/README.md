# pe : crl_pe4

The r0 pixel engine of docs/fpga/RTL.md 6.8 at 4 lanes (a quad a clock) and its two ping-pong tile buffers.
crl_pe / crl_tpe stay as the one-pixel reference.

| file | what |
|------|------|
| crl_pe4_pkg.sv | ztest, format decode / encode, blend factor, logic op |
| crl_pe4_buf.sv | the two tile buffers : colour 4 banks x 256 x 24 , z 8 banks x 128 x 24 each , 24 M10K |
| crl_pe4.sv | the pipeline , state slots , tile commands (top) |

## pipeline

6 stages , a quad a clock : F (take , fog products) , A (fog add , the reads) , B (late z , z write , decode ,
factors) , C (products) , S (sum , saturate / logic op , dst alpha) , D (dither , encode , WMASK , colour write).
Colour banks by (x + 2 (y & 1)) & 3 , z banks by (x & 3) + 4 (y & 1) : a quad hits each bank once.

A quad with a pixel that a quad in B .. D writes waits in A , 1 to 4 clocks (registered hazard test) ; there is no
forward (the r8 p2_pp_blend P10 forward was tried : its mux sat on the critical path and the wait covers it). This is
the one deviation from "never stalls" : the golden vectors never wait (0 clocks) , the fuzzers' hot spots do.

## protocol

- after an eot quad is taken the input holds until SWAP ; SWAP is taken once the pipeline is empty and no clear runs ;
  the render buffer starts free after reset.
- BEGIN clears the other buffer (planes tc_cc / tc_zc , 256 clocks , busy) and its dirty bits.
- the z port reads / writes buffer zb : the other buffer at any time , the render buffer while !pez_busy. ZR_LAT 1.
- tb_* : the other buffer , 128 bits a beat , TB_LAT 2 , tb_cw / tb_zw its dirty bits.
- state : 4 slots , written by the BP port (0x40 .. 0x43 , 0xF2 , WMASK by bp_h) , read as a quad is taken ; a slot
  is rewritten only while no quad in flight uses it.
- partial CMASK clears (a channel subset) are the loader's : BEGIN fills whole words.

## numbers (yosys 0.52 , nextpnr-mistral approximate)

alm 5401 (budget 5800) , ff 2982 , m10k 24 , dsp 0 , 8.0 LUT levels , 80.8 MHz ; fpga/synth/results/pe.txt.

## tests (fpga/sim/pe)

- pe_fuzz : quad lockstep vs mdl_pe_px / late z , 4 state slots rewritten in flight , hot pixels , z port and tb
  traffic on both buffers , random input gaps ; 3000 rounds , 1000 at 60 % gaps , 1000 with none.
- pe_sim : sim_main / sim_fuzz over pe_dut.cpp , the tile level against the model ; --fuzz 3000 , the gx_golden unit
  vectors and the full programs (cube_tex , fbo , 3D_Light1 , 240p_menu) : 0 words differ.

Planted bugs (pe_fuzz 400 rounds failures / pe_sim --fuzz 500 failures) : every one caught.

| bug | pe_fuzz | sim fuzz |
|-----|--------:|---------:|
| no wait on S | 51 | 281 |
| no wait on B | 53 | 188 |
| fog rounding without bit 7 | 156 | 17 |
| fog factor 256 as 0 | 76 | 237 |
| dither matrix entry | 90 | 280 |
| late z without the z16 mask | 52 | 215 |
| WMASK ignored | 269 | 486 |
| dst alpha bit 7 | 81 | 183 |
| logic op 6 as or | 54 | 28 |
| late z ignored | 94 | 487 |
| blend saturation off | 53 | 269 |
| factor + v >> 7 missing | 72 | 416 |
| clear one word short | 54 | 116 |
| colour dirty only with WMASK | 1 | 5 |
| load beat rotation | 511 | 383 |
| z lane bank | 89 | 458 |
| state slot of the quad | 145 | 479 |
