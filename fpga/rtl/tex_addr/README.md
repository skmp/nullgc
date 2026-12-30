# tex_addr: fetch plan, indirect chain, LOD, wrap and texel lines (r0, RTL.md 6.4)

`crl_tex_addr` turns the quads' texture coordinates (from tsp_att) into tap words (to tex_l1): every request of
the state's fetch plan in order, and for each the LOD, the levels, the filter and, per pixel and tap, the wrapped
texel and its line addresses. It is bit exact with the model: the requests are `mdl_tev_shade`'s sampler calls
(`tev_fetch_plan`'s order, `ind_px`'s chain, `fpga/model/mdl_tev.cpp`), the taps `mdl_tex_pick`, `mdl_tex_taps`
(the texels as `texel()` takes them: `lin_pos` / `lin_next`, `wrap` / `wrap1`) and `mdl_tex_addr`, the map state
and level table `mdl_tex_setup` (`fpga/model/mdl_tex.cpp`).

## Files

| File | What |
|---|---|
| `crl_tex_addr.sv` | top: the map records, the request's R stages (rho, max, leading one, lod, pick, level read), E (the words), X (the level shift), the waiting word, the pixel stages' contexts by tag (M10K), P |
| `crl_tex_addr_pkg.sv` | the level, map, tap and tap word types; block shapes, good formats |
| `crl_tex_addr_st.sv` | the state slots: GENMODE, IND_*, TEV_ORDER, FIELD_MODE; the TEX words of 8 maps (one M10K, a word an entry), dirty maps, the level table (2 x M10K, even / odd levels) |
| `crl_tex_addr_lvl.sv` | the level builder (`mdl_tex_setup`): a dirty map's record and levels, in the background, 14 clocks a level, 11 a map |
| `crl_tex_addr_plan.sv` | the coordinate buffer (2 quads, M10K), the step generator, the walker (credits, the itx ring, trivial steps, the chain w/ the next step issued while one drains, the request's copy) |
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
  a bad map (format) makes one word with `ok` 0 and no `pv`, `f` 0. `la2` is the second line of RGBA8 (`two`); for
  other TMEM maps it is the odd bank's line, which nothing reads.
- **To tex_l1** (branch `skmp/rtl-r0-tex_l1`: `t_tv[NS]`, `t_a`, `t_a2`, `t_n`, `t_pl`): the integration makes a
  tap's valid `t_tv[j] = tp_v && pv && ok && (lin || j == 0)`, `t_a = la`, `t_a2 = la2` (read w/ `two`); the
  payload (`tpc_t` 26 bits, per pipe `pv`, `px`, `fu`, `fv` 15 bits) is 56 of its 64 bits.

## Throughput, latency, parameters

- `PIPES` 2: a pixel a pipe a clock; a request of 4 covered pixels is 2 words bilinear or nearest, 4 trilinear.
  `PIPES` 1 works (`tex_addr_p1`).
- Requests: a step whose coordinate is its `tc` (IND_CMD offset, wrap and add previous 0) or an indirect fetch
  without a scale is one clock for all 4 pixels; its request is a copy of the chain's register made the clock
  after, so a request every 2 clocks at most (as fast as the pipes take a bilinear one). Other steps run the chain
  a component a clock through `crl_tex_addr_ind` (8 clocks and a clock to start; the next step's components are
  issued while this one's drain): 9 clocks a step when the next one is ready, 11.3 on average in the bench (a lone
  step drains 6 more, a dependent stage waits for its indirect texel). RTL.md 6.4 asks a pixel a clock (4 clocks a
  step): that is a second chain, about 550 ALM (RTL.md 12).
- Latency: 13 clocks from a request taken to its first tap word. The step generator reads a quad's slot state a
  clock before its first step, then a step a clock, 2 steps ahead of the walker. The TEV's texel FIFO credits
  (`CREDITS`) cover the round trip: the request, these 13 clocks, tex_l1, tex_filt and the TEV's read; at a
  request every 2 clocks, 32 credits keep it full for a round trip of up to 64 clocks.
- The level builder: 14 clocks a level and 11 a map (a map of 11 levels: 165 clocks); a request of a dirty map
  waits, and the map a request waits for is built next (else the lowest dirty one), so it waits for the build
  under way and its own: at most 338 clocks (the bench checks it; it saw 2,154 w/ the lowest first). A slot
  loaded w/ all 8 maps rebuilds all of them (a TEX word is not compared w/ the slot's old one): about 1,300 clocks
  of the builder, behind the requests' own maps (RTL.md 12).
- 16 request tags: at most 14 are in flight (R1-R5, E, X, the word waiting, 6 pixel stages), so the tag guard never binds; it stays.
- `CREDITS` 32, `RAM_SZ` 24 MB (`mdl_ram_ok`'s ram).

## Area and timing (`fpga/synth/results/tex_addr.txt`)

Yosys 0.52 (synth.sh, ALM estimate per RTL.md 9) and nextpnr-mistral (`--pnr`, an approximate timing model):

| | ALM | FF | M10K | MLAB cells | DSP |
|---|---|---|---|---|---|
| `crl_tex_addr` | 3,285 | 3,178 | 29 | 105 | 0 |
| the first build (0482031) | 3,796 | 2,816 | 4 | 1,020 | 0 |
| budget (RTL.md 5, incl. the indirect chain's 700 from tev) | 2,800 | | 29 | | 0 |

**Over budget by 485**; RTL.md 5 has what pays for it. By block (`synth.sh --hier`, each module's own cells; the
flat netlist is a little less): the top 796 (R stages, E, P's 4 level shifters, the contexts),
`crl_tex_addr_plan` 491, the chain `crl_tex_addr_ind` 533 (3 11 x 9 products, the shifter), `crl_tex_addr_px` 477
a pipe (x 2), the level builder `crl_tex_addr_lvl` 383, `crl_tex_addr_st` 142. What came off the first build: the
small memories read a clock ahead from M10K instead of MLAB (the request coordinates by tag, the pixel stages'
contexts, the coordinate buffer, the itx ring, the map records' lod fields, IND_CMD, the matrices, the TEX words
as one M10K the builder reads a word a clock): about 450 ALM for 25 M10K, which are at 55% of the device; the rho
operands picked before one subtract; wrap / wrap1 from one a + 1 and a - 1. Ways down, not taken in r0: the 3
matrix products as one shared product over 3 clocks (about 250 ALM, the chain 3x slower), `la2` made in tex_l1
from `la` (about 85, it moves the adders there), `PIPES` 1 (about 500, half the throughput).

Timing: 9 LUT levels at most (`depth.py`; the first build 10). nextpnr-mistral (approximate, RTL.md 9), by placer
seed (`NGC_PNR_SEED`) 1 .. 5: post-place 97.0, 89.2, 82.4, 88.4, 104.7 MHz; routed 76.3 (the result), 35.7, 64.1,
49.2, 37.1. The first build routes at 80.7, 79.2, 79.9 (seeds 1 .. 3; post-place 90 .. 100). The routed worst
paths are detours, not logic: seed 1 9.9 of 13.1 ns in wires, the others one wire of 9 .. 15 ns, the router
taking 222 .. 1,098 iterations to clear a congested spot (seed 1 37, the first build 53 .. 84) at 7% of the
device. The suspect is the 25 new M10Ks' wide ports (the request coordinates by tag are 200 bits). **Open:** the
routed fmax is below the 80 MHz rule in nextpnr's model; a Quartus run decides (RTL.md 9), and if it agrees, the
widest contexts go back to MLAB (a part of the 450 ALMs the M10Ks saved).

Taken off the logic paths here: the rho operands picked by a registered diagonal flag (the plan says the next
request a clock ahead, `rq_nx`; the flags are in an MLAB: Quartus made an M10K of the array and the flag's register,
whose late output was in front of the rho differences), the leading one of the 4 rho values one stage earlier (from their OR), the
dynamic matrix's 19 bit cut dropped (its product always fits: an 11 bit coordinate x an offset of -128 .. 255),
the context reads' next address and the second line's + 1 a stage earlier.

## Tests (`fpga/sim/tex_addr`, ctest labels unit;fpga;sim)

- `tex_addr` (20,000 quads, 25% stalls), `tex_addr_nostall`, `tex_addr_stall` (60%), `tex_addr_p1` (`PIPES` 1),
  `tex_addr_cr20` (`CREDITS` 20, `TEV_FETCH_MAX`), and the `_lint` of each.
- State: random slots loaded through the state port, the whole slot the first time, then the TEV words, some maps
  or all, with header words and words for other units between. TEX words as `mdl_fuzz`'s texture rounds (every
  format, bad ones too, sizes non-2^n and 1024, wraps, filters, mips, LOD bias, min > max lod, levels outside RAM,
  TMEM maps, cache region bits), and 1 in 4: chained mipmaps whose levels wrap past 2^26 w/ the largest cache
  regions (the keep bit's ends), or sizes at the ends w/ levels at RAM's end; TEV / indirect words as its TEV
  rounds (stages, indirect stages up to 5, IND_CMD 0 or simple often, the matrix exponents games use, the largest
  sums), FIELD_MODE.
- Quads: 1-8 coordinates (smooth quads over a wide LOD range, LOD's end, random as fuzz_tev, extremes, small,
  smooth quads around multiples of 2^17 .. 2^24), masks 0-15. Every quad runs through `mdl_tev_shade` with a
  recording sampler that returns random indirect texels: its calls are the requests, compared as the DUT makes
  them (map, slot, indirect, mask, 4 x 2 coordinates); the same texels go back on `itx`, late and in order. Every
  tap word is compared with `mdl_tex_pick`, `mdl_tex_taps`, `mdl_tex_addr` (level, `ok`, filter, `f`, format,
  `keep`, weights, every tap's lines, `n`, `bx`, `by`).
- Rates: a request's wait for its map's levels (at most 338 clocks), the chain's clocks a step (at most 12.5 on
  average, not counting the clocks it stops for a request that can't leave).
- Random gaps on the coordinates, random back pressure on the taps; credits come back late, sometimes held for
  hundreds of clocks.
- Planted bugs, each alone (seed 1; 3,000 quads, or 20,000 where marked), all caught:

| Bug | Failures |
|---|---|
| clamp: the second texel w/o the saturation | 3,046 |
| mirror: the flip bit from n - 1 instead of n | 1,223 |
| rho: \|d\| as -d instead of ~d (LOD rounding) | 113 |
| the level shift: a negative low part read as negative w/o the high part's zero | 22 |
| the level shift: > 1023 w/o the high part | 116 |
| second row's block product w/o the + 1 of its negation | 184 |
| ram's second line: a instead of a + 1 | 1,546 |
| a trivial step before its coordinates are read (M10K) | 4,041 |
| the chain not stopped while a request can't leave | 313 |
| chained level past 2^26: its end not huge (keep) (20,000) | 545 |
| the cache region cap twice as large (20,000) | 240 |
| a level ending at RAM's end taken as outside (20,000) | 116 |
| the base for chained levels <= 3 past top2 + 1 (20,000) | 47 |
| the next step not issued while one drains (20,000) | the chain's rate (1) |
| the dirty map a request waits for not built first (20,000) | the level wait (1,199) |
| the diagonal flag's guard (a request's map being built, `rcw`) removed (20,000) | 955 |
| the rho operands picked by the current request's diagonal flag, not the next's | 1,775 |
| the leading one taken a stage late (R3's rho, not R2's) | 120 |
