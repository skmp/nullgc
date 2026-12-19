# tsp_att (RTL.md 6.3)

The TSP's front: span -> quads, with z, the fog z and the colours of every quad, and the texture coordinates
with the divide. Bit exact with `mdl_att_start` + `mdl_att_quad` (`fpga/model/mdl_pl.cpp`, `mdl_rcp21` included)
in the quad walk of `mdl_tsp_span` (the quads with a mask bit, qx order), `gx_fz_set` for `zf`, `gx_tc_wrap` /
`gx_tc_aff` for the coordinates.

| File | Module |
|---|---|
| `crl_tsp_att.sv` | top: input slice, context lookup, span queue, issue, coordinate FIFO |
| `crl_tsp_att_start.sv` | the start unit: a prim's record from the setup store, `pl_start` / `pl_ofs` per plane |
| `crl_tsp_att_quad.sv` | the quad path: z, fog z, colours of a quad a clock, the clamps |
| `crl_tsp_att_tc.sv` | the texcoord path: per coordinate the s, t, q planes of the quad, the 4 pixels |
| `crl_tsp_att_dl.sv` | a divide lane: leading one, `mdl_rcp21`, `mul_sr` (two passes for slivers), the shift, wrap |
| `crl_tsp_att_smul.sv`, `crl_tsp_att_div.sv` | the DSP products (`multstyle = "dsp"`): start products, divide |
| `crl_tsp_att_pkg.sv` | `zclamp`, `cclamp`, the reciprocal table |
| `syn/*.sv` | timing stand-ins for the two DSP modules (not for use; see Area) |

## Ports

| Port | Width | |
|---|---|---|
| `sp_*` | span stream (4.4) | `prim` 6 (setup slot), `r` 4, `mask` 64, `pez`, `lastb`, `eot`, `lastp`, `fm` 64, `slot` 2, `tile` 9; `sp_rdy` is a flop |
| `pr_re` / `pr_slot` / `pr_q` -> `pr_d` | setup store (4.1) | a word quad (128 bits) `PR_LAT` clocks after the read |
| `bp_v` / `bp_slot` / `bp_d` | state port (4.2) | BP_FOG0 + 3 (0xF1, fog type) and BP_ZTEX1 (0xF5, z texture op) per slot: `sm` |
| `q_*` | quad stream (4.6) | `prim`, `slot`, `qx`, `r`, `tile`, `m`, `fm`, `sm`, `pez`, `eot`, `lastp`, `z` 4 x 24, `zf` 6 x 24, `clr` 2 x 4 x 4 x 8 |
| `c_*` | coordinate stream (4.7) | `tc` 4 x 2 x 25, `idx`, `last`, `prim`, `slot`, `sm` |

A span with an empty mask gives one quad word with `m` 0 (its `eot` / `lastb` act). `eot` and `lastp` ride on a
span's last quad. Outputs are registered.

## Parameters

| Param | Default | |
|---|---|---|
| `DIV` | 1 | divide lanes (pixels of a coordinate a clock); 2 is the plan's, see below |
| `NCOL` | 1 | colour lanes of 4 channels; with 1 a 2 colour prim takes 2 clocks a quad |
| `NTC` | 8 | texcoords |
| `CTX` | 8 | contexts: prims of a tile with started planes |
| `PR_LAT` | 2 | setup store read latency |
| `LG_SQ`, `LG_CF` | 3, 4 | span queue, coordinate FIFO depths (log2) |

## How

- **Lookup:** a span's prim gets a context: a hit (a CAM of `CTX` tags, the matches registered with the span),
  else the next one round robin once nothing uses it (its spans queued or issuing and its store reads in flight,
  one counter a context) and a start job. Contexts are dropped at `eot` and `lastb`, a prim's at `lastp`.
- **Start:** one job at a time, the header (bbox, flags) then each plane, a plane every 2 clocks: z and colours
  -> `dx`, `dy`, `dx + dy`, the 4 pixel offsets, `v` (one `crl_tsp_att_smul`: 27x27 + 18x18); texcoord planes
  are stored as read (`{sy, sx, k >> 3}`, 160 bits, M10K) and multiplied per quad. A start costs about
  2 clocks a plane + 10.
- **Queue / issue:** spans wait for their context's start (`LG_SQ`); a span's first quad and the rest of its
  mask are found as it is queued. A quad takes `max(passes, ntex x PER)` clocks: its quad entry (2 with `NCOL` 1
  and 2 colours) and one task per coordinate, `PER` = max(3, 4 / `DIV` + 1).
- **Quad path:** per plane `v + qx dx + r dy` as four selected terms (0, dx, dy, dx + dy) over 3 stages, then the
  4 pixel offsets (bits 45-14 / 29-14), the clamps. The stores are MLAB, read combinationally where used.
- **Texcoord path:** one plane a clock (s, t, q): `k >> 3 + sx 3(i + qx) + sy 3(j + r)` (2 smul), `pl_ofs_t`'s
  X, Y, X + Y (58-bit slopes, the offsets' bits 59-14), the uncovered pixels from `c0` (`pl_px`, 60 bits); then
  `DIV` pixels a clock into the lanes. A pixel whose s or t needs more than 27 bits takes the lane twice
  (`mul_sr`'s second pass), the front waits a clock.
- **Divide lane** (`crl_tsp_att_dl`, 13 clocks, a pixel a clock): `e - 1` (a tree over 6 bytes), the leading
  byte then the bit (21 bits of n), the table (32 x 20 constant), slope x m[14:8] (8x7 in logic), `g`, m g
  (21x13) and d g (13x13) in DSP, `r`, s r / t r (27 x 21, two for a pixel), `x`, the shift by `tk + e - 1`
  (TCA `tk + 29`), the wrap. s, t and the flags wait in an MLAB delay line. After polly2-rtl
  `polly2-core/rtl/fp/fp_rcp_fast.sv` (table + one Newton step).

## Latency and rate

- Quad: 6 clocks from its issue; a span's first quad about 10 clocks after it is accepted when its context is
  started (a new prim: + the start, e.g. 41 clocks for a 2 colour prim w/o texcoords).
- Coordinate: about 27 clocks from its task's issue (21 after its quad's word, `DIV` 1).
- Quads: one a clock for prims w/o texcoords (`NCOL` 1: 2 clocks for 2 colours). Textured: `ntex x PER`
  clocks a quad, whatever its mask (the LOD needs all 4 pixels): 5 at `DIV` 1, 3 at `DIV` 2 (the plan: 4 / `DIV`,
  4 and 2; the plane-serial texcoord front takes 3 clocks a task and a clock for the pixels' hand-over).
- The start is not hidden when the cutter interleaves more than `CTX` prims in a tile, or for a prim's first
  span in a tile (its planes).

## Area (fpga/synth/results/tsp_att.txt)

| Config | ALM | FF | M10K | MLAB cells | DSP | LUT levels | fmax (nextpnr-mistral) |
|---|---|---|---|---|---|---|---|
| default (`DIV` 1, `NCOL` 1) | 4,143 of 4,200 | 7,811 | 12 of 12 | 1,369 | 8 of 12 | 8.0 | 64.4 MHz (the products as logic) |
| `DIV` 2 | 4,614 | 8,577 | 15 | 1,369 | 12 | 8.0 | |
| `NCOL` 2 | 5,111 | 8,621 | 12 | 2,056 | 8 | 8.0 | |

The default is `DIV` 1: `DIV` 2 (the plan's) is 4,614 ALM and 15 M10K (a second lane's delay line, 3), over
the budget by 414 ALM and 3 M10K. M10K: the coordinate FIFO 5 (200 bits), the texcoord plane store 4 (160 x 256),
the lane's delay line 3. DSP: the start's 27x27 + 18x18 and the texcoord path's 2 of them, a lane's 3 27x27
(m g, s r, t r) + 18x18 (d g).

The ALM estimate is LUT bound (FF / 2 is 3,906). The saved run's critical path is the start's product (`st.sm`,
`m0_v` -> the operand mux -> the 27x27 as logic, 4.5 ns logic + 11 ns routing): the harness maps the dsp modules
to logic, and RTL.md 3.5 judges those paths by depth only. tsp_att's own paths, with the two dsp modules replaced
by `syn/` (the products as the inputs' bits, or xors; same registers; the command in their header), do not show
80 MHz either: 48.1 MHz (bits) and 40.2 MHz (xors), both on short paths (the texcoord front's group select into
a lane's `i_n`, 6 LUTs; the lane's 8x7 slope product, 4 LUTs) with 19-22 ns of routing: router2 needed 584 and
1,967 iterations to clear the overuse there (the saved run: 47), and the placer's own estimate before routing was
~90 and ~75 MHz. So fmax >= 80 MHz is not shown by nextpnr-mistral for this module (open below); the LUT depth
(8.0 by `depth.py`) is within the rule.

## Tests (fpga/sim/tsp_att)

The bench (`tsp_att_tb.cpp`) runs the DUT in lockstep with the model: every span it accepts is walked by
`mdl_att_start` / `mdl_att_quad`, and every quad word (fields, `z`, `zf`, `clr`) and coordinate word (4 pixels'
s and t, `idx`, `last`, `prim`, `slot`, `sm`) is compared in stream order. The setup store is modelled with
`PR_LAT`; random stalls on `q_rdy`, `c_rdy` and gaps on `sp_v` (`--stall`).

- **Fuzz:** tiles of the setup fuzz's triangles (`mdl_fz_tri`: perspective, q != 1, slivers that take the second
  pass, TC0, TCA, 0-2 colours, 0-8 coordinates; exported from `mdl_fuzz.cpp` through `fpga/model/mdl_tsp_att.h`)
  set up with `mdl_su_prim`, spans from the coverage walk or random masks, several prims interleaved (more than
  `CTX`), `last_prim` with the slot rewritten, `last_batch`, `eot`, fog / z texture state.
- **Golden:** the vectors (GOLDEN.md) replayed through the model, every span it walks (the `span` hook) through
  the DUT too (model prim indices mapped to setup slots, a slot taken over with `last_batch`): `gx_golden` (unit),
  and the homebrew `cube_tex` (perspective texturing) and `3D_Light1` (lit) recorded at test time.

| ctest | What | Result |
|---|---|---|
| `tsp_att_s1` .. `s3` | fuzz, 1,000 tiles each, stall 30 % | 0 failures (each 218-231k quads, 372-399k coordinates, 471-514k pixels w/ a second pass) |
| `tsp_att_d2n2` | fuzz at `DIV` 2, `NCOL` 2, 600 tiles | 0 failures (138k quads, 237k coordinates) |
| `tsp_att_unit` | `gx_golden` vectors | 11,865 spans, 97,249 quads, 95,567 coordinates: 0 failures |
| `tsp_att_cube_tex` | program vectors (full) | 13,542 spans, 175,296 quads, 173,914 coordinates: 0 failures |
| `tsp_att_3D_Light1` | program vectors (full) | 53,870 spans, 90,328 quads, 76,050 coordinates: 0 failures |
| `tsp_att_lint`, `tsp_att_d2n2_lint` | verilator lint | clean |

### Planted bugs

One line each, fuzz seeds 1-3 at 1,000 tiles and the golden vectors; failures:

| Bug | Fuzz s1 / s2 / s3 | unit | cube_tex | 3D_Light1 |
|---|---|---|---|---|
| uncovered pixel width: `D = sx(P)` from bit 31, not 32 (`tc`) | 155 / 20 / 23 | 0 | 0 | 0 |
| second pass split: pass 0 takes s[26:0] (signed), not {0, s[25:0]} (`dl`) | 276 / 33 / 28 | 5 | 0 | 2,878 |
| reciprocal table: entry 13's base 1728 -> 1729 | 1 / 2 / 2 | 0 | 12 | 139 |
| reciprocal table: entry 2's slope 221 -> 220 | 2 / 1 / 1 | 0 | 0 | 113 |
| fog z: the pixels' + 1 (0x4000 of `gx_fz_set`) dropped | 1 / 89 / 128 | 7,804 | 19,674 | 68,391 |
| colour clamp: overflow from bits 12-8, not 13-8 | 15 / 4 / 32 | 0 | 0 | 0 |
| q = 0 as 1: m's leading bit from n (0 for n = 0) | 1 / 6 / 1 | 0 | 0 | 0 |

Entry 13's slope 127 (the table's 128) is not a plant: both give the same `g` (the floor).

## Open

- nextpnr-mistral fmax: 64.4 MHz on the dsp paths as logic, 40-48 MHz w/ the stand-ins on routing congested
  short paths in the texcoord front and the lane (Area); a fanout / placement pass (the group select drives 3 x
  46 muxes) is the next step if Quartus agrees.
- Deviations from 6.3: `DIV` 1 by default (2 is 414 ALM and 3 M10K over), a texcoord every 4 / `DIV` + 1
  clocks a quad (the plane-serial front), `NCOL` 1 (2 is 5,111 ALM); start one job at a time, not double
  buffered.

- `tile[8:5]` (4 bits of tile y) covers 16 tile rows; a 528 line EFB has 17 (the golden bench skips row 16).
  isp_raster went to a 5-bit ty (`TYW`); the span stream's tile field should follow.
- The model's tile-local prim index can pass 63 (the span's `prim` is a setup slot, 6 bits): the golden bench
  maps indices to slots and ends a batch when one is taken over.
- The texcoord rate (5 clocks a coordinate a quad at `DIV` 1) and the start (not hidden for a prim's first span in
  a tile) want the profiler on Rayman 3 (RTL.md 12).
