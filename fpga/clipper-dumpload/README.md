# clipper-dumpload

The ARM-side test program for clipper-rtl-lite on the DE10-Nano. It runs a golden vector (`docs/fpga/GOLDEN.md`) on
the board's core and checks every expected output bit for bit, the way `core_sim` runs it in Verilator. It is based
on polly2-rtl's `driver/polly2_dumpload.c`.

## Files

| File | What |
|---|---|
| `clipper_regs.h` | The register window (`COMMANDS.md` 2, `RTL.md` 4.10, 6.14) and the DDR3 layout (`COMMANDS.md` 3.2, `RTL.md` 7.5), plain C |
| `clipper_drv.h`, `clipper_drv.cpp` | The driver, with no golden vector code: `clipper_io` (the core's bus), the start registers (`clipper_start`), the ring (`clipper_ring_cmd`: JUMP / NOP at the end, waits for RPTR), the STATUS.IDLE wait, SOFT_RESET, the state line. The vector run below and nullGC's clipper backend (`src/gc/gx/clipper/`, `docs/de10/BACKEND.md`) both sit on it |
| `clipper.h`, `clipper.cpp` | The ARM's side of a vector run on the driver: INIT through DBG, MEM / DDR records, every check, the XFB dumps, the frame times. `core_sim` links the same file, so the sequence that passes in Verilator is the one that runs on the board |
| `clipper_hw.cpp` | The board's io: the lightweight bridge and the DDR3 window through `/dev/mem`, and the IRQ. When `/dev/mem_wc` exists (mister-utils' `mem_wc.ko` loaded) the DDR3 window is mapped through it, write combining, as minicast maps its memory; the `dsb` before every register write is the barrier the doorbell needs |
| `dumpload.cpp` | The program: its options, `--selftest`, the loop |
| `main.cpp` | `main` for the board build |

`core_sim` (`fpga/sim/core`) puts its own io (`core_io.cpp`: the Verilated register port and the DDR3 model, shared
with `nullGC_clipsim`) and hooks (the model with `--model`, `--sr`) under the same `clipper_pass`. `core_sim --dumpload <args>` runs this program's
`main` logic on the Verilated core instead of `/dev/mem`. The output of `core_sim` itself is byte for byte what it
was before the splits (`clipper.cpp` out of `core_tb.cpp`, then `clipper_drv.cpp` out of `clipper.cpp`), clock counts
included.

`clipper_drv.cpp` and `clipper_hw.cpp` are also compiled into `ngc_core` on Linux (the top level `CMakeLists.txt`), so
the armhf `nullGC_headless` needs none of `fpga/`; the `clipper` library takes them from there.

## Build

- Native (part of the tree's CMake build, Linux only): `ninja clipper-dumpload`. It builds and parses its options,
  but it can only reach a core on the board.
- armhf (cortex-a9, hard float, static, so the MiSTer image's glibc version does not matter):

      make -C fpga/clipper-dumpload [CROSS=prefix] [OUT=path]

  The Makefile uses the MiSTer toolchain (Arm's gcc-arm-10.2-2020.11 arm-none-linux-gnueabihf, what the MiSTer
  kernel is built with, as polly2-rtl and `cmake/toolchains/armhf-mister.cmake`) from `~/toolchains` or `/opt`
  when it is there, else the distro's `arm-linux-gnueabihf-` (`sudo apt install g++-arm-linux-gnueabihf`).

  A cross build of the tree with `cmake/toolchains/armhf-mister.cmake` builds it too, but only when it finds
  `qemu-arm` (the toolchain's `CMAKE_CROSSCOMPILING_EMULATOR`, which `fpga/` needs). Without it, use the Makefile.

## Run on the board

1. Load the bitstream as `docs/fpga/BOARD.md` 9 describes: `fpga/board/de10nano/build.sh` makes `clipper.rbf`; note
   the core clock it was built for (`--clk`, 100 MHz by default; `--mhz` defaults to the board's CLK_KHZ). Stop the
   MiSTer main program first (`killall MiSTer`). Without the MiSTer framework it would reload a core and write the
   framework's DDR3 regions.
2. Linux must leave the core's DDR3 alone. The core uses 0x30000000-0x35FFFFFF (`clipper_regs.h`). The MiSTer
   wiki asks cores to stay in 0x30000000-0x3FFFFFFF, but the kernel's reservation is not verified (`BOARD.md` 9.6).
   Check `grep "System RAM" /proc/iomem`: it must end below 0x30000000. If it does not, boot with `mem=768M` or add
   a reserved-memory node.
3. Copy the binary and a vector, then run it as root (it needs `/dev/mem`):

       scp clipper-dumpload cube_tex.ngv root@de10:
       ./clipper-dumpload --selftest
       ./clipper-dumpload --mhz 75 cube_tex.ngv --dump /tmp/x

Vectors are recorded with `nullGC_headless --gx-golden <file> --gx-golden-frames skip:count` (`GOLDEN.md`), or by
the ctests (`build/fpga/sim/core/core_*.ngv`, `gold_unit.ngv`). Retail vectors stay local.

### Options

| Option | |
|---|---|
| `--selftest` | The bring-up checks, with no vector (below) |
| `-q`, `-v` | Summary and counts only; with `-v`, a tile map at each tile mismatch |
| `--dump dir` | Each XFB copy as `dir/xfb_<n>.ppm`, YUYV -> RGB with the VI's conversion (`board_vi.h`) |
| `--frames n` | Stop after n frames (end-of-frame MARKs) |
| `--fwd 0\|1` | Guest RAM byte order (CTRL.GUEST_FWD). Default 0: reversed below GUEST_TOP 0x35800000 |
| `--loop n` | Run the vector n times, with a SOFT_RESET before each pass |
| `--mhz f` | The core clock (default the board's CLK_KHZ, BOARD_REV 2; else 75). Pass the clock the bitstream was built for. It turns the wall clock into clocks, for the timeouts and the `clock` in messages |
| `--hdmi-mode 1080p\|480p\|576p\|480i\|576i` | The board's HDMI out (HDMI_MODE, `BOARD.md` 9.9, 9.10), left as it is without this (nothing set since the load: 1080p). Exit 3 for one the bitstream doesn't have. A dump's frame on 480i / 576i: every other line a field |
| `--hdmi-csync` | 480i, 576i: composite sync on hsync's pin |
| `--clipper-strips auto\|on` | The prims the core takes: by its VERSION, a core that says 2 is asked first, as the first trial bitstreams take strip and list records too (`COMMANDS.md` 5.4.2; auto). on: only a core with those; exit 3 when it isn't what the option says. A vector of another kind stops at its first SEGMENT and names the `--gx-prims` to record it with |
| `--max-clk n` | Stop after n (estimated) clocks |
| `--irq dev` | `/dev/uioN` (`uio_pdrv_genirq` on GIC 73, level high), `/dev/mem_wc` (nullGC's `mem_wc.ko`, abi 2: the line masked at each interrupt, SIGUSR1) or `/dev/polly2` (polly2-rtl's `polly2.ko`, SIGUSR1). Default: the line's terms are polled (IRQ_STATUS & IRQ_MASK, CTRL.IRQ_EN) |
| `--no-vi` | Leave the VI alone. By default each XFB copy is put on the VI (VI_XFB / SIZE / STRIDE / CTRL), so the frames show on HDMI |
| `--no-frame-wait` | No wait for idle at a frame's end, and so no frame times |

Exit code: 0 for 0 mismatches, 1 for mismatches, 2 for bad arguments or an unreadable vector, 3 when `/dev/mem`
cannot be mapped, SOFT_RESET never finishes, or the core isn't one to start (`--clipper-strips`).

## What it does

- **Mappings:** the bridge window 0xFF200000 (4 KB) and the DDR3 window 0x30000000 (96 MB), both from `/dev/mem`
  with `O_SYNC`. That mapping is uncached, so there is no flush anywhere. It is strongly ordered only when the
  range is not Linux RAM (`/proc/iomem`, Run 2 above); on RAM pages the kernel maps it Normal non-cacheable, where
  loads may complete out of order. So a `dsb` comes before every register write (the doorbell rule, `COMMANDS.md`
  4.1) and after every register read (a STATUS.IDLE poll before the DDR3 reads it allows). The window is device memory, so copies use
  aligned 32-bit accesses (bytes only at unaligned ends), never `memcpy`. Uncached reads are slow, so the tile checks
  dominate the wall time. That is fine for a test.
- **Start (each pass):** SOFT_RESET first, whatever ran before. Then `COMMANDS.md` 12.1, exactly as `core_sim`:
  CTRL 0, RING_BASE / SIZE, FENCE_ADDR, GUEST_TOP / SIZE, TMEM_BASE, EFB_BASE, CTRL (GUEST_FWD, IRQ_EN),
  IRQ_MASK 3, wait for IDLE. At INIT: the tiles and TMEM into DDR3, every tile state cleared, the copy ring and the
  TLUT through DBG, then RUN.
- **Records:** MEM is written into guest RAM in the reversed or forward layout. DDR is written at its phys address.
  Both wait for IDLE first when a command is still queued. CMD goes into the ring, followed by the doorbell. The
  program never inserts a command of its own.
- **Waits:** completion is STATUS.IDLE, polled every 256 clocks. The vectors' commands carry no IRQ flag, and adding a
  FENCE would change the stream (a FENCE after a ZDEAD SEGMENT is error 0x05). The IRQ is checked by `--selftest`
  (an IRQ FENCE and an error, each waited for on the line). An ERROR or a timeout stops the run (a stopped core answers no DBG or aperture read: none is made after it). The program then
  prints STATUS, RPTR, WPTR, ERR_INFO / DATA, FENCE_DONE and the PERF line, and SOFT_RESETs the core. Ctrl-C also
  SOFT_RESETs it.
- **Checks:** CHECK_TILES, CHECK_RAM, CHECK_TMEM, PEEK, and at the end STATUS, FENCE_DONE and the fence word, as
  `RTL.md` 7.5 describes. Mismatches print as in `core_sim`. The first 20 are printed with tile, x, y, plane, the
  DUT's word and the expected one.
- **Frames:** at each end-of-frame MARK the program waits for IDLE and reads PERF 0 (core clocks busy) and the
  wall clock. It reports busy clocks a frame and milliseconds a frame. The milliseconds include the ARM's
  uncached writes and checks, so they are not the core's speed: the clocks are.

### `--selftest`

These checks need no vector. They are run first on a new bitstream.

1. ID = 0x4E475831, VERSION, BOARD_REV. A wrong ID stops here: the bitstream is not loaded, or the bridge is
   still in reset.
2. SOFT_RESET finishes.
3. The base registers read back.
4. 64 KB of DDR3 at 0x33000000 reads back (the ARM alone).
5. A NOP then a FENCE: FENCE_DONE and the fence word in DDR3 (the core's F2SDRAM read and write), RPTR.
6. Stale interrupts drained (a line still up after 64 is a mismatch). A FENCE with FLAGS bit 0: the interrupt within 10 M clocks, IRQ_STATUS bit 0, cleared by W1C, the line low.
7. The EFB aperture after SOFT_RESET (every tile a pending clear to 0): a poke at (5, 7) reads back, (6, 7)
   reads 0, and the tile in DDR3 holds both.
8. An unknown OP: ERROR, code 0x01, ERR_INFO = its ring offset, IRQ_STATUS bit 1, the interrupt. SOFT_RESET
   then clears ERROR, the ring pointers and IRQ_STATUS. PERF_CTRL clears PERF 0, which stays 0 while idle.
9. 75% colour bars, a 640 x 480 XFB at guest 0x100000, on the VI. The raster's line must move and VI_STATUS must
   show no underrun. Check HDMI by eye.

### Expected output

`core_sim --dumpload --selftest`, in simulation (no board registers):

    clipper-dumpload: ID 4E475831 , VERSION 00000002
    clipper-dumpload: selftest : 24 checks , 0 mismatches , 2 interrupts

On the board the first line adds `BOARD_REV 1`, and there is one more check (the VI) and the colour-bars line.
The simulation has no board registers (reads of 0x100 and up return 0, writes are dropped) and polls the interrupt
line: the VI, BOARD_REV, `--irq` (uio, mem_wc.ko, polly2.ko) and the `/dev/mem` io run only on the board.

A vector (`gx_golden`'s, in simulation through `core_sim --dumpload`, `-q`):

    clipper-dumpload: VERSION 2 , --gx-prims compact
    clipper-dumpload: tile 180 : 125 words differ in an INEXACT segment (reported , resynced)
    clipper-dumpload: tile 183 : 125 words differ in an INEXACT segment (reported , resynced)
    clipper-dumpload: .../u.ngv : 1616 checks , 0 mismatches
    clipper-dumpload: PERF 0:1841508 1:13 2:558 3:2107 26:16 27:3 28:0 29:337 30:103507 31:769921
    clipper-dumpload: 9 frames : 193526 busy clocks a frame (PERF 0) , 790.909 ms a frame (the ARM's writes and checks too) , 1.3 frames a second
    clipper-dumpload: 7.71 s , 9 xfb copies , 0 interrupts

The INEXACT lines are expected (`GOLDEN.md` 4.7): they are reported, not failed. On the board, the checks and
mismatches must be the same as in simulation. Busy clocks can differ a little, because DDR3 timing differs; the ms
are the board's.

## ctests (`fpga/sim/core`)

- `dumpload_sim_selftest` runs `core_sim --dumpload --selftest`.
- `dumpload_sim_unit` runs the `gx_golden` vectors through `core_sim --dumpload` on a slow DDR3 (latency 100-200,
  30% waits).
- `core_st2_*` run a core with STRIPS 2 and vectors of its kind (`ngv_strips`), and each wrong pair; `NGC_SIM_VERSION` gives the simulated core
  another VERSION, as the first trial bitstream's.
- `dumpload_sim_cube_tex` (`full`) runs the cube_tex homebrew vector with `--dump`. It needs `xfb_1.ppm`.

Each one passes on `clipper-dumpload: ... checks , 0 mismatches`. Each one fails on a mismatch, on `srst w/ mem
busy` from the bench, or on any step's exit status (a missing PPM included): ctest ignores the exit status once a
pass regex is set, so a failed step prints `dumpload_sim: a step failed`.

Not covered: the INIT TLUT load (DBG target 1, write only). No vector draws from a palette loaded before its INIT
without loading it again, so a wrong TLUT word there passes every test.
