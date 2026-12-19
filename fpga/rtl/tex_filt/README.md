# tex_filt: texel decode, TLUT, bilinear and mip blend (r0, RTL.md 6.6)

`crl_tex_filt` turns texel groups (from tex_l1) into texel words (to the TEV): every texture format, the
palettes, the bilinear filter and the 5-bit mip blend, `PIPES` pixels a clock. It is bit exact with
`mdl_tex_sample` (`fpga/model/mdl_tex.cpp`) for the groups that tex_l1 returns: `mdl_tex_dec` a tap,
`mdl_tex_lerp` in the order of `texel()` a pixel, then the mip blend.

## Files

| File | What |
|---|---|
| `crl_tex_filt.sv` | top: input register and the CI split, TLUT state and addresses, stages S1-S2, mip M1-M3, output |
| `crl_tex_filt_pkg.sv` | formats, the expansions (x4 x5 x6 x3, c565, c5a3), the logic products `lm6` / `lm5` |
| `crl_tex_filt_dec.sv` | S1 of a tap: lane muxes (nibble, byte, halfword, RGBA8's GB), line_4b, CMPR's c0 c1, index, compare, sums |
| `crl_tex_filt_dec2.sv` | S2 of a tap: the palette entry (TLUT format 3 nibble / byte by parity), one expander, CMPR's colours |
| `crl_tex_filt_tlut.sv` | the TLUT: 4096 x 16, `TLUT_COPIES` copies of `TLUT_PORTS` read ports |
| `crl_tex_filt_bil.sv` | the bilinear of one pixel, 5 stages: row differences, row products, row sums and the column difference, column product, column sum |

After polly2-rtl `tsp/tex/tex_decode.sv` (the palette address goes straight into the RAM's address register)
and `tex_filter.sv` (sub, product, add in stages of their own).

## Ports

- **State** (RTL.md 4.2): `bp_v`, `bp_slot`, `bp_d`. Only BP_TX_TLUT (0x98-0x9B, 0xB8-0xBB) is kept: per slot
  and map, the base (bits 0-7; bits 8-9 alias, r0 has 4096 entries) and the TLUT format (bits 10-11), in MLAB.
- **TLUT load**: `tl_we`, `tl_a` (the palette's TMEM line `& 0xFFF`), `tl_d`. Loads and sampling never overlap
  (the cp's barrier).
- **In** (texel groups, RTL.md 4.7), a word a clock: `i_slot`, `i_map`, `i_fmt`, `i_tm` (a TMEM map: line_4b for
  I4, CI4, CMPR), `i_ok` (0: the level is outside RAM, texels 0), `i_lin`, `i_k` (the level, 0: l0, 1: l1),
  `i_f` (mip fraction, 0: no blend), `i_last` (the request's last word), `i_ind` (an indirect fetch); per pipe
  `i_pv`, `i_pi` (pixel 0-3), `i_fu`, `i_fv`; per tap (pipe p, tap t at `4p + t`; taps in the order
  (x0, y0), (x1, y0), (x0, y1), (x1, y1), nearest: tap 0 only) `i_g0` (the 8-byte group of the texel's line, byte
  j in bits 8j..8j+7, guest order), `i_g1` (RGBA8: the same group of the GB line), `i_n`, `i_bx`, `i_by`. A
  pixel's k = 1 word comes after its k = 0 word; one level and one k a word.
- **Out**: `o_v`, `o_ind`, `o_d` (4 pixels of {a, b, g, r}, r low; pixels without a word are 0), and `itx_v`,
  `itx_d` (indirect requests only, the same clock: a, b, g of each pixel in 24 bits, a low).

## Throughput, latency, parameters

- `PIPES` 2: 2 pixels a clock (8 taps), bilinear or nearest, every format but CI; a trilinear pixel takes its two
  words, so 1 pixel a clock. `PIPES` 1 is 1 pixel a clock.
- `TLUT_COPIES` 4, `TLUT_PORTS` 1 (default): 4 reads a clock, so a bilinear CI4 / CI8 word with two pixels takes
  2 clocks (one pipe a clock; `i_rdy` holds the word). Rayman 3 samples no CI texture (CACHES.md). `TLUT_PORTS`
  2 is the true dual port TLUT of the plan (8 reads, CI at full rate): one M10K a 512 x 16 in Quartus, two in
  yosys (simple dual port M10K only), so the flow counts 64 M10K for it.
- Latency 10: `o_v` 10 clocks after the clock that takes the request's last word. No stall inside the pipe.
- `FLG` 0 (default): no output FIFO, `o_rdy` is not looked at; the TEV's texel FIFO and tex_addr's credits are the
  flow control (RTL.md 4.7). `FLG` n > 0: a 2^n word output FIFO, `i_rdy` reserves a word for each request in
  flight, so `o_rdy` back pressure stops the input (a bench and standalone option; n = 4 is 4 M10K in yosys).
- r0 limits: CI14X2 is not supported (texels 0); palettes alias every 4096 TMEM lines.

## Area and timing (`fpga/synth/results/tex_filt.txt`)

| | ALM est. | FF | M10K | DSP | levels | nextpnr fmax |
|---|---|---|---|---|---|---|
| default (`PIPES` 2) | 3,948 | 4,018 | 32 | 0 | 8.0 | 81.7 MHz (approximate model) |
| budget | 3,400 | | 34 | 0 | 8 | 80 |
| `PIPES` 1 | 1,906 | 2,132 | 32 | 0 | | |
| `TLUT_PORTS` 2 | 3,879 | 4,016 | 64 (32 in Quartus) | 0 | | |

**Over budget by 548 estimated ALMs (16%).** Where they go (submodules alone): a tap's decode is 156 (S1) +
164 (S2), 8 taps 2,560, of which CMPR's compare, sums and interpolation are about 80 a tap (CMPR is 59% of Rayman
3's samples, so it stays full rate); a pixel's bilinear is 568 (12 products of 9 x 6 in logic), 2 pipes 1,136;
the mip blend (4 products of 9 x 5 a pipe), the TLUT addresses and the control about 250. The plan's figure
counted two polly2 `tex_filter`s and a lighter decode; it did not count CMPR at 8 taps a clock or the mip blend.
Already done: one expander for the texel and palette formats (about -650), radix-4 products without booth (-20% a
product), no output FIFO (-4 M10K, the TEV has it). Options, none taken here: `PIPES` 1 (1,906, half the rate);
one shared mip lane with trilinear words split like CI (about -120, trilinear at 2/3 px a clock; Rayman 3 samples
no trilinear); or pay it from another module's measured saving. The estimate over-counts logic products about
2.5x (RTL.md 9.2) and 32 of them are here.

The deepest stages are 8.0 levels: the products (B2, B4, M2, with 3d computed a stage before) and S1's TLUT
address. nextpnr-mistral's critical path is S2 (the decode of a tap into the bilinear's input register), mostly
routing; its fmax moved between 81.7 and 89.4 MHz over small netlist changes (one seed). No number here is a
Quartus one.

## Tests (`fpga/sim/tex_filt`, ctest labels unit;fpga;sim)

- `tex_filt` (20,000 rounds, 25% stalls), `tex_filt_nostall`, `tex_filt_tdp` (`TLUT_PORTS` 2), `tex_filt_p1`
  (`PIPES` 1), `tex_filt_fifo` (`FLG` 4, 40% back pressure on `o_rdy`), and the `_lint` of each.
- **dec rounds:** random 32-byte lines, every format (bad ones too), TMEM or RAM, random texel places, TLUT
  formats and contents, random weights (0 and 63 often), mip fractions (31 often), levels outside RAM: every tap
  through `mdl_tex_dec`, every pixel through `mdl_tex_lerp` (rows, column, mip).
- **map rounds:** random maps from random TEX words (as `mdl_fuzz`'s texture rounds) over random RAM and TMEM,
  random quads over a wide LOD range; the bench is tex_addr + tex_l1 (`mdl_tex_pick`, `lin_pos` / `lin_next`,
  `wrap` / `wrap1`, `mdl_tex_addr`, the line bytes) and every request is compared with `mdl_tex_sample`.
- Requests in tex_addr's shapes: 2 pixels a word or 1, either pipe, levels k-major or pixel-major, empty requests,
  junk in unused taps and in nearest's taps 1-3 and weights; indirect ones checked on `itx`. The TLUT and the
  state words change between rounds (with junk BP words between). CI14X2 maps are skipped.
- Every output word is compared in order; random input gaps (and output back pressure with the FIFO) never change
  a bit.
- Planted bugs, each one alone, all caught (2,000 rounds): x5 rounding (`v[3:1]`): 10,127 failures; CMPR
  `c0 >= c1`: 168; lerp sign (3d zero extended): 12,853; lerp sign (d zero extended): 12,297; TMEM nibble order:
  2,121; mip keeps level 1 instead of 0: 12,888; TLUT format 3 CI8 parity: 501; CI split marks the first half
  last: 23,106.
