# crl_su: triangle setup in the FPGA

A unit that turns a compact prim and its 3 vertices into the words of the setup store (RTL.md 4.1), the bits
`gx_prim_setup` gives. It is in the core since VERSION 2 (COMMANDS.md 2, 5.4.1), in `crl_cp_rec`. Sections 1-6 are the design, 7 the
unit measured alone, 8 the integration and the whole core, 9 what is left.

With prim records (VERSION 1) the ARM does the setup and writes 204 bytes for a triangle with one colour and one texture coordinate (1c1t); the cp
reads them again for every tile the triangle touches. With the unit the ARM transforms, clips, culls and bins (x and y
only), and writes shared vertices and 16 bytes a triangle.

## 1. Split of the work

| Step | Where | Why |
|---|---|---|
| transform, lighting, texgen, clip | ARM, per vertex | as today |
| 1/w, q / w, s n and t n in fixed point, floors of z and colours | ARM, per vertex | done once for a shared vertex, today per triangle and vertex. The unit needs no floats but the alignment of W, no BP_TC_SCALE |
| cull, scissor limit (`gx_su_lost`), bbox, tile lists | ARM, per triangle | the binning needs the box, so it is in the prim: the unit needs no scissor and no divide by 12 |
| area, 1/area, weights, edges, fill rule bits | unit | |
| exponent of the 3 W, K of the 3 coordinates, s W, `GX_PF_TC0` / `TCA` | unit | needs all 3 vertices |
| planes of z, colours, s, t, q | unit | |

The scale by the texture size stays on the ARM: in the unit it is a 25x17 product, a 36 bit barrel shift each way, a leading
one count and 256 bits of state a slot. On the ARM it is part of the float to fixed step of a vertex.

## 2. Formats

### 2.1 Prim, 16 bytes, 16 byte aligned

| Bits | Field |
|---|---|
| 0-9, 10-19 | x0, y0: the scissored bbox, efb pixels, inclusive |
| 20-29, 30-39 | x1, y1 |
| 40-54 | st: the state header's offset, 32 byte units (1 MB) |
| 55-63 | 0 |
| 64-84, 85-105, 106-126 | v0, v1, v2: the vertices, 8 byte units from PRIM_BASE (16 MB) |

One beat. The order of the vertices is the triangle's (v0 is the planes' anchor). A strip is not special: its prims
refer to the same vertices. A tile list reference stays a word offset from PRIM_BASE (now a multiple of 4).

### 2.2 Vertex, pairs of words, 8 byte aligned

| Pair | Low word | High word |
|---|---|---|
| 0 | x, y: su (1/12 px), s16 each | floor(z) << 1 (z 24 bits) |
| 1 | colour 0, 8 bits each, r lowest | iw = rcp(w), f32 |
| 2, with 2 colours | colour 1 | 0 |
| next, one a coordinate | s | t |
| last, with `QO`: (ntex + 1) / 2 pairs | W of an even coordinate, f32 | W of the next one |

- s and t: with B the 38 bit T n of setup.h, g = 14 - K of this vertex alone (0-7): bits 0-26 B >> 5 (g 0, 1) or B >> (4 + g),
  signed, bits 28-30 g. A triangle's K is the least of its vertices', and floors compose, so what is dropped here is never needed.
- iw and W = rcp(w) q as f32, with NaN and exponent 0 written as 0. `QO` (a draw with any q other than 1) gives every
  coordinate its own W; without it all use iw.
- z is shifted so that it takes the same path as a coordinate in the unit.
- Sizes: 1c0t 16 bytes, 1c1t 24, 1c2t 32, 2c8t 88 (120 with QO).

### 2.3 Per draw

ncol, ntex, QO and the scissor offset (2 x 11 bits, even): 29 bits. In the state header's reserved words 6 and 7.

### 2.4 Output

Quads of the setup store: slot, quad number, 4 words, `last` on a prim's last one. Every word equals `gx_prim_setup`'s, with
these left as don't care because no reader looks at them (`crl_tsp_att_start` skips them by the flags): the planes of a coordinate
with `GX_PF_TC0`, the q plane with `GX_PF_TCA`, colours and coordinates the prim does not have, and tk (words 46, 47) when ntex is 0.

## 3. Blocks

    job (prim, draw) -> crl_su_vc -> crl_su_rd -> crl_su_op ----------> plane FIFO -> crl_su_pl -> quads
                          | tags       | pairs       1 product a clock   3 x 27 bits    | 2 clocks a plane
    memory <-> requests --+-> vertex   +-> crl_su_geo ------------------> weights ------+
                              store        area, 1/area, edges            header words -+

- **crl_su_vc**: vertex cache. 16 slots (`VS`), fully associative, given out in ring order; a slot a queued job still needs is
  skipped. A miss reads the vertex's beats. The store is 64 bits wide (2 M10K).
- **crl_su_rd**: reads a job's pairs in order: pair 0 of v0 v1 v2 v0 (positions to `geo`), then triples of pairs, 4 clocks
  each, with the largest exponent and g of the triple beside them.
- **crl_su_op**: one 27x27 product, one vertex's value a clock: z, then colours (4 planes in 4 clocks, no product), then for a coordinate
  s0 s1 s2 t0 t1 t2. Decides TC0 / TCA, and ends a prim with an entry that carries tk and the flags.
- **crl_su_geo**: a fixed pipeline, a prim every 12 clocks: deltas and area; normalize and reciprocal; weights, edges and
  header words.
- **crl_su_pl**: the planes, one every 2 clocks (x, then y).

`crl_su_geo` and `crl_su_op` meet only at `crl_su_pl`, so the latency of 1/area is hidden.

## 4. Schedule and rate

| Prim | plane clocks | op clocks | header clocks | a prim |
|---|---|---|---|---|
| 1c0t | 5 x 2 + 1 | 3 + 3 + 4 + 1 | 12 | 12 |
| 1c1t, divide | 8 x 2 + 1 | 17 | 12 | 17 (measured 18, section 7) |
| 1c1t, w equal | 7 x 2 + 1 | 17 | 12 | 17 |
| 1c2t, divide | 11 x 2 + 1 | 23 | 12 | 23 |
| 2c8t, divide | 33 x 2 + 1 | 66 | 12 | 67 |

A 1c1t record is 13 beats of 16 bytes today, plus 2 for its header. A tile walk after it takes at least 8 clocks a prim.

## 5. The arithmetic

Edge vectors i: 0 = v1 -> v2, 1 = v0 -> v1, 2 = v2 -> v0, with dy the other way around (y0 - y1 for i 1). Then
area = dx1 dy2 - dx2 dy1, the weights are dy2, dy1, dx2, dx1 times 1/area, `dx[k]` and `dy[k]` are +-12 times dy and dx, and both edges through
v0 are e = dx ry + dy rx with r from v0. The third is the area less these. A negative area negates and swaps 1 and 2.

A plane, for each axis a (x then y):

- slope sum n = d1 w[2a] + d2 w[2a + 1], 51 bits (colours: 34 bits, << 16): the values are +-2^24, an edge up to 16893 su (a
  widened line's corners, 255 outside the 14 bits), 1/area under 2^25, >> 15. COMMANDS.md 6.8 and
  mdl_su.cpp had 49, 33 and 50, one bit short when such a triangle has the ends of a value's range at its corners: now 50 (z), 34 and 51,
  and `gx_model --fuzz` has those triangles (section 8.2);
- f = (n << 5) >> ex, 56 bits (a sliver with ex near 0): one barrel shifter for every kind. s = f (z, coordinates) or f >> 16 (colours);
- k += s c, c = the first quad's anchor less v0, as 27 + 27 bits of s and a correction for its top 2;
- the cut to 2^-1 at v0: low 14 bits of s x0, and for colours r = the low 16 bits of f times x0.
- at the end k = q0 2^15 + sum s c - r' - ((-(lo + r')) & 0x3FFF), r' = ceil(r / 2^16).

This is mdl_su.cpp's plane with one path instead of three, at full width: k in 64 bits, not cut to 46 / 47.

| Product | Port | DSP blocks |
|---|---|---|
| area (2 x 16x16) | 18x18 pair | 1 |
| edges (2 x 16x16, 2 clocks) | 18x18 pair | 1 |
| table slope 9x8, residual 15x15 | 18x18 pair | 1 |
| a g 25x15 | 27x27 | 1 |
| weights 16x25, 4 clocks | 27x27 | 1 |
| coordinates and z 27x27 | 27x27 | 1 |
| slopes 27x26, 2 a clock | 27x27 | 2 |
| s c, 2 a clock | 27x27 | 2 |
| 14x14 and 16x16 of the cut | 18x18 pair | 1 |
| **total** | | **11** |

## 6. Expected (written before synthesis; section 7 has the measured numbers)

ALMs by hand count: plane engine 500 (the 55 bit shifter 140, adders 200, output lanes 100), geometry 350, op 250, reader and cache 250:
about 1,300 ALMs, 1,800 registers, 2 M10K, 11 DSP blocks.

## 7. Measured

### 7.1 The bits

Every word a reader looks at, compared with `gx_prim_setup`'s (`fpga/sim/su/su_tb.cpp`); a word never written counts as a failure.

| Run | Prims | Words | Different |
|---|---|---|---|
| random, 4 seeds, waits of 0, 20 and 40 % on jobs, memory and output | 4,000,004 | 251,271,028 | 0 |
| cube_tex, a prim once for each tile it touches | 1,744 | 86,976 | 0 |
| fbo | 4,152 | 181,040 | 0 |
| 3D_Light1 | 20,650 | 1,113,036 | 0 |
| 240p_menu | 800 | 38,400 | 0 |

The random triangles are the model fuzz's (all 27 counts of colours and coordinates, slivers, huge and scissored ones) and, in
15 % of the draws, `mdl_fuzz_ext`'s: both ends of every range at once. The latter were added after two of the first 12,000 prims
showed the slope sum a bit short, in the unit and in its C++ model alike; 263,526 triangles of the model's own fuzz had not.
Planted bugs: 9 that change bits are found (both old widths, the anchor, the cut, W's sign and saturation, a half quad written too
many, a cache not cleared, a register without its enable). 2 change nothing a reader sees and are not.
The programs have only 0c1t, 1c0t and 1c1t prims, so 2 colours and 2 to 8 coordinates rest on the random runs.

### 7.2 Clocks a prim

A strip, a new vertex each, memory after 20 clocks, no waits (`su --rate`):

| 1c0t | 1c1t, w equal | 1c1t, divide | 1c2t, divide | 2c1t, divide | 2c8t, divide | 2c8t, QO |
|---|---|---|---|---|---|---|
| 12 | 17 | 18 | 24 | 26 | 68 | 90 |

The first prim is out after 78 to 189 clocks. The programs: 15.7 to 18.0 on average. A record of 1c1t takes 13 or 14 beats
today and 2 for its header, so the unit is a little slower than the loader where nothing else waits.

### 7.3 Area and clock

Quartus 25.1 Lite, 5CSEBA6U23I7, the unit alone behind a register at each port (`quartus.sh --su`), 10 ns asked:

| Fitter seed | ALM (the unit) | Registers (with the ports') | M10K | DSP blocks | Slack, worst slow model | fmax |
|---|---|---|---|---|---|---|
| 1 | 1,933 | 3,420 | 6 | 13 | 1.455 ns | 117.0 MHz |
| 2 | 1,939 | 3,403 | 6 | 13 | 1.725 ns | 120.8 MHz |
| 3 | 1,929 | 3,440 | 6 | 13 | 1.035 ns | 111.5 MHz |
| 4 | 1,929 | 3,426 | 6 | 13 | 1.421 ns | 116.6 MHz |

Seed 1 again with 3 threads instead of 4 (`fpga/synth/results/quartus_su.txt`): 1,935 ALMs, 121.0 MHz.

**The cache at 16 vertices** (`VS`, 8.3 says why), against 8, the RTL of the core (since the table above some of its RAMs went from M10K to MLABs):

| `VS`, seed | ALM (the unit) | of them the cache | M10K | Slack, worst slow model | fmax |
|---|---|---|---|---|---|
| 8, 1 | 1,957 | 315 | 3 | 1.102 ns | 112.4 MHz |
| 8, 2 | 1,942 | 306 | 3 | 1.313 ns | 115.1 MHz |
| 16, 1 | 2,038 | 384 | 3 | 1.657 ns | 119.9 MHz |
| 16, 2 | 2,022 | 379 | 3 | 2.239 ns | 128.9 MHz |

80 ALMs (0.2 % of the device), nothing else. The slots' last jobs are an MLAB now (`u_lu`): at 16 Quartus put the array into an M10K of its own, and the
worst path began there (0.963 and 1.587 ns). 16 is the default.

By unit (the first table's seed 1, 8 vertices): planes 673, geometry 449, products 411, vertex cache 298, reader 103 ALMs. The guess of section 6 was 1,300:
the LUT RAMs, which take 360, were not counted. Two DSP blocks more than section 5: Quartus
leaves two 18x18 pairs in 4 blocks while there are blocks. The worst paths are the cache's tag compare.

Two variants, one seed each: a cache of 4 vertices 1,894 ALMs, 125.2 MHz; o_rdy always 1 (the stores take a quad every clock)
1,928 ALMs, 128.1 MHz. Neither saves enough to matter; the second is what the cp needs and is free. Not tried: one slope product in
place of two (half the rate, 1 or 2 DSP blocks less, and the ALMs are not in the products).

## 8. In the core

### 8.1 What changed

| Part | |
|---|---|
| format | `src/gc/gx/setup/compact.h`, `.cpp`: prim, vertex, the state header's words 6 and 7, the ARM's side in scalar code |
| encoder | `crl_enc.cpp`: a draw's vertices as they come, each once a draw and segment (a table of 64 by hash), its prims in groups of at most 64 after them. A segment that fills up in a draw starts again with no vertices |
| which format | the SEGMENT command's flag `GV_SEG_COMPACT`. The backend reads the core's VERSION: 1 records, 2 compact, 3 records of up to 8 triangles (COMMANDS.md 5.4.2), anything else refused. The recorder and the tape have no core: `--gx-prims records\|compact\|strips` (default records) |
| core | takes compact prims only: a SEGMENT of records raises error 0x04. `clipper-dumpload` says so and stops at a vector of the other kind |
| cp | `crl_cp_rec`: a prim's beat read ahead, then a setup slot, the state slot, the header's draw words, the checks, the job. Store A and B in halves of 64 bits with an enable each. The vertices come through dq (client 3 had it already) |
| replay, model | `gold_read` sets a compact prim up with the model's unit (`suc_setup`): everything behind it is unchanged |

On NEON hosts the xf writes compact prims itself (9.1, `cbegin`); the scalar encoder above is for the other hosts, `--xf-exact` and the tests.

### 8.2 Tests

- `cp_sim`: compact prims with vertices shared by a draw's prims, unused ones, other vertices at the same place in the next segment, the last
  vertex ending at PRIM_SIZE; stalls, long latencies, small stores, random initial registers as before. Error tests: a prim not on 4 words or past
  PRIM_SIZE, a vertex a word past it (with and without its W pairs), 3 colours, 9 coordinates, the bbox off the tile, records.
- `gx_clipper` (unit): a draw of 130,000 triangles split over segments equals `gx_prim_setup` prim by prim; a shared vertex is there once. `gx_clipper_fake`:
  VERSION 1 and 2 give their format, 0 and 4 are refused, and what a core that says 2 does with a list record is asked (5.4.2).
- The suites that ran records run compact prims on the core, and both on the software replay and the model. The recorder's file with records is unchanged (its checksum test).
- 16 planted bugs in the cp: 14 found (one of them, the W pairs left out of the vertex bound, only after its test was added). The other 2 change
  nothing: a whole quad written to store A where half is meant (the other half still holds its own words), and no check of dq's room (8 vertices and
  a state load never fill it).
- The widths of the slope sums: z 2^24 x 2^10 x 16893 is 2^48.04, colours 2^32.04, coordinates 2^49.04, so 50, 34 and 51 bits with the sign. Any one of them a bit
  less fails `gx_model --fuzz` at once (24,024 to 40,095 failures in 2,000 iterations).

### 8.3 Clocks and DDR3

Core clocks a frame (the mean of 2, `core_sim`, the same frames), records -> compact. The core with records is `821f23d`'s:

| Program | no waits | half the port's beats (`--ddr-bw 0.5`) | latency 20-200, 20 % waits | DDR3 a frame |
|---|---|---|---|---|
| cube_tex | 895,900 -> 891,250 (-0.5 %) | 1,200,986 -> 1,180,474 (-1.7 %) | 1,275,035 -> 1,271,170 (-0.3 %) | 7.1 -> 6.9 MB |
| fbo | 3,175,573 -> 3,158,166 (-0.5 %) | 4,116,241 -> 4,064,514 (-1.3 %) | 4,509,951 -> 4,497,377 (-0.3 %) | 20.4 -> 20.0 MB |
| 3D_Light1 | 713,044 -> 716,797 (+0.5 %) | 989,233 -> 810,952 (-18.0 %) | 1,084,168 -> 1,150,474 (+6.1 %) | 5.5 -> 3.6 MB |
| 240p_menu | 481,528 -> 484,497 (+0.6 %) | 599,434 -> 594,792 (-0.8 %) | 648,048 -> 650,408 (+0.4 %) | 3.3 -> 3.2 MB |

So the core itself is as fast as before; it gains where the port is short of beats and loses where each read takes long: the 8 slots of
the vertex cache hold about 3 prims in flight, which a long read then waits for. 16 slots take most of that back in the
same M10K: 1,095,031 (+1.0 %) at latency 20-200, and at 60-100, where 8 slots lose 2.3 % (777,167 -> 794,841), 776,791. At 30-60 there is no difference. The
port's real latency is not measured (BOARD.md), so the core has 16 now (7.3 has the area; the table above is with 8).

### 8.4 The whole core on the DE10-nano

`fpga/board/de10nano/build.sh`, 100 MHz asked, seed 1 (one seed), Quartus 25.1 Lite (`fpga/synth/results/de10_su.txt`):

| | records (`results/de10.txt`) | with crl_su, as fitted |
|---|---|---|
| ALM | 33,053 (79 %) | 35,528 (85 %) |
| registers | 44,092 | 46,681 |
| M10K | 372 | 376 |
| DSP blocks | 20 | 35 |
| worst setup slack at 100 MHz, all corners | +0.117 ns | **-0.615 ns** |
| worst hold slack | +0.093 ns | +0.107 ns |
| fmax, slowest corner | 101.2 MHz | 94.2 MHz |
| setup slack at the 140 MHz overclock, slowest corner (not signed off) | -2.741 ns | -3.473 ns |

**It misses 100 MHz**, in few paths: total negative slack 5.3 ns at 100 C, 2.7 ns at 0 C. None of them is in `crl_su`.

| Paths | Slack | |
|---|---|---|
| the units' reset (`rst \|\| srst`): Quartus moved a register of it (named after `crl_copy_clr`'s `st`) and shares it, 21 loads across the chip, to tex_addr's context RAMs and copy_xfb's `r_d` | -0.615 | the 20 worst are all from it; outside the cp and the unit, since then each unit has a registered reset of its own in `crl_core`, kept from merging and retiming (RTL.md 6.15); not fitted yet |
| `crl_copy_fetch`'s `u_lr` read address (one of the worst before too) | -0.138 | the same |
| `crl_tex_l1`'s `pq_v` and the PE's `c_v`, through `pipe_idle`, to the cp's executor | -0.115 | the cp: a COPY now waits on `pipe_idle` a clock old |

By unit, the worst slack of a path that ends there: crl_su 0.618 (the vertex cache's tags), its product unit 1.038, planes 1.298, geometry 2.182, reader 2.835; `crl_cp_st` 1.263.

The cp grew from 4,080 to 6,096 ALMs: crl_su 1,945, `crl_cp_rec` without it 678 -> 375, `crl_cp_st` 489 -> 847. The last was a mistake: the draw words' array (`dw[v]`)
went through a port, which makes it one packed word, and its index a multiplier and a shifter (2 DSP blocks too). Fixed after the fit. The cp alone (`quartus.sh --top crl_cp`, seed 1, virtual
pins; with 8.5's change too): 6,857 -> 6,458 ALMs, 15 -> 13 DSP blocks, 0.388 -> 1.266 ns of slack, `crl_cp_st` 860 -> 499. The whole core should then be near 35,130 ALMs (83.8 %) and 33 DSP blocks (**estimate**).

These changes are proven in simulation; **the whole core was not fitted again** with them, and the reset path, the worst, is still there. The fitter's luck is worth some tenths of a ns in this design (RTL.md 9.5),
so the change of -0.7 ns against the records core is not all the unit's.

### 8.5 No coordinate, but texture requests

A draw with 0 texgens and a TEV stage with a texture (or an indirect stage) stopped the core for good: tsp_att sends no coordinate, so tex_addr never
sees a quad's last one and asks for nothing, and the TEV waits for the texels. With compact prims the core cures it by itself: `crl_cp_st` sees in
the state it loads whether it makes requests, and `crl_cp_rec` then has the unit write ntex 1 and TC0 into the flags (`j_tz`). The encoder, the vertices and the
format do not change, and a draw without any request still costs no coordinate. The core of VERSION 1 needs the encoder's fix for its records.
Tests: both cases (a texture stage; only an indirect stage) between textured draws in the unit vector, which the core before this fix never finishes; `cp_sim`'s
random states and `su` check the flags word. 5 planted bugs (never, always, not waited for the load, stages past the count,
no indirect stages) are all found, two of them only after a third of `cp_sim`'s random states was made to have no request. This came after the fit of 8.4.

### 8.6 State and setup slots freed at the last quad

Until here a state slot was free once its last ref's *tile* had retired, else the cp drained the whole pipe; a drain cost 112-137 clocks more than with
records, the unit's latency to the first prim after it. Now it is free once its last *ref* is done (RTL.md 6.12: tsp_att's reads of the setup store and
the prims of the quads the PE takes say how far the pipe is), and nothing waits for an empty pipe. Clocks of 2 frames at `LANES` 2, no wait states:

| | before | after | |
|---|---|---|---|
| cube_tex | 1,820,383 | 1,819,351 | -0.1 % |
| fbo | 6,353,697 | 6,347,505 | -0.1 % |
| 3D_Light1 | 1,465,534 | 1,346,854 | -8.1 % |
| 240p_menu | 1,007,143 | 1,006,369 | -0.1 % |
| gold_unit | 1,987,700 | 1,891,724 | -4.8 % |

The gain grows with the states a tile has past the 4 slots. The cp alone in Quartus (`quartus.sh --top crl_cp`, seed 1): 6,546 -> 6,537 ALMs,
94 M10K both. The test that found the most is `cp_rand_biglong` (up to 98 % of the refs without a pixel): the issue held for `dn`'s sake, while
the batch that kept the pipe from being idle waited for a flush that only a slot's wait asked for.

### 8.7 The setup ahead of the state slots

`crl_cp_rec` took a ref's state slot before its setup, so a wait for one stopped the setup too. Now the setup needs only the header's draw words, which the cp reads itself (RTL.md 6.12), and
goes on up to 64 prims ahead, over the tiles' ends. Clocks of 2 frames, on top of 8.6: 3D_Light1 1,346,854 -> 1,341,436 (-0.4 %); at DDR3 latency 20-200 with 20 % wait states
2,158,264 -> 2,150,782. The cp alone in Quartus: 6,537 -> 6,630 ALMs, 94 -> 96 M10K.

The setup is no longer what a frame waits for: in 3D_Light1 the pipe waits for the cp, for any reason, in 5.8 % of the clocks.

The prims read ahead went from 8 to 256 (an M10K's depth): 5 M10K, no ALMs (the cp alone 6,586), and no clocks: 3D_Light1 1,341,436 -> 1,341,694, at latency
20-200 with 20 % wait states 2,150,782 -> 2,153,620.

## 9. What is left

### 9.1 The ARM's fast path

A32 instructions a triangle, **measured** by running the code under qemu (`-mcpu=cortex-a9`, -O2; every instruction counted): a mesh of 2,000 triangles with
one colour, 1.9 tiles a triangle, 0.94 vertices written a triangle.

| | 1c1t | 1c2t |
|---|---|---|
| records, scalar encoder (`gx_prim_setup`, `prim_put`, lists) | 2,022 | 2,734 |
| compact, scalar encoder | 1,387 | 1,484 |
| compact, no vertex shared | 1,797 | |
| records on NEON, box, edges and planes only (`setup_neon.h`; without the lists and the copy to the arena) | 589 | |

The compact scalar path by part: finding a shared vertex by its bits 308 in `memcmp` alone, 249 in `suc_vtx` (265 a vertex), 174 in the box and the
culling (`suc_box`), 75 to look for a q other than 1, 127 prims and lists, the rest the encoder's loop. On the x86 host the scalar paths take 234 and 105 ns a triangle.

This is the scalar path. It stays for `--xf-exact`, hosts without NEON and as the tests' reference.

**The fast path** (`src/gc/gx/xf/xc*.h`, `--xf-fast` on NEON, the default on 32-bit ARM) goes from the vertex stream to the arena without
triangles in between:

- A window of 64 vertices (4 kept from the last one, 60 new). Positions, clip codes and packed xy, z, rcp(w) of all of them, 4 at a time;
  then the culling, the box and the tiles of 4 triangles at a time; then prims and lists; the colours and coordinates of the vertices that
  are written, last. A vertex no drawn triangle uses costs its position only.
- The work is a list of kernels with their arguments, picked when what they are chosen by changes (`xc_sel.h`): vertex format, counts,
  channel and texgen controls, the kind of a matrix row. Matrix indices, colours, lights and texture sizes are only written into the list there is. There are 229: readers 84 (every
  component format, direct, by index, and by index with a look at each address), positions 8, triangle tests 12, emit 4, scissor limit 4, lines and points 3,
  lights 18, texgens 60, emboss 6, coordinates as they are or zero 4, the most common draws in one kernel 16, others 10. No state goes to
  slower code: near clipping, lines and points have their own (`xc_clip.h`).
- A vertex is shared by its index in strips and fans, and by its bytes in the stream (256 places by hash) over a whole piece of a draw.
- q is 1 when the matrix row says so (0 0 0 1); any other row sets QO. No vertex is looked at for it.
- Kernels made at run time for each type of vertex (`--gx-kernels`, docs/dynarec/VERTEX-KERNELS.md) do a window's vertices in one pass
  instead, where there is one: then the vertices come first, all of the window's, and the prims behind them.
- In a run the prims come first and the vertices they use after them (COMMANDS.md 5.4.1).
- x, y, culling, boxes and lists are those of the scalar path. z, colours, coordinates and rcp(w) can differ by the rounding of f32.

**Measured** on a Raspberry Pi 4 (one core for the CPU, one for GX, `--clipper-io tape:/dev/null`, unlocked, static Release build, 3 runs each in turn), user
instructions / cycles of transform, lighting, encoder and vertex reading for each triangle the game sends. "Scalar" is the compact path before this one:

| | records, NEON | compact, scalar | compact, fast path |
|---|---|---|---|
| Crash Bandicoot, menu (8 triangles a draw, lit) | 1,360 / 918 | 1,937 / 1,465 | 660 / 540 |
| 3D_Light1 (70 a draw, lit) | 626 / 409 | 885 / 568 | 210 / 179 |
| Rayman 3 (182 a draw, 3 of 4 culled) | 1,057 / 645 | 1,297 / 888 | 246 / 216 |
| Burnout 2 (ratios only: the triangle count is another run's) | 300 / 193 | 429 / 267 | 124 / 100 |
| Animal Crossing (2 to 3 a draw) | 1,937 / 1,302 | 2,042 / 1,328 | 819 / 693 |

| speed (GX thread waiting) | records | compact, scalar | compact, fast path |
|---|---|---|---|
| Crash Bandicoot, menu | 120% (13%) | 82% | 174% (19%) |
| 3D_Light1, with its start | 448% (18%) | 348% | 658% (30%) |
| Rayman 3 | 64% (20%) | 49% | 100% (45%) |
| Burnout 2 | 119% (44%) | 104% | 143% (52%) |
| Animal Crossing | 185% (58%) | 184% | 188% (64%) |

Where the GX thread waits for the CPU, less work in it doesn't show in the speed: compare cycles for each triangle. Crash halves its instructions (-51%),
not its cycles (-41%).

Vertices written for each drawn triangle, against the scalar path: Crash 1.390 (1.385), Rayman 1.237 (1.253), 3D_Light1 1.035 (1.033).

**Code size.** The kernels are 114 KB. A draw's kernels with the window's shared code are 21 KB at worst over 22,000 random draws; what a draw touches with the
command processor and the encoder is 14 to 22 KB (median) and 25 KB at worst in four games. The A9 has 32 KB, 4 ways, so it fits only if its lines don't
push each other out: `cmake/gx_hot.ld` puts what every draw runs next to each other, by how often. A model of that cache on the games' recorded
kernel lists misses 11 lines a draw in Crash (62 before), 32 in Burnout (94), 52 in Animal Crossing (146), 84 in Rayman (334). `xf_fast.cpp` is built without
gcc's array prefetch and its scheduling before register allocation: 24 KB less code, fewer spills. **Not measured**: the DE10's A9 itself.

**Tests.** `gx_xc` runs every kernel against the scalar path and fails if one never ran: random states, draws with one or two small changes between them,
vertices that differ in a bit, pieces overwritten once handed over, the encoder with small arenas (segments split by words and by lists).

### 9.2 Order

1. The ARM's fast path: done (9.1), to be timed on the board.
2. The board: the pictures follow the exact setup there, not the NEON path's (z and coordinates' constants, colour slopes), so recorded pictures change
   by such pixels once.
