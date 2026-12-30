# isp_hsr

`crl_isp_hsr` (docs/fpga/RTL.md 6.2): the ISP's hidden surface removal. The depth test and update of a 4x2 block
a clock against the tile buffer's z port, the field mask, the fog coverage, the batch tag buffer, the batch rules
(COMMANDS.md 6.3), the cutter and the span queue. Bit exact with `mdl_isp_tile_begin` / `mdl_isp_prim` /
`mdl_isp_tile_end` / `mdl_isp_flush` (fpga/model/mdl_isp.cpp) for the spans (prim, row, mask, fog bits, flags,
order) and the z plane.

## Files

| file | what |
| --- | --- |
| `crl_isp_hsr_pkg.sv` | ISP word bits, the pipe's block record |
| `crl_isp_hsr.sv` | top: state slots, s0 decision, z pipe, batch rules, eot, late-z drain |
| `crl_isp_hsr_zl.sv` | a lane's `mdl_ztest` (after polly2-rtl `isp/isp_depth_cmp_lp.sv`) |
| `crl_isp_hsr_tbuf.sv` | the tag buffer, 2 places, touched bits instead of a clear walk (after polly2-rtl `buffers/taginvw_tile_buffer.sv`) |
| `crl_isp_hsr_cut.sv` | the cutter: per batch index, per row of the prim, a span (after polly2-rtl `spanner/spanner_v2.sv`) |
| `crl_isp_hsr_spq.sv` | the span queue, M10K, pixel credits (`SPANQ_PX`) |
| `crl_isp_hsr_ram.sv` | simple dual port RAM, registered read |

## Ports

- block stream (RTL.md 4.3) `rb_*` (isp_raster's names), ready from a flop (`crl_skid`); `rb_tile` `TW` = 5 +
  `TYW` bits; `rb_flush` on a word of its own closes the open batch (`mdl_isp_flush`).
- state port (4.2): `bp_v && bp_h` loads `st_isp` / `st_wmask` into slot `bp_slot`. The slot is read as a block is
  taken: a load applies to the blocks taken after it, not to the one taken in its clock.
- `pez_rn` (4.5): the PE's count of PEZ prims retired (their last quad's z written), mod 1024.
- span stream (4.4) `sp_*` (tsp_att's names: `sp_r`, `sp_lastb`, `sp_lastp`), plus `sp_fm` (the fog bits, bit
  qx * 4 + i of the row).
- z port (4.5): `zb` (the plane, toggles at each eot), `zr_re` / `zr_a` (r * 8 + bx), `zr_d` `ZR_LAT` clocks
  later (sampled as the read issues), `zw_m` / `zw_a` / `zw_d`; lane i = (x & 3, y & 1).

## Pipe, latency, throughput

s0 (skid head, a prim's first block decides) - s1 (z read) - .. - sZ (z data, 8 compares, rows, fog bits) - sW
(z write, tag write, the prim's rm word and batch rules) - cutter (4 stages) - span queue; sZ is s(1 + L), L =
`ZR_LAT` + `ZR_IN`. With `ZR_IN` 1 zr_d goes into a register w/ the forwards merged in front of it (the compare
starts from flops; the PE's M10K output sees a 3:1 mux, whose selects are flops too: the addresses are compared a
clock ahead, which the pipe can do as it never stalls); with 0 the forwards are in front of the compare. A block
a clock; a prim's first block costs a bubble; a tag prim's first block waits until the tag prim ahead left sW
(no tag forwarding, the batch decision needs its pixel count): one-block tag prims run at one per 4 + L clocks
(6 by default; the model's `isp_prim_clk` is 4, isp_raster takes about 6 a small prim). An ISPZ prim waits for the
late-z drain (no ordered PEZ prim w/ spans queued, and `pez_em`, the PEZ prims whose `last_prim` span was
popped, equal to the PE's `pez_rn`). The cutter issues a span a clock (a row with spans of
k prims k clocks, an empty row none); a batch's cut overlaps the next batch's fill in the other place. The random
bench w/o stalls on either side runs 0.82 blocks a clock (tile order, flushes and late-z waits of up to 200
clocks included).

## Area (fpga/synth/results/isp_hsr.txt)

1617 ALM (estimate), 3033 FF, 22 M10K (tag buffers 16 + 2, span queue 4), 87 MLAB cells (the rm table, small
arrays), 0 DSP; 8.0 LUT levels (depth.py). nextpnr-mistral: routed, 85.7 MHz (seed 1; seeds 2 / 3: 84.8 / 93.5,
`NGC_PNR_SEED`); its timing model is approximate (sx120f corner, not the 5CSEBA6's, no Quartus) so this is a guide,
not a closure. The z compare starts from flops (`ZR_IN` 1), so the tile buffer's M10K output isn't in it; eot /
flush words and a prim's first block move from flops (`ct_go`, `dq_go`), and the tag buffer's touched-bit clear
(256 flops) comes from flops. Budget 2600 ALM, 36 M10K, 0 DSP (the M10K are 22 of 36: the x copy 16, the y copy
2, the span queue 4).

## Tests (fpga/sim/isp_hsr, ctest labels unit;fpga;sim)

- `isp_hsr`: 1000 random rounds (4 random state slots, mid tile state loads in stream order, some in the clock of
  a block's handshake, flush words, 1 - 6 tiles, up to 64 prims, random z planes, batch heavy and dense NOSHADE
  rounds for `BATCH_MAX` closes and the z forwards), random input and output stalls (30 %); the z RAM samples
  the plane as a read issues; the PE: every quad w/ a mask bit of a PEZ span retires 0 - 200 clocks after the
  span left (tsp_att .. the PE), one a clock; the last quad of a `last_prim` span bumps `pez_rn`; a z access
  while a quad is out fails. The model's isp w/ the span hook (and `mdl_isp_flush` at the flush words) vs the
  DUT: every span, the z plane at the end of the tile. `TYW` 5 (tiles of ty 16). At the merge: 3575 tiles, 76722
  prims, 244640 spans, 4471 flushes that closed a batch, 3889 loads mid tile, 6044 late-z drains.
- `isp_hsr_lat2`: the same w/ `ZR_LAT` 2, `ZR_IN` 0 (the forwards in front of the compare), `BATCH_MAX` 5,
  `TYW` 4 (no ty 16), 500 rounds.
- `isp_hsr_l1`, `isp_hsr_l3`: the same w/ `ZR_LAT` 1, `ZR_IN` 0 and `ZR_LAT` 2, `ZR_IN` 1 (the shortest and the longest
  z read: the forwards' compares look at other stages), 500 rounds each.
- `isp_hsr_unit`: `sim_unit.ngv` (ngc_unit gx_golden) tile by tile, each tile's prims and states re-run through
  the model's isp and the DUT (state slots loaded mid tile, least recently used; the cp's pin rule: when all 4
  slots are pinned by the open batch, a flush word and `mdl_isp_flush`): 487 tiles, 413 slot loads, 6 flushes,
  10344 spans, every z function.
- lint: verilator -Wall for both parameter sets.

Planted bugs (one at a time, failures in 1000 random rounds / 500 lat2 rounds (both stop after the round that
passed 20) / the golden):

| bug | random | lat2 | golden |
| --- | --- | --- | --- |
| `<` as `<=` | 53 | 131 | 148 |
| WMASK key term dropped | 95 | 425 | 149 |
| field mask ignored | 34 | 157 | 442 |
| no z forward (`ZR_IN` 1) | 40 | - | 0 |
| no z forward but the newest (`ZR_IN` 1) | 40 | - | 0 |
| no z forward but the newest (`ZR_IN` 0) | - | 16 | 0 |
| no late-z drain | 365 | 117 | 3457 |
| drain w/o the PE's count (`pez_em != pez_rn`) (at the merge, 300 / 300 rounds) | 313 | 118 | - |
| `pez_em` on every PEZ span, not its `last_prim` one (at the merge, 300 / 300 rounds) | 20 | 20 | - |
| drain w/o `pez_n` (the PEZ prims w/ spans queued) (at the merge, 300 / 300 rounds) | 160 | 40 | - |
| EARLY ignored for the fog bits | 88 | 28 | 130 |
| `BATCH_MAX` off by one | 194 | 393 | 0 |
| touched bits not cleared | 66 | 141 | 4195 |
| flush ignored | 326 | 77 | 0 |
| state slot read at s0, not as the block is taken | 89 | 4 | 0 |

The forwards' compares, made a clock ahead (the simulation assertion on `ms` stops the bench at once on each; these are the
failures w/o it, the four parameter sets at their ctests' rounds; `-`: not in that build):

| bug | `isp_hsr` | `_lat2` | `_l1` | `_l3` |
| --- | --- | --- | --- | --- |
| compared with the block at NS - 1, not the one coming there | 34 | 188 | 114 | 155 |
| no forward from sW | 20 | 11 | 24 | 21 |
| h 1's forward made of h 1, not of sW | 93 | 35 | - | 58 |
| h 2's forward made of h 2, not of h 1 | - | - | - | 17 |

## Deviations from the model

- The fog bits of quads w/o a mask bit are 0 (the model's ordered spans carry them; nothing reads them).
- A tile that doesn't end on a batch close ends with an empty span (prim, row, mask 0) w/ `eot` (COMMANDS.md
  6.5): holding the last span back for the flag could deadlock the late-z drain.
- The span queue frees a span's pixel credits as it leaves the queue; the model's `emit` holds them until the TSP
  is done w/ the span. Values are the same; `SPANQ_PX` bounds the queue only and the model's `P_ISP_STALL` is not
  the hardware's.
- One-block tag prims run at one per 4 + `ZR_LAT` + `ZR_IN` clocks (above), the model's `isp_prim_clk` is 4.
- Prim ids are the stream's 6 bits (the model's index mod 64).
