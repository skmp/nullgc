# pe : crl_pe4

The r0 pixel engine of docs/fpga/RTL.md 6.8 at 4 lanes (a quad a clock) and its two ping-pong tile buffers.
crl_pe / crl_tpe stay as the one-pixel reference.

| file | what |
|------|------|
| crl_pe4_pkg.sv | ztest, format decode / encode, blend factor, logic op |
| crl_pe4_buf.sv | the two tile buffers : colour 4 banks x 256 x 24 , z 8 banks x 128 x 24 each , 24 M10K |
| crl_pe4.sv | the pipeline , state slots , tile commands (top) |

## pipeline

7 stages , a quad a clock : F (take , fog products) , A (fog add , the reads) , B (late z , decode) , X (z write ,
factors) , C (products) , S (sum , saturate / logic op , dst alpha) , D (dither , encode , WMASK , colour write).
The z write is registered in B : the compare drives no bank address / data mux (the old B write was the critical
path : rb1 -> pz_rd mux -> 24 bit compare -> the z bank's write address mux).
Colour banks by (x + 2 (y & 1)) & 3 , z banks by (x & 3) + 4 (y & 1) : a quad hits each bank once.

The 44 factor products (F's 12 , C's 32) are marked for DSP blocks on their nets (RTL.md 1 : a trial) ; yosys' numbers
below have them in ALMs.

A quad with a pixel that a quad in B .. D writes waits in A , 1 to 4 clocks (registered hazard test) : a hot pixel
takes a quad every 5 clocks . There is no forward (the r8 p2_pp_blend P10 forward was tried : its mux sat on the
critical path) . This is the deviation from RTL.md 6.8's "never stalls" . pe_sim prints what a back to back input
(a quad a clock) would wait : sim_unit 0.03 % of the clocks , 3D_Light1 0.84 % , cube_tex / fbo / 240p_menu 0 ,
the op fuzz 35 % ; it binds for stacked blended prims under 4 quads , which are ISP start bound (RTL.md 12).

## protocol

- after an eot quad is taken the input holds until SWAP ; SWAP is taken once the pipeline is empty and no clear runs
  (about 7 clocks a tile) ; the render buffer starts free after reset : BEGIN , load , SWAP .
- BEGIN clears the other buffer (planes tc_cc / tc_zc , 256 clocks , busy) and its dirty bits.
- the z port reads / writes buffer zb , ZR_LAT 1 . the late-z drain : pez_rn counts the PEZ prims retired (the lp
  quad's z written , mod 1024) ; isp_hsr uses the render buffer's z only when its count of PEZ prims emitted equals
  it (the quads in tsp_att and the tev fifo are counted too , which a busy of the pe's stages could not see) .
- the other buffer : the cp orders store reads , BEGIN , the load , then isp_hsr's z port . overlaps (the z port
  during a z clear or a tb z access , tb during a clear , the buffer used in BEGIN's clock , the z port on the
  render buffer w/ a PEZ quad in flight) are $error in simulation ; the muxes give the pe , then the clear , priority .
- tb_* : the other buffer , 128 bits a beat , TB_LAT 2 , tb_cw / tb_zw its dirty bits.
- state : 4 slots , written by the BP port (0x40 .. 0x43 , 0xF2 , WMASK by bp_h) , read as a quad is taken ; a slot
  is rewritten only while no quad in flight uses it.
- partial CMASK clears (a channel subset) are the loader's : BEGIN fills whole words.

## numbers (yosys 0.52 , nextpnr-mistral approximate)

alm 5251 (budget 5800) , ff 3204 , m10k 24 , dsp 0 , 7.5 LUT levels , 85.1 MHz ; fpga/synth/results/pe.txt . The
critical path is now C's 8x8 blend product (c_p2 -> s_p2 , 3.3 ns logic , 8.4 ns routing) . nextpnr-mistral's
timing is approximate (RTL.md 9 : 0.56 .. 0.80 of Quartus) and the M10K's unregistered read (A's read , used in B)
is not timed as Quartus would : 100 MHz in Quartus is not established until a Quartus run .

## tests (fpga/sim/pe)

- pe_fuzz : quad lockstep vs mdl_pe_px / late z , 4 state slots rewritten in flight , hot pixels , z port and tb
  traffic on both buffers , random input gaps ; the quads issued into a fifo of random depth (1 .. 64 , the tev's)
  and applied to the model at issue , the render buffer's z port under the pez_rn drain , half of it on the hot
  blocks ; 3000 rounds , 1000 at 60 % gaps , 1000 with none.
- pe_sim : sim_main / sim_fuzz over pe_dut.cpp , the tile level against the model ; --fuzz 3000 , the gx_golden unit
  vectors and the full programs (cube_tex , fbo , 3D_Light1 , 240p_menu) : 0 words differ . ZISP waits for the
  pez_rn drain .
- the protocol asserts ($error , simulation only) stop a bench on any overlap of the buffer's users .

Planted bugs : fpga/sim/pe/plant.py build_dir (pe_fuzz 400 rounds failures / pe_sim --fuzz 500 failures / the
vectors) ; every one caught . The pez_rn bugs stop on the drain assert ; w/o the asserts pe_fuzz still fails
(early at B 24 , as taken 64 , w/o lp 16) .

| bug | pe_fuzz | sim fuzz | vectors with mismatches |
|-----|--------:|---------:|-------------------------|
| no hazard wait on S | 51 | 280 | - |
| no hazard wait on B | 51 | 188 | - |
| fog rounding without bit 7 | 73 | 17 | unit 62 |
| fog factor 256 as 0 | 78 | 237 | unit 60 |
| dither matrix entry | 56 | 280 | unit 56 |
| late z without the z16 mask | 71 | 215 | - |
| write mask ignored | 312 | 486 | unit 24 |
| dst alpha bit 7 | 54 | 183 | - |
| logic op 6 as or | 65 | 28 | - |
| late z ignored | 151 | 487 | unit 86 |
| blend saturation off | 72 | 269 | - |
| blend factor + v >> 7 missing | 121 | 416 | unit 300 , fbo 382 , 3D_Light1 340 , 240p_menu 74 |
| clear stops one word short | 54 | 116 | unit 259 , 3D_Light1 80 |
| colour dirty only w/ wmask | 2 | 5 | - |
| load beat rotation | 493 | 383 | unit 265 , 240p_menu 82 |
| z lane bank | 71 | 458 | unit 198 |
| state slot of the quad | 230 | 479 | unit 359 , fbo 217 , 3D_Light1 70 , 240p_menu 26 |
| 565 encode drops blue bit 3 (the pkg enc , now D's) | 79 | 257 | - |
| pez retired a clock early (B) | assert | assert | unit , cube_tex assert |
| pez retired as taken (pez_busy's blind spot) | assert | assert | unit , cube_tex assert |
| pez retired w/o lp | assert | 0 | - |
| blend factor 1 as 0 | 86 | 226 | unit 30 |
| the colour word decoded w/ the next quad's format | assert | 0 | - |
| SWAP w/ a quad in F (pe_fuzz keeps the eot quad back till the pe is empty in a quarter of the tiles) | 53 | 0 | - |
| SWAP w/ a quad in D | assert | assert | unit assert |
| SWAP w/ a quad waiting in A | assert | assert | unit assert |
