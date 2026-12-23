# crl_su: triangle setup in the FPGA (prototype)

A unit that turns a compact prim and its 3 vertices into the words of the setup store (RTL.md 4.1), the bits
`gx_prim_setup` gives. It stands alone: nothing of the core instantiates it. Sections 1-6 are the design, 7 what was
measured, 8 the integration plan.

Today the ARM does the setup and writes 204 bytes for a triangle with one colour and one texture coordinate (1c1t); the cp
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

- **crl_su_vc**: vertex cache. 8 slots, fully associative, given out in ring order; a slot a queued job still needs is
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
  widened line's corners, 255 outside the 14 bits), 1/area under 2^25, >> 15. **COMMANDS.md 6.8 and mdl_su.cpp say 49, 33 and 50:
  one bit short** when such a triangle has the ends of a value's range at its corners (not changed here);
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

By unit (seed 1): planes 673, geometry 449, products 411, vertex cache 298, reader 103 ALMs. The guess of section 6 was 1,300:
the LUT RAMs, which take 360, were not counted. Two DSP blocks more than section 5: Quartus
leaves two 18x18 pairs in 4 blocks while there are blocks. The worst paths are the cache's tag compare.

Two variants, one seed each: a cache of 4 vertices 1,894 ALMs, 125.2 MHz; o_rdy always 1 (the stores take a quad every clock)
1,928 ALMs, 128.1 MHz. Neither saves enough to matter; the second is what the cp needs and is free. Not tried: one slope product in
place of two (half the rate, 1 or 2 DSP blocks less, and the ALMs are not in the products).

## 8. Integration plan

### 8.1 Area

| | ALM | of 41,910 |
|---|---|---|
| the core today (board, 100 MHz fit) | 33,053 | 78.9 % |
| crl_su (measured alone) | + 1,930 | |
| the record unpacker and phase 1's size logic go (estimate; all of `crl_cp_rec` is 678, its dispatcher stays) | - 400 | |
| draw words a state slot, dispatch order, checks (estimate) | + 100 | |
| **the core with setup (estimate)** | **34,700** | **82.8 %** |
| 85 % | 35,623 | 900 left |
| 90 % | 37,719 | 3,000 left |

DSP 20 -> 33 of 112, M10K 372 -> 378 of 553. The half quad enables split store B's 64 M10K in two halves of 32: no more blocks expected.
**The clock is the open question**: today's fit has 0.117 ns to spare at 100 MHz, so the unit's own margin of 1 ns or more
says little about the core's; only a fit of the whole core does.

### 8.2 Core

1. State header words 6 and 7: ncol, ntex, QO, ofs_x, ofs_y (2.3). `crl_cp_st` keeps them a slot (4 x 29 bits) when the header
   comes in (`L_HW`).
2. `crl_cp_rec`: phase 1 reads the prim's one beat, not two of the record. The dispatcher today asks for the record, then the
   state slot. It must resolve the slot first and wait for its header words, since the counts come from there; then the job goes to
   `crl_su` with a setup slot. The unpacker goes, `crl_su`'s quads write both stores, `o_last` counts the prim written.
3. Store B gets 2 write enables of 64 bits. Store A too: its quad 5 holds the end of z's plane and the start of colour 0's.
4. `crl_su`'s reads take memory client 3 (the record's), with their own way back: vertices do not pass the shared beat FIFO.
5. `inval` at each SEGMENT: PRIM_BASE and the arena's contents change there.
6. Checks (error 0x04): ncol > 2 and ntex > 8 once a header, a prim or vertex past PRIM_SIZE, the tile outside the bbox. The vertex
   check is new and is not in the prototype.

### 8.3 Model, encoder, renderer

1. COMMANDS.md 5.4 and 5.5, a new version of the `.ngv` recordings, `gold_read`, `gold_replay`, `gx_model`: the record becomes `suc_prim` + vertices
   (`mdl_suc.cpp` has both directions).
2. `crl_enc`: a prim of 4 words, vertices put once: an index a vertex of the draw, in the open segment. **A segment closed in the middle of a draw
   must write the vertices again** that later prims share. `fits` counts both.
3. The xf's direct path (`setup_neon.h`): per vertex the snap, 1/w, W, s n and t n and the floors; per triangle the cull, the box and the bins.
4. The NEON path is not bit exact to `gx_prim_setup` today (z and coordinates' constants, colour slopes). The picture then follows the exact
   path, given the same vertices: recorded pictures of the DE10 change by such pixels once.
5. Both formats side by side cost the unpacker's ALMs: a switch of format, core and program at once, checked by the core's version register.

What the ARM still does for a triangle: 3 vertex indices, the sign of the area (2 products), the scissor limit, min and max of x and y, 4 divides by 12
(a multiply each), the clamp to the scissor, the tile references, 16 bytes written. No 1/area, no planes, no texcoord exponents.

### 8.4 DDR3 traffic

2 frames recorded of each program, a segment a copy, a vertex shared when it is among the last 32 of the draw. KB a frame:

| Program | Prims, refs a frame | ARM writes: records -> compact | bytes a prim | cp reads: records -> compact |
|---|---|---|---|---|
| 3D_Light1 | 7,250, 10,325 | 1,444 -> 290 | 204 -> 41 | 2,501 -> 532 |
| 240p_menu | 66, 400 | 13.1 -> 4.1 | 204 -> 64 | 96.9 -> 12.1 |
| cube_tex | 14, 872 | 2.8 -> 0.8 | 204 -> 61 | 211 -> 40.2 |
| fbo | 11, 2,076 | 1.9 -> 0.7 | 180 -> 64 | 464 -> 51.8 |

Sprites and quads (two prims, 4 vertices) are at 64 bytes, meshes near 41. These are counts of the format, not of a running core.

### 8.5 A prim again in every tile

It is set up again for each tile it touches, as its record is loaded again today. fbo is the extreme here: 11 prims, 2,076 setups a frame, 0.3 ms at
16 clocks. A store of finished setups would need the records' memory back. Not worth it for these programs.

3D_Light1 is the other end: 10,325 setups at 18 clocks are 1.9 ms a frame, against 1.6 ms for its records' 15.5 beats. The setup store's 64 slots hide it when the
tiles have pixels to shade; a scene of small triangles would be held by the setup at 5.5 M setups a second.

### 8.6 Order and risks

1. The format in the model, the encoder and the software replay. The largest part, and testable without the FPGA.
2. `crl_cp_rec` and `crl_cp_st` with the cp's benches, then the core's.
3. A fit of the whole core, before the ARM's fast path is touched: **the point to stop at if 100 MHz is lost**.
4. The ARM's fast path, then the board.

| Risk | |
|---|---|
| the core's clock | 0.117 ns to spare, and 1,650 ALMs more next to the cp; the unit can take registers at its ports (latency only) |
| the ARM's gain | not measured. The bytes fall 3 to 5 times and the planes go; the vertex work, the cull and the bins stay |
| shared vertices | need an index a vertex in the xf's output; without sharing 1c1t is 88 bytes a prim |
| the dispatch order | a state miss now also holds the setup; frequent state changes need a look |
| pictures | not the NEON path's bits (8.3) |
