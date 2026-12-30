# Verilator bench (fpga/sim)

The bench runs SystemVerilog of the tile engine under Verilator against the golden vectors
([GOLDEN.md](GOLDEN.md)) and the C model ([MODEL.md](MODEL.md)). Its first DUT, `crl_tpe`, is the back end of
the tile engine:

- the command FIFO;
- the tile buffer (colour and z, 1024 x 24 bits each) with its clear, fill and store;
- the pixel engine: depth test, fog blend, blend / logic op, destination alpha, dither, format encode
  and write mask.

The bench proves the whole flow:

- vectors in;
- C model for the stages that have no RTL yet;
- the DUT for the stages that have it;
- the golden checks on what the DUT wrote.

The flow works on every vector we record. Nothing here has been synthesized or run on a board.

## 1. Building and running

The bench is built only when CMake finds Verilator (`find_package(verilator)`; tested with 5.014 at
`/usr/local/bin/verilator` and 5.032 from apt) and only in host builds (not cross builds). Without Verilator,
configure prints
`fpga/sim : verilator not found , the bench is not built` and nothing else changes.

    cmake -S . -B build -DNGC_WERROR=ON && cmake --build build -j8 --target crl_sim
    build/fpga/sim/crl_sim file.ngv [-q] [-v]      # golden vectors through the model + DUT
    build/fpga/sim/crl_sim --fuzz n [--seed n]     # random ops through the DUT vs the model's PE
    ctest --test-dir build -L sim

Make vectors as in GOLDEN.md 1 (`nullGC_headless --gx-inline --gx-golden out.ngv --gx-golden-frames 20:2 ...`).

The verilated C++ and Verilator's runtime are compiled with `-w`, because their warnings are not ours to fix. The
bench's own files keep `-Wall` and `-Werror`. `sim_lint` runs `verilator --lint-only -Wall` on the RTL. Like
polly2-rtl's flags, it turns off only UNUSEDSIGNAL and UNUSEDPARAM, because BP words carry bits the DUT doesn't
use.

ctests (Verilator found only):

| Test | Labels | What it runs |
|---|---|---|
| `sim_lint` | unit;fpga;sim | Verilator lint of the DUT's RTL (`fpga/rtl/`), which fails on any warning |
| `sim_fuzz` | unit;fpga;sim | `crl_sim --fuzz 3000`: random tiles, states and ops against the model's PE; 0 failures required |
| `sim_unit` | unit;fpga;sim | the `gx_golden` unit vectors (tests/gx_golden_test.cpp) through model + DUT |
| `sim_cube_tex`, `sim_fbo`, `sim_3D_Light1`, `sim_240p_menu` | full;fpga;sim | records 2 frames of the program, then `crl_sim`; 0 mismatches required |

CI: no job was added. The existing jobs don't install Verilator, so they skip the bench. A job could be added later
as follows, on ubuntu-24.04:

1. `apt install verilator` (5.020 there; 5.014 and 5.032 have been tested).
2. Configure with `-DNGC_WERROR=ON`.
3. Build everything (the `full` sim ctests record their vectors w/ `nullGC_headless` and `ngc_unit`).
4. Run `ctest -L sim`; the program tests need the homebrew bins submodule.

That costs about one more gcc build plus verilating about 40 benches. It was looked at again when wave 1 merged
(r0, section 6) and still left out: 5.020 is untested here, and the lint ctests fail on any Verilator warning,
whose set moves between versions, so a job pinned to apt's 5.020 would be the first run of that version and could
go red on main for reasons that aren't the RTL's. A job wants 5.032 (a newer runner image, or a cached build from
source) first.

## 2. How the bench splits the work

    golden file -> C model (fpga/model): commands, tile sequencer, ISP, TSP/TEV, texture unit, copies, aperture
                       |  hooks (m->hk): every tile buffer access, in model order
                       v
                   crl_sim: ops -> Verilator DUT crl_tpe (FIFO, tile buffer, PE) -> store -> the model's tile buffer
                       |
                       v
                   golden checks (tiles after each segment, copies, peeks, final tiles), on what the DUT stored

The C model has five hooks (`mdl_hooks` in `fpga/model/mdl.h`, `m->hk`, zero when unused, which is how `gx_model`
runs). The first four are called where the model touches its tile buffer, `span` where the ISP hands a span to the
TSP:

| Hook | Where | The bench sends |
|---|---|---|
| `tile_begin` | `run_segment`, after the tile is loaded or synthesised | BEGIN. A plane with a whole-tile pending clear (COMMANDS.md 9.2) is cleared by the DUT; otherwise FILL ops carry the words |
| `isp_z` | `mdl_isp_prim`, every covered pixel of an ISPZ prim | ZISP: the DUT does the ISP's depth test and update itself |
| `pe_px` | `mdl_tsp_span`, every pixel that survived the alpha test | the PE group (raw BP words) and WMASK when the prim's state changed, then PX: TEV colour, z, fog factor, PEZ |
| `tile_end` | `run_segment`, before the store | END. The DUT's 2048 words and dirty bits are compared with the model's, then **replace** them |
| `span` | `emit` in `mdl_isp.cpp`, every span the ISP sends | (crl_sim: unused.) A module bench takes the spans; returning true keeps the model's TSP from running (docs/fpga/RTL.md 6.2) |

The model computes its own tile buffer as before. At `tile_end` the bench compares it with the DUT's tile (this
shows where a difference started), then overwrites it with the DUT's tile and dirty bits. From then on, every
store, copy, peek and golden check uses the DUT's bits. So the golden checks test the DUT end to end, and the
model-vs-DUT compare narrows a failure down to a tile.

The model replays the order in which it touches the tile buffer, so the DUT sees the same interleaving of ISP depth
writes and PE pixels as the model:

- batch spans shade after later prims' ISP tests;
- late-z prims shade before the late-z drain lets the ISP move on.

Within a quad, the model runs the depth tests of all 4 pixels before their colour writes. The DUT handles one
pixel at a time. The pixels of a quad are different words, so the result is the same.

What stays in C for now: the fog factor (`mdl_fog_factor`, which the TSP computes; the DUT does only the blend with
the fog colour), the alpha test, the tile sequencer's store decision and ZDEAD, the copy unit, and the aperture.

## 3. The DUT (fpga/rtl/)

| File | Module | What |
|---|---|---|
| `common/crl_fifo.sv` | `crl_fifo` | show-ahead FIFO, 16 x 96 bits (MLAB) |
| `pe/crl_pe.sv` | `crl_pe` | the PE colour path for one pixel, combinational (`mdl_pe_px` of the model) |
| `pe/crl_tpe.sv` | `crl_tpe` | top: FIFO, the op decoder, PE state registers, tile buffer RAMs, stage B, clear and store sequencers |

Interface: `cmd_v`, `cmd_rdy` and `cmd[95:0]`; the store port `st_v`, `st_last` and `st_d[31:0]`; `busy`. An op is a
96-bit word with its opcode in bits 92-95:

| Op | Code | Payload |
|---|---|---|
| NOP | 0 | |
| BEGIN | 1 | cval [23:0], zval [47:24], cclr [48], zclr [49]: the dirty bits are cleared; each plane with its bit set is filled with its value (1024 clocks) |
| FILL | 2 | idx [9:0], wc [10], wz [11], colour [35:12], z [59:36] |
| BP | 3 | a raw BP word [31:0] (address << 24 \| value). The DUT keeps 0x40 ZMODE, 0x41 BLEND, 0x42 CONST_ALPHA, 0x43 PE_CTRL and 0xF2 FOG_COLOR and ignores the rest of the PE group (COMMANDS.md 5.5) |
| WMASK | 4 | the state header's WMASK [23:0] |
| ZISP | 5 | idx [9:0], z [33:10], func [36:34], update [37], z16 [38] |
| PX | 6 | idx [9:0], rgba [41:10] (r in the low byte), z [65:42], fog factor [74:66] (0..256, 0 when fog is off), pez [75] |
| END | 7 | the store: 1024 colour words, then 1024 z words, then a status word with `st_last` set (bit 0 colour written, bit 1 z written) |

idx is `y * 32 + x` in the tile; the dither position is `idx[0]` and `idx[5]`, because tiles start on even pixels.

Pipeline: the FIFO pops one op a clock while the sequencer is idle.

- FILL, ZISP and PX read both RAMs at idx as they pop (registered read, simple dual-port: one read port and one
  write port per RAM, the shape of polly2-rtl's `p2_tbuf`). They compute in stage B in the next clock and write at
  its end.
- A read in the same clock as stage B's write to the same word takes the written value: a registered forward, the
  idea of polly2-rtl's "P10 forward" in `p2_pp_blend`. Back-to-back ops on one word never stall.
- BP and WMASK change the state registers as they pop, so the op before them in stage B still uses the old state.
- BEGIN with a clear and END run sequencers (1024 and 2049 clocks), and the FIFO does not pop meanwhile.

The PE in stage B is all combinational (decode, two 8 x 9 multipliers per channel, saturate, dither, encode). Its
timing has not been checked. A 100 MHz core will need to split it, probably after the decode and after the
multipliers. That would need a second forwarding stage.

Not in the DUT: the dirty bits only report what was written, and END always streams the whole tile. The real
store skips unwritten planes, and ZDEAD tiles (the model makes that decision). The store port has no back-pressure.
An SDRAM controller in front of it would need one.

### What was reused from polly2-rtl

polly2-rtl (the owner's MIT code; clone at refs/polly2-rtl, r8/develop) targets the PowerVR2 and its blend
semantics differ, so no RTL was copied. The DUT reuses three of its patterns:

- the tile buffer RAM shape (`rtl/v1/tbuf/p2_tbuf.sv`): registered read, one read port and one write port;
- the same-word forward of `rtl/v1/tsp/p2_pp_blend.sv`;
- its Verilator flags: `-Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM --x-assign fast --x-initial fast`.

## 4. Results

gcc build, `-DNGC_WERROR=ON`, Verilator 5.014 (the clang and i686 builds give the same results). Vectors are 2 frames each (GOLDEN.md 6), with default model
parameters.

| Vectors | Tiles | PX ops | ZISP ops | FILL ops | Plane clears | DUT clocks | Clocks per tile | Golden checks | Mismatches |
|---|---|---|---|---|---|---|---|---|---|
| unit (gx_golden) | 448 | 329,329 | 261,350 | 148,480 | 606 | 1,968,942 | 4,395 | 1,450 | 0 (2 tiles in the INEXACT segment, reported) |
| cube_tex | 600 | 689,980 | 151,160 | 614,400 | 0 | 2,687,394 | 4,479 | 942 | 0 |
| fbo | 1,800 | 2,091,530 | 0 | 1,843,200 | 0 | 7,629,555 | 4,239 | 2,146 | 0 |
| 3D_Light1 | 175 | 151,051 | 196,644 | 89,088 | 176 | 886,016 | 5,063 | 1,117 | 0 |
| 240p menu | 400 | 312,320 | 0 | 409,600 | 140 | 1,686,098 | 4,215 | 1,062 | 0 |
| fuzz, 3000 rounds | 3000 | | | | | 11,442,791 | | | 0 failures |

In every program, the DUT's tile equals the model's on every tile.

Clocks per tile come from the bench, not the hardware. A FILL-loaded tile takes 1024 clocks (one colour + z word
a clock) and the store 2049. Pixels flow at one a clock. So about 3,000 of the 4,200-5,000 clocks per tile are
tile traffic over a 48-bit bus. Over the real 16-bit SDRAM that traffic is 8 KB a tile each way, which matches
MODEL.md's finding that EFB tile traffic, not the pixel path, sets the frame time.

The ctests take 12.5 s (`ctest -L sim -j4`), most of it recording the vectors. Verilator itself is fast: fbo's 7.6 M DUT clocks
take 1.27 s with the model, against 0.36 s for `gx_model` alone, so about 8 M DUT clocks a second.

### The bench catches planted bugs

Each bug below was planted in the RTL, then crl_sim was rebuilt and run (`--fuzz 500` plus the five vector files):

| Bug planted | Fuzz failures | Vectors |
|---|---|---|
| no colour forward | 155 / 500 | 0 (the programs never send two ops on one word back to back) |
| no z forward | 22 | 0 |
| blend rounding 127, not 128 | 81 | unit: 233 mismatches |
| dither matrix entry | 241 | 0 (no dithered program) |
| ZISP without the z16 mask | 477 | 0 |
| PE z compare without the z16 mask | 98 | 0 |
| clear value off by one bit | 117 | unit 241, 3D_Light1 120, 240p 46 |
| clear stops one word short | 205 | unit 329, 3D_Light1 156 |
| write mask ignored | 487 | 0 |
| destination alpha bit 7 | 182 | 0 |
| logic op 6 (xor) as or | 27 | 0 |
| fog weight 255 - f | 479 | cube_tex 267, fbo 1414, 3D_Light1 70, 240p 74 (unit 0) |
| colour dirty bit only when WMASK is not 0 | 5 | 0 |
| late z ignored in the PE (`zp = 1`) | 487 | unit 24 (the PEZ prim behind part of a band); the programs 0, since their late-z pixels all pass |

The vectors alone miss most PE features. Homebrew uses few of them (MODEL.md 3). The fuzz is what covers them,
against the model's `mdl_pe_px`, which the model's own fuzz checks against `sw_pe.cpp`. When a golden check
fails, the model-vs-DUT compare shows which tile went wrong (for example "clear value": 241 mismatches, 142 of
them DUT tiles).

A first try at the dst-alpha bug flipped bit 0 and was not caught. Bit 0 is dropped by every EFB
format (RGBA6 keeps bits 7-2), so that "bug" does not change any output.

## 5. The r0 module benches

Each r0 module (docs/fpga/RTL.md 6, 7) has its own lockstep bench in `fpga/sim/<key>/`, run against the model
function it must match bit for bit, with random stalls on every stream, plus a planted bug table in the module's
README. At the wave 1 merge (`skmp/rtl-r0`, RTL.md 13) `ctest -L sim` was 93 tests; with the review's random
reset benches and `glue_lint` it is 112, all passing (Verilator 5.032, gcc 15, `-DNGC_WERROR=ON`):

| Module | ctests | What |
|---|---|---|
| common | `common_skid`, `common_sdp` (+ lint) | the skid buffer and the simple dual port RAM |
| isp_raster | `isp_raster`, `_full_rate`, `_l5`, `_l1` (`PR_LAT` 5 / 1), `_xr`, `_unit`, `_cube_tex`, `_3D_Light1` (+ 3 lint) | `mdl_walk_*` on setup fuzz triangles and raw prims, the golden tiles; first block latency pinned (`--lat`) |
| isp_hsr | `isp_hsr`, `isp_hsr_lat2` (`ZR_LAT` 2, `ZR_IN` 0, `TYW` 4), `isp_hsr_l1` / `_l3` (`ZR_LAT` + `ZR_IN` 1 / 3), `isp_hsr_xr`, `isp_hsr_unit` (+ 3 lint) | the model's isp per tile (spans, z plane), flushes, mid tile state loads, the late-z drain against a PE model that retires PEZ quads 0-200 clocks late |
| tsp_att | `tsp_att_s1`-`s3`, `_s90`, `_d1`, `_d1_s90`, `_d4n2`, `_d4n2_s90`, `_xr` (random reset), `_dl` (the divide lane, every 22-bit q), `_unit`, `_cube_tex`, `_3D_Light1` (+ 5 lint) | `mdl_att_start` / `mdl_att_quad` / `mdl_rcp21`, quads and coordinates in order |
| tex_addr | `tex_addr`, `_nostall`, `_stall`, `_p1`, `_cr20`, `_tg6`, `_xr_s1` `_s2` `_s5` `_s102` `_s105` (+ 5 lint) | the fetch plan and the tap words vs `mdl_tex_pick` / `mdl_tex_taps` / `ind_px`, level build waits and the indirect rate pinned |
| tex_l1 | `tex_l1_s1`-`s4`, `_rate`, `_directed`, `_xr`, `_xr_directed`, `_cube_tex`, `_fbo`, `_3D_sample3` (+ 2 lint) | a reference 32 KB 2-way cache on `mdl_tex_line`, a DDR3 model w/ random latency, invalidates and copies; traces: fills equal the model's misses |
| tex_filt | `tex_filt`, `_nostall`, `_tdp`, `_p1`, `_fifo`, `_m2`, `_xr`, `_tap` (+ 7 lint; `tex_filt_c2_lint` expects its `$error`) | `mdl_tex_dec` / `mdl_tex_sample` on random lines and maps, GUEST_FWD 0 swaps, itx |
| tev | `tev_fuzz`, `tev_fuzz4`, `tev_rate`, `tev_rate4`, `tev_xr` (+ 3 lint) | `mdl_tev_shade` on random states, edge value compares, `LANES` 2 and 4, the rate (2n / n clocks a quad) |
| pe | `pe_fuzz`, `_stall`, `_nostall`, `pe_fuzz_xr_s1` `_s2`, `pe_sim_fuzz`, `pe_sim_unit`, `_cube_tex`, `_fbo`, `_3D_Light1`, `_240p_menu` (+ 2 lint) | `mdl_pe_px` and the late z, the store / BEGIN / SWAP protocol, sim_main's vectors w/ crl_pe4 in place of crl_tpe |

| fog | `fog_fuzz`, `_stall`, `_nostall`, `fog_rate`, `fog_press`, `fog_unit`, `fog_xr_s1` `_s2` (+ 2 lint) | `mdl_fog_factor` on random states and quads, the rate, w/o stalls and under every short pattern of back pressure |
| copy | `copy_fuzz_f0` `_f1`, `_dir_f0` `_f1`, `_nostall`, `copy_chain` `_dir`, `copy_reset`, `copy_small_ram`, `copy_fuzz_px2`, `_xr_s1` `_s2`, `copy_gold_unit`, `_cube_tex`, `_fbo` (+ 3 lint) | `mdl_copy` on random tiles, every format, clears, both guest byte orders |
| cp | `cp_unit`, `cp_rand_*`, `cp_directed`, `_lat`, `cp_s8_*`, `cp_xr`, `_directed`, `cp_cube_tex`, `_fbo`, `_3D_Light1`, `cp_240pSuite-1.10b` (+ 3 lint) | the ring, segments and the tile sequence against the golden vectors' tables (BEGIN / LOAD / SWAP / STORE order, a SWAP or BEGIN while a STORE reads fails) |
| mem | `mem_fuzz_s1`-`s5`, `mem_deep_*`, `mem_stray`, `mem_rate`, `mem_xr_*` (+ 2 lint) | the arbiter and the tile engine against a DDR3 model |
| board | `board_lw`, `board_irq`, `board_vi_*`, `board_480p_*`, `board_576p_*`, `board_switch*`, `board_totals*`, `board_vi_skew`, `board_lock*`, `board_aud`, `board_xr`, `board_xfb_*` (+ 2 lint) | crl_board w/ its core stub: the bridge, the VI in the three HDMI modes, w/ the game's totals and switched between them, audio and its count, irq |
| core | `core_unit`, `_slow`, `_fwd`, `core_xr`, `core_sr_wr`, `_rd`, `_any` (SOFT_RESET mid run, then the vector again), `core_cut`, `core_cube_tex`, `core_fbo`, `core_3D_Light1`, `core_240p_menu`, `core_lint`, `core_board_lint`, `core_xr_lint` | crl_core against the golden vectors, every check bit for bit (RTL.md 7.5, 14); planted bugs `plant.py` |
| glue | `glue_lint` | tsp_att -> tev -> pe wired port to port at the defaults (`fpga/sim/glue`), lint only: a stream field whose width one unit changes alone is a warning (crl_fit sets the units side by side and would not see it) |

`_xr`: the bench built with `--x-initial unique` and run with `+verilator+rand+reset+2 +verilator+seed+<n>`
(every register and every input random at power up, `tb.h` parses the `+verilator+` arguments): the 4 clock
reset must clear all control state (RTL.md 3.1). A bench drives its streams' valids low before the reset (the
`tb` constructor's init, `tb<V> t(init)`): isp_hsr, pe_fuzz and tev failed from random inputs the bench had not
driven yet, not from the RTL. tex_addr failed from the RTL (`crl_tex_addr_ind`'s valids had no reset: a stale
`o_v` after a short reset shifted pixel 3's coordinate a request for the rest of the run; 8191 / 6043 / 6432
failures on seeds 1 / 2 / 5 without the fix). Later its bench too (3 to 11 failures in the first quad on 5 of 30
seeds): `cd_v` was random in the reset's last clock, and Verilator 5.032 commits a bit written into an unpacked array's
word (`cb_rcv[wb][cd_i] <= 1`) after the whole words written later in the same block (the reset's clear), against the
language's order; the hardware clears it. No other array of the core has a bit set and a later clear of the same word
in one clock.

The `full` ones record their vectors at test time (`ngc_unit gx_golden`, `nullGC_headless`). At the merge the
late-z drain changed to a count (RTL.md 4.5): isp_hsr's bench retires a PEZ prim with its `last_prim` quad and
bumps the PE's `pez_rn`; dropping the count compare, counting every PEZ span or dropping `pez_n` fail it (313 /
20 / 160 failures in 300 rounds, isp_hsr's README).

With wave 2 and the core (`skmp/rtl-r0-w2`, RTL.md 14) `ctest -L sim` is 204 tests, all passing. `core_sim`
runs at 237-280 k clocks a second (a Rayman 3 frame in 10-22 s, local only).

## 6. Next steps for the bench

The r0 modules and their per-module benches (`fpga/sim/<key>/`, `crl_bench`, `tb.h`) are in [RTL.md](RTL.md).

- Add a VCD/FST trace option (`verilate(... TRACE)`, off by default).
- Add RTL for the next stages: the ISP, which would take the ZISP traffic and the coverage from the model, and
  the tile sequencer, which would take FILL, BEGIN and END and talk to an SDRAM model with real timing. Each one
  replaces one more hook.
- Feed ring commands (COMMANDS.md 4) to a command processor in RTL. The golden CMD records are already the ring's
  words.
- Pipeline the PE for timing, and add back-pressure on the store port.
