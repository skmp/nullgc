# nullGC on MiSTer (DE10-Nano)

The launcher, its tests and the release zip for nullGC on clipper-rtl-lite (design: `docs/de10/DE10.md` 6). The
launcher is `Scripts/nullGC.sh`: Python 3.9 despite the name (as DreamSTer.sh), stdlib only, a curses menu driven
from the keyboard (console or ssh) or a gamepad.

**Status:** the bitstream has not run on hardware yet (`docs/fpga/BOARD.md` 9.7). Before trying a release on a
board, run `clipper-dumpload --selftest` there (BOARD.md 9, RTL.md 14). On the A9 nullGC runs the interpreter:
games are slow.

## Setup

1. Unzip `nullGC-r<N>.zip` at the root of the SD card (`/media/fat`): it holds `Scripts/nullGC.sh` and `nullGC/`.
2. Put GameCube images (`.iso`, `.gcm`, NKit `.nkit.iso` included; not ciso, gcz or rvz: what `--disc` reads) in
   `/media/fat/games/GameCube`, or `games/GameCube` on a USB / NVMe drive (the first one found is used instead of
   the SD card's; at boot the launcher waits up to 30 s of uptime for it, as DreamSTer).
3. From the MiSTer menu: Scripts, `nullGC`. Or over ssh, as root: `/media/fat/Scripts/nullGC.sh`.

The menu: Configure (global settings), Exit To MiSTer, and the games. Picking a game opens its settings (each one
"Use Global" until changed) with Launch on top. The settings:

| Setting | Values | nullGC |
|---|---|---|
| CPU Core | Interpreter / IR Interpreter | `--cpu irint` for the latter |
| GX Thread | Threaded / Inline | `--gx-inline` for the latter |
| Controllers | Auto (up to the highest mapped port) / 1-4 | `--pads N` |
| Pad Mapping Source (games) | Use Global / Per Game | which `[inputN]` sections go to `--pad-map` |
| Overclock | off / 1 GHz | DreamSTer's cpufreq boost, restored after |

**Pad Mapping**: the evdev devices; per device the GC port, the stick deadzone and a press-to-map row per target
(the d-pad, A B X Y Z Start, digital L R, the analog triggers, both sticks, and Exit Emulator). Sticks are mapped by
moving them right / up (an axis), or by two keys (right / up first). A gamepad without a mapping uses the defaults:
hat d-pad, BTN_SOUTH A, BTN_EAST B, BTN_NORTH X, BTN_WEST Y, BTN_TR Z, BTN_START, ABS_Z / ABS_RZ triggers,
ABS_X / ABS_Y stick, ABS_RX / ABS_RY C-stick, BTN_MODE (the guide button) exits. In the menus the mapped d-pad
moves and A confirms.

## What it does to the box

1. Before anything: the payload (`/media/fat/nullGC/{nullGC_headless,clipper.rbf,clipper.mhz,clipper-load,
   load_fpga_bitstream}`, `/media/fat/menu.rbf`, `/media/fat/MiSTer`) and `/proc/iomem`: when any System RAM range
   reaches the core's memory (0x30000000-0x3FFFFFFF, BOARD.md 9.6) it refuses to start. On any failure here it
   prints why and exits; MiSTer keeps running, nothing is written.
2. Kills MiSTer's main program (its parent when started from the Scripts menu, else `killall MiSTer`).
3. The menu. Launch: `load_fpga_bitstream nullGC/clipper.rbf`, `clipper-load --post` (stops when it fails: not
   the clipper bitstream, or the core does not answer), then

       nullGC_headless --gx-backend clipper --clipper-io hw --clipper-mhz <clipper.mhz> [--pad-map /tmp/nullGC/pads.cfg]
         --pads N --sram /media/fat/saves/nullGC/sram.bin [--gx-inline] [--cpu irint] --disc <image>

   (`--pad-map` only when a device is mapped) with its output in `/tmp/nullGC/nullGC.log` (the tail and the exit
   status printed after; killed by signal N reads as 128 + N). `insmod nullGC/mem_wc.ko` first when the release has
   it and it is not loaded. Every child runs in its own session (stdin /dev/null): a dropped ssh reaches the
   launcher only, which stops nullGC with SIGTERM.
4. On every way out (Exit, a failed launch, an exception, SIGTERM / SIGHUP, Ctrl-C, a dropped ssh: output to the
   dead tty is dropped, never raised): nullGC stopped if it still runs, the CPU clock put back,
   `load_fpga_bitstream /media/fat/menu.rbf`, MiSTer started again. Signals on the way back are caught and
   dropped (a handler, not SIG_IGN, so MiSTer does not inherit them ignored); the loads have timeouts (60 s,
   `clipper-load --post` 20 s).

It writes only `/media/fat/config/nullGC.CFG` (the settings and mappings, through `nullGC.CFG.tmp`), `/media/fat/saves/nullGC/` (the sram),
`/tmp/nullGC/` (pads.cfg, the log, the status) and `/tmp/CORENAME`. Memory cards are not emulated.

## The loader

`load_fpga_bitstream` is mister-utils' (GPLv3, derived from Main_MiSTer). It is **not part of nullGC** (MIT): the
release ships the unmodified program next to nullGC with its license (`nullGC/LICENSE.load_fpga_bitstream`) and
where its source is (`nullGC/SOURCE.txt`: the repository and commit it was built from), and the launcher runs it as
a separate program. It programs the FPGA, does the gp reset handshake and takes the bridges and the FPGA-to-SDRAM
ports out of reset. `clipper-load --post` (`fpga/board/de10nano/clipper-load.c`, ours) checks what is left: the
FPGA in user mode, the lightweight bridge out of reset, the FPGA-to-SDRAM ports out of reset (it releases them
when they are not), and the core's `CLIPPER_ID` (NGX1) and `BOARD_REV` through the bridge; exit 0 only on NGX1.
`clipper-load clipper.rbf` (the whole load, BOARD.md 9.3) is the alternative w/o mister-utils.

## The release

    MISTER_UTILS=<mister-utils checkout> [RBF=clipper.rbf] [CLIPPER_MHZ=75] [MEM_WC_KO=mem_wc.ko] \
      mister/make-dist.sh [--dry-run] <release>

Builds `nullGC_headless` (armhf, static, Release, `cmake/toolchains/armhf-mister.cmake`, the MiSTer toolchain from
~/toolchains or /opt), `clipper-load` (its Makefile) and `load_fpga_bitstream` (from the checkout, built out of its
tree) in a temp dir (or `BUILD_DIR`), takes the rbf as given (default `/tmp/ngc-board-$USER/output_files/
clipper.rbf`, `fpga/board/de10nano/build.sh`'s; it never runs Quartus) and writes `nullGC-r<release>.zip` to
`DIST_DIR` (default `mister/dist`, ignored by git). `--dry-run` checks the inputs only. load_fpga_bitstream's
toolchain.cmake hardcodes /opt; with the toolchain only in ~/toolchains ours builds it (SOURCE.txt says so). The
mister-utils commit must be on a remote branch (SOURCE.txt names it), `LFB_UNPUBLISHED_OK=1` to override.

    Scripts/nullGC.sh
    nullGC/nullGC_headless  nullGC/clipper.rbf  nullGC/clipper.mhz  nullGC/clipper-load
    nullGC/load_fpga_bitstream  nullGC/LICENSE.load_fpga_bitstream  nullGC/SOURCE.txt
    nullGC/LICENSE  nullGC/NOTICE  [nullGC/mem_wc.ko]

## Tests

    python3 -I -m unittest discover -s mister/tests      # or ctest -L unit (mister_launcher*)

The config store and its per game overrides, the game scan (SD / USB dirs, extensions, pruning), the mapping
codec, the pads.cfg writer (against DE10.md 5's example), device id suffixing, the nullGC command line, the
`/proc/iomem` check, and MiSTer restored on every path (fakes for the processes: an exception in the UI and in
the launch, a failed `clipper-load --post`, SIGTERM / SIGHUP, a dead tty (EIO stdout), a missing payload never
killing MiSTer), signal dispositions not inherited, the children's sessions, the timeouts. They parse
as Python 3.9 (MiSTer's).
