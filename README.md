# nullGC

[![ci](https://github.com/skmp/nullGC/actions/workflows/ci.yml/badge.svg)](https://github.com/skmp/nullGC/actions/workflows/ci.yml)

## Status (2026)

Development has restarted. The goal is a portable GameCube emulator whose primary target is MiSTer, where the ARM side runs the CPU and an FPGA renderer draws.

| Platform | Role | Rendering |
|---|---|---|
| MiSTer (DE10-Nano, 2× Cortex-A9) | Primary target | FPGA (clipper-rtl-lite, a Flipper implementation) |
| Linux x86-64 | Development | WebGPU (wgpu-native) |
| wasm | Planned | WebGPU (emdawnwebgpu) |
| PS3 (PSL1GHT) | Planned | RSX |

Core design:
- **Guest memory** is byte-reversed (negative addressing), so big-endian accesses need no byte swaps. One base register at `ram_top - 4` addresses RAM as `[base - addr]` and the emulator context as `[base + offset]`. RAM sits in a 512 MB fastmem window.
- **GX FIFO**: the write-gather pipe stores into a FIFO in guest RAM. A second thread consumes it, does T&L and submits screen-space primitives to the backend.
- **Gekko CPU**: an interpreter first. Paired singles are stored as two doubles. The dynarec comes later, with an IL that also supports a wasm backend and AOT use.
- **Dynarec status**: P2 of `docs/dynarec/DESIGN.md` (sec. 23.5) on x86-64 and P4 (sec. 23.6, `docs/dynarec/A32.md`) on armv7 (the MiSTer's Cortex-A9). `--cpu jit` runs native code for every region: the nir IR is lowered to x86-64 or A32 rows, allocated by NRA v2 (checked by its validator) and emitted into a 24 MB translation cache with linked exits and per-block timing. On x86-64 memory goes through helper calls and FP/PS through interpreter calls (both P3). On A32 memory accesses are inline (fastmem where the guest window fits), FP/PS is native, and hot loops become regions of several blocks (`docs/dynarec/A32.md` A.17, A.18); its floating point is fast rather than exact by default (`--fp`). The A9 has no hardware divide, so the integer divides are helper calls there. Every hw test and every homebrew frame CRC matches the interpreter, and `--jit-lockstep` (each block checked against the interpreter) is clean on all of them, natively on x86-64 and under `qemu-arm -cpu cortex-a9` on A32 (there without unlimited3d, too slow under qemu for ctest). It runs on a DE10-Nano (the r3 test builds). `--cpu irint` (the IR interpreter) remains the oracle.
- **Retail discs**: the first retail image tried (Animal Crossing, NTSC-U, an NKit image) boots through the HLE IPL and its own apploader to the Nintendo logo and the title screen ("Press START!"), with rendering, on both `--cpu interp` and `--cpu jit`. There is no sound: its audio ucode runs on the generic DSP HLE, which only keeps the mailbox handshakes going. Memory cards are not emulated. A second one (Rayman 3, NTSC-U, NKit) goes through its menus with "continue without saving", the intro FMV, the loading screen and into its first level, rendered, on `--cpu jit` (that took the PE finish latency below, whose likely real cause is fixed since); also silent. A third (Super Mario Sunshine, NTSC-U, NKit) plays its intro FMV and goes through the title screen and the file select into its first level; its audio ucode has its own HLE (`src/gc/dsp/dsp_f355.cpp`), which speaks the whole protocol and tracks the voices but mixes silence.

Roadmap:
0. Portable build: CMake, platform layer, the Python opcode generator in `ovh/`
1. Negative-addressing memory and the unified context
2. Complete Gekko interpreter, exceptions and timers
3. Hardware: interrupts, VI, DSP/AI/DI/SI/EXI
4. GX FIFO thread and T&L
5. WebGPU backend, then MiSTer and the FPGA

The original 2006 description follows.

## Original (2006)

An experimental Nintendo GameCube emulator for Windows, written in C++ in August–September 2006 by drk||Raziel during nullDC's closed-source years. It comes with a small C# tool that generates the Gekko (PowerPC) opcode tables. It is a GameCube side branch of the nullDC family and reuses nullDC's infrastructure: `stdclass` ("modified from nullDC", in the 4th commit) and the `_vmem` virtual memory code.

## Where it fits

drk||Raziel's emulators, oldest first:

| Project | Years | What it is |
|---|---|---|
| dctest | before 2003 | The first Dreamcast emulator attempt. |
| dc4ever | 2003–2005 | The second Dreamcast emulator, in C#. nullDC took ideas from it, and one of its 2005 lines still survives in nullDC 3. |
| nullDC | 2005–2013 | The plugin-based x86 Windows Dreamcast emulator. Closed source until May 2010. |
| **nullGC** | **2006** | **This repo: a GameCube emulator built on nullDC's base code. It was never finished.** |
| nullDC/e (nullDCe) | late 2008– | A fork of the nullDC core for PSP, Wii and PS3. |
| reicast | 2013–2021 | The newdc / nullDC-Android rewrite, with about 40% of its lines from nullDC. It was later forked as flycast. |
| nulldc-rust | –2025 | A Rust Dreamcast emulator (package `nullDC` 2.0.0-pre), with a WebSocket debugger backend. |
| nullDC 3 | 2023– | Built on reicast as of December 2021, and the reference for the fpgadc hardware work. |

nullGC has no descendants. None of its code is known to have gone back into the Dreamcast lines. What it shares with them is the nullDC 2006 groundwork it started from, and an approach it tried first: opcode decoders generated from a table, and a block-based dynarec with an IL in front of the backend.

## Layout

- `src/` is the emulator (CMake, see Building).
  - `src/gc/gekko/`: the Gekko CPU. It has interpreter opcodes, SPRs, and gisa, the opcode table the interpreter (and the coming dynarec) decodes with: `gisa_ops.def` holds one bit-pattern row per op, parsed by `constexpr` code (`gisa_cx.h`) into masks, operand fields, use/def, flags, memory info and a decode tree (`gisa.h` is the API). Events and interrupts are delivered between guest blocks (after a branch or other block-ending op, an exception, or 64 ops), the rule the dynarec will share; `--cpu-exact-events` delivers them after every instruction.
  - `src/gc/jit/`: nir, the dynarec's IR core (design sec. 3-6). One 16-byte node for guest, mid and host ops, op rows in `ops_*.def`, a text form with a parser and a validator, the pass manager with profiles as data, the region former and the lifter core. `--cpu irint` runs guest code through it: regions are lifted (every instruction the lifters don't cover yet runs as an `interp` node) and interpreted by irint, the oracle the later backends are checked against. `src/gc/jit/README.md` maps the modules.
  - `src/gc/gekko/rec_v1/`: the start of a dynarec, with a block manager, basic blocks and an opcode analyser. It is x86-32 MSVC code and is not built (`NGC_DYNAREC`).
  - `src/il/`: an intermediate language for the dynarec, with a stub compiler. Not built either.
  - `src/gc/{pi,mi,vi,si,exi,dsp,ai,di}/`: the hardware blocks, each with a typed state struct (`<blk>_state.h`) in the context and `<blk>_read/_write` handlers (`src/gc/mmio.h`). `cp/` and `pe/` are register storage until phase 4.
  - `src/gc/host/`: the interfaces to the frontend: video out (VI field descriptors, frame CRC/dump, pacing), audio sink, pad state.
  - `src/gc/mem/`: guest memory (`gmem.h`), the effective address decode, the MMIO dispatch and the write-gather pipe.
  - `src/gc/gc_context.h`: the emulator context (CPU registers, hardware block state), kept in the same allocation as guest RAM.
  - `src/gc/bootrom/`: an HLE IPL ("no BIOS"): Dolphin OS low memory, the exception vectors a title can hit before its OS installs its own (a system call handler, a decrementer return) and CPU state for DOLs, and a disc boot that runs the disc's apploader.
  - `src/platform/`: threads, locks, time and page allocation. POSIX, with a PSL1GHT stub.
  - `src/frontend/sdl/`: the SDL2 window. The core does not include SDL.
- `tools/iplfont/` generates the IPL ROM fonts (Python + Pillow), with its own Yay0 encoder.
- `ovh/` is the "nullGC opcode helper/verifyer", now a Python script; the C# version is retired. It reads the opcode description in `ovh/gekko_ops.txt` and generates:
  - the opcode list, as an X-macro (`GEKKO_OP(name, "disasm", primary, mask, key)`)
  - the ID enum
  - the decoder: a table on the primary opcode, a second table on the extended opcode, then a strict mask + key match

  It also checks the description (no overlaps, every key decodes to itself) and fuzzes the decoder against a linear scan. `ovh.py --check` fails if the checked-in files are stale. The interpreter now decodes with gisa; the ovh decoder stays as an independent cross-check (`tests/gisa_test.cpp` asserts the two tables agree).
- `docs/dynarec/DESIGN.md`: the dynarec design, with the owner decisions and what has landed (sec. 23.1).
- `tests/`: C++ unit tests, built into `ngc_unit` and run by ctest.
- `hw-tests/`: small freestanding PowerPC test programs, built into DOLs, that leave a result block in RAM. The expected values come from running the same code under qemu's 750 model, from the Gekko/750CL manuals where qemu doesn't model the op (paired singles, exceptions, Gekko FP details), or from captures on a Wii (`fp_vec`, `fp_mem`).
- `cmake/toolchains/`: i686, big-endian ppc64, MiSTer (armhf) and PSL1GHT (untested) cross builds.

## Features

- Loads a `.dol` executable, or boots a GCM disc image through the HLE IPL and the disc's apploader, and runs it on a separate emulation thread. No Nintendo IPL code is used; arena low (0x80000030) is left at 0 like a retail boot, so SDK titles use their own linker arena.
- Interprets all 222 Gekko opcodes: integer, branches and CR, loads/stores (string, byte-reverse, lwarx/stwcx.), scalar FP with FPSCR exception/status bits and rounding modes, paired singles and quantized psq loads/stores.
- Exceptions per the 750CL manual: program (trap, illegal, privileged, FP enabled), FP unavailable, decrementer, system call, alignment and DSI where Gekko raises them, external interrupt, rfi.
- A cycle scheduler (Gekko core cycles) drives the time base and decrementer (core/12).
- Locked L2 cache scratchpad at 0xE0000000 with its DMA, and the write gather pipe (HID2[WPE] and WPAR gate it). Address translation is still the fixed BAT mapping, BAT SPRs are stored only.
- PI interrupt controller (INTSR/INTMR, the external interrupt line, raisable from any thread), MI register storage.
- GX: the CP FIFO in guest RAM is consumed by a second thread (or on the CPU thread with `--gx-inline`), with back-pressure, breakpoints, link mode and the reconfig handshake. All CP opcodes and display lists; a vertex loader for every attribute and format, built as a cached plan per VCD/VAT; software T&L (matrices, both lighting channels, all texgens, clipping, culling, lines and points); PE tokens and draw done as interrupts (draw done with a GP latency).
- GX triangle setup, 32×32 tile binning and the per-pixel model (`src/gc/gx/setup/`) are shared by the renderers: everything per pixel (coverage, Z, colors, texture coordinates, fog) is integer math that a GPU can reproduce with 32-bit operations, so every backend produces the same bits. The rules (1/12 pixel grid, clipping, interpolation, texture filtering, TEV, fog, blending, EFB copies) are those measured on a Wii, see `docs/hw/GX_RASTER.md`, `docs/hw/GX_PIXEL.md` for the arithmetic step by step, and `docs/hw/GX_CP.md` for the command processor, FIFO and vertex loader.
- GX WebGPU backend (`src/gc/gx/webgpu/`, `NGC_GX_WEBGPU`, wgpu-native, standard `webgpu.h` only): compute shaders only, no fixed-function rasterization. One workgroup per 32×32 tile walks its triangles in order. The EFB and the texture cache are storage buffers, and the cache holds raw guest texture bytes that the shader decodes (every format, TMEM preloads, TLUTs). Full TEV with indirect texturing, Z/alpha/fog/blend/logic/dither and EFB copies (to XFB and to every texture format, clear) run on the GPU. Output is bit-identical to the software renderer, which `--gx-backend sw+webgpu` checks while running.
- GX software renderer (`src/gc/gx/sw/`, the reference model for the later backends): 32×32 tile binning, top-left fill rule on a 1/12 pixel grid, perspective-correct texture coordinates, full TEV with indirect texturing, all texture formats with TMEM preloads, TLUTs, mipmaps and filtering, Z/alpha test, blending and logic ops, fog, dither, the three EFB formats, EFB copies to XFB and to every texture format, and CPU EFB peek/poke. Fast paths (constant color and depth computed once per primitive, one TEV evaluation for a primitive whose TEV inputs are all constant, whole-tile and span fills, no work for texture coordinates and samples nothing reads, EFB copies that decode each line once) give the same bits as the generic code, which `--gx-sw-generic` selects to check them. Rasterization is deferred and tile-parallel on `--gx-sw-threads N` threads: by default the host CPUs this process may use (affinity and cgroup quota) minus the CPU thread and the GX thread, at most 8, so it stays serial with 1-2 CPUs inline or 1-3 threaded. A draw is set up and its textures resolved when it is submitted, then its primitives are queued on the 32x32 tiles they touch, in submission order. The queue drains before EFB copies, EFB peek/poke and the texture cache misses that need it, and draw done and tokens do not wait for it, so the output is the same bits as the serial path. `--gx-trace` and `--gx-golden` runs are always serial. Output is bit-identical on every host and in threaded and inline mode, field for field: the CPU syncs with the GX thread wherever it can observe GX work (CP/PE/PI registers, interrupt checks, EFB access, VI scan-out), so GX work takes no emulated time in either mode. The one exception is the PE finish (draw done): it is raised a fixed latency (`--pe-finish-delay`, 2048 CPU cycles by default) after the CPU syncs with it. The value is an empirical stand-in for the GP pipeline delay, not measured on hardware, and it does not scale with the GP work queued before the draw done. The delay was added for a retail game that lost a finish and hung. The likely cause was different: nullGC returned the token and finish status bits when the PE interrupt register was read, so a handler that wrote back what it read acked both. On a Wii those two bits always read 0, and nullGC now does the same. The game has not been tried again without the delay, so it stays. A guest that reads RAM written by the GX (EFB copies), or rewrites RAM the GX still reads, without first waiting for a draw done or token can see different results in the two modes.
- VI: timing from the registers (NTSC/PAL, interlaced/progressive, the doubled clock for 480p), VCT/HCT from the scheduler clock, DI0-DI3 display interrupts, framebuffer address/stride/size decode. Each field goes to the presenter as a descriptor (XFB address in RAM, stride, size); on the MiSTer's HDMI output, 480i whose fields share a frame buffer is shown as 480p, or the fields with scanlines (`--deinterlace`, `--scanlines`), or it goes out as it is at 15 kHz for a CRT behind an HDMI to VGA adapter (`--hdmi-mode 480i|576i|guest15`); the SDL frontend converts YUYV to RGB on its own thread and paces to the field rate.
- SI: 4 channels, polling synced to VI lines, COMCSR transfers; standard controllers from the SDL keyboard/game controllers or a script.
- EXI: 3 channels with immediate and DMA transfers, the registers repeated every 0x40 bytes (libogc2 polls a transfer through that mirror); IPL device with RTC, SRAM and UART, AD16, an optional USB Gecko in slot B; memory card slots are empty. The IPL ROM reads 0 except for the two font regions, which hold our own Windows-1252 and Shift-JIS fonts (Yay0, in the layout the SDK's font loader expects), rendered by `tools/iplfont` from DejaVu Sans and Noto Sans JP.
- DSP interface: mailboxes, CSR, 16 MB ARAM with its DMA, AI DMA into the audio sink. The DSP itself is HLE: the boot handshake, ucodes identified by a hash of their IRAM image, a generic fallback. The generic ucode serves interrupt-driven drivers (libogc/SDK task model: DSPINT with its mails) and polled ones (the driver spins on the DSP mailbox with no DSP handler yet: the ready mail comes without DSPINT, and each batch of commands gets one answer mail when the driver polls for it).
- AI: sample counter and AIIT interrupt computed from the scheduler clock. DVD streaming audio (0xE1 tracks, ADPCM) mixed with the AI DMA.
- DI: drive commands (inquiry, read, seek, request error, stop motor, audio status) with timing, no disc by default, a GCM image read on demand with `--disc`, which also boots it (HLE apploader run).

## Notes

- This is an unfinished, early-stage emulator. GX renders through the software renderer by default (the WebGPU backend is optional and waits for a GPU readback on every EFB copy), and the DSP is HLE only. The dynarec and IL were still being designed when work stopped, and the last commit reads "god , im sooo bored".
- The program to run is given on the command line: `nullGC [options] [file.dol]`; `--help` lists the options. The interpreter is the default core. An invalid opcode raises a program exception, as on hardware; `--halt-on-invalid` logs it and stops the CPU instead, and the run exits with code 4.
- Options: `--frames N`, `--dump-frame N file.ppm` and `--frame-crc` (CRC32 of each field's raw YUYV bytes) for headless checks; `--screenshot-dir dir` (Print Screen, F12 too in the SDL window, or a pad button of `--pad-map` saves the picture there as `<date>_<time>-<game id or dol name>.png`: the XFB at the game's own size, both fields when they share a frame buffer, else a field with its lines doubled, with `--stats-band`'s band above it); `--unthrottled`; `--pads N` and `--input script` for controllers; `--usbgecko`, `--rtc S`, `--sram file` and `--ipl-font-off` (the whole IPL ROM reads 0) for EXI; `--wii-fifo` gives the PI/CP FIFO registers the widths measured on a Wii (29 bit, wrap flag bit 29) instead of the GameCube's 26 bit layout; `--disc image.gcm` (boots the disc when no DOL is given); `--wav file`; `--audio-stretch on|off` (on: the sound played is as slow as the guest, at the same pitch, and as fast too without a speed limit; not the `--wav` file, and off with the deterministic modes); `--time-rec video|audio` (guest time is the cycles executed, or follows the real time so that the sound keeps its speed on a slow host) and `--fps-target auto|60|50|30|25` (with `video`: the first draw done or token interrupt after a copy to the XFB comes no earlier than that rate allows), neither with the deterministic modes (`--test`, `--frame-crc`, `--jit-lockstep`, `--cpu-exact-events`, tapes, traces); `--trace-mmio` prints every hardware register access. GX: `--gx-inline` runs the FIFO consumer on the CPU thread (for single-core hosts; the default threaded mode gives the same results), `--gx-backend sw|null|webgpu|sw+webgpu` (the last two in `NGC_GX_WEBGPU` builds; `sw+webgpu` runs both and compares the EFBs, `--gx-compare every|sync` sets when, `--gx-compare-dump prefix` writes both EFBs as PPM on the first mismatch). `--gx-sw-threads N` sets the software renderer's raster threads (1 is serial) and `--gx-sw-generic` turns off its fast paths; both give the same bits.
- `--test` stops at a `b .`, prints the hw-tests result block and sets the exit code. It implies `--halt-on-invalid`.
- Choices where the manuals leave results undefined: divw by 0 or 0x80000000/-1 gives 0 or -1 by the sign of rA, divwu by 0 gives 0.
- FP and paired singles give the bits a Wii gives: results, FPSCR, the estimate tables, denormals, NaNs and the alignment exceptions. `docs/hw/FPU.md` has the rules, how they were measured and what is left out. No GameCube has confirmed them.
- Approximations: when gathering is on (HID2[WPE] set, WPAR = 0x0C008000), stores to the GX FIFO are gathered into 32-byte bursts. Each full burst goes out at once, so WPAR[BNE] always reads 0; a partial burst does not set it (libogc waits for BNE=0 with one left before moving WPAR), and a WPAR write drops it. Stores made with gathering off go to the PI FIFO one at a time and are packed into the same bursts. A WPAR pointing anywhere else gathers nothing. dcbz_l on a line outside the 0xE0000000 window is ignored with a warning: the locked line it would allocate is not modeled, and RAM is left as it is.
- On i686 the build uses SSE2 math: x87 double-rounds and quiets SNaNs.
- Homebrew: the 240p Suite renders its intro and main menu (the menu is up from field 139). Swiss boots to its device selection screen (up from field 125, with `--rtc 0` for a host independent clock). 14 3D demos built from source (GRRLIB's GameCube 3D examples, opengx's SDL2/OpenGL examples) render their scenes as their sources describe: textured, Z-buffered and lit (diffuse, specular, point and spot lights) geometry, indexed arrays, multi-stage TEV and EFB copies to textures. ctest checks frame CRCs at fixed fields of each (`hb_*`, see `hw-tests/homebrew/SOURCES.md`) in inline GX mode, all but unlimited3d also in threaded mode, and, in `NGC_GX_WEBGPU` builds, the inline runs again on the WebGPU and compare backends; 3D_Light1 and 3D_Light3 are also checked with buttons held (`--input`). Display lists and fog are covered by nullGC's own hw-tests (`gx_vtx_fmt`, `gx_raster_crc`, `gx_raster_pe`), not by a demo.
- GX choices not confirmed on a console are described in the module sources (`src/gc/gx/`), among them the CMPR blend weights (3/8 and 5/8, and an averaged transparent color 3, as reported from console tests rather than S3TC's thirds), the BP 0x44 field mask bit order, the z copy formats, and what an unknown CP opcode or a nested display list does. Not implemented: the cylindrical wrap and range bias bits of the texcoord scale registers (BP 0x30-0x3F bits 17 and 16; coordinates are always interpolated linearly), and the PE poke settings (PE 0x00-0x06: Z compare, blending, update masks, dst alpha, alpha compare), so CPU EFB pokes write the raw pixel.
- Phase 3 choices not confirmed on a console (see each block's header): the timing of the DSP, ARAM, DI and EXI transfers, the SRAM defaults, the drive's inquiry reply, the PI revision value (0x246500B1), the MI memory config register (0x28, reads 2 for 24 MB, the encoding homebrew uses), the EXI register mirror. The CPU's thermal assist unit (THRM1-3) finishes a compare by the time it is read, against a constant 40 C, and never raises its interrupt. The hw-tests for these blocks have not passed on hardware.
- Guest RAM sits below one base pointer. On little-endian hosts it is stored byte-reversed, so every big-endian access of any size or alignment is one native load or store, with no byte swaps. Big-endian hosts store it forward. Where the host allows, the whole 512 MB physical space is reserved and only the 24 MB of RAM and the emulator context are committed (`NGC_FASTMEM_WINDOW`).
- IPL ROM fonts: no Nintendo ROM data is used. `tools/iplfont/iplfont.py` renders them from DejaVu Sans 2.37 (Bitstream Vera license) and Noto Sans JP 2.004 (SIL OFL 1.1), pinned by sha256. The generated data is not MIT: `src/gc/exi/iplfont_ansi.bin` is under the Bitstream Vera license, `iplfont_sjis.bin` under the OFL (plus one DejaVu glyph under the Vera license), and so is that data in the nullGC binaries (`NOTICE`, `tools/iplfont/LICENSE.*`). The format and the pinned versions are in `tools/iplfont/README.md`; CI checks that regenerating gives the committed files.
- MIT licensed, see `LICENSE`, except the IPL ROM font data (`NOTICE`). The homebrew DOLs in the `hw-tests/homebrew/bins` submodule are third-party software under their own licenses (GPL, MIT, BSD and others, listed there).

## Building

Needs CMake 3.16+, a C++17 gcc or clang, and SDL2 for the window. Python 3 runs `ovh/`, and a PowerPC cross gcc (e.g. `powerpc64-linux-gnu-gcc`) builds `hw-tests/`.

```
cmake -B build && cmake --build build -j
ctest --test-dir build
build/nullGC file.dol
```

- `nullGC_headless` is the same program without SDL. ctest uses it.
- `-DNGC_GX_WEBGPU=ON` (Linux x86-64) adds the WebGPU GX backend. Configure downloads the pinned wgpu-native release (`cmake/wgpu.cmake`, sha256 checked, cached in `~/.cache/nullgc`); `-DNGC_WGPU_DIR=dir` uses an unpacked copy instead. Only the standard `webgpu.h` API is used. It runs on any Vulkan driver, including Mesa's lavapipe (CPU, `mesa-vulkan-drivers`); without an adapter `--gx-backend webgpu` exits with an error and the `webgpu`-labelled ctests are skipped. A WebGPU error or device loss during a run is printed and the run exits with code 3.
- Cross builds take a toolchain file, e.g. `-DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/armhf-mister.cmake`. They build the core and `nullGC_headless`, and ctest runs them under qemu-user when it is installed.
- `python3 ovh/ovh.py` regenerates the decoder after `ovh/gekko_ops.txt` changes.
- `python3 tools/iplfont/iplfont.py --fetch` regenerates the IPL ROM fonts. It needs the Pillow version pinned in `tools/iplfont/requirements.txt`; a normal build only uses the committed blobs.
- Clone with `--recursive`, or run `git submodule update --init`. The submodules hold the prebuilt hw-tests DOLs (`hw-tests/bins`) and the homebrew test DOLs (`hw-tests/homebrew/bins`), so ctest needs no cross gcc.
- CI (GitHub Actions) checks clang-format and that the IPL fonts regenerate byte for byte, then builds gcc, clang, i686, ppc64be and armhf with `-Werror` and runs ctest on each. ppc64be and armhf run under qemu-user. armhf is built with `NGC_AOT_RUN`, as the MiSTer package is; two more jobs build with `NGC_AOT` on a PC and on armhf and run the AOT's tests, on armhf with fewer random programs than on the PC. A `webgpu` job builds with `NGC_GX_WEBGPU=ON` and runs the tests on lavapipe; it fails if any of them is skipped for lack of an adapter.
- The 2006 Visual Studio 2005 projects (with SDL 1.2) and the C# `nullGC_ohv` are gone. They are in the history.

## History

Imported from the original SVN repository (`svn://www.emudev.org/nullGC`, r1–r23, August–September 2006). All commits are by drk||Raziel.

See also [dc4ever lineage](https://nulldc.emudev.org/lineage/), a 3D fly-through of how the Dreamcast lines' source changed over time.
