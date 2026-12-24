# Changes

What is new in each test build since the one before it, newest first.

## r3-pre29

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

- **FPGA:** a new bitstream. The audio DSP meets its 90 MHz timing (pre27's missed it slightly) and takes its interrupt
  back itself.
- **Discs:** booting a disc with Guest RAM Window clears stale cache contents after each read.
- **Known problem:** the picture can occasionally lock up and then resume, as in pre27. pre26's `clipper.rbf` does not
  do this.
- **No sound yet:** nullGC does not send audio to the board, with the audio DSP either.

## r3-pre27

- **FPGA:** the renderer prepares triangles further ahead, and the audio DSP is in the bitstream.
- **Launcher:** new options Audio DSP (Off / FPGA, needs your own ROM files) and Vertex Code (Fast / Old).
- **Vertex code:** new ARM code for the FPGA's triangle setup.
- **Known problem:** the picture can occasionally lock up and then resume.
