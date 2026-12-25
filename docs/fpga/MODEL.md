# C model of the tile engine (v0.1)

`fpga/model/` is a C model of clipper-rtl-lite, the FPGA GX renderer. It reads the command stream of
[COMMANDS.md](COMMANDS.md) from golden vectors ([GOLDEN.md](GOLDEN.md)), runs it through units laid out like
the planned RTL, and checks every expected output. On every vector we have, it gives the same bits as the sw
renderer. It also counts clocks, stalls and memory bytes, so it is cycle-approximate.

Nothing here has run on hardware. The timing numbers come from a simple model with guessed parameters
(section 4). Treat them as relative numbers, not predictions.

## 1. Running it

    gx_model file.ngv [-q] [-v] [--perf] [--cov] [--frames] [parameters, section 4]
    gx_model --fuzz n [--seed s] [-v]
    gx_model --mults

- With a file, gx_model runs the vectors and compares:
  - the tiles after each segment, after each clear, and at the end;
  - guest RAM after each copy;
  - TMEM after each load;
  - each CPU EFB read.
- It prints the first 20 mismatches, then one summary line ending in `: N mismatches`, then clocks, stalls and
  bytes. `--perf` adds the PERF counters of COMMANDS.md 2 and the products of every unit, `--cov` the feature coverage table and `--frames`
  the clocks of each frame.
- Exit code 0 means every comparable check matched. Segments flagged INEXACT or SPLIT are reported, not
  failed, and the model then loads the expected tiles (GOLDEN.md 4.7).
- `--fuzz n` is a differential fuzz of the setup unit, the plane evaluation, the TEV, the fog, the texture unit, the PE and the copy unit
  against the sw renderer's own functions (section 3.3).
- `--mults` prints the multipliers a triangle, a prim in a tile and a pixel take (COMMANDS.md 6.8).

ctests (label `fpga`; vectors are recorded at test time and never committed):

| Test | Labels | What it does |
|---|---|---|
| `model_cube_tex`, `model_fbo`, `model_gl2gears`, `model_3D_Light1`, `model_3D_sample3`, `model_240p_menu` | `full;fpga` | record 2 frames with `--gx-golden`, then `gx_model` must report 0 mismatches |
| `model_unit` | `unit;fpga` | the vectors of `tests/gx_golden_test.cpp` (TMEM loads, CI and preloaded maps, blending, late z, copy then sample, ZDEAD, peek/poke, reset) |
| `model_wii` | `unit;fpga` | the 64 scenes of `tests/gx_wii_test.cpp`, drawn by a Wii when they were captured: tiny and clipped triangles, slivers, lines, perspective, mips, huge texture coordinates. The model must match the sw renderer on them; `gx_wii` compares the sw renderer with the Wii |
| `model_fuzz` | `unit;fpga` | `gx_model --fuzz 400`: 20,000 random triangles, 6400 TEV states (4 quads each), 25,600 fog states (16 z each), 400 texture rounds (16 quads each), 6400 PE quads, 100 copies; must report 0 failures |

## 2. Structure

The model is split the way the RTL will be. Each unit computes its bits in the order the hardware would, and
separately a clock for when it would have them. The timing never changes a bit.

| Unit | File | COMMANDS.md | What it does |
|---|---|---|---|
| command processor, tile sequencer | `mdl_cmd.cpp` | 4, 5, 9, 11 | commands, NW and address-byte checks, error codes 0x01-0x06; per-tile state (CPEND/CMASK/CVAL/ZPEND/ZVAL); tile load with load skip, tile store of only the changed parts, ZDEAD; state slots (LRU, pinned while an open batch uses them); TMEM loads; invalidates; EFB_RESET; the aperture |
| plane evaluation | `mdl_pl.cpp`, `mdl_num.h` | 6.2, 6.6, 6.8 | the ISP's row walker (three edges and z, 32 lanes), the TSP's attribute unit (z, colours, texture coordinates of a quad), the divide. Products only where a prim starts in a tile and in the divide, adders elsewhere. A divide with an operand over 27 bits takes a second pass and one more clock. `mdl_num.h` counts the products and checks that operands fit their ports |
| setup unit | `mdl_su.cpp` | 6.8 | `gx_prim_setup` in port-sized products, with the bounding rect 1 px wider on every side when multisampling is on (the samples reach past the pixel). Not in the command stream (the ARM does the setup), only fuzzed and counted |
| ISP | `mdl_isp.cpp` | 6.2-6.4 | coverage (the row walker, tile x bbox), field mask, z in the ISP for ISPZ prims, the late-z drain, the batch tag buffer (hidden surface removal inside a batch), the batch flush rules, the cutter, the span queue with pixel credits |
| TSP | `mdl_tsp.cpp` | 6.6 | span to quads, attributes of all 4 pixels (`mdl_att_quad`), texture requests |
| texture unit | `mdl_tex.cpp` | 10 | map state from the TEX group, quad LOD, filter and level choice, wrap, texel to (32-byte line, byte), a set-associative line cache that holds the data, per-texel decode of every format, palettes from TMEM; the queue timing |
| TEV | `mdl_tev.cpp` | 6.9 | indirect offsets, 16 stages, z texture, alpha test. Every stage with a texture samples |
| fog factor | `mdl_fog.cpp` | 6.9 | one factor a quad, the 256 x 16 reciprocal ROM, 10 bit signed exponents |
| PE | `mdl_tsp.cpp` | 6.6 | late z for PEZ prims, fog blend, blend / logic, destination alpha, dither, format encode, WMASK merge into the tile buffer |
| copy unit | `mdl_copy.cpp` | 7.3, 9.2 | EFB to XFB / texture from the SDRAM tiles with pending clears applied; vertical filter (the stale lines of odd heights), gamma, y u v, the source grid through the 2 KB ring, box filter, y scale, field mode, odd x, every copy format, texture blocks in 16 pixel strips; drops the texture cache lines it wrote unless the map that read them fits its cache regions (those stay, stale, until TEX_INVAL or the next XFB copy, as sw); clears, odd y too (whole tiles become pending state, partial tiles are written in SDRAM) |
| harness | `gx_model.cpp` | - | reads the vectors (`fpga/common/gold_read`), drives the model, compares, prints |
| fuzz | `mdl_fuzz.cpp` | - | section 3.3 |

`mdl_unit.h` exports pieces of the units for the RTL module benches (RTL.md 6, 7): the texture unit's LOD, level
pick, wrap, texel address (`mdl_tex_addr`) and texel decode (`mdl_tex_dec`, which `fetch` is now built from).

Memories the model keeps: guest RAM (guest byte order, as with GUEST_FWD = 1), a sparse DDR3 image for the
arenas, the 1 MB TMEM image, the EFB tiles in "SDRAM" (340 colour and 340 z tiles of 32-bit words), the
per-tile pending state, one tile buffer, and the texture cache.

Code linked from `src/` (the reference functions of COMMANDS.md 13; everything else is the model's own code):

- `tev_setup` and `tev_fetch_plan` (tev/tev.cpp): only the list of a quad's texture requests, for the timing.
- `gx_fog_setup` (register decode) and `gx_fog_z` (which pixel's z) of setup/fog.h, and the curve table. From setup.h the clamps of plane values,
  from rcp.h the reciprocal tables.
- `gv_isp_word`, `gv_wmask` (sw/sw_gold_fmt.h) and the reader `gold_read` (fpga/common).
- The XFB gamma tables are copied from `sw_copy.cpp` (generated values, checked equal when copied).

The texture data path is the hardware's, not the sw renderer's. The sw renderer decodes whole images into a
cache. The model computes each texel's line address, reads the line through its cache, and decodes that one
texel. The LOD, wrap, filter and decode arithmetic re-implement `tex.cpp` and `tex_dec.cpp`. The PE re-implements
`sw_pe.cpp`'s `pixel()`, and the copy unit re-implements `sw_copy.cpp`.

## 3. Coverage

### 3.1 Implemented

All of COMMANDS.md v0.1 that changes a bit:

- every command;
- segments, with any tile order;
- every ISP class: BATCH, ordered, NOSHADE, and PEZ with the late-z drain;
- the TEV;
- every texture format (I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CI4, CI8, CI14X2, CMPR) and every TLUT format (3
  included), TLUT lines and loads, the preload types' nibble order, as measured (docs/hw/GX_PIXEL.md "Texture memory");
- RAM and preloaded maps, every wrap / filter / mip mode, the measured RAM mip chains of any size, levels outside RAM;
- EFB copies keep the cache lines of maps that fit their cache regions (stale until TEX_INVAL or the next XFB copy);
- every PE mode, EFB formats 0, 1 and z24 (3); format 2 only as the 565 colour and the top 16 bits of z of the note
  below, which is not the Wii's layout;
- every copy from formats 0, 1 and z24 and z copies, including clears with pending tiles, ZDEAD and the aperture;
  format 2 copies as in the note below.

Also implemented, but not reached by any vector: the error paths 0x01-0x06 and JUMP (treated as a no-op,
because the vectors carry no ring).

### 3.2 Verified by the golden vectors (0 mismatches)

All 16 captured programs (2 frames each), plus the unit vectors:

- programs: the 14 3D demos (grrlib 3D_Light1-4, 3D_sample1-5, 3D_CubedTileDemo, unlimited3d; opengx
  cube_tex, fbo, gl2gears), the 240p menu and Swiss;
- unit vectors: `gold_unit`;
- the Wii scenes (`model_wii`). All 177 captured frames were also run once (they are not in the repository): 427,723
  primitives, 1.9 million prim references, 0 mismatches.

Features those vectors actually exercise (from `--cov`, summed over all of them):

| Area | Exercised |
|---|---|
| Texture formats | I4, I8, IA8, RGB565, RGBA8, CI4, CI8 (TLUT IA8) |
| Texture sampling | RAM and preloaded maps; nearest and bilinear; clamp and repeat |
| Indirect | indirect stages and dependent requests (Swiss) |
| PE | blend, dither, late z (PEZ, see below), EFB RGB8 and RGBA6, z texture, alpha tests that can kill |
| ISP | batches (gl2gears, cube_tex, fbo, unit), ordered prims, early z, z moved into the ISP by a trivial alpha test; all 8 z functions, with and without update (unit only); a batch split by a WMASK change (unit, RGBA6) |
| Late z | the pass and the fail path (the fail path only in the unit vectors: a PEZ prim behind part of a band) |
| Copies | XFB with a non-identity filter and clamps; texture copies of format 4 and 6; clears of whole tiles (pending) and of partial tiles; ZDEAD, with a full-EFB rect and with a rect off the tile edges (unit), so tiles only partly inside keep their z store |
| Other commands | peek, poke, PRELOAD, TLUT_LOAD, TEX_INVAL, EFB_RESET |

### 3.3 Verified only by the differential fuzz

`gx_model --fuzz n` runs random state through the model's unit and through the sw function, and compares:

| Model unit | Compared against |
|---|---|
| setup unit | `gx_prim_setup`, the whole record (planes cut to the widths of COMMANDS.md 6.8) |
| ISP row walker | `gx_px_edges`, `gx_px_in`, `gx_px_z`, in up to 3 tiles of the prim |
| TSP attribute unit | `gx_px_z`, `gx_px_color` at covered pixels, `gx_px_tc` at all 4 pixels of every quad with a covered one |
| the reciprocals | `gx_rcp_px`, `gx_rcp_su`, `gx_rcp_xf`, every mantissa |
| TEV | `tev_shade` with a sampler that makes texels from the coordinates, so those are compared too |
| fog factor | `gx_fog_factor` |
| texture unit | `tex_sample` |
| PE | `sw_pe_quad` with a shade hook |
| copy unit | `sw_copy`, plus guest RAM, the whole EFB and the copy ring, with random pending clears on the model side |

The fuzz draws random:

- for setup and planes: triangles from under a pixel to the whole 14-bit space, slivers, long triangles of nearly no area and the named worst
  cases of the width proofs, which need the last bit of each width, scissors and scissor offsets (an eighth of them
  with the box over su pixel 1364, so about 1.7% of the triangles are dropped by the scissor limit),
  full range z, equal and very different w, q of 1, equal or not, sizes up to 65536, and now and then a NaN, infinity,
  zero or denormal;
- for the texture unit: formats (including unknown ones), sizes (including non-power-of-2), wrap / filter /
  mip / LOD bias / min and max LOD, RAM addresses up to the end of RAM, TMEM addresses and TLUTs; random RAM
  and TMEM contents; random coordinates over a wide range of LODs; a small 2-way cache, so lines are evicted
  inside a quad;
- for the TEV: all registers, up to 16 stages and 4 indirect ones, coordinates over the whole 25 bits;
- for the fog factor: all registers, a and c near each other half of the time;
- for the PE: BP_BLEND, PE_CTRL format, constant alpha, scissor offset and all fog registers;
- for the copy unit: the copy registers.

It covers what the homebrew vectors do not:

- texture formats IA4, RGB5A3, CI14X2 and CMPR, TLUT formats RGB565 and RGB5A3;
- mirror wrap, non-power-of-2 repeat / mirror, linear and nearest mip;
- min LOD > max LOD, and levels outside RAM;
- logic ops, destination alpha, fog, EFB RGB565;
- every copy format (and the invalid ones of z), box filter, gamma, y scale, z source, y and red.

It found bugs that the vectors could not: the clamp order when min LOD > max LOD, and in `setup.cpp` a NaN texture
coordinate that became the largest value instead of 0 and an overflow when the q of a triangle differ by more than about
2^24. Both are fixed. With 8 seeds x 8000 rounds (1.77 million triangles, 550 million covered pixels counted once per
tile visit, 1.0 million TEV states, 4.1 million fog states) it reports 0 failures, and no operand that does not fit its multiplier.

Each width was also made one bit smaller, one at a time (54 changes, 2000 rounds each). The fuzz failed on every one.

### 3.4 Not verified, or simplified

- SPLIT segments (no vector has one; they are compared softly anyway).
- NOSHADE (z-only) prims, Z16 depth in the ISP, and more than 4 TEV stages: implemented, but in no vector. The ISP
  and PE z paths are a few lines each. Field masks are in `model_unit` only (fog prims with the early z bit and z off,
  z on, or late z).
- The ISP is not in the fuzz: its z functions, the batch key and ZDEAD are checked only by the unit vectors.
  Mutations of each z function (for example `<` to `<=`), of the WMASK batch-key term and of the ZDEAD x-extent
  check are each caught by `model_unit` (1-9 tile mismatches); the 16 program vectors catch none of them.
- Guest byte order: the model keeps guest RAM in guest order (GUEST_FWD = 1). The RTL must also do the
  GUEST_FWD = 0 reversal (COMMANDS.md 3.3). The model does not show it.
- Palette RAM is modelled as reads of the TMEM image. That is exact, because TMEM cannot change inside a
  segment, but it has no fill timing.
- The aperture's AUTOINC, the FENCE write-back and the IRQ are not modelled (no visible bits).
- The PE bounding box (BP 0x55/0x56, read at PE 0x10-0x16, `src/gc/gx/gx_bbox.h`) is not in the model and has no golden record. The field mode lod (BP 0x68 bit 0) is in the texture fuzz.
- EFB format 2 (RGB565_Z16) is not modelled the way the Wii stores it (docs/hw/GX_PIXEL.md, EFB formats): 3
  samples a pixel in a layout across tiles, the compressed z formats, multisampling, the 7 tap copy filter and the
  line pair clear. The model keeps one 565 color and the top 16 bits of z a pixel (`z & 0xFFFF00`, the measured z
  format 0 case only). The PE and copy fuzz leave format 2 out, and `--gx-golden` warns once when it records a format 2
  draw (its tiles won't match the model). Z copies (the z words through the color path) and the z test of a clear are modelled; a clear whose z
  function is not "always" writes its tiles directly instead of lazily.

## 4. Timing model

All clocks are core clocks (default 100 MHz). These parameters are first guesses, not measurements.

| Option | Default | Meaning |
|---|---|---|
| `--mhz` | 100 | core clock, for the ms figures only |
| (fixed) `isp_prim_clk` | 4 | ISP clocks per prim reference (fetch, edge setup) |
| (fixed) `isp_row_clk` | 1 | ISP clocks per pixel row of the prim's bbox inside the tile (32 lanes) |
| (fixed) `cut_clk` | 1 | cutter clocks per span of a closed batch |
| `--spanq` | 512 | span queue pixel credits |
| `--tev-par` | 4 | TEV stages per clock; a quad takes ceil(stages / tev_par) clocks in the TEV. The RTL is 1 at `LANES` 4, a half at its default `LANES` 2 (RTL.md 6.7) |
| (fixed) `tsp_pipe` | 8 | front end (attributes, addresses) to TEV latency |
| (fixed) `pe_lat` | 6 | PE latency (the late-z drain waits for it) |
| `--tex-kb`, `--tex-ways` | 32, 1 | texture cache, 32-byte lines (polly2 `main`: 32 KB direct-mapped) |
| `--tex-q` | 32 | texture queue depth in requests (one request per quad and TEV texture stage) |
| `--tex-out` | 4 | line fills in flight |
| (fixed) `tex_hit` | 2 | hit latency |
| `--ddr-lat` | 40 | DDR3 line read latency; then 4 clocks per 32-byte line on the 64-bit port |
| `--sdram-bpc` | 1.5 | SDRAM bytes per core clock for EFB tiles (16-bit at 100 MHz, 75% efficiency) |
| `--batch-max`, `--state-slots` | 32, 4 | COMMANDS.md 6.3, 6.1 |

How the clocks are counted:

- **SDRAM:** a single SDRAM timeline carries the tile loads and stores. The tile buffers ping-pong: tile k + 1
  loads into the buffer tile k - 1 stored from, while tile k renders. The ISP starts a tile when its load is
  done.
- **Span queue:** spans enter the queue when the ISP (ordered prims) or the cutter (batches) emits them. They
  wait for pixel credits.
- **TSP:** the front end takes 1 quad per clock. Each texture request takes a queue slot, which frees when the
  request D places earlier was consumed. Missing lines are issued as soon as their request is queued (the polly2
  walker sees the whole queue), limited by the fill slots and the port. Dependent (indirect) requests wait for
  the quad's indirect texels. Hits behind a miss are served, and results are delivered in order. The TEV
  consumes a quad when its texels are in.
- **PE:** takes 1 quad per clock. PEZ quads set the time the next ISP z access must wait for (the late-z drain).
- **Copies:** they stream the source rows out of SDRAM once and write the lines to DDR3. A copy takes the longer
  of the two.
- **Not modelled:**
  - DDR3 contention with the ARM and the scaler;
  - SDRAM bank, row and refresh effects (the texture study models those);
  - prim and state fetch latency (only their bytes are counted);
  - cache evictions caused by prefetching ahead.

## 5. Results (default parameters, 2 frames each, per frame)

"Engine only" is the same run with SDRAM made free (`--sdram-bpc 1000`). It shows the time the ISP, TSP,
textures and PE need on their own.

| Program | Clocks / frame (ms) | SDRAM MB / frame | DDR3 MB / frame | Texture line hit % | Engine only, ms | Engine only, DDR3 latency 120, ms | Engine only, queue 4 / 1 fill, ms |
|---|---|---|---|---|---|---|---|
| cube_tex | 4,099,429 (41.0) | 6.15 | 0.89 | 99.62 | 2.03 | 2.75 | 4.02 |
| fbo | 10,832,603 (108.3) | 16.25 | 4.27 | 97.23 | 10.45 | 21.69 | 31.27 |
| gl2gears | 7,764,252 (77.6) | 11.64 | 0.98 | 100.00 | 1.82 | 1.82 | 2.69 |
| 3D_Light1 | 1,477,460 (14.8) | 2.21 | 2.43 | 99.87 | 1.89 | 2.06 | 2.22 |
| 3D_sample2 | 1,367,439 (13.7) | 1.80 | 1.54 | 85.03 | 3.67 | 8.93 | 12.35 |
| 3D_sample3 | 1,876,752 (18.8) | 2.81 | 4.90 | 97.91 | 4.86 | 10.35 | 14.44 |
| 3D_CubedTileDemo | 2,758,934 (27.6) | 4.13 | 2.85 | 92.39 | 6.65 | 15.76 | 22.21 |
| unlimited3d | 3,643,345 (36.4) | 5.44 | 2.11 | 95.26 | 4.15 | 8.55 | 12.23 |
| Swiss | 2,870,757 (28.7) | 4.31 | 1.12 | 99.96 | 2.87 | 3.59 | 11.70 |
| 240p menu | 1,861,769 (18.6) | 2.83 | 0.42 | 99.98 | 0.80 | 0.81 | 1.20 |

The other demos (3D_Light2-4, 3D_sample1, 4 and 5) take 12.0-19.8 ms per frame by default, with 1.8-3.0 MB of
SDRAM traffic per frame.

### Findings

1. **SDRAM traffic for EFB tiles sets the frame time in every program**, with these parameters. The default
   clocks per frame are within 1.5% of SDRAM bytes / 1.5 for every program except 3D_sample2 (14% above;
   its textures miss the most). The engine alone needs 0.8-10 ms per frame. This
   supports the owner's expectation that the 16-bit SDRAM's bandwidth is the problem, here for frame buffer
   traffic even before any textures are put in SDRAM.
2. **The traffic comes from three places:**
   - each tile's colour and z, loaded and stored as 4 KB of 32-bit words each;
   - the XFB copy reading the whole EFB back once per frame;
   - programs that split a frame into many segments, which load and store the same tiles many times. In
     gl2gears, about 130 one-draw segments per frame make 11.6 MB per frame, 78 ms. In fbo, 3 segments per
     frame make 16 MB.
3. **Remedies, most effective first:**
   - keep tiles resident, or at least skip tiles a segment does not change;
   - an asynchronous fence, so syncs do not split segments (COMMANDS.md 15.5);
   - fuse the XFB copy into the last tile store (15.6);
   - packed 24-bit tile storage (15.7).

   cube_tex's XFB copies do not clear, so the lazy-clear load skip never triggers there.
4. **Texture latency matters once SDRAM is not the limit.**
   - In the texture-heavy demos (3D_sample2 and 3, CubedTileDemo, unlimited3d, fbo), a 120-clock DDR3 latency
     doubles the engine-only time.
   - A shallow queue (4 entries, 1 fill in flight) triples it.
   - Even with polly2's 32-deep queue and 4 fills in flight at 40 clocks of latency, the TSP waits for texels
     for a large part of the engine-only time in those programs: 3D_sample2 77%, CubedTileDemo 65%,
     3D_sample3 52%, fbo 50%, unlimited3d 39%, cube_tex 15%, Swiss 11%, under 5% elsewhere.
   - Hit rates of 32-byte lines in a 32 KB direct-mapped cache are 85-100%.
5. **Hidden surface removal inside batches is rare in these programs.**
   - Only opengx (cube_tex, fbo, gl2gears) and the unit vectors have batchable prims.
   - The grrlib demos all use alpha tests that can kill, or blending, so every prim is ordered.
   - cube_tex shades 10% fewer pixels than it rasterizes (344,986 of 382,771 per frame).
6. **State fetches are not small.** 3D_sample3 reads 1.35 MB of state per frame with 4 state slots, because the
   tiles alternate between many states. That is about as much as its prim records (1.4 MB) and more than its
   texture fills (0.87 MB). More slots, or a smaller TEX group, would help.

These numbers come from homebrew programs, which are lighter than commercial games. Treat them as a lower bound.

## 6. Deviations and limits

- The TEV computes each stage in full, one after the other. It has the RTL's widths and products but not its pipeline.
- The model runs each span through the TSP and PE as soon as it is emitted. The retirement order is the
  hardware's (the queue is in order), so the late-z drain and the batch rules are exact. The clocks are
  computed separately.
- Timing is per unit with simple rates. There is no cycle-by-cycle pipeline, and the parameters in section 4
  marked "(fixed)" are constants in `mdl_cfg_default`.
- The prefetch can issue a line fill a whole queue ahead. Lines evicted before use are not modelled; the
  functional cache fills in request order.
