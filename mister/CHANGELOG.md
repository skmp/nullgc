# Changes

What is new in each test build since the one before it, newest first.

## r4-aot-pre12

A local build: r4-aot-pre11 and the DSP's looser clock. No game has run with it, and its new kernel module has not been loaded on a board before. AOT files made
before it don't fit any more.

- **DSP Sync** (new option, Loose): with Audio DSP on FPGA the game no longer waits for the DSP each time it gets ahead of it, only when it is 2.5 ms
  ahead, half a sound frame (less with games that talk to the DSP several times a frame), and at a few places where it could break: when a sound buffer starts, while a DSP program is loaded, at a reset,
  and when the game itself asks for the answer. If sound breaks or a game hangs with the DSP on, try Strict, which is how it was, and please tell us.
- The log's end says how far ahead the game was on average and at most, and how often and how long it waited, by reason (`dsp: fpga : sync`).
- **Speed log:** `copies/s`, the pictures the game finished in a second (its copies to the display's buffer). `frames/s` next to it is how often the
  display was given another buffer, which reads low in a game that draws into the same one again.
- **Kernel module (abi 4):** the FPGA's interrupts set nullGC's flag directly, no signal interrupts the CPU's thread any more. With an
  older module it is a signal as before, and the log says so. The launcher loads the new one.
- **AOT Code, threads that wait:** a function that saves where its caller goes on and then only waits for another thread was taken for one that
  never comes back, and the code behind it went on with old values. None of the seven games looked at so far does it this way: their code is the same as before.
  `fn ADDR once` in a game's config says that a function returns once or not at all.

## r4-aot-pre11

A local build. No game has run with it. Its new kernel module has been loaded on a board once, for a small test of the registers alone.

- **AOT Code:** `fn ADDR nonote` in a game's config leaves the vertex numbers out (see r4-aot-pre10) for one function. For copy loops that only draw strips:
  they have nothing to gain by them and take a little longer. A line that changes nothing is said when the file is made, and one with an address inside a function
  (a loop's, from a profile) stops it and names the function. AOT files made before don't fit any more.
- **AOT Code and the GX thread:** the numbers a copy loop tells no longer outlive the bytes they are about when a game moves its FIFO in the middle of them.
  The whole first round for the GX thread (r4-aot-pre9 to this one), two recorded scenes of a game replayed on a board: 13 % less work in the easy one
  and 17 % less in the heavy one. A game gains less than that where the GX thread has to wait for the CPU, or the CPU is the slower one.
- **Sound, video and DSP registers:** the CPU no longer waits for the FPGA at each sample of the sound, nor at some other writes nobody waits for.
  This needs the new mem_wc.ko of this zip, the launcher loads it; with an older one every write is waited for as before.
  Measured on a board, the writes alone: a sample of the sound takes 0.05 us in place of 0.32 in a run of 160. That is about 1 % of the CPU thread's time, no game was timed.
  The other way round, a nullGC from before this one that is started by hand while the new module is loaded keeps a copy of the game's memory and can't use the FPGA's DSP:
  start it from its own launcher, that loads its own module.

## r4-aot-pre10

A quick local build: put together without tests, no game has run with it. AOT files made before it don't fit any more.

- **AOT Code and the GX thread:** a game's own loops that copy vertices by a list of numbers tell the GX thread these numbers, so it doesn't have to
  search for equal vertices in what they sent. `nopass note` in a game's config leaves it out. Without such a loop, or with AOT Code off, it searches as before.
- **AOT Code:** data is no longer asked for ahead of time where a loop goes over the same data again, and not twice for the same piece. Fixes for
  `assume result_last` and `assume abi_fprs`, and for a rare loop that stopped the making of an AOT file.

## r4-aot-pre9

A local build for trying the GX thread's changes. No game has run with it yet, and the parts were measured and tested one by one, not together.

- **GX thread, draws and commands:** registers that are written with the value they have already are skipped quickly, and a draw sets up only what differs
  from the draw before. Replaying two recorded scenes of a game on a board, the GX thread takes 10 % less time in the easy one and 14 % less in the heavy one.
- **GX thread, triangles:** whether they are in view, which way they face and which tiles they touch is worked out in one loop, eight at a time
  (about 3 % less in both scenes).
- **GX thread, equal vertices** in triangle lists are found in one pass (1 to 2 % less).
- Where the GX thread has to wait for the CPU, or the CPU is the slower one, a game gains less than that.

## r4-aot-pre8

A local build. AOT files made before it don't fit any more, the launcher offers to make them again. No game has run with it yet.

- **AOT Code makes a little less code** for the same work. Six of the changes are on with every CPU Float setting: carries of long additions stay in
  the CPU's flags, masks that change nothing are left out, addresses near each other are made once or not at all, and registers
  nobody reads any more aren't stored (three rules). Each can be left out by its name (`nopass known`, `carry`, `near`, `kept`, `varargs`, `halves`).
- **CPU Float Fast and Safe:** a float made an integer takes fewer instructions: the word above the integer, which has no defined value,
  isn't made. `noassume fctiw_low` in a game's config brings it back.
- **CPU Float Fast:** square roots and 1 / root that games work out in steps are done as such, and some products go into their sums. The last bits may
  differ. `nopass root` and `nopass fuse` leave them out.
- **AOT Code, loops over a game's vertices:** the next elements of a list are asked for from memory ahead of time, an address is worked out once a pass,
  and pairs of floats stay in one of the CPU's two float units (most of this with CPU Float Fast). Saves and halves of pairs nobody reads aren't made.
  `assume abi_fprs` and `assume result_last`, off unless a game's config has them, leave out more. None of this is tested
  or measured in a game yet.
- The other changes, measured on a board against the code before, the same program and the same results: nbench takes 4.7 % less time (bitfield 21, IDEA 12.5, numeric sort 6),
  its singles build 2 %. For one game the estimate is 1.5 % of the CPU thread's time in its heavy scenes, which nobody will see.
- **AOT Code, loops over memory:** what a loop will read next is asked for ahead of time, and addresses by an index are made once for a whole record
  (`nopass ahead`, `strides`, `indexed`). **CPU Float Fast:** matrix and vector code stays in one half of the CPU's float unit, numbers
  that are thrown away aren't stored, and a float isn't loaded twice (`nopass unit`, `high`, `lanes`, `ftemp`, `cmpk`, `again`). Measured on a board, loops by themselves, not a whole game: one game's skinning takes
  162 to 183 cycles a vertex in place of 367 to 446 (with the two lines below in its config, 264 to 279 without), copying a vertex 74 to 100 in place of 114 to 141
  and 87 to 119 in place of 106 to 154. nbench and 3D_Light1 are about as fast as before these.
- Two new lines for a game's config, both off: `assume abi_fprs` and `assume result_last` (docs/dynarec/AOT.md). The log names the functions
  where the first one may be wrong.
- **AOT Code Off:** the game's AOT file isn't looked at any more, not for its vertex kernels either: they are made while the game runs. A damaged file, or
  two that fit, can't keep a game from starting then.

## r4-aot-pre7

A local build. AOT files made before it don't fit any more, the launcher offers to make them again. No game has run with all of it on a board yet.

- **AOT Code, games that load more code from the disc** could hang early on, without a word: that code got what the game's main program passes
  to a function, not what it passed itself. Such functions are run the old way once other code runs, and the log says so. `noassume code_complete` in the
  game's config (`aotconfig/<game id>.cfg`) makes a bigger file that has them too.
- **AOT Code, wrong tests:** a test of one of two bits (0x20000 and 0x40000) always said no. Any game could be hit.
- **AOT Code, division by 0** gives what it gives with AOT Code off. It costs 2 to 6 instructions a division; `assume div_defined` in a config
  leaves them out again.
- Animal Crossing gets past the place where it hung, with AOT Code on and no config.
- **Vertex kernels in the AOT file:** the code for each kind of vertex a game draws can be made ahead of time, together with the game's
  code: faster than what is made while the game runs, and there from the first picture on. The kinds are lines in the game's config
  (`aotconfig/<game id>.cfg`). The end of the log has the ones that were made while it ran, ready to be pasted there; then make the file again.
- **With AOT Code Off** a file that fits is used for its vertex kernels, and for nothing else: the log says so, and none of the game's code
  comes from it. No file is no error then. A damaged one, or two with different kernels, is: the game doesn't start and the log says why.
- Making a file takes 3 to 18 seconds more for each kind. The question says how many the config has, and counts them.
- **GX thread:** a kind's code is made while one of the two threads waits for the other, not by a thread of its own: it is there after 35 ms and
  not after 0.3 s in 3D_Light1. What is mostly out of view is looked at with a small kernel first. In a field shaped like a game's (measured on the board,
  no core running) the GX thread takes 1 % less than in r4-pre6, 3 % less with the kernels from a file; 3D_Light2 9 and 14 % less.

## r4-pre6

Faster code for games that wait for the CPU, a faster GX thread, and a trial bitstream. It has run Crash Bandicoot on one MiSTer in
an earlier state, without anybody looking at the picture; this exact build has not run on a board yet. Should you see wrong triangles,
wrong pixels or hangs that r4-pre5 doesn't have, please report them and go back to it. The kernel module is r3's.

- **A trial bitstream, 110 MHz:** the core takes triangles in groups of 8, so its lists are shorter and the GX thread has less to
  do. It misses its timing by 0.11 ns, about 1%, so it runs slightly overclocked. If something looks wrong, try r4-pre5's:
  copy `nullGC/clipper-released.rbf` over `nullGC/clipper.rbf`. nullGC finds out by itself which of the two it is.
- **GX thread:** each kind of vertex a game draws gets code of its own, made while the game runs. Until it is there, the old way draws
  the same picture. `--gx-kernels off` turns it off. Draws with nothing written between them are done together, and equal
  vertices are found faster.
- **AOT Code** (new option, Off): the game's program is translated as a whole before it starts, not piece by piece while it runs. With
  AOT Code on and no file that fits, starting a game asks whether to make one, shows how far it is, and then starts the game. That takes
  about 8 minutes for a middle sized program, longer for bigger ones; Cancel leaves nothing behind. **This is experimental:** so
  far only Crash Bandicoot is known to run with it. Animal Crossing hangs early on; set AOT Code to Off for it.
- **AOT Cache** (new menu): the files that are there, Build For A Game, Build Again, and Last Build with its log. A game's own page says
  which file it has. The code needs Cycle Checks Reduced and IRQ Registers Fast. There are no AOT files in this zip, but a config for
  Crash Bandicoot (`games/GameCube/aotconfig/GCBE7D.cfg`), which makes its file faster. It is for one version of the disc.
- **CPU Float** has three choices: Fast (default), Safe (what Fast was before) and Exact. Fast may differ in the last bits, in which
  NaN comes out and in the sign of a zero. If a game misbehaves, try Safe. An AOT file fits only the choice it was made for.
- **Threads:** the CPU's stays on core 1, the GX thread on core 0, where the interrupts are. `--pin off` turns that off.
- **Audio DMA:** one event a buffer (or 256 samples) instead of one every 8 samples. A game that rewrites a buffer while it plays could
  sound different; please tell us.
- **A game's own settings** were lost at the next start of the launcher when its path has a "]" in it ("Game [!].iso"). Fixed; what
  was lost has to be set again.
- **A crash says where:** lines that begin with `crash :` at the end of the output. Please send them.

## r4-pre5

A new bitstream: **the core clock is 110 MHz, 10% more than r4-pre4's 100 MHz.** It meets its timing in all four conditions
checked, but it has not run on a board yet. Should you see wrong pixels or hangs that r4-pre4 doesn't have, please report them and
go back to it. The kernel module is r3's.

- **Faster drawing:** scenes that wait for the core should gain most. By simulation, not by measurement: some 5 to 7% in the
  heaviest scenes, 2 to 4% in others. A game that waits for the CPU gains nothing.
- **Overclock** is 141.4 MHz now (it was 140). As before, it is far over what the timing check covers: use it at your own risk,
  and try without it first when something looks wrong.
- The rest of nullGC is as in r4-pre4.

## r4-pre4

A new bitstream: video for CRTs, and one clock for sound, game and picture. It meets its timing in all four conditions checked
(r4-pre3's missed it by 0.05 ns in one). The kernel module is r3's. Nothing new here has run on a board or a display yet. Should
you see wrong pixels or hangs that r4-pre3 doesn't have, please report them and go back to it.

- **HDMI Mode** has three new choices for a CRT TV, a PVM or SCART behind an HDMI to VGA adapter: 480i (15 kHz), 576i (15 kHz) and
  Match Guest (15 kHz), which sends what the game's own video is, a real 240p too. The adapter must pass 15 kHz on; the README
  says which ones do. While nullGC runs, such a display gets no other signal. Before and after the game the picture is MiSTer's own.
- **Interlaced Games** (new option, for Match Guest (15 kHz)): Native, or Convert to 480p / 576p. **Convert sends 31 kHz, which can
  damage a display made for 15 kHz only.** The launcher asks first.
- **15 kHz Sync** (new option): Separate, or Composite for SCART and RGBS.
- **One clock:** with Speed Limit 100% or Prefer Audio, the game runs by the clock its sound is played with, in every HDMI Mode.
- **Picture Lock** (new option, On): in Match Guest, and in the 480 and 576 line modes with a game of that rate, each field of the
  game is shown once, not twice or left out now and then. For that some lines are a pixel or two longer or shorter in the first
  seconds. If your display goes black or jumps then, set it to Off, and please tell us which display it is.
- **Sound:** with Audio Stretch On a short stall no longer repeats sound. With it Off a long stall can leave out a bit, with a click.
- **Screenshots** have the status text above the picture when Show Stats is On.
- **The source code** this build was made from is in the zip now: `nullGC/nullGC-source.tar.gz`.

## r4-pre3

A new bitstream, for the HDMI modes and the start of locking sound and picture together. The kernel module is r3's. Nothing new
here has run on a board yet. The bitstream misses its timing by 0.05 ns of 10 in one of the four conditions checked (the slowest
chip, at 0 degrees C); it meets it in the other three. Should you see wrong pixels or hangs that r4-pre2 doesn't have, please
report them and go back to it.

- **HDMI Mode** (new option, 1080p): 480p at 59.94 Hz, 576p at 50 Hz, or Match Guest: 480p or 576p, at exactly the rate of the
  game's own video. Not every TV takes them: if the screen stays black, set it back to 1080p.
- **Sound and picture** now run from the same clock input in the FPGA, so they don't drift apart. The game's own time doesn't
  follow it yet.
- **Screenshots:** Print Screen on a keyboard, or a pad button you map to Screenshot in Pad Mapping, saves the game's picture as a
  PNG in `/media/fat/screenshots/GameCube`. The log has the file's name. The file can take some seconds to appear, and a press
  before that is ignored.

## r4-pre2

The bitstream and the kernel module are r3's. Nothing new here has run on a board yet, and nobody has listened to it.

- **Audio Stretch** (new option, On): a game that runs too slow has its sound slowed down with it at the same pitch, instead of
  breaking up. Below a fifth of the speed there are still gaps, and at 20 to 50 % a drum hit can be heard several times. With
  Speed Limit Off, a game that runs too fast has faster sound. It adds some delay. Off is as before.

## r4-pre1

The first test build towards r4. The bitstream and the kernel module are r3's. Nothing new here has run on a board yet.

- **JIT Regions, a bug fixed:** a value could be overwritten in a register while it was still needed, which gave wrong results in
  a game, its graphics for one.
- **Pad Mapping:** a trigger that reports both a button and an axis is mapped by its axis. Before, it could end up as an on / off
  button. Map such triggers again: saved mappings are not changed. Pull them at a normal speed, a very slow pull still takes the
  button.
- **Time:** nullGC reads the time from the ARM's own timer instead of asking Linux each time, for Prefer Audio, the waits between
  the threads and the frame pacing. It follows a CPU overclock. The log should say `time : the a9's global timer , 200 MHz` near
  its start (250 MHz with the CPU at 1 GHz). If the speed or the sound is off, please send the log with that line.

## r3

r3-pre31 and one fix: with FPGA Completion on Interrupts, a renderer that hung could freeze the game for good when the CPU was
on Interpreter, Idle Skip was off or Prefer Audio was on. It is reset again, as with Polling. The bitstream and the kernel
module are r3-pre31's. The biggest changes since r2:

- **Speed:** an ARM JIT instead of the interpreter, and faster code for vertices and lighting. Settings saved with r1 or r2 stay
  on Interpreter: set the CPU to JIT.
- **FPGA:** the renderer runs at 100 MHz instead of 75 and does the triangle setup too. It meets its timing everywhere.
- **Sound** over HDMI, and the music that games stream from the disc. Most games need Audio DSP: FPGA and the files
  `dsp_rom.bin` and `dsp_coef.bin` for it, which are not included.
- **Games:** many fixes; Crash Bandicoot, Crazy Taxi, Burnout 2, Rayman 3, Animal Crossing and Super Mario Sunshine were
  used for testing.
- **New in the launcher:** FPGA Completion, Time Reconciliation, FPS Target, 480i to 480p, Scanlines, and more JIT options.
- **Known limits:** most games are still well below full speed, and there are no memory cards. What r3-pre31 added has not been
  confirmed on a board in all its parts: if something breaks, set FPGA Completion to Polling first.

## r3-pre31

Confirmed on a board since pre30: Crash Bandicoot runs, the missing music plays, left and right are right. What is new here
has only run on a PC and in simulation so far; each part has its own option to turn it back.

- **FPGA:** a new bitstream that meets its timing everywhere. The only change is what Scanlines needs.
- **FPGA Completion** (new option, Interrupts): the renderer and the audio DSP now say with an interrupt when they are done,
  so nullGC no longer stops to wait for the FPGA at the end of each frame, nor looks at the DSP all the time. Meant to be
  faster, most of all with Audio DSP on. If the interrupts don't arrive, the log says so and nullGC polls for the rest of the
  run. If a game hangs, or its sound or picture breaks, set it to Polling, for all games or for that one. The zip has a new
  `mem_wc.ko` for it, which the launcher loads.
- **Time Reconciliation** (new option, Prefer Video): what gives way when a game is too slow. Prefer Video is as before: every
  frame, in slow motion. Prefer Audio follows the real clock, so that sound and speed stay closer to right and the game
  skips frames. It can't help when the renderer is what is slow, or a game is far below full speed: the sound still breaks
  up then. Use it with FPGA Completion on Interrupts.
- **FPS Target** (new option, Auto; for Prefer Video): 60, 50, 30 or 25 tells the game that its frames take that long. A
  slow game that can skip steps then draws fewer frames and plays closer to its real speed. No effect in games that don't
  wait for the renderer this way, Crash Bandicoot for one.
- **480i to 480p** (new option, On): interlaced games that keep both fields in one frame buffer now show the whole 480 line
  picture, without the up and down shake. Turn it off if moving things show combed edges.
- **Scanlines** (new option, Off): Alternating Fields shows each field's lines at their own places with black between
  them, in interlaced games. The picture is darker and flickers, more so below full speed.

## r3-pre30

- **FPGA:** a new bitstream that meets its timing everywhere. pre29's missed it slightly, which could have caused wrong
  pixels or hangs. It has the same fixes as pre29's; the lockup fix is still to be confirmed on a board.
- **Music:** nullGC now plays the sound that games stream straight from the disc. Crazy Taxi and Crash Bandicoot
  play their music that way; it was silent in every build so far. It works with Audio DSP on or off. Whether the missing
  voices are back too is still to be checked.
- **Left and right** were swapped, and are right now.
- **Log:** a line every 10 seconds says how much sound was sent, and whether it ran dry or was dropped.

## r3-pre29

- **FPGA:** a new bitstream, now built straight from the sources that the simulation tests. It fixes:
  - the occasional lockup of pre27 and pre28: reproduced and fixed in simulation, not yet confirmed on a board;
  - effects that shift textures with another texture (water, heat haze), wrong in every build so far;
  - a rare hang that was possible with Audio DSP on FPGA.
- **Known problem:** this bitstream misses its timing by a little (0.045 ns too slow when hot, and a hold check by 0.091
  ns). Wrong pixels or a hang can come from that. Leave Clipper Clock on Normal.
- **Vertex code:** the ARM code for triangles is faster, and texture coordinates on lines and points with very large
  textures are right.
- **Guest RAM Window:** nullGC now does the cache maintenance around emulated DMA (disc, audio RAM, memory card) itself.
  Not yet run on a board: watch disc loading and level changes.
- **Audio DSP:**
  - The ROM files `dsp_rom.bin` and `dsp_coef.bin` are also looked for in `/media/fat/games/GameCube` and the game
    folder in use.
  - If they are missing or have the wrong size, or Guest RAM is Mirror, the launcher shows an error instead of quietly
    starting without the DSP.
- **Sound over HDMI:** nullGC now sends its sound to the board. Most games need Audio DSP: FPGA and the two ROM files
  for it; below full speed it breaks up. Not yet run on a board.
- **Speed Limit:** games no longer run faster than the console. The new launcher option turns the limit off.
- **Lockups:** the log says more about where the FPGA stopped (the `PERF` line).
- **This file** comes with every test build.

## r3-pre28

- **FPGA:** a new bitstream. The audio DSP meets its 90 MHz timing; pre27's missed it slightly.
- **Discs:** booting a disc with Guest RAM Window clears stale cache contents after each read.
- **Known problems:**
  - The picture can occasionally lock up and then resume, as in pre27, also with Audio DSP off. pre26's `clipper.rbf` does
    not do this.
  - With Audio DSP on FPGA a game could in rare cases hang (pre27 too). Found by review, not seen on a board.
- **No sound yet:** nullGC does not send audio to the board, with the audio DSP either.

## r3-pre27

- **FPGA:** the renderer prepares triangles further ahead, and the audio DSP is in the bitstream.
- **Speed:** new ARM code for the FPGA's triangle setup makes up for pre26's slowdown: about twice pre26's speed in Crash
  Bandicoot on a Raspberry Pi 4, not measured on a MiSTer.
- **Launcher:** new options Audio DSP (Off / FPGA) and Vertex Code (Fast / Old; Old is pre26's).
- **Audio DSP** on FPGA needs your own `dsp_rom.bin` and `dsp_coef.bin` in `/media/fat/nullGC`, and Guest RAM Window. Without
  them it stays off and only the log says so. There is no sound from the board yet, with it either.
- **Known problem:** the picture can occasionally lock up and then resume.

## r3-pre26

- **FPGA:** a new bitstream that does the triangle setup itself, still at 100 MHz. Leave Clipper Clock on Normal with it.
- **Slower for now:** the ARM code for the new triangle format isn't optimised yet, so games limited by the CPU lose speed
  against pre25.

## r3-pre25

- **Super Mario Sunshine:** the FPGA no longer hangs in the first level. The bug was not specific to this game.

## r3-pre24

- **Super Mario Sunshine** boots and gets into its first level, without sound.
- **Known problem:** it will probably freeze in that level. Fixed in pre25.

## r3-pre23

- **Burnout 2 and others:** the frame of green junk on every second field is gone.

## r3-pre22

- **Animal Crossing:** the title and K.K.'s menu are no longer black. Other games with black or wrongly coloured objects
  may be fixed too.

## r3-pre21

- **Show Stats** has a third line: what the CPU and GX threads wait for. The log has the same numbers.
- **GX Backend Null** skips the vertices completely, so it shows the most the CPU side can reach.

## r3-pre20

- **Launcher:** new option GX Backend (FPGA / Null). Null draws nothing and doesn't load the core, to measure the CPU side.

## r3-pre19

- **Speed:** the CPU and GX threads never sleep while they wait for each other, draws are processed as their vertices
  arrive, and with GX Sync Relaxed the JIT writes straight into the graphics FIFO.

## r3-pre18

- **JIT Regions:** fixes the misshapen cubes in 3D_Sample5, a bug of pre16 and pre17. The corruption in Crash Bandicoot
  probably had the same cause, but that is not confirmed: please report it if you still see it.
- **Speed:** 3D_Sample5 should no longer be slower with JIT Regions on, apart from the first seconds (measured on a
  Raspberry Pi 4 only).
- **Launcher:** new option Cycle Checks (Reduced / Full), for JIT Regions.

## r3-pre17

- **JIT Regions:** less code for registers and flags that nothing reads.
- **Launcher:** new option IRQ Registers (Fast / Exact).
- **Known problem:** wrong graphics with JIT Regions on, as in pre16. Use pre18, or turn JIT Regions off.

## r3-pre16

- **JIT Regions:** hot code is now compiled as regions of several blocks, with loops. New launcher option (On / Off).
- **Graphics:** much more of the vertex, lighting and triangle work uses NEON.
- **Known problems:** wrong graphics with JIT Regions on, seen in 3D_Sample5 and Crash Bandicoot, and 3D_Sample5 is slower
  with them than without. Use pre18, or turn JIT Regions off.

## r3-pre15

- **Launcher:** new option GX Sync (Relaxed / Strict), for GX Thread Threaded. With Relaxed, the default, the game no longer
  waits for the GX thread at every interrupt check. Try Strict if a game hangs or flickers.
- **Graphics:** only triangles that are drawn get lit, and flat ones are cheaper to set up.

## r3-pre14

- **Graphics:** less copying of vertices, NEON for colours and lights, and writes to the graphics FIFO are compiled inline.
- **GX Thread Inline** handles the FIFO in batches of 2 KB.

## r3-pre13

- **Floating point:** games that set the CPU's NI flag, which is most of them, now run native floating point too. Before,
  all their floating point went through the interpreter.
- **Launcher:** new option CPU Float (Fast / Exact). Fast is the default; try Exact if something looks wrong.

## r3-pre12

- **Loading:** much faster. Interrupt switches and clock reads are cheap now, and the disc runs at 16 times the real speed.
- **Launcher:** new options Code Checks (On Flush / Full / None) and Disc Speed (Fast / Real).

## r3-pre11

- **Fast memory access** now works with Guest RAM Window too, the default. The log says how much address space it got.
- **JIT:** fixes a slowdown in long sessions, new in pre10.

## r3-pre10

- **JIT:** fast memory access, only with Guest RAM Mirror (the default is Window), and native floating point and paired
  singles, which most games only get from pre13 on.
- **Known problem:** it can slow down in long sessions. Fixed in pre11.

## r3-pre9

- **FPGA:** a new bitstream. Show Stats no longer spoils the first lines of the picture under it.
- **Packaging:** the first zips of pre8 and pre9 had no `Scripts/nullGC.sh`; both were made again with it.

## r3-pre8

- **FPGA:** a new bitstream at 100 MHz (75 before).
- **Launcher:** new options Clipper Clock (Normal / Overclock, 140 MHz, outside its guaranteed timing) and Show Stats.
- **Speed:** loading screens are faster, RAM accesses are inline in the JIT, vertices and lights use single precision, and
  Idle Skip can jump further.
- **Known problem:** Show Stats can spoil the first lines of the picture under it.

## r3-pre7

- **Launcher:** new option Idle Skip (Normal / Aggressive / Off): skips loops where the game only waits. Aggressive is
  faster but not exact.
- **Log:** a speed line every 5 seconds.
- **Guest RAM Window:** fixes, among them one where the CPU could read old data. An older `mem_wc.ko` is replaced when a
  game starts.

## r3-pre6

- **Guest RAM Window:** the emulated RAM is now in the FPGA's own memory window, so textures and copies are no longer moved
  back and forth. New launcher option Guest RAM (Window / Mirror). Window is the default and needs
  kernel 6.18.38-MiSTer; without it nullGC uses Mirror.
- **Checksums:** `nullGC/SHA256SUMS`, to check the files after copying.
- **Known problem:** with Window the CPU can read old data, which can show as glitches. Fixed in pre7.
- The bitstream is r1's.

## r3-pre5

- Not handed out: a first package of the 100 MHz bitstream, without pre6's Guest RAM Window. The bitstream came with pre9.

## r3-pre4

- **Speed:** `mem_wc.ko` for faster writes to the FPGA's memory. It needs kernel 6.18.38-MiSTer; with another one nothing
  changes.

## r3-pre3

- **Packaging:** `clipper-load` is the one of the first r3-pre again; nullGC itself stays statically linked.
- **Known problem:** sometimes an older frame shows for a moment, probably because of GX Thread Threaded (not
  confirmed).

## r3-pre2

- **Packaging:** nullGC and `clipper-load` are statically linked again. The failed starts of r3-pre and r3-pre2 most likely
  came from files damaged by FTP: copy by SD card, or in binary mode.

## r3-pre

- **JIT:** the first one for the ARM, and the default in new settings. Settings saved with r1 or r2 stay on Interpreter: set
  the CPU to JIT. The tester saw 2 to 3 times the speed with it, still 1 to 5 fps (with r3-pre3).

## r2

- **Packaging:** nullGC and `clipper-load` use the MiSTer's own C library, so the zip is smaller. Nothing else changed.

## r1

- The first test build: games run on the MiSTer with the FPGA renderer at 75 MHz, the launcher with settings for all games
  or one, and gamepads with button mapping.
- **Limits:** the CPU is interpreted, so it is very slow. No sound and no memory cards.
- **Known problem, up to r3-pre28:** effects that shift textures with another texture (water, heat haze) can be wrong. The
  bitstream had an error there that the simulated FPGA did not have.
