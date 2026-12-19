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
plan has them. Parameters: `PR_LAT` (setup store read latency, default 2) and `TYW` (tile y bits, default 4).

## How

- **Fetch:** 6 clocks of the read port a prim (words 0-21, quads in the order 0 2 1 3 4 5 so that the divides'
  operands come first); an eot ref takes no fetch. A ring of 4 records lets the next prims' fetch and start run
  under the walk.
- **Start:** a fixed schedule of PR_LAT + 10 clocks from the fetch: the bbox cut against the tile, 9 divides by
  12 in 2 lanes (`(e - bias) / 12` floored with the bias folded into the constant, `dx / 12`, `dy / 12`), the edge
  start products and the z plane start (`pl_start`, `mulw` 43 x 11 as a 27x27 and an 18x18 product) in the dsp
  module, the z steps (3 sx, 3 sy) and the pixel offsets (`pl_ofs`, GX_PL_Z). Two-operand adders only.
- **Walk:** S0 holds the edges at the block's pixel 0 and the z of its first quad, one adder each for the three
  moves (load, next block + 4 dx, next quad row + 2 dy from the row start). S1 the second row's base (low 21 bits
  only) and the second quad's z. S2 the 24 edge signs (the low 19 bits of the base plus r dy + c dx in 21 bits,
  whose -1 / 0 / 1 carry into the top 7 bits gives the sign) and the 8 pixel z (32-bit adds of the offsets, the
  negated ones by a carry in, then `gx_z_clamp`). Blocks with `m` 0 are dropped but the prim's last.

## Latency and throughput

- First block PR_LAT + 14 clocks after a ref when nothing is in flight (the plan asks 12; the fetch is 6 clocks
  and the start's divides 4 more).
- A block a clock; a prim whose record is complete starts the clock after the previous prim's last block.
- Prims of 1 block run at one per 6.3 clocks (the fetch); at 6 blocks or more, no idle clock between prims
  (`--blocks` runs: 20k prims of 1 / 2 / 4 / 6 / 8 blocks in 126k / 126k / 127k / 130k / 168k clocks).

## Assumptions

Exact for every record setup makes: `dx[k] / 12` and `dy[k] / 12` fit 18 bits signed (setup gives 16), and the
edges close (the third edge's start product is minus the other two's). The divides give the model's bits for every
word but `e - bias = -2^31 - 1`, which setup never gives.

## Area (fpga/synth/results/isp_raster.txt)

| ALM | FF | M10K | MLAB cells | DSP | LUT levels | fmax (nextpnr-mistral) |
|---|---|---|---|---|---|---|
| 1,472 of 1,500 | 2,480 | 0 | 427 | 5 | 7.7 | 62.2 MHz, 85.2 MHz w/o the products |

The saved run's critical path is the start products (`u_mul` -> `p0` / `p1`): the harness maps the dsp module to
logic, and RTL.md 3.5 judges those paths by depth only. The same run with the products replaced by xors (same
registers, not committed) routes at 85.2 MHz, its worst path S1 -> S2's edge signs -> `rb_m`.

## Tests (fpga/sim/isp_raster)

The bench runs the DUT in lockstep with the model's walker (`mdl_walk_start` at y0c, then `mdl_walk_row` /
`mdl_walk_next`, the bbox applied) and a setup store with a PR_LAT delay line; random stalls on `rb_rdy`, random
gaps on `pf_v`. Every word: fields, order (m 0 blocks may be skipped), `m`, the 8 z (covered or not), `first`,
`last`, `eot`.

| ctest | What | Result |
|---|---|---|
| `isp_raster` | 20k fuzz refs (`mdl_fuzz` triangles and slivers through `mdl_su_prim`, shifted onto tile points; raw prims w/ wide edges, random bias, 46-bit z planes), stall 30 % | 1.37M blocks, 0 failures |
| `isp_raster_full_rate` | the same, no stall | 0 failures |
| `isp_raster_l5` | PR_LAT 5, stall 50 % | 0 failures |
| `isp_raster_unit` | every tile's prims of the golden unit vectors (the model's `tile_end` hook) | 1961 refs, 0 failures |
| `isp_raster_cube_tex`, `isp_raster_3D_Light1` (full) | program vectors made at test time | 1744 / 20650 refs, 0 failures |
| `isp_raster_lint`, `isp_raster_l5_lint` | verilator -Wall | clean |

The bench is built with `TYW` 5: tile row 16 (y 512-527 of a 528 line EFB) needs a fifth ty bit, which RTL.md 4.3's
9-bit tile field doesn't have (open).

Planted bugs (one at a time, fuzz 3000 refs / unit vectors):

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

## Not done

- First block latency PR_LAT + 14, not 12.
- The tile field's ty width (above).
