# hw-tests

These are small freestanding Gekko test programs, built as `.dol` files. Each one runs a list of checks, writes a result block to memory and ends with `b .` (a branch to itself). The same programs run in nullGC's headless test mode and on a real GameCube.

## Building

You need a PowerPC cross gcc and python3. `powerpc64-linux-gnu-gcc` (it gets `-m32`), `powerpc-linux-gnu-gcc` and devkitPPC's `powerpc-eabi-gcc` all work. You can also set `NGC_PPC_GCC`.

    cmake -S hw-tests -B build-hw && cmake --build build-hw

`scripts/update_hwtest_bins.sh` does the same build and copies the DOLs into `bins/`.

The root CMake includes this directory with `add_subdirectory`. It exports `NGC_HW_TEST_DOLS`, and its build target is `hw_tests`.

Without a cross gcc the root CMake runs the `hw_` tests on the prebuilt DOLs in `bins/` instead (`NGC_HW_TESTS_PREBUILT`, `AUTO` by default: re-checked on every configure, used when the DOLs are not built and `bins/` is checked out). After changing a test, run `scripts/update_hwtest_bins.sh`, commit in `bins/` and bump the submodule. The build is reproducible, and CI (`hwtest-bins-fresh`) fails when `bins/` is stale.

## Layout

- `crt0.S` is the entry point. `gc.ld` links it first, at 0x80003100. It clears bss and the result block, sets up a 16KB stack, then jumps to `test_body`.
- `gc.ld` puts text at 0x80003100, data right after it, then bss and the stack. `t_result` = 0x80002000.
- `test.h` holds the result block layout and the check macros. `t_lib.S` holds `t_check`.
- `tools/elf2dol.py in.elf out.dol` makes a proper DOL (7 text + 11 data sections, bss, entry). Its file layout mirrors memory, so the old raw load at 0x80003000 also works. `elf2dol.py --dump x.dol` lists the sections.
- `tests/smoke_*.S` and `tests/ext_*.S` are the phase 1 tests. Checks that caught CPU bugs fixed in phase 2 are marked `was:`.
- The phase 2 tests are grouped by prefix: `int_*` integer, `ls_*` loads/stores/cache, `br_*` branches and CR, `sys_*` exceptions, SPRs and timers, `fp_*` scalar FP, `ps_*` paired singles and quantized loads/stores. Each file's header says where its expected values come from.
- The phase 3 tests are named after the hardware block: `pi_irq`, `vi_timing`, `vi_xfb`, `si_pad`, `exi_ipl`, `exi_gecko`, `exi_mirror`, `mi_memcfg`, `dsp_mail_aram`, `dsp_aidma`, `ai_counter`, `di_nodisc`, `di_read`, `boot_disc`. They are `//ngc-no-oracle` (qemu has no GameCube hardware); their expected values come from public register descriptions, and checks that only hold for nullGC's own choices (RTC from `--rtc`, scripted pads, the inquiry reply, ...) are marked in each header. `tools/vi_xfb_ref.py` computes `vi_xfb`'s frame CRCs independently (`--check` keeps it in step with the `.S`).
- `boot_lowmem` (retail boot bring-up) boots from a test disc and checks the exception vectors the boot leaves before a title installs its own: a system call returns right after the `sc` with the MSR kept (retail apploaders and early OS code use `sc` as a sync point), and a decrementer exception taken with no handler of the title's returns into the code it hit.
- The phase 4 (gx) tests are `gx_*`. `gx.h` has the assembler macros that emit cp fifo commands through the gather pipe (`GX_FIFO_INIT`, `GX_BP`, `GX_CP`, `GX_XF_N`, `GX_XF_INDX`, `GX_DRAW` + `GX_U8/U16/U32/F32` vertex data, `GX_CALL_DL`, `GX_EFB_COPY`, `GX_TOKEN`/`GX_TOKEN_INT`/`GX_DRAW_DONE`, `GX_WAIT_FINISH`/`GX_WAIT_TOKEN`/`GX_WAIT_IDLE`, `GX_SET_BP`). The macros count the bytes they emit, so `GX_FLUSH` can pad to the 32 byte burst edge exactly. `gx_fifo` runs with the threaded consumer, `gx_fifo_inline` is the same body with `--gx-inline`. `gx_pe_irq` sends a token interrupt and a draw done with MSR[EE] off, checks how the pending state shows up, then turns EE on: the token and the finish must arrive as two separate interrupts. `gx_pe_irq_inline` is the same body with `--gx-inline`, and `gx_pe_irq_nodelay` with `--pe-finish-delay 0`.
- The PE interrupt register's status bits always read 0 on a Wii, so a pending token or finish only shows on the PI lines, while it is enabled. `GX_WAIT_FINISH` therefore enables the finish, polls the PI line, acks it and puts the enables back. Use it with MSR[EE] off or with the line masked in the PI. `GX_PE_LINES` reads the two lines.
- Every `tests/*.S` is a test, picked up by a glob, so adding one needs no CMake change. Markers on their own line in the source:
  - `//ngc-known-fail: 3,7` lists check ids that fail on nullGC for now. The `hw_` run passes only if exactly these fail.
  - `//ngc-disabled` registers the `hw_` run but disables it.
  - `//ngc-no-oracle` skips the qemu oracle build (paired singles and other Gekko-only ops, which qemu's 750 lacks).
  - `//ngc-args: --usbgecko --rtc 0` adds arguments to the `nullGC_headless --test` run. Several lines add up.
  - `//ngc-expect-stdout: <regex>` means the run's output must match the regex (CMake regex syntax). Each line adds one more regex.
  - `//ngc-frame-crc: <field> <crc>` adds `--frame-crc`. The run must print `vi: field <field> crc <crc>`, a CRC32 (zlib's) of that VI field's YUYV bytes as they are in guest memory, line after line.
  - `//ngc-gcm: [args]` also builds `<t>.gcm` next to the DOL, with `tools/mkgcm.py [--apploader apploader.elf] [args] <t>.dol <t>.gcm`. `apploader.elf` is built from `apploader.S` (and `apploader.ld`, if present, else text at 0x81200000) when that file exists. The run then boots the image with `--disc` and no DOL. `//ngc-gcm-with-dol` boots the DOL with the image inserted instead. Without `mkgcm.py` (or, with prebuilt DOLs, without the `.gcm` in `bins/`) the test is registered but disabled.
  - Tests that use any of the last four markers run through `run_test.cmake`. It still requires the `--test` result to pass (exit code 0).
- Exception helpers in `test.h`, for tests of interrupt sources (they need supervisor mode, which the DOL runs in):
  - `T_EXC_STUB vec` defines a real-mode handler `t_exc_stub_<vec>`. It records the count, SRR0, SRR1 and TBL in `T_EXC_SLOT(vec)` (at 0x80002400 + (vec>>8)*16) and returns with MSR[EE] off, so a level interrupt that is still asserted doesn't re-enter. The test then checks the record, acks the device and turns EE back on.
  - `T_EXC_ARM vec` installs the stub at the vector and clears its record. `T_EXC_INSTALL vec, handler` installs any handler.
  - `T_EE_ON` / `T_EE_OFF` set and clear MSR[EE]. `T_EXC_COUNT reg, vec` loads the count.
  - `tests/pi_irq.S` uses all of them (external interrupt from the PI bus error source, decrementer).
- `crt0_linux.S`, `report_linux.c` build the same test bodies as linux ppc32 binaries (see Oracle).
- `bins/` is the [nullgc-hwtest-bins](https://github.com/skmp/nullgc-hwtest-bins) submodule, the DOLs prebuilt.
- `homebrew/bins/` is the [nullgc-homebrew-bins](https://github.com/skmp/nullgc-homebrew-bins) submodule, homebrew DOLs (240p, Swiss, 3D demos built from source) with their licenses and sources. See `homebrew/SOURCES.md`.

## Result block

It sits at 0x80002000 (physical 0x2000). Every field is a big endian u32.

| Offset | Field |
|---|---|
| 0x00 | magic `NGCT` (0x4E474354), written last, after all checks |
| 0x04 | total checks run |
| 0x08 | passed |
| 0x0C | failed |
| 0x10 | id of the first failed check, 0 if none |
| 0x20 | `{id, actual, expected}` for the first 64 failures |

Ids are the first argument of `CHECK` in the source, so `grep "CHECK 23," tests/x.S` finds a failure. Id 9999 means the number of checks run didn't match the number assembled, i.e. a branch skipped some.

Writing tests: r3-r8, lr and cr0 are clobbered by every check, so keep test values in r9-r31. `CHECK_CR` reads a cr field through branches (it predates mfcr in the interpreter).

## Oracle

When `qemu-ppc-static` (or `qemu-ppc`) is found, every test without `//ngc-no-oracle` is also built as `<name>_linux.elf` and registered with ctest as `hw_oracle_<name>`. This runs it under `qemu-ppc -cpu 750`. All expected values pass there:

    cd build-hw && ctest

## Real hardware

Load the DOL with any DOL loader (Swiss, an SD Gecko, etc). It runs with no OS and no video, so read 0x80002000 back with a USB Gecko or a debugger. The smoke/ext programs only use user-level integer ops and touch nothing outside mem1. The `sys_*`, `ls_sys`, `ls_wpar`, `int_trap`, `fp_gekko` and `ps_gate` tests run in supervisor mode and install exception handlers at 0x80000300-0x80000C00. `ps_arith` and `ps_quant` also use supervisor instructions (mtspr HID2/GQR, mtmsr). No GameCube has run these tests yet. A Wii has, see below.

### On a Wii

`wii/` runs the tests on a Wii over the network:

    hw-tests/wii/build.sh out && WII=<ip> hw-tests/wii/wiimon.py load out/mon.dol
    cmake -S hw-tests -B build-wii -DNGC_HW_WII=ON && cmake --build build-wii
    cd build-wii && WII=<ip> ../hw-tests/wii/wiimon.py run {smoke,int,br,ext,ls,sys,fp,ps}_*.dol

- `load` sends the monitor to the Homebrew Channel, which must be open. The monitor stays resident and takes back control after a test, a crash, or a hang with MSR[EE] on. A hang with EE off needs a reset of the console.
- `run` only takes these groups. It refuses the whole list, before it connects, if any other test is in it. `--force` overrides that.
- **The `gx_*` and phase 3 tests can hang the console so that it needs a power cycle.** `gx_pe_irq` did. `gx_copy_tex` sets PE format 3 (BP 0x43): a Wii locked up right after a scene with format 2, seen once, and 3 is untested. `wii/gx.py` refuses both formats.
- `wii/dsp_vec.py` (one instruction at a time) and `wii/dsp_prog.py` (small ucodes) probe the audio DSP, see `docs/hw/DSP.md`. They need `NGC_DSPASM` (`tools/dspasm`), write only 0x80100000-0x80FFFFFF, and take a nullGC executable in place of the Wii: run a new probe there first. **The `ax` group hung the Wii's accelerator once**: every ACDSAMP read after it timed out, through DSP resets, though the monitor went on. Run it last, and power cycle after it if `pcm` then times out.
- `wii/gxk.c` is the GX probe kernel of `wii/gx.py`. Its flag 16 pulses the Hollywood graphics reset (HW_RESETS bits 12-13) before the GP reset, only when HW_AHBPROT bit 31 gives the PPC that access (under the Homebrew Channel the monitor reads AHBPROT FFFFFFFF, RESETS 07FFFFFF). It is meant for a GP that the plain reset does not bring back, before a power cycle, and is **untested**: no wedge came after it was written. What wedged the GP so far is listed in `docs/hw/GX_RASTER.md` (hardware notes).
- `NGC_HW_WII` links the tests at 0x80004000 (IOS keeps writing to 0x800031A0) and makes them return to the monitor. nullGC runs the normal build.
- `sys_tau` expects other values there: the Wii's CPU has the thermal registers but no sensor, so TIN stays 0.
- All the `smoke_*`, `int_*`, `br_*`, `ext_*`, `ls_*`, `sys_*`, `fp_*` and `ps_*` tests pass on a Wii.
- The `gx_*` and the phase 3 tests do not pass there yet. The last try of `gx_fifo` failed, and `gx_pe_irq` hung the console. The cause is not known. The PE register's behaviour itself was measured separately, see `docs/hw/PE.md`. `wii/pe.py` repeats that, and passes on a Wii.
- `fp_vec.inc` and `fp_mem.inc` hold operands and the results a Wii gave for them. `docs/hw/FPU.md` describes the rules behind them.
