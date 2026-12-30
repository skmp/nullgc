# tsp_att (RTL.md 6.3)

The TSP's front: span -> quads, with z, the fog z and the colours of every quad, and the texture coordinates
with the divide. Bit exact with `mdl_att_start` + `mdl_att_quad` (`fpga/model/mdl_pl.cpp`, `mdl_rcp21` included)
in the quad walk of `mdl_tsp_span` (the quads with a mask bit, qx order), `gx_fz_set` for `zf`, `gx_tc_wrap` /
`gx_tc_aff` for the coordinates.

| File | Module |
|---|---|
| `crl_tsp_att.sv` | top: input slice, context lookup, span queue, issue, coordinate FIFO |
| `crl_tsp_att_start.sv` | the start unit: a prim's record from the setup store, `pl_start` / `pl_ofs` / `pl_ofs_t` per plane |
| `crl_tsp_att_quad.sv` | the quad path: z, fog z, colours of a quad a clock, the clamps |
| `crl_tsp_att_tc.sv` | the texcoord path: tasks, the fronts, the S / T / Q holds, `DIV` pixels a clock into the lanes |
| `crl_tsp_att_tf.sv` | a texcoord front: a started plane a clock -> the 4 pixels (`pl_quad`, `pl_px` w/ `c0`, `>> 14`) |
| `crl_tsp_att_dl.sv` | a divide lane: leading one, `mdl_rcp21`, `mul_sr`, the shift, wrap; a pixel a clock |
| `crl_tsp_att_smul.sv`, `crl_tsp_att_div.sv` | the DSP products (`multstyle = "dsp"`): start products, divide |
| `crl_tsp_att_mfifo.sv` | a show-ahead FIFO on an M10K (the span queue, the coordinate FIFO) |
| `crl_tsp_att_pkg.sv` | `zclamp`, `cclamp`, `add3`, the reciprocal table |
| `syn/*.sv` | timing stand-ins for the two DSP modules (not for use; see Area) |

## Ports

| Port | Width | |
|---|---|---|
| `sp_*` | span stream (4.4) | `prim` 6 (setup slot), `r` 4, `mask` 64, `pez`, `lastb`, `eot`, `lastp`, `fm` 64, `slot` 2, `tile` 5 + `TYW`; `sp_rdy` is a flop |
| `pr_re` / `pr_slot` / `pr_q` -> `pr_d` | setup store (4.1) | a word quad (128 bits) `PR_LAT` clocks after the read |
| `bp_v` / `bp_slot` / `bp_d` | state port (4.2) | BP_FOG0 + 3 (0xF1, fog type) and BP_ZTEX1 (0xF5, z texture op) per slot: `sm` |
| `q_*` | quad stream (4.6) | `prim`, `slot`, `qx`, `r`, `tile`, `m`, `fm`, `sm`, `pez`, `eot`, `lastp`, `z` 4 x 24, `zf` 6 x 24, `clr` 2 x 4 x 4 x 8 |
| `c_*` | coordinate stream (4.7) | `tc` 4 x 2 x 25, `idx`, `last`, `prim`, `slot`, `sm` |

A span with an empty mask gives one quad word with `m` 0 (its `eot` / `lastb` act). `eot` and `lastp` ride on a
span's last quad. Outputs are registered.

## Parameters

| Param | Default | |
|---|---|---|
| `DIV` | 2 | divide lanes (pixels of a coordinate a clock): a coordinate every 2 clocks a quad (1 at 4, 5 at 1) |
| `NCOL` | 1 | colour lanes of 4 channels; with 1 a 2 colour prim takes 2 clocks a quad (below) |
| `NTC` | 8 | texcoords |
| `CTX` | 8 | contexts: prims of a tile with started planes |
| `PR_LAT` | 2 | setup store read latency |
| `LG_SQ`, `LG_CF` | 3, 4 | span queue, coordinate FIFO depths (log2) |
| `TYW` | 5 | tile y bits (17 tile rows of a 528 line EFB, as isp_raster) |

`NCOL` 1: in Rayman 3 (CACHES.md) 95% of the draws are unlit with one colour channel, and the TEV does a stage a
clock (RTL.md 12), so a 2 colour quad, which needs a stage for each colour, takes 2 TEV clocks anyway. `NCOL` 2
is tested (`tsp_att_d4n2`).

## How

- **Lookup:** a span's prim gets a context: a hit (a CAM of `CTX` tags, the matches registered with the span),
  else the next one round robin once nothing uses it (its spans queued or issuing and its store reads in flight,
  one counter a context) and a start job. Contexts are dropped at `eot` and `lastb`, a prim's at `lastp`.
- **Start:** the header (bbox, flags) then each plane, a plane every 2 clocks, every plane started: `dx`, `dy`,
  `dx + dy`, the pixel offsets and `v` (`pl_start`; texcoords `k >> 3 + 3 sx i + 3 sy j` and `pl_ofs_t`) from one
  `crl_tsp_att_smul` (27x27 + 18x18). Jobs overlap: the next prim's record is read while the last one's planes are
  in the pipe. Spans issue in order (the pe blends in span order), so a span whose prim is not started holds the
  ones behind it; the span queue hides the start of the next prims.
- **Queue / issue:** spans wait in the queue (`LG_SQ`, M10K); a span's first quad and the rest of its mask are
  found as it is queued. A quad takes `max(entries, ntex x PER)` clocks: its quad entry (2 with `NCOL` 1 and 2
  colours) and a task per coordinate. What a slot does (an entry, a task, the last one) and the entry FIFO's room are
  registers, set with the slot they are for.
- **Quad path:** per plane `v + qx dx + r dy` (a 3:2 compressor and an adder), then the 4 pixel offsets (bits
  45-14 / 29-14; the fog z's + 1 is the adder's carry in), the clamps. Stores in M10K, read two clocks ahead (the
  read, then the M10K's output register: no adder is behind a memory's output).
- **Texcoord path:** `NF = ceil(3 / NG)` fronts (`NG = 4 / DIV`), plane j of a task in front j % NF, a plane a
  clock: `v + qx X + r Y` from the stored steps (no products), the offsets' bits 57-12, the uncovered pixels from
  `c0`, bits 59-14 of each pixel. Then `DIV` pixels a clock of s, t, q into the lanes.
- **Divide lane** (`crl_tsp_att_dl`, 13 clocks, a pixel a clock): `e - 1`, the leading one (21 bits of n), the
  table (32 x 20 constant), slope x m[14:8] (8x7 in logic), `g`, m g (21x13) and d g (13x13) in DSP, `r`, s r /
  t r as `mul_sr`'s two parts side by side (27x27 for bits 25-0, the high 20 bits by the 21 of r: exact, no second
  pass), `x`, the shift by `tk + e - 1` (TCA `tk + 23`), the wrap. s, t and the flags wait in an M10K delay line (to
  8, a register from 8 to 9; `r` is made 2^19 for a TCA pixel in front of its register: nothing is between them and
  the products, so Quartus takes the three as the DSP blocks' input registers), the valid bits in registers. After polly2-rtl `polly2-core/rtl/fp/fp_rcp_fast.sv` (table + one Newton step).

## Latency and rate

- Quad: 6 clocks from its issue; a span's first quad about 11 clocks after it is accepted when its context is
  started.
- Coordinate: 21 clocks from its task's issue, + 1 through the coordinate FIFO.
- Quads: one a clock for prims w/o texcoords (`NCOL` 1: 2 clocks for 2 colours). Textured: `ntex x PER` clocks a
  quad, whatever its mask (the LOD needs all 4 pixels): `PER` 2 at `DIV` 2, 1 at `DIV` 4 (the plan's 4 / `DIV`),
  5 at `DIV` 1 (its one front takes 3 clocks for a task's planes). The benches print the clocks a run took and
  the issue slots its quads need (`max(entries, ntex x PER)` summed): fuzz seed 7 at no stall, 1,100,535 clocks
  for 882,154 slots (the rest: starts, the fuzz's many prims a tile).
- The start is not hidden when the cutter interleaves more than `CTX` prims in a tile, or for a prim's first
  span in a tile when the queue ahead of it is short.

## Area (fpga/synth/results/tsp_att.txt)

| Config | ALM | FF | M10K | MLAB cells | DSP | LUT levels | fmax (nextpnr-mistral) |
|---|---|---|---|---|---|---|---|
| default (`DIV` 2, `NCOL` 1) | 4,023 of 4,200 | 7,385 | 71 of 72 | 169 | 13 of 13 | 8.0 | 58.5 MHz (the products as logic) |

By unit (`synth.sh --hier`, the luts' estimate): quad 1,164 (34 M10K), start 789, two texcoord fronts 2 x 339 (10
M10K each), two lanes 2 x 420 (3 M10K each) + their products, the texcoord glue 449, top 477, FIFOs 100.
M10K: wide shallow stores (the quad path's plane stores, the fronts' steps / offsets / values, the queues, the
lanes' delay lines) are forced to M10K (`ramstyle`): in MLAB the same bits were about 1,000 ALMs (the device
has ~270 M10K spare, RTL.md 5). DSP: the start's 27x27 + 18x18, a lane's 5 27x27 + 18x18.

The saved run's critical path is a lane's `s r` high product as logic (3.6 ns logic + 13.5 ns routing): the
harness maps the dsp modules to logic, and RTL.md 3.5 judges those paths by depth only. tsp_att's own paths, with
the two dsp modules replaced by `syn/` (the products as the inputs' bits; same registers; the command in
`syn/crl_tsp_att_smul.sv`'s header): nextpnr-mistral did not route it (router2 at 142 overused wires after 794
iterations, then an assertion in router2.cc), so this flow shows no fmax for them. The LUT depth (8.0 by `depth.py`) is within the rule.

## Tests (fpga/sim/tsp_att)

The bench (`tsp_att_tb.cpp`) runs the DUT in lockstep with the model: every span it accepts is walked by
`mdl_att_start` / `mdl_att_quad`, and every quad word (fields, `z`, `zf`, `clr`) and coordinate word (4 pixels'
s and t, `idx`, `last`, `prim`, `slot`, `sm`) is compared in stream order. The setup store is modelled with
`PR_LAT`; random stalls on `q_rdy`, `c_rdy` and gaps on `sp_v` (`--stall`).

- **Fuzz:** tiles of the setup fuzz's triangles (`mdl_fz_tri`: perspective, q != 1, slivers that need `mul_sr`'s
  second pass, TC0, TCA, 0-2 colours, 0-8 coordinates; exported from `mdl_fuzz.cpp` through `fpga/model/mdl_tsp_att.h`)
  set up with `mdl_su_prim`, spans from the coverage walk or random masks, several prims interleaved (more than
  `CTX`), `last_prim` with the slot rewritten, `last_batch`, `eot`, fog / z texture state, tile row 16 (`TYW` 5).
  Parameter variants: `DIV` 1 w/ `PR_LAT` 1, `CTX` 4, small queues; `DIV` 4 w/ `NCOL` 2, `PR_LAT` 3, `CTX` 16,
  `TYW` 4; random reset values (`--x-initial unique`, `+verilator+rand+reset+2`).
- **Lane:** `tsp_att_dl_tb.cpp`, a divide lane alone against `mdl_rcp21` + `mul_sr` + the shift + `gx_tc_wrap` /
  `gx_tc_aff`: every q of 22 bits, then random q, s, t (wide s / t, TCA, TC0 mixed).
- **Golden:** the vectors (GOLDEN.md) replayed through the model, every span it walks (the `span` hook) through
  the DUT too (model prim indices mapped to setup slots, a slot taken over with `last_batch`): `gx_golden` (unit),
  and the homebrew `cube_tex` (perspective texturing) and `3D_Light1` (lit) recorded at test time.

| ctest | What | Result |
|---|---|---|
| `tsp_att_s1` .. `s3` | fuzz, 1,000 tiles each, stall 30 % | 0 failures (212-234k quads, 364-398k coordinates, 461-534k pixels that need `mul_sr`'s second pass each) |
| `tsp_att_s90` | fuzz seed 5, 400 tiles, stall 90 % (the queues full, the credits at their limits) | 0 failures |
| `tsp_att_d1`, `tsp_att_d1_s90` | `DIV` 1, `PR_LAT` 1, `CTX` 4, `LG_SQ` 1, `LG_CF` 2; stall 30 / 90 | 0 failures |
| `tsp_att_d4n2`, `tsp_att_d4n2_s90` | `DIV` 4, `NCOL` 2, `PR_LAT` 3, `CTX` 16, `TYW` 4; stall 30 / 90 | 0 failures |
| `tsp_att_xr` | random reset values (seed 8) | 0 failures (seeds 9-11 too) |
| `tsp_att_dl` | a lane alone, 2^22 + 2M random | 6.19M pixels (1.61M w/ a 46-bit s or t): 0 failures |
| `tsp_att_unit` | `gx_golden` vectors | 11,868 spans (3 in tile row 16), 97,260 quads, 95,576 coordinates: 0 failures |
| `tsp_att_cube_tex` | program vectors (full) | 13,542 spans, 175,296 quads, 173,914 coordinates: 0 failures |
| `tsp_att_3D_Light1` | program vectors (full) | 53,870 spans, 90,328 quads, 76,050 coordinates: 0 failures |
| `tsp_att_lint`, `_d1_lint`, `_d4n2_lint`, `_xr_lint`, `_dl_lint` | verilator lint | clean |

### Planted bugs

One line each, fuzz seed 1 (1,000 tiles, stall 30) / seed 5 (400 tiles, stall 90); failures, or what the
bench found left in the DUT at the end (a hang):

| Bug | s1 | s90 |
|---|---|---|
| reciprocal table: entry 13's base 1728 -> 1729 (`pkg`) | 2 | 3 |
| fog z: the pixels' + 1 (0x4000 of `gx_fz_set`) dropped (`quad`) | 1 | 28 |
| colour clamp: overflow from bits 12-8, not 13-8 (`pkg`) | 15 | 16 |
| quad path's credit returned a stage early (`u_v` at a, not b; `quad`) | hang | hang |
| the offsets read a stage late (`rx` from c; `quad`) | 64 | 28 |
| the z offsets' output register not held in a stall (`quad`) | 6 | 5 |
| the z steps' output register not held in a stall (`quad`) | 4 | 4 |
| texcoord front: the offsets' carry from bit 32 dropped (`md`, `tf`) | 169 | 268 |
| texcoord group 0: s taken from the front without q (`gs` bypass, `tc`) | 240 | 23 |
| coordinate FIFO credit never taken (`top`) | hang | hang |

The lane's delay line, `tsp_att_dl` (seed 1, 2M random) / fuzz seed 1, w/o the lane's assertion (it stops both at the
second bug):

| Bug | dl | s1 |
|---|---|---|
| the delay line read a clock late (`wp - 8`, `dl`) | 6,194,304 | mismatch in the first tile |
| `r`'s TCA value picked by 9's mode, not 8's (`dl`) | 222,943 | 29 |

The reset plants pass the benches above (verilator's zero init); `tsp_att_xr` (random reset values, seeds 8 / 9):

| Bug | xr 8 | xr 9 |
|---|---|---|
| fogon / zt w/o reset (`top`) | 16 | 5 |
| lane: the delay line's valid bits w/o reset (`dl`) | 0 | 21 quads, 24 coordinates left (extra words) |

## Open

- nextpnr-mistral fmax: 58.5 MHz on the dsp paths as logic; w/ the stand-ins no route (Area). Quartus is the
  judge for 100 MHz.
- The model's tile-local prim index can pass 63 (the span's `prim` is a setup slot, 6 bits): the golden bench
  maps indices to slots and ends a batch when one is taken over.
- The texcoord rate (2 clocks a coordinate a quad whatever its mask at `DIV` 2) and the start (in order: a span
  whose prim is not started holds the ones behind it) want the profiler on Rayman 3 (RTL.md 12).
