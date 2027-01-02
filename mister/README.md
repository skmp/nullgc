# nullGC on MiSTer (DE10-Nano)

The launcher, its tests and the release zip for nullGC on clipper-rtl-lite (design: `docs/de10/DE10.md` 6). The
launcher is `Scripts/nullGC.sh`: Python 3.9 despite the name (as DreamSTer.sh), stdlib only, a curses menu driven
from the keyboard (console or ssh) or a gamepad.

**Status:** on a DE10-Nano the bitstream loaded with `clipper-load` and ran a recorded vector with
`clipper-dumpload`, 0 mismatches (`docs/fpga/BOARD.md` 9), and nullGC, this launcher and the JIT run games there (the
r3 test builds; `CHANGELOG.md` says what is confirmed and what isn't). Before trying a release on a board, run `clipper-dumpload --selftest` there (BOARD.md 9, RTL.md 14). On the A9
nullGC runs the A32 JIT by default in a new nullGC.CFG (one from before keeps CPU Core Interpreter;
`docs/dynarec/A32.md`: integer code, memory and FP native; it passed every test under qemu
cortex-a9: when a game misbehaves, try the safe choices below, then CPU Core Interpreter):
games are slow.

## Setup

1. Unzip `nullGC-r<N>.zip` at the root of the SD card (`/media/fat`): it holds `Scripts/nullGC.sh` and `nullGC/`.
2. Put GameCube images (`.iso`, `.gcm`, NKit `.nkit.iso` included; not ciso, gcz or rvz: what `--disc` reads) in
   `/media/fat/games/GameCube`, or `games/GameCube` on a USB / NVMe drive (the first one found is used instead of
   the SD card's; at boot the launcher waits up to 30 s of uptime for it, as DreamSTer).
3. From the MiSTer menu: Scripts, `nullGC`. Or over ssh, as root: `/media/fat/Scripts/nullGC.sh`.

The menu: Configure (global settings), AOT Cache (below), Last Run (after a launch: its exit status and log tail, kept in
`/tmp/nullGC` until a reboot; from the HDMI the only place to see them, MiSTer is back right after a run), Exit To
MiSTer, and the games. Picking a game opens its settings (each one
"Use Global" until changed) with Launch on top. The settings:

| Setting | Values | nullGC |
|---|---|---|
| CPU Core | JIT (default) / Interpreter / IR Interpreter | `--cpu jit` / none / `--cpu irint` (a store written before the JIT keeps its `Cpu = interp`) |
| AOT Code | Off (default) / On | `--aot on --aot-cache <game dir>/aotcache`: the game's code is made ahead of time, and has to be there. No file that fits: the launcher offers to make it (below). nullGC itself doesn't start without one and says why (Last Run). Needs CPU Core JIT, Cycle Checks Reduced and IRQ Registers Fast. Off: `--aot off --aot-cache ..`, none of the game's code comes from a file. If a file is there that fits, its vertex kernels alone are used (below), and the log says so |
| Idle Skip | Normal (default) / Aggressive / Off | `--idle-skip`: a loop that only waits skips to the next event; Aggressive also jumps ahead in loops that count or poll the video position (faster, not exact). Safe: Normal, or Off when a game hangs or runs at a wrong speed |
| CPU Float | Fast (default) / Safe / Exact | `--fp`: Fast is the A9's own floating point, not the GameCube's to the bit. Safe is that without the shortcuts that may change a last bit, a zero's sign or a NaN. For wrong physics, geometry or cameras try Safe, then Exact (slower). AOT files are made for one of the three |
| Code Checks | On Flush (default) / Full / None | `--smc`: when the JIT looks whether the game changed its code: when it flushes its icache, at every block, or never. Safe: Full (slower), for crashes after a load |
| JIT Regions | On (default) / Off | `--jit-regions`: hot loops compiled as a whole. Safe: Off |
| Cycle Checks | Reduced (default) / Full | `--cycle-checks`: JIT regions look for interrupts where they start and at loops, or at every block. Safe: Full (slower), for hangs |
| IRQ Registers | Fast (default) / Exact | `--jit-irq-regs drop` / `keep`: at an interrupt a register the game overwrites unread may hold an old value. Safe: Exact |
| Disc Speed | Fast (default) / Real | `--disc-speed 16` / `1`: the drive 16 times as fast as the real one. Safe: Real, when loading or streamed sound and video go wrong |
| GX Backend | FPGA (default) / Null | Null: `--gx-backend nodraw`, nothing is drawn, the vertices are skipped (what the CPU side alone can do) and the core and `mem_wc.ko` aren't loaded (the speed is in the log, Last Run); the Clipper settings and Show Stats do nothing then |
| GX Thread | Threaded / Inline | `--gx-inline` for the latter |
| GX Sync | Relaxed (default) / Strict | `--gx-sync` (Threaded only): Relaxed doesn't wait for the GX thread at interrupt checks, two runs of a game can differ. Safe: Strict (deterministic, slower), for hangs or flicker |
| FPGA Completion | Interrupts (default) / Polling | `--fpga-irq async` / `sync` (Threaded and Relaxed only, else it is always polled): the core and its audio DSP say when they are done with an interrupt (`mem_wc.ko`), or nullGC waits for them and looks. The module (abi 3) sets nullGC's flag itself; an older one sends a signal, the log says which. When it can't do either, the log says so and it polls. Safe: Polling, for hangs, or sound or pictures that break |
| Controllers | Auto (up to the highest mapped port) / 1-4 | `--pads N` |
| Pad Mapping Source (games) | Use Global / Per Game | which `[inputN]` sections go to `--pad-map` |
| Overclock | off / 1 GHz | DreamSTer's cpufreq boost, restored after |
| Guest RAM | Window / Mirror | Window (default): guest RAM in the core's DDR3 through `mem_wc.ko`'s two views, nothing copied (nullGC mirrors and says why in the log when the module can't); Mirror: `--clipper-mem mirror`, the uploads / read backs (DE10.md 3.1) |
| Clipper Clock | Normal / Overclock | `--clipper-clock base` / `oc`: the core's PLL overclock (about 1.4x, not timing closed: a warning to confirm; a relaunch brings the base back) |
| HDMI Mode | 1080p (default) / 480p / 576p / Match Guest / 480i (15 kHz) / 576i (15 kHz) / Match Guest (15 kHz) | `--hdmi-mode`: 1080p at 60 Hz; 480p at 59.94 Hz, for 60 Hz games; 576p at 50 Hz, for PAL games; Match Guest: 480p or 576p as the game's own video runs, at exactly its rate (a 240p game's 59.83 Hz too). When a game changes between 50 and 60 Hz the TV loses the picture for a moment. In 480p and 576p a line of the picture is a line on the wire (240 and 288 line games: two), a TV shows it as a 4:3 picture and scales it itself. 480p shows 480 lines: PAL games with 576 lose 48 at the top and 48 at the bottom there, 576p shows them all. Not every TV or monitor takes 576p, or 480p: if the screen stays black, go back to 1080p. Needs a bitstream that has them (else a line in the log, and 1080p). The screen is 1080p again after the game. The last three are for a CRT: "15 kHz" below. Greyed out with the Null GX Backend |
| Interlaced Games | Native 480i / 576i (default) / Convert to 480p / 576p | `--interlaced`, Match Guest (15 kHz) only: Convert sends interlaced (and 480p) games at 31 kHz, 240p and 288p games still at 15 kHz, and changes by itself. **Only for a monitor that takes both: 31 kHz can damage a TV or monitor made for 15 kHz only** (a warning to confirm) |
| 15 kHz Sync | Separate (default) / Composite | `--hdmi-sync`, the 15 kHz modes only: Composite puts both syncs on the adapter's hsync pin, for SCART and RGBS |
| Picture Lock | On (default) / Off | `--av-lock`: each field of the game is shown once, by lines a pixel or two longer or shorter in the first seconds and now and then after ("Smooth motion" below). Off if the display goes black or jumps then. Greyed out in 1080p, with the Null GX Backend, and with Speed Limit Off unless Prefer Audio is on: nothing is locked there |
| Scanlines | Off (default) / Alternating Fields | `--scanlines`: interlaced games only: each field's lines at their own places, the other field's black, as a CRT draws them. Greyed out in the 15 kHz modes, where the CRT does it. Needs a bitstream that has it (else a line in the log, and Off) |
| 480i to 480p | On (default) / Off | `--deinterlace`: interlaced games that keep both fields in one frame buffer are shown as the whole frame, 480i as 480p and 576i as 576p, steady; the others as before. Off if moving things show combed edges. PAL games with 576 lines lose 18 at the top and 18 at the bottom (none in 576p and Match Guest, 48 and 48 in 480p). Greyed out in the 15 kHz modes (Interlaced Games is theirs) and unless Scanlines is Off (its value is still used when the bitstream has no Scanlines) |
| Vertex Code | Fast / Old | `--gx-verts`: the NEON path for the core's triangles, or the one before it (to compare) |
| Audio DSP | Off (HLE) / FPGA | `--dsp fpga --dsp-stats`: the core's DSP, with your own ROM images `dsp_rom.bin` (8192 bytes) and `dsp_coef.bin` (4096 bytes), in `/media/fat/nullGC`, `/media/fat/games/GameCube` or the game dir in use (USB, `ContentPath`); needs Guest RAM Window. When one is missing or has another size, or Guest RAM is Mirror, the launch stops with an error that says so |
| DSP Sync | Loose (default) / Strict | `--dsp-sync`, Audio DSP FPGA only: Loose lets the game's time run up to 2.5 ms ahead of the DSP, half a sound frame, and the DSP's answers come when they come. Strict: the game waits for the DSP wherever it would be ahead of it, as up to r4-aot-pre7. Safe: Strict, for sound that breaks or hangs with the DSP on |
| Time Reconciliation | Prefer Video (default) / Prefer Audio | `--time-rec video` / `audio`: Prefer Video: the console's clock counts what the CPU ran, a game that is too slow runs in slow motion, its sound with it. Prefer Audio: the console's clock is the real time, the sound keeps its speed and the game drops frames. Safe: Prefer Video |
| FPS Target | Auto (default) / 60 / 50 / 30 / 25 FPS | `--fps-target`, Prefer Video only: the game hears that a frame is drawn no earlier than this rate allows, so it goes for that vblank instead of an earlier one it often misses (60 / 30 for NTSC, 50 / 25 for PAL). A game tied to its frame rate gets slower. A game that takes no such interrupts (Crash Bandicoot) is not affected. Auto: as soon as the frame is drawn |
| Speed Limit | 100% (default) / Off | `--throttle`: no faster than the console (the sound needs it; Prefer Audio always does); Off, or the Null GX Backend: as fast as it goes |
| Audio Stretch | On (default) / Off | `--audio-stretch`: a game that is too slow has its sound slowed down with it, at the same pitch, down to a fifth of the speed (slower: gaps, faded); with Speed Limit Off a game that is too fast has faster sound, up to 3 times. At full speed nothing is changed. About 20 to 40 ms later than Off at full speed (simulated), more after slow parts, up to 0.1 s after a slow part. Off: gaps, or what is too much is dropped |
| Show Stats | Off / On | `--stats-band`: speed, VI fields / s, copies / s, core busy, waits, clock, cpu in a band above the picture |

**AOT files**: with AOT Code On and no file that fits, Launch asks whether to make it. `nullGC_aot` then does it, with
the game's own settings, and shows the stage, the percent and the time left; the game starts after it. The question says how long
it takes (measured: a game with a program of 1.5 MB 8 minutes, a homebrew of 1.8 MB 11; the others are guessed from their size) and which config is used:
`aotconfig/<game id>.cfg` in the game's directory or beside the `aotcache/` in use, or none, then only what is proven about the game is
used. (A USB game directory with an `aotcache/` of its own needs its `aotconfig/` there too: the microSD's isn't looked at then.)
It doesn't start without enough space (8 times the program), and says when little memory is free. Cancel asks, and leaves nothing behind.
Afterwards the launcher offers to delete the game's files that don't match any more (a new nullGC, other settings, another config);
those of another disc or version with the same id stay. Only one file may fit: a build beside one that does, with another config, says
that it replaces it.

**Vertex kernels** are the GX thread's code for each kind of vertex a game draws, not the game's own code. nullGC makes them while the game
runs. A config can name them, a line `vertex NAME` each: then they are made with the file, with a longer search for faster code (3 to 18
seconds each), and are there from the first picture on. They are used with AOT Code Off too, CPU Float and the other settings
don't matter then. No file that fits, one of another version or config: a line in the log, and they are made while the game runs. A file
that fits and is damaged, or two that fit with different kernels, stop the start (one made for the CPU Float in use goes before one that isn't) (Last Run has their names). At the end of a run the log
(`/tmp/nullGC/nullGC.log`) has the types the file didn't have as such lines: paste them into the game's `aotconfig/<game id>.cfg` and make the file again.

AOT Cache in the menu has the files in `aotcache/` of the game dir in use and of the microSD: game, size, date and whether it matches
(the game's own settings, config and program; "its disc isn't here" when no image with its program is); per file its header, Build Again
and Delete; Build For A Game; Last Build, the log of the last one (`/tmp/nullGC/aot.log`, until a reboot); delete all that don't
match, or all. A game's own page has AOT File, with its state. A build runs at a low priority (`nice` 10) and never beside a
running nullGC. A PC makes the same file in half a minute: `nullGC_headless --aot-build DIR --disc game.iso` of the same release's sources,
built with `NGC_AOT=ON`.

**Pad Mapping**: the evdev devices; per device the GC port, the stick deadzone and a press-to-map row per target
(the d-pad, A B X Y Z Start, digital L R, the analog triggers, both sticks, Exit Emulator, and Screenshot,
which is off until mapped). Sticks are mapped by
moving them right / up (an axis), or by two keys (right / up first). An input that reports both a button and an axis, as
some triggers do, is mapped by its axis. A gamepad without a mapping uses the defaults:
hat d-pad, BTN_SOUTH A, BTN_EAST B, BTN_NORTH X, BTN_WEST Y, BTN_TR Z, BTN_START, ABS_Z / ABS_RZ triggers,
ABS_X / ABS_Y stick, ABS_RX / ABS_RY C-stick, BTN_MODE (the guide button) exits. In the menus the mapped d-pad
moves and A confirms; a gamepad also takes BTN_DPAD_*, the hat and BTN_SOUTH / BTN_TRIGGER / BTN_THUMB (confirm)
when its map leaves them free, so a pad w/o a hat or a DirectInput one (no BTN_MODE: map its Exit) gets to Pad
Mapping w/o a keyboard. Launch refuses when no connected device has Exit Emulator mapped (the game could not be
left), except over ssh.

## Smooth motion: one clock

With Speed Limit 100% or Prefer Audio, the game runs by the clock the sound is played with. In Match Guest, Match Guest (15 kHz), and 480p, 576p, 480i or 576i with a game of that rate, the picture is locked to it as well: each field of the game is
shown once, for hours, about 4 ms after it is due. In 1080p, and with a game of another rate, a field is shown twice or left out now and then, as before. It takes 1 to 10 seconds after the start or a change of the game's video mode, and a game that is too slow is
locked again within a second once it is at full speed. For that the lines are made one or two pixels longer or shorter for those seconds, and one pixel for a single picture now and then. If a display doesn't like that (it goes black in the first seconds), set Picture Lock to Off
(`--av-lock off`); the clock stays the sound's. It needs a bitstream with the sound counter, the log says which clock is used. Not tried on a board yet.

## 15 kHz: a CRT TV, a PVM, SCART

HDMI Mode's 480i, 576i and Match Guest (15 kHz) send the console's own video over HDMI, for a cheap HDMI to VGA adapter (a DAC) and a display that takes 15 kHz RGB, as MiSTer's
"direct video" does. Not tried on a board or a display yet.

- **480i (15 kHz)**: always 480i, 59.94 fields a second. **576i (15 kHz)**: always 576i, 50. **Match Guest (15 kHz)**: what the game's own video is: 480i, a real 240p, 576i or 288p, at its rate. A 480p game goes out as 480i.
- **The adapter** must pass 15 kHz on. MiSTer's documentation ([Direct Video](https://mister-devel.github.io/MkDocs_MiSTer/advanced/directvideo/), its
  [wiki page](https://github.com/MiSTer-devel/Wiki_MiSTer/wiki/Direct-Video)) says those with an AG6200 or AG6201 chip are proven to work, and lists as working the ISY IAD-1007 and the HAMA HDMI to VGA socket adapter (0.15 m), as not working the
  Rankie H001, "HDMI till VGA 1080P" (Amazon.se) and "HDMI auf VGA Kabeladapter" (Amazon.de). It also says that many AG6200 ones expect a limited colour range (16-255): nullGC sends the full range, so the
  darkest shades may be lost on those. And it advises a 470 ohm resistor in the sync line to SCART, and not to plug the adapter while it runs.
- **A TV's HDMI input** may take 480i and 576i and refuse 240p and 288p. **A VGA monitor** shows nothing: it starts at 31 kHz.
- **A 15 kHz only display is not sent anything else** by nullGC: there is no signal from the bitstream's load to the first 15 kHz picture, and none after the game, until MiSTer is back. A bitstream that
  can't do it isn't used: the game doesn't start and the log says so. **Before and after nullGC the picture is MiSTer's own**: its `MiSTer.ini` must be set up for the same display (`direct_video=1`, its menu at 15 kHz), or keep the display off then.
- **Interlaced Games: Convert** leaves that rule: it is 31 kHz.

**Screenshots**: Print Screen on a keyboard, or the button mapped to Screenshot, saves the picture as
`/media/fat/screenshots/GameCube/<date>_<time>-<game id>.png`, one a press; `-2` and so on is added when the name is
taken. The log has a line with the file's name, or why there is none (a full or read only card: nothing is left behind). It is
the game's frame buffer at the game's own size, 640x480 for most, not what the TV gets: no black lines from
Scanlines. With Show Stats on, the band with the status text is added above it (30 lines more). An interlaced game that keeps both fields in one frame buffer gives the whole frame; with 480i to
480p Off, or from other interlaced games, it is one field with every line twice. The file is written in the background, which can
take some 10 seconds (an estimate) while a game keeps both CPUs busy; a press before it is done is ignored. A keyboard
whose configuration was removed, or one the launcher has not seen before the launch, isn't read; Print Screen mapped to
something else is only that.

## What it does to the box

1. Before anything: the payload (`/media/fat/nullGC/{nullGC_headless,clipper.rbf,clipper.mhz,clipper-load}`,
   `/media/fat/menu.rbf`, `/media/fat/MiSTer`) and `/proc/iomem`: when any System RAM range
   reaches the core's memory (0x30000000-0x3FFFFFFF, BOARD.md 9.6) it refuses to start. On any failure here it
   prints why and exits; MiSTer keeps running, nothing is written.
2. Kills MiSTer's main program (its parent when started from the Scripts menu, else `killall MiSTer`).
3. The menu. Launch: `clipper-load nullGC/clipper.rbf`, `clipper-load --post` (stops when it fails: not
   the clipper bitstream, or the core does not answer), then

       nullGC_headless --gx-backend clipper --clipper-io hw --clipper-clock base|oc --hdmi-mode 1080p|480p|576p|guest|480i|576i|guest15
         [--interlaced native|progressive] [--hdmi-sync separate|composite] [--av-lock on|off]
         --scanlines off|fields --deinterlace auto|off [--stats-band]
         [--pad-map /tmp/nullGC/pads.cfg] --pads N --sram /media/fat/saves/nullGC/sram.bin
         --screenshot-dir /media/fat/screenshots/GameCube [--gx-inline]
         [--cpu jit|irint --idle-skip normal|aggressive|off --fp fast|safe|exact] [--smc flush|full|none --jit-regions on|off
         --cycle-checks reduced|full --jit-irq-regs drop|keep] --aot on|off --aot-cache <game dir>/aotcache [--aot-side-room 4096]
         --disc-speed 16|1 --time-rec video|audio [--fps-target auto|60|50|30|25] [--gx-sync relaxed|strict] [--fpga-irq async|sync] [--clipper-mem mirror] [--gx-verts fast|old]
         [--throttle] --audio-stretch on|off [--dsp fpga --dsp-stats --dsp-sync loose|strict [--dsp-rom <file> --dsp-coef <file>]] --speed-log 5 --disc <image>

   (`--pad-map` only when a device is mapped; `--interlaced` with guest15, `--hdmi-sync` with the 15 kHz modes, `--av-lock` where Picture Lock isn't greyed out; `--smc` to `--jit-irq-regs` with the JIT, `--gx-sync` with the GX thread, `--fpga-irq` with a relaxed one, `--fps-target` with Prefer Video;
   `--speed-log 5`: a speed line every 5 s, in the log and Last Run) with its output in `/tmp/nullGC/nullGC.log` (the tail and the exit
   status printed after; killed by signal N reads as 128 + N). `insmod nullGC/mem_wc.ko` first when the release has
   it and it is not loaded (a `mem_wc` of another build, mister-utils', another core's or an older nullGC's, is
   `rmmod`ed first, a failure said: nullGC's keeps `/dev/mem_wc` as it was; `/dev/mem_wb` gets the window's range). Every child runs in its own session (stdin /dev/null): a dropped ssh reaches the
   launcher only, which stops nullGC with SIGTERM.
4. On every way out (Exit, a failed launch, an exception, SIGTERM / SIGHUP, Ctrl-C, a dropped ssh: output to the
   dead tty is dropped, never raised): nullGC stopped if it still runs, the CPU clock put back,
   `clipper-load /media/fat/menu.rbf`, MiSTer started again. Signals on the way back are caught and
   dropped (a handler, not SIG_IGN, so MiSTer does not inherit them ignored); the loads have timeouts (60 s,
   `clipper-load --post` 20 s).

It writes only `/media/fat/config/nullGC.CFG` (the settings and mappings, through `nullGC.CFG.tmp`), `/media/fat/saves/nullGC/` (the sram),
`/media/fat/screenshots/GameCube/` (screenshots, made at the first one),
`/tmp/nullGC/` (pads.cfg, the log, the status) and `/tmp/CORENAME`. AOT Cache deletes files of `aotcache/`, when told to; `nullGC_aot` makes them, and `aotcache/` if it isn't there. Memory cards are not emulated.

## The loader

`clipper-load` (`fpga/board/de10nano/clipper-load.c`, MIT, ours) loads both rbfs through the FPGA manager on
`/dev/mem` (BOARD.md 9.3): the core held in reset, the bridges and the FPGA-to-SDRAM ports into reset, the
bitstream, then all of them out of reset and the core released (gpo 31:30: 01, then 00, 10). A file that starts
"MiSTer" (menu.rbf) has a 16 byte header, the bitstream's byte count at 12; `clipper-load --check <rbf>` tells what
it would send without touching the board. `clipper-load --post` checks the core: the FPGA in user mode, the
lightweight bridge out of reset, the FPGA-to-SDRAM ports out of reset (released when they are not), and the core's
`CLIPPER_ID` (NGX1) and `BOARD_REV`; exit 0 only on NGX1. No GPL loader ships.

## The release

    [RBF=clipper.rbf] [CLIPPER_MHZ=75] [CLIPPER_STRIPS=on] [MEM_WC_KO=mem_wc.ko] mister/make-dist.sh [--dry-run] <release>

`mem_wc.ko` is `mister/mem_wc/build.sh`'s (the MiSTer kernel `MiSTer-v6.18` cloned, `MiSTer_defconfig`,
`modules_prepare` with `LOCALVERSION=-MiSTer`, the Arm 10.2 toolchain; flex, bison and bc on the host,
`HOSTTOOLS=<dir>` when they're not installed; `FULL=1` builds the kernel too so modpost checks every symbol). Its
default output `mister/mem_wc/mem_wc.ko` (ignored by git) is make-dist's default `MEM_WC_KO`; make-dist checks
the `-MiSTer` vermagic and that it is nullGC's (the `abi` parameter) and built from the tree's own sources (`build`, their hash). Without it the release mirrors guest RAM.

Builds `nullGC_headless` (armhf, Release, `cmake/toolchains/armhf-mister.cmake`, the MiSTer toolchain from
~/toolchains or /opt), `nullGC_aot` (the same with `NGC_AOT=ON`; make-dist stops when their `--aot-version` differ) and `clipper-load` (its Makefile) in a temp dir (or `BUILD_DIR`), takes the rbf as given
(default `/tmp/ngc-board-$USER/output_files/clipper.rbf`, `fpga/board/de10nano/build.sh`'s; it never runs Quartus)
and writes `nullGC-r<release>.zip` to `DIST_DIR` (default `mister/dist`, ignored by git). `--dry-run` checks the
inputs only. `mister/CHANGELOG.md` has to start with the release's own section (`## r<release>`: what changed since the
last one), else make-dist stops. Only from a clean commit (`DIRTY_OK=1` builds a dirty tree; the version and SOURCE.txt say so). The
launcher in the zip says `r<release> <commit>` under its title. `nullGC_headless` and `nullGC_aot` are static: the 2 GB fastmem window is
mapped before anything else can take the addresses. So the zip has glibc's license (`COPYING.LIB`, the LGPL 2.1, from
`LGPL_TEXT`, default `/usr/share/common-licenses/LGPL-2.1`) and `SOURCE.txt` says which glibc it is and how to relink.
`clipper.strips` goes with the rbf: `on` (`CLIPPER_STRIPS=on`) for a trial bitstream that takes strip and list records and
still says VERSION 2 (`docs/fpga/COMMANDS.md` 5.4.2), the launcher then passes `--clipper-strips on` and nullGC
starts on no other core; else `auto`: nullGC finds out by itself.

`clipper-load` links the MiSTer image's glibc dynamically; make-dist checks its loader (`/lib/ld-linux-armhf.so.3`) and
that only glibc's libraries are needed. `SOURCE.txt` has nullGC's repository and commit and the toolchain too, and
`SHA256SUMS` the sums of the other files. `nullGC-source.tar.gz` is the source tree of that commit
(`git archive`; the test images, submodules, are not in it, SOURCE.txt has their commits). NOTICE's font licenses ship too.

    Scripts/nullGC.sh
    nullGC/nullGC_headless  nullGC/nullGC_aot  nullGC/clipper.rbf  nullGC/clipper.mhz  nullGC/clipper.strips  nullGC/clipper-load
    nullGC/LICENSE  nullGC/NOTICE  nullGC/LICENSE.DejaVu  nullGC/LICENSE.NotoSansJP
    nullGC/COPYING.LIB  nullGC/SOURCE.txt  nullGC/SHA256SUMS  nullGC/CHANGELOG.md  nullGC/nullGC-source.tar.gz  [nullGC/mem_wc.ko]

## Tests

    python3 -I -m unittest discover -s mister/tests      # or ctest -L unit (mister_launcher*)

The config store and its per game overrides, the game scan (SD / USB dirs, extensions, pruning), the mapping
codec, the pads.cfg writer (against DE10.md 5's example), device id suffixing, the nullGC command line (Guest RAM), mem_wc.ko loaded (an older one swapped), the
`/proc/iomem` check, and MiSTer restored on every path (fakes for the processes: an exception in the UI and in
the launch, a failed `clipper-load` or `--post`, SIGTERM / SIGHUP, a dead tty (EIO stdout), a missing payload never
killing MiSTer), Last Run (status and tail, a failed load's reason, a stale one cleared), AOT files (which one fits, the questions, a build that works, fails, is cancelled or killed: the
real screens on a pty, a fake `nullGC_aot`), the Exit Emulator check
(defaults, a map w/o it, ssh), the gamepad navigation fallbacks, signal dispositions not inherited, the children's sessions, the timeouts. They parse
as Python 3.9 (MiSTer's).
