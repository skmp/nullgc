# isp_hsr

`crl_isp_hsr` (docs/fpga/RTL.md 6.2): the ISP's hidden surface removal. The depth test and update of a 4x2 block
a clock against the tile buffer's z port, the field mask, the fog coverage, the batch tag buffer, the batch rules
(COMMANDS.md 6.3), the cutter and the span queue. Bit exact with `mdl_isp_tile_begin` / `mdl_isp_prim` /
`mdl_isp_tile_end` (fpga/model/mdl_isp.cpp) for the spans (prim, row, mask, fog bits, flags, order) and the z plane.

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

- block stream (RTL.md 4.3) `blk_*`, ready from a flop (`crl_skid`).
- state port (4.2): `bp_v && bp_h` loads `st_isp` / `st_wmask` into slot `bp_slot`. A slot may be reloaded once
  no block of the old state is in s0 (the blocks behind s0 carry their decoded state).
- `pez_busy`: high from the clock after an ordered PEZ span's handshake until the PE has retired its pixels.
- span stream (4.4) `sp_*`, plus `sp_fm` (the fog bits, bit qx * 4 + i of the row).
- z port (4.5): `zb` (the plane, toggles at each eot), `zr_re` / `zr_a` (r * 8 + bx), `zr_d` `ZR_LAT` clocks
  later, `zw_m` / `zw_a` / `zw_d`; lane i = (x & 3, y & 1).

## Pipe, latency, throughput

s0 (skid head, a prim's first block decides) - s1 (z read, tag read) - .. - sZ (z data, 8 compares, rows, fog
bits) - sW (z write, tag write, the prim's rm word and batch rules) - cutter (4 stages) - span queue. A block
a clock; a prim's first block costs a bubble, behind a batch prim 4 (`ZR_LAT` 1: it waits for the tag writes to
land, no tag forwarding). An ISPZ prim waits for the late-z drain (no ordered PEZ span queued, `pez_busy` low).
The cutter issues a span a clock (a row with spans of k prims k clocks, an empty row none); a batch's cut
overlaps the next batch's fill in the other place. The random bench w/o stalls on either side runs 0.88
blocks a clock (tile order and late-z waits included).

## Area (fpga/synth/results/isp_hsr.txt)

1515 ALM (estimate), 2489 FF, 22 M10K (tag buffers 16 + 2, span queue 4), 87 MLAB cells (the rm table, small arrays), 0 DSP;
7.1 LUT levels (depth.py). nextpnr-mistral: routed, 91.2 MHz; its timing model is approximate (sx120f corner, not
the 5CSEBA6's, no Quartus) so this is a guide, not a closure. Budget 2600 ALM, 36 M10K, 0 DSP.

## Tests (fpga/sim/isp_hsr, ctest labels unit;fpga;sim)

- `isp_hsr`: 1000 random rounds (4 random state slots, 1 - 6 tiles, up to 64 prims, random z planes, batch heavy
  and dense NOSHADE rounds for `BATCH_MAX` closes and the z forwards), random input and output stalls (30 %),
  random `pez_busy` retire; the model's isp with the span hook vs the DUT: every span, every z write while a PEZ
  span is out (late z), the z plane at the end of the tile. 3517 tiles, 73566 prims, 186236 spans.
- `isp_hsr_lat2`: the same w/ `ZR_LAT` 2, `BATCH_MAX` 5, 500 rounds.
- `isp_hsr_unit`: `sim_unit.ngv` (ngc_unit gx_golden) tile by tile, each tile's prims and states re-run through
  the model's isp and the DUT (state slots loaded mid tile, least recently used): 487 tiles, 415 slot loads,
  10344 spans, every z function.
- lint: verilator -Wall for both parameter sets.

Planted bugs (one at a time, failures in 1000 random rounds / the golden):

| bug | random | golden |
| --- | --- | --- |
| `<` as `<=` | 61 | 148 |
| WMASK key term dropped | 58 | 149 |
| field mask ignored | 116 | 442 |
| no z forward | 22 | 0 |
| no late-z drain | 372 | 1325 |
| EARLY ignored for the fog bits | 44 | 130 |
| `BATCH_MAX` off by one | 24 | 0 |
| touched bits not cleared | 115 | 4195 |

## Deviations from the model

- The fog bits of quads w/o a mask bit are 0 (the model's ordered spans carry them; nothing reads them).
- A tile that doesn't end on a batch close ends with an empty span (prim, row, mask 0) w/ `eot`.
- The model's `mdl_isp_flush` (the cp pinning a state slot) has no input here; the block stream has no flush
  word yet (RTL.md 4.3). Open.
- The block stream's tile field is 9 bits: ty 16 (efb lines 512 - 527) doesn't fit. Open, RTL.md 4.3.
- Prim ids are the stream's 6 bits (the model's index mod 64).
