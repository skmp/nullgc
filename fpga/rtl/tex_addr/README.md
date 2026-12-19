# tex_addr: fetch plan, indirect chain, LOD, wrap and texel lines (r0, RTL.md 6.4)

`crl_tex_addr` turns the quads' texture coordinates (from tsp_att) into tap words (to tex_l1): every request of
the state's fetch plan in order, and for each the LOD, the levels, the filter and, per pixel and tap, the wrapped
texel and its line addresses. It is bit exact with the model: the requests are `mdl_tev_shade`'s sampler calls
(`tev_fetch_plan`'s order, `ind_px`'s chain, `fpga/model/mdl_tev.cpp`), the taps `mdl_tex_pick`, `lin_pos` /
`lin_next`, `wrap` / `wrap1` and `mdl_tex_addr` as `texel()` uses them, the map state and level table
`mdl_tex_setup` (`fpga/model/mdl_tex.cpp`).

## Files

| File | What |
|---|---|
| `crl_tex_addr.sv` | top: the map records, the request's R stages (rho, max, leading one, lod, pick, level read), E (the words), the pixel stages' contexts by tag, P |
| `crl_tex_addr_pkg.sv` | the level, map, tap and tap word types; block shapes, good formats |
| `crl_tex_addr_st.sv` | the state slots: BP words into MLABs (GENMODE, IND_*, TEV_ORDER, the TEX words of 8 maps, FIELD_MODE), dirty maps, the level table (2 x M10K, even / odd levels) |
| `crl_tex_addr_lvl.sv` | the level builder (`mdl_tex_setup`): a dirty map's record and levels, in the background, 14 clocks a level |
| `crl_tex_addr_plan.sv` | the coordinate buffer (2 quads), the step generator, the walker (credits, the itx ring, trivial steps, the chain) |
| `crl_tex_addr_ind.sv` | one component of `ind_px` a clock: offsets, matrix row (3 products 11 x 9 in logic) or dynamic matrix, scale, wrap, add previous; an indirect fetch's `tc >> scale` in the same shifter |
| `crl_tex_addr_px.sv` | one pipe's pixel, 5 stages: A lin_pos / lin_next / nearest at the level, B wrap / wrap1, C block row x blocks a row (8 x 9 in logic), D the 4 block indices, E the lines |

After polly2-rtl `polly2-core/rtl/tsp/tex/tex_addr_pp.sv` (the address in pipelined pieces: the product, then
the adds) and `tex_uvmap.sv`.

## Ports

- **State** (RTL.md 4.2): `bp_v`, `bp_h` (header words are ignored), `bp_slot`, `bp_d`. Kept per slot: GENMODE
  (stages, indirect stages), IND_MTX, IND_CMD, IND_SCALE0/1, IND_REF, TEV_ORDER, FIELD_MODE bit 0, and the TEX
  words MODE0/1, IMAGE0-3 of the 8 maps (TLUT is tex_filt's). A TEX word marks its map dirty; the builder makes its
  record and levels again and the map's requests wait meanwhile. A slot is loaded only when none of its quads is in
  flight (the cp's rule; the bench keeps it).
- **Coordinates** (RTL.md 4.7): `cd_v` / `cd_rdy`, `cd_tc` (pixel p, s / t c at bits 25 (2p + c)), `cd_i`,
  `cd_last`, `cd_prim`, `cd_slot`, `cd_sm`. Coordinates not sent are 0.
- **Indirect texels**: `itx_v`, `itx_d` (pixel i in bits 24i.., {a, b, g}: `it[3]`, `it[2]`, `it[1]`), in the order
  of the indirect requests, never blocked (an indirect request takes its place in the 8-entry ring).
- **Credits**: `cr_v`, a word of the TEV's texel FIFO freed. `CREDITS` (32) at reset; every request takes one.
- **Taps**: `tp_v` / `tp_rdy`, `tp_c` (the word: `slot`, `mi`, `ind`, `last`, `k`, `lv`, `ok` (the map and the
  level are good), `lin`, `f`, `fmt`, `tm`, `two`, `keep`), `tp_p[i]` a pipe (`pv` the pixel is in the mask, `px`,
  `fu`, `fv`, 4 taps of `la`, `la2`, `n`, `bx`, `by`, in the order (x0 y0) (x1 y0) (x0 y1) (x1 y1); nearest: tap 0).
  A request's words: pixel groups (`px` = g `PIPES` + i) with a mask bit, each level `l0` then (trilinear) `l0 + 1`;
  a bad map (format) makes one word with `ok` 0 and no `pv`, `f` 0. `la2` is meaningful for RGBA8 and TMEM maps.

## Throughput, latency, parameters

- `PIPES` 2: a pixel a pipe a clock; a request of 4 covered pixels is 2 words bilinear or nearest, 4 trilinear.
  `PIPES` 1 works (`tex_addr_p1`).
- Requests: a step whose coordinate is its `tc` (IND_CMD offset, wrap and add previous 0) or an indirect fetch
  without a scale is one clock for all 4 pixels; its request leaves through one register, so a request every 2
  clocks (as fast as the pipes take a bilinear one). Other stages run the chain a component a clock through
  `crl_tex_addr_ind` (8 clocks, 5 to drain): 13 clocks a stage, about 3 clocks a pixel (RTL.md 6.4 asks a pixel a
  clock; the area did not allow 2 components a clock). A dependent stage waits for its indirect texel.
- Latency: 12 clocks from a request to its first tap word. The step generator reads a quad's slot state a clock
  before its first step, then a step a clock, 2 steps ahead of the walker.
- The level builder: 14 clocks a level and 5 a map (a map of 11 levels: about 160 clocks); a request of a dirty
  map waits.
- `CREDITS` 32, `RAM_SZ` 24 MB (`mdl_ram_ok`'s ram).

## Area and timing (`fpga/synth/results/tex_addr.txt`)

Yosys 0.52 (synth.sh, ALM estimate per RTL.md 9) and nextpnr-mistral (`--pnr`, an approximate timing model):

| | ALM | FF | M10K | MLAB cells | DSP |
|---|---|---|---|---|---|
| `crl_tex_addr` | 3,796 | 2,816 | 4 | 1,020 | 0 |
| budget (RTL.md 6.4, incl. the indirect chain's 700 from tev) | 2,800 | | 4 | | 0 |

**Over budget by about 1,000 ALM (36%).** By block, each synthesized alone: `crl_tex_addr_st` 631 (the
level builder `crl_tex_addr_lvl` 375 of it; 4 M10K, 306 MLAB cells), `crl_tex_addr_plan` 1,163 (the chain
`crl_tex_addr_ind` 551 of it: 3 11 x 9 products, shifter; 302 MLAB cells), `crl_tex_addr_px` 482 a pipe (x 2),
the top about 1,040 (R stages, E, P, the request contexts by tag: about 400 MLAB cells). The MLABs are half an
ALM a 32 x 1 cell in the estimate, about 510 ALM of the total. Ways down, not taken in r0: the 3 matrix
products as one shared product over 3 clocks (about 250 ALM, the chain 3x slower), `la2` (RGBA8 / TMEM second
line) made in tex_l1 from `la` (about 150), the coordinate MLAB 2 quads deep to 1 (about 100), `PIPES` 1 (about
600, half the throughput).

Timing: 80.7 MHz (100 MHz is the goal; RTL.md asks 80 for r0), 10 LUT levels on the longest path (yosys
depth.py); the 3-way sum of the matrix row and the request contexts' MLAB reads are the slow paths. Stages
over 8 levels: the X2 products (11 x 9 in logic) and px stage C (8 x 9).

## Tests (`fpga/sim/tex_addr`, ctest labels unit;fpga;sim)

- `tex_addr` (20,000 quads, 25% stalls), `tex_addr_nostall`, `tex_addr_stall` (60%), `tex_addr_p1` (`PIPES` 1),
  `tex_addr_cr20` (`CREDITS` 20, `TEV_FETCH_MAX`), and the `_lint` of each.
- State: random slots loaded through the state port, the whole slot the first time, then the TEV words, some maps
  or all, with header words and words for other units between. TEX words as `mdl_fuzz`'s texture rounds (every
  format, bad ones too, sizes non-2^n and 1024, wraps, filters, mips, LOD bias, min > max lod, levels outside RAM,
  TMEM maps, cache region bits); TEV / indirect words as its TEV rounds (stages, indirect stages up to 5, IND_CMD
  0 or simple often, the matrix exponents games use, the largest sums), FIELD_MODE.
- Quads: 1-8 coordinates (smooth quads over a wide LOD range, LOD's end, random as fuzz_tev, extremes, small),
  masks 0-15. Every quad runs through `mdl_tev_shade` with a recording sampler that returns random indirect
  texels: its calls are the requests, compared as the DUT makes them (map, slot, indirect, mask, 4 x 2
  coordinates); the same texels go back on `itx`, late and in order. Every tap word is compared with
  `mdl_tex_pick`, `lin_pos` / `lin_next`, `wrap` / `wrap1`, `mdl_tex_addr` (level, `ok`, filter, `f`, format,
  `keep`, weights, every tap's lines, `n`, `bx`, `by`).
- Random gaps on the coordinates, random back pressure on the taps; credits come back late, sometimes held for
  hundreds of clocks.
- Planted bugs, each alone (3,000 quads, seed 11), all caught:

| Bug | Failures |
|---|---|
| clamp: the + 1 after the saturation (`wrap1` clamp of i >= m) | 10,510 |
| mirror: the flip bit from n - 1 instead of n | 1,134 |
| rho: \|d\| as -d instead of ~d (LOD rounding) | 84 |
| `lin_next` mirror half: - 64 instead of - 63 | 368 |
| IND_CMD wrap one bit wider | 2,514 |
| chained level at the base from top2 instead of top2 + 1 | 987 |
| min lod wins over max (min > max) | 1,873 |
| level builder product a bit short (8 steps of 9) | 50 |
| dependent stage w/o its indirect texel (arrived one early) | 534 |
| second row's block product w/o the + 1 of its negation | 219 |
