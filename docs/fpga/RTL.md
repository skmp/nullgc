# r0 RTL: architecture, modules, budgets and flow (v0.1)

r0 is the first FPGA renderer of nullGC: a deferred, binned tile renderer for the DE10-Nano's Cyclone V
(5CSEBA6U23I7: 41,910 ALMs, 553 M10K, 112 DSP blocks, speed grade 7), standalone like polly2-rtl (no MiSTer
framework), at 100 MHz. This document splits it into modules that separate agents can build and test alone, gives
each a budget so that the whole core fits, and describes the shared flow (benches, synthesis, ledger).

Specs it builds on: [COMMANDS.md](COMMANDS.md) (commands, segments, ISP/TSP/PE section 6, widths 6.8 and 6.9,
textures 10, copies 7.3), [CACHES.md](CACHES.md) (r0 sizing from Rayman 3), [MODEL.md](MODEL.md) (the C model,
`fpga/model`), [SIM.md](SIM.md) (the Verilator bench), docs/hw/GX_PIXEL.md and GX_RASTER.md (the hardware rules).

Nothing here has run on a board or been through Quartus. Area and timing numbers come from yosys and
nextpnr-mistral with the calibration of section 9.

## 1. Decisions

- **Split** (CACHES.md 2): A9 core 1 does the FIFO, vertices, T&L, clip, triangle setup (1/16 px snapped edges)
  and bins into 32x32 tiles, writing the command ring in DDR3. The FPGA reads the ring on the 128-bit F2SDRAM port
  (Avalon-MM) and renders a tile at a time: ISP -> spans -> TSP -> PE into on-chip ping-pong tile buffers, then
  stores tiles and does the EFB copies.
- **Exact back end.** Every FPGA unit gives the bits of its C model function (`fpga/model`) for the same inputs.
  The A9 front end need not be exact. Caches and buffers are r0 quality: fast, small, good enough, not GameCube
  exact (CACHES.md 1). Known r0 limits: CI14X2 (needs 16K TLUT entries), EFB format 2 as MODEL.md 3.4.
- **Rate** (CACHES.md 10): 2 px/clk with a sampler a pipe, plus a 4 px/clk flat path (quads without a texture
  stage). The back end (TEV, fog, PE) is quad wide (4 lanes, a quad a clock), the texture front end 2 pixels a
  clock. Lane counts are parameters; the defaults fit.
- **Products.** 8-bit-ish products (TEV, bilinear, mip, fog, blend, the texel address, indirect matrices) go in
  ALM logic, never in DSP blocks (about 23 ALMs for 8x8 in Quartus, and it routes better). DSP blocks only for
  the texture divide (perspective) and the plane start products. Section 3.6 says how the RTL marks them.
- **Fit.** Every module has an ALM / M10K / DSP budget (section 5). The sum with the board reserve stays at or
  under 85% of the ALMs and within the M10K and DSP blocks. `fpga/synth/ledger.py` checks it.
- **polly2-rtl** (the owner's MIT code) is the model for structure: its record fetcher, raster lanes, tag buffer,
  span cutter, texture queue and tile buffers. Where a file derives from it, it says `after polly2-rtl <path>`.

## 2. Block diagram

    HPS: A9 core 1 writes the ring (setup packets, tile lists, BP state) in DDR3 ----------------------------+
                                                                                                             |
    F2SDRAM 128-bit Avalon-MM, 100 MHz                                                                       |
      |                                                                                                      |
    [mem] DDR3 arbiter: ring / prim / state reads (cp), texture line fills (tex_l1), tile load / store (pe),  |
      |   copy writes (copy), VI scan out (board)                                                            |
      |                                                                                                      |
    [cp] ring -> commands -> segments -> tile sequencer -> tile lists -> prim refs <-----------------------+
      |   setup store (prim records, 64 slots)       state store (4 slots, BP words broadcast to the units)
      |   per tile state (pending clears, ZDEAD)     tile load / store requests
      v
    [isp_raster] prim (tile x bbox) -> 4x2 pixel blocks a clock: coverage + z
      v
    [isp_hsr] depth test / update (z port of the tile buffer), field mask, fog coverage, tag buffer (batches),
      |       cutter, late-z drain -> span items (COMMANDS.md 6.5)
      v
    [tsp_att] span -> quads; z, colours (a quad a clock); texcoords with the divide (2 px a clock); fog z
      |  quads (z, colours, masks) ------------------------------------------> quad FIFO --+
      |  texcoords of each quad -----> [tex_addr] fetch plan -> requests, lod, level,       |
      |                                  wrap, texel lines (2 pipes, 4 taps each)           |
      |                                     v                                              |
      |                               [tex_l1] 32 KB 2-way, 8 banks, miss queue -> [mem]    |
      |                                     v                                              |
      |                               [tex_filt] decode, TLUT, bilinear, trilinear          |
      |                                     v texels, in request order                     v
      |                               [tev] 4 lanes, a stage a clock, indirect (dependent requests back to
      |                                     tex_addr), z texture, alpha test
      |                                     v
      |                               [fog] factor, a quad a clock
      |                                     v
      +------------------------------> [pe] 4 lanes: late z, fog blend, blend / logic, dst alpha, dither, format,
                                            WMASK -> tile buffers (2, ping-pong; colour 4 banks, z 8 banks)
                                            tile load / store <-> [mem];  z port <-> isp_hsr
    [copy] EFB -> XFB / texture from the stored tiles, clears (COMMANDS.md 7.3, 9.2) <-> [mem]
    [board] HPS LW bridge registers, IRQ, VI scan out (HDMI), audio, clocks (polly2-de10nano)

## 3. Conventions

### 3.1 Clock and reset

One clock, `clk`, 100 MHz, for the whole renderer (the F2SDRAM port runs on it too, as polly2's `clk_100m`).
`rst` is synchronous and active high. Only control state is reset; data paths are not.

### 3.2 Streams

A stream `x` is `x_v` (valid), `x_rdy` (ready) and its payload `x_*`. A word moves when `x_v && x_rdy` at a clock
edge.

- `x_v` and the payload never depend combinationally on `x_rdy`. A word offered stays, unchanged, until taken.
- `x_rdy` may depend on `x_v`, but a module's `rdy` outputs should come from flops (`crl_skid`), so that no ready
  path crosses more than one module.
- Flags ride on words (polly2 r8): first / last of a prim, end of tile, and so on. There are no side-band pulses
  between modules.
- Fixed-latency ports (the RAM-like ones: the setup store, the z port, the texture banks) have no handshake: a
  read issued at clock t returns at t + L, L a parameter.

### 3.3 Names, files, style

- Modules are `crl_<key>_<part>`, files `fpga/rtl/<key>/<module>.sv`, one module a file, the top `crl_<key>`.
  Shared pieces are in `fpga/rtl/common/` (`crl_fifo`, `crl_skid`, `crl_sdp`); a module branch adds files only
  in its own directory.
- Types shared inside a module go into `fpga/rtl/<key>/crl_<key>_pkg.sv`. Packed structs and packages are fine
  (sv2v and Verilator take them); interfaces are not used.
- Lanes and depths are parameters with the r0 defaults (`PX`, `DIV`, `PIPES`, `LANES`, ...).
- Style: as `crl_tpe.sv` and `crl_pe.sv`: terse, lowercase, a header comment that says what the module is, which
  model function it matches, its latency and what it derives from.
- Lint: `verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM` must be clean (the `<key>_lint` ctest).

### 3.4 Memories

- RAMs that must be M10K are written in `crl_sdp`'s shape (registered read, one read and one write port) or as
  true dual port with registered reads. The M10K widths are 1, 2, 5, 10, 20, 40 bits at 8K .. 256 deep: size
  banks to them.
- Small, shallow memories (FIFOs of 16-32 words) go to MLAB or registers.
- A read in the clock of a write to the same word returns the old word. Forward in the module when it matters.

### 3.5 Pipelines

- Target: at most 8 LUT levels a stage by `depth.py` and an nextpnr-mistral fmax of at least 75 MHz (section 9:
  the polly2 stages that closed 108-125 MHz in Quartus have 7-11 levels and 70-86 MHz in nextpnr-mistral).
- A random stall on any stream, anywhere, must never change a bit (polly2-rtl's tb rule).

### 3.6 Products

- A module with products that must use DSP blocks is marked `(* multstyle = "dsp" *)` and holds only those
  products (for example `crl_tsp_att_div`). The synthesis flow turns every other product into logic (`booth`),
  and Quartus does the same for modules marked `(* multstyle = "logic" *)`: every other module with a product
  carries that mark.
- Register a DSP product's inputs and output (Quartus folds them into the block).

## 4. Interfaces between units

Widths are those of COMMANDS.md 6.8 / 6.9; where this says "as the model", the bits are those of the named model
structure. A unit's bench drives these ports from C, so they are the contract between the parallel branches.

### 4.1 Setup store read port (cp -> isp_raster, tsp_att)

The prim records of COMMANDS.md 5.4 are `gx_prim` words (`GX_PRIM_W_*` in `src/gc/gx/setup/setup.h`). A reader
asks for 4 aligned words a clock:

| Port | Dir | Bits | What |
|---|---|---|---|
| `pr_re` | out | 1 | read |
| `pr_slot` | out | 6 | setup slot (`SETUP_SLOTS` 64) |
| `pr_q` | out | 6 | word quad: words 4 q .. 4 q + 3 of the record |
| `pr_d` | in | 128 | the 4 words, `PR_LAT` (default 2) clocks after `pr_re` |

### 4.2 State port (cp -> every unit with state)

The cp loads a state slot by broadcasting the BP words of the slot's groups (COMMANDS.md 5.5); each unit keeps
the registers it needs for each of the `STATE_SLOTS` (4) slots, decoded or raw:

| Port | Bits | What |
|---|---|---|
| `bp_v` | 1 | a BP word |
| `bp_slot` | 2 | the state slot |
| `bp_d` | 32 | address << 24 \| value, as crl_tpe's BP op; 0xE0-0xE7 carry bit 23 (konst or colour register) |
| `st_isp`, `st_wmask` | 32, 24 | the state header's ISP word and WMASK (COMMANDS.md 5.5), with `bp_v` and a header flag `bp_h` |

Every prim or span word carries its state slot (`slot` 2 bits). A unit's bench writes a random `gx_snap`'s words
through this port and runs the model's setup (`mdl_tex_setup`, `mdl_tev_setup`, `mdl_pe_setup`, `gx_fog_setup`)
on the same snapshot.

### 4.3 Block stream (isp_raster -> isp_hsr)

One 4x2 block a word: pixels x = 4 bx + (i & 3), y = 2 r + (i >> 2), i = 0..7 (two quads side by side).

| Field | Bits | What |
|---|---|---|
| `prim` | 6 | setup slot |
| `slot` | 2 | state slot |
| `r`, `bx` | 4, 3 | quad row, block column in the tile |
| `m` | 8 | inside the 3 edges and the bbox (`mdl_walk_row` with the bbox applied) |
| `z` | 8 x 24 | `mdl_walk_row`'s z of each pixel (clamped), whether covered or not |
| `first`, `last` | 1, 1 | first / last block of the prim in this tile; a prim with no pixel sends one word with `m` 0 and both set |
| `eot` | 1 | end of the tile's list (on a word of its own, `m` 0) |

### 4.4 Span stream (isp_hsr -> tsp_att)

COMMANDS.md 6.5's span item (142 bits) plus `slot` (2). Spans come in the order the PE must apply them.

### 4.5 Z port (isp_hsr <-> pe's tile buffer)

The render buffer's z plane in 8 banks by (x & 3, y & 1), 128 words of 24 bits each, so a 4x2 block is one word
in every bank:

| Port | Bits | What |
|---|---|---|
| `zr_re`, `zr_a` | 1, 7 | read block a = r * 8 + bx |
| `zr_d` | 8 x 24 | `ZR_LAT` (default 1) clocks later |
| `zw_m`, `zw_a`, `zw_d` | 8, 7, 8 x 24 | write the pixels of `zw_m` |

isp_hsr forwards its own writes (a read issued while a write to the same block is in flight). The late-z drain
(COMMANDS.md 6.4) guarantees that isp_hsr and the PE never use the z plane in the same clock; the PE grants the
port to isp_hsr only while no PEZ span of the tile is outstanding (`pez_busy` from the PE).

### 4.6 Quad stream (tsp_att -> tev, fog, pe)

A quad a word, as the model's `gx_quad` after `mdl_att_quad`, without the texcoords:

| Field | Bits | What |
|---|---|---|
| `prim`, `slot` | 6, 2 | |
| `qx`, `r` | 4, 4 | quad (qx, r) of the tile; x and y come from the tile origin (`tile` 9 bits) |
| `m`, `fm` | 4, 4 | the span's mask, the fog coverage (COMMANDS.md 6.6) |
| `pez`, `eot`, `last_prim` | 1 each | span flags |
| `z` | 4 x 24 | |
| `zf` | 6 x 24 | `gx_fz_set`'s six values (`gx_fog_z` picks one in the fog unit) |
| `clr` | 2 x 4 x 4 x 8 | colour channels as the model (0-255) |
| `nreq` | 5 | the quad's texture requests (the tev's fetch plan): 0 is a flat quad |

### 4.7 Texture streams

- **Coordinates** (tsp_att -> tex_addr): a word a (quad, texcoord): `tc` 4 x 2 x 25 (s17.7, `gx_quad.tc`), the
  coordinate index (3), `last` (the quad's last coordinate), `prim`, `slot`, `m`.
- **Requests** (tex_addr inside; dependent ones from tev): map (3), `st` 4 x 2 x 25, `mask` 4, `dep` 1.
- **Taps** (tex_addr -> tex_l1): a word a pixel of a pipe: up to 8 taps (bilinear 4, trilinear 8 over two
  words), each a line address (`tm`, 26-bit pa or tmem offset >> 5), the second line for RGBA8, the texel's block
  place (`n`, `bx`, `by`), plus the pixel's filter weights (`fu`, `fv` 6 bits, mip `f` 5 bits) and format.
  `mdl_taddr` and `mdl_tex_pick` are the model.
- **Texel groups** (tex_l1 -> tex_filt): the 8-byte aligned group of the line that holds each tap's texel (two
  for RGBA8), in tap order, with the tap's fields passed through. 8 bytes cover every format (CMPR's sub-block,
  the 4-bit formats' TMEM nibble groups).
- **Texels** (tex_filt -> tev): a word a request: 4 pixels x r g b a 8 bits (`mdl_tex_sample`'s out), in request
  order; `dep` texels on their own port.

### 4.8 PE input (tev + fog -> pe)

A quad a word: `prim`, `slot`, `qx`, `r`, the mask after the alpha test, colours 4 x 32 (r low), z 4 x 24 (after
z texturing), the fog factor (9 bits, 0..256, 0 without fog), `pez`, `eot`. The PE does the rest
(`mdl_tsp_span`'s late-z part and `mdl_pe_px`).

### 4.9 Tile buffer and memory ports (pe <-> mem, copy)

The PE owns the two tile buffers. The other buffer's port: `tb_*` 128 bits (4 words) a clock, read for the store
and written for the load, plus a clear of either plane to a value (pending clears, COMMANDS.md 9.2). Memory
masters to `mem` are Avalon-MM-like: `m_rd`, `m_wr`, `m_a` (byte address, 32), `m_n` (burst, 16-byte beats),
`m_wd` 128, `m_be` 16, `m_wait`; `m_rv`, `m_rd_d` 128 in order.

## 5. Modules and budgets

ALMs are the flow's estimate (section 9), which over-counts Quartus: polly2-rtl `main` comes to 45.7k by the same
count and fits the device in Quartus. Budgets are in the estimate's units, so the total below is conservative.

| Key | Wave | ALM | M10K | DSP | What |
|---|---|---|---|---|---|
| isp_raster | 1 | 1,500 | 0 | 5 | edges and z of a 4x2 block a clock; the start products |
| isp_hsr | 1 | 2,600 | 20 | 0 | depth test, field mask, tag buffer, batches, cutter, spans |
| tsp_att | 1 | 4,200 | 8 | 12 | span -> quads, z / colours / texcoords, the divide |
| tex_addr | 1 | 2,100 | 0 | 0 | fetch plan, lod, level, wrap, texel lines |
| tex_l1 | 1 | 2,600 | 44 | 0 | 32 KB 2-way, 8 banks, tags, miss queue, line fills |
| tex_filt | 1 | 3,400 | 34 | 0 | decode, TLUT (4 copies), bilinear, trilinear |
| tev | 1 | 3,800 | 2 | 0 | 4 lanes, a stage a clock, indirect, z texture, alpha test |
| pe | 1 | 5,100 | 24 | 0 | 4 lanes, late z, blend, dither, format, the two tile buffers |
| fog | 2 | 700 | 1 | 0 | the fog factor, a quad a clock |
| copy | 2 | 2,000 | 4 | 0 | EFB copies, clears |
| cp | 2 | 3,000 | 22 | 0 | ring, segments, tile sequencer, setup and state stores, per tile state |
| mem | 2 | 1,000 | 8 | 0 | DDR3 arbiter, Avalon masters, tile load / store |
| board | 2 | 3,500 | 16 | 0 | reserve: HPS bridges, IRQ, VI scan out, audio, registers |
| **total** | | **35,500** | **183** | **17** | **84.7%** of 41,910 ALMs, 33% of the M10K, 15% of the DSP blocks |

- The board reserve is from polly2-rtl `main`'s own: `spg` (scan out) 2,172, `audio_i2s` 1,926 (its 2048-word
  FIFO went to MLAB in yosys; 8 M10K in Quartus), the F2SDRAM terminator 91 (`fpga/synth/results/cal/`).
- M10K by use: tile buffers 24 (colour 2 x 4 banks of 256 x 24, z 2 x 8 banks of 128 x 24), texture L1 32 + tags
  8 + queues 4, TLUT 32, tag buffers 16 + span queue 4, plane store 8, setup store 10, state store 4, ring
  prefetch 4, per-tile state 1, copy ring 2 + gamma 1 + line 1, fog ROMs 1, DDR3 FIFOs 8, VI and audio 16.
- DSP: the ISP start products (5), the TSP start products and two divides a clock (12) (COMMANDS.md 6.8).
- `fpga/synth/budget.txt` holds this table; `docs/fpga/AREA.md` is the ledger with the measured numbers.

## 6. Module specs

Each wave 1 module is built and tested alone on its own branch (`skmp/rtl-r0-<key>` off `skmp/rtl-r0`). For each:
ports beyond section 4, parameters, latency, the model function it must equal, the tests and when it is done.

Common done criteria for every module:

1. lint clean (`<key>_lint`);
2. a lockstep bench (`fpga/sim/<key>/`, section 7) with 0 failures over its ctest (`--iters` large enough for
   a few seconds), with random stalls on every stream, and the planted-bug check of section 7.3;
3. `fpga/synth/synth.sh --pnr --save <key> crl_<key> ...` committed: within budget, at most 8 levels (or the
   critical path explained in the commit), routed by nextpnr-mistral;
4. a section in this file or a `fpga/rtl/<key>/README` paragraph: what it does, latency, what is not done;
5. no change to shared files beyond section 11's rules; `scripts/format_check.sh` clean.

### 6.1 isp_raster (wave 1)

The ISP's walker: for prim p in tile T, the coverage and z of every 4x2 block of bbox(p) x T, a block a clock.

- **Model:** `mdl_walk_start`, `mdl_walk_row`, `mdl_walk_next` (`mdl_pl.cpp`), which equal `gx_px_edges`,
  `gx_px_in` and `gx_px_z`; the bbox cut of `mdl_isp_prim` (x0 .. x1, y0 .. y1 against the tile).
- **In:** prim refs `pf_v/rdy`, `pf_prim` (6), `pf_slot` (2), `pf_tile` (9: tx 5, ty 4), `pf_eot`; the setup
  store port (4.1): words 0-21 (bbox, edges, deltas, bias, flags, z plane).
- **Out:** the block stream (4.3).
- **How:** fetch the record words (6 clocks at 4 words a clock), double buffered so the next prim's fetch and
  start overlap this prim's walk. Start: the two edge products (16 x 11 signed, `p->dx[k] / 12 * ox`) and the z
  plane start (`pl_start`, `mulw` of 43 bits by 11) in a `(* multstyle = "dsp" *)` module, a few pipelined
  clocks. Walk: per block, the 3 edges at 8 pixels are base + {0..3} dx + {0, 1} dy (adders, 26 bits,
  sign = outside), z of the 8 pixels from the quad values and `pl_ofs` offsets (43-bit adders, then
  `gx_z_clamp`). Step blocks left to right inside the bbox, quad rows top to bottom. Blocks with `m` 0 may be
  skipped, but a prim always sends its `last`.
- **Params:** none beyond `PR_LAT`. **Latency:** first block at most 12 clocks after the ref when the record is
  not prefetched; then a block a clock; at most 2 idle clocks between prims of one tile.
- **Budget:** 1,500 ALM, 0 M10K, 5 DSP.
- **Tests:** random prims from `mdl_fuzz`'s triangle generator (`mdl_su_prim` on random triangles, slivers,
  huge ones, bias cases) binned to their tiles; for every block, `m` and the 8 z against `mdl_walk_row` (bbox
  applied); uncovered pixels' z compared too (it is a plane value). Plus golden vectors: the prims of every tile
  of `sim_unit.ngv` and two program vectors through the hook `tile_begin` (`m->prims`).
- **polly2:** `isp/isp_primitive_iterator_pf.sv` (prefetching prim iterator, quads), `isp/isp_raster_line.sv`
  (lanes of edge tests). polly2 walks floats; r0 walks the 6.8 integers.

### 6.2 isp_hsr (wave 1)

Hidden surface removal of the ISP: depth test and update, field mask, fog coverage, the batch tag buffer, the
batch rules, the cutter and the span queue.

- **Model:** `mdl_isp_prim`'s per pixel part and its batch path, `close_batch`, `emit`, `mdl_isp_tile_begin` /
  `mdl_isp_tile_end` / `mdl_isp_flush` (`mdl_isp.cpp`); COMMANDS.md 6.2-6.5.
- **In:** the block stream (4.3); the state port for `st_isp` (ISPZ, Z16, ZUPD, ZFUNC, LINES, EARLY, BATCH,
  NOSHADE, PEZ, FMT) and `st_wmask` (the batch key); `pez_busy` from the PE.
- **Out:** the span stream (4.4); the z port (4.5).
- **How:** z: read the block's 8 words, compare 8 lanes (`mdl_ztest` with z16 masking), write the passing,
  field-masked lanes when ZUPD; forward a block written in the previous clocks. The fog coverage `frows` as the
  model (covered, and through the z test only with EARLY). Ordered prims: collect the prim's quad-row masks
  (16 x 64 bits), close the open batch first, then emit the prim's spans, one a clock. Batch prims: write tag
  (prim) and the 4 fog bits of the winner's quad into the tag buffer (banked like the z plane), valid bits in
  flops; a batch closes on the rules of 6.3 (key FMT / WMASK, `BATCH_MAX`, an ordered prim, end of tile). Tag
  buffer double buffered: the cutter reads the closed one (row by row, a span per distinct prim in a row) while
  the next batch fills the other. Span queue with pixel credits (`SPANQ_PX` 512). The late-z drain: before the
  first z access of an ISPZ prim, wait for `pez_busy` low.
- **Params:** `BATCH_MAX` 32, `SPANQ_PX` 512, `ZR_LAT` 1. **Latency:** a block a clock in; a span a clock out.
- **Budget:** 2,600 ALM, 20 M10K (tag buffers 2 x 8 banks, span queue 4), 0 DSP.
- **Tests:** a bench that runs the model's ISP on a tile (`m->prims`, `m->tb_z`, `mdl_isp_tile_begin`,
  `mdl_isp_prim`, `mdl_isp_tile_end`) with the new `span` hook (`mdl_hooks::span`, which takes the spans and
  keeps the TSP from running) and feeds the DUT the model's blocks (from `mdl_walk_*`); compare every span
  (prim, row, mask, fog bits, flags, order) and the z plane at the end of the tile. Random tiles: random ISP
  words (every z function, z16, update on / off, field masks, early, batch, noshade, pez), random WMASK / FMT
  changes, up to 64 prims. Golden: `sim_unit.ngv` (the only vector with every z function, MODEL.md 3.4) tile by
  tile. Planted bugs to catch: `<` as `<=`, the WMASK key term, the field mask.
- **polly2:** `buffers/taginvw_tile_buffer.sv` (tags with invalidate), `isp/isp_depth_cmp_lp.sv` (lanes of
  depth compare), `spanner/spanner_v2.sv` (span cutting), r8's pixel credits and flags on items.

### 6.3 tsp_att (wave 1)

The TSP's front: span -> quads, the attributes of every quad, texcoords with the divide.

- **Model:** `mdl_att_start`, `mdl_att_quad`, `mdl_rcp21` (`mdl_pl.cpp`), the quad walk of `mdl_tsp_span`
  (quads with a mask bit, qx order), `gx_fz_set` for `zf`.
- **In:** the span stream (4.4); the setup store port (4.1): z, colour, tk and texcoord plane words of the prim
  (only for prims that emit spans, COMMANDS.md 6.1); the prim's flags (NCOL, NTEX, TC0, TCA).
- **Out:** the quad stream (4.6) at a quad a clock; the coordinate stream (4.7), a (quad, coordinate) word every
  4 / `DIV` clocks.
- **How:** at a prim's first span in a tile, `pl_start` / `pl_ofs` / `pl_ofs_t` for every plane (products in a
  `(* multstyle = "dsp" *)` start unit, shared over several clocks, double buffered against the previous prim).
  Started planes (value, steps, 4 offsets; z 46, colour 30, texcoord 47 bits) in a plane store (M10K / MLAB).
  Per quad: `pl_quad` and `pl_px` adders, the clamps. Texcoords: per pixel the 60-bit uncovered value from a
  covered one (`pl_px` with `c0`), `>> 14`, the leading one, `mdl_rcp21` (32 x 12 table, an 8 x 7, an 18 x 13
  and a 13 x 13 product), `mul_sr` (27 x 21, the second pass for slivers: one more clock), the shift and
  `gx_tc_wrap`; `gx_tc_aff` for TCA coordinates. Flat prims (no texcoord) run at a quad a clock.
- **Params:** `DIV` 2 (divides a clock, pixels of one coordinate), `NCOL` 2, `NTC` 8.
  **Latency:** quads within 8 clocks of their span; the divide pipeline about 8.
- **Budget:** 4,200 ALM, 8 M10K, 12 DSP (start 4-6, divides 2 x 3.5).
- **Tests:** random prims (the fuzz generator: perspective, q != 1, slivers that need the second pass, TC0,
  TCA, 0-2 colours, 0-8 coordinates) and random spans over them; every quad's z, zf, clr and tc of all 4 pixels
  against `mdl_att_quad`. The fuzz's `mdl_ms.div` counts show the second pass is reached. Golden: spans taken
  from the model with the `span` hook on the program vectors.
- **polly2:** `setup/tsp_setup_stream.sv` (plane setup streamed), `tsp/stage_interp.sv` and
  `tsp/span_expander.sv`, `fp/fp_rcp_fast.sv` (the reciprocal; r0's is the integer `mdl_rcp21`).

### 6.4 tex_addr (wave 1)

Texture requests and addresses: the fetch plan, the quad's LOD, filter and levels, wrap, texel line addresses.

- **Model:** `tev_fetch_plan` (`src/gc/gx/tev`) for the request order; `mdl_tex_setup` (map state from the TEX
  BP group, the level table); `mdl_tex_lod`, `mdl_tex_pick`, `mdl_tex_wrap`, `mdl_tex_wrap1`,
  `mdl_tex_lin_pos`, `mdl_tex_lin_next`, `mdl_tex_addr` (`mdl_unit.h`).
- **In:** the coordinate stream (4.7); dependent requests from tev (priority); the state port (TEX group, TEV
  order / TREF / indirect registers for the plan); credits from tev (texel FIFO space).
- **Out:** taps (4.7), 2 pipes, a pixel a pipe a clock; a request's 4 pixels go 2 and 2.
- **How:** buffer a quad's coordinates, walk the plan: every non-dependent request (map, coordinate) goes out in
  plan order, each against a credit; a dependent one comes back from the TEV with its coordinates. Per request:
  LOD (differences 26 bits, rho, leading one, bias, clamp; no product), pick. Per pixel and tap: `lin_pos` /
  `lin_next`, wrap (11 bits, the + 1 before the saturation), `mdl_tex_addr` (block index: one 8 x 9 product in
  logic for sizes that are not 2^n). Map state per state slot: the level table (11 levels of a b w h p per map)
  built when the slot loads, in registers or MLAB.
- **Params:** `PIPES` 2. **Latency:** about 6 clocks request to first tap.
- **Budget:** 2,100 ALM, 0 M10K, 0 DSP.
- **Tests:** random maps from random TEX words (as `mdl_fuzz`'s texture rounds: every format, sizes including
  non-2^n, wraps, filters, mips, LOD bias, min > max, levels outside RAM, TMEM maps) and random quads of
  coordinates over a wide range of LODs; every tap (line address, second line, n, bx, by, weights, level) and the
  pick against the functions above. Random TEV plans (indirect stages, dependent ones) against
  `tev_fetch_plan`'s order.
- **polly2:** `tsp/tex/tex_addr_pp.sv`, `tex_uvmap.sv`, `tsp_miplevel.sv`, `tex_add_mip.sv`.

### 6.5 tex_l1 (wave 1)

The texture L1: 32 KB, 2-way, 32-byte lines, 8 banks (line address bits 0-2), tags, the miss queue, line fills
from DDR3. Not GameCube exact (CACHES.md 6); the data it returns must equal memory.

- **Model:** the data of `line_rd` (the 32 bytes of guest RAM or of the TMEM image in DDR3, COMMANDS.md 10.1);
  the model's cache (`--tex-kb 32 --tex-ways 2`) for hit rates to compare against, not bits.
- **In:** taps (4.7); invalidate (`inv_v`, `inv_kind` as `mdl_tc_drop`: RAM lines, TMEM lines, all, a range);
  the memory master (4.9) for fills.
- **Out:** texel groups (4.7), in tap order.
- **How:** banks of 512 x 64 bits (4 M10K each, 32 in all), a tap reads the 8-byte group of its line, taps
  that read one group share the read; tags banked with the data. A lookahead queue (polly2 `tex_fetch4_ob`):
  requests enter, their missing lines are issued at once (up to `NFILL` in flight), hits behind a miss are
  read, results leave in order. Fills are 2 beats of 128 bits. Replacement: LRU or not-recently-used per set.
  Guest byte order (COMMANDS.md 3.3, GUEST_FWD): the line is stored as in DDR3; the RTL's byte swap, if any, is
  in tex_filt.
- **Params:** `KB` 32, `WAYS` 2, `BANKS` 8, `NFILL` 4, `QD` 32. **Latency:** hits about 4 clocks; a full rate
  of 2 pixels (8 taps) a clock without bank conflicts.
- **Budget:** 2,600 ALM, 44 M10K (data 32, tags 8, queues 4), 0 DSP.
- **Tests:** a bench with a C DDR3 model (random latency 20-200 clocks, random wait states) over a random image;
  random tap streams (a sliding footprint, random strides, RGBA8 pairs, TMEM taps) and random invalidates;
  every group against memory, order kept, no deadlock with the queue full, `NFILL` respected. Hit rate on a tap
  trace recorded from the model on `sim_cube_tex.ngv` within a few % of the model's 2-way 32 KB cache.
- **polly2:** `tsp/tex/tex_cache_4p_1c.sv`, `tex_fetch4_ob.sv` (the walker over a request queue), `tex_mem.sv`.

### 6.6 tex_filt (wave 1)

Texel decode and filtering: every format, the TLUT, bilinear and trilinear.

- **Model:** `mdl_tex_dec` (`mdl_unit.h`; formats I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CI4, CI8, CMPR; TLUT
  formats 0-3; the TMEM nibble order `line_4b`), `mdl_tex_lerp`, `mdl_tex_texel`, `mdl_tex_sample`'s mip blend.
- **In:** texel groups (4.7); the TLUT write port (`tl_we`, `tl_a` 12, `tl_d` 16, from the cp's TLUT_LOAD);
  the state port (TLUT format and base per map).
- **Out:** texels (4.7), a request's 4 pixels per word.
- **How:** decode each tap (8 taps a clock), CI through the TLUT (4096 x 16, `TLUT_COPIES` 4 copies of true dual
  port: 8 reads a clock), lerps `a + ((b - a) f >> 6)` in logic (9 x 6), trilinear `>> 5`; per pixel then per
  request. CI14X2 is not supported (r0, CACHES.md 7): its texels are 0 and the bench skips it.
- **Params:** `PIPES` 2, `TLUT_COPIES` 4. **Latency:** about 5.
- **Budget:** 3,400 ALM, 34 M10K (TLUT 32), 0 DSP.
- **Tests:** random groups and maps (every format, TLUT format and content, TMEM maps) and random weights;
  every texel against `mdl_tex_dec`, every pixel against `mdl_tex_texel` and the mip blend.
- **polly2:** `tsp/tex/tex_decode.sv`, `tex_filter.sv` (the bilinear, calibrated in section 9).

### 6.7 tev (wave 1)

The TEV: indirect stages, 16 stages, konst and swap, z texture, alpha test, for 4 pixels.

- **Model:** `mdl_tev_setup`, `mdl_tev_shade` (`mdl_tev.cpp`), with the bench's sampler (texels from the
  coordinates, as `mdl_fuzz`'s TEV rounds).
- **In:** the quad stream (4.6) through a quad FIFO; texels (4.7) in request order and the dependent port; the
  state port (TEV, indirect, konst, alpha test, z texture groups).
- **Out:** dependent requests (to tex_addr); the PE input (4.8) without the fog factor, plus `zf` for fog.
- **How:** 4 lanes, one stage a clock (a quad takes `max(1, stages)` clocks); the colour registers per quad in
  flight; products in logic (`(* multstyle = "logic" *)`: the lerp 8 x 8, the indirect matrix 11 x 9). Credits
  to tex_addr: the texel FIFO's free words, with one reserved for dependent requests so the dependent return
  never waits behind a full FIFO. Indirect stages may run at a lower rate (r0).
- **Params:** `LANES` 4, `QFIFO` 64 (quads waiting for texels: covers the miss latency).
- **Budget:** 3,800 ALM, 2 M10K, 0 DSP.
- **Tests:** random TEV states (all registers, 1-16 stages, 0-4 indirect stages, z texture, alpha tests) and
  random quads, against `mdl_tev_shade` (colour, z, zf, mask); texels arrive with random delays; dependent
  requests' coordinates compared too.
- **polly2:** `tsp/color_combiner.sv` (calibrated in section 9), `tsp/tsp_shade_v2_pp.sv` (the shade pipeline
  with a skid buffer).

### 6.8 pe (wave 1)

The PE at r0 lanes and the tile buffers: late z, fog blend, blend / logic, destination alpha, dither, format,
WMASK; the two ping-pong tile buffers with their load, store and clear.

- **Model:** `mdl_pe_px`, `mdl_pe_setup` (`mdl_tsp.cpp`), the late-z part of `mdl_tsp_span`, `mdl_efb_dec` /
  `mdl_efb_enc`; the existing `crl_pe` is the one-pixel reference RTL (combinational, 29 MHz in section 9).
- **In:** the PE input (4.8); the state port (PE group, WMASK); the tile sequencer's commands (begin tile with
  pending clears, swap, store) from the cp.
- **Out:** the z port to isp_hsr (4.5) and `pez_busy`; the other buffer's load / store port (4.9).
- **How:** 4 lanes (a quad a clock), split into at least 3 stages (decode / factors, products, sums and encode);
  a read-modify-write of the colour (and z for PEZ) with forwarding over every stage in flight (polly2 r8 P10),
  so back-to-back quads on one pixel never stall. Colour plane in 4 banks by (x & 1, y & 1), z in 8 banks by
  (x & 3, y & 1) (4.5). Clears at bank width. Products in logic.
- **Params:** `LANES` 4. **Latency:** about 5; a quad a clock.
- **Budget:** 5,100 ALM, 24 M10K, 0 DSP.
- **Tests:** the existing `crl_sim` flow with this DUT behind the hooks (`tile_begin`, `pe_px`, `tile_end`, and
  `isp_z` through the z port): `sim_unit` and the program vectors, 0 mismatches; a fuzz like `sim_fuzz` with
  quads (random states and quads against `mdl_pe_px`, many quads on one pixel back to back, random stalls), and
  SIM.md 4's planted bugs.
- **polly2:** `tsp/tsp_blend.sv` (2-stage blend, 125 MHz in Quartus), `buffers/color_tile_buffer.sv`,
  `peel_tile_buffer.sv`; r8's P10 forward.

### 6.9 Wave 2

Built after wave 1, on the interfaces above. One line each; their specs come with wave 2.

- **fog:** `mdl_fog_factor` (`gx_fog_setup` state, `gx_fog_z` picks `zf`), a quad a clock; the 256 x 16
  reciprocal ROM and the curve table in one M10K; products 12 x 13 and smaller in logic. Smallest; first.
- **copy:** `mdl_copy`: EFB -> XFB / texture through the 2 KB ring, filter, gamma, y u v, y scale, every format,
  clears (whole tiles pending, partial written). Lockstep on guest RAM and tiles (the model's copy fuzz).
- **cp:** the ring (COMMANDS.md 4), segments, tile table and lists, the setup store (64 slots), state slots
  (LRU, pinned), per-tile state (CPEND / CMASK / CVAL / ZPEND / ZVAL, ZDEAD), TMEM loads, invalidates, the
  aperture, errors; `mdl_cmd.cpp`. Golden vectors: the CMD records are ring words.
- **mem:** the arbiter over the F2SDRAM 128-bit port (polly2 `mister/sysmem.sv`'s port, `f2sdram_safe_terminator`),
  Avalon masters, the tile load / store engine.
- **board:** the top: HPS LW bridge registers (COMMANDS.md 2), IRQ, VI scan out to the HDMI transmitter, audio
  (polly2-de10nano `spg.sv`, `audio_i2s.sv`, `hps_lw_bridge.sv`), clocks; then the whole core through Quartus.

## 7. Benches and tests

### 7.1 Layout

- RTL: `fpga/rtl/<key>/*.sv`; shared: `fpga/rtl/common/`. The first DUT moved there (`common/crl_fifo.sv`,
  `pe/crl_pe.sv`, `pe/crl_tpe.sv`).
- Benches: `fpga/sim/<key>/CMakeLists.txt` plus its C++; `fpga/sim/CMakeLists.txt` picks up every such
  directory (a glob), so module branches never edit a shared list. `fpga/sim/common/` is the template.
- `crl_bench(name TOP top RTL <key>/a.sv ... SRCS bench.cpp ... [VARGS ...])` verilates, links the C model and
  `fpga/sim/tb.h`, and adds the lint ctest `<name>_lint`. The bench's ctests use labels `unit;fpga;sim` (fast)
  or `full;fpga;sim` (vectors recorded at test time).
- `tb.h`: `tb<V>` (clk / rst, `tick()`), `tb_rng`, `tb_args` (`--iters`, `--seed`, `--stall`, `-v`).

### 7.2 Lockstep

A bench drives the DUT and the model function with the same inputs and compares bits:

1. **Random** (the main test): inputs from the model's own fuzz generators (`mdl_fuzz.cpp`'s triangles, maps,
   states), wide ranges, with edge cases; a word compared as it leaves the DUT, the first difference printed with
   its inputs; the summary line `<key>: ... : N failures`.
2. **Stalls:** every input stream has random gaps and every output random back pressure (`--stall`); the
   results must be the same bits in the same order.
3. **Golden vectors** where the hooks reach (`mdl_hooks`: `tile_begin`, `isp_z`, `pe_px`, `tile_end`, `span`):
   record with `nullGC_headless --gx-golden` at test time (GOLDEN.md), never commit vectors, run through the
   model with the DUT in the loop; 0 mismatches.

### 7.3 Planted bugs

Before a module is done, plant 3-5 one-line bugs of the kinds in SIM.md 4 (a rounding, a comparison, a forward,
a mask) one at a time; the bench must fail on each. Record the table in the module's section.

### 7.4 Tested with

Verilator 5.032 (5.014 before); its headers are system includes so `-Werror` builds pass with 5.032. CI does not
build the benches (SIM.md 1).

## 8. Synthesis flow (fpga/synth)

    fpga/synth/synth.sh [--pnr] [--save] [-P name=value] <key> <top> <files...>
    fpga/synth/ledger.py [--check]

- `synth.sh`: sv2v, then yosys `synth_intel_alm -family cyclonev -noiopad -noclkbuf` (flattened), products to
  logic except in `multstyle = "dsp"` modules, then the counts, the ALM estimate (section 9), the DSP blocks
  (27x27 + 18x18 / 2 + 9x9 / 3) and the LUT levels (`depth.py`). `--pnr` builds a register harness around the
  top (`harness.py`: every input from a shift chain, every output into a loadable shift chain, so every path is
  register to register on 4 pins) and places and routes it with nextpnr-mistral on the 5CSEBA6U23I7: routed or
  not, and its fmax. `--save` writes `fpga/synth/results/<key>.txt`.
- Host limits: each job runs under `nice`, a 6 GB address-space cap (`NGC_SYNTH_MEM`), and at most 2 at a time
  on the host (`flock` on `NGC_SYNTH_LOCK`.0 / .1, default `/tmp/ngc-synth.lock`). yosys on a wave 1 module
  takes seconds; nextpnr-mistral 10-60 s and 1.3-1.7 GB.
- Tools: `SV2V`, `NEXTPNR_MISTRAL` or PATH, else next to the tree (`../sv2v/sv2v-Linux/sv2v`,
  `../tools/nextpnr/build/nextpnr-mistral`). On this host: sv2v 0.0.13, yosys 0.52, nextpnr-mistral
  0.11.1-218 (mistral database of the same checkout).
- `ledger.py` sums the results against `budget.txt` into `docs/fpga/AREA.md` (a module without a result counts
  at its budget). Module branches commit their `results/<key>.txt` only; AREA.md is regenerated on the base
  branch after merges.
- Do not synthesize polly2-rtl whole (it ran out of memory before); its submodules are fine.

## 9. Calibration

### 9.1 What the numbers mean

- **ALM estimate:** a 6-input LUT is an ALM, two smaller LUTs an ALM, two carry-chain bits an ALM, an MLAB cell
  (32 x 1) half an ALM; flip-flops are taken as packed with the LUTs. This is a count of yosys' cells, not a
  packing.
- **LUT levels** (`depth.py`): the longest register to register path, a LUT 1, a carry bit 1/16 (a 16-bit adder
  is one level more), a DSP block 5, an MLAB read 1.
- **fmax:** nextpnr-mistral has a timing model, approximate: cell delays from a Cyclone V corner of another part
  ("1.1V 100C timing corner of sx120f", `mistral/delay.cc`) and routing delays from Mistral's analogue simulation
  of the routing nodes; it is not Quartus' model and does not know the DSP blocks (nextpnr-mistral has no DSP
  bels: the harness maps products to logic). Its fmax is a relative number. **No fmax in this repository is a
  Quartus number.**
- nextpnr-mistral's utilization counts `MISTRAL_COMB` cells (half ALMs) and flip-flops, not packed ALMs; at
  a few % of the device it spreads cells out, so a packed ALM count from its placement means little.

### 9.2 polly2-rtl `main` submodules (`fpga/synth/results/cal/`)

The Quartus numbers are polly2's own claims (commit messages; its standalone timing projects in
`quartus/timming_tests/` constrain 10 ns), Quartus 17.0 on the same part:

| Module | Quartus (polly2) | ALM est. | FF | LUT levels | nextpnr fmax | nextpnr / Quartus |
|---|---|---|---|---|---|---|
| `fp/fp_add24_spp_ro` | 125 MHz (6a9bfe6) | 359 | 185 | 11.2 | 70.1 | 0.56 |
| `tsp/tsp_blend` (8 8x8 products in logic) | 125 MHz (bb998ab); 78 MHz unpipelined | 613 | 129 | 7.8 | 79.8 | 0.64 |
| `isp/isp_primitive_iterator_pf` | 108 MHz (c456ab2; addressing changed since, 18bb7dc) | 588 | 627 | 7.2 | 86.2 | 0.80 |
| `tsp/color_combiner` | - | 481 | 411 | 6.3 | 90.5 | |
| `tsp/tex/tex_filter` | - (timed at 100 MHz) | 1,107 | 744 | 7.9 | 85.8 | |
| `isp/isp_depth_cmp_lp` (combinational) | - | 101 | 0 | 6.4 | 120.1 | |
| nullGC `crl_pe` (one stage) | - | 1,476 | 0 | 27.2 | 29.3 | |
| nullGC `crl_tpe` | - | 1,809 | 367 | 28.0 | 28.2 | |

- nextpnr-mistral reads 0.56-0.80 of what Quartus reached on these stages, so **75 MHz in nextpnr-mistral is
  about 100 MHz or more in Quartus** with these data points; 8 levels or less in `depth.py` is the other bound.
  Three points, all Quartus claims from commit messages: treat it as a rule of thumb, and add a Quartus run of
  one wave 1 module when a Quartus host is available.
- crl_pe / crl_tpe, as SIM.md 3 expected, are far from 100 MHz in one stage (27-28 levels): the pe module
  pipelines them.
- Soft products: an 8x8 product in logic is 112-121 yosys LUT cells (about 56-62 estimated ALMs, booth or not)
  against about 23 ALMs in Quartus (the owner's number): the estimate over-counts logic products about 2.5x. The
  whole of polly2 `main` (45.7k estimated, `nullgc-build/synth/full_peel`) fits the 41,910-ALM device in Quartus,
  so the estimate is at least 9% high on a whole design.

## 10. What comes from polly2-rtl

| r0 module | polly2-rtl source (branch) | Taken |
|---|---|---|
| isp_raster | `isp/isp_primitive_iterator_pf.sv`, `isp/isp_raster_line.sv` (main) | record prefetch, overlapped prim start, lanes of edge tests |
| isp_hsr | `buffers/taginvw_tile_buffer.sv`, `isp/isp_depth_cmp_lp.sv`, `spanner/spanner_v2.sv` (main); pixel credits and flags on items (r8) | tag buffer with fast invalidate, lane compare, span cutting |
| tsp_att | `setup/tsp_setup_stream.sv`, `tsp/stage_interp.sv`, `tsp/span_expander.sv` (main) | streamed plane setup, quad expansion |
| tex_addr | `tsp/tex/tex_addr_pp.sv`, `tex_uvmap.sv`, `tsp_miplevel.sv` (main) | pipelined address and mip level |
| tex_l1 | `tsp/tex/tex_cache_4p_1c.sv`, `tex_fetch4_ob.sv`, `tex_mem.sv` (main) | the request queue walker, misses issued at once, in-order results |
| tex_filt | `tsp/tex/tex_decode.sv`, `tex_filter.sv` (main) | decode and filter structure |
| tev | `tsp/color_combiner.sv`, `tsp/tsp_shade_v2_pp.sv` (main) | combiner lanes, skid-buffered shade pipe |
| pe | `tsp/tsp_blend.sv`, `buffers/color_tile_buffer.sv`, `peel_tile_buffer.sv` (main); the P10 forward (r8) | 2-stage blend, banked tile buffers, forwarding |
| mem, board | `mister/sysmem.sv`, `f2sdram_safe_terminator.sv`, `polly2-de10nano/rtl/*` (main); clock options (r7/dual-peeling-4) | the F2SDRAM port, HPS bridge, scan out, audio |

polly2 is a PowerVR2 renderer in floats; r0 is GX in the integers of COMMANDS.md 6.8. The structure carries over,
the arithmetic does not.

## 11. Working in parallel

- Each module agent works on `skmp/rtl-r0-<key>` from `skmp/rtl-r0` and touches only:
  `fpga/rtl/<key>/`, `fpga/sim/<key>/`, `fpga/synth/results/<key>.txt`, its section of this file (6.x) and, if
  it needs a model export, a new `fpga/model/mdl_<key>.h` plus non-static wrappers appended at the end of the
  one model file it reads (tex modules: a block headed by `//<key> exports` at the end of `mdl_tex.cpp`; append
  conflicts between the three tex branches are resolved by keeping every block).
- Shared files are changed only on the base branch: `mdl.h`, `mdl_unit.h`, `fpga/rtl/common/`, `fpga/sim/tb.h`,
  `fpga/sim/CMakeLists.txt`, `fpga/synth/*` (scripts, `budget.txt`), `docs/fpga/AREA.md`.
- A model change must not change a bit: `model_fuzz`, `model_unit`, `model_wii` and the `gold_*` tests pass.
- Synthesis through `fpga/synth/synth.sh` only (its memory cap and job limit); builds with `nice` and `-j6` at
  most. Scratch under `nullgc-build/rtl-scratch/<key>/`.
- Clean room: no Dolphin, libogc, GPL or Nintendo SDK code; no retail game bytes; tests use homebrew vectors and
  fuzz.
