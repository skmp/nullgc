# isp_raster

The ISP's walker of r0 (docs/fpga/RTL.md 6.1): for prim p in tile T, the coverage and z of every 4x2 block of
bbox(p) x T, a block a clock. Bit exact with `mdl_walk_start` / `mdl_walk_row` / `mdl_walk_next` and the bbox cut
of `mdl_isp_prim`.

## Files

| File | What |
|---|---|
| `crl_isp_raster.sv` | top: prim ref fetch, start schedule, record ring, walker |
| `crl_isp_raster_div.sv` | a divide by 12 lane (floored w/ the bias, or toward 0), logic, 4 clocks |
| `crl_isp_raster_mul.sv` | the start products, `multstyle = "dsp"` (6 18x18 + 2 27x27, 5 blocks) |

## Ports

Prim refs `pf_*` (RTL.md 6.1), the setup store read port `pr_*` (4.1) and the block stream `rb_*` (4.3), as the
plan has them, plus a flush ref: `pf_flush` (the cp freeing a state slot, `mdl_isp_flush`) takes no fetch and
leaves in ref order as a word of its own, `rb_flush` with `m` 0 and no `first` / `last` / `eot`, for isp_hsr to
close its open batch (its `rb_flush`). Parameters: `PR_LAT` (setup store read latency, default 2, at least 1: a
registered ram port) and `TYW` (tile y bits, default 5: ty 0-16 of a 528 line EFB, RTL.md 4.3's 10 bit tile).

## How

- **Fetch:** 6 clocks of the read port a prim (words 0-21, quads in the order 0 2 1 3 4 5 so that the divides'
  operands come first); an eot ref takes no fetch. A ring of 4 records lets the next prims' fetch and start run
  under the walk.
- **Start:** a fixed schedule of PR_LAT + 10 clocks from the fetch: the bbox cut against the tile, 9 divides by
  12 in 2 lanes (`(e - bias) / 12` floored with the bias folded into the constant, `dx / 12`, `dy / 12`), the edge
  start products and the z plane start (`pl_start`, `mulw` 43 x 11 as a 27x27 and an 18x18 product) in the dsp
  module, the z steps (3 sx, 3 sy) and the pixel offsets (`pl_ofs`, GX_PL_Z). Two-operand adders only.
- **Record:** the constants of the walk (steps, offsets, bbox) are one RAM word a record, the next record's read ahead
  and moved into the RAM's output register as that record loads, so the walk's adders don't have the RAM's bare
  output (about 2 ns) in front of them. No clock more, a load every clock too.
- **Walk:** S0 holds the edges at the block's pixel 0 and the z of its first quad, one adder each for the three
  moves (load, next block + 4 dx, next quad row + 2 dy from the row start). S1 the second row's base (low 21 bits
  only) and the second quad's z. S2 the 24 edge signs (the low 19 bits of the base plus r dy + c dx in 21 bits,
  whose -1 / 0 / 1 carry into the top 7 bits gives the sign) and the 8 pixel z (32-bit adds of the offsets, the
  negated ones by a carry in, then `gx_z_clamp`). Blocks with `m` 0 are dropped but the prim's last.

## Latency and throughput

- First block PR_LAT + 14 clocks after a ref when nothing is in flight: 16 at PR_LAT 2, 4 over the plan's 12
  (which counts from the ref, PR_LAT included; the fetch is 6 clocks and the start's divides 4 more). The bench
  measures it (`--lat`, the least seen over the refs taken w/ nothing in flight) and the ctests pin it: 16, 19 at
  PR_LAT 5, 15 at PR_LAT 1.
- A block a clock; a prim whose record is complete starts the clock after the previous prim's last block.
- Prims of 1 block run at one per 6.3 clocks (the fetch); at 6 blocks or more, no idle clock between prims
  (`--blocks` runs: 20k prims of 1 / 2 / 4 / 6 / 8 blocks in 126k / 126k / 127k / 130k / 168k clocks).

## Assumptions

Exact for every record setup makes: `dx[k] / 12` and `dy[k] / 12` fit 18 bits signed (setup gives 16), the
edges close (the third edge's start product is minus the other two's), and `x0 <= x1`, `y0 <= y1` (setup drops
the others, `gx_prim_setup`; the cut has no x0 > x1 test). The divides give the model's bits for every `e` and bias:
`mdl_walk_start`'s floor is 64 bits (it was s32, which wrapped, UB, for `e - bias` in -2^31 - 1 .. -2^31 + 11;
no setup prim has such an e, and no other bit of the model changed).

## Area (fpga/synth/results/isp_raster.txt)

| ALM | FF | M10K | MLAB cells | DSP | LUT levels | fmax (nextpnr-mistral) |
|---|---|---|---|---|---|---|
| 1,462 of 1,500 | 2,488 | 0 | 429 | 5 | 8.0 | 59.8 MHz; 79.7 MHz w/o the products |

The saved run's critical path is the start products (`u_mul` -> `p0` / `p1`): the harness maps the dsp module to
logic, and RTL.md 3.5 judges those paths by depth only. The walker's own paths: the same run with
`syn/crl_isp_raster_mul.sv` (the products as xors, same registers; its header has the command) routes at 79.7 MHz,
1,499 ALM, 8.0 levels; worst path the S0 load (`rp` -> the record's `done` and start fields -> the 26 bit edge adder
-> `er`), 4.4 ns logic + 7.7 ns routing. nextpnr-mistral's timing is approximate and its routing noisy here: a 3 dx
register in S1 (the S2 sum b + 3 dx w/o the chained adder) took 1,519 ALM, over the budget, and that variant's xor
run routed at 49.0 MHz (congested, 16.8 ns of routing on a 4 lut S0 path), so it was not kept then. In Quartus the S1 ->
S2 edge sign path (b + 2 dx, + dx, the sign, the and over 3 edges, `rb_v` and `sent`) was the unit's worst, so S1 has the
3 dx register now (Quartus, the unit alone at 7.5 ns, w/ the record's first block / row flags: 125.8 -> 135.1 MHz, 1,555
-> 1,586 ALM).

## Tests (fpga/sim/isp_raster)

The bench runs the DUT in lockstep with the model's walker (`mdl_walk_start` at y0c, then `mdl_walk_row` /
`mdl_walk_next`, the bbox applied) and a setup store with a PR_LAT delay line; random stalls on `rb_rdy`, random
gaps on `pf_v`, flush refs (5 % before a prim). Every word: fields, order (m 0 blocks may be skipped), `m`, the 8 z
(covered or not), `first`, `last`, `eot`, `flush`. A run stops checking at its first mismatch (one failure, no
cascade), then drains; after a run's last ref no word may come (64 idle clocks checked). The DUT is built at its
default parameters (`TYW` 5, fuzz tiles have ty 0-16).

| ctest | What | Result |
|---|---|---|
| `isp_raster` | 150k fuzz refs (`mdl_fuzz` triangles and slivers through `mdl_su_prim`, shifted onto tile points; raw prims w/ wide edges and the s32 ends of e, random bias, steps of either sign up to +-65535 after / 12 (the third to 18 bits), 46-bit z planes), 7.4k flushes, stall 30 %, `--lat 16` | 1.93M blocks, 0 failures, 2.9 s |
| `isp_raster_full_rate` | the same, no stall | 0 failures |
| `isp_raster_l5` | PR_LAT 5, 100k refs, stall 50 %, `--lat 19` | 0 failures |
| `isp_raster_l1` | PR_LAT 1, 100k refs, stall 20 %, `--lat 15` | 0 failures |
| `isp_raster_unit` | every tile's prims of the golden unit vectors (the model's `tile_end` hook) | 1961 refs, 0 failures |
| `isp_raster_cube_tex`, `isp_raster_3D_Light1` (full) | program vectors made at test time | 1744 / 20650 refs, 0 failures |
| `isp_raster_lint`, `isp_raster_l5_lint`, `isp_raster_l1_lint` | verilator -Wall | clean |

Planted bugs (one at a time, fuzz 3000 refs / unit vectors; the first 10 counted before the bench stopped a run at
its first mismatch, so they include the cascade):

| Bug | Fuzz | Unit |
|---|---|---|
| bias: e % 12 == 0 test w/o the low 2 bits | 39360 | 12427 |
| bias bit of e0 taken from e1 | 40133 | 12704 |
| odd rows w/o the dy step (edges) | 43516 | 55751 |
| z row step from the block's z, not the row start's | 41942 | 13279 |
| z clamp at 2^23 | 41929 | 40607 |
| bbox right edge exclusive | 42367 | 56914 |
| edge sign: no borrow into the top 7 bits at x00 | 44075 | 57368 |
| edge sign: no carry into the top 7 bits at x3F | 39161 | 52564 |
| z offset o2 as o0 | 41941 | 13289 |
| the prim's last (m 0) block dropped | 38855 | 56000 |
| `TYW` 4 (ty 16 lost) | 46 | 2 |
| flush word sent as an eot | 86 | 0 |
| flush word dropped | 86 | 0 |
| 3 dx as 2 dx in S2 (q3 = q2, before S1 had 3 dx) | 94 | 286 |
| the model's s32 floor back (vs the dut's true floor at the s32 end of e) | 52 | 0 |
| `--lat 15` at PR_LAT 2 | 1 | - |

3 dx in S1 and the first block's / row's last flags in the record: `fpga/sim/plant.py build_dir` (5 bugs, each stopped by a
simulation assertion).

The record read ahead (150k refs, no stall, w/o the simulation assertions, which stop the bench at once on each; a run
counts one failure): `kn` read at `kp`, not `kp + ld` 4384; `kc` takes `kn` every clock 4384; `kp` steps as a record
ends, not as one loads 4384.

## Not done

- First block latency PR_LAT + 14, not 12 (16 at PR_LAT 2).
- Integration: isp_hsr (and the span / quad streams' users) must take the 10 bit tile (`TYW` 5) and the flush
  word of RTL.md 4.3; isp_hsr's `rb_flush` already has this word's shape.
