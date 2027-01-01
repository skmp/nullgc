# Golden vectors (v1)

Golden vectors are the test input for the FPGA C model (`fpga/model/`) and the Verilator bench (`fpga/sim/`).
A file holds two things:

- the command stream the ARM side would send to the FPGA for some frames, in the format of
  [COMMANDS.md](COMMANDS.md): ring commands, the arenas they point to, and the guest RAM bytes they read;
- what the FPGA must produce, taken from the sw renderer at every barrier: the EFB tiles after each segment,
  the guest RAM bytes after each copy, the TMEM bytes after each TMEM load, the value of each CPU EFB read,
  and every tile at the end.

The vectors are made by the emulator while it runs a program with the sw renderer, and only when asked to.
They are produced at test time and never committed (a capture of 2 frames is 14-28 MB).

## 1. Making vectors

    nullGC_headless --gx-inline --gx-golden out.ngv --gx-golden-frames 20:2 [--frames N] program.dol

- `--gx-golden file` turns recording on (sw backend only). Without it nothing changes: the renderer pays one
  predictable branch per backend call and the texture cache one per decoded image.
- `--gx-prims records|compact|strips` (default records): the prims of the segments, for a core of VERSION 1, 2 or 3 (COMMANDS.md 5.4,
  5.4.1, 5.4.2). Each SEGMENT command says whether it has records or the others (`GV_SEG_COMPACT`), the SEGINFO before it whether its
  references are 5.4.2's (`GV_SI_RECS`), so the file version is the same and the readers take all three;
  `gold_prim` sets a compact prim up with the model's unit (`fpga/model/mdl_suc.cpp`). Files with records are byte for byte what they
  were.
- `--gx-golden-frames skip:count` counts XFB copies: recording starts right after copy number `skip` and stops
  right after `count` more copies (`count` 0: until the emulator exits). Default `0:0`: from the start to the end.
- Use `--gx-inline`. With the threaded GX consumer the CPU can write guest RAM while the GX thread reads it, so
  the bytes the capture reads may not be the bytes the renderer read. The frames are the same either way;
  only the capture's view of guest RAM can differ.
- Recording does not change any pixel. The frame CRCs are the same with and without it (the ctests below
  check this).

`ngv_strips compact.ngv out.ngv` (`fpga/sim/core/`) makes the third kind out of a file of the second: the same triangles and pictures.

Tools (built with the normal CMake tree, native builds and cross builds that have an emulator):

| Target | What it is |
|---|---|
| `gold_read` (`fpga/common/gold_read.h`) | reader library: records, a sparse DDR3 image, decoders for segments, tile lists, prim records, state records, check records. It links no emulator code (it uses types and constants from `src/` only). |
| `gold_replay file [-v] [-q]` (`fpga/common/gold_replay.cpp`) | runs the vectors the way the FPGA does (tile by tile from the tile table, prims from the chunk chains, state rebuilt from the state groups only, copies and TMEM loads from their raw BP words, guest RAM only from MEM records) through the reference functions of COMMANDS.md section 13, and compares every expected output. Exit 0 when every comparable check matched. |

ctests (labels `full;fpga`, plus `unit;fpga` for `gold_unit`):

| Test | Program | Frames | What it covers |
|---|---|---|---|
| `gold_cube_tex` | opengx cube_tex | 20:2 | RAM textures, many syncs |
| `gold_fbo` | opengx fbo | 20:2 | EFB copy to a texture, then sampled (the copy feedback loop) |
| `gold_3D_Light1` | grrlib 3D_Light1 | 20:2 | 20,000 prim references, lighting |
| `gold_240p_menu` | 240p test suite | 60:2 | 2D, 33 segments per frame |
| `gold_unit` | `tests/gx_golden_test.cpp` | all | TMEM loads with and without a conflict, CI and preloaded maps, a texture changed under the cache (INEXACT), blending, late z with an alpha test (passing, and failing behind a band), the 8 ISP z functions, an RGBA6 batch split by a WMASK change, copy to a texture then sampled, copy + clear with z (ZDEAD) with a full-EFB rect and with a rect off the tile edges, peek/poke, reset; then the units' paths the homebrew vectors miss (`more()`): an RGBA6 clear with alpha update only and z over stored tiles (CPEND with CMASK 0x00003F, ZPEND), a rect over part of them (a tile LOAD through the merge) and a poke into one (a FLUSH, z from ZVAL), a partial RGBA6 alpha-only clear, texture copies with the box filter, gamma 1.7 and 2.2 and a saturating filter, an XFB copy with the y scale, fog with range adjust past its 320 clamp, a one + one blend that saturates |

Each program test checks the program's usual frame CRCs with recording on, then runs `gold_replay`. Swiss
(TLUT loads, CI textures, 46 TEX_INVAL per frame) passes too but is not registered (its run takes about a minute).

## 2. File layout

All words are 32-bit little-endian. Byte data (MEM, DDR, CHECK_RAM, CHECK_TMEM, the TMEM part of INIT) is
stored as bytes in file order, padded with zero bytes to a whole word.

Header, 8 words:

| Word | Value |
|---|---|
| 0 | GV_MAGIC 0x56474E4E ("NNGV" in file byte order) |
| 1 | GV_VERSION, 5 (1 had the older primitive record; 2 had neither the measured texture divide nor the EARLY bit in the ISP word, and treated blend bit 11 as subtract; 3 was never released; 4 had no copy ring in INIT, wrote XFB lines (w + 1) & ~1 pixels wide and ignored the copy field mode and odd source x) |
| 2 | guest RAM bytes (24 MB) |
| 3, 4 | EFB width, height (640, 528) |
| 5 | tile size (32) |
| 6, 7 | skip, count of `--gx-golden-frames` |

Then records until the end of the file:

| Word | Value |
|---|---|
| 0 | bits 24-31 type, bits 0-23 flags (per type) |
| 1 | n, payload words |
| 2 .. n + 1 | payload |

Readers refuse a file of another version and print both versions. They skip types they do not know. The
constants are in `src/gc/gx/sw/sw_gold_fmt.h` (the writer and all readers share it; no includes).

## 3. Records

| Type | Name | Payload |
|---|---|---|
| 1 | INIT | 340 tiles in tile order, each 1024 colour words then 1024 z words (row major, 32 wide; rows y >= 528 are 0); then the TMEM image, 1 MB in guest order; then the copy ring, 2 KB: [tile 2][y 16][x 16] pixels of 4 bytes (r g b a, or y u v a; COMMANDS.md 7.3) |
| 2 | MEM | w0 guest address pa, w1 byte count n, then n bytes in guest order. pa and n are multiples of 32 |
| 3 | DDR | w0 phys address, w1 byte count, then the bytes as they are in DDR3 (the arena words little-endian) |
| 4 | CMD | one ring command: the header word and its payload words, exactly as in the ring (COMMANDS.md 4.2) |
| 5 | SEGINFO | before each SEGMENT: w0 segment id, w1 flags (below), w2 prims, w3 draws, w4 prim references, w5 state records |
| 6 | CHECK_TILES | flags: 0 after the SEGMENT just before it, 1 after a COPY with clear (the tiles the clear touched), 2 at the end (all 340 tiles). w0 tile count; then per tile: one word t \| tile flags << 16, 1024 colour words, 1024 z words |
| 7 | CHECK_RAM | after a COPY: w0 pa, w1 n, then the n guest RAM bytes of the copy's destination range |
| 8 | CHECK_TMEM | after a PRELOAD / TLUT_LOAD: w0 TMEM byte offset, w1 n, then n bytes (TMEM offsets wrap at 1 MB) |
| 9 | PEEK | CPU EFB read: w0 x, w1 y, w2 z flag, w3 the raw EFB word expected from the aperture (24 bits), w4 the value the CPU got after the ARM's format conversion |
| 10 | POKE | CPU EFB write: w0 x, w1 y, w2 z flag, w3 the raw EFB word to write through the aperture, w4 the value the CPU wrote |
| 11 | END | totals: records (including END), segments, prims, prim references (with RECS: the references, not their triangles), copies, fences, inexact segments, frames |

SEGINFO flags:

| Bit | Name | Meaning |
|---|---|---|
| 0 | INEXACT | texture bytes changed under a texture the sw cache still held, or under one the open segment had used before a hoisted TEX_INVAL (COMMANDS.md 10.4). The sw renderer may have used older texels than the FPGA reads. Compare, report, but do not fail |
| 1 | SPLIT | a single draw did not fit in the arenas and was split; this segment's tile check was taken before the draw ran and does not match it |
| 2 | RAMTEX | the segment samples RAM textures (statistics) |
| 3 | TMEMTEX | the segment samples preloaded or CI maps (statistics; also what triggers the TMEM conflict rule) |
| 4 | RECS | the references and records are those of COMMANDS.md 5.4.2 (the SEGMENT itself does not say so) |

Tile flags in CHECK_TILES: bit 0 ZDEAD, the tile's z store is elided (COMMANDS.md 9.4), do not compare its z.

## 4. How to run a file

A consumer keeps three memories: guest RAM (24 MB, all zero at the start), a DDR3 image (sparse; the arenas),
and the FPGA's own state (EFB tiles in SDRAM, TMEM image, caches). It then handles the records in file order:

1. INIT: load all 340 tiles (no pending clears), the TMEM image and the copy ring; drop all texture caches.
2. MEM: write the bytes into guest RAM. With GUEST_FWD = 0 guest byte pa lives at phys GUEST_TOP - 1 - pa
   (COMMANDS.md 3.3, default GUEST_TOP 0x35800000); the file always has guest order.
3. DDR: write the bytes into the DDR3 image.
4. CMD: push the words into the ring and run the command to retirement (MVP order, COMMANDS.md 4.1).
5. CHECK_*, PEEK: compare. CHECK_TILES with flags 0 compares the tiles of the SEGMENT right before it, with
   pending clears applied (COMMANDS.md 9.2); with ZDEAD tiles, colour only. CHECK_RAM compares guest RAM,
   CHECK_TMEM the TMEM image. A PEEK goes through the aperture (COMMANDS.md 11.3) and compares the raw word.
6. POKE: write the raw word through the aperture.
7. If the last SEGINFO had INEXACT or SPLIT, a tile mismatch at its check is reported, not failed, and the
   consumer then loads the expected tiles (so the difference does not carry into later checks). `gold_replay`
   does this.

All MEM and DDR records a command needs come before it. The model never needs guest RAM it was not given:
textures read from RAM, TMEM load sources and copy destinations are all sent. Guest RAM the consumer wrote
itself (copies) is not sent again.

The command stream is exactly what the ARM would put in the ring, so a bench can also feed the CMD words
through a real ring at RING_BASE and the DDR records at their phys addresses.

## 5. The ARM side in the writer

The writer (`src/gc/gx/sw/sw_gold.cpp`) is a reference implementation of the ARM's job in COMMANDS.md 12.1,
running next to the sw renderer. Its choices, which a C model may rely on in these vectors:

- Setup and binning: `gx_rs_setup` and `gx_prim_setup` on the draw's triangles (the same bits the renderer
  uses); each prim is referenced by every tile its bounding box touches, in prim order.
- Arenas: the default memory map of COMMANDS.md 3.2, two sets alternating per segment: prims at
  0x30C00000 / 0x31C00000 (16 MB), states at 0x30200000 / 0x30300000 (1 MB), tile table at 0x30400000 /
  0x30800000 with the chunks from +0x2000 (4 MB in all). The tile table lists non-empty tiles in increasing t.
- State: groups and headers are written to the segment's state arena when their words change; a new segment
  starts with an empty state arena.
- Barriers: COPY closes the segment (ZDEAD set when the copy clears and writes z and the format is not Z24);
  sync closes it and writes FENCE (the value counts fences from 1); peek and poke close it and write a FENCE
  only when a command was written since the last FENCE; TEX_INVAL is hoisted (written at once, ahead of the
  open segment); PRELOAD and TLUT_LOAD close the segment when it sampled any preloaded or CI map (the MVP's
  conservative rule, COMMANDS.md 7.4), and are hoisted otherwise; reset discards the open segment and writes
  EFB_RESET. A draw that does not fit the remaining arena space closes the segment first.
- MARK with FLAGS bit 0 (end of frame) follows each XFB copy; its value is the XFB copy number.
- Guest RAM: a texture's bytes are sent when the sw texture cache decodes it (so they are the bytes the
  renderer used), TMEM load sources when the load is issued, and copy destinations just before the COPY (so
  bytes the copy does not write, such as stride gaps, are also known). Only 32-byte lines the consumer does not
  already have with the same bytes are sent. Textures decoded before recording started are sent at the start,
  from the bytes they were decoded from.

## 6. Numbers (2 frames each, gcc build, --gx-inline)

| Program | File | Segments | Prim refs | Tiles run | Checks | Notes |
|---|---|---|---|---|---|---|
| cube_tex | 14.3 MB | 2 | 1,744 | 600 | 942 | 7 fences per frame on empty segments |
| fbo | 28.5 MB | 6 | 4,152 | 1,800 | 2,146 | 3 segments per frame (copy to texture) |
| gl2gears | 22.6 MB | 263 | 2,994 | 1,327 | 1,669 | about 560 syncs per frame, so about 130 one-draw segments per frame |
| 3D_Light1 | 18.6 MB | 2 | 20,650 | 175 | 1,117 | |
| 3D_sample3 | 19.5 MB | 2 | 19,002 | 343 | 1,286 | |
| 240p menu | 14.4 MB | 66 | 800 | 400 | 1,062 | |
| Swiss | 19.3 MB | 2 | 4,212 | 600 | 1,544 | 2 TLUT_LOAD, 92 TEX_INVAL (hoisted) |
| unlimited3d (390:2) | 22.7 MB | 4 | 1,730 | 696 | 1,640 | |

All 14 3D demos, 240p and Swiss replay with 0 mismatches and no INEXACT segments. The files are byte-identical
on all five build targets (gcc, clang, i686, ppc64be and armhf under qemu; checked for cube_tex and fbo). Most of a file is the tile
checks (8 KB per tile) plus INIT and the final check (about 6.5 MB together).

## 7. Limits and known differences

- The INIT EFB has no pending clears; a model starts with every tile in SDRAM.
- INEXACT is conservative: when the sw cache drops everything because it passed its budget, the next decode
  may flag segments that are in fact exact.
- Copy destination ranges are the bounding range of the copy's rows (stride gaps included). The gaps are sent
  before the copy, so they compare equal. An XFB copy writes lines of its width rounded up to 16 pixels; with
  field mode 2 or 3 every other line, with mode 1 none (no CHECK_RAM).
- A capture taken with the threaded GX consumer may see guest RAM at a different time than the renderer did
  (section 1).
- Only the sw backend records, from its serial rasterizer: `--gx-golden` turns off the deferred tile-parallel
  queue (`--gx-sw-threads`).
