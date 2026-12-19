# tex_l1 (r0, RTL.md 6.5)

The texture L1: `fpga/rtl/tex_l1/crl_tex_l1*.sv`, bench `fpga/sim/tex_l1/`, synth result
`fpga/synth/results/tex_l1.txt`. After polly2-rtl `polly2-core/rtl/tsp/tex/tex_fetch4_ob.sv` (the request queue
that issues misses at once and serves hits behind them, its pre-cache FIFO's last-push forward) and
`tex_cache_4p_1c.sv`. The design is rebuilt around a tag pass that runs ahead of the data: tags resolve at entry,
and the data banks are written at the queue head.

## Ports

| Port | Dir | What |
| --- | --- | --- |
| `guest_top`, `guest_fwd`, `tmem_base` | in | DDR3 layout (COMMANDS.md 3.3, 10.1): RAM line L at `guest_top - 32 - 32 L` (byte reversed) or `guest_top + 32 L` (`guest_fwd`); TMEM at `tmem_base + 32 (L & 0x7FFF)` |
| `t_v` / `t_rdy` | in / out | a tap word (RTL.md 4.7): `PX` pixels x 4 taps |
| `t_tv[NS]` | in | tap valid, slot `pixel * 4 + tap` |
| `t_tm`, `t_keep`, `t_two`, `t_fmt` | in | TMEM taps, the map's keep, RGBA8 (two lines), format |
| `t_a[NS][21]`, `t_a2[NS][21]` | in | the line (pa >> 5 or TMEM offset >> 5), RGBA8's second line |
| `t_n[NS][6]`, `t_pl[PLW]` | in | the texel's place in its block (picks the group with `fmt`), payload passed through |
| `inv_v` / `inv_rdy`, `inv_kind[3]`, `inv_lo`, `inv_hi` | in / out | `mdl_tc_drop`'s kinds: 0 RAM, 1 TMEM, 2 all, 3 RAM `[lo, hi)` (drop, or stale when keep), 4 the stale lines |
| `idle` | out | nothing in flight (a copy waits for it before writing memory) |
| `m_rd`, `m_a[32]`, `m_n[8]` / `m_wait`, `m_rv`, `m_rd_d[128]` | out / in | the memory master (RTL.md 4.9): 2-beat bursts, in order |
| `o_v` / `o_rdy` | out / in | a word a pass |
| `o_d[NS][64]` | out | each tap's 8-byte group, DDR3 byte order (byte j at bits 8j); untapped slots hold old data |
| `o_hi` | out | RGBA8: the a2 word (each RGBA8 tap word comes out twice) |
| `o_tv`, `o_tm`, `o_two`, `o_keep`, `o_fmt`, `o_n`, `o_pl` | out | the tap word's fields |

Group of a tap: 4-bit formats `n >> 4`, 8-bit and IA4 `n >> 3`, CMPR `{n[5], n[2]}`, else `n >> 2`. In a
byte-reversed RAM line the group taken is `3 - g`, its bytes reversed; tex_filt swaps them back.

Params: `PX` 2, `PLW` 64, `KB` 32, `WAYS` 2, `BANKS` 8, `NFILL` 4, `QD` 32.

## Structure

- **tag** (`crl_tex_l1_tag`): W (the word, line equality and per-slot tag bank one hot computed on input) -> pass
  (RGBA8: a then a2) and dedup (leaders, group leaders) -> P (pending leaders, the next round's bank picks, line
  count and last flag registered) -> a round, one leader per tag bank -> tag read (4 banks of 128 x 33, a word
  `{mru, way1, way0}`, a way `{v, tag, keep, stale}`) -> T1 (compare, LRU victim with an empty way first, write back
  with a one-deep forward) -> M (misses to the fill ring, the queue entry). Credits are counters: `cr` reserves a
  fill slot a line at issue and gets the hits back at M, so a committed round never fails; `qn` counts queue words.
  Invalidates: kinds 0 1 2 4 walk the 128 bank words (all 4 banks at once); kind 3 runs the range's lines through
  the pipeline as lookups, 4 lines a clock.
- **fill** (`crl_tex_l1_fill`): a ring of `NFILL` slots, all in order (alloc, issue, return, free); one adder for
  the address; returned beats go to a 128-bit line buffer (an M10K).
- **queue**: `crl_tex_l1_fifo`, an M10K show-ahead FIFO of rounds (no forward: the head is the RAM's read
  register). The payload FIFO holds the non-address fields of each tap word.
- **data** (`crl_tex_l1_data`): H decodes the head entry (bank one hot, the group leaders before each slot's own in
  its bank), its fills are written first (3 clocks a line, beat k to the two banks of groups `{k, 0}` and `{k, 1}`),
  then reads: per data bank a clock, the first unread group leader. 8 banks of 512 x 64 (4 M10K each); group g of
  the line in set s, way w at bank `{g[1] ^ s[1], g[0], s[0]}`, word `{s[8:1], w}`. A bank's read register holds
  while its data waits, and the output register O is the only copy.

## Latency and throughput

- Hit latency 9 clocks from the accept to the output word (bench minimum: W, P, tag read, T1, M, queue write, H
  load, bank read, O). Spec says about 4. The extra stages are the dedup register, the tag read, M, the M10K queue
  with no forward, and H, each added to cut a stage's depth.
- Hits: one pass a clock when the pass's distinct lines are in distinct tag banks and its groups in distinct data
  banks. cube_tex's trace (RGBA8, two passes a word) runs 615676 passes in 616324 clocks with no output stall.
- Misses: up to `NFILL` lines in flight, and hits behind them keep flowing through the `QD`-round queue. On the
  bench's DDR3 model (20-200 clock latency, 20 % wait), `NFILL` 8 cut 3D_sample3's trace from 2.99 M to 1.67 M
  clocks and 16 to 1.39 M; the default stays at the spec's 4.

## Area (yosys + nextpnr-mistral, `fpga/synth/results/tex_l1.txt`)

| Config | ALM est | FF | M10K | DSP | LUT levels | nextpnr fmax |
| --- | --- | --- | --- | --- | --- | --- |
| PX 2 (default) | 3321 | 2510 | 48 | 0 | 11.0 | 48.6 MHz, routed |
| PX 1 | 1863 | 1580 | 45 | 0 | 11.0 | not routed |

The default is 721 ALM (28 %) over the 2,600 ALM budget. The cause is the output crossbar the 4.7 interface implies: 8 slots x
64 bits, each an 8:1 choice of the data banks, about 1,000 ALM on its own. The tag front also costs about 1,300
ALM, for 8 slots of 2 x 21-bit lines, the 28-pair dedup and per-bank round picks. `PX` 1 (4 taps a clock) fits.
M10K: data 32, tags 4, queue 4, payload 4, line buffer 4 = 48 (the budget's 52).

Timing misses the RTL.md 3.5 targets (8 levels, 80 MHz):

- **LUT levels:** 11 (depth.py). ABC maps the tag compare (13 bits, RAM word and forwarded word side by side)
  and the 8-slot pick reductions as serial LUT chains. Rewriting the RTL into flat reductions and moving logic
  into new stages (M, H, registered picks and credits) took it from 19 to 10-11.
- **fmax:** nextpnr-mistral's approximate model gave 44.7-74.4 MHz across the last revisions, 48.6 MHz on the
  saved run. The worst paths have 3-4 LUT levels and 15-18 ns of routing. The causes are congestion (the router
  needs about 1,150 iterations) and high-fanout enables: `o_rdy` -> `cap_ok` -> `rd_go` -> the H load (about 200
  flops) and the bank read registers. Next steps are a registered `o_rdy` (an output skid, +512 FF) and enable
  duplication.

## Tests

- `tex_l1_s1..s4` (unit): 30000 random tap words per seed (sliding footprints, strides, RGBA8, TMEM, regions that
  alias tag index and TMEM bits, random keep), random invalidates of every kind, copies (drain, scribble, kind 3,
  sometimes 4), TMEM loads, CPU writes with kind 0, `guest_fwd` toggles with kind 2. A C DDR3 model (random
  latency 20-200, waits, beat gaps). Every group is checked against the reference: an `mdl` with a 32 KB 2-way
  cache calling `mdl_tex_line` (`line_rd`) per pass. Also checked: fill order (window 2 x NS), output fields and
  order, at most `NFILL` fills in flight, and a deadlock watchdog. Output stall 25 / 0 / 60 / 90 %.
- `tex_l1_cube_tex` (full): records cube_tex's taps from the model's span loop and its invalidates (diffing the
  model's cache around each command), then runs them through the DUT. It checks every group and requires a hit
  rate within 3 % of the model's (both 100.00 %). By hand: fbo 97.21 / 97.21, 3D_sample3 97.90 / 97.90, 240p
  99.99 / 99.99, gl2gears 100 / 100.

Planted bugs (each caught by both bench seeds):

| # | Bug | Failures (seed 1 / 2) |
| --- | --- | --- |
| 1 | tag compare ignores the top 2 tag bits | 37313 / 33143 |
| 2 | fill beat halves swapped | 21367 / 37597 |
| 3 | reads before the entry's fills are written | 25 / 25 |
| 4 | tag write forward removed | 37157 / 21 |
| 5 | LRU victim inverted | 22 / 37223 |
| 6 | a refill keeps the old stale bit | 37390 / 21098 |
| 7 | the credit refund ignores the misses (ring overrun) | 333 / 314 |
| 8 | a range invalidate drops kept lines | 21500 / 21 |
| 9 | the one-round flag's bank test misses `pg[1] ^ set[1]` | 14982 / 22 |
| 10 | done ignores the groups left in a bank | 8293 / 23 |
