# The clipper GX backend (r0)

`--gx-backend clipper`: clipper-rtl-lite (`fpga/`) as nullGC's GX backend, the design of `DE10.md` 2-4. This page
says what was built, where it differs from the design, and how it is tested.

## Files

| File | What |
|---|---|
| `src/gc/gx/clipper/crl_enc.{h,cpp}` | The ring / arena encoder, moved out of `sw_gold.cpp`: the open segment, state dedup, `fits`, the close (tile table, chunk chains, SEGINFO, the arenas, SEGMENT w/ ZDEAD), the draw path, COPY / PRELOAD / TLUT_LOAD / TEX_INVAL / FENCE / MARK / EFB_RESET, the totals. Output through a sink |
| `src/gc/gx/sw/sw_gold.cpp` | The recorder: the encoder's sink (the records) plus guest ram (MEM), the checks, the file, the frame window |
| `src/gc/gx/clipper/be_clipper.cpp` | The backend: its guest ram policy, the io (`hw` / `sim` / `tape`), the board VI |
| `src/gc/gx/tex/tex.cpp` | `tex_map_ram_span`: `img_make`'s level walk, the bytes a ram map can read; the backend and the cache use it |
| `src/gc/host/video_out.{h,cpp}` | `vo_post_hook`, called first by `vo_post` with the field |
| `fpga/clipper-dumpload/clipper_drv.{h,cpp}` | The driver w/o golden vector code (`clipper_io`, `clipper_start`, `clipper_ring_cmd`, `clipper_wait_idle`, `clipper_soft_reset`); in `ngc_core` on Linux |
| `fpga/sim/core/core_io.{h,cpp}` | The Verilated core, the DDR3 model and the register port as a `clipper_io` (out of `core_tb.cpp`) |
| `fpga/sim/core/clipsim.cpp` | `nullGC_clipsim`: `src/nullGC.cpp` + `ngc_core` + the sim io (the only binary that links Verilator) |
| `fpga/common/gold_cmp.cpp` | Two vectors' CMD and DDR records, compared word for word; `-near`: prim by prim, boxes and xy exact, the rest within rounding (the xf's NEON prims against the scalar ones); `-tris`: as `-near` with nothing off and no prim left out (compact prims against strip and list records from the same kernels); `-mix`: the recorder's checks with the tape's prims, for `gx_model --near n` or `core_sim` |

## Options

| Option | |
|---|---|
| `--gx-backend clipper` | This backend |
| `--clipper-io hw` | The board: `/dev/mem` (or `/dev/mem_wc` for the DDR3 window), the default on arm. Refused when `/proc/iomem`'s System RAM reaches into 0x30000000-0x35FFFFFF (a PC, a MiSTer w/o the reservation): nothing is mapped. Then, before the LW bridge is touched (a read w/ no slave behind it can stall the bus), `clipper_hw_ready` reads only the device tree and the HPS's own registers: a Cyclone V SoC, the FPGA in user mode, FPGA manager gpi 0 (a MiSTer core, menu.rbf included, drives its id there; clipper drives 0), lwhps2fpga out of reset, the core released (gpo 31:30 = 10). Exit 2 when any of that fails, it can't open, or the core's ID isn't NGX1 |
| `--clipper-io sim` | `nullGC_clipsim` only: the Verilated core. It runs only while the backend waits on it (a register access, STATUS.IDLE) |
| `--clipper-io tape:file` | No core: the command stream as a golden vector file (8 word header, a zero INIT, MEM / SEGINFO / DDR / CMD, END), readable by `gold_read`, runnable by `core_sim` |
| `--clipper-mhz f` | The core's clock, for the board io's timeouts and the stats (default: the board's CLK_KHZ of the clock running, BOARD_REV 2; else 75): an override |
| `--clipper-clock base\|oc` | The core clock the board runs (CLK, `docs/fpga/BOARD.md` 9.4; default base). oc: the PLL's overclock, not timing closed. The switch resets crl_core, so it is done at open, before the start registers. A bitstream w/o the switch (BOARD_REV 1): a line, the clock as it is |
| `--clipper-strips auto\|on` | Which prims the core gets. auto (default): by its VERSION (`docs/fpga/COMMANDS.md` 2); one that says 2 is asked with a list record first (5.4.2), as the first trial bitstreams take strip and list records and still say 2. on: a core without them is refused. A core that isn't what the option says is not started: a line with what to do, exit 2. The log's `gx: clipper : VERSION` line has the kind (`--gx-prims`' names). A tape has no core: refused with `on`, its kind is `--gx-prims` |
| `--hdmi-mode 1080p\|480p\|576p\|guest\|480i\|576i\|guest15` | The board's HDMI out (HDMI_MODE, `docs/fpga/BOARD.md` 9.9; default 1080p). 480p: 720 x 480 at 59.94 Hz, 4:3, a line of the picture a line of the output, a field's two. 576p: 720 x 576 at 50 Hz, as well. guest: 480p or 576p as the game's VI runs, w/ its pixels a line and lines a frame (240p 858 x 526, 288p 864 x 624), taken after 8 fields of the same timing in a row; a line in the log for each change. Set at open, before the first picture, and back to 1080p at the end. A bitstream w/o it (CAPS bits 2 and 3): a line, 1080p. The last three are 15 kHz, for a CRT behind an HDMI to VGA adapter (BOARD.md 9.10): the game's fields, or its 240p / 288p, on a raster of the same kind; guest15: 480i, 240p, 576i or 288p as the game. Nothing but 15 kHz or no signal from the bitstream's load to its unload, no signal at the end; a bitstream w/o them (CAPS bit 5): nullGC doesn't start, a line (exit 2) |
| `--interlaced native\|progressive` | guest15 only. native (default): interlaced games as they are. progressive: they (and 480p games) go out as 480p / 576p, **31 kHz**, woven when both fields are in one frame buffer, else line doubled; 240p / 288p stay at 15 kHz. Not for a 15 kHz only display: it can be damaged |
| `--hdmi-sync separate\|composite` | 15 kHz only. composite: csync on hsync's pin (default separate) |
| `--av-lock on\|off` | Default on. With `--time-rec audio` or `--throttle`, on a bitstream with the sound counter (CAPS bit 4), where the game's field is as long as the output's: the raster is trimmed by a pixel a line for a frame now and then, so each field of the game is one of the output's (BOARD.md 9.11). off: no trims; the sound counter is the clock either way. `--speed-log` has a `clock :` line: which clock, locked or not and why, the phase, the trims, the fields that came late |
| `--scanlines off\|fields` | Interlaced modes only, no meaning at 15 kHz. fields: each line of a field at its own place in the frame, the other field's black (VI_XFB bits 0-1, RTL.md 6.14): 2 output lines lit and 2 black at 4x, 1 and 1 at 2x (a 288 line PAL field). In 480p and 576p 1 and 1 for every field. Which field is the lower one comes from VTO / VTE. A bitstream w/o it (CAPS bit 1): a line, off, and `--deinterlace` as given |
| `--deinterlace auto\|off` | Default auto, used when `--scanlines` is off, not at 15 kHz (`--interlaced` there): 480i shown as 480p, 576i as 576p, when both fields are in one frame buffer (below) |
| `--stats-band` | The VI's stats band (VI_BAND, 640 x 30 over the output's top 60 lines): speed % of the field rate, VI fields / s, XFB copies / s, core busy % (PERF 0 against the clock), the ARM's longest wait on the core (idle, ring room) and the most core busy time in a field (ms), the clock, the cpu core, and what the threads do (sampled, `gx_act.h`: the cpu thread waiting for the gx thread, the gx thread idle, at the core); drawn by the ARM (`cb_stats.cpp`, nullGC's own 5x7 font) once a second, uploaded to 0x30080000 |
| `--dsp fpga` | The audio DSP of the bitstream (CAPS, `docs/fpga/DSP.md` 9 and 10) instead of HLE. Needs the window mode, `--dsp-rom` and `--dsp-coef`; else a line that says what is missing, and HLE |
| `--dsp-stats` | With it: the counters (latency on its DDR3 port, busy time, deadlines) every 4 s, not only at exit |

Off arm, no `--clipper-io`: init fails with a line that names the choices (exit 2).

## Guest RAM

As `DE10.md` 3: the window mirrors the lines the core reads, GUEST_FWD 0 (gmem's own little endian layout: an upload
is a copy of gmem's host bytes, no swapping), a 24 MB shadow and a bit a line. Uploads compare each line with the
shadow and write the runs that changed, after STATUS.IDLE when commands are queued. What is uploaded: the RAM maps a
state samples (all reachable levels, `tex_map_ram_span`), once an epoch (TEX_INVAL and sync start one); a TMEM load's
source before it; a copy's destination before the COPY.

A copy's destination rows are owned by the core until sync, peek, poke or term read them back into gmem (row by row
when the stride leaves gaps), with `gmem_dirty` and, for texture copies, `tex_ram_written`. One entry a destination
(the same XFB every frame is one); past 64 w/o a sync (a game that never writes DRAW_DONE or a token: GXFlush and a
VI callback) the copy that reaches it reads them all back as peek does, so the list and the per line scan of uploads
stay short.

**Differs from DE10.md 3**: an upload that overlaps owned lines skips them instead of reading them back first. The
core's bytes are the newer ones until the next sync, so the window is right and no extra idle wait is needed.

## Errors

STATUS.ERROR, a ring that never drains, an idle wait over 200 M clocks: the driver's state line (once), "the core
stopped", SOFT_RESET, the start registers, RUN, EFB_RESET (waited for: nothing queued after), the shadow and the owned
lines forgotten,
`gx_be_failed` (headless exits 3), and the emulation goes on. Every later error is handled the same way (the lines
are not printed again). If SOFT_RESET doesn't finish, the core is off: every
call returns at once, the aperture reads a zero word.

## Differences from sw

- Peek / poke in RGB565_Z16: sw's 3-sample layout returns a 16 bit z (`sw_f2_px`) and pokes v as it is; the backend
  goes through the core's aperture, a 24 bit word (the core stores z & 0xFFFFFF and compares z & 0xFFFF00, AA not
  modelled: COMMANDS.md 13.9).
- The board VI: VI_XFB must be 32 byte aligned (RTL.md 6.14). An XFB that isn't (XOF, a base w/o the shift flag; both are TFBL's, for both fields)
  is shown from the 32 byte boundary before it, the width grown by the pixels in front (to 640 at most). Line double
  (4x) only up to 270 lines: the 1080p out shows 540 source lines (RTL.md 6.14), a 288 line PAL field is at 2x.
  In 480p every field is line doubled and of more than 240 lines the middle 240 are shown (`clipper_vi_fit`): 1x would be half a picture. In 576p every field is line doubled, all 288 lines shown.

## 480i to 480p

`vo_scan_out` (`host/video_out.cpp`) turns a field's descriptor into what the board's VI shows. In an interlaced mode, when
TFBL and BFBL are one line (half the field stride) apart, either on top, the whole frame is shown: the upper line's
address, half the stride, twice the lines, 2x and not line doubled. It's the same picture size as the field at 4x, without
the bob. Both fields give the same registers, so nothing changes between them. Otherwise the fields are shown one by one:
separate buffers, the same field twice, a line that doesn't fit half the stride, more than 576 lines.

- Software that writes only the next field's address each time leaves the other one a frame behind at every flip. One such
  field in a row still shows the frame, that of its own address. The second in a row goes back to fields, and then it
  takes 8 fields in one frame buffer (`VO_WEAVE_BACK`) to show the frame again, twice as many each time it goes off
  again, up to 512 (`VO_WEAVE_BACK_MAX`, 8.5 s), and 8 again after 512 fields shown as the frame. So software that flips
  at an uneven rate settles on fields after a few switches; more come only after 512 steady fields. A new mode or a blank starts over.
- 1080p shows 540 lines 2x: of a frame w/ more (PAL's 574 / 576) the middle 540 are shown, 18 lines cut at the top and at
  the bottom (a TV's overscan), instead of 36 at the bottom. 480p shows 480: the middle ones of those, 47 or 48 cut on each side. 576p shows all of them, in Match Guest too.
- 15 kHz: not used, `vo_scan_15k` gives each field its own address (BOARD.md 9.10).
- A game that draws the two fields of one buffer at different times shows combing on what moves: `--deinterlace off`.
- Only the board's scan out: `--frame-crc`, `--dump-frame` and the SDL window have the fields. The upload in mirror mode
  covers the lines shown.

## Tests

| ctest | Label | What |
|---|---|---|
| `gold_unit_sha` | unit;fpga | The gx_golden unit vector's sha256 as of 44eadf8 (the recorder after the encoder moved out of it). One hash on x86-64 and armhf: the test draws its random vertices in a fixed order (V()'s arguments, unspecified in C++, were evaluated right to left by gcc on x86-64 and left to right on arm, so the fog test's prims differed). Only on gcc x86-64 and armhf, where it was checked (not i686: x87) |
| `ngc_unit clipper_drv_ring` | unit | The driver against a fake core that queues and parses the ring: a ZDEAD SEGMENT + COPY w/ 40 bytes left (a JUMP before both), a plain SEGMENT that fits and a JUMP before the COPY, a NOP for a last word, an exact fit, four wraps w/o waits (room from RPTR, never over queued bytes) |
| `ngc_unit gx_clipper_fake` | unit | The backend against the same fake: DDR3 writes / reads and aperture accesses w/ commands queued are faults. 6000 draws w/ ZDEAD xfb copies, texture copies, TEX_INVAL + changed lines, syncs every 50 (segments and uploads w/ commands queued, ring wraps); an epoch a sync (a line changed w/o TEX_INVAL uploaded after a sync); owned lines (a cpu write in a copy's destination not uploaded when sampled, the core's bytes read back at sync); 500 XFB copies w/o a sync one entry, 100 destinations w/o a sync read back past 64; BP_COPY bit 3; the VI's aligned XFB, line double at 270 lines, not at 288; three errors and a hang, each SOFT_RESET; term reads copies back |
| `ngc_unit gx_clipper_vi` | unit | The VI's registers against the fake board: two XFBs past 16 MB flipped every frame, the shift flag in TFBL only; every field's VI_XFB, size, stride and the window's bytes there, as fields, as the 480p frame, w/ alternating fields, and w/ them asked from an older bitstream |
| `ngc_unit gx_clipper_hdmi` | unit | --hdmi-mode against the fake board: 1080p, 480p, 576p, a board left in another mode, an older bitstream; the lines of each picture size the VI gets; HDMI_MODE's bits for totals inside and outside the range |
| `ngc_unit gx_clipper_hdmi_guest` | unit | --hdmi-mode guest: the VI's own registers run field by field: 480i, 480p, 240p, 576i, 288p after each other: the mode and totals 8 fields later, no switch for totals alone, none for shorter glitches or a VI that is off; totals off every standard |
| `ngc_unit gx_clipper_hdmi_15k` | unit | 480i, 576i, guest15 and guest15 w/ progressive against the fake board: which HDMI_MODE values are ever written (only 15 kHz ones and no signal, w/o progressive), both fields' addresses, a slow game, 240p, 480p and 576i games, the picture's place, csync, the end, an older bitstream refused w/ nothing written |
| `ngc_unit av_lock` | unit | The sound counter as the clock and the lock (BOARD.md 9.11): the clock against an A9 up to 200 ppm off, late reads, the wrap, a counter that stops or jumps; the lock's arithmetic over 5 days; a simulated board (counter, raster, A9 and queue with clocks of their own) under the scheduler, the VI, time_rec / the pacing, the sound and the backend: ten pairs of game and output, slow stretches, stalls, changes of the game's video, `--av-lock off`, 1080p, no counter. `NGC_AV_LOCK=n`: n times as long |
| `board_15k_avlock` | unit;fpga;sim | The lock's code on `crl_board`'s registers: 480i moved to the game's phase and held, every pin checked |
| `ngc_unit gx_clipper` | unit | The maps of a draw right from random registers as from the contexts. One sequence (ram / ci / preloaded maps, TLUT loads with and without a conflict, a texture changed w/o and w/ TEX_INVAL, a copy to a texture then sampled, ZDEAD copies, peek / poke, reset) through the sw backend w/ the recorder and through the clipper backend's tape: the same CMD and DDR records; then the tape's MEM records (once an epoch, only changed lines, TMEM sources, copy destinations, owned lines skipped, all again after reset) |
| `gx_clipper_tape_<prog>` | full;fpga | cube_tex, fbo, 3D_Light1 (31 fields), 240p_menu (141): the tape vs the recorder's `--gx-golden-frames 0:0` vector of the same run, `gold_cmp`: the same CMD and DDR records (346 + 84, 386 + 261, 179 + 87, 10795 + 15822). On ARM the tape's prims come from the xf's NEON code and the recorder's don't: `gold_cmp -near` |
| `model_neon_<prog>` (ARM only) | unit;fpga | the same 4 programs with compact prims: the tape's commands and arenas with the recorder's expected tiles and copies (`gold_cmp -mix`), through `gx_model`. cube_tex may differ in 8 pixels of a tile (rounding of its coordinates; 6 seen), the others in none |
| `gx_clipper_tape_core` | unit;fpga;sim | 8 fields of cube_tex's tape run by `core_sim`: no error, the fence |
| `gx_clipper_sim_smoke` | unit;fpga;sim | `nullGC_clipsim` cube_tex, 8 fields, frame crcs = the sw backend's (about 20 s); the sim run's exit status 0 and no core error line (the driver's "stopped", the backend's recovery), so an error after the last crc fails too |
| `gx_clipper_sim_<prog>` | full;fpga;sim | The same over every field: cube_tex, 3D_Light1, fbo (31), 240p_menu (141) |
| `gx_clipper_hw_none` | unit;fpga | `--clipper-io hw` where there is no board (a PC, qemu in CI): exit 2 with the reason |

The intentional differences between the tape and the recorder's vector: MEM (the recorder sends what the sw cache
decoded, the backend its epoch ranges), SEGINFO's INEXACT flag (the recorder's guess about the sw cache), INIT (the
recorder's EFB, the tape's zeros), no checks in the tape. CMD and DDR are the same.

The sim's speed, measured on the dev box: 0.22-0.27 M core clocks a second alone, 0.10-0.15 M with three at once.
Core clocks for the runs: cube_tex 24.9 M (31 fields), 3D_Light1 19.7 M, fbo 89.3 M, 240p_menu 56.5 M (141 fields).

## Not in r0

The IRQ (the backend polls), arena double buffering (one idle wait a segment), gmem in the window, bbox counting (as `be_null`: the values written; a line when a game reads them).
