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
- **crl_su_geo**: three stages of 12 clocks at most, a prim in each: deltas and area; normalize and reciprocal; weights, edges and
  header words.
- **crl_su_pl**: the planes, one every 2 clocks (x, then y).

`crl_su_geo` and `crl_su_op` meet only at `crl_su_pl`, so the latency of 1/area is hidden.

## 4. Schedule and rate

| Prim | plane clocks | op clocks | header clocks | a prim |
|---|---|---|---|---|
| 1c0t | 5 x 2 + 1 | 3 + 3 + 4 + 1 | 12 | 12 |
| 1c1t, divide | 8 x 2 + 1 | 17 | 12 | 17 |
| 1c1t, w equal | 7 x 2 + 1 | 17 | 12 | 17 |
| 1c2t, divide | 11 x 2 + 1 | 23 | 12 | 23 |
| 2c8t, divide | 33 x 2 + 1 | 66 | 12 | 67 |

A 1c1t record is 13 beats of 16 bytes today, plus 2 for its header. A tile walk after it takes at least 8 clocks a prim.

## 5. The arithmetic

Edge vectors i: 0 = v1 -> v2, 1 = v0 -> v1, 2 = v2 -> v0, with dy the other way around (y0 - y1 for i 1). Then
area = dx1 dy2 - dx2 dy1, the weights are dy2, dy1, dx2, dx1 times 1/area, `dx[k]` and `dy[k]` are +-12 times dy and dx, and both edges through
v0 are e = dx ry + dy rx with r from v0. The third is the area less these. A negative area negates and swaps 1 and 2.

A plane, for each axis a (x then y):

- slope sum n = d1 w[2a] + d2 w[2a + 1], 50 bits (colours: 33 bits, << 16);
- f = (n << 5) >> ex, 55 bits: one barrel shifter for every kind. s = f (z, coordinates) or f >> 16 (colours);
- k += s c, c = the first quad's anchor less v0, as 27 + 27 bits of s and a correction for the sign;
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

## 6. Expected (before synthesis)

ALMs by hand count: plane engine 500 (the 55 bit shifter 140, adders 200, output lanes 100), geometry 350, op 250, reader and cache 250:
about 1,300 ALMs, 1,800 registers, 2 M10K, 11 DSP blocks.
