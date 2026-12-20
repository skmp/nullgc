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
| `fpga/common/gold_cmp.cpp` | Two vectors' CMD and DDR records, compared word for word |

## Options

| Option | |
|---|---|
| `--gx-backend clipper` | This backend |
| `--clipper-io hw` | The board: `/dev/mem` (or `/dev/mem_wc` for the DDR3 window), the default on arm. Refused when `/proc/iomem`'s System RAM reaches into 0x30000000-0x35FFFFFF (a PC, a MiSTer w/o the reservation): nothing is mapped. Exit 2 when it can't open, or the core's ID isn't NGX1 |
| `--clipper-io sim` | `nullGC_clipsim` only: the Verilated core. It runs only while the backend waits on it (a register access, STATUS.IDLE) |
| `--clipper-io tape:file` | No core: the command stream as a golden vector file (8 word header, a zero INIT, MEM / SEGINFO / DDR / CMD, END), readable by `gold_read`, runnable by `core_sim` |
| `--clipper-mhz f` | The core's clock, for the board io's timeouts (default 75) |

Off arm, no `--clipper-io`: init fails with a line that names the choices (exit 2).

## Guest RAM

As `DE10.md` 3: the window mirrors the lines the core reads, GUEST_FWD 0 (gmem's own little endian layout: an upload
is a copy of gmem's host bytes, no swapping), a 24 MB shadow and a bit a line. Uploads compare each line with the
shadow and write the runs that changed, after STATUS.IDLE when commands are queued. What is uploaded: the RAM maps a
state samples (all reachable levels, `tex_map_ram_span`), once an epoch (TEX_INVAL and sync start one); a TMEM load's
source before it; a copy's destination before the COPY.

A copy's destination rows are owned by the core until sync, peek, poke or term read them back into gmem (row by row
when the stride leaves gaps), with `gmem_dirty` and, for texture copies, `tex_ram_written`.

**Differs from DE10.md 3**: an upload that overlaps owned lines skips them instead of reading them back first. The
core's bytes are the newer ones until the next sync, so the window is right and no extra idle wait is needed.

## Errors

STATUS.ERROR, a ring that never drains, an idle wait over 200 M clocks: the driver's state line (once), "the core
stopped", SOFT_RESET, the start registers, RUN, EFB_RESET, the shadow and the owned lines forgotten,
`gx_be_failed` (headless exits 3), and the emulation goes on. If SOFT_RESET doesn't finish, the core is off: every
call returns at once, the aperture reads a zero word.

## Tests

| ctest | Label | What |
|---|---|---|
| `gold_unit_sha` | unit;fpga | The gx_golden unit vector's sha256 as of 44eadf8 (the recorder after the encoder moved out of it). Host dependent: the fog test's prims differ in a few planes between x86-64 and armhf (as at 44eadf8), both hashes accepted |
| `ngc_unit gx_clipper` | unit | One sequence (ram / ci / preloaded maps, TLUT loads with and without a conflict, a texture changed w/o and w/ TEX_INVAL, a copy to a texture then sampled, ZDEAD copies, peek / poke, reset) through the sw backend w/ the recorder and through the clipper backend's tape: the same CMD and DDR records; then the tape's MEM records (once an epoch, only changed lines, TMEM sources, copy destinations, owned lines skipped, all again after reset) |
| `gx_clipper_tape_<prog>` | full;fpga | cube_tex, fbo, 3D_Light1 (31 fields), 240p_menu (141): the tape vs the recorder's `--gx-golden-frames 0:0` vector of the same run, `gold_cmp`: the same CMD and DDR records (346 + 84, 386 + 261, 179 + 87, 10795 + 15822) |
| `gx_clipper_tape_core` | unit;fpga;sim | 8 fields of cube_tex's tape run by `core_sim`: no error, the fence |
| `gx_clipper_sim_smoke` | unit;fpga;sim | `nullGC_clipsim` cube_tex, 8 fields, frame crcs = the sw backend's (about 20 s) |
| `gx_clipper_sim_<prog>` | full;fpga;sim | The same over every field: cube_tex, 3D_Light1, fbo (31), 240p_menu (141) |
| `gx_clipper_hw_none` | unit;fpga | `--clipper-io hw` where there is no board (a PC, qemu in CI): exit 2 with the reason |

The intentional differences between the tape and the recorder's vector: MEM (the recorder sends what the sw cache
decoded, the backend its epoch ranges), SEGINFO's INEXACT flag (the recorder's guess about the sw cache), INIT (the
recorder's EFB, the tape's zeros), no checks in the tape. CMD and DDR are the same.

The sim's speed, measured on the dev box: 0.22-0.27 M core clocks a second alone, 0.10-0.15 M with three at once.
Core clocks for the runs: cube_tex 24.9 M (31 fields), 3D_Light1 19.7 M, fbo 89.3 M, 240p_menu 56.5 M (141 fields).

## Not in r0

The IRQ (the backend polls), arena double buffering (one idle wait a segment), gmem in the window, audio through the
board, bbox counting (as `be_null`: the values written; a line when a game reads them).
