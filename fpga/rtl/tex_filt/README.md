# tex_filt: texel decode, TLUT, bilinear and mip blend (r0, RTL.md 6.6)

`crl_tex_filt` turns texel groups (from tex_l1) into texel words (to the TEV): every texture format, the
palettes, the bilinear filter and the 5-bit mip blend, `PIPES` pixels a clock. It is bit exact with
`mdl_tex_sample` (`fpga/model/mdl_tex.cpp`) for the groups that tex_l1 returns: `mdl_tex_dec` a tap,
`mdl_tex_lerp` in the order of `texel()` a pixel, then the mip blend.

## Files

| File | What |
|---|---|
| `crl_tex_filt.sv` | top: input register and the CI / mip split, TLUT state and addresses, RGBA8's AR halfwords, stages S1-S2, mip M1-M3, output |
| `crl_tex_filt_pkg.sv` | formats, the expansions (x4 x5 x6 x3, c565, c5a3), the logic products `lm6` / `lm5` |
| `crl_tex_filt_dec.sv` | S1 of a tap: lane muxes (nibble, byte, halfword) w/ the GUEST_FWD 0 byte reversal, line_4b, CMPR's c0 c1, index, compare, sums |
| `crl_tex_filt_dec2.sv` | S2 of a tap: the expander's kind, the palette entry (TLUT format 3 nibble / byte by parity), one expander, RGBA8, CMPR's colours |
| `crl_tex_filt_tlut.sv` | the TLUT: 4096 x 16, `TLUT_COPIES` copies of `TLUT_PORTS` read ports |
| `crl_tex_filt_bil.sv` | the bilinear of one pixel, 5 stages: row differences, row products, row sums and the column difference, column product, column sum |

After polly2-rtl `tsp/tex/tex_decode.sv` (the palette address goes straight into the RAM's address register)
and `tex_filter.sv` (sub, product, add in stages of their own).

## Ports

- **State** (RTL.md 4.2): `bp_v`, `bp_slot`, `bp_d`. Only BP_TX_TLUT (0x98-0x9B, 0xB8-0xBB) is kept: per slot
  and map, the base (bits 0-7; bits 8-9 alias, r0 has 4096 entries) and the TLUT format (bits 10-11), in MLAB.
  `guest_fwd`: CTRL's GUEST_FWD (COMMANDS.md 3.3), static while anything is in flight.
- **TLUT load**: `tl_we`, `tl_a` (the palette's TMEM line `& 0xFFF`), `tl_d`. Loads and sampling never overlap
  (the cp's barrier).
- **In** (texel groups, RTL.md 4.7): tex_l1's output word, a word a clock, `i_rdy` a flop. Per tap (pipe p, tap
  j at `4p + j`; taps in the order (x0, y0), (x1, y0), (x0, y1), (x1, y1), nearest: tap 0 only) `i_g`, the 8-byte
  group of the texel's line as tex_l1 returns it (byte j in bits 8j..8j+7; a guest RAM group with `guest_fwd` 0
  has its bytes reversed, tex_filt swaps them back; TMEM groups are in guest order; the byte select of each tap with
  that swap in it, `s0_bs`, is registered with the word), and `i_n`, the texel's index
  in its block (bx, by, CMPR's sub-block place and the palette parity come from it). `i_fmt`, `i_tm` (a TMEM map:
  line_4b for I4, CI4, CMPR), `i_hi` (RGBA8 comes as two words with the same payload: 0 the AR groups, 1 the GB
  groups; the AR word's halfwords wait in S1). The payload (tex_l1's `pl`, 45 bits at 2 pipes): `i_slot`, `i_map`,
  `i_ok` (0: the level is outside RAM, texels 0), `i_lin`, `i_k` (the level, 0: l0, 1: l1), `i_f` (mip
  fraction, 0: no blend), `i_last` (the request's last word), `i_ind` (an indirect fetch); per pipe `i_pv`,
  `i_pi` (pixel 0-3), `i_fu`, `i_fv`. A pixel's k = 1 word comes after its k = 0 word; one level and one k a word.
- **Out**: `o_v`, `o_ind`, `o_d` (4 pixels of {a, b, g, r}, r low; pixels without a word are 0), and `itx_v`,
  `itx_d` (indirect requests only: 4 pixels of {a, b, g}, a in bits 23-16 of each 24, the pixel's top 24 bits of
  `o_d`; `ind_px`'s it[3], it[2], it[1] as tex_addr reads them). With `FLG` 0 itx is the output register's (same
  clock as `o_v`); with an output FIFO it leaves when the word enters the FIFO.

## Throughput, latency, parameters

- `PIPES` 2: 2 pixels a clock (8 taps), bilinear or nearest, every format; RGBA8 takes two words (tex_l1 sends
  them). `PIPES` 1 is 1 pixel a clock.
- `MIPL` 1 (default): one mip blend lane. A mip word (k = 1, f != 0) with two pixels is split at S0, one pipe a
  clock (as CI), so trilinear runs at 2/3 pixel a clock (its l0 words still 2 a clock); Rayman 3 samples no
  trilinear (CACHES.md). `MIPL` = `PIPES`: a lane a pipe, 1 trilinear pixel a clock, 213 ALMs more.
- `TLUT_COPIES` 4, `TLUT_PORTS` 1 (default): 4 reads a clock, so a bilinear CI4 / CI8 word with two pixels takes
  2 clocks (one pipe a clock; `i_rdy` holds the word). Rayman 3 samples no CI texture (CACHES.md). `TLUT_PORTS`
  2 is the true dual port TLUT of the plan (8 reads, CI at full rate), written as Quartus' single clock true dual
  port template; one M10K a 512 x 16 in Quartus is expected but not checked (no Quartus run here), yosys (simple
  dual port M10K only) makes two, so the flow counts 64 M10K for it. `TLUT_COPIES` x `TLUT_PORTS` must be at least
  4 and at least `PIPES`: an elaboration error otherwise (`tex_filt_c2_lint`).
- Latency 10: `o_v` 10 clocks after the clock that takes the request's last word (RTL.md 6.6 said about 5: the
  decode is 2 stages, the bilinear 5, the mip blend 3). No stall inside the pipe.
- `FLG` 0 (default): no output FIFO, `o_rdy` is not looked at; the TEV's texel FIFO and tex_addr's credits are the
  flow control (RTL.md 4.7). `FLG` n > 0: a 2^n word output FIFO, `i_rdy` reserves a word for each request in
  flight, so `o_rdy` back pressure stops the input (a bench and standalone option; n = 4 is 4 M10K in yosys).

## r0 limits (not bit exact with the model)

- CI14X2 is not supported (texels 0).
- The TLUT is a RAM of its own, 4096 entries, written only by TLUT_LOAD (`tl_we`). The model reads palettes out of
  TMEM's upper half (`ctlut`: 16384 lines, word (x & 1) x 3 + (y & 1) x 12 of a line, which TLUT_LOAD fills with
  16 copies of the entry). So the RTL differs from the model when (a) a PRELOAD writes TMEM's palette half (its
  destination wraps at 1 MB into 0x80000+; the model then sees the preloaded bytes, the RTL the last TLUT_LOAD),
  (b) palette lines 4096 and up are used (a TLUT_LOAD of up to 16384 entries: the RTL aliases every 4096), or
  (c) the 16 copies of a line differ (only (a) can do that). Retail games load palettes with TLUT_LOAD into the
  first 4096 entries; the bench writes the TLUT the same way.

## Area and timing (`fpga/synth/results/tex_filt.txt`)

| | ALM est. | FF | M10K | DSP | levels | nextpnr fmax |
|---|---|---|---|---|---|---|
| default (`PIPES` 2, `MIPL` 1) | 3,896 | 3,560 | 32 | 0 | 8.0 | 89.2 MHz (approximate model) |
| budget | 3,400 | | 34 | 0 | 8 | 80 |
| `MIPL` 2 | 4,109 | 3,736 | 32 | 0 | 8.0 | |
| `PIPES` 1 | 2,014 | 1,990 | 32 | 0 | 8.0 | |
| `TLUT_PORTS` 2 | 3,896 | 3,576 | 64 (32 expected in Quartus) | 0 | 8.0 | |
| default w/o the GUEST_FWD swap (measured, not a build) | 3,675 | | 32 | 0 | | |

**Over budget by 496 estimated ALMs (14.6%): an owner decision.** With the plan's other budgets the total is
35,996 = 85.9% of 41,910, over the ~85% line. What moved since the first build (3,948): tex_l1's word shape (one
group a tap, RGBA8 as two words, n without bx / by) -177, one mip lane (`MIPL` 1) -96, the GUEST_FWD 0 byte swap
(COMMANDS.md 3.3, which the first build did not do) +221. Where the rest goes (submodules alone): a tap's decode is
160 (S1) + 176 (S2), 8 taps about 2,700, of which CMPR's compare, sums and interpolation are about 80 a tap (CMPR
is 59% of Rayman 3's samples, so it stays full rate) and the swap about 28; a pixel's bilinear is 568 (12
products of 9 x 6 in logic), 2 pipes 1,136; the mip lane, the TLUT addresses and the control about 250. The
estimate over-counts logic products about 2.5x (RTL.md 9.2) and 28 of them are here; CMPR's sums are 3-input adds
that the estimate counts as two carry chains.

Options, measured:
- Swap guest RAM lines once, at tex_l1's line fill (a 128-bit 2:1 mux on the fill beat, about 64-100 estimated
  ALMs in tex_l1) instead of in every tap here: -221 here, about -130 net. tex_l1 then returns every group in guest
  order and `guest_fwd` leaves tex_filt. This changes RTL.md 6.5 (tex_l1 stores lines as in DDR3).
- Move budget from another module (or the board reserve) to tex_filt.
- `PIPES` 1 (2,014; half the rate, CACHES.md 10's 2 pixels a clock is not met).

The deepest stages are 8.0 levels: the products (B2, B4, M2, with 3d computed a stage before) and S1's TLUT
address. nextpnr-mistral's fmax moved between 81.7 and 89.4 MHz over small netlist changes (one seed). No number
here is a Quartus one.

## Tests (`fpga/sim/tex_filt`, ctest labels unit;fpga;sim)

- `tex_filt` (20,000 rounds, 25% stalls), `tex_filt_nostall`, `tex_filt_tdp` (`TLUT_PORTS` 2), `tex_filt_p1`
  (`PIPES` 1), `tex_filt_fifo` (`FLG` 4, 40% back pressure on `o_rdy`), `tex_filt_m2` (`MIPL` 2), and the `_lint`
  of each (with its parameters); `tex_filt_tap` (2,000,000 taps through `tb_tex_filt_tap`, the decode alone);
  `tex_filt_c2_lint` (`TLUT_COPIES` 2 must not elaborate).
- **tap** (`tex_filt_tap`): `crl_tex_filt_dec` + `crl_tex_filt_dec2` a tap at a time against `mdl_tex_dec`:
  random lines, every format (bad ones too), TMEM or RAM, RAM groups reversed or not, every texel place, TLUT
  formats, the palette entry at the index the RTL reads, levels outside RAM.
- **dec rounds:** random 32-byte lines, every format (bad ones too), TMEM or RAM, random texel places, TLUT
  formats and contents, random weights (0 and 63 often), mip fractions (31 often), levels outside RAM: every tap
  through `mdl_tex_dec`, every pixel through `mdl_tex_lerp` (rows, column, mip).
- **map rounds:** random maps from random TEX words (as `mdl_fuzz`'s texture rounds) over random RAM and TMEM,
  random quads over a wide LOD range; the bench is tex_addr + tex_l1 (`mdl_tex_pick`, `lin_pos` / `lin_next`,
  `wrap` / `wrap1`, `mdl_tex_addr`, the line bytes) and every request is compared with `mdl_tex_sample`.
- Words in tex_l1's shapes: 2 pixels a word or 1, either pipe, levels k-major or pixel-major, empty requests, RGBA8
  as two words, guest RAM groups byte reversed (`guest_fwd` 0) in half the rounds, junk in unused taps and in
  nearest's taps 1-3 and weights. Indirect requests are checked on `itx` in their own order. The TLUT, the state
  words and `guest_fwd` change between rounds (with junk BP words between).
- Every output word is compared in order; random input gaps (and output back pressure with the FIFO) never change
  a bit; after the last round 64 more clocks must bring nothing (no `o_v`, no `itx_v`) and every itx must have
  come.
- Planted bugs, each one alone, all caught (300 rounds unless said): reversal ignores TMEM: 892 failures; no
  reversal: 1,492; CMPR colour bytes not reversed: 173 (tap: 5,015 of 200,000); itx in the old {g, b, a} order:
  459; `i_rdy` ignoring the CI split: 764; RGBA8 without the AR halfwords: 467; no mip split with `MIPL` 1: 575.
  Earlier (2,000 rounds): x5 rounding (`v[3:1]`): 10,127; CMPR `c0 >= c1`: 168; lerp sign (3d zero extended):
  12,853; lerp sign (d zero extended): 12,297; TMEM nibble order: 2,121; mip keeps level 1 instead of 0: 12,888;
  TLUT format 3 CI8 parity: 501; CI split marks the first half last: 23,106.
