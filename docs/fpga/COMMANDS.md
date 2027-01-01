# clipper-rtl-lite: ARM <-> FPGA command spec (v0.1)

This is the interface between the ARM side of nullGC on MiSTer (the second Cortex-A9: GX FIFO, CP, vertex
loading, XF, setup and binning) and the FPGA GX renderer, clipper-rtl-lite (raster, texturing, TEV, PE, EFB
copies). It is written so that the C model (`fpga/model/`), the golden-vector dumper and the RTL can be built
from it alone. Where it says "exactly as `foo()`", the nullGC function is the reference and the output must
be bit-identical to it.

Status: draft for the MVP. Nothing here has run on hardware. Numbers marked [D] are derived here, [U] are
unverified, [M] are to be measured (see BOARD.md section 8).

Contents

1. Model and terms
2. Register map (lightweight bridge)
3. Memory: address spaces, memory map, guest RAM byte order
4. The command ring and its commands
5. Segments: tile table, tile lists, primitive records, state records
6. Inside a segment: ISP, batches, spans, TSP, PE (flush rules)
7. Barriers and ordering, command by command
8. Feedback loops: how each one is handled
9. EFB tiles, lazy clears, load skip and store elision
10. Texture fetch: sources, cache, queue, invalidation
11. Completion, interrupts, peek/poke, reset, errors
12. What the ARM does for each backend call
13. Bit-exact reference table
14. What came from polly2-rtl and what changed
15. Open questions and uncertain points

---------------------------------------------------------------------------------------------------------------

## 1. Model and terms

The reference renderer (`src/gc/gx/sw/`) draws each primitive in submission order, pixel by pixel: early z,
TEV (with texture sampling), alpha test, late z, fog, blend, write. The FPGA must give the same EFB and the
same guest RAM bytes, but it works on 32x32 tiles and reorders work between tiles. Per pixel the order of
primitives is kept, which is why the result is the same (the sw renderer bins the same way: `sw_raster.cpp`).

Terms used below:

- **EFB**: 640x528 pixels, one 24-bit colour word and one 24-bit z word per pixel (`sw/sw.h`). Tiles are 32x32,
  20 across and 17 down (340 tiles, `GX_TILES`). The bottom tile row has 16 valid rows (y 512-527).
- **Prim**: one triangle after setup (`gx_prim`, `setup/setup.h`). Lines and points arrive as triangles.
- **Segment**: all primitives between two global barriers. The ARM bins a segment's prims into per-tile lists.
  The FPGA runs one segment tile by tile: load tile, run its list, store tile. A segment is the unit of work
  the ARM submits with one SEGMENT command.
- **Barrier**: a command that needs all earlier drawing finished on some or all tiles: EFB copy, conflicting
  TMEM load, fence (draw done / token), peek/poke. Section 7 lists them.
- **ISP**: the coverage and depth unit. It owns the tile's z buffer, except during "late z" (section 6.4).
- **TSP**: the shading unit: attribute evaluation, texture fetch, TEV, alpha test.
- **PE**: pixel engine: late z, fog, blend/logic, destination alpha, dither, format encode, write masks.
- **Batch**: a run of consecutive prims in one tile's list that only overwrite colour. The ISP resolves which
  prim is visible at each pixel for the whole batch before anything is shaded, so only visible pixels are
  shaded and textured (hidden surface removal without sorting). Any prim that is not batchable closes the
  batch (section 6.3).
- **Span**: the ISP -> TSP work item: one prim, one quad row (2 pixel rows) of a tile, a 64-bit pixel mask.
- **phys**: an HPS physical byte address, as the ARM and the f2sdram ports both see it.

All words in memory are 32-bit little-endian (ARM native) unless the text says "guest order". Reserved bits
are written as 0 by the ARM and ignored by the FPGA. Sizes in "units" are 32-byte units.

---------------------------------------------------------------------------------------------------------------

## 2. Register map (lightweight bridge)

The register block sits on the lightweight HPS-to-FPGA bridge (0xFF200000 + core offset; polly2 used offset 0,
BOARD.md section 3). The core offset under the MiSTer framework is [U]. All registers are 32 bits; the ARM uses
32-bit accesses only.

| Offset | Name | Access | Meaning |
|---|---|---|---|
| 0x000 | ID | RO | 0x4E475831 ("NGX1") |
| 0x004 | VERSION | RO | spec version, major << 16 \| minor, and with it the prims the core takes: 0x00000001 prim records (5.4), 0x00000002 compact prims (5.4.1), 0x00000003 records of up to 8 triangles too (5.4.2; the first trial bitstreams, `f1-st2-*`, take these and say 2: `--clipper-strips on`, 5.4.2). This document has all three. The ARM reads it at start (a 2 is probed, 5.4.2) and writes that kind; another value: it does not start the core |
| 0x008 | CTRL | RW | bit 0 RUN (fetch commands); bit 1 SOFT_RESET (self-clearing, aborts everything, see 11.4); bit 2 GUEST_FWD (guest RAM stored forward, see 3.3); bit 3 TEXINV_STRICT (see 7.5, informational for the ARM, the FPGA ignores it); bit 4 IRQ_EN; bits 8-9 GUEST_PORT (0 f2sdram, 1 ACP through the FPGA-to-HPS bridge, see 10.1) |
| 0x00C | STATUS | RO | bit 0 BUSY (a command is executing); bit 1 IDLE (RING_RPTR == RING_WPTR, nothing executing, all writes acknowledged); bit 2 ERROR (halted); bits 8-15 error code (11.5) |
| 0x010 | RING_BASE | RW | phys, 4 KB aligned; write only while RUN = 0 |
| 0x014 | RING_SIZE | RW | bytes, power of 2, 4 KB to 16 MB |
| 0x018 | RING_WPTR | RW | byte offset of the end of the last command written by the ARM (the doorbell); multiple of 4 |
| 0x01C | RING_RPTR | RO | byte offset of the next command the FPGA will read; the ARM may reuse ring space up to it |
| 0x020 | FENCE_DONE | RO | value of the last retired FENCE |
| 0x024 | FENCE_ADDR | RW | phys, 4-byte aligned; 0 = no memory write-back of fences |
| 0x028 | IRQ_STATUS | RW1C | bit 0 FENCE (a FENCE with IRQ set retired); bit 1 ERROR |
| 0x02C | IRQ_MASK | RW | same bits; 1 = enabled |
| 0x030 | GUEST_TOP | RW | phys of the first byte above guest RAM when GUEST_FWD = 0; guest RAM base when GUEST_FWD = 1 (section 3.3); 4 KB aligned |
| 0x034 | GUEST_SIZE | RW | guest RAM bytes (RAM_SIZE, 24 MB for the GameCube) |
| 0x038 | TMEM_BASE | RW | the TMEM image (1 MB): bit 0 selects the space (0 DDR3 phys, 1 SDRAM), bits 20-31 the 1 MB aligned base |
| 0x03C | EFB_BASE | RW | SDRAM byte address of the EFB tiles, 4 MB aligned (default 0) |
| 0x040 | ERR_INFO | RO | ring offset of the command that faulted |
| 0x044 | ERR_DATA | RO | error detail (the offending word or address) |
| 0x050 | APER_ADDR | RW | EFB aperture address: x bits 0-9, y bits 10-19, bit 20 Z, bit 31 AUTOINC (x + 1 after each APER_DATA access) |
| 0x054 | APER_DATA | RW | EFB aperture data (11.3) |
| 0x07C | PERF_CTRL | WO | writing 0x0BAD0000 clears all PERF counters |
| 0x080-0x0FC | PERF[0..31] | RO | counters, also cleared by SOFT_RESET |

PERF counters (all 32-bit, wrap): 0 core clocks while BUSY; 1 segments; 2 tiles run; 3 prim references read;
4 prims with no covered pixel in the tile; 5 batches; 6 ordered prims; 7 spans; 8 quads shaded; 9 pixels
written; 10 ISP stall clocks (TSP queue full); 11 TSP stall clocks (texture); 12 PE stall clocks; 13 late-z
drains (6.4); 14 texture requests; 15 texture line misses; 16 texture lines prefetched; 17 SDRAM bytes read /
64; 18 SDRAM bytes written / 64; 19 DDR3 bytes read / 64; 20 DDR3 bytes written / 64; 21 tile colour loads
skipped (clear); 22 tile z loads skipped; 23 tile colour stores; 24 tile z stores; 25 z stores elided (9.4);
26 copies; 27 TMEM loads; 28-31 reserved.

The board's registers follow at 0x100-0x1FC (crl_board, RTL.md 6.14 has the table; BOARD.md 9.4 / 9.5): the VI
(VI_CTRL, VI_XFB, VI_SIZE, VI_STRIDE, VI_STATUS), AUDIO_DATA, BOARD_REV (3), since BOARD_REV 3 CAPS at 0x12C and
the audio DSP at 0x130-0x1FC (DSP.md 9), and since BOARD_REV 2:

| Offset | Name | Access | Meaning |
|---|---|---|---|
| 0x100 | VI_CTRL | RW | bit 0 scan out, bit 1 line double, bit 2 the stats band (VI_BAND) |
| 0x104 | VI_XFB | RW | the XFB's guest address (32-byte aligned); with CAPS bit 1, bit 0 alternating fields (the lines between the XFB's black), bit 1 the XFB is the lower field: sampled together at the frame's first request. With CAPS bit 5 a write with bit 2 set gives the lower field's address in 15 kHz (the other one is the upper's then) |
| 0x118 | CLK | RW | bit 0 the core clock asked: 0 the base (timing closed), 1 the overclock (the same PLL's second output, never timing closed); reads bit 1 switching, bit 4 the clock running. Writing a new value resets crl_core (as SOFT_RESET and more: every register of this section back to its reset value, the ring empty) for a few microseconds while the clock is gated, switched and restarted; the board's registers keep theirs. The ARM polls until switching is 0 and the running bit is the one asked, then writes the start registers again (12.1) |
| 0x120 | CLK_KHZ0 | RO | the base clock in kHz (100000 in the current build) |
| 0x124 | CLK_KHZ1 | RO | the overclock in kHz (140000) |
| 0x128 | VI_BAND | RW | phys of the stats band, 640 x 30 YUYV (1280 bytes a line, 32-byte aligned), shown over the output's top 60 lines (30 in all modes but 1080p) |
| 0x12C | CAPS | RO | bit 0 the audio DSP, bit 1 VI_XFB's bits 0-1, bit 2 HDMI_MODE, bit 3 its 576p and totals, bit 4 AUD_CNT and AUD_VS, bit 5 15 kHz and no signal (0 up to BOARD_REV 2) |
| 0x134 | HDMI_MODE | RW | with CAPS bits 2 and 3 (without either it reads 0): bits 0 and 2 the HDMI out asked, 0 1080p60, 1 480p59.94, 5 576p50; reads bit 1 switching, bits 4 and 6 the one running. Bits 8-10 the pixels a line and 12-14 the lines a frame more than the standard's (-4 .. 3), in 480p and 576p: a write that changes only these is the next frame's, w/o a switch. A write of another mode stops the raster and the HDMI transmitter for up to 0.6 ms, nothing else (BOARD.md 9.9). The ARM polls until switching is 0. In 480p and 576p a source line is one output line (two with line double) and the first 480 (240), 576 (288) are shown. With CAPS bit 5 (BOARD.md 9.10): bit 3 with bit 0 15 kHz (9 480i / 240p, 13 576i / 288p; bit 7 it runs), VI_SIZE's lines and VI_STRIDE a field's, bits 12-14 half lines a field (odd interlaced, even progressive); bit 11 composite sync on hsync's pin; bit 15 no signal, which is so after the board's reset until a write without it or a VI_CTRL write that isn't 0 |
| 0x138 | AUD_CNT | RO | with CAPS bit 4: the 48 kHz sound frames sent since the board's reset (32 bits, wraps), w/ AUDIO_DATA's queue empty too |
| 0x13C | AUD_VS | RO | AUD_CNT at the last vertical sync's start (BOARD.md 9.9) |

---------------------------------------------------------------------------------------------------------------

## 3. Memory

### 3.1 Address spaces

The FPGA sees three spaces:

| Space | Where | What lives there | Port |
|---|---|---|---|
| DDR3 | HPS DDR3, phys addresses | command ring, arenas (prims, states, tile lists), fence word, guest RAM, TMEM image (default) | f2sdram `ram1` (64-bit) [BOARD.md 6.2]; guest RAM optionally through ACP (10.1) |
| SDRAM | the 32 MB SDRAM module, byte addresses 0 to 0x1FFFFFF | EFB colour and z tiles; free space for the "texture data in SDRAM" variants | the core's own SDRAM controller (16-bit) |
| BRAM | on chip | tile buffers, setup store, state store, texture cache, palette RAM, queues | - |

The FPGA never computes a DDR3 address except from a pointer the ARM gave it (command payloads, registers)
plus an offset, and from guest physical addresses through the guest translation (3.3).

### 3.2 Memory map (default; all bases are programmable)

DDR3: the MiSTer wiki recommends 0x30000000-0x3FFFFFFF for core use (BOARD.md 6.4). That 256 MB range and
the kernel reserving it are [U]. Default layout inside it [D]:

| Offset from 0x30000000 | Size | Use | Written by |
|---|---|---|---|
| 0x0000000 | 256 KB | command ring | ARM |
| 0x0040000 | 4 KB | fence word (FENCE_ADDR) and spare status words | FPGA |
| 0x0100000 | 1 MB | TMEM image (when TMEM_BASE selects DDR3) | FPGA (TMEM loads) |
| 0x0200000 | 2 x 1 MB | state arenas (double-buffered per segment) | ARM |
| 0x0400000 | 2 x 4 MB | tile tables + tile-list chunk pools (table at +0, chunks from +8 KB) | ARM |
| 0x0C00000 | 2 x 16 MB | prim arenas | ARM |
| 0x2C00000 | 4 MB | EFB tiles in DDR3 (z at +2 MB, the copy's staging at +0x380000) | FPGA |
| 0x3000000 | 16 MB | the audio DSP's ARAM (DSP.md 9), free without one (`clipper-dumpload --selftest`: 64 KB of scratch) | FPGA, ARM |
| 0x4000000 | 32 MB + 32 KB | gmem allocation: guest RAM (24 MB) and the emulator context above it (`gc/mem/gmem.h`) | ARM (CPU emulation), FPGA (EFB copies) |

With this layout GUEST_TOP = 0x35800000 (guest RAM occupies 0x34000000-0x357FFFFF, reversed, see 3.3) and
the context starts at GUEST_TOP.

Arena double-buffering: the ARM fills arena set A for segment N while the FPGA runs segment N-1 from set B.
The ARM may reuse set B once FENCE_DONE (or RING_RPTR, see 11.1) shows segment N-1 retired. 16 MB of prims
holds about 82,000 prims of 204 bytes (one colour, one texture coordinate) [D].

SDRAM (32 MB):

| Address | Size | Use |
|---|---|---|
| EFB_BASE + 0x000000 | 340 x 4 KB = 0x154000 | EFB colour tiles |
| EFB_BASE + 0x200000 | 340 x 4 KB | EFB z tiles |
| EFB_BASE + 0x400000 .. 0x1FFFFFF | 28 MB | free (TMEM image or texture copies in the SDRAM variants) |

Tile t = ty * 20 + tx holds pixels x = 32 tx .. 32 tx + 31, y = 32 ty .. 32 ty + 31. The word of pixel
(x, y) is at tile base + t * 4096 + (y & 31) * 128 + (x & 31) * 4, bits 0-23 the EFB word (sw/sw.h encoding),
bits 24-31 written as 0 and ignored on read. Rows y >= 528 of the bottom tiles are never read or written.
Whether the controller maps SDRAM banks so that a 4 KB tile spans all four banks is [M]; the tile layout
does not depend on it.

### 3.3 Guest RAM byte order (important)

On a little-endian host nullGC stores guest RAM byte-reversed below `mem_base` (`gc/mem/gmem.h`): guest byte
pa is at host address mem_base + 3 - pa, and mem_base = ram_top - 4. So with GUEST_FWD = 0:

    phys(pa) = GUEST_TOP - 1 - pa,   0 <= pa < GUEST_SIZE

A 32-byte aligned guest line L = pa & ~31 occupies phys [GUEST_TOP - 32 - L, GUEST_TOP - 1 - L], and guest
byte L + k is at offset 31 - k inside it. On the 64-bit f2sdram port (byte lane i = phys address 8n + i) the
FPGA reads the four beats and reverses all 32 bytes to get the line in guest order; writes do the reverse.
Every guest RAM access by the FPGA is a whole aligned 32-byte line, or a byte-masked part of one (copies).

With GUEST_FWD = 1 (big-endian hosts, simulation): phys(pa) = GUEST_TOP + pa, no reversal. The C model and
the golden vectors may use either; the RTL must support GUEST_FWD = 0.

Guest physical addresses are first masked with GX_PA_MASK (0x03FFFFFF, `gx_cp.h`). A range [pa, pa + n) is
"in RAM" when pa <= GUEST_SIZE and n <= GUEST_SIZE - pa (`gx_ram_ok`). What happens to out-of-RAM ranges is
defined per user (TMEM loads 7.4, textures 10.2, copies 7.3) and must match the sw renderer.

"Guest order" means the order of bytes in guest memory (big-endian values). The TMEM image is stored in guest
order (byte i of TMEM at TMEM image offset i), the same as the webgpu backend's tc buffer.

---------------------------------------------------------------------------------------------------------------

## 4. The command ring

### 4.1 Ring protocol

- The ring is RING_SIZE bytes at RING_BASE in DDR3. The ARM writes commands at RING_WPTR, then a DSB, then
  writes the new RING_WPTR register (doorbell). The FPGA reads commands from RING_RPTR up to RING_WPTR.
- A command never wraps: if it does not fit before the end of the ring, the ARM writes a JUMP to offset 0 (or
  NOPs to the end) and puts the command at offset 0.
- RING_RPTR advances past a command when the FPGA has read the command (its words, not the memory it points
  to). Ring space before RING_RPTR may be reused. Arena memory may only be reused after the command that uses
  it has retired (FENCE_DONE).
- Commands execute strictly in ring order, and in the MVP each command starts only after the previous one has
  retired. "Retired" means every effect is visible in its memory: tiles written to SDRAM, guest RAM writes
  acknowledged by the port, TMEM image written. Overlap of consecutive commands is a later optimisation and
  must not be visible (it may only be done where this spec says the result cannot change).
- The ring, arenas and fence word should be mapped non-cacheable (bufferable) on the ARM; if they are mapped
  cacheable the ARM must clean them to DDR3 before the doorbell. [M: cost, BOARD.md 8.3]

### 4.2 Command header

Every command is a header word followed by NW payload words:

| Bits | Field |
|---|---|
| 31-24 | OP |
| 23-16 | FLAGS (per command) |
| 15-0 | NW, payload words that follow |

The FPGA checks NW against the command's fixed size where it has one; a mismatch is error 0x02.

### 4.3 Commands

| OP | Name | NW | Payload | Section |
|---|---|---|---|---|
| 0x00 | NOP | any | ignored | - |
| 0x01 | JUMP | 1 | w0: new ring byte offset (multiple of 4, < RING_SIZE) | 4.1 |
| 0x02 | FENCE | 1 | w0: value. FLAGS bit 0: raise IRQ | 7.6, 11.1 |
| 0x03 | MARK | 1 | w0: any value. No effect; counted, and recorded by the C model / sim traces (frame boundaries, golden vector anchors). FLAGS bit 0: end of frame (statistics only; the golden vectors put one after each XFB copy, w0 = the XFB copy number) | - |
| 0x10 | SEGMENT | 8 | section 5.1 | 5, 6 |
| 0x20 | PRELOAD | 4 | raw BP words, in this order: BP_PRELOAD_ADDR (0x60), BP_PRELOAD_EVEN (0x61), BP_PRELOAD_ODD (0x62), BP_PRELOAD (0x63) | 7.4 |
| 0x21 | TLUT_LOAD | 2 | raw BP words: BP_TLUT_ADDR (0x64), BP_TLUT_LOAD (0x65) | 7.4 |
| 0x22 | TEX_INVAL | 1 | raw BP word BP_TEX_INVAL (0x66) (value unused) | 7.5 |
| 0x30 | COPY | 14 | raw BP words, section 7.3 | 7.3 |
| 0x40 | EFB_RESET | 0 | every tile becomes pending-clear with colour 0, z 0 (full masks); TMEM image zeroed; texture cache and palette RAM invalidated. Used by the backend's reset(). | 11.4 |

"Raw BP word" means (BP address << 24) | 24-bit value, exactly a GX LOAD_BP word after the CP applied BP_MASK
(the value is `gx_snap.bp[addr]` when the op was issued). The FPGA checks every address byte and stops with
error 0x03 on a mismatch. The value is used as the sw renderer uses that register.

Unknown OP: error 0x01.

---------------------------------------------------------------------------------------------------------------

## 5. Segments

### 5.1 SEGMENT payload

| Word | Field |
|---|---|
| w0 | PRIM_BASE: phys of the prim arena used by this segment, 32-byte aligned |
| w1 | PRIM_SIZE: bytes of the arena in use (bounds check) |
| w2 | STATE_BASE: phys of the state arena, 32-byte aligned |
| w3 | STATE_SIZE: bytes in use (bounds check) |
| w4 | TILE_TAB: phys of the tile table, 32-byte aligned |
| w5 | bits 0-8 NTILES (1-340); bits 16-31 segment id (debug, echoed in traces) |
| w6 | ZDEAD rect top-left: x bits 0-9, y bits 10-19; bit 31 ZDEAD_VALID |
| w7 | ZDEAD rect bottom-right (inclusive): x bits 0-9, y bits 10-19 |

ZDEAD: see 9.4. When ZDEAD_VALID is 0, w6/w7 are ignored.

The command header's flags (bits 16-23, 4.2): bit 0 `GV_SEG_COMPACT`, the prim arena has compact prims and vertices (5.4.1), not
records; the others 0. It is set for records of 8 triangles (5.4.2) too: no core takes another flag. A core takes only the kind its VERSION says and raises 0x04 for the other, so a stream never runs as what it is
not.

A SEGMENT runs the tiles of the table in table order. For each tile: load it (or synthesise it from a pending
clear, 9.2), run its list (section 6), store what changed (9.3). The SEGMENT retires when the last tile has
been stored.

### 5.2 Tile table

NTILES entries of 16 bytes:

| Word | Field |
|---|---|
| w0 | bits 0-8: tile index t (0-339); bits 9-31 reserved |
| w1 | phys of the tile's first list chunk, 64-byte aligned |
| w2 | number of prim references in the tile's list (>= 1) |
| w3 | reserved |

The table may be anywhere in DDR3 (32-byte aligned); with the default layout it is at the start of the
segment's tile-list pool and the chunks follow from +8 KB (340 x 16 bytes fit in 8 KB).

Only tiles with at least one prim reference are listed, each at most once per segment. The order is the ARM's
choice; the default is increasing t (row-major, what `sw_raster.cpp` does). The order does not change the
result.

### 5.3 Tile list chunks

A tile list is a chain of 64-byte chunks (one 8-beat burst on the 64-bit port):

| Word | Field |
|---|---|
| w0-w14 | prim references, in prim order |
| w15 | phys of the next chunk (64-byte aligned), 0 = none |

The count in the tile table says how many references are valid; the last chunk may be partly filled. A prim
reference is: bits 0-27 the prim's word offset from PRIM_BASE; bits 28-31 reserved (0). VERSION 3's are 5.4.2's.

The ARM appends to chunk chains while it bins (incrementally, per draw), so the lists are ready when the
segment closes. A prim is referenced by every tile its scissored bounding box touches
(`gx_bin` rule: tiles x0/32 .. x1/32 by y0/32 .. y1/32). The order of references within a tile is prim order.

### 5.4 Primitive record

A packed `gx_prim` (setup/setup.h): only the colours and texture coordinates the prim has are stored. Word
offsets are from the record start; the record starts on a word boundary.

| Word | Field (gx_prim name) |
|---|---|
| 0 | bits 0-15 x0, bits 16-31 y0 (bbox, efb pixels, scissored, inclusive; reference pixel) |
| 1 | bits 0-15 x1, bits 16-31 y1 |
| 2-4 | e[0], e[1], e[2] (s32, edge values at the reference pixel centre) |
| 5-7 | dx[0..2] (s32, edge step per pixel in x) |
| 8-10 | dy[0..2] (s32) |
| 11 | bits 0-23 flags (GX_PF_NTEX bits 0-3, ncol bits 4-5, GX_PF_TC0 bits 8-15, GX_PF_TCA bits 16-23); bits 24-26 bias (bit k: edge k needs e_k >= 1); bits 27-31 reserved |
| 12 | tk[0]: the shift K' of the s planes, 4 bits per coordinate: their fraction bits K, or 8 when K is 7 (65536 texels or more, the pixels get half the coordinate) |
| 13 | st: offset of the prim's state header from STATE_BASE, in 32-byte units |
| 14 | tk[1]: the same for t |
| 15-20 | z plane: k, Sx, Sy (s64 each, low word first) |
| 21 + 12c + 3j | c[c][j] for colour channel c < ncol, component j (r g b a): k, Sx, Sy (s32 each) |
| 21 + 12 ncol + 18t + 6i | t[t][i] for texcoord t < ntex, i (s t q): k, Sx, Sy (s64 each, low word first). The q plane is 0 with GX_PF_TCA, where the divide would not change the result (the three 1/w q are equal and 0xFFFFF8 .. 0xFFFFFF in the q plane's units) |

A plane is in 2^-15 units: k is its value at the bbox's first quad (x0 & ~1, y0 & ~1), Sx and Sy the slopes per
1/12 pixel. The step to the next quad is 24 Sx or 24 Sy; the pixels of a quad add small offsets (`gx_pl_ofs`,
`gx_pl_ofs_t`; for texture coordinates from all the bits of the slopes). setup/setup.h has the formulas, 6.8 the widths and multipliers an implementation needs. The z plane
only matters modulo 2^48, so its upper 16 bits can be ignored.

Record size: 21 + 12 ncol + 18 ntex words, at most 189 (756 bytes). A typical prim with one colour and one
texture coordinate is 51 words (204 bytes) [D]. Texture coordinates t >= ntex and colour channels c >= ncol
read as 0 in the TSP, which is what the sw renderer gives them (`tri_tile` zeroes the quad, `quad_attr` fills
only what the prim has).

The layout is that of the first plane records. What a TSP has to do with them changed when the divide was measured: texture
coordinate offsets use the whole slopes, the reciprocal is the table of 6.8, q and s are taken as ones' complements, and the result
wraps to 25 bits and does not saturate. Golden files with these rules are GV_VERSION 4.

All values are exactly the fields `gx_prim_setup()` produced. The ARM packs; it does not change any value.

**A state with texture requests needs a coordinate** (records, VERSION 1; compact prims: 5.4.1). The core starts a quad's requests
with the quad's last coordinate. A prim with ntex 0 whose state has a TEV stage with a texture (or an indirect stage) would stop the
core for good: no request is made and the TEV waits for the texels. The ARM gives such a record one coordinate with GX_PF_TC0 (18
words of 0), which reads as 0 like the missing one.

#### 5.4.1 Compact primitive (VERSION 2)

The core sets the triangle up itself (`fpga/rtl/su`, SETUP.md), with the bits of `gx_prim_setup()`. The prim arena has 16-byte prims
and the vertices they share (`setup/compact.h`; the encoder is `clipper/crl_enc.cpp`).

A prim, 4 words on a 16-byte boundary. A list reference (5.3) is still a word offset, here a multiple of 4:

| Bits | Field |
|---|---|
| 0-9, 10-19 | x0, y0: bbox, efb pixels, scissored, inclusive |
| 20-29, 30-39 | x1, y1 |
| 40-54 | st: offset of the prim's state header from STATE_BASE, in 32-byte units |
| 55-63 | reserved |
| 64-84, 85-105, 106-126 | v0, v1, v2: the vertices, in 8-byte units from PRIM_BASE |
| 127 | reserved |

A vertex, pairs of words on an 8-byte boundary. Its size follows from the draw words of the prim's state header (5.5):

| Pair | Low word | High word |
|---|---|---|
| 0 | x bits 0-15, y bits 16-31: su (1/12 px), s16 | bits 1-24 floor(z), clamped; the others 0 |
| 1 | colour 0: r g b a, 8 bits each, r lowest | iw = rcp(w), f32 |
| with 2 colours | colour 1 | 0 |
| one for each texture coordinate | s | t: bits 0-26 signed, bits 28-30 its exponent (SETUP.md 2.2) |
| with QO, (ntex + 1) / 2 | rcp(w) q of an even coordinate, f32 | of the next one, or 0 |

- The ARM culls: a triangle with no area, an empty bbox or dropped by the scissor limit (6.8) is not sent. The core does not check
  the area; its planes are then anything.
- ntex 0 with a state that makes texture requests (a TEV stage below the stage count with its texture enabled, or an indirect stage count
  other than 0): the core gives the prim one coordinate, 0 everywhere (`GX_PF_TC0`), as a missing one reads. The vertices stay as they are and the
  ARM has nothing to do. (tex_addr starts a quad's requests with its last coordinate: without any the TEV would wait forever.)
- A vertex may be used by any prim of the segment whose state header gives it the same size. Nothing lasts past the segment: the core
  forgets its vertices at every SEGMENT.
- Checks, error 0x04 with the reference in ERR_DATA (a header past STATE_SIZE: its offset, or the reference when what is there fails one of these): the prim not on 4 words or past PRIM_SIZE, the tile outside its bbox, ncol 3 or
  ntex > 8 in its header, a vertex that ends past PRIM_SIZE.
- Prims and vertices may come in any order in the arena. The scalar encoder writes a draw's vertices as they come, then its prims (at most 64
  at a time); the xf's fast path (SETUP.md 9.1) a run of prims, then the vertices they are the first to use. Both write the arena in order. When
  the segment fills up in the middle of a draw, the prims that wait are written, the segment closes with `GV_SI_SPLIT`, and the
  next one starts with no vertices: what the rest of the draw uses is written again.

#### 5.4.2 Records of up to 8 triangles (VERSION 3)

`crl_cp_rec` with STRIPS = 2. The vertices are 5.4.1's. The prim arena has three kinds of records, in any order, each on 16 bytes, and
every reference of the segment is of the new kind. Constants: `sw/sw_gold_fmt.h` (`GV_REF_*`, `GV_REC_*`); words, vertices, scissor and
box: `setup/compact.h` (`suc_strip_pack`, `suc_list_pack`, `suc_rec_tri`, `suc_sc_put`, `suc_rec_box`).

**Reference** (in the chunks of 5.3):

| Bits | Field |
|---|---|
| 0-7 | bit k: triangle k of the record is in this tile and drawn. Not 0. They are drawn from bit 0 up |
| 8-27 | the record's place: 16-byte units from PRIM_BASE |
| 28 | the record is a list record (it is 32 bytes, both are read at once) |
| 29-31 | ignored, 0 |

The order of 5.3 is the triangles'. A record may have more than one reference in a tile, a triangle only one: each draws it. The ARM culls:
what isn't drawn has its bit in no tile, and what is at its places doesn't matter. The tile table counts references, PERF 3 triangles.

**Record**, by bits 62 and 63 (word 1, bits 30 and 31):

| Bits | Prim (0 0), 16 bytes | Strip (63 set), 16 bytes | List (62 set), 32 bytes |
|---|---|---|---|
| 0-39 | the box, 5.4.1 | 0-7 the flip bits; 8-39 ignored, 0 | 0-20 v0, 8-byte units from PRIM_BASE; 21-39 ignored, 0 |
| 40-54 | st | st | st |
| 55-61 | ignored, 0 | ignored, 0 | ignored, 0 |
| 64-84 | v0 | v0: place 0; place 1 is right behind it | 64-255: 24 bytes, 3 a triangle, triangle 0 first |
| 85-105 | v1 | v2: place 2; places 3-9 are behind it | |
| 106-126 | v2 | ignored, 0 | |

- "Behind" is by the vertex's size, from the draw words of the record's state header (5.4.1). All 8 triangles have that one state.
- Strip: triangle k has the vertices at places k, k + 1, k + 2; with flip bit k set k + 1, k, k + 2. So the odd ones of a strip have it
  set, and one record can have pieces of several strips, whose turns start anew. v0 and v2 are apart because a strip's window goes on
  with two vertices of the one before. A fan needs lists (or prims).
- List: a byte n is the vertex at v0 + n sizes: 256 vertices can be reached.
- Prim: today's record as it is, with its own box; its reference has bit 0 and no other. Clipped triangles, lines and points, and draws
  with multisampling (their box is a pixel wider, the core can't make it).

**Box.** A strip or list record has none, the core makes each triangle's: from the smallest and largest x (and y) of its vertices,

    x0 = max(floor((min + 5) / 12) - ofs, scissor x0),   x1 = min(floor((max - 6) / 12) - ofs, scissor x1)

with ofs the header's scissor offset (even, its bit 0 isn't used). It is `suc_box` without multisampling. A bit must be set only in tiles
this box touches.

**Scissor.** In bits the state header has free, inclusive efb pixels, 10 bits each, the offset already taken off (`gx_rs`'s `sc_x0` ..
`sc_y1`). Part of the header: another scissor is another header (its groups stay). Every header of such a segment has it.

| Side | Bits |
|---|---|
| x0 | word 6 bits 9-18 |
| y0 | word 6 bits 19-28 |
| x1 | bits 0-4: word 7 bits 11-15; bits 5-9: word 7 bits 27-31 |
| y1 | bits 0-2: word 6 bits 29-31; bits 3-4: word 6 bits 6-7; bits 5-9: word 5 bits 27-31 |

**Errors.** 0x04, ERR_DATA the reference (bits 0-28): no triangle; the record's end past PRIM_SIZE; bit 28 not as the record's bit 62; bits
62 and 63 both set; a prim with another bit than 0 or with the tile outside its box; ncol 3 or ntex > 8 in the header; a vertex that ends
past PRIM_SIZE or starts past 16 MB. 0x09, ERR_DATA st << 10 | ty << 5 | tx: the box is empty or not in the tile. It is found later than the
others (in the setup unit), so references behind it may have been read; that triangle isn't drawn.

**Limits.** A record's place reaches 16 MB (20 bits), as a vertex's does (21 bits of 8 bytes): `GV_PRIM_SIZE`. st 15 bits: 1 MB of states.
So neither can be out of reach: a set's prim arena is 16 MB, and the encoder closes the segment (`GV_SI_SPLIT` inside a draw) before a
draw, or a group of one, would end past it, past the 1 MB of states or past the 4 MB of lists. The end of an arena is a new segment, not an
error; a record that reaches PRIM_SIZE is error 0x04.

**A stream for another core.** The SEGMENT's flags can't tell these references from 5.4.1's: the first bitstreams stop with 0x04 at any
header word but 0x10010008, which is what the released core takes too. What stops the wrong pair:

- These references on the released core (VERSION 2). A prim's reference has bit 0: not a multiple of 4, 0x04. Every header has scissor y1
  bits 5-9 in word 5, a TEX pointer past STATE_SIZE there: 0x03. So that this holds for every segment, **a draw whose scissor ends above
  line 32 (y1 < 32) is sent as prims**. Then either all headers stop it or a prim's reference does. (A record's reference with bits 0 and 1 clear
  is a word offset there, 64 times as far as the record: past PRIM_SIZE, 0x04, or a prim made of other data, whose header stops it.)
- 5.4.1's references on this core. They are multiples of 4, so not what a prim's reference is: 0x04. Data that looks like a strip record
  (a negative W) gets a scissor of 0: 0x09, but for a triangle at pixel 0, 0.
- Neither is a check of the driver's. It goes by VERSION, and for the bitstreams that say 2, by a **probe** at its start, before
  EFB_RESET: a SEGMENT of one tile, one reference to a list record (bit 28, bit 0) whose triangle is in another tile, a good header and groups.
  STATUS error 0x09 with the ERR_DATA above: a core with strips and lists. 0x04: the released one, or one with strips alone. Anything else,
  no error too: not started. Then SOFT_RESET. Nothing is drawn either way. (Tried in the simulator on both; and the
  golden vectors' 13 segments, each on the wrong core: 0x04 every time. A stopped core doesn't answer APER_DATA: look at STATUS first.)
- **What the driver does with it** (`clipper_kind`, for nullGC and clipper-dumpload; it writes set 0's arenas and the ring, between two
  SOFT_RESETs). Every core that says 2 is probed. `--clipper-strips auto`, the default: 0x04 gets 5.4.1's prims, 0x09 this
  section's records. `--clipper-strips on`: 0x04 is not started. VERSION 3 needs no probe and
  no option. The kind never changes after that. The bitstreams made from this RTL on say 3; the first trials (`f1-st2-*`) say 2.

**What the encoder writes** (`gx/xf/xc_rec.h`). Records come from the vertex kernels' windows (one pass, `xc_one.h`): strips, also several
draws of them in a row, as strip records, a window's 8 places in a row each; triangles, quads and fans as list records. A window's
vertices come first, all of them, then its records. Alone, as a prim, stays what the core can't or isn't to have in a record (multisampling, a scissor
above line 32), what no kernel makes (lines and points; a type without a kernel; the window after one that drew less than half; a window of
less than 8 vertices, the first ones after a new state (`X1_NEW`, `X1_OLD`); clipped triangles) and:

- all of a window with a triangle for the clipper, or while the lists are near their end;
- one triangle that isn't in a strip (a list record is as long as two prims);
- a fan's window whose first vertex is more than 255 vertices away. A fan's later windows start a whole number of vertices behind its first
  one (up to a vertex less 2 words of 0), so its list records reach it;
- a strip's window whose two kept vertices aren't behind each other (the window before wasn't a kernel's).

SEGINFO's prims, and those of END, are the triangles drawn, the same number as with 5.4.1.

In a file or tape `GV_SI_RECS` in SEGINFO says that the segment behind it is of this kind; a core never sees it.

**Who fills what.** E: the encoder in the vertex path; M: model, tapes, driver, RTL version.

| What | Who |
|---|---|
| `gx/xf/xc_*.h`: records, group boxes, references, which draws are prims (above) | E, done |
| `clipper/crl_enc.cpp`: `CRL_RECS` of `crl_enc_init` and `gx_csink`'s `recs`; the others keep today's bytes; the scissor in the header (`suc_sc_put`), `GV_REF_PRIM` for the scalar path's prims, `GV_SI_RECS` at the close | E, done |
| `tests/gx_recs.h` (both kinds of streams as triangles in tiles), `gx_xc_test.cpp` (`gx_xrec`), `gx_recs_test.cpp`: the triangles of the new stream against today's | E, done |
| `fpga/common/gold_read` (`gold_tri`: a triangle of a record, its box, the error), `gold_cmp`, `gold_replay`, `fpga/model`: read by `GV_SI_RECS`, checks and errors as above | M, done |
| `clipper-dumpload/clipper_drv.cpp`: `clipper_probe`, `clipper_kind`; `clipper/be_clipper.cpp`, `clipper-dumpload`: `crl_enc_init`'s kind by the core found, `--clipper-strips auto\|on`, loud otherwise; `--gx-prims records\|compact\|strips` for tapes and golden files | M, done |
| `crl_cp_reg`: VERSION 3 with STRIPS = 2, else 2 | M, done |
| `sw_gold_fmt.h`, `compact.h`, this section | both: a change is told to the other |

### 5.5 State records

A prim's state is a 32-byte **state header** that points to four **state groups**. All are in the state arena
and are immutable once a SEGMENT that uses them has been submitted. Group pointers are in 32-byte units from
STATE_BASE.

State header (8 words):

| Word | Field |
|---|---|
| 0 | ISP word (table below) |
| 1 | bits 0-23 WMASK: EFB colour word bits a pixel write may change (sw_pe_t.wmask); bits 24-31 reserved |
| 2 | PE group pointer |
| 3 | TEVC group pointer |
| 4 | TEVK group pointer |
| 5 | TEX group pointer. VERSION 3: bits 0-26, 27-31 are the scissor's (5.4.2) |
| 6 | compact prims (5.4.1): bits 0-3 ntex, bits 4-5 ncol, bit 8 QO (a q other than 1: each texture coordinate has its own rcp(w) q); the others 0 (VERSION 3: the scissor, 5.4.2). Records: 0 |
| 7 | compact prims: the scissor offset in efb pixels (2 x BP_SCISSOR_OFS), x bits 0-10, y bits 16-26; the others 0 (VERSION 3: the scissor, 5.4.2). Records: 0 |

ISP word (all derived by the ARM from the BP state, exactly as defined here):

| Bit(s) | Name | Definition |
|---|---|---|
| 0 | ZEN | BP_ZMODE bit 0 |
| 1-3 | ZFUNC | BP_ZMODE bits 1-3 |
| 4 | ZUPD | BP_ZMODE bit 4 |
| 5 | ISPZ | ZEN and (EARLY or (ATRIV and ZOP == 0)) |
| 6 | Z16 | FMT == 2 (RGB565_Z16): z compared and stored as z & 0xFFFF00 |
| 7-8 | LINES | BP_FIELD_MASK bits 0-1 (bit 0 even rows written, bit 1 odd rows; measured) |
| 9-11 | FMT | BP_PE_CTRL bits 0-2 |
| 12 | BATCH | not READS_DST and ATRIV and not PEZ and not NOSHADE |
| 13 | NOSHADE | WMASK == 0 and not PEZ |
| 14 | PEZ | ZEN and not ISPZ (z test and update happen in the PE, after the TEV) |
| 15 | READS_DST | the PE output depends on the old EFB colour (below) |
| 16 | ATRIV | the alpha test passes for every alpha 0-255 (below) |
| 17 | EARLY | BP_PE_CTRL bit 6: the fog's quad coverage is taken after the ISP's z test (6.6) |
| 18-31 | reserved | 0 |

where EARLY = BP_PE_CTRL bit 6, ZOP = BP_ZTEX1 bits 2-3, and, with the BP_BLEND fields of `sw_pe_setup()`
(blend bit 0, logic bit 1, df bits 5-7, sf bits 8-10, lop bits 12-15; bit 11, subtract in the docs, does nothing on a Wii):

    READS_DST = blend ? (df != 0 or sf in {2, 3, 6, 7})
                      : (logic and lop not in {0, 3, 12, 15})

    ATRIV = for every a in 0..255: alogic(atest(c0, a, r0), atest(c1, a, r1)) is true
            (BP_ALPHA_TEST: r0 bits 0-7, r1 bits 8-15, c0 bits 16-18, c1 bits 19-21, logic bits 22-23;
             atest and the logic exactly as tev.cpp)

The FPGA uses these bits as given. The C model and the sim check them against the groups (a mismatch is a
bug on the ARM side, not a mode the FPGA must handle).

State groups: each word is a raw BP word ((address << 24) | value), in a fixed order; pad words are
0xFF000000. The FPGA checks the address bytes (error 0x03). The values are used exactly as the sw modules'
setup functions use the same registers.

PE group (24 words = 3 units): `sw_pe_setup()`, `gx_fog_setup()`.

| Word | BP |
|---|---|
| 0 | 0x43 BP_PE_CTRL |
| 1 | 0x40 BP_ZMODE |
| 2 | 0x41 BP_BLEND |
| 3 | 0x42 BP_CONST_ALPHA |
| 4 | 0x44 BP_FIELD_MASK |
| 5 | 0x59 BP_SCISSOR_OFS (ofs_x = (v & 0x3FF) * 2, the fog range x offset) |
| 6 | 0xE8 BP_FOG_RANGE |
| 7-11 | 0xE9-0xED BP_FOG_RANGE_K |
| 12-15 | 0xEE-0xF1 BP_FOG0-3 |
| 16 | 0xF2 BP_FOG_COLOR |
| 17-23 | pad |

TEVC group (80 words = 10 units): `tev_setup()` except the colour/konst registers.

| Word | BP |
|---|---|
| 0 | 0x00 BP_GENMODE |
| 1-9 | 0x06-0x0E BP_IND_MTX |
| 10-25 | 0x10-0x1F BP_IND_CMD |
| 26-27 | 0x25-0x26 BP_IND_SCALE0/1 |
| 28 | 0x27 BP_IND_REF |
| 29-36 | 0x28-0x2F BP_TEV_ORDER |
| 37-68 | 0xC0-0xDF BP_TEV_COLOR / BP_TEV_ALPHA (stage s colour at 37 + 2s, alpha at 38 + 2s) |
| 69-76 | 0xF6-0xFD BP_TEV_KSEL |
| 77-79 | pad |

TEVK group (24 words = 3 units): TEV colour and konst registers, alpha test, z texture.

| Word | BP |
|---|---|
| 0-7 | 0xE0-0xE7: `gx_snap.tevreg[0][0..7]` (colour registers, bit 23 of the value clear) |
| 8-15 | 0xE0-0xE7: `gx_snap.tevreg[1][0..7]` (konst registers, bit 23 set by the encoder, also for one the game never wrote: the core tells the two sets apart by it) |
| 16 | 0xF3 BP_ALPHA_TEST |
| 17 | 0xF4 BP_ZTEX0 |
| 18 | 0xF5 BP_ZTEX1 |
| 19-23 | pad |

TEX group (64 words = 8 units): `map_setup()` for maps 0-7. Map m uses words 8m .. 8m + 7:

| Word | BP |
|---|---|
| 8m + 0 | BP_TX(0x80, m) BP_TX_MODE0 |
| 8m + 1 | BP_TX(0x84, m) BP_TX_MODE1 |
| 8m + 2 | BP_TX(0x88, m) BP_TX_IMAGE0 |
| 8m + 3 | BP_TX(0x8C, m) BP_TX_IMAGE1 |
| 8m + 4 | BP_TX(0x90, m) BP_TX_IMAGE2 |
| 8m + 5 | BP_TX(0x94, m) BP_TX_IMAGE3 |
| 8m + 6 | BP_TX(0x98, m) BP_TX_TLUT |
| 8m + 7 | pad |

(BP_TX(r, m) = r + (m & 3) + (m >> 2) * 0x20, `gx_regs.h`.)

Not sent, because the ARM already applied them in setup: scissor TL/BR, BP_TC_SCALE, BP_GENMODE texgen and
colour counts (they are in the prim flags). Not modelled by the sw renderer and therefore not sent: BP_LINE_PT
texture offsets, BP_BBOX, BP_PERF, BP_FIELD_MODE, the multisample pattern.

The ARM emits a new group only when one of its words changed since the last group of that kind it emitted, and
a new header only when the header changed. Groups are 32-byte aligned so a group fetch is whole bursts.

---------------------------------------------------------------------------------------------------------------

## 6. Inside a segment: ISP, batches, spans, TSP, PE

This section defines the behaviour the result depends on, plus the interfaces between units. Pipelining,
widths and rates are the RTL's choice as long as the results are the same.

### 6.1 Tile pipeline

    tile table -> list fetch -> prim fetch (header, words 0-20) -> ISP -> span queue -> TSP -> PE -> tile buffer
                                     state fetch (header, groups)      (attributes fetched on demand)

- Two tile buffers (colour 32x32x24, z 32x32x24 each) ping-pong: tile k is rendered in one while tile k - 1
  is stored and tile k + 1 loaded in the other [D: 12 M10K, BOARD.md 7].
- The ISP finishes tile k and may start tile k + 1 (other buffer) while the TSP and PE still work on tile k.
- The state store holds STATE_SLOTS decoded states (default 4). A prim in flight holds a reference to its state
  slot; a slot is reused only when no prim in flight uses it. On a new header pointer the ISP takes a free slot
  (it waits if none), fetches the header and only the groups whose pointers differ from those of the most
  recent slot (unchanged groups are copied).
- The setup store holds prim records for prims in flight (SETUP_SLOTS, default 64). The ISP fetches words
  0-20; words 21 and up (colours, texture coordinates) are fetched only for prims that produce at least one span
  (a prim fully hidden or outside the tile never costs its attribute bytes).

### 6.2 ISP: per prim

For prim p of tile T (tile origin X0 = 32 tx, Y0 = 32 ty) with state S:

1. Covered pixels: (x, y) with max(p.x0, X0) <= x <= min(p.x1, X0 + 31), same for y, and every
   e_k >= bias_k (`gx_px_in()`), where e_k comes from `gx_px_edges(p, x, y)` (32-bit wrap arithmetic).
2. Field mask: no writes (colour or z) on even rows (y & 1 == 0) unless LINES bit 0, odd rows unless LINES bit 1. The masked rows still count for the fog (6.6): their pixels are z tested with EARLY, never updated.
3. Depth, if S.ISPZ: z = `gx_px_z(p, x, y)`; zz = Z16 ? z & 0xFFFF00 : z; pass = ztest(ZFUNC, zz, zbuf[x, y])
   (`zquad()`); if pass and ZUPD: zbuf[x, y] = zz. Pixels that fail are dropped. If not S.ISPZ, no z access
   here (ZEN = 0: nothing to test; PEZ: the PE tests later).
4. Then by class:
   - S.NOSHADE: nothing more (the prim's only effect was step 3). It does not close or join a batch.
   - S.BATCH: the pixel joins the open batch: tag[x, y] = setup slot of p, valid[x, y] = 1 (replacing an
     earlier winner of the same batch).
   - otherwise (ordered): close the open batch (6.3), then emit the remaining pixels of p as spans, in quad-row
     order.

Before step 3 for any prim with ISPZ, all spans of earlier PEZ prims of this tile must have retired from the
PE (the late-z drain, 6.4).

### 6.3 Batches and flush rules

The open batch of a tile closes, and its winners are emitted, when:

1. the next prim is not BATCH and not NOSHADE (an ordered prim), or
2. the next BATCH prim has a different batch key (FMT, WMASK), or
3. the batch reached BATCH_MAX prims (default 32; must be < SETUP_SLOTS so the next batch can start), or
4. the tile's list ended, or
5. optional, performance only: the TSP is starving (span queue below its low-water mark) and the batch has at
   least one winner.

Closing a batch emits, for every pixel with valid = 1, a span bit for prim tag[x, y]. The tag buffer is
double-buffered so the ISP continues with the next batch while the cutter reads the closed one (or uses
polly2 r8's per-row barrier instead, 14).

Why this is exact (and why any split of a run of BATCH prims into batches gives the same EFB):

- A BATCH prim's PE output does not depend on the old colour (not READS_DST), its alpha test cannot kill
  (ATRIV), and its z is decided in the ISP (not PEZ, so ISPZ or no z at all). So at each pixel, the final
  colour after a run of such prims is the output of the last prim that passed the ISP there, merged under
  WMASK. With one WMASK per batch, (old & ~m) | (a & m) followed by b gives (old & ~m) | (b & m): only the
  last writer matters.
- Z is updated in prim order inside the ISP, exactly as the sequential renderer does, whatever the z function
  and whether ZUPD is set. So the batch does not need "z update on", "less-equal" or "z before texture"; with
  ATRIV and ZOP == 0, late z gives the same result as early z (the TEV does not change z or the mask).
- The shaded value of a pixel does not depend on which other pixels of its quad are shaded: the texture LOD
  uses all four pixels' coordinates whether covered or not (`quad_attr`, `tex_sample`), so shading only the
  winners gives the same per-pixel values. The fog is the exception: it has one z a quad, chosen by the prim's
  covered pixels. So the ISP keeps the 4 coverage bits of the prim's quad with the tag (6.6), and later prims of
  the batch do not change them.
- Within a batch each pixel has one winner, so the order in which the batch's spans are shaded is free (the
  cutter may group them by prim to reuse setup).
- NOSHADE prims only change z, in order, in the ISP, so they cannot change which earlier batch prim is the
  winner at a pixel where they pass (the earlier prim already wrote its colour in the sequential model) and
  they may sit inside a batch.

What closes a batch is therefore only what makes a prim read the EFB colour, kill pixels after shading, move
its z test after shading, or change FMT/WMASK. Blending, logic ops that read the destination,
alpha tests that can fail, z texturing with late z, and pixel format changes all close the batch.

### 6.4 Ordered prims and the late-z drain

An ordered prim's spans go to the TSP in emission order; the PE applies them in that order. For a PEZ prim the
PE does the z test and update with the TEV's z (after z texturing) on the pixels that passed the alpha test,
exactly `zquad(q, o.z, m)` in `sw_pe_quad()`, reading and writing the same z buffer the ISP uses.

The ISP and the PE share the z buffer under one rule: **before the ISP does a z access (ISPZ prim, batch or
not), the PE must have retired every span of every earlier PEZ prim of the tile** (counter of outstanding PEZ
spans == 0; the RTL counts the PEZ prims emitted and retired, RTL.md 4.5). Consecutive PEZ prims need no drain (the PE is in order); ISP z accesses before a PEZ prim need
none either (the ISP is ahead in prim order). This is the only ISP/PE feedback; there is no punch-through loop
back into the ISP.

### 6.5 Span item (ISP -> TSP, internal)

| Bits | Field |
|---|---|
| 5-0 | setup slot of the prim (SETUP_SLOTS <= 64) |
| 9-6 | quad row r (pixel rows 2r and 2r + 1 of the tile) |
| 73-10 | pixel mask: bit (i * 32 + x) is pixel (x, 2r + i), i = 0, 1 |
| 74 | PEZ prim |
| 75 | last span of a batch |
| 76 | end of tile (may be on an empty span: mask 0, slot unused) |
| 77 | last span of the prim (ordered prims; lets the setup store unpin early) |
| 141-78 | fog coverage: bits (qx * 4 + i) are the 4 pixels of quad (qx, r), see 6.6. Only used with fog |

Flags ride on items (polly2 r8 2.3); the only item with an empty mask is an end-of-tile marker, for a tile
whose last span did not close it (the tile ends on an ordered, NOSHADE or empty prim, after a flush, or has no
span). The ISP does not hold the last span back to put the flag on it: an ISPZ prim's late-z drain could then wait
for a PEZ span that waits for a later span. The span queue counts pixels, not items, for its credit (polly2 r8 pixel
credits).

### 6.6 TSP and PE: per quad

The TSP walks the quads of a span (quad (qx, r) covers x = 2qx, 2qx + 1, rows 2r, 2r + 1; pixel i of the quad
is (2qx + (i & 1), 2r + (i >> 1)), `GX_QUAD_PX/PY`) that have any mask bit. For each such quad, with the prim's
state slot:

1. attributes of all 4 pixels (covered or not): z = `gx_px_z`, colours = `gx_px_color`,
   texture coordinates = `gx_px_tc` (0 when GX_PF_TC0), exactly `quad_attr()`. The TSP
   recomputes z instead of taking it from the ISP (same function, same bits).
2. `tev_shade()` with mask = the span's 4 bits (with fog and a z texture: the fog coverage's 4 bits, then the result
   is cut to the span's, because the fog takes the smallest value of the covered pixels): indirect stages (texels for all 4 pixels,
   whatever the mask, because the uncovered pixels' coordinates go into the lod), texture samples (`tex_sample()`, section 10),
   16 stages, z texture, alpha test -> colour, z, mask & alpha pass.
3. PE, per pixel in that order, exactly `sw_pe_quad()` after its early-z part, and `pixel()`: PEZ z test and
   update on the surviving pixels; then fog, blend / logic, destination alpha, dither, `sw_efb_enc`, WMASK merge into
   the tile buffer word.

The fog factor is one a quad: `gx_fog_factor` (`setup/fog.h`) with x = EFB x, ofs_x from BP_SCISSOR_OFS of the PE group
and the z of `gx_fog_z`. With all 4 pixels covered that z is the plane at the quad's centre, else the plane at one of the
covered pixels. "Covered" is the prim's own coverage after the scissor and, with EARLY, after the z test; the field mask does
not remove pixels here (measured). Pixels killed by the alpha test or by late z count, and so do pixels that a later prim of the batch hides. Widths
and tables: 6.9.

The PE reads the old colour word of the tile buffer for every write (format decode for blending, and the WMASK
merge). Consecutive writes to the same pixel must see each other (forwarding, polly2 r8 P10).

### 6.7 What the FPGA may reorder

| May reorder | Must not reorder |
|---|---|
| tiles of a segment (any order) | prims within one tile's list, at a pixel |
| spans within one batch | a batch's spans with spans of prims after it (or before it) |
| texture memory reads within a segment, freely, including prefetch for later quads, prims and tiles (10.3) | texture results delivered to the TEV (in request order per quad) |
| the next tile's ISP vs the current tile's TSP/PE (different buffers) | ISP z access vs earlier PEZ spans (6.4) |
| tile loads and stores vs rendering other tiles | anything across a command boundary (MVP) |

### 6.8 Widths and multipliers of the setup and the planes

The rules are those measured on one Wii (docs/hw/GX_PIXEL.md; no GameCube has confirmed them). The widths are **the fewest
bits that give the same output for every legal input**: proven, or checked over all inputs, and checked again with another
program. They are not the Wii's own widths, which are unknown past what the captures need.

Every product of the C model goes through a function that counts it and checks that the operands fit. The model wraps or
saturates at these widths. `gx_model --fuzz` includes triangles that need the last bit, and it fails when a width in the
model is one bit smaller (MODEL.md 3.3). **Nothing has been synthesised, so there are no clock rates or ALM counts.**

A DSP block of the Cyclone V is one 27x27 or two 18x18 (BOARD.md). "Blocks" below is (18x18) / 2 + (27x27). Shifts,
adders and products by constants are not counted.

**In the FPGA (v0.1)**, from `gx_model --mults`:

| Where | How often | 18x18 | 27x27 | Blocks |
|---|---|---|---|---|
| ISP start: 3 edges and z at the prim's first row in the tile | per prim and tile | 6 | 2 | 5 |
| ISP row: 32 lanes of coverage and z | per pixel | 0 | 0 | 0 |
| TSP start: z | per prim and tile with spans | 2 | 2 | 3 |
| + per colour channel (4 planes) | same | 0 | 8 | 8 |
| + per texture coordinate, no divide (2 planes) | same | 4 | 4 | 6 |
| + per texture coordinate with a divide (3 planes) | same | 6 | 6 | 9 |
| z, colours, texture coordinates without a divide | per pixel | 0 | 0 | 0 |
| texture coordinate with a divide | per pixel | 3 | 2 | 3.5 |

- The start products can share a few blocks over several clocks. A prim with one colour and one divided coordinate takes 20
  in the TSP: 4 blocks for 5 clocks.
- One quad a clock with one divided coordinate takes 14 blocks of the chip's 112. Two coordinates share
  the reciprocal only if their q planes are the same, which the record does not tell.

**The divide, per pixel.** p (for s and for t) and q are the plane values >> 14.

1. q < 0: take ~q and complement the results in step 4. The leading one gives e, the 21 bits from there are m. q = 0 counts as 1 (our choice).
2. Reciprocal (`mdl_rcp21`): a 32 x 12 bit table. Bit 13 of an entry is always 1, and the slope is the difference of two entries, so neither is stored.
   An 8x7 product gives the 13 bit guess g, an 18x13 (plus 3 adders) the 13 bit signed residual, a 13x13 the 21 bit R.
3. (p R) >> 19 in one 27x27 each for s and t. When p does not fit 27 bits signed, a second pass through the same multiplier takes it as 26 low
   and 20 high bits. The split is 26 + 20 and not 27 + 19, because then the port is signed in both passes.
4. A shift by K' + e - 30 and the low 25 bits. They wrap and do not saturate.

A covered pixel needs the second pass only in a triangle of less than 0.44 square pixels. In the fuzz, which is full of such slivers, 1 of 54,000
covered and 1 of 109 uncovered divides take it. The homebrew vectors and the saved Wii captures have none. The C model charges one clock for it.

| Value | Bits | With one bit less |
|---|---|---|
| edge values | 26 signed, as floor((e - bias) / 12) | fails at once on large triangles. Undivided it is 29, and 30 for lines |
| 3 i, 3 j in the start products | 11 signed | a tile that starts left of the box |
| z plane | 46, wrapping: a 43 bit adder + 3 bits that never change | a sliver reads 0 and not FFFFFF. Earlier versions of this text said no difference down to 42; random triangles do not show it |
| colour planes | 30, wrapping: 27 + 3 | the same |
| texture coordinate planes, covered pixels | 47, wrapping: 44 + 3 | the same |
| the same, uncovered pixels of a covered quad | 60 | another LOD, so another level or filter. 52 bits, as said here before, are not enough |
| p and q | 33 signed covered, 46 uncovered | another coordinate |

The 60 bit values need no wide planes: the quad's value is right at a covered pixel in 47 bits, and the other pixels are that
one plus the difference of two pixel offsets (60 bits, the low 14 are 0, constant per prim). Every step of a plane is a multiple of 24, which is
why 3 low bits never change.

**Setup, if it moved from the ARM into the FPGA.** v0.1 keeps it on the ARM. `mdl_su.cpp` is a setup unit in port-sized products,
bit-equal to `gx_prim_setup` in the fuzz, so that the cost is known:

| Part | 18x18 | 27x27 | Blocks |
|---|---|---|---|
| area, 1/area, weights, edges, z plane | 12 | 11 | 17 |
| + per colour channel | 32 | 16 | 32 |
| + first texture coordinate, no divide | 14 | 27 | 34 |
| + each further one, no divide | 8 | 24 | 28 |
| + first texture coordinate with a divide | 18 | 33 | 42 |
| + each further one with a divide | 12 | 30 | 36 |

- The first coordinate includes 1/w of the three vertices, which the transform unit already has.
  A q other than 1 adds 3 more 27x27.
- A triangle with one colour and one divided coordinate is 91 block-products: 12 clocks on 8 blocks, or 8.3 million triangles a
  second at 100 MHz if the unit were always busy.
- The third edge is the area less the other two, so it needs no product.
- The scissor limit (`gx_su_lost`, measured): with the box over su pixel row 1364, a triangle reaching su y 16374 is
  dropped whole by the sign of 2 products of the clamped 14 bit coordinates (18x18), after a 3 entry sort by x. Only
  such triangles need them, so the table does not count them. The x side is not known and draws.
- A coordinate wraps to 18 integer bits of texels (setup.h). In the unit that is dropping the top of the product with the
  BP_TC_SCALE size (25x17, shifted, 38 bits kept), and it needs no limit per size. The product with W is 27x26.

| Value | Bits, with the sign |
|---|---|
| vertex position | 14 unsigned; 16 for the corners of widened lines, up to 255 outside |
| deltas | 15, lines 16 |
| twice the area | 29 |
| 1/area | 25 unsigned |
| weights | 25, lines 26 |
| slope sums: z, colour, texture coordinate | 50, 34, 51: the most is the range of the values (2^24, 255, 2^25) x 2^10 x the longest edge, 16893 (a widened line's), 2^48.04, 2^32.04 and 2^49.04. One bit less fails (`gx_model --fuzz`: `mdl_fuzz_ext`) |
| slope fraction | 2^-15, the colour constant 2^-31: exact, more bits differ from the Wii too |

### 6.9 All units: widths, tables, products

Products for one quad a clock. "Table" is what has to be stored. The formulas are in docs/hw/GX_PIXEL.md.

| Unit | Widths | Table, bits | Products a quad | Blocks |
|---|---|---|---|---|
| divide, one coordinate | 6.8 | 32 x 12 = 384 | 12 18x18 + 8 27x27 | 14 |
| LOD | difference 26 signed; rho 22, saturated at 2^21; biased LOD 10 signed, saturated to -1..320, 5 of them the fraction; rho 0 counts as 1 | - | 0 | 0 |
| wrap | texel index 11: signed and saturated for clamp; repeat `i & (n - 1)` and mirror `(i & n ? ~i : i) & (n - 1)` with the size - 1 field, any size (measured), no modulo. **The second texel's + 1 comes before the saturation.** The second texel of repeat at n - 1 is 0, of a flipped mirror max(a - 1, 0) | - | 0 | 0 |
| texel address | x, y 10; block 16; offset in the texture 23 | - | one 8 x 9 a texel, none for 2^n widths | - |
| bilinear, 4 components | coordinate 24 signed (s17.6: the lowest bit is not seen), weight 6; a + ((b - a) f >> 6): 14 product bits, 8 bit adder | - | 48 (9 x 6) | 24 |
| trilinear | the same twice, and a blend with a 5 bit weight, 13 product bits | - | 112 | 56 |
| indirect matrix | offset 9 signed, entries 11 signed, sum 21 signed; dynamic: coordinate 11 signed (s8.2), product 19 signed; result 25, wraps | - | 24 (11 x 9) | 12 |
| one TEV stage | a b c 8; lerp 16 unsigned from one product; d + bias 12 signed; sum 14 signed; compare and half scale 12 signed; comparator 24; output of the last stage 8, wraps | - | 16 (9 x 8) | 8 |
| z texture, z compare | 24, the adder wraps | - | 0 | 0 |
| fog factor | den 24, wraps; mantissas 12; exponent 10 signed (products held at 255, perspective up to e + 26, den 0 e + 127, range down to e - 20, then held at 0); f sum 16 with 2 guard bits and a sticky, a carry out of 255 and an exponent below 0 detected; f 11; distance 9, saturated at 320 | reciprocal 256 x 16 = 4,096; curve 256 x 7 = 1,792 | 5 a quad: a R 12 x 13, table slope 9 x 3, range lerp 13 x 5, range 12 x 12, square 11 x 12 | 2.5 |
| fog blend | s + ((fog - s) F9 + 128 >> 8): 16 bit sum, 8 bit adder | - | 12 (9 x 9) | 6 |
| blend | v (f + f[7]): 8 x 8 and an adder; one 17 bit sum | - | 32 (8 x 8) | 16 |
| dither | 8 bit adder, wraps | - | 0 | 0 |
| copy filter | coefficient sums 7, 8, 7; sum 15, wraps | - | 9 a pixel (8 x 8) | 4.5 a pixel |
| copy y u v | 16 unsigned | gamma 2 x 256 x 8 = 4,096 | constants | 0 |
| copy y scale | one lerp 9 x 8 a byte; line position 19, because the stop test reads the next one (18 loops forever at 1024 lines and s = 256) | - | 4 a pixel pair | 2 a pixel pair |
| copy ring | 9 bit index (tile parity, y & 15, x & 15), 1 bit tile parity, 4 x 8 bits a pixel; no arithmetic | 512 x 32 = 16,384 | 0 | 0 |
| reciprocal of the setup and 1/w | residual 15 signed (1/w: 14); output 25 (24) | 64 x 14 = 896 | 2 18x18 + 1 27x27 | 2 |
| lighting | 12 bit mantissas everywhere | 1/x 256 x 23, 1/sqrt 256 x 24 as in `xf_lu.cpp` | not counted | - |

- The fog ROM has 17 bit entries with 4 fraction bits. Bit 16 is the inverse of bit 15 and is not stored. The entry after the last is 32775.
- The fog exponent is 10 bits signed. Products are held at 255; the difference's normalized exponent goes from -16 to 256, and below 0 the result is 0 or 2047 by its sign. After the range product ze's exponent is held at 0 or more, and
  exponent 0 with a fraction of 0 is 0 (measured, rule v3).
- Blend factors "source alpha" and "1 - source alpha" always add up to 256, so that mode alone would need one product a component.
- A Cyclone V block can also do three 9x9 (BOARD.md). Bilinear, TEV and blend products fit 9x9.
- The divide, bilinear, one TEV stage, fog blend, fog factor and blend together take 70.5 of the 112 blocks for a quad a clock.

---------------------------------------------------------------------------------------------------------------

## 7. Barriers and ordering, command by command

The ARM turns every backend call into commands. A **global barrier** ends the open segment (the ARM submits its
SEGMENT before the barrier's own command). A **hoisted** command is written to the ring before the open
segment's SEGMENT command, which is legal only when nothing in the open segment depends on its old effect.

| Backend event | Command(s) | Kind | Rule |
|---|---|---|---|
| draw | (binning only) | - | prims go to the open segment |
| state change | (state records only) | none | state is per prim; it never flushes a segment. Inside a tile it may close a batch (6.3) |
| BP_COPY (EFB copy, with or without clear) | SEGMENT, COPY | global barrier | 7.3 |
| BP_PRELOAD, BP_TLUT_LOAD | PRELOAD / TLUT_LOAD | hoisted, or global barrier on a conflict | 7.4 |
| BP_TEX_INVAL | TEX_INVAL | hoisted (default) or global barrier (strict) | 7.5 |
| BP_DRAW_DONE, BP_TOKEN, BP_TOKEN_INT (backend sync()) | SEGMENT, FENCE | global barrier | 7.6 |
| peek / poke | SEGMENT, FENCE, then the aperture (no FENCE needed when no command was written since the last one) | global barrier + idle | 11.3 |
| reset | SOFT_RESET or EFB_RESET | global | 11.4 |
| segment resources full (arena, chunk pool, state arena) | SEGMENT | global barrier | always legal, costs a tile store/load round trip per touched tile |

A barrier with an empty open segment emits no SEGMENT.

### 7.1 Why per-prim state never flushes

Every prim carries its own state header pointer, and the state store keeps several decoded states, so any
number of state changes may be in flight inside a tile. The only state-related flushes are inside a tile: a
batch closes (6.3) and the late-z drain (6.4). This replaces the "blend mode change flushes" rule: blending
does not flush the segment, it closes the tile's batch and runs in order.

### 7.2 Segment close

The ARM closes the open segment by writing the tile table (non-empty tiles), finishing the chunk chains, and
writing SEGMENT with the arena bases. It then switches to the other arena set.

### 7.3 COPY

Payload (14 raw BP words, in this order): 0x49 BP_COPY_SRC, 0x4A BP_COPY_SIZE, 0x4B BP_COPY_DST,
0x4D BP_COPY_STRIDE, 0x4E BP_COPY_YSCALE, 0x4F BP_CLEAR_AR, 0x50 BP_CLEAR_GB, 0x51 BP_CLEAR_Z,
0x53 BP_COPY_FILTER0, 0x54 BP_COPY_FILTER1, 0x43 BP_PE_CTRL, 0x41 BP_BLEND, 0x40 BP_ZMODE, 0x52 BP_COPY.

Semantics: exactly `sw_copy()` on the EFB as left by all earlier commands:

- source pixels are read from the EFB tiles in SDRAM, with pending clears applied (9.2); coordinates outside
  the EFB are clamped to it (`src_c`, `src_z`); the vertical filter reads the row above and below (clamped to
  the rect when BP_COPY bits 0/1 are set, else to the EFB), so a copy reads up to one row outside its rect;
  the 2x box filter reads 2x2 source pixels per output pixel;
- a source x that is odd reads from x & ~1 (the clear keeps the rect);
- the filter's sum is cut to 9 bits before the limit to 255, then gamma (XFB and texture copies), then y u v (XFB,
  and the first four texture formats without bit 3);
- the source grid: texture copies read whole output blocks (twice that with the box filter), XFB copies the width
  rounded up to 16 pixels by h lines. The copy unit keeps a **ring** of 2 tiles of 16x16 pixels, 4 bytes each
  (512 x 32 bits, never cleared; 0 at power on, a golden file's INIT sets it). The grid is walked in 16x16 tiles,
  strips of 16 columns left to right, each strip top to bottom; tile n of the copy uses ring tile n & 1. A grid
  pixel inside the rect is stored there, one outside it takes the ring's value. With an odd source x, grid column
  min(w, 16) - 1 is not stored (it takes the ring's). XFB grid pixels: even (y, u', v', a), odd (y, 0, 0, a), u' v'
  the chroma below; z copies go through it as bytes and the box filter recombines the 24 bit z (`ring_walk`);
- XFB copies (BP_COPY bit 14) write YUYV lines of the grid's width to guest RAM: chroma (left + 2 even + odd) >> 2 of
  the filtered pixels, the y scale lerps the bytes of two grid lines; field mode (bits 12-13): 0 every line, 1 none,
  2 / 3 the even / odd output lines, one stride apart; a line whose bytes are not all in RAM stops the copy at that
  line (`copy_xfb`);
- texture copies write blocks in the format's tiling (bits 4-6 the format, bit 3 red instead of y in the first four;
  for z sources bit 3 is the format's high bit); the box filter averages the stored bytes, y u v and not r g b; a block
  row not in RAM stops the copy (`copy_tex`); field mode bits are ignored (they blocked a Wii's GP);
  after each written block row the texture cache drops RAM-space lines overlapping it that were not read by a map
  whose levels fit its cache regions (`tex_ram_written`, `tex_cache_bytes`: a Wii keeps cached texels over a copy;
  the MVP may drop those lines once at the end of the copy, which gives the same texels, 10.4);
- unknown texture copy formats write nothing (`copy_tex` default case);
- clear (BP_COPY bit 11), after the copy: the rect from x0 = src x & ~1, its width rounded up to a multiple of 4
  (x1 = x0 + (size | 3)), clamped to the EFB, gets the clear colour
  (`sw_efb_enc` of BP_CLEAR_AR/GB in the PE_CTRL format, under the BP_BLEND colour/alpha update mask) and, if
  BP_ZMODE bit 4, the clear z (& 0xFFFF00 for RGB565). An even height clears its rows. An odd one clears in 16 row
  tiles from y; in the last tile the last quad row (2 with the bottom clamp, BP_COPY bit 1) clears only every other
  pixel pair, and its second row is the line below the rect (`sw_clear_row`, measured, docs/hw/GX_PIXEL.md). Done
  lazily per tile (9.2).

Guest RAM writes are byte-reversed as in 3.3. The COPY retires when all its guest RAM writes are acknowledged.
Because COPY is a global barrier and commands run in order, the next SEGMENT sees the copied texels and the
cleared EFB.

### 7.4 PRELOAD, TLUT_LOAD (TMEM writes)

Semantics: exactly `tex_preload()` / `tex_tlut_load()` into the TMEM image:

- `tmem_load(dst, pa, n)`: pa &= GX_PA_MASK; if [pa, pa + 32n) is in RAM, TMEM bytes (dst + i) & 0xFFFFF =
  guest bytes pa + i for i < 32n, else those TMEM bytes become 0; dst wraps at 1 MB;
- PRELOAD: pa = (PRELOAD_ADDR & 0xFFFFFF) << 5, even = (PRELOAD_EVEN & 0x7FFF) << 5, odd likewise, n = BP_PRELOAD
  & 0x7FFF; type (bits 15-16) 3: for each i < n one 32-byte tmem_load to even + 32i from pa + 64i and one to
  odd + 32i from pa + 64i + 32 (each checked on its own); other types: one tmem_load(even, pa, n), each line's
  nibbles in the type's order (`tex_pre_nib`, measured: types 2 and 3 RAM order);
- TLUT_LOAD: pa = (TLUT_ADDR & 0xFFFFFF) << 5, r = v & 0x3FF, n = (v >> 10) & 0x7FF: n = 0 writes nothing, else
  ((n - 1) & 0x3FF) + 1 RAM lines (0 when not in RAM), entry e (16 bit) to the 32 byte TMEM line 0x80000 +
  ((16 r + e) & 0x3FFF) * 32, all 16 halfwords (measured).

Afterwards the texture cache drops every TMEM-space line and the palette RAM is invalidated (any TMEM write
drops TMEM-sourced and CI images in sw, `cache_drop(1)`).

Ordering rule for the ARM: a TMEM write **conflicts** with the open segment if any prim already in the open
segment can read TMEM bytes it writes. A conflicting load is a global barrier (close the segment, then the
load). A non-conflicting load is hoisted: written to the ring now, it executes before the open segment, which
is correct because no prim of the open segment reads the old bytes and all later prims must read the new ones.

TMEM footprint of a state, for the conflict test: for each map sampled by the TEV (stages with a texture
enabled, indirect stages < the GENMODE count): if the map is preloaded (IMAGE1 bit 21), the TMEM ranges of its
levels as `img_make()` walks them (even/odd, RGBA8 split, mip alternation), and if the format is CI, the
palette range [tlut, tlut + 2 * entries) with entries 16 (CI4), 256 (CI8), 16384 (CI14X2). The MVP may use the
conservative rule "conflict if the open segment sampled any preloaded or CI map"; the texture study measures
how many extra segments that costs.

### 7.5 TEX_INVAL

Semantics: the texture cache drops every RAM-space line (`tex_invalidate()` drops RAM images only).

Ordering: hoisted (default, "lazy"): the TEX_INVAL is written to the ring at once and runs before the open
segment, so every texel read of the open segment comes from memory after the invalidate. Strict (optional, the
ARM's choice, CTRL bit 3 records it for traces): if the open segment has sampled any RAM texture, close it first.

Why lazy is acceptable: inside a segment all texture reads see the memory contents at render time (10.4). A
game that changes texture memory and then invalidates does so for draws after the change; correct GX programs
do not change memory that pending draws still read without a sync point (the owner's rule: texture changes in
RAM are ordered behind GX sync points), and a sync point is a FENCE barrier. The only difference from the sw
renderer is for programs that depend on stale texels (section 10.4); strict mode does not remove that
difference either, it only narrows it.

### 7.6 FENCE (draw done, token)

Semantics: retires when every earlier command has retired, then: FENCE_DONE = value; if FENCE_ADDR != 0 the
value is written there (after all earlier writes are acknowledged); if FLAGS bit 0 and IRQ_EN, IRQ_STATUS bit 0
is set and the interrupt line is raised.

The backend's sync() (called for BP_DRAW_DONE, BP_TOKEN, BP_TOKEN_INT, `gx_cp.cpp`) closes the open segment,
writes FENCE and, in the MVP, waits for it before returning (the backend contract in `backend.h`: everything
submitted before is done when sync returns; the CP raises the PE interrupt right after). The fence value is a
counter kept by the ARM, not the guest's token value (the CP handles the token itself).

With `--fpga-irq async` (window mode, 12.1) the backend's fence() writes the same FENCE with FLAGS bit 0 and returns its
value; the PE's part (finish, token, token interrupt) is queued with it and done in order once FENCE_DONE has reached
it (`gx_fifo.cpp`). At most 4 fences with an interrupt are on their way at a time: more go without one, and are looked for.
A draw done with nothing new before it shares the last fence. SOFT_RESET leaves FENCE_DONE, so the counter goes on from it.

### 7.7 End of frame

GX has no end-of-frame command: a frame ends with an XFB copy (a COPY barrier) followed by draw done. The ARM
may write MARK with FLAGS bit 0 for statistics and for the golden vectors' frame boundaries.

---------------------------------------------------------------------------------------------------------------

## 8. Feedback loops: how each one is handled

| Loop | What could go wrong | How it is handled |
|---|---|---|
| EFB copy to a texture, then sampled | a later draw samples the copied texture before the copy is written, or from stale cache lines | COPY is a global barrier: all earlier drawing is stored before the copy reads the EFB; the next SEGMENT starts after the copy's writes are acknowledged; the copy drops overlapping RAM-space cache lines of maps that do not fit their cache regions, the others stay stale as on a Wii (7.3) |
| EFB copy reads tiles not yet stored, or ones with a pending clear | wrong source pixels | the copy runs after the previous SEGMENT retired (all tiles in SDRAM); pending clears are applied while reading (9.2) |
| Copy with clear, then draws on the cleared area | draws see uncleared data | the clear becomes per-tile pending state before the next SEGMENT; tile loads apply it (9.2) |
| Blending reads the EFB | a blended pixel reads an old colour | the PE reads the tile buffer in prim order with write forwarding; blending prims are ordered prims and close the batch (6.3); the tile was loaded from SDRAM (or synthesised from a clear) before the first prim |
| Late z (alpha test with z after texturing, z texture) | the ISP tests z before an earlier late-z write | the late-z drain (6.4) |
| Alpha test with z before texturing | z written although the pixel is killed | that is the hardware behaviour and the sw model's: the ISP writes z, the PE drops the colour |
| CPU EFB peek | reads a tile not yet stored, or a pending clear | peek is preceded by segment close + FENCE + wait; the aperture applies pending clears (11.3) |
| CPU EFB poke | a later draw loads a tile that does not have the poke | the aperture writes SDRAM directly; no tile is kept in BRAM across commands, so the next SEGMENT loads it; a poke into a pending-clear tile first writes the cleared tile out (11.3) |
| TMEM load (preload, TLUT) used by draws before and after it | earlier draws see the new TMEM, or later draws the old | conflict test: conflicting loads are global barriers, others are hoisted (7.4); the load drops TMEM-space cache lines and the palette RAM |
| CPU writes texture memory, then BP_TEX_INVAL | stale texels from the FPGA cache, or from the ARM's caches | TEX_INVAL drops RAM-space lines (hoisted, 7.5); the ARM makes the bytes visible in DDR3 (12.2) |
| GX writes guest RAM (copies), the CPU reads it | the CPU reads stale cache lines, or dirty ARM lines later overwrite the FPGA's data | the ARM cleans and invalidates the destination range before submitting the COPY, and invalidates it again after the fence before the CPU may observe it (12.2); `gmem_dirty()` for the dynarec |
| Copy writes over a texture that is cached on chip | stale texels | as a Wii for textures that fit their cache regions (stale until TEX_INVAL); the copy drops the overlapping lines of the others (7.3) |
| Format change (BP_PE_CTRL) between draws | reinterpretation of EFB bits | the EFB holds raw 24-bit words; PE decode/encode uses the prim's FMT; a format change closes a batch (batch key) |

---------------------------------------------------------------------------------------------------------------

## 9. EFB tiles, lazy clears, load skip and store elision

### 9.1 Per-tile state (FPGA, in BRAM)

For each of the 340 tiles the FPGA keeps:

| Field | Bits | Meaning |
|---|---|---|
| CPEND | 1 | colour clear pending |
| CMASK | 24 | colour bits the pending clear sets (bits outside it come from SDRAM) |
| CVAL | 24 | colour value for those bits |
| ZPEND | 1 | z clear pending (z fully known) |
| ZVAL | 24 | z value |

About 74 bits x 340 = 25 Kbit [D]. EFB_RESET sets every tile to CPEND, CMASK = 0xFFFFFF, CVAL = 0, ZPEND,
ZVAL = 0 (the sw reset clears the EFB to 0).

### 9.2 Clears and pending state

A COPY with clear, for each tile the clear rect touches:

- if the rect covers the whole tile (all 32x32, or all 32x16 for the bottom row): merge into the pending state:
  CVAL = (CVAL & ~m) | (cv & m), CMASK |= m, CPEND = 1, where m is the clear's write mask (colour update ? format
  colour bits : 0) | (alpha update ? format alpha bits : 0), as `copy_clear()`; if z is written, ZPEND = 1,
  ZVAL = zv. No memory traffic.
- else (partial tile): write the cleared pixels into the SDRAM tile (read-modify-write when m is not 0xFFFFFF),
  after first materialising any pending state of that tile (load or synthesise, apply, store).

A pending tile is read as: colour word = (SDRAM word & ~CMASK) | (CVAL & CMASK) if CPEND, else the SDRAM word;
z = ZVAL if ZPEND, else the SDRAM word. Tile loads, the copy unit and the aperture all read this way. Loads
skip SDRAM entirely when CPEND and CMASK == 0xFFFFFF (colour) and when ZPEND (z). When a tile is stored, the
stored parts lose their pending state (a colour store clears CPEND, a z store clears ZPEND); parts not stored
keep it.

Note: an RGB565 clear has CMASK 0x00FFFF, so it skips the colour load only if the tile's bits 16-23 are already
known from an earlier full clear (the merge above keeps them). This keeps the reinterpretation of EFB bits
exact if the program later switches format.

### 9.3 Tile load and store

- Load before the first prim of the tile in a segment: colour and z, each from SDRAM or synthesised (9.2).
- Store after the last span retired: colour if any colour word of the tile changed in this segment; z if any z
  word changed (ISP or PE). An unchanged part is not stored and keeps its pending state.
- A tile that is not in a segment's table is not touched.
- No tile stays resident in BRAM across commands (MVP). (Keeping tiles resident across segments, with the copy
  unit and the aperture reading BRAM, is a later optimisation.)

### 9.4 Z store elision (ZDEAD)

Set by the ARM when the SEGMENT is immediately followed in the ring by a COPY that (a) clears (BP_COPY bit 11),
(b) writes z (BP_ZMODE bit 4), and (c) does not read z (its BP_PE_CTRL format is not Z24, 3). The rect is that
COPY's clear rect (7.3: from x & ~1, a multiple of 4 wide, the rows it clears whole, `sw_clear_full`; none, no
ZDEAD) clamped to the EFB (x 0-639, y 0-527; the unclamped bottom-right can reach 2046, which does
not fit the 10-bit fields). A tile is fully inside when all its valid pixels are (the bottom row's tiles end at
y 527). For each tile fully inside the rect the z store is skipped: the copy does not read z and its
clear then sets ZPEND for the tile. The FPGA checks (a)-(c) on the next command and stops with error 0x05 if
they do not hold. This is the usual end-of-frame copy-and-clear, where it saves the z store of every tile.

---------------------------------------------------------------------------------------------------------------

## 10. Texture fetch

### 10.1 Sources

A map's texels come from one of two spaces (`map_setup()`):

- RAM: IMAGE1 bit 21 clear; level 0 at ((IMAGE3 & 0xFFFFFF) << 5) & GX_PA_MASK in guest RAM, read through the
  guest translation (3.3). Port: f2sdram (default) or, with CTRL.GUEST_PORT = 1, the FPGA-to-HPS bridge into
  the ACP, which is cache-coherent with the ARM (removes the cache cleaning of 12.2, at a bandwidth and latency
  cost that is [M]).
- TMEM: IMAGE1 bit 21 set; even = (IMAGE1 & 0x7FFF) << 5, odd = (IMAGE2 & 0x7FFF) << 5, TMEM byte addresses,
  wrapping at 1 MB, in the TMEM image (TMEM_BASE). Level walk exactly `img_make()`: RGBA8 keeps the AR blocks in
  even and the GB blocks at the same index in odd; other formats alternate levels between the two.

Palettes (CI4, CI8, CI14X2) always come from TMEM: entry idx of texel (x, y) is the 16-bit big-endian value at
TMEM byte 0x80000 + ((((TLUT & 0x3FF) << 4) | idx) & 0x3FFF) * 32 + ((x & 1) * 3 + (y & 1) * 12) * 2, format
(TLUT >> 10) & 3, 3 a part of the entry by texel parity (`ctlut()`, `tex_tlut_addr`). Preloaded 4 bit formats (I4,
CI4, CMPR) read a line's nibbles through `tex_nib4`. The
FPGA reads palettes into a palette RAM (4 read ports per map in use) when a state slot is filled; CI14X2
palettes (32 KB) may be read through the texture cache instead.

Level validity (exactly the sw decoder): a RAM level whose whole block range is not in RAM reads as 0 texels
(`tex_dec_level` memset); unknown formats read 0; levels the map can reach are computed as in `map_setup()`
(`tex_nlev`, mip on: min(ceil(maxlod / 16), last) + 1 levels, last = top = log2(max(w, h)) for TMEM maps and 10 for
RAM maps). RAM levels start, are sized and pitched as `tex_lvl_get` (measured on a Wii for I4 to RGBA8: the
lowest-set-bit chain, rows max(bw >> l, 1) blocks apart; CI and CMPR: whole blocks one after another); a level l
past the 1x1 one is at the end of level l - 1 while l <= max(top + 1, 3), else at level 0's address (levels 11
and up read stale cache lines there, level 10 here).

Line: 32 bytes of guest-order data, tagged with (space, address >> 5). A GX texture block is one line (RGBA8:
two lines, AR and GB; CMPR: four 8-byte sub-blocks in one line). The texel to (line, byte) mapping is the
block tiling of `tex_dec.cpp` (block w x h = 2^tex_blk_wl x 2^tex_blk_hl, blocks row-major, rows `pitch`
blocks apart, levels where `tex_lvl_get` puts them).

### 10.2 Sampling

Exactly `tex_sample()`: quad LOD (`quad_lod`, the largest component, piecewise linear log2 in 1/32), bias, clamp,
filter choice from the biased LOD, levels from the clamped LOD, wrap (clamp / repeat / mirror, modulo for
non-power-of-2), nearest or bilinear (two truncated lerps with 6-bit weights), linear mip blend with a
5-bit fraction. Texels decode
as `dec_blk` / `dec_s3` / `ctlut`. Indirect stages and the TEV's use of samples are `tev_shade()`.

### 10.3 The texture queue (from polly2 `tex_fetch4_ob` / `tex_cache_4p_1c`, extended)

Interface contract (what the C model and RTL must keep):

- The TSP issues one request per (quad, texture stage): map, levels, the texel addresses of up to 4 pixels x 4
  taps x 2 levels, the filter weights, and a payload tag. Results go back to the TEV in request order.
- Requests whose addresses depend on other texels (TEV stages using an indirect offset, 'dependent' requests)
  enter the queue only after the indirect results they need have returned. Indirect requests themselves are
  ordinary requests.
- Memory reads may be issued in any order, early, and speculatively: within a SEGMENT all texture sources are
  immutable (copies and TMEM loads are separate commands, CPU changes are behind sync points, 7.5), so a line
  read early has the same bytes as one read on time. Prefetch may cross quads, prims and tiles of the segment.
- Hits behind a miss may be served (hit-under-miss) and held until the earlier requests complete.
- The cache drops lines only on TEX_INVAL (RAM space), PRELOAD/TLUT_LOAD (TMEM space), COPY (overlapping RAM
  lines of maps that do not fit their cache regions), EFB_RESET and SOFT_RESET, and by its own replacement.

Parameters the texture study sweeps (TEXTURE_STUDY.md): queue depth, hits served per clock, lookahead distance,
reorder window, cache size, line size (32 bytes is the natural size), ways, per-format line packing, memory
model. polly2 `main` numbers for reference: 32-deep queue, 32 KB direct-mapped cache of 32-byte lines, 2-stage
lookup, up to 4 misses per group issued back to back, a walker probing 4 queued tags per clock, 4 prefetches in
flight (POLLY2_NOTES.md).

### 10.4 Difference from the sw texture cache (known, accepted)

The sw renderer caches whole decoded images, taken from RAM at first use after an invalidate, and drops all of
them when its cache passes 96 MB (`tex.cpp`). The FPGA caches lines and reads RAM when a line misses. The two
give the same texels whenever the bytes a texture reads do not change between its first use and the next
TEX_INVAL or overlapping copy. A program that rewrites texture memory without invalidating (relying on stale
texels) can differ, as it can between the sw model and the real hardware. So can a hoisted TEX_INVAL (7.5) when
the CPU changed the texture between draws of one segment. The golden vectors mark such segments INEXACT
(GOLDEN.md section 3): their tile mismatches are reported, not failed, and the consumer resynchronises to the
expected tiles.

---------------------------------------------------------------------------------------------------------------

## 11. Completion, interrupts, peek/poke, reset, errors

### 11.1 Completion

- FENCE_DONE register: the ARM polls it (sync), or reads it after the interrupt (async).
- FENCE_ADDR memory write: the ARM polls a non-cacheable word instead of the bridge.
- RING_RPTR: tells only that commands were read, not retired; use it only to reuse ring space.
- Arena reuse: after the FENCE that follows the SEGMENT using the arena (async; sync waits for IDLE at each close).

### 11.2 Interrupt

IRQ_STATUS bit 0 (fence with FLAGS bit 0) and bit 1 (error), masked by IRQ_MASK and CTRL.IRQ_EN, drive one
FPGA-to-HPS interrupt. polly2 used f2h interrupt 1 (GIC 73) with a small kernel driver (BOARD.md 3); nullGC
uses the same line through its own module, mem_wc.ko (docs/de10/DE10.md 3.2); without it the ARM polls.

### 11.3 EFB aperture (peek/poke)

Used only while STATUS.IDLE = 1 (the ARM closed the open segment, wrote a FENCE and waited for it; the backend
contract already makes the GX side idle during peek/poke).

- APER_ADDR: x (0-1023), y (0-1023), Z. x >= 640 or y >= 528: reads return 0, writes are ignored (`sw_peek`,
  `sw_poke`).
- Read APER_DATA: the 24-bit EFB colour or z word of (x, y), pending clear applied (9.2), bits 24-31 zero.
- Write APER_DATA: colour words are stored as given (bits 0-23); z words as data & 0xFFFFFF. No z test, blend
  or masks. If the tile has pending state, the FPGA first writes the whole tile out with it applied (load or
  synthesise, store) and clears it, then writes the word.
- Format conversion (`sw_efb_dec` / `sw_efb_enc` with the current BP_PE_CTRL format, the PE_CFG alpha read mode)
  is done by the ARM, exactly as `sw_peek` / `sw_poke`.
- AUTOINC adds 1 to x after each data access (bulk readback for debugging).

### 11.4 Reset

- CTRL.SOFT_RESET: aborts all work, clears the ring pointers (RPTR = WPTR = 0), PERF counters, STATUS.ERROR,
  IRQ_STATUS, the caches, palette RAM and the tile states (as EFB_RESET). It does not touch DDR3 or SDRAM.
- The backend's reset() (gc_reset): SOFT_RESET, then EFB_RESET (TMEM image zeroed, every tile pending-clear to
  0), matching `sw_reset()` (EFB and TMEM cleared, cache dropped).

### 11.5 Errors

On an error the FPGA stops fetching, sets STATUS.ERROR, the error code, ERR_INFO (ring offset of the command),
ERR_DATA, and IRQ_STATUS bit 1. Only SOFT_RESET clears it. Codes:

| Code | Meaning |
|---|---|
| 0x01 | unknown OP |
| 0x02 | NW wrong for the OP |
| 0x03 | raw BP word with an unexpected address byte (command payload or state group) |
| 0x04 | pointer or offset outside its arena / not aligned (prim reference or vertex >= PRIM_SIZE, the wrong kind of prims, state pointer >= STATE_SIZE, chunk or table misaligned) |
| 0x05 | ZDEAD set but the next command is not a matching COPY (9.4) |
| 0x06 | tile index >= 340, or a tile listed twice in one segment |
| 0x07 | memory port error response |
| 0x08 | JUMP target out of range |
| 0x09 | VERSION 3: a strip or list record's triangle isn't in the tile that asks for it, or its box is empty (5.4.2) |

Errors are for catching ARM-side bugs in development; a correct ARM never triggers them.

---------------------------------------------------------------------------------------------------------------

## 12. What the ARM does

### 12.1 Per backend call (`backend.h`)

| Call | ARM work | Commands |
|---|---|---|
| init | map the register block and the DDR3 region; allocate the gmem allocation inside the region; set RING_*, FENCE_ADDR, GUEST_TOP/SIZE, TMEM_BASE, EFB_BASE; SOFT_RESET; RUN | EFB_RESET |
| reset | close nothing (discard the open segment) | SOFT_RESET, EFB_RESET |
| draw(st, t, n) | if st->seq changed: rebuild the 4 groups, emit changed ones, emit a header if it changed; clean newly referenced RAM textures (12.2); per triangle `gx_prim_setup()` (skip false), pack (5.4), append a reference to each touched tile's chunk chain; close the segment early if an arena is full | (none, or SEGMENT when full) |
| op BP_COPY | close the segment (set ZDEAD if 9.4 holds); clean+invalidate the destination range | SEGMENT, COPY |
| op BP_PRELOAD / BP_TLUT_LOAD | conflict test (7.4): close the segment on conflict; clean the source range | (SEGMENT,) PRELOAD / TLUT_LOAD |
| op BP_TEX_INVAL | lazy: start a new clean epoch; strict: close the segment if it sampled a RAM texture | (SEGMENT,) TEX_INVAL |
| sync | close the segment; FENCE; wait for FENCE_DONE (MVP); invalidate ARM caches over the guest ranges written by copies since the last sync; `gmem_dirty()` them | SEGMENT, FENCE |
| fence (async) | close the segment; FENCE with FLAGS bit 0; no wait. Window mode only: nothing to read back or invalidate | SEGMENT, FENCE |
| peek / poke | close the segment, FENCE, wait; aperture accesses; format conversion as `sw_peek` / `sw_poke` | SEGMENT, FENCE |
| term | wait idle, RUN = 0 | - |

The ARM keeps the setup code shared with the other backends (`gx_rs_setup`, `gx_prim_setup`); only the
packing, the binning into chunk chains, and the state records are new.

### 12.2 Cache coherency obligations (f2sdram port)

The f2sdram ports are not coherent with the ARM's L1/L2 (BOARD.md 6.4). With CTRL.GUEST_PORT = 0:

- Before a SEGMENT is submitted: every guest RAM range the segment's RAM textures can read (all reachable
  levels of every sampled map) has been cleaned to DDR3 since the CPU last wrote it. The ARM tracks a clean
  epoch: it cleans a texture range the first time a state references it after the epoch started; the epoch
  restarts at each TEX_INVAL and each sync. CPU writes to a texture without a following invalidate/sync are not
  guaranteed to be seen (same class as 10.4).
- Before PRELOAD / TLUT_LOAD: clean the source range.
- Before COPY: clean and invalidate the destination range (no dirty line may later overwrite the FPGA's data).
  After the fence that covers it, invalidate the range again before the emulated CPU may read it.
- The ring, arenas and fence word: non-cacheable mappings, or clean before the doorbell.

Cleaning by address on the A9 is a privileged operation and has to reach the other core's L1 and the PL310 L2,
so it needs a small kernel driver (ioctl: clean / invalidate range, wait for IRQ); polly2 shipped one. Whether
range cleaning or whole-cache cleaning is cheaper per frame, and the cost of each, is [M] (BOARD.md 8.3). The ACP
port (GUEST_PORT = 1) removes all of this for textures and copies at a bandwidth cost that is [M].

### 12.3 Guest RAM allocation

gmem keeps guest RAM and the emulator context in one allocation and, where it can, maps it inside a 512 MB
fastmem window. On MiSTer the guest RAM pages must be the physical pages at [GUEST_TOP - GUEST_SIZE, GUEST_TOP)
of the shared region (mapped from the driver or `/dev/mem` into the window). That is an ARM porting item, outside
this spec, but the FPGA depends on it.

---------------------------------------------------------------------------------------------------------------

## 13. Bit-exact reference table

| Unit | Must equal | Source |
|---|---|---|
| prim setup (ARM; an FPGA unit would be `mdl_su.cpp`, 6.8) | `gx_rs_setup`, `gx_prim_setup` | setup/setup.cpp |
| binning (ARM) | tiles of `gx_bin`, prim order per tile | setup/setup.cpp |
| ISP coverage | `tri_tile` pixel set, `gx_px_edges`, `gx_px_in`, field mask of `sw_pe_quad` | sw/sw_raster.cpp, sw/sw_pe.cpp |
| ISP / PE z | `gx_px_z`, `ztest`, `zquad` (Z16 mask) | setup/setup.cpp, sw/sw_pe.cpp |
| TSP attributes | `quad_attr`: `gx_px_color`, `gx_px_tc` | sw/sw_raster.cpp, setup/setup.cpp |
| TEV, indirect, z texture, alpha test | `tev_setup`, `tev_shade` | tev/tev.cpp |
| texture state, sampling, decode | `map_setup`, `tex_sample`, `quad_lod`, `texel`, `tex_dec_level`, `dec_blk`, `ctlut` | tex/tex.cpp, tex/tex_dec.cpp |
| fog | `gx_fog_setup`, `gx_fog_factor`, `gx_fog_z` | setup/fog.h, setup/fog.cpp |
| PE | `sw_pe_setup`, `pixel`, `sw_efb_enc`, `sw_efb_dec` | sw/sw_pe.cpp |
| copies and clear | `sw_copy`, `copy_xfb`, `copy_tex`, `copy_clear`, `sw_rgb_yuv`, gamma tables | sw/sw_copy.cpp |
| TMEM loads | `tex_preload`, `tex_tlut_load`, `tmem_load` | tex/tex.cpp |
| peek / poke | `sw_peek`, `sw_poke` (the ARM's half) | sw/sw.cpp |

The C model started by linking these functions (polly2 r8's approach). It now has its own units with the widths of 6.8 and 6.9, and the fuzz
compares each one with the function above.

Expected outputs for the golden compare (GOLDEN.md has the file format): after each SEGMENT, the EFB tiles in
its table (colour and z, pending state applied; z not compared for ZDEAD tiles); after each COPY, the guest RAM
bytes of its destination range; after a COPY with clear, the tiles the clear touched; after each TMEM load, the
TMEM image range it wrote; each CPU EFB read; every tile when the capture ends. The sw renderer gives these at
the same points because it runs the same commands in the same order (the tile reordering inside a segment does
not change per-pixel order). `gold_replay` (fpga/common/) runs the vectors through the functions of this table
the way the FPGA runs them and matches every check on the homebrew programs.

---------------------------------------------------------------------------------------------------------------

## 14. What came from polly2-rtl and what changed

Kept (polly2-rtl is the owner's MIT code; ideas reused, no RTL copied into this document):

- 32x32 tiles, ISP/TSP split, a span stream between them that the TSP consumes while the ISP is still filling
  it (main `spanner_v2`), flags on stream items instead of marker items, pixel credits in the queue (r8).
- Ping-pong tile buffers for render vs load/store (main's colour ping-pong, extended to z).
- A setup store keyed by slot with pins (r8 `p2_tsp_store`), sized to a batch because a gx prim is much larger
  than a polly2 setup entry (POLLY2_NOTES.md uncertain point 1); attributes fetched only for prims with spans.
- The texture queue: whole-request entries, a lookahead walker that issues the next misses early, several
  misses of one group issued back to back, prefetch on the lowest-priority memory client, in-order results
  (main `tex_fetch4_ob`, `tex_cache_4p_1c`); extended with hit-under-miss and free reordering inside a segment.
- Blend read-modify-write forwarding (r8 P10).
- The per-row barrier (r8 3.4.7) as an alternative to the double-buffered tag buffer of 6.3.
- Testbench approach: link the reference functions (13), per-unit lockstep, latency variation must not change
  any value (r8).

Changed for GX (owner decisions 2026-12-15):

- No sorting, no layer peeling, no punch-through resolve passes, no sort cache, no front cull. Per-pixel ISP
  state is z (24) + tag (6) + valid (1).
- Punch-through replaced by ordered prims and the late-z drain (6.4); no ISP feedback loop.
- Hidden surface removal only inside batches of overwrite-only prims (6.3), closed by any prim that reads the
  destination, can be killed after shading, tests z after shading, or changes FMT/WMASK. The batch rule is
  wider than "z test and update on, z before texture" (POLLY2_NOTES.md section 4): any z mode is fine.
- Explicit barriers (section 7) instead of polly2's one render per frame: copies, TMEM loads, invalidates,
  fences. State changes never flush.
- EFB in SDRAM as tiles with lazy clears (9), textures from guest RAM in DDR3 through the cache (10).

---------------------------------------------------------------------------------------------------------------

## 15. Open questions and uncertain points

1. [U] The core offset on the lightweight bridge, a free FPGA-to-HPS interrupt under the MiSTer framework, and
   the 0x30000000-0x3FFFFFFF reservation. polly2 ran without the framework.
2. [M] Cost of ARM cache maintenance per frame (range vs whole cache, other core's L1, PL310) and of the ACP
   alternative. This decides between GUEST_PORT 0 and 1.
3. [M] Whether hoisted (lazy) TEX_INVAL is enough for commercial games, or strict mode is needed for some; the
   texture trace can count segments both ways.
4. The conservative TMEM conflict rule may split many segments in games that load TLUTs per draw; the exact
   footprint rule (7.4) is specified but not yet measured.
5. Blocking sync (MVP) stalls the GX thread for the whole segment. Programs sync far more often than once a
   frame: opengx's gl2gears issues about 560 draw-done/token syncs per frame, which split its frame into about
   130 segments of one draw each (each one a tile load/store round trip for the tiles it touches); cube_tex
   syncs 7 times per frame, mostly with nothing drawn in between (GOLDEN.md section 6). `--fpga-irq async`
   (7.6) takes the wait off the GX thread; the segments are still split at every sync.
   In the homebrew traces the CPU reads PE_ISR or PE_TOKEN after every sync (TEXTURE_STUDY.md Table 9), so ending
   segments only at observed syncs gains nothing; only an early acknowledgement (with texture-write ordering,
   since 7.5 relies on the FENCE) would.
6. Fusing the XFB copy into the tile store (copy straight from the tile buffer when the copy filter is the
   identity, no box filter) would save reading the EFB back from SDRAM at the end of every frame; not in v0.1.
7. Packed 24-bit tile storage (3 KB per tile instead of 4 KB) saves 25% of SDRAM traffic; v0.1 stores words.
8. Prim records are re-read once per tile they touch. Large prims spanning many tiles cost
   tiles x record bytes of DDR3 traffic. TEXTURE_STUDY.md Table 3b reports prim/state bytes next to texture bytes:
   summed over the homebrew programs they are larger than the texture fills (15.4 MB against 5.7 MB a frame).
   Version 2 records are larger than the first ones (18 words a texture coordinate instead of 9). Packing to
   the widths of 6.8 would save words: z planes fit 46 bits, the constants of texture planes 47. The slopes of texture planes are needed
   whole, because uncovered pixels use them.
9. AA mode (RGB565_Z16 with 3 samples) is not modelled by the sw renderer and not here.
10. Guest RAM beyond 24 MB (Wii MEM2) is out of scope; GUEST_SIZE allows it later.
11. BATCH_MAX, SETUP_SLOTS, STATE_SLOTS and the span queue size are first guesses for BRAM; a setup store of 64
    slots x 756 bytes is about 390 Kbit [D].
