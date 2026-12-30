# r0 RTL: architecture, modules, budgets and flow (v0.1)

r0 is the first FPGA renderer of nullGC: a deferred, binned tile renderer for the DE10-Nano's Cyclone V
(5CSEBA6U23I7: 41,910 ALMs, 553 M10K, 112 DSP blocks, speed grade 7), standalone like polly2-rtl (no MiSTer
framework), at 100 MHz. This document splits it into modules that separate agents can build and test alone, gives
each a budget so that the whole core fits, and describes the shared flow (benches, synthesis, ledger).

Specs it builds on: [COMMANDS.md](COMMANDS.md) (commands, segments, ISP/TSP/PE section 6, widths 6.8 and 6.9,
textures 10, copies 7.3), [CACHES.md](CACHES.md) (r0 sizing from Rayman 3), [MODEL.md](MODEL.md) (the C model,
`fpga/model`), [SIM.md](SIM.md) (the Verilator bench), docs/hw/GX_PIXEL.md and GX_RASTER.md (the hardware rules).

The core runs on a DE10-Nano (the r3 test builds). Area and timing numbers come from yosys and nextpnr-mistral with the calibration
of section 9, but for the Quartus fits of the whole core and of board + core (9.4, `results/quartus_*.txt`).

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
  clock. Lane counts are parameters; the defaults fit. The TEV's `LANES` is 4 (an owner decision, over its
  budget: 6.7); it was 2 up to the first 100 MHz bitstream.
- **Products.** 8-bit-ish products (TEV, bilinear, mip, fog, blend, the texel address, indirect matrices) go in
  ALM logic, never in DSP blocks (about 23 ALMs for 8x8 in Quartus, and it routes better). DSP blocks only for
  the texture divide (perspective) and the plane start products. Section 3.6 says how the RTL marks them.
  **Exception, on trial:** the pe's 44 factor products (12 of the fog, 32 of the blend, `crl_pe4`) go in DSP blocks,
  to free ALMs in the full chip (6.8).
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
      |  texcoords of each quad -----> [tex_addr] fetch plan, indirect chain -> requests,   |
      |                                  lod, level, wrap, texel lines (2 pipes, 4 taps)    |
      |                                     v                                              |
      |                               [tex_l1] 32 KB 2-way, 8 banks, miss queue -> [mem]    |
      |                                     v                                              |
      |                               [tex_filt] decode, TLUT, bilinear, trilinear          |
      |                                     v texels, in request order                     v
      |                               [tev] LANES pixels a stage a clock (4), bump, z texture,
      |                                     alpha test
      |                                     (indirect texels also go back to tex_addr, which makes every
      |                                     request: the dependent coordinates are its)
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
`rst` is synchronous and active high. Only control state is reset; data paths are not. Control state is every
valid bit, pointer, counter and state register, pipeline valids included, and it is reset whatever the unit's
enable (`en`, a hold): a valid that only moves under `en` still clears under `rst`. Reset is at least 4 clocks
(the benches' `tb.h`); inputs are don't care while `rst` is high, and a stream's valid must be low (or a real
word) from the first clock after it. Nothing may depend on a register's power-up value: the `_xr` benches (SIM.md
5) start every register and input random (Verilator `--x-initial unique`) and must give the same bits.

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
- Types shared inside a module go into `fpga/rtl/<key>/crl_<key>_pkg.sv`. Packed structs and packages are fine;
  interfaces are not used.
- Quartus Lite reads the RTL as it is (`fpga/board/de10nano/build.sh --check`: under a minute), the same files
  Verilator simulates. It wants: `parameter` for the derived ones in a `#( )` list (no `localparam` there), module
  level `for` / `if` inside `generate`, the genvars declared before (`gv_*`), a signal declared above its first use
  (in a port list it is a 1 bit wire otherwise: the build stops on that warning), struct patterns by position (a
  field name that is a signal too is taken for an index), elaboration `$error`s under `ifndef SYNTHESIS`.
- A truncated difference gets a wire of its own width, no cast in a cast: until r3-pre28 the bitstreams came from
  sv2v's output, which dropped the inner cast of `7'(6'(a - b))` in crl_cp_iss: every bench passed, the board hung.
  It also packed crl_tex_addr_ind's signed arrays and multiplied part selects of them, which are unsigned: negative
  indirect offsets and matrix entries went wrong on the board only.
- Lanes and depths are parameters with the r0 defaults (`PX`, `DIV`, `PIPES`, `LANES`, ...).
- Style: as `crl_tpe.sv` and `crl_pe.sv`: terse, lowercase, a header comment that says what the module is, which
  model function it matches, its latency and what it derives from.
- Lint: `verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM` must be clean (the `<key>_lint` ctest).

### 3.4 Memories

- RAMs that must be M10K are written in `crl_sdp`'s shape (registered read, one read and one write port) or as
  true dual port with registered reads. The M10K widths are 1, 2, 5, 10, 20, 40 bits at 8K .. 256 deep: size
  banks to them.
- Small, shallow memories (FIFOs of 16-32 words) go to MLAB or registers.
- Per state slot state: a unit keeps `STATE_SLOTS` (4) copies of its registers. Anything wider than about 64
  bits a slot (TEV stages, the texture level table, indirect matrices) goes into MLAB / M10K indexed by slot and
  read when needed, not into flip-flops: 4 copies in flip-flops are thousands of FFs, which the ALM estimate
  counts (section 9.1, FF / 2 floor) and Quartus has to place.
- A read in the clock of a write to the same word returns the old word. Forward in the module when it matters.

### 3.5 Pipelines

- Target: at most 8 LUT levels a stage by `depth.py` and an nextpnr-mistral fmax of at least 80 MHz (section 9:
  the polly2 stages that closed 108-125 MHz in Quartus have 7-11 levels and 70-86 MHz in nextpnr-mistral; at the
  worst ratio seen, 0.80, 80 MHz is 100 MHz). Paths through a `multstyle = "dsp"` submodule are judged by
  `depth.py` only (a DSP block counts 5 levels): nextpnr-mistral has no DSP bels and places those products as
  logic.
- A random stall on any stream, anywhere, must never change a bit (polly2-rtl's tb rule).

### 3.6 Products

- A module with products that must use DSP blocks is marked `(* multstyle = "dsp" *)` and holds only those
  products (for example `crl_tsp_att_div`). The synthesis flow turns every other product into logic (`booth`),
  and Quartus does the same for modules marked `(* multstyle = "logic" *)`: every other module with a product
  carries that mark. In crl_pe4 the 44 factor products carry `(* multstyle = "dsp" *)` on their own nets, inside a
  `logic` module: only Quartus sees it, the yosys flow still counts them in ALMs.
- Register a DSP product's inputs and output (Quartus folds them into the block).

## 4. Interfaces between units

Widths are those of COMMANDS.md 6.8 / 6.9; where this says "as the model", the bits are those of the named model
structure. A unit's bench drives these ports from C, so they are the contract between the parallel branches.

### 4.1 Setup store read port (cp -> isp_raster, tsp_att)

The setup store holds each prim in the `gx_prim` word layout (`GX_PRIM_W_*` in `src/gc/gx/setup/setup.h`, 192
words, 48 quads), not in the packed ring layout of COMMANDS.md 5.4: the cp moves the packed words to their
`gx_prim` places when it fills a slot (bbox halves to words 0-3, bias to 13, flags to 15, colour and coordinate
planes to 22 + 12 c + 3 j and 48 + 18 t + 6 i). Words of colours and coordinates the prim does not have are
don't care (the flags say which exist). isp_raster and tsp_att each have their own read port (the cp keeps an
ISP copy of words 0-21, 8 M10K, and the full slots, 48 M10K: 64 slots x 48 quads x 128 bits), so neither waits
for the other. A reader asks for 4 aligned words a clock:

| Port | Dir | Bits | What |
|---|---|---|---|
| `pr_re` | out | 1 | read |
| `pr_slot` | out | 6 | setup slot (`SETUP_SLOTS` 64) |
| `pr_q` | out | 6 | word quad: words 4 q .. 4 q + 3 of the record (0-47) |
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

Every prim or span word carries its state slot (`slot` 2 bits). A load is ordered with the words of the stream a
unit reads the slot from: isp_hsr reads a block's slot as the block is taken (`rb_v && rb_rdy`), so a load applies
to the blocks taken after it, not to the one taken in its clock. The cp reloads a slot once no word of its old state
is in any unit; when every slot is pinned by prims of the open batch it closes the batch first (a `flush` word, 4.3,
`mdl_isp_flush`). Slot rules for the cp (the units do not check them, and the TEV, which keeps per slot tables
in MLABs, gives wrong pixels when they are broken):

- A slot is not reloaded while any quad or prim of it is in any unit before the PE's input, the quad FIFOs included (the TEV's holds
  64): the PE reads a quad's slot as it takes it. The cp knows it from the prims the PE takes (6.12).
- A slot's last word comes at least 3 clocks before its first quad reaches the TEV (it computes the slot's fetch
  plan length in the 2 clocks after a word).
- The TEV takes a colour register word (0xE0-0xE7 without bit 23) on its register file's write port: it holds
  its whole pipe that clock (8 clocks a slot load). The port has no ready; the other units take a word a clock.

A unit's bench writes a random `gx_snap`'s words through this port and runs the model's setup (`mdl_tex_setup`, `mdl_tev_setup`, `mdl_pe_setup`, `gx_fog_setup`)
on the same snapshot.

### 4.3 Block stream (isp_raster -> isp_hsr)

One 4x2 block a word: pixels x = 4 bx + (i & 3), y = 2 r + (i >> 2), i = 0..7 (two quads side by side).

| Field | Bits | What |
|---|---|---|
| `prim` | 6 | setup slot |
| `slot` | 2 | state slot |
| `tile` | `TW` | tx (bits 0-4), ty (bits 5-9) of the tile, from `pf_tile`; `TW` = 5 + `TYW`, `TYW` 5 (ty 0-16: 528 EFB lines) in every unit |
| `r`, `bx` | 4, 3 | quad row, block column in the tile |
| `m` | 8 | inside the 3 edges and the bbox (`mdl_walk_row` with the bbox applied) |
| `z` | 8 x 24 | `mdl_walk_row`'s z of each pixel (clamped), whether covered or not |
| `first`, `last` | 1, 1 | first / last block of the prim in this tile; a prim with no pixel sends one word with `m` 0 and both set |
| `eot` | 1 | end of the tile's list (on a word of its own, `m` 0) |
| `flush` | 1 | close the open batch (`mdl_isp_flush`: the cp needs a state slot the open batch pins); a word of its own, `m` 0, in order with the prims |

Port names `rb_*` (isp_raster's outputs, isp_hsr's inputs).

### 4.4 Span stream (isp_hsr -> tsp_att)

COMMANDS.md 6.5's span item (142 bits) plus `slot` (2) and `tile` (`TW`, as 4.3; tsp_att needs the tile origin for
`mdl_att_start`, the fog unit the EFB x). Spans come in the order the PE must apply them. Ports `sp_prim`, `sp_r`,
`sp_mask`, `sp_pez`, `sp_lastb`, `sp_eot`, `sp_lastp`, `sp_fm`, `sp_slot`, `sp_tile`.

### 4.5 Z port (isp_hsr <-> pe's tile buffer)

The render buffer's z plane in 8 banks by (x & 3, y & 1), 128 words of 24 bits each, so a 4x2 block is one word
in every bank:

| Port | Bits | What |
|---|---|---|
| `zb` | 1 | the buffer of isp_hsr's tile (it toggles at every `eot`; the ISP may run a tile ahead of the PE, COMMANDS.md 6.1) |
| `zr_re`, `zr_a` | 1, 7 | read block a = r * 8 + bx |
| `zr_d` | 8 x 24 | `ZR_LAT` (default 1) clocks later |
| `zw_m`, `zw_a`, `zw_d` | 8, 7, 8 x 24 | write the pixels of `zw_m` |

| `pez_rn` | 10 | from the PE: the PEZ prims it retired (their `lp` quad's z written, 4.8), mod 1024 |

A read samples the word as it issues (3.4: not a write of its clock). isp_hsr forwards its own writes (a read
issued while a write to the same block is in flight) and registers `zr_d` (`ZR_IN` 1) with the forwards merged in
front of that register, so the tile buffer's M10K output and its buffer mux see only a 3:1 mux before a flop. The
late-z drain (COMMANDS.md 6.4) guarantees that isp_hsr and the PE never use the z plane in the same clock. The PE
cannot see the PEZ quads still in tsp_att, the TEV's quad FIFO or fog, so the drain is a pair of counters: isp_hsr
counts the ordered PEZ prims it emits (`pez_em`: their `last_prim` span popped), the PE those it retired
(`pez_rn`, mod 1024: the PEZ prims between the two are far fewer) as the prim's last quad (`lp` = `pez` and
`last_prim`, which tsp_att puts on a span's last quad word, 4.6 / 4.8) has written its z; isp_hsr starts no z
access of an ISPZ prim while an ordered PEZ prim has spans in its queue or the two counts differ. There is no
grant: the buffer gives the PE priority, and the simulation asserts every overlap (crl_pe4). The other buffer is
the cp's to sequence (4.9): isp_hsr uses it for the next tile only after its BEGIN and load. (Wave 1 had two
designs, a pulse a PEZ quad from isp_hsr's branch and this count from the PE's; the merge took the count: it needs
no per quad match and an alpha-killed quad still retires.)

### 4.6 Quad stream (tsp_att -> tev, fog, pe)

A quad a word, as the model's `gx_quad` after `mdl_att_quad`, without the texcoords:

| Field | Bits | What |
|---|---|---|
| `prim`, `slot` | 6, 2 | |
| `qx`, `r`, `tile` | 4, 4, 10 | quad (qx, r) of tile `tile` (EFB x = 32 tx + 2 qx + (i & 1), for the fog) |
| `m`, `fm`, `sm` | 4, 4, 4 | the span's mask, the fog coverage (COMMANDS.md 6.6), the sample mask: `fm` when fog is on and the state has a z texture op, else `m` (`q.mask` of `mdl_tsp_span`; tsp_att reads the fog type and z texture op from the state port) |
| `pez`, `eot`, `last_prim` | 1 each | span flags; `eot` and `last_prim` ride on the span's last quad word (crl_tsp_att), so `last_prim` is the PE's `lp` (4.8, the late-z retire) |
| `z` | 4 x 24 | |
| `zf` | 6 x 24 | `gx_fz_set`'s six values (`gx_fog_z` picks one in the fog unit) |
| `clr` | 2 x 4 x 4 x 8 | colour channels as the model (0-255) |

### 4.7 Texture streams

- **Coordinates** (tsp_att -> tex_addr): a word a (quad, texcoord): `tc` 4 x 2 x 25 (s17.7, `gx_quad.tc`), the
  coordinate index (3), `last` (the quad's last coordinate), `prim`, `slot`, `sm` (4.6). Every coordinate the
  prim has (TC0 ones as 0) comes, so tex_addr sees the quad's full `tc` set.
- **Requests** (inside tex_addr): map (3), `st` 4 x 2 x 25, `mask` 4. tex_addr makes every request of the
  state's fetch plan (`tev_fetch_plan`), in plan order, quad by quad: the indirect fetches (coordinate `tc >>
  scale`, mask 15) and then a request for every stage with a texture, whose coordinate is the indirect chain of
  `mdl_tev.cpp`'s `ind_px` run over every TEV stage in order (wrap, matrix offset with the indirect texels or 0,
  add previous). A stage's coordinate equals its `tc` only when its IND_CMD coordinate bits (matrix, wrap, add
  previous) are 0; otherwise even a stage that the plan does not call dependent gets a bias offset from the
  matrix. So the TEV sends no requests: dependent stages wait in tex_addr for the quad's indirect texels, which
  tex_filt returns on a port of their own (`itx`, below). The mask of a stage request is `sm`.
- **Indirect texels** (tex_filt -> tex_addr): `itx` 4 pixels x the 3 bytes `ind_px` reads, pixel i in bits
  24i..24i+23 as {a, b, g}: a in bits 23-16 (`it[3]`), b 15-8, g 7-0 (`it[1]`), the top 24 bits of the pixel's
  texel word; for every indirect fetch, in order. They also go to the TEV in the texel stream (it needs them for
  the bump alpha).
- **Taps** (tex_addr -> tex_l1): a word a pixel of a pipe: up to 8 taps (bilinear 4, trilinear 8 over two
  words), each a line address (`tm`, 26-bit pa or tmem offset >> 5), the second line for RGBA8, the texel's block
  place (`n`, `bx`, `by`), plus the pixel's filter weights (`fu`, `fv` 6 bits, mip `f` 5 bits), format and the
  map's `keep` bit (`mdl_map.keep`, which tex_l1 needs for copy invalidates). `mdl_taddr` and `mdl_tex_pick` are
  the model. Pixels outside the request's mask get no taps and their texels are 0 (`mdl_tex_sample` skips them);
  a pixel pair of a pipe with no mask bit may be skipped (CACHES.md 10's 2 px/clk counts only the quad rows with
  a covered pixel).
- **Texel groups** (tex_l1 -> tex_filt): a word a tap word, in order: the 8-byte aligned group of the line that
  holds each tap's texel (DDR3 byte order: a guest RAM group read with GUEST_FWD 0 is group 3 - g of the line,
  its bytes reversed; tex_filt swaps them back), `n` a tap (the texel's index in its block: tex_filt takes bx, by,
  the CMPR sub-block place and the palette parity from it, so no `bx` / `by`), `fmt`, `tm`; RGBA8 comes as two
  words with the same payload, `hi` 0 the AR groups, `hi` 1 the GB groups (tex_addr sets `two` on every RGBA8
  tap word). The payload (tex_l1's `pl`, passed through) is what tex_filt needs a word: `slot` 2, `map` 3, `ok`,
  `lin`, `k`, `f` 5, `last`, `ind`, and a pipe `pv`, `pi` 2, `fu` 6, `fv` 6: 45 bits at 2 pipes. 8 bytes cover
  every format (CMPR's sub-block, the 4-bit formats' TMEM nibble groups).
- **Texels** (tex_filt -> tev): a word a request: 4 pixels x r g b a 8 bits (`mdl_tex_sample`'s out), in request
  order (the fetch plan's, indirect ones included). Flow control by credits: tex_addr issues a request only with
  a free word in the TEV's texel FIFO (and in its own `itx` buffer for an indirect one), so tex_filt never
  blocks; the FIFO holds at least `TEV_FETCH_MAX` (20) words so one quad can always complete. The credits cover
  the round trip (the request, tex_addr's 13 clocks to its first tap, tex_l1, tex_filt, the TEV's read): at
  tex_addr's best, a request every 2 clocks, 32 credits keep it busy for a round trip of up to 64 clocks.
  The credit port is `cr` (TEV `tx_cr` -> tex_addr `cr_v`), one bit: a pulse gives one word back, at most one
  a clock; tex_addr starts with the FIFO's size (32).

### 4.8 PE input (tev + fog -> pe)

A quad a word: `prim`, `slot`, `qx`, `r`, the mask after the alpha test, colours 4 x 32 (r low), z 4 x 24 (after
z texturing), the fog factor (9 bits, 0..256, 0 without fog), `pez`, `lp` (`last_prim`, on the span's last quad word:
the last quad of the prim; it comes even when the alpha test empties it), `eot`. The PE does the rest
(`mdl_tsp_span`'s late-z part and `mdl_pe_px`).

### 4.9 Tile buffer and memory ports (pe <-> mem, copy)

The PE owns the two tile buffers. The other buffer's port: `tb_*` 128 bits (4 words) a clock, read for the store
and written for the load, plus a clear of either plane to a value (pending clears, COMMANDS.md 9.2).
crl_pe4's tile commands (`tc_*`, from the cp's tile sequencer): BEGIN clears the other buffer's dirty bits and
fills the planes it names with a value (whole 24-bit words, 256 clocks, `busy`; a partial CMASK clear is the
loader's); SWAP makes the other buffer the render buffer, taken once the render tile's `eot` quad has been
written (the input holds from `eot` to SWAP: a bubble of the 6 stages, about 1.4% of a 512-clock tile). The
store is `tb` reads (`TB_LAT` 2, `tb_cw` / `tb_zw` the dirty bits); there is no store command. After reset the
render buffer is free: the first tile is a BEGIN, its load, then SWAP. On the other buffer the cp keeps the order
store, BEGIN, load, then isp_hsr's z port; an overlap is a protocol error (asserted in simulation, 4.5). Memory
masters to `mem` are Avalon-MM-like: `m_rd`, `m_wr`, `m_a` (byte address, 32), `m_n` (burst, 16-byte beats),
`m_wd` 128, `m_be` 16, `m_wait`; `m_rv`, `m_rd_d` 128 in order.

### 4.10 r0 memory and registers: what differs from COMMANDS.md

COMMANDS.md was written for an SDRAM EFB and the MiSTer framework. r0 has one port, the 128-bit F2SDRAM port to
the HPS DDR3, and its own top (6.14). Every other rule of COMMANDS.md holds.

- **EFB in DDR3.** EFB_BASE is a DDR3 phys address, 4 MB aligned (default 0x32C00000, in COMMANDS.md 3.2's free
  20 MB): colour tiles at +0, z tiles at +0x200000, the word of pixel (x, y) of tile t at t * 4096 + (y & 31) *
  128 + (x & 31) * 4 as COMMANDS.md 3.2 (bits 24-31 written 0). +0x380000 is the copy unit's staging area (64 KB,
  6.11), the FPGA's own. Rows y >= 528 of the bottom tiles are never read or written: the tile engine moves 16
  rows of a tile with ty 16 (128 beats a plane), 32 rows (256 beats) of the others.
- **TMEM image in DDR3**: TMEM_BASE bit 0 must be 0 (the SDRAM space does not exist); default 0x30100000.
- **GUEST_SIZE** is 24 MB in r0 (tex_addr's `RAM_SZ` parameter checks levels against it); cp and copy use the
  register, so the ARM writes 24 MB.
- **PERF:** r0 counts PERF 0 (busy clocks), 1 (segments), 2 (tiles), 3 (prim refs), 26 (copies), 27 (TMEM loads)
  and its own 28 (flushes for a setup slot, 6.12), 29 (waits for a state slot), 30 (the clocks of both), 31 (port busy clocks: a beat
  moved, mem's `beat`); the others read 0. The full-core bench counts the rest from the streams (7.5).
- **STATUS.IDLE** = RING_RPTR == RING_WPTR, no command executing, the copy done, every accepted write of the core
  accepted by the port (mem's `wr_idle`).
- **Error 0x07** is never raised (the F2SDRAM port has no error response).
- **Debug registers** (cp; for the bench and bring-up, written only while STATUS.IDLE):

  | Offset | Name | Access | Meaning |
  |---|---|---|---|
  | 0x058 | DBG_ADDR | RW | bits 0-15 index, bits 28-31 target: 0 the copy ring (word i: ring tile i >> 8, y (i >> 4) & 15, x i & 15, the pixel's 4 bytes r g b a / y u v a in bits 0-7 .. 24-31, GOLDEN.md INIT's order); 1 the TLUT (entry i, bits 0-15, tex_filt's RAM, write only: reads return 0); 2 the per tile state (word 4 t + k: k 0 bit 0 CPEND, bit 1 ZPEND; 1 CMASK; 2 CVAL; 3 ZVAL) |
  | 0x05C | DBG_DATA | RW | the word at DBG_ADDR; every access adds 1 to the index |

- **Board registers** at 0x100-0x1FC (6.14); the board decodes them, crl_core sees 0x000-0x0FC only.
- **Order on the port [U]:** the core relies on the F2SDRAM port returning, for a read accepted after a write to
  the same bytes, the written data (the MPFE keeps one port's commands in order). Inside a SEGMENT no tile is read
  after it is written (each is listed once); between commands the cp waits for `wr_idle`; the copy's staging reads
  come after the staging writes were accepted. BOARD.md 8 measures it.

### 4.11 Memory master (cp, tex_l1, tile engine, copy, board VI -> mem)

Avalon-MM, as 4.9 named it, with the F2SDRAM port's rules:

| Port | Dir | Bits | What |
|---|---|---|---|
| `m_rd`, `m_wr` | out | 1, 1 | a read command; a write beat (the first beat carries the command) |
| `m_a` | out | 32 | byte address, 16-byte aligned (bits 0-3 are 0) |
| `m_n` | out | 8 | beats of 16 bytes, 1 .. 32; a burst never crosses a 4 KB boundary |
| `m_wd`, `m_be` | out | 128, 16 | write data (byte i of the beat at bits 8i, phys address m_a + i), byte enables |
| `m_wait` | in | 1 | the command or write beat is not taken this clock (hold everything) |
| `m_rv`, `m_rd_d` | in | 1, 128 | read data, the bursts in command order, a beat a clock at most; **no back pressure**: a master issues a read only with room for all its beats |

- A write burst holds `m_a` / `m_n` for all its beats and `m_wr` high on each; nothing else from that master
  until its last beat is taken. Reads may be issued back to back, several in flight.
- `wr_idle` (mem -> cp, copy): every write beat any master gave mem has been taken by the port.
- Masters are listed with their priority in 6.13. tex_l1's port is wave 1's (read only, `m_n` 2).
- `m_rd_d` is one register for masters all over the chip: each registers it once more next to where it is used (cp_mm, tex_l1's
  fills, the tile engine, the board's VI), `dont_merge` (Quartus sees the same register in each and would make one of them).

### 4.12 Tile engine port (cp -> mem)

The tile loads, stores and flushes (COMMANDS.md 9) of the PE's other buffer (`tb_*`, 4.9), run by mem:

| Port | Dir | Bits | What |
|---|---|---|---|
| `te_v`, `te_rdy` | in, out | 1, 1 | an op (one at a time: `te_rdy` is high when the engine is idle) |
| `te_op` | in | 2 | 0 LOAD, 1 STORE, 2 FLUSH |
| `te_t` | in | 9 | tile 0 .. 339 (the rows: 16 for t >= 320, else 32) |
| `te_c`, `te_z` | in | 1, 1 | the planes: LOAD reads them from DDR3 into `tb`; STORE may write them (and writes each only if its dirty bit `tb_cw` / `tb_zw` is set at the op's start); FLUSH materialises them |
| `te_cm`, `te_cv`, `te_zv` | in | 24 each | LOAD: a colour word is `(w & ~cm) \| (cv & cm)` (cm 0: as read); FLUSH: colour as LOAD's merge (cm 0xFFFFFF: written w/o a read), z all `zv` |
| `te_tbf` | out | 1 | a pulse: the op is done with the `tb` port (LOAD: its last beat written; STORE: its last beat read) |
| `te_done` | out | 1 | a pulse: the op is done and every DDR3 write of it was taken by the port |
| `te_sc`, `te_sz` | out | 1, 1 | with `te_done` of a STORE: the planes it wrote |

### 4.13 Tile state port (copy -> cp)

The per tile state (COMMANDS.md 9.1) is the cp's; the copy reads and writes it while a COPY runs (the cp does
nothing else then):

| Port | Dir | Bits | What |
|---|---|---|---|
| `ts_re`, `ts_t` | in | 1, 9 | read tile t's state |
| `ts_rd` | out | 74 | `TS_LAT` (2) clocks later: {ZVAL 24, CVAL 24, CMASK 24, ZPEND, CPEND} (bit 0 CPEND) |
| `ts_we`, `ts_wt`, `ts_wd` | in | 1, 9, 74 | write tile t's state (the same layout); a read in the clock of a write to the same tile returns the old state |
| `fl_v`, `fl_rdy`, `fl_t` | in, out, in | 1, 1, 9 | flush tile t: the cp runs the tile engine's FLUSH with its state and clears CPEND / ZPEND (mdl_tile_flush) |
| `fl_done` | out | 1 | a pulse: the flush's writes were taken by the port |

### 4.14 Copy command port (cp -> copy)

| Port | Dir | Bits | What |
|---|---|---|---|
| `cy_v`, `cy_rdy`, `cy_d` | in, out, in | 1, 1, 32 | the COPY payload, its 14 raw BP words in ring order (COMMANDS.md 7.3), a word a clock |
| `cy_done` | out | 1 | a pulse: the copy retired (guest RAM and EFB writes taken by the port, invalidates taken by tex_l1, the tile state written) |
| `cr_we`, `cr_re`, `cr_a`, `cr_wd`, `cr_rd` | in, in, in, in, out | 1, 1, 9, 32, 32 | the ring's debug port (DBG target 0; `cr_rd` 2 clocks after `cr_re`), used only while the copy is idle |
| `efb_base`, `guest_top`, `guest_size`, `guest_fwd` | in | 32, 32, 32, 1 | the cp's registers, static while a copy runs |

### 4.15 Register port and interrupt (board -> crl_core)

A single-beat Avalon-MM slave, as polly2's `hps_lw_bridge.sv` master gives it: `rg_a` (8 bits: register byte
offset >> 2, 0x000-0x0FC), `rg_rd`, `rg_wr`, `rg_wd` 32, `rg_wait` (out: hold), `rg_rdv` / `rg_rd_d` 32 (out:
the read's data, any number of clocks after it was taken: APER_DATA waits for DDR3). One access at a time. The master
holds an access until `rg_wait` is low, a clock after it came at the earliest (its decode is registered in that clock:
`rg_wait` and the registers' write enables are flops); in reset `rg_wait` is high.
`irq` (out, level): `|(IRQ_STATUS & IRQ_MASK) && CTRL.IRQ_EN`. Writes and reads of offsets the cp does not
decode are taken and read 0.

### 4.16 Idle (every unit -> crl_core)

Each unit of the pipe has an output `idle` (from flops, or a function of flops only): no word in any of its
stages, FIFOs, queues or output registers, and nothing it holds that will later make a word (an open batch with a
prim in it is not idle). crl_core ANDs them (6.15): `front_idle` = isp_raster, isp_hsr and tsp_att (the setup
store's readers); `pipe_idle` = every unit from isp_raster to the PE (tex_l1's wave 1 `idle` included, and the
fog's, which covers up to 32 quads: 6.10), with the
PE's pipeline empty and no clear running. The cp's drains (6.12) wait for them, each AND taken in a register first: all the
units' idles are of one clock, so nothing on its way from one unit to the next is missed.

### 4.17 Fog stream (tev -> fog -> pe)

The fog unit (6.10) sits in the stream from the TEV to the PE. In: the TEV's output port as built (`o_*`: prim,
slot, qx, r, tile, mask, pez, eot, lp, c 128, z 96, zf 24). Out: the PE input (4.8, `in_*`) with `in_f` the fog
factor; `tile` and `zf` end in the fog unit.

## 5. Modules and budgets

ALMs are the flow's estimate (section 9), which over-counts Quartus: polly2-rtl `main` comes to 45.7k by the same
count and fits the device in Quartus. Budgets are in the estimate's units, so the total below is conservative.

| Key | Wave | ALM | M10K | DSP | What |
|---|---|---|---|---|---|
| isp_raster | 1 | 1,500 | 0 | 5 | edges and z of a 4x2 block a clock; the start products |
| isp_hsr | 1 | 2,600 | 36 | 0 | depth test, field mask, tag buffer, batches, cutter, spans |
| tsp_att | 1 | 4,200 | 72 | 13 | span -> quads, z / colours / texcoords, the divide |
| tex_addr | 1 | 2,800 | 30 | 0 | fetch plan, indirect chain, lod, level, wrap, texel lines |
| tex_l1 | 1 | 2,600 | 52 | 0 | 32 KB 2-way, 8 banks, tags, miss queue, line fills |
| tex_filt | 1 | 3,400 | 34 | 0 | decode, TLUT (4 copies), bilinear, trilinear |
| tev | 1 | 3,100 | 18 | 0 | `LANES` 4 (over the budget, 6.7), a stage a clock, bump, z texture, alpha test |
| pe | 1 | 5,800 | 24 | 0 | 4 lanes, late z, blend, dither, format, the two tile buffers |
| fog | 2 | 700 | 1 | 0 | the fog factor, a quad a clock |
| copy | 2 | 2,000 | 4 | 0 | EFB copies, clears |
| cp | 2 | 3,000 | 70 | 0 | ring, segments, tile sequencer, setup and state stores, per tile state |
| mem | 2 | 1,000 | 8 | 0 | DDR3 arbiter, Avalon masters, tile load / store |
| board | 2 | 2,800 | 16 | 0 | reserve: HPS bridges, IRQ, VI scan out, audio, registers |
| **total** | | **35,500** | **365** | **18** | **84.7%** of 41,910 ALMs, 66% of the M10K, 16% of the DSP blocks |

- pe: 4 lanes of `crl_pe` are 4 x 1,476 (section 9.2); with the fog blend as one product a channel
  (`s + ((c - s) f + 128 >> 8)`, COMMANDS.md 6.9, the same bits) a lane is 1,208 (measured in this flow), so 4
  lanes are about 4,830 and the tile buffers, forwards, late z and state about 1,000 more.
- The board reserve is from polly2-rtl `main`'s own: `spg` (scan out) 2,172, `audio_i2s` 1,926, the F2SDRAM
  terminator 91 (`fpga/synth/results/cal/`). 2 x 2,048 of those cells are the two 2048-word buffers mapped to
  MLAB (1,024 estimated ALMs each, plus their read muxes); in Quartus they are M10K (in the board's 16), so
  2,800 leaves about 700 for the LW bridge registers, IRQ and the XFB fetch / YUV -> RGB of the VI.
- The indirect matrix (`ind_px`, 11 x 9 products in logic) moved from tev to tex_addr (4.7): 700 ALMs.
- M10K by use: tile buffers 24 (colour 2 x 4 banks of 256 x 24, z 2 x 8 banks of 128 x 24), texture L1 32 + tags
  8 + tap queue and line buffers 12, TLUT 32, tag buffers 32 (a quad row of 64 tags in a clock, 6.2) + span queue
  4, tsp_att 72 (6.3: its plane stores, queues and the lanes' delay lines are wide and shallow, M10K where MLAB
  would cost about 1,000 ALMs), tex_addr 30 (level table 4, the small memories read a clock ahead 26: 6.4), TEV
  quad FIFO 14 (64 quads of about 530 bits) + texel FIFO 4, setup
  store 56 (4.1) + state store 3 + ring prefetch 4 + per-tile state 5 + spare 2 (6.12), copy ring 2 + gamma 1 +
  column buffer 1, fog ROM 1, DDR3 FIFOs 8, VI and audio 16.
- ALMs are the binding resource and the total has no contingency left at 85%: a module over its budget is paid
  for by another one's measured saving, or by a lane parameter, before it merges.
- DSP: the ISP start products (5), the TSP start products and two divides a clock (13) (COMMANDS.md 6.8).
- `fpga/synth/budget.txt` holds this table; `docs/fpga/AREA.md` is the ledger with the measured numbers. Wave 1
  as merged: section 13.

## 6. Module specs

Each wave 1 module is built and tested alone on its own branch (`skmp/rtl-r0-<key>` off `skmp/rtl-r0`). For each:
ports beyond section 4, parameters, latency, the model function it must equal, the tests and when it is done.

Common done criteria for every module:

1. lint clean (`<key>_lint`);
2. a lockstep bench (`fpga/sim/<key>/`, section 7) with 0 failures over its ctest (`--iters` large enough for
   a few seconds), with random stalls on every stream, and the planted-bug check of section 7.3;
3. `fpga/synth/synth.sh --pnr --save <key> crl_<key> ...` committed: within budget, at most 8 levels and an
   nextpnr-mistral fmax of at least 80 MHz (3.5; or the critical path explained in the commit), routed;
4. a section in this file or a `fpga/rtl/<key>/README` paragraph: what it does, latency, what is not done;
5. no change to shared files beyond section 11's rules; `scripts/format_check.sh` clean.

### 6.1 isp_raster (wave 1)

The ISP's walker: for prim p in tile T, the coverage and z of every 4x2 block of bbox(p) x T, a block a clock.

- **Model:** `mdl_walk_start`, `mdl_walk_row`, `mdl_walk_next` (`mdl_pl.cpp`), which equal `gx_px_edges`,
  `gx_px_in` and `gx_px_z`; the bbox cut of `mdl_isp_prim` (x0 .. x1, y0 .. y1 against the tile).
- **In:** prim refs `pf_v/rdy`, `pf_prim` (6), `pf_slot` (2), `pf_tile` (10: tx 5, ty 5), `pf_eot`, `pf_flush`
  (a flush ref, 4.3); the setup store port (4.1): words 0-21 (bbox, edges, deltas, bias, flags, z plane).
- **Out:** the block stream (4.3).
- **How:** fetch the record words (6 clocks at 4 words a clock), double buffered so the next prim's fetch and
  start overlap this prim's walk. Start: the two edge products (16 x 11 signed, `p->dx[k] / 12 * ox`) and the z
  plane start (`pl_start`, `mulw` of 43 bits by 11) in a `(* multstyle = "dsp" *)` module, a few pipelined
  clocks. Walk: per block, the 3 edges at 8 pixels are base + {0..3} dx + {0, 1} dy (adders, 26 bits,
  sign = outside), z of the 8 pixels from the quad values and `pl_ofs` offsets (43-bit adders, then
  `gx_z_clamp`). Step blocks left to right inside the bbox, quad rows top to bottom. Blocks with `m` 0 may be
  skipped, but a prim always sends its `last`.
  As built, S2's edge sums are one adder each: 3 dx is made with S1's registers.
- **Params:** none beyond `PR_LAT`. **Latency:** first block at most 12 clocks after the ref when the record is
  not prefetched (built: PR_LAT + 14, 16 at PR_LAT 2; fpga/rtl/isp_raster/README.md); then a block a clock; at
  most 2 idle clocks between prims of one tile when the previous prim walked at least 6 blocks (a record is 22
  words, 6 clocks of the port, so small prims run at one per 6 clocks; the model's timing says 4, MODEL.md 4). The
  9 constant divides by 12 of the start (`(e - bias) / 12`, `dx / 12`, `dy / 12`) are logic, not DSP, and may
  share one divider over a few clocks.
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
  NOSHADE, PEZ, FMT) and `st_wmask` (the batch key); `pez_rn` from the PE (4.5).
- **Out:** the span stream (4.4); the z port (4.5).
- **How:** z: read the block's 8 words, compare 8 lanes (`mdl_ztest` with z16 masking), write the passing,
  field-masked lanes when ZUPD; forward a block written in the previous clocks. The fog coverage `frows` as the
  model (covered, and through the z test only with EARLY). Ordered prims: collect the prim's quad-row masks
  (16 x 64 bits), close the open batch first, then emit the prim's spans, one a clock. Batch prims: write tag
  (prim) and the 4 fog bits of the winner's quad into the tag buffer (banked like the z plane), valid bits in
  flops; a batch closes on the rules of 6.3 (key FMT / WMASK, `BATCH_MAX`, an ordered prim, end of tile). Tag
  buffer double buffered: the cutter reads the closed one (row by row, a span per distinct prim in a row) while
  the next batch fills the other. The cutter reads a quad row's 64 tags (and fog bits) in one clock, so a row
  costs max(1, its spans) clocks as the model's `cut_clk`: a buffer is 16 M10K of 40 bits (4 tags of 10 bits),
  addressed by r, written a block at a time with per-tag byte enables (or any layout with the same read rate).
  Laid out like the z plane (8 banks by block) a row would take 8 clocks and a batch at least 128. Span queue with
  pixel credits (`SPANQ_PX` 512). The late-z drain: before the first z access of an ISPZ prim, no ordered PEZ
  prim's span left in the queue and every PEZ prim emitted retired (`pez_em` == `pez_rn`, 4.5). A `flush` word closes the open
  batch as `mdl_isp_flush`.
- **Params:** `BATCH_MAX` 32 (1-32, checked), `SPANQ_PX` 512, `ZR_LAT` 1, `ZR_IN` 1 (0 or 1), `TYW` 5.
  **Latency:** a block a clock in; a span a clock out.
- **As built** (fpga/rtl/isp_hsr/README.md): the span queue frees a span's pixel credits as it leaves the queue,
  not when the TSP is done with it as the model's `emit` (values unchanged; `SPANQ_PX` bounds the queue only and
  the model's `P_ISP_STALL` is not the hardware's). A tile that does not end on a batch close ends with an empty
  `eot` span (COMMANDS.md 6.5). A tag prim (batch or ordered) whose first block follows another tag prim's waits
  until that one leaves sW: one-block tag prims run at one per 4 + `ZR_LAT` + `ZR_IN` clocks (6 by default),
  against the model's `isp_prim_clk` 4 (isp_raster takes about 6 a small prim).
- **Budget:** 2,600 ALM, 36 M10K (tag buffers 2 x 16, span queue 4), 0 DSP.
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
  (only for prims that emit spans, COMMANDS.md 6.1); the prim's flags (NCOL, NTEX, TC0, TCA); the state port
  (4.2) for the fog type and the z texture op, which give the sample mask `sm` (4.6).
- **Out:** the quad stream (4.6) at a quad a clock; the coordinate stream (4.7), a (quad, coordinate) word every
  4 / `DIV` clocks.
- **How:** at a prim's first span in a tile, `pl_start` / `pl_ofs` / `pl_ofs_t` for every plane, texcoords too
  (products in a `(* multstyle = "dsp" *)` start unit, a plane every 2 clocks; its jobs overlap: the next prim's
  record is read while the last one's planes are in its pipe). Started planes in plane stores (M10K: the value,
  the steps, the offsets; read through the M10K's output register). Per quad: `pl_quad` and `pl_px` adders, the clamps. Texcoords: a texcoord front a
  plane a clock (`ceil(3 / NG)` of them, `NG = 4 / DIV`), per pixel the 60-bit uncovered value from a covered
  one (`pl_px` with `c0`) as `b' + o[i] - 2^47 M` (one add a pixel), `>> 14`; then a divide lane a pixel a
  clock: the leading one, `mdl_rcp21` (32 x 12 table, an 8 x 7 in logic, a 21 x 13 and a 13 x 13 product),
  `mul_sr` as two 27 x 21 products side by side (no second pass), the shift and `gx_tc_wrap`; `gx_tc_aff` for TCA
  coordinates. Flat prims (no texcoord) run at a quad a clock. Spans issue in order (the pe blends in that order),
  so a span whose prim is not started yet holds the ones behind it: the start is hidden behind the span queue.
- **Params:** `DIV` 2 (divides a clock, pixels of one coordinate), `NCOL` 1 (colour lanes of 4 channels: a 2
  colour prim takes 2 clocks a quad, which the TEV takes anyway: it needs a stage for each colour, 12), `NTC` 8,
  `TYW` 5. **Latency:** a quad 6 clocks after its issue, about 10 after its span when the prim is started; a
  coordinate 21. **Rate:** a divided coordinate takes 4 / `DIV` clocks a quad whatever its mask (the LOD needs all
  4 pixels; 1 at `DIV` 4, 5 at `DIV` 1, whose one front takes 3 clocks for a task's planes), where CACHES.md 10's
  sampler takes one clock a covered quad row: quads with one covered row are divide-bound at `DIV` 2 (section 12).
- **Budget:** 4,200 ALM, 72 M10K, 13 DSP (start 1.5, divides 2 x 5.5).
- **Tests:** random prims (the fuzz generator: perspective, q != 1, slivers that need the second pass, TC0,
  TCA, 0-2 colours, 0-8 coordinates) and random spans over them; every quad's z, zf, clr and tc of all 4 pixels
  against `mdl_att_quad`. The fuzz's `mdl_ms.div` counts show the second pass is reached. Golden: spans taken
  from the model with the `span` hook on the program vectors.
- **polly2:** `setup/tsp_setup_stream.sv` (plane setup streamed), `fp/fp_rcp_fast.sv` (the reciprocal; r0's is
  the integer `mdl_rcp21`); the plan's `tsp/stage_interp.sv` and `tsp/span_expander.sv` are not sources (10).

### 6.4 tex_addr (wave 1)

Texture requests and addresses: the fetch plan, the quad's LOD, filter and levels, wrap, texel line addresses.

- **Model:** `tev_fetch_plan` (`src/gc/gx/tev`) for the request order; `mdl_tex_setup` (map state from the TEX
  BP group, the level table); `mdl_tex_lod`, `mdl_tex_pick`, `mdl_tex_wrap`, `mdl_tex_wrap1`,
  `mdl_tex_lin_pos`, `mdl_tex_lin_next`, `mdl_tex_addr` (`mdl_unit.h`).
- **In:** the coordinate stream (4.7); the indirect texels `itx` from tex_filt (4.7); the state port (TEX group,
  TEV order / TREF / IND_CMD / indirect matrices and scales, for the plan and the coordinates); credits from tev
  (texel FIFO space).
- **Out:** taps (4.7), 2 pipes, a pixel a pipe a clock; a request's 4 pixels go 2 and 2 (a pair with no mask
  bit may be skipped, 4.7).
- **How:** buffer a quad's coordinates, walk the plan in order, each request against a credit: the indirect
  fetches, then the stage requests with their coordinates from the `ind_px` chain over all stages (4.7; its
  matrix products, 11 x 9, in logic; at a pixel a clock is enough: a stage with IND_CMD coordinate bits 0 just
  takes `tc`); a dependent stage waits for the quad's `itx`. r0 runs one quad's plan at a time. Per request:
  LOD (differences 26 bits, rho, leading one, bias, clamp; no product), pick. Per pixel and tap: `lin_pos` /
  `lin_next`, wrap (11 bits, the + 1 before the saturation), `mdl_tex_addr` (block index: one 8 x 9 product in
  logic for sizes that are not 2^n). Map state per state slot: the level table (11 levels of a b w h p per map)
  built when the slot loads, in registers or MLAB.
  The level table (4 slots x 8 maps x 11 levels, about 70 bits each) is an M10K read once or twice a request,
  not flip-flops (3.4).
- **Params:** `PIPES` 2. **Latency:** about 6 clocks request to first tap (built: 13).
- **Budget:** 2,800 ALM, 4 M10K, 0 DSP.
- **Built (r0):** `fpga/rtl/tex_addr` (README there), bench `fpga/sim/tex_addr`. 3,285 ALM (485 over budget, paid
  as in 5; the README has the blocks and the ways down), 29 M10K, 0 DSP, 9 LUT levels; nextpnr-mistral
  (approximate) 76.3 MHz routed at seed 1, 35 .. 76 over 5 seeds (82 .. 105 post-place; the worst paths router
  detours around a congested spot): below the 80 MHz rule, open until a Quartus run (README). Latency 13 clocks request to first tap. The chain runs a component a clock w/ the next step issued
  while one drains: 9 clocks a step back to back, 11.3 on average in the bench; a stage whose coordinate is its
  `tc` and an indirect fetch w/o a scale a clock for all 4 pixels. The level builder rebuilds a dirty map in the
  background (11 clocks a map, 14 a level), the map a request waits for first.
  Tags in flight (`tg_n`) are counted a clock late, from registers: the limit is `TAGS` - 1, compared with < (the
  late take can step the count over it), and `idle` includes the late take. The plan makes a request every other
  clock at most and the stages hold 14, so 16 tags are never used up; the bench has a build with `TAGS` 6.
  tex_l1's ready stops at the pixel stages' enable (`pen`): E and the R stages move by `e_rdy`, a flop, and the word that
  leaves X (E's word registered, its pixels' coordinates shifted) in the clock the pixel stages stop waits in a register
  of its own (`pw_s`), about 120 bits, where the tap word is 500; a word a clock as before. In tex_l1's ready (`t_rdy`) the
  fill credits go in last. The contexts' RAMs are read with `pen` as their enable, and a map's last fields (`u_wd`, MLAB)
  a stage before they are used.
- **Tests:** random maps from random TEX words (as `mdl_fuzz`'s texture rounds: every format, sizes including
  non-2^n, wraps, filters, mips, LOD bias, min > max, levels outside RAM, TMEM maps) and random quads of
  coordinates over a wide range of LODs; every tap (line address, second line, n, bx, by, weights, level) and the
  pick against the functions above. Random TEV and indirect states (as `mdl_fuzz`'s TEV rounds): run
  `mdl_tev_shade` with a recording sampler that returns random indirect texels, feed the DUT the same texels on
  `itx`, and compare every request (order, map, 4 x 2 coordinates, mask) with the sampler calls.
- **polly2:** `tsp/tex/tex_addr_pp.sv`; the plan's `tex_uvmap.sv`, `tsp_miplevel.sv`, `tex_add_mip.sv` are not
  sources (10).

### 6.5 tex_l1 (wave 1)

The texture L1: 32 KB, 2-way, 32-byte lines, 8 banks (line address bits 0-2), tags, the miss queue, line fills
from DDR3. Not GameCube exact (CACHES.md 6); the data it returns must equal memory.

- **Model:** the data of `line_rd` (the 32 bytes of guest RAM or of the TMEM image in DDR3, COMMANDS.md 10.1),
  through the model's cache at `--tex-kb 32 --tex-ways 2` in the model's order (`fetch`: tap by tap, `a` then
  `a2`): a kept stale line is seen or not by what the set evicted, so the RTL's cache state is the model's too.
  Exact when an RGBA8 word's sets hold `a` lines only or `a2` lines only (guest RAM: `a2 = a + 1`, the `a` lines
  of a map level one parity), or each tap's `a2` is in its `a`'s set and no two `a` lines share one (TMEM with the
  odd base a multiple of 16 KB from the even one, the usual halves). **Not exact** for other TMEM RGBA8 words
  (an `a2` line of a tap in the set of an `a` line of a later tap): the RTL updates a set's LRU in pass order
  (every `a` line, then every `a2`), the model tap by tap, so the set can keep a different line. The word's
  own bytes are memory's either way (TMEM lines are never kept), but if the line one cache keeps and the other
  evicted is a kept RAM line that a later EFB copy marks stale, one returns the old bytes and the other memory's:
  **texel data can differ from the model.** The bench's reference runs in pass order and does not generate
  these words. A fix is a tap by tap pass for such a word (a set compare of each `a2` against the later taps'
  `a`, 28 9-bit compares at 8 taps, and the halves' groups gathered across interleaved rounds) or the model in
  pass order; open item 5 (13). A word with two lines in one set runs without dedup (each tap a tag op).
- **In:** taps (4.7, with the map's `keep` bit); invalidate (`inv_v`, `inv_kind`, `inv_lo`, `inv_hi` exactly as
  `mdl_tc_drop`'s 5 kinds: RAM lines, TMEM lines, all, a RAM range that drops the lines without `keep` and marks
  the kept ones stale (an EFB copy), the stale lines (an XFB copy)); the memory master (4.9) for fills.
- **Out:** texel groups (4.7), in tap order.
- **How:** banks of 512 x 64 bits (4 M10K each, 32 in all), a tap reads the 8-byte group of its line, taps
  that read one group share the read; tags banked with the data. A lookahead queue (polly2 `tex_fetch4_ob`):
  requests enter, their missing lines are issued at once (up to `NFILL` in flight), hits behind a miss are
  read, results leave in order. Fills are 2 beats of 128 bits. Replacement: LRU or not-recently-used per set.
  A line keeps a `keep` bit (set or cleared by every tap that reads it, as `line_rd`) and a `stale` bit; a kept
  stale line returns its old bytes, as the model does after a copy over a cached texture (a Wii keeps them).
  Guest byte order (COMMANDS.md 3.3, GUEST_FWD): the line is stored as in DDR3; the RTL's byte swap, if any, is
  in tex_filt.
- **Params:** `KB` 32, `WAYS` 2, `BANKS` 8, `NFILL` 8 (at least 4: a round can miss 4 lines; 8 since the hit
  credits come back 2 clocks after a round issues, counted in the same clock), `QD` 32. **Latency:** hits 9
  clocks; a full rate of 2 pixels
  (8 taps) a clock without bank conflicts (4 tag banks, a hashed bank of the set: 1.3 rounds a 2 x 2 footprint
  over pitches 1-256; `tex_l1 --rate`).
- **As built** (the neighbours take these): RGBA8 words come out as two words (`o_hi` 0: the `a` groups, 1: the
  `a2` groups; tex_filt pairs them, half rate for RGBA8); the tap's `fu`, `fv`, `f`, `bx`, `by` ride in an
  opaque payload `t_pl` (`PLW` 64, packed by tex_addr, unpacked by tex_filt); `inv_rdy` (an invalidate is taken
  when the tag side is idle), `idle` (nothing in flight: a copy waits for it before it writes memory, a fill may
  be reading), `guest_top`, `guest_fwd`, `tmem_base` (the fill addresses, COMMANDS.md 3.3).
- A fill's beat is written into the line buffer a clock after `m_rv` (4.11), while its slot counts from `m_rv`: the head reads
  beat 0, then beat 1, so a miss takes no clock more. A range invalidate takes a clock to look up its last lines.
- **Budget:** 2,600 ALM, 52 M10K (data 32, tags 8, tap queue about 280 bits x `QD` and line buffers 12), 0 DSP.
- **Tests:** a bench with a C DDR3 model (random latency 20-200 clocks, random wait states) over a random image
  that changes between invalidates (as a copy would); random tap streams (a sliding footprint, random strides,
  RGBA8 pairs, TMEM taps, random `keep`) and random invalidates of every kind; every group against the line's
  bytes as the model's rules give them (memory at fill time, kept across a range invalidate when `keep`), order
  kept, no deadlock with the queue full, `NFILL` respected, the model in its own order. Directed: a stale line hit
  (kept, or not kept: the hit clears `keep` and the line stays stale) once or twice, then dropped by kind 4, range
  ends at every place; the random stream rarely reads a stale line twice or a stale line w/o `keep`, so a stale
  bit cleared on a hit (5 failures) and kind 4 dropping only kept stale lines (9) are caught by `--directed`
  only. `tex_l1_xr`: random initial registers. The rate on hits (`--rate`). Taps and invalidates (every kind,
  the copies' ranges, `mdl_hooks.tc_drop`) recorded from the model on cube_tex, fbo and 3D_sample3: the fills
  equal the model's 2-way 32 KB misses one for one.
- **polly2:** `tsp/tex/tex_cache_4p_1c.sv`, `tex_fetch4_ob.sv` (the walker over a request queue); the plan's
  `tex_mem.sv` is not a source (10).

### 6.6 tex_filt (wave 1)

Texel decode and filtering: every format, the TLUT, bilinear and trilinear.

- **Model:** `mdl_tex_dec` (`mdl_unit.h`; formats I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CI4, CI8, CMPR; TLUT
  formats 0-3; the TMEM nibble order `line_4b`), `mdl_tex_lerp`, `mdl_tex_texel`, `mdl_tex_sample`'s mip blend.
- **In:** texel groups (4.7); the TLUT write port (`tl_we`, `tl_a` 12, `tl_d` 16, from the cp's TLUT_LOAD);
  the state port (TLUT format and base per map).
- **Out:** texels (4.7), a request's 4 pixels per word, in request order; the indirect ones also on `itx` to
  tex_addr. Pixels outside the request's mask are 0.
- **How:** decode each tap (8 taps a clock), CI through the TLUT (4096 x 16, `TLUT_COPIES` 4 copies of true dual
  port: 8 reads a clock), lerps `a + ((b - a) f >> 6)` in logic (9 x 6), trilinear `>> 5`; per pixel then per
  request. CI14X2 is not supported (r0, CACHES.md 7): its texels are 0 and the bench skips it.
- **Params:** `PIPES` 2, `TLUT_COPIES` 4. **Latency:** 10 (built; the tev's texel FIFO and tex_addr's credits
  cover it, a dependent request waits that much longer for its indirect texels).
- **Budget:** 3,400 ALM, 34 M10K (TLUT 32), 0 DSP.
- **Tests:** random groups and maps (every format, TLUT format and content, TMEM maps) and random weights;
  every texel against `mdl_tex_dec`, every pixel against `mdl_tex_texel` and the mip blend.
- **polly2:** `tsp/tex/tex_decode.sv`, `tex_filter.sv` (the bilinear, calibrated in section 9).
- **Built** (`fpga/rtl/tex_filt/README.md`): 3,896 estimated ALMs (496 over: 8 decoders with CMPR at full rate,
  the GUEST_FWD 0 byte swap and the mip lane, which the budget did not count; an owner decision, the README lists
  measured options, e.g. the swap at tex_l1's fill, -221 here), 32 M10K, 8.0 levels, 89.2 MHz in nextpnr-mistral;
  latency 10; TLUT 4 simple dual port copies (bilinear CI at one pipe a clock), `TLUT_PORTS` 2 for the plan's true
  dual port; one mip lane (`MIPL` 1, trilinear at 2/3 pixel a clock); no output FIFO by default (`FLG`). r0
  limits: CI14X2, and the TLUT is its own 4096-entry RAM written by TLUT_LOAD only (a PRELOAD over TMEM's palette
  half or palette lines >= 4096 differ from the model).

### 6.7 tev (wave 1)

The TEV: indirect stages, 16 stages, konst and swap, z texture, alpha test, for 4 pixels.

- **Model:** `mdl_tev_setup`, `mdl_tev_shade` (`mdl_tev.cpp`), with the bench's sampler (texels from the
  coordinates, as `mdl_fuzz`'s TEV rounds).
- **In:** the quad stream (4.6) through a quad FIFO; texels (4.7) in request order (indirect ones included); the
  state port (TEV, IND_CMD bump fields, konst, alpha test, z texture groups).
- **Out:** credits to tex_addr; the PE input (4.8) without the fog factor, plus `zf` and `tile` for fog.
- **How:** 4 lanes, one stage a clock (a quad takes `max(1, stages)` clocks); the number of texel words a quad
  takes is the state slot's plan length (`tev_fetch_plan`, computed when the slot loads); the stage
  configuration per slot in MLAB / M10K (3.4); the colour registers per quad in flight; products in logic
  (`(* multstyle = "logic" *)`: the lerp 8 x 8); the bump alpha from the indirect texels (`ind_px`'s `bump`).
  No coordinates: tex_addr makes every request (4.7). Credits: the texel FIFO's free words (at least 20).
- **Params:** `LANES` 2 (or 4: below), `QLG` 6 (a 64 quad FIFO, covers the miss latency), `TLG` 5,
  `TYW` 5 (the tile's y bits, 4.6: `q_tile` / `o_tile` are `5 + TYW` bits as tsp_att's).
- **Budget:** 3,100 ALM, 18 M10K (quad FIFO 64 x about 530 bits, 14; texel FIFO 4), 0 DSP.
- **Tests:** random TEV states (all registers, 1-16 stages, 0-4 indirect stages, z texture, alpha tests) and
  random quads, against `mdl_tev_shade` (colour, z, zf, mask); the bench's sampler records the texels it gives
  the model (in call order) and the DUT gets the same words with random delays.
- **polly2:** `tsp/color_combiner.sv` (calibrated in section 9), `tsp/tsp_shade_v2_pp.sv` (the shade pipeline
  with a skid buffer).

**As built** (`fpga/rtl/tev/`: `crl_tev.sv`, `crl_tev_alu.sv` a lane, `crl_tev_lram.sv` the MLAB copies, each a
`common/crl_mlab.sv`; `fpga/sim/tev/`).

- **Shape:** a barrel of 4 contexts, each issuing a stage every 4 clocks, so a stage a clock for `LANES` pixels.
  A stage: t0 issue, t1 stage words (per slot: ops, IND_CMD, order, ksel, swap tables, konst), t2 texel /
  colours / konst / swaps / bump, t3 register file and operands, t4-t6 `crl_tev_alu` (b - a, c + c[7],
  d + bias +- a; the 9 x 9 product; one sum, then the shift and the clamp as picks of the sum's bits), t7 the
  register write, alpha test, z texture, then the output register. The colour registers of the 4 contexts and
  the slots' initial ones are one register file of MLAB copies (a read port an operand), addressed by a per
  context written bit. A context's next stage reads in t3 the clock its last result is written, so t3 takes it
  from the write registers (a bypass); the write is registered because the write data's fanout to the copies was
  the critical route (47 MHz before). Each ALU component keeps its own copy of the stage's controls (t4-t6,
  `keep`): one copy's fanout to the sums and their shift picks was the next critical route.
- **LANES:** a parameter, 2 (the default, an owner decision: the 4 wide one's ALMs go to the audio DSP) or 4. 4: a context is a quad, a quad of n stages takes
  n clocks. 2: a context is half a quad (pixels 0 1, then 2 3, both reading the quad's texel words), a quad takes 2n
  clocks, flat quads too (the quad FIFO takes one every 2 clocks), half 0's results wait for half 1 in t7.
  `tev_rate` / `tev_rate4` pin it (2n / n clocks a quad, no stalls). 4 costs about 1,780 ALMs and 4 M10K more in
  Quartus (Area, below).
- **What it buys** (`LANES` 2 as it was against `LANES` 4 with the two changes below; the
  clocks of 2 frames; retail: numbers only):

  | Vectors | Stages a quad | `LANES` 2 | `LANES` 4 | Less |
  |---|---|---|---|---|
  | cube_tex | 1.00 | 1,830,185 | 1,828,637 | 0.1% |
  | fbo | 1.00 | 6,389,557 | 6,380,527 | 0.1% |
  | 3D_Light1 | 1.00 | 1,464,500 | 1,462,952 | 0.1% |
  | 240p_menu | 1.00 | 1,001,465 | 1,000,949 | 0.1% |
  | Rayman 3 menu | 1.00 | 4,810,195 | 4,705,447 | 2.2% |
  | Rayman 3 level 1 a | 1.33 | 10,676,083 | 9,917,821 | 7.1% |
  | Rayman 3 level 1 c | 1.31 | 7,415,479 | 6,690,499 | 9.8% |
  | Rayman 3 level 1 f | 1.41 | 8,164,969 | 7,424,767 | 9.1% |

  The TEV is not what limits a frame: at `LANES` 2 it issued in 10-19% of the clocks (homebrew, the menu) and
  28-34% (level 1), and its quad FIFO was full in under 2%. At `LANES` 4 level 1 a's clocks (9.92 M) go to: no texels 25%, no quad since the isp
  works 25%, the cp alone (records, states, tiles) 23%, issue 15%, copies 7%, tsp_att 2%, drains 2%; the menu's: no
  texels 67% (tex_l1 waits on its fills in 59% of all clocks). The homebrew's: copies 40-53%, no texels 25-46%.
- **Not the next limit:** `TLG` 6 with 64 credits is 0-0.2% (the same clocks on the homebrew and the menu). The fog
  and the PE hold the TEV in under 0.05% of the clocks. A texture front end of 4 pixels a clock (`PIPES` 4, not a
  working configuration: `t_pl` is too narrow, its texels are wrong, so its clocks are an estimate) takes 7% off
  cube_tex, 6% off the menu, 4% off level 1 a. `DIV` 4 (tsp_att's divide): 0.1% or less.
- **Order and credits:** a quad enters the first free context once all its texel words (the slot's plan
  length, computed in the 2 clocks after the slot's words) are in the texel FIFO and it ends after the quad
  before it: `left` counts down to that one's last issue (+ 3), and a quad of n stages may enter when n > left / 4,
  so quads leave in order. (It was the next context in ring order: a quad that came late waited up to 3 clocks for
  its turn, 1-14% of the clocks of the vectors above, most of them clocks it would have waited anyway.)
  When a quad leaves, its words go to a counter that gives one back a clock on `tx_cr` (a word a pulse, 4.7: tex_addr's `cr_v`); the FIFO's own
  free count moves at once. The texel FIFO is 32 words (`TLG`), the quad FIFO 64 quads (`QLG`); the texel FIFO
  bounds textured quads of many stages (section 12).
- **Latency:** 4n + 4 clocks from a quad's entry to `o_v` (n stages, 1 if `sm` is 0), plus about 3 through the
  quad FIFO and the texel wait; LANES 2 one more for the second half. Credits 2 or more clocks after `o_v`.
- **Rules** (4.2): a state slot's last word at least 3 clocks before a quad of that slot and no word while one
  is in the TEV (its quad FIFO included); a colour register word holds the pipe a clock only when a
  stage's result is written in that clock (they share the register file's write port; it held it always: 1% of the
  level frames' clocks). No skid: the output is a register, the pipe holds on `!o_v || o_rdy`.
- **Area** in Quartus, alone (9.4, `results/quartus_crl_tev.txt`), `LANES` 4: 5,319 ALMs, 4,287 registers, 17 M10K, 0 DSP,
  114.7 MHz (the worst paths: the context's written bit through the register file to the operands, and the ALU's
  product). `LANES` 2: 3,539 ALMs, 3,022 registers, 13 M10K, 117.9 MHz. The flow's estimate
  (`results/tev.txt`): 5,314 ALMs (5,616 with whole LABs), 20 M10K, 8.0 levels; `LANES` 2 was 3,079 (3,356), 16
  M10K. Over the 3,100 budget either way.
- **fmax** (nextpnr-mistral, its approximate model, 9.1): LANES 2 81.4 MHz, the median of the seeds 1-3 (70.1,
  81.4, 83.5; `results/tev.txt`). The same RTL with a 9 bit tile gave 80.3, 42.0, 38.4 (median 42.0) and the
  branch's netlist 42.0, 82.0, 80.6: one bit of FIFO width moves the median by 40 MHz, so the seeds' spread, not
  the RTL, sets this number. It sits at the 80 MHz rule (9.2) at best, so 100 MHz in Quartus is not shown; the
  critical paths are 70-90% routing (t6's sum and clamp, t5's product). The deepest logic is 8.0 levels alone,
  8.3 in the fit's merged netlist (10 in the merge's netlist: two combinational MLAB reads in one clock, `u_qm`
  then `sl_n`, 9.1).
  LANES 4: 35.4 MHz, one seed (2,680 router iterations); as built no route in 25 minutes. Quartus (above) decides.
- **Tests:** `tev_fuzz` (LANES 2) and `tev_fuzz4` (LANES 4), 40,000 quads each: random states (every
  register, 1-16 stages, 0-4 indirect stages, konst, swaps, bump, z texture, alpha tests that kill), slots
  reloaded while the others run, texels with random gaps against the credits, random back pressure; edge values
  (0 1 127 128 254 255, the 11 bit ends; g and b from 3 values) in half the states and quads and most texels, a
  third of the shaped stages a compare of any width, a quarter of the states one compare stage straight to the
  output (the 16 / 24 bit compares' cascade needs b and g equal and r not); every out word against
  `mdl_tev_shade` (mask, colours of the covered pixels, z, the fog's z), the credits against the texels and
  never above the FIFO's 32; 0 failures (seeds 1-3, `--stall` 0 and 70 too). The tile is drawn over all 10
  bits. `tev_xr`: random initial registers and inputs (SIM.md 5). `tev_rate` / `tev_rate4`: the
  issue rate, flat and textured, 1-16 stages.
- **Planted bugs** (this bench, 20,000 quads, failures LANES 2 / 4; the first bench's 12 are in d8312b7's
  RTL.md): 16 bit compare reads 24 bits 744 / 1425; the 24 bit compare's cascade from g alone 130 / 70; its ==
  from b and g alone 46 / 137; the clamp's 255 test a bit short at scale 2 478 / 803; t6's controls a stage
  early 10141 / 9793; a halving sub's round (255) dropped 428 / 933; scale 2's round 31 14 / 58; bias -128 as
  -256 3839 / 4068; c without + c[7] 4910 / 3747; tswap component 2 from the wrong field 1166 / 1920; a konst
  alpha from the wrong byte 787 / 448; tex alpha from b 3256 / 2283; channel 1 as 0 2760 / 3209; bump << 2 for
  << 3 79 / 95; an indirect stage past the count 139 / 265; the bypass valid without en 170 / 76; the alpha
  bypass on the colour dest 5587 / 2394; no bypass for an alpha register's high bits 286 / 261; a colour
  register word's alpha not written 10290 / 8053; the alpha test's xnor as xor 2148 / 1798; the z texture's 16
  bit bytes swapped 877 / 1360; the z bias' bit 23 dropped 3471 / 4136; every z from pixel 0 13255 / 11670;
  the fog's z coverage by lane, not pixel 2040 / 0 (the same thing at LANES 4); the fog's z pixel of mask 11
  1257 / 1074; a quad's credits a word short (the credit checks). Of the changes for `LANES` 4 (20,000
  quads, `LANES` 2 / 4): no hold for a colour register word 222 / 121; a quad entering without the order check 10254 /
  13734; the countdown 2 short 3776 / 10998. Two are no bug (0 / 0): == excluding > (they
  never both hold) and a saturate at scale 3 (a halved sum cannot reach it).

### 6.8 pe (wave 1)

The PE at r0 lanes and the tile buffers: late z, fog blend, blend / logic, destination alpha, dither, format,
WMASK; the two ping-pong tile buffers with their load, store and clear.

- **Model:** `mdl_pe_px`, `mdl_pe_setup` (`mdl_tsp.cpp`), the late-z part of `mdl_tsp_span`, `mdl_efb_dec` /
  `mdl_efb_enc`; the existing `crl_pe` is the one-pixel reference RTL (combinational, 29 MHz in section 9).
- **In:** the PE input (4.8); the state port (PE group, WMASK); the tile sequencer's commands (begin tile with
  pending clears, swap, store) from the cp.
- **Out:** the z port to isp_hsr (4.5) and `pez_rn`; the other buffer's load / store port (4.9).
- **How:** 4 lanes (a quad a clock), split into at least 3 stages (decode / factors, products, sums and encode);
  a read-modify-write of the colour (and z for PEZ) with forwarding over every stage in flight (polly2 r8 P10),
  so back-to-back quads on one pixel never stall. **r0 deviation (crl_pe4):** no forward. The blend takes 5
  stages at 100 MHz (crl_pe's one stage is 27 LUT levels; the colour word read is a stage of its own since the
  full core's fit, whose worst path was the tile buffer's M10K through the factors' add), so a forward cannot hide it; a quad with a pixel that
  a quad in flight writes waits in A, and a hot pixel takes a quad every 6 clocks. Measured (with 5) back to back (a quad
  offered every clock, `pe_sim`'s summary): `sim_unit` 0.03% of the clocks wait, 3D_Light1 0.84%, cube_tex, fbo,
  240p_menu 0; the fuzz's hot spots 35%. It binds only for ordered (blended) prims of fewer than 4 quads stacked
  on one quad (batch winners are one a pixel), and such prims cost at least 6 clocks of ISP start each (12).
  A forward of D's word into B would make it 4 clocks. Colour plane in 4 banks by (x + 2 (y & 1)) & 3 at y * 8 +
  (x >> 2), so that both a quad and 4 pixels of a row (a 16-byte beat of the DDR3 tile, COMMANDS.md 3.2) are one
  word of every bank: (x & 1, y & 1) banks would put a beat in 2 banks and halve the load / store rate. z in 8
  banks by (x & 3, y & 1) (4.5). Clears at bank width. The fog blend as one product a channel
  (`s + ((c - s) f + 128 >> 8)`, the same bits as `crl_pe`'s two). The factor products in DSP blocks (a trial, 1):
  crl_pe4 alone at 8.333 ns, seed 1, in logic -> in DSP blocks: 4,538 -> 3,272 ALMs, 3,521 -> 3,203 registers, 0 -> 44
  blocks (one a product: Quartus doesn't pair them while blocks are left), 113.8 -> 114.2 MHz. Both factors of a product
  are in the block's own input registers: the fog factor is a copy a product (one word for the 12 became the output
  register of the fog FIFO's M10K, far from the blocks), and the blend factors have only their mux and sum in front of
  them (the colour word is decoded as it is read, a stage before). `tc_rdy` for a SWAP looks at one register for the
  stages A .. D (nothing in F .. S the clock before) and at F's valid.
- **Params:** `LANES` 4 (the quad of the PE input: no other value is built). **Latency:** 7 stages; a quad a
  clock.
- **Budget:** 5,800 ALM, 24 M10K, 0 DSP (44 in Quartus with the trial).
- **Tests:** the existing `crl_sim` flow with this DUT behind the hooks (`tile_begin`, `pe_px`, `tile_end`, and
  `isp_z` through the z port): `sim_unit` and the program vectors, 0 mismatches; a fuzz like `sim_fuzz` with
  quads (random states and quads against `mdl_pe_px`, many quads on one pixel back to back, random stalls), and
  SIM.md 4's planted bugs.
- **polly2:** `tsp/tsp_blend.sv` (2-stage blend, 125 MHz in Quartus), `buffers/color_tile_buffer.sv`; r8's
  `rtl/v1/tsp/p2_pp_blend.sv` and P10 forward; the plan's `peel_tile_buffer.sv` is not a source (10).

### 6.9 Wave 2: common rules

Wave 2 builds the five units that turn wave 1 into a core, then the core itself. Each unit agent works as in
section 11 (branch `skmp/rtl-r0-<key>` off `skmp/rtl-r0-w2`); the core (6.16) and the glue (6.15) come after,
on `skmp/rtl-r0-core`. Interfaces: 4.10-4.17.

- **The budgets are hard.** Wave 1 is already over (13: the ledger at 86.1% with wave 2 at budget). A wave 2
  unit merges only at or under its ALM, M10K and DSP budget (whole LABs, 9.1); a unit over it is cut (a lane
  parameter, a slower rate) before it merges, never paid by another unit's budget. The five: fog 700 / 1 / 0,
  copy 2,000 / 4 / 0, cp 3,000 / 70 / 0, mem 1,000 / 8 / 0, board 2,800 / 16 / 0.
- **Exact.** fog, copy and cp give the bits of their model functions for the same inputs; mem moves bytes
  unchanged; the board's VI and audio are not GameCube outputs and have their own C reference (6.14).
- Products in logic (`(* multstyle = "logic" *)`), no DSP block in wave 2.
- The common done criteria of section 6 hold. Retail rule (11): Rayman 3 vectors run locally only,
  under `nullgc-build/rtl-scratch/r3vec/`; only numbers go into the tree.

### 6.10 fog (wave 2)

The fog factor of a quad, between the TEV and the PE (4.17).

- **Model:** `mdl_fog_factor(&s->fog, x, s->ofs_x, zf)` (`mdl_fog.cpp`, in `mdl.h`) with the state of
  `gx_fog_setup` (setup/fog.cpp) and `ofs_x = (BP_SCISSOR_OFS & 0x3FF) * 2` (`mdl_pe_setup`); `x` = 32 tx + 2 qx
  (tx = `tile` bits 0-4), `zf` the TEV's `o_zf` (the z texture's z, else `gx_fog_z`). The model calls it with
  type 0 too (0); the unit gives 0 there.
- **In:** the TEV's output (4.17) with `i_rdy` from a flop; the state port (4.2): BP 0x59 SCISSOR_OFS, 0xE8
  FOG_RANGE, 0xE9-0xED FOG_RANGE_K, 0xEE-0xF1 FOG0-3, kept per state slot (about 220 bits a slot: in MLAB, 3.4).
- **Out:** the PE input (`in_*`, 4.8) with `in_f` (9 bits, 0 .. 256); every other field unchanged.
- **How:** the steps of `mdl_fog_factor`, a stage each where the levels need it: the 24-bit `b - (z >> bsh)`
  and its leading one; the reciprocal `rcp12` (the 256 x 17 ROM, the 9 x 3 slope product: one M10K, 256 x 40
  simple dual port, entry i = {rom(i) 16 bits, rom(i) - rom(i + 1) 9 bits}, so one read a quad; or the orthographic
  12 x 12 product); `a R` (12 x 13); the range factor (|x + ofs_x - center|, the 13 x 5 lerp of the k table, the
  12 x 12 product); exponents (10 bits signed, held at 255, clamped at 0); `fsub` (the 16-bit sum with 2 guard
  bits and a sticky); the curve (11 x 12 square, the 256 x 7 exp table: logic ROM, about 50 ALMs). Five products
  in logic. The quad's other fields ride along in the stage registers (or a FIFO of the latency's depth in MLAB),
  so the unit is a stream stage of fixed latency with a skid at its output.
- **Params:** `LAT` (stages, 4-6, the agent's choice). **Latency:** `LAT` clocks; a quad a clock, any stall
  pattern.
- **Budget:** 700 ALM, 1 M10K, 0 DSP. The payload (about 250 bits) costs registers a stage: keep `LAT` small and
  let the flops pack with the products' LUTs (9.1's FF / 2 floor is the check).
- **Tests:** `fog_fuzz`: random fog states per slot from `fuzz_fog`'s distribution (export it from `mdl_fuzz.cpp`
  as `mdl_fz_fog(u32 seed, gx_snap*)` in a `//fog exports` block at the file's end: every register random, the
  exponents a and c near each other, a or c 0, the exponent range's ends), every 4th state with range fog;
  random quads (all 10 tile bits, qx, zf over 24 bits and at the reciprocal's 2048 steps), slots reloaded between
  quads (the 4.2 rules: no quad of the slot in the unit); every `in_f` against the model and every other field
  passed through, random gaps and back pressure; `fog_xr` (random initial registers); `fog_lint`. Golden: the
  quads of `sim_unit` and `cube_tex` through the `pe_px` hook's `f` (the model's factor) and the TEV's zf from a
  recording of `mdl_tsp_span` (or the fuzz alone if the hook lacks zf: say so). Planted bugs: the sticky bit
  dropped, the 255 hold, `x | 1` as x, the ROM slope's sign, type 6 / 7 as 4 / 5.
- **polly2:** none (polly2 has no GX fog); the skid is `crl_skid`.

**As built** (`fpga/rtl/fog/`: `crl_fog.sv`, `crl_fog_rcp.sv` the reciprocal table; `fpga/sim/fog/`). **Over its
budget: 1,319 estimated ALMs against 700** (below).

- **Shape:** the quad's other fields (247 bits) go into a FIFO of 32 (`QLG` 5) as it is taken, in MLAB; tile x, qx
  and zf go down a free running pipe of `LAT` 20 (s0 - s17, s4r and s10a, the steps in the file's header: a product a
  stage, the reciprocal's M10K w/ its output register, the normalizers, fsub in 4, the curve in 3), whose factor goes into a 9 bit FIFO in order. The output register takes
  the head word once its factor is in; `i_rdy` is a flop (free words), so the input waits only on the output. No
  `crl_skid`: the FIFO and the output register are the skid. A quad a clock (`fog_rate`: 4,096 quads in 4,117
  clocks), 21 clocks from a quad taken to `in_v`. `idle` (4.16): no quad in the FIFO or the output register.
- **LAT 20, not 4-6:** with the payload in the FIFO a stage costs only its own registers (about 30 bits), so the
  8 level rule sets `LAT`, not the payload. 6 stages would put two products or a product and its normalize in one.
  What the core sees: 21 clocks more from the TEV to the PE and up to 32 quads between them (31 in the FIFO, 1 in
  the output register; the bench checks the bound). The FIFO holds every quad in the pipe for any `LAT`: a quad has its
  place from the clock it is taken, `i_rdy` counts the places (`nq` = the quads in the pipe + the factors in, an
  assertion; proven for every input sequence by induction, yosys `sat -tempinduct`), and the pipe never waits. What
  `LAT` asks of `QLG` is only the rate: 2^`QLG` of at least `LAT` + 4 (24 of 32). Nothing in the core counts on a fixed latency there: the cp's
  drains (6.12) wait for `pipe_idle`, which has the fog's `idle` (4.16), and the late-z drain counts PEZ prims at
  the PE (4.5: `pez_em` / `pez_rn`), so the deeper buffer only makes those waits longer.
- **Memories:** the reciprocal table is one M10K (256 x 36 of a 256 x 40 block: rom(i), the slope and 3 times the
  slope, so rcp12's 9 x 3 product is two picks and a sum). The FIFO is 25 slices of 10 bits: yosys maps the 247
  bit wide memory to 7 M10K (its 5% floor), a 32 x 10 slice to MLAB. Per slot state (4.2) in 7 LABs (SCISSOR_OFS,
  FOG_RANGE, b's low 20 bits, a, c, RANGE_K's halves at {slot, register}, each read at one stage) and in flops (b's
  high 4 bits, bsh, ortho, type).
- **Area** (`fpga/synth/results/fog.txt`): 1,290 ALM estimated, 1,319 with the MLABs as whole LABs (21 LABs: the FIFO
  13, the factors 1, the state 7), 1,088 FF, 1 M10K, 0 DSP, 8.0 levels. Where it goes (each measured by taking it out
  of the first full rate version): a R 142, m k 139, the square 107, the exp table 36; the range factor in all (d, the
  k pair, the lerp, k's normalize, m k, its exponent) 377; fsub and the shift to r about 200; the MLABs 210. The FIFO,
  the state and the five products are already about 650 before a subtract, shifter or normalizer, so no rewrite of
  this unit at a quad a clock comes to 700. Tried and dropped: products as rows of carry chain adders (yosys makes LUT
  trees of them: 159-328 against 131 for its booth 12 x 12), 11 x 11 w/ the leading ones folded (139, 11 levels), a
  symmetric squarer (88 but 9 levels).
- **What would fit, owner decisions** (6.9: the unit does not merge over its budget):
  - the budget moves to about 1,320 (the ledger then about 620 more over the 85% line);
  - a quad every 2 clocks (the TEV's rate at `LANES` 2, 6.7; a loss at 4) shares a R / m k,
    the two normalizers and the two wide shifters: estimated 200 less, about 1,100 (not built);
  - Rayman 3 (3 level vectors run locally, 2 frames each; only counts): fog on 17-50% of the written pixels, all
    type 2 (linear), no range fog, no ortho. Range fog (377), exp / exp2 (about 150) are the unused parts there, but
    leaving them out is not the model's bits for other programs.
- **fmax** (nextpnr-mistral, its approximate model, 9.1): 91.6 MHz, the median of the seeds 1-3 (91.6, 88.1, 94.3).
- **Tests:** `fog_fuzz` (4,000,000 quads), `fog_fuzz_stall` (`--stall` 70), `fog_fuzz_nostall`, `fog_xr_s1` /
  `_s2` (random initial registers and inputs), `fog_rate`, `fog_press` (the output's ready in every pattern of 12
  clocks and every stall / run of 1 - 48 clocks, the input never waiting: 1,023,840 quads, none lost, no clock w/o a
  quad at the output once the first is out, 32 in the unit seen), `fog_unit` (golden, below), `fog_lint`, `fog_xr_lint`;
  `glue_lint` wires it between the TEV and the PE port to port (6.15). States from `mdl_fz_fog`
  (fuzz_fog's registers; `rfog` moved out of fuzz_fog, the model fuzz's output byte for byte the same), every 4th w/
  range fog, plus edges it seldom makes together: a small exponent, a's mantissa 0, b under 2^(24 - bsh) (den of
  any width, den 0), k entries 0 or powers of 2, a cancel probe (ze within a step of c at a small exponent: 2047;
  half of them a step probe, ze 2048 2^e against c 4092-4095 at e - 1: a difference of 4-16 eighths of a step at
  every exponent under 14), a tiny ze probe (ze that is 0 by the e <= 0 rules against a negative c at 114-127, c's
  low mantissa bits 0 half the time, every k one power of 2 half the time) and a carry probe (a positive w/ a large
  exponent, c negative at 254-255: the sum's carry out of 255 is 0); half the others w/ c's
  exponent moved so that some z is in the curve. zf: 24 bits, the reciprocal's 2048 steps in turn, near b << bsh,
  den 0, powers of 2, and half the quads bisected to where the factor crosses a random value (about 20% of the
  factors are neither 0 nor 256). Slots reloaded between quads (4.2), shuffled w/ words of other units; random gaps
  and back pressure, now and then a pause (the unit drains w/ its output stalled); every out word against the model
  and every field passed through; `idle` every clock against the quads taken and not out. 0 failures.
- **Golden** (`fog_tb --ngv`, `fog_unit` on the golden unit test's vectors): the vectors through the model; the span
  hook gives each quad w/ fog on its x and its fog z as `mdl_tsp_span` makes them (`mdl_att_quad`, `gx_fog_z`), its
  state's words (from the state header) go to one of the 4 slots (loaded w/ the unit empty), `in_f` against
  `mdl_fog_factor`, and that against the `pe_px` hook's factor for every pixel the quad writes (so the bench's x and
  z are the model's). The unit test: 3,893 quads (2,330 w/ range fog, 861 exp / exp2, 3,743 neither 0 nor 256),
  9,099 pixels against `pe_px`, 139 slot loads, 0 failures. Left out: the 4,011 quads w/ a z texture (their zf is
  the TEV's, which the hook doesn't give and the bench would need the texture unit for: the fuzz covers them, the
  unit doesn't tell the two apart). The homebrew programs (cube_tex, gl2gears, fbo, 3D_Light1, unlimited3d,
  3D_CubedTileDemo: 2 frames each) draw no fog.
- **Planted bugs** (`fpga/sim/fog/plant.py`, 400,000 quads, failures): the sticky bit dropped 2750; a R's exponent
  not held at 255 2159; x | 1 as x 992; the rom slope's sign 1797; types 6 / 7 as 4 / 5 18281; e 0 w/ m 2048 kept
  124; the round w/o the carry 3113; no 2047 when the difference wraps 1894; ortho m kept at e <= 0 490; k 0 as 1
  586; the lerp w/o its + 16 272; k[2j + 2] from word j + 1 22156; c read from slot 0 88202; bsh 24-31 as bsh & 15
  4104; F + (F >> 7) w/o the >> 7 113070; no 0 on a carry out of exponent 255 2862; the wrap to 2047 only at he
  under 11 84; `idle` w/o the output register 1751; the rom w/o its output register 4196; k[i] of the quad after 8704;
  the aligned smaller of the quad after 12558. `i_rdy` a word late (the FIFO overruns) and the factor's valid a stage
  early stop at the simulation assertions; w/o them 23913 and 171836, in `fog_press` 282503 and 275627. A FIFO of 16
  (`QLG` 4, less than `LAT` + 4) loses nothing but leaves 90362 clocks of `fog_press` w/o a quad. The carry and
  wrap rules were 0 and 2 at this size before the carry and step probes (the full `fog_fuzz` caught the first), the
  2048 rule 0 before the tiny probe's c and k edges, `idle` 1 before the pauses. `fog_unit` also catches x | 1 as x
  (320).

### 6.11 copy (wave 2)

EFB copies to the XFB and to textures, and the clears after them (COMMANDS.md 7.3, 9.2).

- **Model:** `mdl_copy(m, st)` (`mdl_copy.cpp`): `copy_xfb`, `copy_tex`, `ring_walk`, `filt`, `xfb_row`, `tex_px`,
  `copy_clear`, with the source `mdl_efb_rd` (the EFB tiles with the pending state applied), `mdl_efb_dec`,
  `mdl_efb_enc`, `gv_wmask`, and the cache drops it makes (`mdl_tc_drop` kinds 3 and 4; the `tc_drop` hook
  records them). The unit's results: guest RAM, the EFB tiles in DDR3, the per tile state, the copy ring, the
  invalidates.
- **In:** the copy command port (4.14); the tile state port to the cp (4.13); its memory master (4.11): EFB reads,
  guest RAM and staging writes, the clears' read-modify-writes; `wr_idle`.
- **Out:** the invalidate port of tex_l1 (`inv_*`, 6.5: kind 4 once before an XFB copy writes, kind 3 a written
  block row of a texture copy with the model's range; crl_core muxes it with the cp's, 6.15); `cy_done`.
- **How:**
  - **Walk.** The source grid (`gw` x `gh`: XFB w rounded up to 16 by h; texture whole output blocks, twice that
    with the box filter) is walked in the model's ring order, strips of 16 grid columns left to right, each in
    16-row tiles top to bottom, ring tile `(g * nty + ty) & 1`: no other order gives the model's ring values (a
    grid pixel outside the rect reads the ring; the odd column of strip 0 reads what the previous copy left). The
    ring is 512 x 32 (2 M10K), read and written a pixel a lane a clock.
  - **Source** (`crl_copy_fetch`, `crl_copy_rf`). A strip's source row is its 16 pixels from x0 + 16 g and the 2
    before (pair 0: the XFB chroma's left, below), clamped to the EFB: up to 5 beats in 1 or 2 bursts (a tile
    edge). Ahead of the walker the fetcher gives each filtered grid row a decision, the row file slots of its taps
    p, c, n (`filt`'s rows: the rect clamps, then the EFB's) and, on the last row of an odd height with the stale
    line, line `sl`; a tap's row not in one of the 4 slots is loaded into the next (round robin). A load record
    tells the row file writer its slot, beats, the tile state set to merge with (2 sets of the 2 tiles a row spans,
    read through `ts_*`) and the last decision that reads the slot's old row (the slot is written once that
    decision passed the walker's S0). The writer merges each pixel `(w & ~CMASK) | (CVAL & CMASK)` with its tile's
    CPEND, ZVAL with ZPEND (`mdl_efb_rd`); the row file is 4 slots x 9 pairs x 48 bits (MLAB, 3 async read ports).
    The load record's FIFO has its head in a register (the writer's x and the read FIFO's pop start there, not at an
    MLAB). Which pairs take the stale line comes from registers of the strip and of the row.
    Reads go into a 32 beat FIFO (`crl_copy_fq`, MLAB) and are issued only with room for all their beats. A request goes to the port's
    registers when no command stands there, else into a holding register; its ack never waits for the port's ready.
  - **Memories.** M10K: the ring (2) and the gamma ROM (1). Async read MLABs: the read FIFO, the row file and the
    filter tables (`crl_copy_ar`, a copy a read port), the line buffer, each w/ ramstyle `MLAB`. Quartus 25.1
    leaves an async read memory in registers w/o that style, in a generate loop, or w/ more than 2 read ports:
    the first netlist's FIFO took 1,820 ALMs and its row file 1,783 in Quartus' fit (below). yosys' flow has no
    MLAB style, so the FIFO's read pointer is Gray coded (a LUT on its address): w/ a binary pointer yosys moves the
    pointer register into a registered read port and maps the FIFO to 4 M10K.
  - **Pixel** (`crl_copy_walk`, S0-S6, one enable). `mdl_efb_dec` of the PE_CTRL format (z copies: the z word
    as RGB8); the filter's 3 x 3 products as nibble tables (a 16 x 12 table a tap of `wp`, `wc`, `wn` times the
    nibble, filled at setup in 16 clocks: lo + 16 hi), the sum cut to 15 bits, `>> 6`, 255; gamma (2 x 256 x 8
    ROM, 1 M10K, one read port: an item's 3 PX lookups take 3 PX clocks); y u v (`rgb_yuv` as shifts and adds,
    16-bit sums, two levels of three-term adders). XFB: chroma `(left + 2 even + odd) >> 2` with left the pixel before
    the pair; for a strip's
    first pair the walker runs pair 0 (the previous strip's last column, from the row's 2 extra pixels) through
    the pipe w/o writing it, in place of a column buffer. Texture: `tex_c`, the box
    filter's 4-pixel averages a byte, the format's bytes (`copy_tex`'s switch, every format 0-7 and the z ones,
    unknown formats write nothing), blocks of 32 bytes (RGBA8 64: the AR half at +0, GB at +32).
  - **XFB lines.** A strip's output line i lerps grid lines `pos >> 8` and the next (`pos` 19 bits, `s` from
    YSCALE when bit 10, else 256; the 9 x 8 lerp a byte), field modes 0-3 as `copy_xfb`; it is the strip's 32
    bytes of the line (16 pixels of YUYV), at `dst + k stride + 32 g` (k the written line's number). The copy
    stops at the first written line not in RAM (`mdl_ram_ok(la, 2 gw)`). A line's tests (it and the next written one
    in RAM, the last line) are registers made at the step from the line before, against the limits a line less.
  - **Write order.** The model writes XFB lines row-major and texture blocks in 16-output-pixel strips; the walk
    writes XFB strip-major and, with the box filter, a texture strip as two halves (an output strip is 2 grid
    strips). The bytes differ only where two writes hit one 32-byte line: (a) XFB with `S = stride / 32` < `gw /
    16`: the unit skips chunk (g, line k) when `g >= S` and line k + 1 is written (line k + 1's chunk g - S
    overwrites it in the model's order), which leaves every byte with its model writer; (b) a box filter copy
    with `stride < nbx * bsz`: the unit writes each output strip's first half to the staging area (EFB_BASE +
    0x380000, block row r at r * 128), then, walking the second half, writes for each block row the first half's
    blocks (read back from staging, after `wr_idle`) and then its own: the model's order exactly. Texture copies
    without the box filter already write in the model's order. The fuzz draws these strides (a quarter of its
    copies), so both paths are tested.
  - **Rows in RAM.** Texture: the block rows written are the first `nr` with `mdl_ram_ok(dst + r stride, nbx
    bsz)`, counted first (a row a clock in two steps: its end, then the compare); after each written row an
    invalidate kind 3 of `[dst + r stride, + nbx bsz)` (they may all go after the last write: texturing is idle during a
    COPY). XFB: invalidate kind 4 before the first write.
  - **Clear** (BP_COPY bit 11), after the copy's writes: the rect and the odd-height / odd-y row shapes of
    `copy_clear`; a tile wholly inside (and z not written or the z function `always`) merges into its state
    (`ts_we`: CVAL / CMASK under the write mask, ZPEND / ZVAL); any other tile it touches is flushed (`fl_*`) and
    its cleared pixels written in DDR3: colour `(w & ~wm) | (cv & wm)` (read-modify-write when wm is not
    0xFFFFFF), z with the z test of the clear (`mdl_ztest(zfn, zv, old)`).
  - **Setup.** A command word is taken into a register, a clock later it stands in its place; after the last one a
    clock each for that, the output size, the blocks and the static state, then the filter tables (16 clocks, the
    rows in RAM beside them): the walk starts 21 clocks after the last word, later only w/ more than 13 block rows or
    a slow `inv_rdy`. The clear's rows are made of the words in steps too, long before it starts.
  - Guest RAM byte order: lines reversed for GUEST_FWD 0 (COMMANDS.md 3.3): a 32-byte guest line L is the two
    beats at `guest_top - 32 - L`, bytes reversed; every guest write of the copy is a whole aligned 32-byte line.
  - **Output order.** XFB: a strip's rows go into a 4-row line buffer (MLAB) and `crl_copy_xfb` makes the lines
    behind the walker (`LL` lerps a clock); the walker holds a row whose slot a line still reads, and waits at a
    strip's end for its lines. Texture: the walker stops after each 16 x 16 tile and `crl_copy_tex` writes the
    tile's whole blocks from the ring (block rows < `nr`), then the walk goes on: output is not overlapped with
    the walk.
  - **Writes.** Every write goes through a line register (8 groups of 4 bytes, the line's phys order: GUEST_FWD
    0 from the end, bytes reversed): a 32-byte line is a 2-beat burst, a clear's beat a 1-beat write with byte
    enables. The master gives a full line writer the port before a read.
- **Params:** `PX` 1 (grid pixels a clock: 1 or 2), `LL` 2 (lerps a clock: 1, 2, 4). `PX` 2 works (the
  `copy_fuzz_px2` bench) at 4,168 estimated ALMs (4,340 w/ whole LABs, `LL` 4: 415 more than `PX` 1); `PX` 1 is
  the fallback of the plan and crl_core's default (6.16; an owner decision, 12). **Latency:** not pinned;
  `copy_fuzz` reports clocks a copy (`PX` 1: `copy_gold_fbo`'s 6 copies 2.34 M clocks, the longest 679 k; the
  directed set's longest 211 k; `PX` 2 about 0.6-0.85 of those).
- **Rates** (`copy_fuzz --rate --stall 0`, `PX` 1, 640 x 448 from a random EFB, clocks a copy at 100 MHz; the
  plan's 1.4 ms is an XFB copy at `PX` 2):

  | Copy | Clocks | A pixel | ms |
  |---|---:|---:|---:|
  | XFB | 324,670 | 1.13 | 3.2 |
  | XFB, gamma 1.7 | 1,288,221 | 4.49 | 12.9 |
  | XFB to 480 lines (YSCALE 239) | 403,781 | 1.41 | 4.0 |
  | texture RGBA8 | 629,205 | 2.19 | 6.3 |
  | texture RGB565 | 467,496 | 1.63 | 4.7 |
  | texture I8, box filter | 628,991 | 2.19 | 6.3 |
  | XFB + clear, z always (whole tiles merge) | 326,400 | 1.14 | 3.3 |
  | XFB + clear, z test (every tile read and written) | 2,108,201 | 7.35 | 21.1 |

  Gamma: one ROM read port, an item's 3 `PX` lookups take 3 `PX` clocks plus one. A texture tile is written
  after the walk leaves it (not overlapped): 2-3 clocks a pixel. A clear tile that doesn't merge is 2 passes
  (colour, z) of a read and 8 clocks a beat (4 words and 4 fillers through the line writer). Each is a rate an
  area cut would trade (a second gamma ROM: the budget's spare M10K, 3 clocks an item).
- **Budget:** 2,000 ALM, 4 M10K (ring 2, gamma 1, a spare), 0 DSP.
- **Numbers** (synth.sh, 3 seeds, `results/copy.txt`): 3,824 ALM (3,925 w/ whole LABs, the ledger's), 3,659 FF,
  3 M10K (ring 2, gamma 1), 737 MLAB cells (47 LABs), 0 DSP, 13.0 LUT levels, 63.7 MHz (seeds 64.6 / 63.7 /
  60.2). Quartus 25.1 fit of the same netlist in synth.sh's register harness (a cross-check, not the ledger's
  number): 3,276 ALMs for the unit (the harness 233 more), 4,426 registers, 7 M10K (the ring 2, gamma 1, and
  Quartus' own choice of M10K for the 2 small FIFOs and 2 of the walker's delay lines), 84.9 MHz (slow 100C
  model). The first netlist was 7,524 ALMs and 70.0 MHz there (its FIFO and row file in registers: Memories,
  above). **Over the budget (2.0x in the flow, 1.6x in Quartus) and over 8 levels: an owner decision.** By module
  (`--hier`, which sums to more than the flat netlist): walk 681 (decode, filter, gamma, y u v, chroma, ring /
  line buffer; and 18 table copies, 6 each), tex 622 (block addresses, box filter, formats, staging), top 625
  (command words, the decoded state, nr, invalidates, the master, the line writer), fetch 539, xfb 515 (lines, 2 9
  x 8 lerps, rule (a), the RAM end), clr 468, rf 186 (and 3 copies, 73 each), fq 79, the small FIFOs 45. More
  than half the estimate is 2,190 carry bits and the small LUTs of the compares and muxes around them
  (addresses, row / column clamps and range tests) spread over the five engines: no one part is the overage.
  Reaching 2,000 means a different unit (one address datapath shared by the engines, the per-copy geometry
  narrowed into setup, the clear and texture output at a lower rate), not a trim of this one: the review pass took
  97 ALMs (the texture line address kept as a counter, the clear's beat registered, the EFB base concatenated (4
  MB aligned), the walker's decode a stage later) and 1.1 levels.
- **Tests** (`fpga/sim/copy`): `copy_fuzz`: the copy registers from `fuzz_copy`'s generator (`mdl_fz_copy(u32
  seed, gx_snap*)` in the `//copy exports` block of `mdl_fuzz.cpp`, on a RAM of RAM_SIZE), a random EFB with random
  pending states (in the bench's DDR3 model and its tile state table, which plays the cp on `ts_*` / `fl_*` w/
  random delays), random guest RAM, a random ring (through `cr_*`), random DDR3 latency and wait states,
  a write queue in front of DDR3 (a taken write beat lands a random 1 to 8 + stall clocks later in order, now and then
  and for half the staging area's beats up to 2,000; a read sees DDR3 as it is, so stricter than the port's
  order, 4.10; `wr_idle` when the queue is empty: `cy_done` w/ a beat in the queue or on the port is a
  failure), random `inv_rdy`; after each copy the bench compares every guest
  RAM byte the model changed or the DUT wrote, every EFB tile and tile state, the ring, and the invalidates (as a
  multiset) with `mdl_copy` on the same state; GUEST_FWD 0 and 1 (`copy_fuzz_f0` / `_f1`, 300 copies each,
  `copy_fuzz_nostall`). Directed (`--directed`, 845 copies): XFB strides S 0, 1, 2, 3 and 5 at gw 48, odd x,
  odd and even heights with each filter clamp (the stale lines), y scales 1, 255, 256, 257, 511, 1024 lines at
  s 255 / 256 (the 19-bit position), field modes 1-3, copies reaching the end of RAM (also w/ S 1-3 under gw /
  16 and field modes: rule (a) where line k + 1 is past RAM), S 1-3 w/ field modes 2 / 3 and y scales 200 / 256
  / 300, every texture format w/ and w/o the box filter from every EFB format (the z ones), box filter strides
  under a row (staging), clears of every shape (odd h, odd y, the bottom clamp, partial and whole tiles) w/ 5 z
  modes, every z function w/ z update, and clears whose whole rows end on a tile's last row (yf = 31, 63, 527: the
  whole tile test's edge). A z test at equality is not a case: a pass or a fail there writes the word it read.
  Then clears of 1 to 18 rows from odd and even y up to the EFB's last row, the stale line on each block shape at
  heights 3 to 47 w/ and w/o the box filter, XFB copies of odd widths and heights at strides 0, 1, 3, 7, and texture
  rows that end at the end of RAM or a line past it. `--chain n`: n copies back to back, the next one's words offered
  while one runs, compared after the last (`copy_chain`, `copy_chain_dir`). `--reset p`: p % of the runs are cut by a
  reset at a random clock first, what was on the port dropped, then run whole (`copy_reset`: 90 of its 150 copies);
  `--ram`, `--lat`: a small guest RAM with the copies in it and around its end, DDR3's latency (`copy_small_ram`:
  64 KB, 1 to 3 clocks, chains of 3). Simulation assertions compare every
  registered form with the one it came from (the stale line's lanes, the lerp, the rows' ends, a line's tests, the
  clear's rows, the blocks).
  `--rate`: the rates above. Golden (`--gold`, recorded
  at test time): `copy_gold_unit` (7 copies, GUEST_FWD 1 and 0), `copy_gold_fbo` (6), `copy_gold_cube_tex` (2):
  the model runs the vector, each COPY goes through the DUT with the model's state loaded; 0 differences.
  `copy_fuzz_px2` / `copy_dir_px2` (PX 2, LL 4), `copy_fuzz_xr_s1` / `_s2` (random initial state), `copy_lint`.
  Planted bugs (`plant.py`, failures out of 60 random / 845 directed copies): ring tile parity 58 / 781, the
  chroma's left not carried across a strip 20 / 518, the filter sum w/o the 255 clamp 40 / 58, the sum cut to
  14 bits 41 / 57, CMASK inverted 27 / 363, an 18-bit line position 0 / 0 (the line tests' assertion sees it, twice),
  the overlap predicate g > S 0 / 32, the clear's pair parity 4 / 164, the box filter `>> 1` 12 / 94, box filter
  overlap w/o staging 0 / 7, the invalidate range a line short 27 / 270, `cy_done` w/o `wr_idle` 42 / 744, the
  staging copy-back w/o its write wait 0 / 9, the clear's z test greater as less 0 / 8, the whole tile's rows to
  `yf >= by1` 0 / 24, rule (a) w/o the end of RAM 0 / 6, rule (a)'s next line w/o the field step 0 / 9. In the
  registered forms: the stale line's last pairs of a strip 3 / 49, its pair 1 in an 8 pair tile 0 / 26, a row early
  5 / 107; the lerp w/o its rounding 12 / 42; a row's end compared before its sum 6 / 26, the last copy's compare kept
  5 / 15, no block row count 24 / 246; the load record's head taken only on its pop, or valid after the last one:
  hangs; the copy-back's line a word late 0 / 10, its word not held 0 / 10; a line's end of RAM a line late 2 / 7, the
  last line a line late: hangs; a clear's 2 rows from an odd y w/ the bottom clamp 0 / 5, its last row of 16 0 / 33;
  the setup not waiting for the last word 13 / 15, for the blocks 13 / 15, a word's place a clock late 60 / 845.
  Seen only by the third run (60 random copies, each run cut by a reset first, 64 KB of RAM, a latency of 1 to 3; 0 / 0
  in the others): after a reset the beats to come still counted 3 (hangs), the words taken 5, the line writer's groups
  3 (hangs); RAM always 24 MB in the rows' ends 7, in the line tests 18.
- **Deviations:** `PX` 1 (above); gamma 3 PX clocks an item plus one (one ROM read port); the chroma's left by
  pair 0, not a column buffer; texture output after each tile, not overlapped; EFB staging copy-back waits
  `wr_idle` once a block row (the port keeps one master's order, so it is a margin; the bench's write queue,
  which doesn't, tests it).
- **polly2:** none (polly2 has no copy unit); the ring in `crl_sdp`.

### 6.12 cp (wave 2)

The command processor: the ring, the commands, segments, the tile sequencer, the setup and state stores, the per
tile state, TMEM loads, the registers.

- **Model:** `mdl_cmd` (`mdl_cmd.cpp`): every command, NW and address-byte checks, error codes 0x01-0x06 and
  0x08 (JUMP), `run_segment` (table order, load or synthesise, store what changed, ZDEAD), `state_get` (slots by
  header, groups), `tmem_load` with `pre_nib`, `tlut_load`, EFB_RESET, `mdl_efb_rd` / `mdl_efb_wr` /
  `mdl_tile_flush` (the aperture); `gold_prim`, `gold_state_get`, `gold_seg_parse`, `gold_seg_tile`,
  `gold_tile_refs` (fpga/common/gold_read) for what each record holds. The cp's results: the prim refs per tile in
  list order with their records and states, the tile ops (BEGIN, LOAD, SWAP, STORE) and their planes and values,
  the per tile state after every command, the TMEM image and TLUT, the invalidates, the registers.
- **In / out:** the register port and `irq` (4.15); the memory master (4.11) and `wr_idle`; the prim refs to
  isp_raster (`pf_*`, 6.1: `pf_prim` the setup slot, `pf_slot`, `pf_tile` tx | ty << 5, `pf_eot`, `pf_flush`);
  the setup store's two read ports (4.1, `PR_LAT` 2: port A words 0-21 for isp_raster, port B all 48 quads for
  tsp_att); the state port (4.2) to every unit; the PE's tile commands (`tc_*`, 4.9) and its dirty bits; the tile
  engine (4.12); the copy (4.14) and its tile state port (4.13); tex_l1's invalidates (kinds 0-2), its
  `guest_top`, `guest_fwd`, `tmem_base`; tex_filt's TLUT port (`tl_*`) and `guest_fwd`; `front_idle`,
  `pipe_idle` (4.16); `srst` (soft reset, 6.15), `sgate` (its gate, to mem), mem's `idle` and `beat` (PERF 31).
- **How:**
  - **Registers:** COMMANDS.md 2 plus 4.10's (DBG, the r0 PERF set); RING_WPTR is the doorbell. APER_DATA: a
    read waits for the word (`rg_rdv` late); x >= 640 or y >= 528 reads 0 / ignores a write; a write to a tile
    with pending state flushes it first (tile engine FLUSH, the state cleared). Writes of the base registers while
    RUN is 1 are ignored (as RING_BASE).
  - **Ring:** reads from RING_BASE + RPTR up to WPTR in bursts of up to 4 beats into a prefetch FIFO (256 x 128,
    4 M10K); RPTR moves past a command once its words are read; JUMP drops the prefetch. Header decode, NW checks
    (error 0x02), unknown OP (0x01), raw BP words' address bytes (0x03, a ROM of the expected bytes), JUMP range
    (0x08). Commands run strictly one after another (MVP: a command starts once the previous one retired).
  - **SEGMENT:** reset the state slots' tags (header offsets are per segment); read the tile table (16 bytes an
    entry: t < 340 and not seen in this segment, else 0x06: an 8-bit segment tag a tile in the tile state RAM,
    all tags cleared every 256 segments); per tile, its chunk chain (64-byte chunks, 4 beats, 15 refs and the
    next pointer; misaligned: 0x04) a tile ahead; per ref, its compact prim (COMMANDS.md 5.4.1): one beat, read ahead (up to 256 held in
    M10K, 8 in flight). In ref order, without a wait for a state slot or a tile: the header's draw words (below), a free setup slot,
    the checks (0x04: a ref not on 4 words or past PRIM_SIZE, the tile outside the bbox's tiles, `ncol <= 2`, `ntex <= 8`, a
    vertex past PRIM_SIZE), then the job for the setup unit (`crl_su`, SETUP.md). It reads the vertices (client 3, through its cache of 16,
    forgotten at every SEGMENT) and writes the prim's quads into both stores (A: quads 0-5; B: quads 0-47; half quads with their own
    write enable). So the setup runs up to a ring (64 prims) ahead of the pipe, into the next tiles.
    A ref dispatched goes to the resolver (a FIFO of 64, 1 M10K), which gets each its state slot in ref order (below), raises the
    errors in that order, and gives it to the issue; it leaves when the prim's last quad is written.
  - **Draw words:** the header's second beat (the counts, the divide, the scissor offset: SETUP.md) comes from a direct mapped cache of 256 headers (1 M10K, emptied
    at every SEGMENT in 256 clocks), read through the prims' client on a miss. For ntex 0 the unit has to know whether the state makes texture requests (`crl_cp_st`'s `tx`, from the GENMODE and TEV order words it
    broadcasts): then the prim's flags say one TC0 coordinate. The first such prim of a header goes to the resolver before its job and waits for the load; the header's entry
    keeps the answer for the next.
  - **State:** a ref's header offset (the prim's `st`, < STATE_SIZE else 0x04; ERR_DATA the offset, or the ref when the words there fail a check of the prim's, they are read first) picks the slot holding it, else a
    slot is loaded: the header (2 beats), then each of its 4 groups, from the state store when a slot already
    holds a group at the same pointer (the store keeps every slot's raw group words: 4 x 192 words, 3 M10K), else
    from DDR3 (every word's address byte checked, 0x03). The load is a broadcast on the state port: first a header
    beat (`bp_h`, `st_isp`, `st_wmask`, `bp_d` = 0xFF000000, the pad word no unit keeps), then the groups' words
    a clock each (PE, TEVC, TEVK, TEX; pad words skipped). Slot choice: a slot whose last ref is done with its state
    (below), least recently used first; if none, a **state drain**: wait until one is (PERF 29, 30). The rules of 4.2 then hold by construction.
  - **Setup slots:** `SETUP_SLOTS` (64), given out in ring order. A slot is busy from its fill until the front of
    the pipe has finished with it (below); a fill that finds its slot busy waits.
  - **What is done:** the cutter cuts a batch prim by prim and the batches in order, so spans and quads are in ref order, and a
    setup slot (the `prim` id they carry) is a ref's place in the ring. When tsp_att reads the setup of slot p (`prb_*`), every slot before p
    is free. When the PE, the last unit that reads a state slot (as it takes a quad), takes a quad of slot p, every ref before p is done with its
    state: `dn` counts them (8 bits), `crl_cp_st` keeps each slot's last ref. A tile's eot quad is left out (it may be a marker, no prim).
    Refs without a pixel are passed over by the next one that has some; the rest are done when `front_idle` / `pipe_idle` is seen with no ref in the
    cp's output register. 64 such refs in a row leave `dn` a round of the ring short, never ahead; the issue holds at 92 refs not
    done, so the 8 bit compares cannot wrap.
  - **Flush:** a `pf_flush` closes the isp's open batch when a slot is waited for and every ref before it is issued, or the issue holds at 92, and the pipe is empty but
    for that batch (`batch_only`; PERF 28: those for a setup slot). It never changes a bit (COMMANDS.md 6.3: any split of a batch run gives the same EFB) but costs
    hidden pixels: sent as soon as a slot is waited for, it would split batches and shade pixels a later prim hides.
  - **Refs:** a ref goes to isp_raster once its record is in both stores, its state slot loaded, and its tile
    loaded (below); after the tile's last ref, an eot ref (`pf_eot`, no prim).
  - **Tile sequence** (the PE's buffers, 4.9; one more tile at a segment's end, the drain tile D: an eot only, no
    load, never stored, so that every tile, D too, has one eot and one SWAP). For tile k of the table (then D):
    1. wait until the PE's other buffer is free (the previous STORE's `te_tbf`; free after reset); D has no
       BEGIN but waits here too, before its SWAP (a SWAP while a STORE reads makes the rest of it read the render
       buffer: the core found it, 14);
    2. BEGIN (`tc_swap` 0): `tc_cc` = CPEND and CMASK = 0xFFFFFF, `tc_cv` = CVAL, `tc_zc` = ZPEND, `tc_zv` =
       ZVAL; once the PE's `busy` falls (the fill, 256 clocks, only when a plane is filled), LOAD with `te_c` = !`tc_cc`, `te_cm` = CPEND ? CMASK : 0, `te_cv` = CVAL, `te_z` = !ZPEND; wait
       `te_tbf` (D: neither);
    3. (the ref issue, in parallel with steps 4-5 and the next tiles' 1-2) issue tile k's refs and its eot
       ref (isp_hsr may run a tile ahead of the PE: its z port uses this buffer);
    4. SWAP (`tc_swap` 1): the PE takes it once tile k - 1's eot quad is written (after reset at once); the
       tile retire count (the cp's per slot rule above) is the SWAPs taken, less one;
    5. STORE tile k - 1 (not D, not before tile 0): `te_c` 1, `te_z` = !ZDEAD (the tile wholly inside the
       segment's rect, COMMANDS.md 9.4, the bottom tiles ending at y 527); at `te_done`, `te_sc` clears CPEND,
       `te_sz` clears ZPEND.
    Steps 1, 2, 4 and 5 are the tile sequencer, a process of its own: it never waits for the ref issue, which
    waits only for its tile's step 2. (A SWAP held behind the refs would deadlock a drain: the PE holds tile k's
    quads until the SWAP that the drain waits for.) The SEGMENT retires at D's SWAP and the last STORE's
    `te_done`. After it, the next command waits for
    `wr_idle`; after a ZDEAD SEGMENT the next command must be a COPY that clears, writes z and is not Z24 (0x05).
  - **PRELOAD / TLUT_LOAD:** `tmem_load` line by line (a guest line read, reversed for GUEST_FWD 0, the nibbles of
    `pre_nib`, written to TMEM_BASE + (dst & 0xFFFFF); 0 when the range is not in RAM); TLUT_LOAD: entry e's 16
    copies written to the TMEM line, and `tl_*` (entry `((r << 4) + e) & 0xFFF`, the big-endian halfword) to
    tex_filt; then invalidate kind 1 (TMEM lines). Retires at `wr_idle`.
  - **TEX_INVAL:** invalidate kind 0. **EFB_RESET:** every tile pending (CMASK 0xFFFFFF, CVAL 0, ZVAL 0), the TMEM
    image zeroed (65,536 beats), the TLUT zeroed, invalidate kind 2. **COPY:** wait `wr_idle` and tex_l1's
    `idle`; hand the words to the copy, its `ts_*` / `fl_*` served; retires at `cy_done`.
  - **FENCE:** FENCE_DONE = value; FENCE_ADDR != 0: the value written there (a beat w/ 4 byte enables) after
    `wr_idle`; FLAGS bit 0: IRQ_STATUS bit 0. **MARK:** counted (PERF 0 ... and the bench's frame mark).
  - **Errors** (COMMANDS.md 11.5): stop fetching, STATUS.ERROR and the code, ERR_INFO (the command's ring offset),
    ERR_DATA, IRQ_STATUS bit 1. **SOFT_RESET** (CTRL bit 1): the gate: no new request of the cp's, no new tile
    engine op or COPY hand over, `sgate` to mem (tex_l1 and the copy get no new burst; a write burst goes on to
    its last beat), at least 256 clocks and until mem's `idle` (every burst of masters 1-4 finished, the tile
    engine free) and the cp's own reads are done; then 16 clocks of `srst` (6.15: the units' reset; the units run
    on through the gate, so a read they asked for comes back to the unit that asked), then RPTR = WPTR = 0, PERF,
    ERROR, IRQ_STATUS cleared, the tile states as EFB_RESET (a 340-clock pass, BUSY), the TLUT zeroed, tex_l1
    invalidated (kind 2). Power-on reset does the same.
  - The per tile state is a RAM of 340 x (74 + 8) bits (5 M10K at 512 x 20).
- **Params:** `SETUP_SLOTS` 64, `PRIM_OUT` 8 (as built), `PR_LAT` 2, `TS_LAT` 2, `TYW` 5. STATE_SLOTS is 4 (every slot field
  is 2 bits). **Rate:** a ref a clock out when prims are set up; the setup 12 clocks for a prim w/o a texture coordinate, 18 w/ one divided (SETUP.md 7); a state load 50 clocks from DDR3 (2 + 48 beats), 20-190 of broadcast. The bench reports
  clocks a ref and drains a tile.
- **Budget:** 3,000 ALM, 70 M10K (setup store 56: A 8, B 48; ring prefetch 4; state store 3; tile state 5; 2
  spare), 0 DSP.
- **Tests** (`cp_sim`, the cp alone, everything below it in C): the bench runs the golden vectors (`gold_unit`
  and the homebrew programs) through `mdl_cmd` with the hooks (`tile_begin`, `tile_end`) recording per tile the
  loaded tile, the ref list (with `gold_prim` / `gold_state_get` of each ref) and the final tile and dirty bits,
  and the DUT on the same ring in a C DDR3 model (6.13). C stubs play the rest: the pipe (takes `pf_*`, reads the
  setup slot through both read ports and the state slot from the words it saw broadcast, and compares them with
  the model's ref: every present word, every group word, the ISP word and WMASK; retires refs after random
  delays and gives `front_idle` / `pipe_idle` from them; fails on a broadcast to a slot with refs in flight or a
  fill of a setup slot in use); the PE's tile commands (BEGIN values against the model's state before the tile;
  SWAP taken after the eot plus a random delay); the tile engine (LOAD planes and merge values against the
  model's; STORE writes the model's final tile planes into DDR3 with the model's dirty bits, ZDEAD against the
  model's elision; FLUSH as `mdl_tile_flush`); the copy (writes the model's post-copy guest RAM, tiles and tile
  states through `ts_*` / `fl_*`). The golden checks (tiles via DDR3 and the DBG tile state, TMEM via DDR3,
  PEEK / POKE through the aperture) then test the cp end to end; also its per tile state after every command
  against the model's. Variants: `SETUP_SLOTS` 8 and a stub with long retire delays (many drains), DDR3 latency
  20-200 with 30% wait states, GUEST_FWD 0 and 1, `cp_xr`. Directed error tests: every code, ERR_INFO / ERR_DATA,
  the IRQ, SOFT_RESET in the middle of a segment, JUMP, NOPs, a ring that wraps. Planted bugs: BEGIN with CMASK
  partial as a full clear, the ZDEAD bottom tile (y 527), a store w/o the dirty bit, the drain tile left out, a
  state slot chosen while in use, a TLUT entry index w/o the & 0xFFF, `pre_nib` type 0.
- **polly2:** `spanner/record_fetcher.sv` (bursts of records into a FIFO, the realign), `lists/` (the list chunk
  walker), `polly2-de10nano/rtl/pvr_mmio.sv` (the register decode, a read a clock later).
- **As built** (wave 2, `fpga/rtl/cp/`): `crl_cp` (the executor, the soft reset, the tile state RAM's mux, dq),
  `crl_cp_ring`, `crl_cp_list`, `crl_cp_rec`, `crl_cp_st`, `crl_cp_iss` (the ref issue), `crl_cp_seq` (the tile
  sequencer), `crl_cp_reg`, `crl_cp_mm` (the memory master: read clients by a token a clock, a write first, cut
  at 32 beats / 4 KB, the read beats registered), `crl_cp_ram` / `crl_cp_bfifo` (M10K), `crl_cp_pkg` (`txy`,
  `gaddr`, the header decode). Where it differs from the text above:
  - **Error order:** the list, records and state loads run ahead of the model's order, so a segment with two bad
    things reports the first the cp meets (the directed tests break one thing a segment, the model's code each).
    Not checked: the ISP word and WMASK against the groups (`gold_state_get`'s 0x04, an ARM-side rule). ERR_DATA:
    the header (0x01, 0x02, 0x05, a SEGMENT's parse 0x04), the bad word (0x03), the ref or pointer (0x04), the
    table's word 0 (0x06), the target (0x08). DBG and the aperture are served in the error state too.
  - **State groups past STATE_SIZE** are 0x03 (the model's `gold_state_get`), the header past it 0x04. The bound
    is checked a group a clock after the header (a pointer of 2^23 units or more is past it; STATE_SIZE is taken
    as at most 256 MB), whether or not the slot keeps the group; ERR_DATA the pointer.
    The slots' reset is a flop of its own (`ir_st`, the same clock as `ir`) and only on what decides, not on the data.
  - **No state store:** a group the slot already holds at the same pointer (a 16 x 23 LUT RAM of the pointers each
    slot loaded) is skipped, not broadcast again; any other group comes from DDR3. Groups never move between
    slots (the 3 M10K of the text are not there).
  - **Addresses** are 28 bits, r0's DDR3 window (4.10): every base register keeps bits 0-27 and reads back bits
    28-31 as 3. TMEM_BASE is taken 1 MB aligned and EFB_BASE 4 MB aligned (bits below ignored); RING_SIZE a power
    of 2 (JUMP's range check is `target & ~mask`).
  - **The count registers** that pace requests are updated a clock late where that is safe (the ring's room, the
    list's entry FIFOs, dq's free count, mem's route FIFO room): the ring asks for a burst at most every 2 clocks
    with room for 4 beats, the list for table entries every 3 clocks. The PE's and tsp_att's slots and
    `batch_only` are taken a clock late, the units' reset (`ir`) and mem's `hold` are flops.
  - **Ends and readies from far away** go into a flop alone: `front_idle` and `pipe_idle` (the issuer waits 3 clocks after a word is taken
    before it believes them, and only if no word went out since: an assertion holds both against the idle's own clock); the SEGMENT's end
    (`seg_end`: the sequencer, the issuer and the record path idle in one clock; a clock a SEGMENT); tex_l1's ready (`inv_tk`: `inv_v` falls a
    clock after the invalidate is taken, while tex_l1 is busy with it; a clock an invalidate); the load that a prim without a coordinate waits
    for (`txl`; a clock a header). A chunk the list asked for is counted a clock late, the beats of its next entries' read are a register; a
    vertex request is asked for once the one before is gone (a client's turn at cp_mm comes every 6 clocks: none is lost).
  - **Registers loaded while nobody looks** (the late ready only sets the valid bit): cp_mm's cut address and count
    follow the turn's request whenever nothing is being cut, its write word whenever the port is free; a vertex
    request's address (`ra`) is a register, a clock after its ref is the queue's head; a free vertex slot's tag is written while
    its request still waits (`crl_su_vc`; not in a slot a job in the queue needs).
  - **`hold`** (SOFT_RESET) stops new write bursts in cp_mm. The reads stop at the clients: each one's valid has its `go`, low
    whenever `hold` is up (an assertion), so `hold` isn't in front of their ready.
  - **`PRIM_OUT` 8:** 8 prims (a beat each) in flight, more would hold up a header's read behind them; `PRIM_LG` 8: 256 taken and not dispatched. The setup unit's vertex requests wait for room in dq. dq (256 beats) is
    shared by the state loads, the vertices and the executor; a client sees its free count registered and 128 low (two requests a clock stale fit).
  - **Tile state:** 4 RAMs of 512 words, a field each ({ZPEND, CPEND}, CMASK, CVAL, ZVAL) w/ its own write enable
    (a STORE or a flush writes the pending bits, DBG one field, neither reads first), and the list's 512 x 8 tag
    RAM apart; the power-on / SOFT_RESET pass sets every tile pending as EFB_RESET. The copy's reads and the cp's
    own share the port; the cp keeps its own read's word (`tsx`).
  - **FENCE's IRQ_STATUS bit 0** needs IRQ_EN (COMMANDS.md 7.6: "if FLAGS bit 0 and IRQ_EN"), as built.
  - **COPY** waits for `wr_idle` (taken a clock old) and `pipe_idle` (no tex_l1 idle input). PERF 31
    counts mem's `beat` (every beat on the port).
    A PERF read waits 2 clocks (`rg_wait`; the counters are a LUT RAM, one updated a clock in turn), any other access 1 (4.15).
  - **Prim records** (VERSION 1, up to `821f23d`): `crl_cp_rec` read a record twice and unpacked it, a beat a clock. The core of the
    bitstreams of VERSION 1; this one takes compact prims only.
  - **Rate:** the dispatcher takes 8 clocks a ref whose state slot is loaded, less than the setup unit's 12; a state slot resolved in 2
    clocks, a load 10 + its groups; 4 slots and the random states of `cp_rand` wait often.
- **Tests**: `cp_mm_rand_*` (`cp_mm_tb.cpp`), the memory master alone: 20,000 random requests of 6 clients (1-63 beats, over 4 KB
  edges, some gone before their turn) and write bursts with gaps over the same bytes, hold, waitrequest 0-90 %; a read's
  beats are the bytes as they were when it was taken. Planted bugs in the reset, `hold` and the vertex tags: `fpga/sim/cp/plant.py`. `cp_tb.cpp` (ctest `cp_*`, all pass): `cp_unit` (gold_unit: 9 segments, 487 tiles, 1,961
  refs, 1,518 checks); `cp_rand_s1` / `_long` / `_lat` / `_fwd` / `_big` (random segments: 1-340 random tiles,
  shared and fresh compact prims, vertices of ncol 0-2, ntex 0-8 w/ and w/o a q, shared by a draw's prims, other ones at the
  same place in the next segment, the last one ending at PRIM_SIZE, random refs' upper bits, 1-9 states from shared
  groups, random tile states by DBG, ZDEAD rects (the screen exactly too) each followed by a COPY, the expected
  tile ops from `gold_prim`; stalls 30 %, long PE / tile engine delays, DDR3 latency 20-200 with 30 % waits,
  GUEST_FWD 1 w/ a 4 KB ring that wraps, 340-tile segments: 1,340 segments, 23,779 tiles, 264,659 refs together);
  `cp_directed` / `_lat` (every error code: unknown OP, NW of three ops, the address bytes of PRELOAD, TLUT_LOAD,
  TEX_INVAL, COPY, JUMP misaligned and past the ring, 17 broken segments against `mdl_cmd`'s code (tile >= 340,
  twice, a chunk misaligned, n 0, a next pointer 0, a prim past PRIM_SIZE or not on 4 words, a vertex a word past it, ncol 3, ntex 9, the bbox off the
  tile, a header and a group past STATE_SIZE, a group's address byte, PRIM_BASE misaligned, ntiles 0, SEGMENT
  flags), a SEGMENT of records, ERR_INFO / ERR_DATA, IRQ_STATUS and `irq`, ZDEAD then a NOP or a Z24 COPY (0x05); 400 random FENCE /
  MARK / NOP / JUMP over a 4 KB ring (RPTR, FENCE_DONE, the fence word), FENCE w/ and w/o IRQ_EN, RW1C,
  IRQ_MASK, RING_BASE ignored while RUN; SOFT_RESET in a segment (RPTR / WPTR / PERF / IRQ_STATUS 0, the tile
  states pending, a segment after it); 60 PRELOAD / TLUT_LOAD of every type, count and range (outside RAM, past
  it, the 0x3FF wrap) against `mdl_cmd`'s TMEM and TLUT after EFB_RESET; DBG's tile states, ring and TLUT; 300
  aperture peeks / pokes vs `mdl_tile_flush`'s planes, out of range reads 0, AUTOINC; ID, PERF_CTRL);
  `cp_s8_rand` / `cp_s8_unit` (`SETUP_SLOTS` 8: 1,953 setup drains); `cp_xr` / `cp_xr_directed` (random initial
  registers); `cp_lint`, `cp_s8_lint`, `cp_xr_lint`; label full: `cp_cube_tex`, `cp_fbo` (GUEST_FWD 1),
  `cp_3D_Light1` (20,650 refs, DDR3 20-200), `cp_240pSuite-1.10b` (66 segments). Also run by hand: 30 seeds each of
  random / directed `_xr` / `SETUP_SLOTS` 8 and the four homebrew vectors w/ stalls, long delays, DDR3 waits and
  GUEST_FWD both ways; a retail game's 4 frames locally (111,133 refs, 2,240 tiles: 0 failures; no vector, image
  or byte of it in the repository). The bench stops at a hang (a register access or idle never coming). Order
  checks on every run: no ref of a tile before that tile's LOAD `te_tbf` (or, w/o a LOAD, its BEGIN's fill); a
  segment SWAPs its tiles + 1 times (D); `wr_idle` (the stubs' writes too, held up to 80 clocks by `wr_slow`)
  high in the clock before any command retires and before a COPY's first word, and no fence word while a write is
  held; a group past STATE_SIZE w/ good words (a copy after the arena, or a good pointer w/ a bit 23-31 set: only
  the bound catches it). PERF: 0 (frames) still over 500 idle clocks, then 24 x [EFB_RESET, FENCE, COPY, MARK]
  w/ slow writes and an aperture poke, 0 between 24 x 65,536 and the clocks; 26 (copies) and 27 (TMEM loads)
  against the commands run, in `gold` too.
- **Planted bugs** (each caught; the tests that failed):

  | Bug | Caught by |
  |---|---|
  | BEGIN w/ a partial CMASK as a full clear (`crl_cp_seq` `cc`) | `cp_rand_*` (all 5), `cp_s8_rand`, `cp_xr` |
  | ZDEAD's bottom tiles ending at y0 + 31 (not 527) | `cp_rand_s1`, `_long`, `_lat`, `_fwd`, `cp_s8_rand` |
  | STORE clearing CPEND w/o `te_sc` | `cp_unit`, `cp_rand_*`, `cp_s8_*`, `cp_xr*`, `cp_3D_Light1` |
  | a state slot free a SWAP early (`lst + 1`) | `cp_unit`, `cp_rand_*`, `cp_s8_*`, `cp_xr*`, `cp_3D_Light1` |
  | a chunk's last beat compared in 4 bits (beat 3 + 4 wraps) | `cp_unit`, `cp_rand_*`, `cp_directed*`, `cp_s8_*`, `cp_xr*`, `cp_3D_Light1` |
  | setup slots freed w/ a ref in the output register | `cp_s8_rand`, `cp_s8_unit` |
  | a TLUT entry's index w/o the line base (`r << 4`) | `cp_directed`, `cp_directed_lat`, `cp_xr_directed` |
  | the LOAD count taken at BEGIN (refs before `te_tbf`) | 8 tests |
  | FENCE's word w/o `wdone` | `cp_directed`, `_lat`, `cp_xr_directed` |
  | a command retired w/o `wr_idle` | `cp_directed`, `_lat`, `cp_xr_directed` |
  | a COPY started w/o `wdone` | `cp_directed`, `_lat`, `cp_xr_directed` |
  | PERF 0 / 26 / 27 never counted (`pv` bits) | 3, 6 and 4 tests |
  | the group bound w/o the sum (`ps > ssu`), w/o the big pointer | `cp_directed`, `_lat`, `cp_xr_directed` (each) |

  Of the text's planted bugs, `& 0xFFF` on the TLUT entry can't be written (the index is 12 bits wide); the
  setup slot ones are caught only w/ `SETUP_SLOTS` 8 (`cp_s8_*`).

- **Numbers** (`fpga/synth/results/cp.txt`, `synth.sh --pnr --seeds 3`, again after the drain SWAP fix and the
  SOFT_RESET gate, 14): 4,219 ALM (4,295 w/ whole LABs), 5,074 FF, 67 M10K, 0 DSP; 9.0 LUT levels; nextpnr-mistral
  72.3 / 33.6 / 70.5 MHz (seeds 1-3, median 70.5; the SWAP fix alone gave 10.0 levels, the gate's netlist 9.0 again).
  Quartus (9.4, in the core): 4,736 ALMs, the worst slack of the core (-4.09 ns). **Over budget** (3,000 ALM) by
  1,295 and a level over the 8-level rule: see Open. The first netlist that passed the
  tests was 6,230 ALM, 1 DSP and 25 levels; registering the requests (the ring's next burst, a token arbiter, the
  read beats, the write addresses), the state slot match (2 clocks), phase 1's size (2 stages), the PERF counters
  in a LUT RAM and the group pointers in one (a 16-clock plan) gave 5,389 and 13 levels. Then (the review): the
  TMEM path a beat wide (`pre_nib` type 0 as two writes w/ half byte enables), 28-bit addresses, no state store,
  the tile state as field RAMs w/o a read-modify-write, the list's tile x / y to the sequencer (ZDEAD in tiles,
  its bounds at the segment's start): 4,304; mem's `rq_rdy` a client's turn (flops only), the unpacker's compares
  and the payload checks (JUMP, SEGMENT, TMEM counts, address bytes) as flops, the counts by deltas: 9 levels.
- **Open:** (1) area: 4,304 against 3,000, and the ledger at 37,377 (89.2 %, over the 85 % line) w/ it; the big
  parts left are the executor (TMEM reader / writer, the 128-bit write data mux, the aperture, DBG: about 1,750 by
  cone), the record unpacker (560), the state loader (520), mem and the list (340 each), the ring (220), the
  registers and PERF (190). 3,000 wants features out, not more retiming: the owner's call (e.g. the TMEM loads by
  the ARM into DDR3 TMEM, DBG / the aperture by a slower path, PERF 8 counters). (2) levels 9 (the module alone):
  the register read mux (`rptr` -> `rg_rd_d`), the ring's header decode on the word mux (`f_d` -> `w_k`), the
  executor's aperture / copy port arbitration (`es` -> `xrc`, the copy's `ts_re` combinational); each wants a
  clock. (3) a ref every 2-4 clocks (the dispatcher's states, the setup slot ring), 4 state slots: fine for the
  homebrew (cube_tex 1,744 refs in 111,300 clocks with the stub's delays), slow for many states a tile.

### 6.13 mem (wave 2)

The DDR3 side: the arbiter of the F2SDRAM port, the tile engine, and the C++ DDR3 model every bench uses.

- **Model:** none in `fpga/model`; mem moves bytes. The tile engine's merges are `mdl_tile_get`'s pending rule and
  `mdl_tile_flush`.
- **In / out:** masters (4.11): 0 board VI (read), 1 the tile engine (inside mem), 2 tex_l1 (read), 3 cp, 4 copy;
  the tile engine port (4.12) and the PE's other buffer (`tb_*`, 4.9: `TB_LAT` 2, `tb_cw`, `tb_zw`); `efb_base`;
  `wr_idle`; `gate` (the cp's `sgate`: tex_l1 and the copy, `GM`, get no new burst, a write burst they are inside
  goes on); `idle` (no read burst of masters 1-4 outstanding and its last beat given, the VI's run on; `wr_idle`;
  the tile engine free: what the cp's SOFT_RESET gate waits for before `srst`, 6.12, 6.15, as mem itself runs on
  `rst` only); `beat` (a beat
  moved on the port the clock before: PERF 31, 4.10); the port: `av_a` (28: the 16-byte word address, phys >> 4), `av_n` 8, `av_rd`, `av_wr`, `av_wd` 128,
  `av_be` 16, `av_wait`, `av_rv`, `av_rd_d` 128 (polly2 `sysmem.sv`'s `vbuf` port, the F2SDRAM 128-bit port
  through `f2sdram_safe_terminator`).
- **How:**
  - **Arbiter:** a command at a time onto the port from a register stage. Master 0 (VI) first whenever it asks;
    masters 1-4 round robin at burst grain. A write burst keeps the grant for its beats. Reads: a FIFO of (master,
    beats) a burst taken (16 deep) routes `av_rv` beats back in order; there is no read data buffering (4.11:
    masters take their beats). `m_wait` is high for every master but the granted one. `wr_idle`: no write beat
    held in mem or its register stage. `gate`: the masters in `GM` (2, 4) are left out of the grant and of `take`
    (so of `m_wait` too) but for the one inside its write burst (`lock`); a count of the read bursts of masters 1-4
    in the route FIFO (`nq`) gives `idle`.
  - **Tile engine:** LOAD reads the plane's rows in bursts of 32 beats (4 rows) from EFB_BASE (+0x200000 for z) +
    t * 4096 and writes each beat into `tb` (`tb_a` = the beat index y * 8 + x / 4, 4 pixels of 32 bits), the
    colour merged with `te_cm` / `te_cv`, as it arrives (`tb` has no stall); STORE reads `tb` (its dirty bits
    sampled at the op's start: a plane w/o one is not written) into a FIFO (32 beats or more) that feeds 32-beat
    write bursts, the top byte of each word 0; FLUSH writes the colour plane (a read and merge first unless CMASK
    is 0xFFFFFF) and / or the z plane (ZVAL, no read). Valid rows only (4.10). `te_tbf` when it is done with `tb`,
    `te_done` when its writes were taken.
  - Bursts never cross 4 KB, so a tile plane (4 KB aligned) is whole bursts.
- **DDR3 model** (`fpga/sim/tb_ddr3.h`, on the base branch with its own test `common_ddr3`; every wave 2 bench
  includes it; a fix goes to the base branch, 11): a sparse memory (64 KB pages, unwritten bytes 0xA5, counted as poison
  when the port reads them) and the port's slave side, `cfg { lat_min, lat_max` (a read burst's first beat after it
  is taken, random in between, bursts in order, a beat a clock), `wait_pct` (random waitrequest), `bw` (beats a
  clock, reads and writes together: 1 the port's peak), `max_rd` (bursts in flight), `max_n`, `seed }`. A clock:
  `pre(&out)` gives `wait`, `rv`, `rd` for the DUT's inputs, `post(in)` takes the DUT's `rd`, `wr`, `a` (phys >>
  4), `n`, `wd`, `be` as the edge does. A read sees memory as it is when the read is taken. `rd` / `wr` / `r32` /
  `w32` byte access for the bench; `stats()` (beats each way, busy clocks, the longest wait); the protocol checked
  (`n` 1-32, no 4 KB crossing, a write burst's address and count held, no read inside a write burst): `errs`.
- **Params:** `NM` 5 (masters), `RQ` 16 (bursts in flight), `SF` 256 (store FIFO beats; the plan's 32 works but
  misses the rate rule: `mem_rate` 0.946 at 32, 0.958 at 64, 0.955 at 256; 256 costs the same M10K, as built). **Latency:** a command
  one clock after it is taken (the register stage); a beat a clock both ways with no wait states.
- **Budget:** 1,000 ALM, 8 M10K (the store FIFO, the read route FIFO), 0 DSP. The 128-bit write data mux of 3
  writing masters and the merge (4 x 24 bit muxes) are the bulk.
- **Tests** (`mem_fuzz`): 4 C masters (VI reads of 80-beat lines as 3-beat-or-longer bursts, tex_l1-like 2-beat
  reads, cp-like mixed reads and writes, copy-like 32-byte writes and reads) on their own address windows and a
  shared window ordered by `wr_idle`, random byte enables; the tile engine with a C model of the PE's two buffers
  (`TB_LAT` 2, random dirty bits) and random LOAD / STORE / FLUSH with random pending states, bottom row tiles
  included; every read beat against the DDR3 model's bytes, every `tb` write against the merge, DDR3 after every
  STORE / FLUSH (and nothing written outside the valid rows); random latency 20-200, wait 0-50%, `bw` 0.5-1;
  `mem_rate` (no waits: at least 0.95 beats a clock with all masters busy; VI's longest wait for a grant under
  load printed and bounded); `mem_xr`; `mem_lint`. Planted bugs: the route FIFO's master swapped on a full FIFO,
  a write burst's grant released a beat early, the merge's CMASK inverted, the bottom tile's 17th row stored, a
  STORE ignoring `tb_zw`.
- **polly2:** `mister/sysmem.sv` (the F2SDRAM port, `vbuf`), `mister/f2sdram_safe_terminator.sv` (in the board's
  Quartus top), `spg.sv`'s serialized line bursts (the VI master).
- **As built** (`fpga/rtl/mem`: `crl_mem` = `crl_mem_arb` + `crl_mem_te`; `crl_mem_arb` credits polly2's
  `peel_core.sv` order FIFO, `crl_mem` its `sysmem.sv` port):
  - **The grant is a register:** decided from the clock before's requests (a request waits a clock at least), so
    `m_wait` is `av_wait` and flops (2 levels). The next grant is computed both ways (this clock's grant taken or
    not) and picked by `take`; the master just taken stays in the round robin, last. A read is granted only with
    room in the route FIFO, and so is the master taken this clock (its next request may be a read). The master and
    its write beats left (`lm`, `left`) are loaded every clock but inside a write burst, taken or not. `wr_idle` also
    waits for an open write burst. The route FIFO (16 x 8) is in MLAB.
  - **Tile engine:** the store FIFO is `SF` 256 beats of 4 x 24 bits (3 M10K: the 256-deep M10K costs the same as
    32 deep; the top bytes are put back as 0), so a STORE reads a whole plane at the tb rate and its `te_tbf` does
    not wait for DDR3. A write burst starts only with 32 words in the FIFO (no gap holds the port); a FLUSH's colour
    read-merge-write reserves its read bursts' room first (8 bursts in flight). The engine issues a read command
    every other clock (32-beat bursts) and has one dead clock between its write bursts (32 / 33). FLUSH gives
    `te_tbf` with `te_done`. The read beats are registered in front of the merge: a word is
    written into `tb` 2 clocks after its `m_rv`. One op at a time (4.12): a LOAD after a STORE waits for the STORE's `te_done`.
  - **Rate** (`mem_rate`: latency 40, no wait states, every master busy, the VI a line every 1,000 clocks or so):
    0.955-0.962 beats a clock over seeds 1-4. The loss is a read command's clock when no read beat comes back (4.9%
    of the clocks: tb_ddr3 lets a command and a read beat share a clock, not a command and a write beat). Masking new
    writes while read beats come raised it to 0.959 only with 64-clock write starvation, so it is not built. The VI's
    longest wait for a grant with the stage free and another master granted: 31-38 clocks (a locked write burst of
    32, the route FIFO), bound 48; its longest wait in all (the port busy returning reads) 215-263.
  - **Tests:** `mem_fuzz_s1`-`s5` (3,000 ops each, about 1,000 of each kind, 39% on bottom tiles, waits 0-50%,
    latency 20-200, `bw` 0.5-1, 16 or 32 reads in flight), `mem_deep_s1`/`s2` (latency 150-200, every master
    asking every clock: the route FIFO full most of the time), `mem_rate`, `mem_xr_s1`/`s2`, `mem_stray` (the
    bench's own check: a word of DDR3 changed behind mem's back must fail), `mem_lint`, `mem_xr_lint`.
    Besides 6.13's checks the bench checks `te_rdy` low while an op runs, `te_tbf` before `te_done`, no tb access
    after `te_tbf` or outside an op, and STORE's dirty bits changed after the op's start (ignored); no master's
    request waits over 20,000 clocks (the longest seen: 2,000, `mem_deep`) and none is still asking at the end,
    every master served; a tile in DDR3 equal to the expected image as its op starts (a stray write into it would
    otherwise hide in the op's snapshot); `idle` only with no beat owed to masters 1-4, no write beat held and no
    op, and high at the end; `beat` = the clocks the port moved a beat; the gate now and then (but `mem_rate`) as
    the cp's SOFT_RESET drives it (no new cp request or tile engine op under it, off 200-2,200 clocks on at
    `idle`): tex_l1 and the copy take no new burst under it, and a write burst they are inside must go on (else
    `idle` never comes and they starve). `crl_mem_arb` asserts a read taken with the route FIFO
    full. No golden
    vectors: mem has no model function and no hook reaches it.
  - **Planted bugs** (`fpga/sim/mem/plant.py`; failures of `mem_fuzz` seeds 1-3 at 400 ops, `--deep` seed 1 at 400
    ops and `mem_rate`; assert: an RTL assertion, a read beat with no burst outstanding or a read taken with the
    route FIFO full, stopped it):

    | bug | s1 | s2 | s3 | deep | rate |
    |-----|---:|---:|---:|---:|---:|
    | the route FIFO's master swapped as it fills | 993 | 3400 | 608707 | 1716686 | 69795 |
    | a write burst's grant released a beat early | 1945 | 1857 | 89 | assert | assert |
    | the merge's CMASK inverted | 175437 | 192285 | 183589 | 189213 | 116533 |
    | tile 320 moved as 32 rows (a 17th row of a bottom tile) | 929 | 265 | 1073 | 400 | 520 |
    | a STORE ignoring `tb_zw` | 6243 | 9665 | 8069 | 8079 | 4348 |
    | `wr_idle` w/o the open burst | 4089 | 3618 | 3909 | 3662 | 0 |
    | `te_done` before the port took the last beat | 52 | 128 | 264 | 12 | 36 |
    | the VI never granted | 3 | 3 | 3 | 3 | 4 |
    | the master taken this clock granted w/o route FIFO room | 0 | 0 | assert | assert | assert |
    | `nv_idle` w/ bursts outstanding | 2850 | 3235 | 6533 | 2792 | 85 |
    | `idle` w/ an op running | 2898 | 7118 | 8133 | 18261 | 421 |
    | the gate w/o the write burst it is inside (lock) | 10 | 5 | 5 | 5 | 0 |
    | the gate only on the next grant (not on `take`) | 2 | 6 | 32446 | 2 | 0 |
    | `beat` w/o the write beats | 1 | 1 | 1 | 1 | 1 |

  - **Synthesis** (`results/mem.txt`, again w/ the gate and `nv_idle`, 14): 448 ALM (454 w/ whole LABs), 693 FF,
    3 M10K, 0 DSP, 8.0 levels, nextpnr-mistral 110.2 MHz (the median of seeds 1-3: 97.3, 111.4, 110.2), routed
    (before the gate: 447, 7.1 levels, 99.9 MHz). Under its budget by 553 ALM and 5 M10K; the
    ledger (AREA.md, regenerated on the base branch after the merge) comes to 35520 ALM, 84.8%, with mem's result
    and the other wave 2 units at budget.

### 6.14 board (wave 2)

The top that makes crl_core a DE10-Nano bitstream, standalone like polly2-de10nano (no MiSTer framework).

- **Model:** none for the GameCube; the VI and audio have the C references below.
- **Files:** `crl_board` (synthesizable: everything but the HPS atoms and PLLs; ports for the LW bridge's AXI-3
  slave side, the F2SDRAM Avalon master, `f2h_irq`, the HDMI pins (24-bit data, HS, VS, DE, the I2S pins), and the
  three clocks with their resets); `crl_de10` (Quartus only: pins, `cyclonev_hps_interface_*` atoms as polly2's
  `sysmem.sv` and `hps_lw_bridge.sv` instantiate them, `f2sdram_safe_terminator`, the PLLs, the HPS I2C for the
  ADV7513 as polly2's `sys_top.v`). Synthesis and simulation use `crl_board`; `crl_de10` is lint-checked against
  stub atoms in `fpga/rtl/board/stub/`.
- **How:**
  - **Clocks:** `clk` (100 MHz on the board, 140 the overclock; two outputs of one PLL, the base and an overclock, through the hard
    clock control block, switched by `crl_de10_csw`: BOARD.md 9.4), `clk_hdmi` 148.5 MHz (27 in the other modes, switched the same way: BOARD.md 9.9), `clk_aud` 24.576 MHz,
    from PLLs in `crl_de10`; resets synchronized per domain (crl_core's and the VI fetch's, `rst_core`, also held
    across a clock switch). Crossings only through dual-clock M10Ks and 2-flop
    synchronizers of quasi-static or Gray-coded values.
    The config the raster takes leaves `clk` from registers with no other load (`vq` in `crl_board`, a clock behind the bridge's), and a fetched
    line's number goes into a register first on `clk_hdmi` (`dl`): the crossing's 6 ns are for the wire alone.
  - **LW bridge:** polly2's `hps_lw_bridge.sv` split into the atom (in `crl_de10`) and the AXI-3 -> Avalon logic
    (in `crl_board`); offsets 0x000-0x0FC go to crl_core's register port (4.15), 0x100-0x1FC are the board's:

    | Offset | Name | Access | Meaning |
    |---|---|---|---|
    | 0x100 | VI_CTRL | RW | bit 0 scan out on; bit 1 line double (a 240-line XFB at 4x vertically); bit 2 the stats band |
    | 0x104 | VI_XFB | RW | the XFB's guest address (32-byte aligned; read through the guest translation of GUEST_TOP / GUEST_FWD, sampled at the frame's start). Bits 0-1, sampled with it: alternating fields: bit 0 on, bit 1 the XFB is the frame's lower field (CAPS bit 1; an older bitstream drops them). A write with bit 2 set is the lower field's address in 15 kHz instead, a register of its own, not read back (CAPS bit 5) |
    | 0x108 | VI_SIZE | RW | width (bits 0-9, even, <= 640) and lines (bits 16-25, <= 576) of the XFB; bits 10-15 how many pixels right of the middle (-32 .. 31, two's complement; CAPS bit 5) |
    | 0x10C | VI_STRIDE | RW | bytes from a line to the next (a multiple of 32) |
    | 0x110 | AUDIO_DATA | RW | polly2's (0x2018): a write pushes a stereo sample (left bits 0-15, right 16-31), waiting while the 2048-entry FIFO is full; a read gives the fill level |
    | 0x114 | VI_STATUS | RO | bits 0-10 the current output line (1080p 0-1124, 480p 0-524, 576p 0-624, the last two as HDMI_MODE's totals say; 15 kHz: the field's, from 0), bit 12 in 15 kHz the field from the last picture's end on, 1 the lower (CAPS bit 5), bit 16 underrun (sticky, cleared on read) |
    | 0x118 | CLK | RW | bit 0 the core clock asked (0 the base, 1 the overclock: not timing closed); reads bit 1 switching (the sequencer busy, the clocks asked and running differ, or crl_core's reset held), bit 4 the clock running. A switch resets crl_core (its registers, the ring) and the VI fetch, not the board's registers (BOARD.md 9.4) |
    | 0x11C | BOARD_REV | RO | 3 (2: no CAPS, no DSP; 1: no CLK, CLK_KHZ, VI_BAND either) |
    | 0x120 | CLK_KHZ0 | RO | the base clock in kHz (`build.sh --clk`) |
    | 0x124 | CLK_KHZ1 | RO | the overclock in kHz (`build.sh --oc`, default the base * 1.4 as the VCO allows) |
    | 0x128 | VI_BAND | RW | the stats band's phys address (32-byte aligned): 640 x 30 YUYV (1280 bytes a line), shown over output lines 0-59, 2x each way at x 320-1599, over the XFB where they meet (polly2's FB_TOP band); in 480p and 576p lines 0-29, 1:1 at x 40-679 |
    | 0x12C | CAPS | RO | bit 0 the audio DSP is there (`DSP_KHZ` not 0); bit 1 VI_XFB's bits 0-1 (alternating fields); bit 2 HDMI_MODE; bit 3 its 576p and totals; bit 4 AUD_CNT, AUD_VS; bit 5 15 kHz (HDMI_MODE bits 3, 7, 11, 15, VI_XFB bit 2, VI_SIZE bits 10-15, VI_STATUS bit 12) |
    | 0x130 | DSP_KHZ | RO | its clock in kHz, 0 without one |
    | 0x134 | HDMI_MODE | RW | bits 0 and 2 the output asked (0 1080p, 1 480p, 5 576p); reads bit 1 switching, bits 4 and 6 the one running; bits 8-10 the pixels a line, 12-14 the lines a frame more than the standard's (-4 .. 3, two's complement, not 1080p; the next frame's) (CAPS bits 2, 3; BOARD.md 9.9). With CAPS bit 5 (BOARD.md 9.10): 9 480i / 240p, 13 576i / 288p, bit 7 it runs, bits 12-14 half lines a field there; bit 11 composite sync; bit 15 no signal, set by the reset, cleared by a write without it or by a VI_CTRL write that isn't 0. Its reset value is 1080p, without a signal |
    | 0x138 | AUD_CNT | RO | the 48 kHz frames sent since the reset, 32 bits, wraps; never stops (CAPS bit 4; BOARD.md 9.9) |
    | 0x13C | AUD_VS | RO | AUD_CNT at the last vertical sync's start |
    | 0x140-0x1FC | DSP | | the audio DSP's registers and counters: DSP.md 9. Read 0 and take writes without one |

  - **VI:** polly2's `spg.sv` (1080p59.94 / 60 raster at `clk_hdmi`, 2x nearest in a 1280-wide window centred,
    lines past 540 source lines cropped, black borders), its fetch side changed: master 0 of mem (`vi_*`, through
    crl_core), a source line = `w * 2` bytes of YUYV at VI_XFB + line * stride in guest RAM (32-byte lines,
    reversed for GUEST_FWD 0), two line buffers of raw YUYV (dual clock), and on the read side YUYV -> RGB:
    `c = y - 16, d = u - 128, e = v - 128; r = clamp((298 c + 409 e + 128) >> 8), g = clamp((298 c - 100 d - 208 e
    + 128) >> 8), b = clamp((298 c + 516 d + 128) >> 8)` (BT.601, products by constants as shifts and adds; the
    pixel pair shares u v). The same function is the bench's and `core_sim`'s dump (7.5).
  - **Audio:** polly2's `audio_i2s.sv` and its FIFO as they are (48 kHz I2S to the ADV7513).
  - **IRQ:** crl_core's `irq` level to `f2h_irq[1]` (GIC 73, polly2's line); no stretch (it is a level). The audio DSP's level to `f2h_irq[2]` (GIC 74).
  - **Synthesis:** `crl_board` with `-P SYNTH_1CLK=1` (a parameter that ties `clk_hdmi` and `clk_aud` to `clk`, so
    the harness of 8 sees one clock; the area is the same) and crl_core replaced by a port-for-port stub (`-P
    CORE_STUB=1`: its outputs from registers fed by its inputs) so that `results/board.txt` is the board alone.
    The line buffers and the audio FIFO carry `(* ramstyle = "M10K" *)` (in the estimate polly2's are 2 x 1,024
    MLAB ALMs, 5).
- **Params:** `SYNTH_1CLK` 0, `CORE_STUB` 0. **Latency:** a source line fetched two output lines ahead (polly2).
- **Budget:** 2,800 ALM, 16 M10K (VI line buffers 4, audio FIFO 7, spare), 0 DSP. Measured polly2 parts: `spg`
  2,172 and `audio_i2s` 1,926 with their buffers in MLAB (9.2's `results/cal/`); with them in M10K about 1,100
  and 900.
- **Tests** (`board_sim`, `crl_board` w/ `CORE_STUB` and the DDR3 model on `vi_*` / the F2SDRAM side): an AXI-3
  model of the LW bridge (AW and W in either order, reads, back to back) checks the register decode and the
  forward to the core's port (the stub echoes); the VI scans one frame (2,475,000 `clk_hdmi` clocks) of a random
  XFB (GUEST_FWD 0 and 1, widths 320 / 640, line double), the window's pixels against the C conversion, the
  borders black, no underrun at DDR3 latency 200 and 30% waits; audio: samples pushed through AUDIO_DATA come out
  of the I2S pins in order, a write to the full FIFO waits; `irq`. `board_lint`, `de10_lint` (the stubs).
  Bring-up on the board (BOARD.md) is after the core: not a done criterion of this branch.
- **polly2:** `polly2-de10nano/rtl/sys_top.v`, `hps_lw_bridge.sv`, `pvr_mmio.sv`, `spg.sv`, `audio_i2s.sv`;
  `mister/sysmem.sv`, `f2sdram_safe_terminator.sv` (each derived file says `after polly2-rtl <path>`).

**As built** (`skmp/rtl-r0-w2-board`):

- **Files** (`fpga/rtl/board/`): `crl_board` (the top: clock ties, the parts below, crl_core or its stub),
  `crl_board_lw` (the AXI-3 slave FSM and the register decode), `crl_board_vi` (clk_hdmi: raster, requests,
  read, underrun), `crl_board_vif` (clk: the fetch, master 0), `crl_board_lbuf` (the line buffers, 256 x 128 dual
  clock), `crl_board_yuv` (the conversion, 5 stages of 2-input adds), `crl_board_aud` (FIFO and I2S),
  `crl_board_cstub` (`CORE_STUB`), `crl_board_rsync` (a domain's reset: 2-flop synchronizer, held 16 clocks; used by
  crl_de10), `crl_de10`; `stub/crl_de10_stub.sv` (the atoms, PLLs, `altddio_out`, `f2sdram_safe_terminator` as
  ports only), `stub/crl_core_bb.sv` (crl_core's ports as a yosys blackbox, for `synth.sh` only: yosys elaborates
  crl_board's default, `CORE_STUB` 0, before it derives the harness' instance, and crl_core is not there yet).
  The C conversion is `board_yuv_rgb` in `fpga/sim/board/board_vi.h` (header only, for core_sim's dump too).
- **Choices the spec left open:**
  - The window is the XFB's own size centred, x 960 - w .. 960 + w (the 1280-wide window at w 640), y from
    (1080 - lines) / 2, lines = 2 h (4 h with line double) cropped to 1080. The frame's config (on, double, w, h:
    clk registers through a synchronizer with polly2's stability filter) is latched at line 1080, before the next
    frame's first request (line 1123 when the window starts at line 0). A width over 640 is taken as 640, odd as
    even (the buffer slot index cannot overrun either way). The fetch takes the frame's width from the raster's
    latch (quasi-static: it moves at line 1080, the fetch samples it with the frame's first request), so a VI_SIZE
    write between the latch and the first request cannot scan one frame at one width over lines fetched at the
    other (`board_vi_wchg`).
  - A request carries its source line (not polly2's sof / buffer bits): the fetch keeps the offset of the last
    line it fetched and adds the stride a clock a line up to the requested one, so a request lost to a late line
    (only the newest waiting one is kept, as polly2) costs that line, not the rest of the frame (`board_vi_hole`;
    with polly2's accumulate-per-request every line after a lost one was fetched one stride short). A request also
    carries whether it is the frame's first; a dropped first request passes the flag to the newer one, which
    restarts the frame (offset 0, VI_XFB, VI_STRIDE, guest_top / fwd sampled) whatever line it asks for
    (`board_vi_restart`).
  - Alternating fields (after the first bitstreams, CAPS bit 1): of a source line's output lines the first half is lit
    for the upper field, the second for the lower one, the rest black: 2 lit, 2 black with line double, 1 and 1
    without (the lower field 2 or 1 output lines lower: each line on its own place of the frame). The two bits travel
    in VI_XFB, not VI_CTRL: the fetch samples them with the address at the frame's first request and hands them to
    the raster (2-flop synchronizers; they move two lines before the window at the earliest), while the size and
    VI_CTRL are latched at line 1080. So a write between the two points, or after both, cannot show a field on the
    other one's lines (`board_vi_fields`). Only the pixels are gated (one flop, a line constant): the requests, the
    underrun check, the window and the stats band stay. With both bits 0 the picture is the same to the clock.
    Cost, `synth.sh` before / after: 1,004 / 1,009 estimated ALMs, 2,008 / 2,017 FFs, no RAM or DSP; Quartus 25.1
    (the board with the core's stub, virtual pins, 3 seeds): 1,225 1,222 1,223 / 1,219 1,222 1,219 ALMs, within a
    seed's noise.
  - 480p and 576p (CAPS bits 2 and 3, HDMI_MODE; the modes, the picture and the switch: BOARD.md 9.9): the raster is the same one with other constants. `vc` counts
    half lines there (+2 a line, 1050 or 1250 a frame) and the window's x comes from 2 `hc`, so the window, the line double, the band, the requests and
    the underrun check keep 1080p's units and logic; y0's bit 0 is cleared (an odd height's window starts on a whole line), a source line
    that has only one output line is always lit, the syncs are inverted in the pins' register, and `f2h_irq[0]` has its own
    flop (high in the sync in every mode). The totals' trim is latched with the size (line 1080's place) and loaded into
    the counters' ends in line 0; those ends are compared a clock ahead (`he`, `ve`). `mode` moves only while the raster is in reset with its clock gated. In 1080p the pins, the interrupts and
    the port's reads are the same clock for clock as the RTL before it (14 setups, 3 frames each); so are 480p's with the standard's totals against the RTL that had 480p only (14, 5 frames).
  - 15 kHz (CAPS bit 5; BOARD.md 9.10): the same units once more. A source line is one output line, `hc` is the window's x as it is (a pixel is two clocks), `vc` counts half lines, two a line, and its
    end is one less or more by turns when a field has an odd number of them, so the counters never stand at a half line. `fl` is the field to come: it flips at the first blank line, where the config is latched too, and goes to the
    fetch through two flops (the first request is lines later). vsync's edges are taken at one of two points of the line, a half line apart, which one comparator finds
    (`q`, `nx`: four points a line, the other two 128 clocks before them for the serration). The front porch takes what the totals change (the back porch in 480p): the syncs stand where the standard has them before the picture.
    All of the mode's numbers are registers, as before; 1080p, 480p and 576p are the same clock for clock as the RTL before it (14 setups each, the totals changed while they run).
  - The underrun check is exact per line: the fetch's done toggle carries the line it fetched, each buffer keeps
    the last line done into it (cleared at line 1080), and a line that is not its buffer's at clock 8 of its first
    output line is flagged (polly2: two or more outstanding). A dropped request costs only its own line's flag; the
    first version counted requests against completions, which a dropped request put out of step until the next
    reset (the bit set every frame after 1-3 drops, never again after 4-7; `board_vi_hole` now reads clean frames
    after the hole).
  - The LW slave takes bursts (a 64-bit strd / ldrd, a NEON copy): awlen / arlen beats, each a single access at
    the address up 4 a beat (awburst, awsize and wlast not looked at), one B after the last write beat, rlast on
    the last read beat (polly2's slave assumes single beats: a burst would hang the bus).
  - A line's reads go out back to back (bursts of up to 32 beats, split at 4 KB; polly2 waited for each burst's
    beats); its beats are written as they come, stored in guest order (GUEST_FWD 0: the phys range read upwards,
    beat j into slot 2 nl - 1 - j, its bytes reversed), so the read side does not know the byte order.
  - `f2h_irq[0]` is the raster's vsync (polly2's IRQ0, GIC 72); `[1]` crl_core's irq. Writes with `wstrb` not
    0xF are taken and ignored, the core's window included (pvr_mmio's rule). 0x118 and 0x120-0x1FC read 0
    (at the time; see the table).
  - Audio: polly2's FIFO and serializer with synchronous resets per side, the fill level registered (a clock
    late), silence until the first sample (polly2's initial value).
  - crl_de10: clk is outclk_2 of polly2's `pll` (100 MHz of its 75 / 90 / 100 / 112.5, no mux); the
    FPGA-to-SDRAM atom keeps polly2's configuration (port 0 128 bits, ports 1-2 64 bits, idle) and its clocks are
    clk; the terminator and the PLL IP are polly2's files added to the Quartus project (the terminator is
    bellwood420's, not copied into this tree). `CORE_STUB` passes through for `de10_lint`. **Changed in the
    bring-up** (BOARD.md 9, `skmp/clipper-bringup`): clk from its own `altera_pll` at `CLK_FREQ` (the clock that
    closes: BOARD.md 9.4), the video and audio PLLs as `altera_pll` instances with polly2's rates (no IP files);
    `crl_de10_term` (written for this board) in place of the third-party terminator; the ADV7513 set up by the
    FPGA (`crl_de10_adv`, an I2C master on FPGA_CLK1_50) instead of the HPS I2C pass-through; `h2f_user0_clk`
    unused. The Quartus project is `fpga/board/de10nano`.
  - The stub (`crl_board_cstub`) echoes: a write stores the word, a read returns it XOR the offset; CTRL, IRQ_STATUS
    (plain RW), IRQ_MASK and GUEST_TOP are kept for irq and the VI; wait states and the read latency come from an
    LFSR; the VI master goes to `av_*` through one command register, its beats a clock later.
- **Synthesis** (`results/board.txt`, `-P SYNTH_1CLK=1 -P CORE_STUB=1`, 3 seeds): **955 ALMs** (the FF floor: 1,909
  FFs), **11 M10K** (line buffers 4, audio FIFO 7), 0 DSP, 6.0 LUT levels, **112.5 MHz** (seeds 115.2, 112.5,
  103.9; before the review fixes 936 ALMs, 117.4 MHz). Against the budget: 1,845 ALMs and 5 M10K under, which by
  itself takes the wave 1 ledger (13: 36,073, 450 over the 85% line) to about 34,230 (81.7%) once AREA.md is
  regenerated. The number includes the stub (`--hier`: about 180 estimated ALMs, all FFs); by module (`--hier`,
  logic only: its run maps the two buffers to MLAB, so they are left out) lw 111, vi 239, vif 276, yuv 147. The three seeds' worst paths
  are all on clk (the register read mux into `rdata`, the fetch's 32-bit address add), mostly routing; the clk_hdmi
  side (148.5 MHz on the board, one clock with the rest here) is not on them, and its stages are 2-input adds and
  compares (polly2's spg, deeper, closed 148.5 MHz in Quartus).
- **Tests** (`fpga/sim/board`, `board_sim`: crl_board with the stub, the three clocks at their rates in
  picoseconds, `tb_ddr3.h` on `av_*`; 20 ctests, 17 and 3 lint, about 4 s with `-j6` once the vectors are
  recorded):
  - `board_lw` (20,000 ops, 40% stalls), `board_lw_nostall`: random single beats and 15% bursts (2 to 16 beats,
    rlast checked) over the core window, the board registers, the reserved and outside offsets, 10% partial writes; AW / W in either order with random gaps, the
    next request offered while a response is pending, random bready / rready; every read against a C model of
    the window, ids, and `f2h_irq[1]` after each op.
  - `board_irq`: IRQ_EN / MASK / STATUS combinations -> `f2h_irq[1]`; `f2h_irq[0]` = vsync.
  - `board_vi_*`: a frame after the first (2,475,000 clk_hdmi clocks) of a random XFB at a random 32-byte aligned
    guest address, every active pixel against `board_yuv_rgb` or black, hs period / width, vs with hs, 1,080 de
    lines of 1,920, where the syncs sit (hs 88 after a line's de, de 148 after hs; vs 5 lines + 88 after the last
    de, 5 lines wide, de 36 lines - 2,008 after it); then VI_STATUS: no underrun. `640_f0`, `640_f1`, `320_f0_dbl`, `320_f1`, `f1_dbl` (640 x 240),
    `f0_crop` (338 x 576, stride 1024: a width not a multiple of 16, 540 lines shown); DDR3 latency 200 with 30%
    waits (others 100-200 / 30%, 20-200 / 10%, 40-80): 0 mismatches, no underrun. `board_vi_urun` (latency 4,000,
    50% waits: the bit set, wrong pixels, cleared by a VI_STATUS read and not by another board read),
    `board_vi_hole` (the port held for 120 us mid frame: the bit set, the frame right again after the hole, then
    three reads two clean frames apart: the bit clear). `board_vi_wchg` (VI_SIZE 640 -> 320 at a vsync: two
    frames, each right at its own width). `board_vi_restart` (VI_XFB moved, then the port held from line 950 to
    the next frame's line 60, so its line 0 request is dropped: that frame from source line 2 on is the new XFB,
    the bit set, then clear after two clean frames).
  - `board_vi_scan_*` (alternating fields): the upper and the lower field at 4x (240 lines) and 2x (288), cropped, under
    the stats band (never gated) with an odd first line, every pixel; `_urun`: an underrun is still flagged.
    `board_vi_fields`: two fields in two XFBs, VI_XFB rewritten each frame at a line from vsync to past the first
    request and mid picture: every frame is all of one field on its own lines, the new one only when it was written before
    the request. Planted bugs: the raster on the live register's bits fails `_fields`; the band gated, `_band_*`; the
    underrun check on the lit lines only, `_urun`; 1 line lit at 4x, or the fields swapped, `_dbl` (and more). With
    bits 0-1 at 0 the HDMI pins and the port's reads are the same clock for clock as the RTL before them (7
    setups, 2 frames each).
  - `board_480p_*` and `board_576p_*` (27 and 29 pictures, and the special cases above): a 480p or 576p frame, some with totals off the standard's, its syncs against CEA-861 and every pixel, at DDR3 latency 200
    with 30% waits, no underrun: 640 x 480, 448, 240 doubled, 574 / 576 / 288 cropped, odd heights, both fields' scanlines, the
    band over and next to each kind of line; `_urun`, `_hole`, `_wchg`, `_restart`, `_fields` as in 1080p.
    `board_switch*`: the mode, any of the three, asked at random places of the frame and in the middle of a switch, through the real
    `crl_de10_csw` and `crl_de10_adv` and a model of the clock control block, the PLL's outputs at random phases: the select moves only
    with the gate shut, the raster in reset and the ADV7513 down; the registers answer; after a switch a whole right frame, no underrun. `board_totals*`: the totals changed at random places while a
    picture is shown: every frame has one pair, the one asked at its latch, and its picture is right. `board_lock*`, `board_dsp_lock`: AUD_CNT and AUD_VS against the pins' lrclk over
    mode switches, totals, core clock switches (100 / 140 MHz), the queue full and dry, and (the last one) the count's wrap. `de10_vcsw`:
    no runt on the gated clock.
  - `board_15k_*` (24 pictures, 480i, 240p, 576i, 288p): four fields each, every one of the 1440 x 240 or 288 pixels against the XFB of its field, the syncs against CEA-861 clock for clock, the half line, csync's shape, the picture's place, the totals.
    `board_15k_fields`: a game at any speed that has a buffer for each field or one for both: every field on the wire is of its own kind and whole, the last one written before its first request. `board_15k_totals`: 480i and 240p after each other without a switch.
    `board_15k_safe`, `_safe_xr` (random power up values): load, start, mode switches, totals, end, reset, and the program of before CAPS bit 5: whenever the ADV7513 is powered up in a 15 kHz run each line is a
    15 kHz one, and nothing is on the wire before the first mode. `de10_adv`: the table of each mode, the power down at the start and on demand.
  - `board_aud`: 2,200 samples through AUDIO_DATA: the pushes past a full FIFO wait (the longest 4,167 clocks),
    the level read back (>= 2,040), the I2S pins decoded (sampled on sclk's rising edge, a sclk after each lrclk
    edge, 16 bits MSB first): silence, then every sample once in order, then the last one repeated; the level 0.
  - `board_xr` (`--x-initial unique`, random registers and inputs at power up): lw, irq, a 320 x 240 doubled
    frame, 300 samples. `board_sim_lint`, `board_xr_lint`, `de10_lint`.
  - `board_xfb_cube_tex`, `board_xfb_240p_menu` (`full`): golden vectors recorded at test time from the homebrew
    DOLs, their last XFB copy (its CHECK_RAM before an end of frame MARK, the size from the COPY's stride) scanned
    out with both byte orders: 0 mismatches.
- **Planted bugs** (each one alone, the board ctests run):

  | Bug | Fails (of 15, lint not counted) |
  |---|---|
  | GUEST_FWD 0 beats not byte reversed | 7: the `vi_*` w/ fwd 0, `xr`, both `xfb` |
  | the 4 KB split of a burst dropped | 11 (tb_ddr3's protocol check, the pixels) |
  | the conversion's rounding 127, not 128 | 8 |
  | g's 208 e as 192 e | 9 |
  | AUDIO_DATA not waiting on a full FIFO | `aud` |
  | a write's address not taken when W came first | 10: `lw`, `irq`, `xr`, the VI setups |

  Review mutants (each alone): hs porches 100 / 44 / 136 and vs 7 / 34 fail `board_vi_640_f0` (the sync placement: every frame);
  the dropped first request's flag not kept, or VI_XFB sampled only at line 0, fail `board_vi_restart`; the fetch
  on the register's width (not the raster's) fails `board_vi_wchg`; awlen ignored, or rlast tied to 1, fail
  `board_lw` / `_nostall`; the first version's request count (with the new hole check) fails `board_vi_hole`
  (the bit back after every clean frame). Clearing the buffers' lines at line 1080 is not caught by a test (it
  only matters when a buffer's line from the last frame has the same number and both lines that would have
  replaced it were dropped).
  | the underrun tags written to the other buffer | 6: the 2x `vi_*` (a false underrun every line), both `xfb` |
  | the underrun bit cleared by any board read | `vi_urun`, `vi_hole` |
  | a lost line not stepped over (the offset a stride short) | `vi_hole` |

  Not caught: the underrun check moved outside the window (`!vin2`) failed only `board_xr`; and an underrun the
  check sees whose line still lands before the window's first pixel (a 30 us hole) is flagged with no wrong
  pixel, by design (polly2's conservative check).
- **Not done here:** bring-up (BOARD.md); Quartus (the atoms' port lists are polly2's, checked only by lint). Both
  since: the board project and its bitstream are BOARD.md 9 (Quartus took the atoms' port lists as they are).

### 6.15 The glue (wave 1 open item 4)

Who drives what between the units, in crl_core (6.16). Every port below is named as the units have it.

| Sink port(s) | Driven by | Rule |
|---|---|---|
| isp_raster `pf_*` | cp | 6.12; `pf_flush` when only the open batch is left; never with `pf_eot` |
| isp_raster `pr_*`, tsp_att `pr_*` | cp's setup store ports A, B | 4.1, `PR_LAT` 2 |
| isp_hsr `rb_*` | isp_raster `rb_*` | port to port |
| tsp_att `sp_*` | isp_hsr `sp_*` | port to port |
| tex_addr `cd_v`, `cd_tc`, `cd_i`, `cd_last`, `cd_prim`, `cd_slot`, `cd_sm`; tsp_att `c_rdy` | tsp_att `c_v`, `c_tc`, `c_idx`, `c_last`, `c_prim`, `c_slot`, `c_sm`; tex_addr `cd_rdy` | the bit layouts agree (pixel p, s / t at 25 (2p + c)) |
| tex_l1 `t_v`; tex_addr `tp_rdy` | tex_addr `tp_v`; tex_l1 `t_rdy` | |
| tex_l1 `t_tv[4p + j]` | tex_addr | `tp_p[p].pv && tp_c.ok && (tp_c.lin \|\| j == 0)` |
| tex_l1 `t_tm`, `t_two`, `t_keep`, `t_fmt` | tex_addr `tp_c.tm`, `.two`, `.keep`, `.fmt` | |
| tex_l1 `t_a[4p + j]`, `t_a2[4p + j]`, `t_n[4p + j]` | tex_addr `tp_p[p].t[j].la`, `.la2`, `.n` | `bx`, `by` are not used (tex_filt takes them from `n`) |
| tex_l1 `t_pl` (64) | tex_addr | {19'b0, fv (pipe p at 6p), fu, px (2p), pv (p), ind, last, f 5, k, lin, ok, mi 3, slot 2}, slot in bits 0-1: `tp_c.slot` 0-1, `mi` 2-4, `ok` 5, `lin` 6, `k` 7, `f` 8-12, `last` 13, `ind` 14, `pv` 15-16, `px` 17-20, `fu` 21-32, `fv` 33-44 |
| tex_filt `i_*` | tex_l1 `o_*` | `i_g` = `o_d`, `i_n` = `o_n`, `i_fmt`, `i_tm`, `i_hi` = `o_hi`; `i_slot` .. `i_fv` unpacked from `o_pl` as above (`i_map` = `mi`, `i_pi` = `px`); `o_tv`, `o_two`, `o_keep` unused |
| tex_addr `itx_v`, `itx_d` | tex_filt `itx_v`, `itx_d` | no ready (tex_addr's credits) |
| tev `tx_v`, `tx_d`; tex_filt `o_rdy` | tex_filt `o_v`, `o_d`; tev `tx_rdy` | `o_ind` unused (the TEV counts words by its slot's plan) |
| tex_addr `cr_v` | tev `tx_cr` | |
| tev `q_*` (`q_lp`) | tsp_att `q_*` (`q_lastp`) | port to port (as `glue_lint`) |
| fog `i_*` | tev `o_*` | 4.17 |
| pe `in_*` (`in_lp`, `in_pez`, `in_f`) | fog `o_*` | `in_lp` = the TEV's `o_lp` = tsp_att's `q_lastp` (the last quad of the prim, ordered prims), `in_pez` = `o_pez` |
| pe `zb` | isp_hsr `zb` | **inverted**: `pe.zb = !isp_hsr.zb`. Both start at 0; the cp loads tile 0 into the PE's other buffer (1) and SWAPs, so tile j is in buffer (j + 1) & 1 while isp_hsr counts j & 1; the drain tile keeps the count (6.12) |
| pe `zr_*`, `zw_*`; isp_hsr `zr_d` | isp_hsr; pe `zr_d` | 4.5 |
| isp_hsr `pez_rn` | pe `pez_rn` | |
| pe `tc_*` | cp | BEGIN / SWAP as 6.12; `tb_cw`, `tb_zw` read by mem's tile engine |
| pe `tb_*` | mem's tile engine | 4.12 |
| state port of isp_hsr, tsp_att, tex_addr, tex_filt, tev, fog, pe | cp | one broadcast; `bp_h` to isp_hsr, tex_addr and pe only, with `bp_d` 0xFF000000 on a header beat |
| tex_filt `tl_*`, `guest_fwd` | cp | |
| tex_l1 `inv_*` | cp, or the copy while a COPY runs | a mux on the copy's busy; `inv_rdy` to the owner |
| tex_l1 `guest_top`, `guest_fwd`, `tmem_base` | cp's registers | static while RUN |
| mem masters 0-4 | board VI (`vi_*`), tile engine, tex_l1 `m_*`, cp, copy | 4.11, 6.13 |
| every unit's `rst` | a register of `rst \|\| srst` of its own (mem's: of `rst`) | the cp's soft reset (6.12): `srst` 16 clocks, only after the gate saw mem's `idle` (`sgate` to mem's `gate` holds tex_l1's and the copy's new bursts back till then); mem, the cp's registers and the board use `rst` only. The registers (`preserve`, `dont_merge`, `dont_retime`: one net for all, retimed into the units, was a fit's critical path, SETUP.md 8.4) make a unit's reset a clock late: it comes out a clock after the cp, which offers nothing in that clock (an assertion in `crl_core`) |
| cp `pe_v`, `pe_p`, `batch_only` | the PE's `in_v && in_rdy`, not an eot, and its `in_prim`, a clock late; isp_hsr's `idle_b` (idle but for an open batch) and the other units' `idle` | what is done, and when a flush is due (6.12) |
| `front_idle`, `pipe_idle` | the units' `idle` (4.16) | the glue adds an `idle` output to isp_raster, isp_hsr, tsp_att, tex_addr, tex_filt, tev and pe (tex_l1 has one): a few flops each, in the units' own files, by the core agent |

What the wave 1 units assume and the cp now guarantees: a state slot is loaded only with none of its words in any
unit (4.2: the drains, 6.12); a slot's words at least 3 clocks before its first quad reaches the TEV (a ref goes
out after its load, and a quad is many clocks behind its ref); the fog adds 21 clocks and up to 32 quads between
the TEV and the PE (6.10), which only the drains see (through its `idle`), not a fixed latency; the other buffer's order store, BEGIN, load, then
the z port (6.12's tile sequence); `pf_flush` only when the cp needs isp_hsr to close its batch.

### 6.16 crl_core

All units in one clock: what the board instantiates and what `core_sim` (7.5) runs.

- **File:** `fpga/rtl/core/crl_core.sv` (the core agent's, after wave 2), the wiring of 6.15 and nothing else (no
  logic but the `zb` inverter, the idle ANDs, the inv mux and the units' reset registers).
- **Ports:** `clk`, `rst`; the register port and `irq` (4.15); the F2SDRAM master (`av_*`, 6.13); the VI master
  as a client port (`vi_rd`, `vi_a`, `vi_n`, `vi_wait`, `vi_rv`, `vi_d`: master 0); `guest_top`, `guest_fwd` (to
  the board's VI); `dbg_ev_v`, `dbg_ev_op` 8, `dbg_ev_end` (the cp: a command started / retired, for the bench;
  unconnected on the board).
- **Params:** the units' r0 defaults (tev `LANES` 2, tsp_att `DIV` 2, tex `PIPES` 2, copy `PX` 1 (`PX` 2 is the
  plan's rate at about 1.7x the unit's ALMs, 6.11: an owner decision), ...), passed
  through by name where the bench varies them.
- **Synthesis:** `synth.sh core crl_core <files>` (area, `--hier` for each unit's share: the sum of the units'
  results plus the glue, which should be under 100 ALMs); `--pnr` with `NGC_PNR_TIMEOUT` (it may not place, as the
  fit did not, 13). `results/core.txt` is not a ledger key; AREA.md stays the modules' sum.
- **Done:** lint clean; `core_sim` (7.5) 0 mismatches on `gold_unit` and the homebrew programs, with random DDR3
  timing, both GUEST_FWD; `core_xr`; Rayman 3 frames run locally (7.5) with their numbers in section 14;
  `results/core.txt`.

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
- `tb_ddr3.h`: the DDR3 behind the F2SDRAM port for the wave 2 benches (6.13), tested alone by `common_ddr3`.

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

`fpga/sim/<key>/plant.py`, or `fpga/sim/plant.py` for isp_raster, tsp_att and tev, runs them. Before a module is done, plant 3-5 one-line bugs of the kinds in SIM.md 4 (a rounding, a comparison, a forward,
a mask) one at a time; the bench must fail on each. Record the table in the module's section.

### 7.4 Tested with

Verilator 5.032 (5.014 before); its headers are system includes so `-Werror` builds pass with 5.032. CI does not
build the benches (SIM.md 1: ubuntu-24.04's apt Verilator is 5.020, untested here, and the lint ctests fail on
any warning, which moves between Verilator versions).

### 7.5 The full-core bench (`fpga/sim/core`, `core_sim`)

    core_sim file.ngv [-q] [-v] [--dump dir] [--frames n] [--ddr-lat a:b] [--ddr-wait pct] [--ddr-bw f]
                      [--fwd 0|1] [--model] [--max-clk n] [--seed n] [--sr n[:k]]

crl_core (6.16) against the golden vectors (GOLDEN.md), the ARM's side in C (COMMANDS.md 12), DDR3 in C.

- **The ARM's side** is `fpga/clipper-dumpload/clipper.cpp`, shared with the board's test program (clipper-dumpload,
  its README): core_sim supplies the io (the register port, `tb_ddr3`) and hooks (`--model`, `--sr`), so the
  sequence that passes here is the one that runs on the board. `core_sim [--ddr-*] --dumpload <args>` runs
  clipper-dumpload's main on the verilated core (ctests `dumpload_sim_unit`, `dumpload_sim_selftest`,
  `dumpload_sim_cube_tex`).

- **Build:** `crl_bench(core_sim TOP crl_core RTL ... VARGS -O3 --x-assign fast --x-initial fast [--threads
  N])`; `core_xr` the same with `--x-initial unique` and `+verilator+rand+reset+2`. `CORE_THREADS` (cache, default
  2): on `gold_unit` 1 thread runs 245 k clocks a second, 2 and 4 threads 280 k each (14).
- **Memory:** the DDR3 model of 6.13 (`tb_ddr3.h`) on `av_*`, configured from `--ddr-*` (default latency 40:80,
  no waits, `bw` 1); a C VI master is not needed (`vi_rd` low).
- **Layout** (COMMANDS.md 3.2, 4.10): ring at 0x30000000 (256 KB), FENCE_ADDR 0x30040000, TMEM image 0x30100000,
  EFB 0x32C00000, guest RAM at GUEST_TOP 0x35800000 (24 MB below it, reversed, `--fwd 0`, the default) or from
  0x34000000 forward (`--fwd 1`); the vectors' arenas (DDR records) where they are.
- **Start** (as the ARM's init, COMMANDS.md 12.1): reset 16 clocks; the registers (RING_BASE / SIZE, FENCE_ADDR,
  GUEST_TOP / SIZE, TMEM_BASE, EFB_BASE, CTRL with GUEST_FWD and IRQ_EN, IRQ_MASK); wait for the reset's tile
  state pass (IDLE); then INIT: the 340 tiles into DDR3, every tile's state cleared (DBG target 2: CPEND / ZPEND
  0), the TMEM image into DDR3, the copy ring (DBG target 0), the TLUT (DBG target 1: entry i the big-endian
  halfword at TMEM 0x80000 + 32 i, the r0 limit of 6.6); then RUN.
- **Records** in file order: MEM writes guest RAM (guest order to the reversed or forward layout); DDR writes the
  bytes at their phys address (both wait for IDLE first when a command was written since the last one: the
  vectors reuse arenas while a queued command may still read them); CMD copies the words into the ring at WPTR (a JUMP to 0 when the command does not
  fit before the end, waiting for RPTR when the ring is full) and writes RING_WPTR. Commands queue in the ring;
  before a check the bench waits for STATUS.IDLE (polled every 256 clocks), never by inserting a command (a FENCE
  after a ZDEAD SEGMENT is an error 0x05).
- **Checks**, each one bit for bit:
  - CHECK_TILES: each tile's 1024 colour and z words, from DDR3 with the tile's state (read through DBG) applied
    (COMMANDS.md 9.2); rows y >= 528 skipped; ZDEAD tiles colour only;
  - CHECK_RAM: the guest RAM range in DDR3 (through the layout); CHECK_TMEM: the TMEM image range (wrapping);
  - PEEK: APER_ADDR, then APER_DATA's raw word against w3; POKE: APER_ADDR, APER_DATA = w3;
  - the registers at the end: STATUS (no ERROR), FENCE_DONE against the last FENCE's value, the FENCE_ADDR word;
  - INEXACT / SPLIT segments: mismatches reported, not failed, then the expected tiles written into DDR3 and their
    states cleared (GOLDEN.md 4.7).
  The summary line `core_sim: <file> : <checks> checks , <n> mismatches` (the ctests match it), the first 20
  mismatches with tile, x, y, plane, DUT and expected words.
- **`--sr n:k`:** a SOFT_RESET in the run: from clock n, between records, the bench steps up to 20,000 clocks
  for a copy write beat taken (k 0), a tex_l1 or copy read taken (k 1) or any clock (k 2), then writes CTRL
  bit 1; the reset must finish (STATUS.IDLE in 400,000 clocks, RPTR = WPTR = 0, no ERROR) with mem's `idle` high
  every clock `srst` is (no burst of masters 1-4 in flight: a mismatch otherwise), then the vector runs again
  from its start, every check bit for bit.
- **`--model`:** gx_model runs the same records alongside; at a tile mismatch the bench prints the model's word
  too and which units' outputs it can tell apart (the model's tile against the expected one: a model bug, else the
  DUT's).
- **Dumps** (`--dump dir`): after each COPY with BP_COPY bit 14 retires, its XFB (width `(w + 15) & ~15` pixels,
  the lines `copy_xfb` writes) read back from guest RAM, YUYV -> RGB with the VI's conversion (6.14), written as
  `dir/xfb_<n>.ppm` (binary P6; n the XFB copy's number). Dumps of retail vectors stay in `rtl-scratch/r3vec/`.
- **Counts:** clocks a command (from `dbg_ev_*`) summed by OP, clocks a segment, a frame (between MARK records with
  FLAGS bit 0) and in all; the r0 PERF registers at the end; from the C side, counted on the streams through
  Verilator's public signals or the units' ports in crl_core: prim refs, spans, quads, texture requests, tex_l1
  fills, pixels written, the drains and their clocks; the DDR3 model's beats and busy clocks (port use, MB a
  frame); the simulation rate (clocks a second). `-q`: the summary and the counts only.
- **Speed budget:** a Rayman 3 frame is 1.3-2.1 M clocks at the plan's rate (CACHES.md 10: 78-124% of 1.67 M) and
  up to about 3 M at `LANES` 2 and with drains; it must run in minutes. Target at least 30 k clocks a second on
  this host (a frame in under 2 minutes), measured on `gold_unit` and recorded in section 13; nothing in the bench
  may cost more per clock than the DDR3 model's tick (checks read the model's memory directly, the register port
  is polled, not watched).
- **TEV counts:** the clocks it issues, is held, has no quad (and who has it: tex_addr, tsp_att, the isp, a copy, a
  drain, the cp), no texels, or waits for the order; its quads by stages and covered pixels. `core_sim4` is the bench
  at the TEV's `LANES` 4 (ctest `core_unit4`).
- **ctests** (labels as 7.1): `core_lint` (fails on any warning: glue_lint's rule for the whole core),
  `core_board_lint` (crl_board with `CORE_STUB` 0 and the real core); `core_unit` (the `gx_golden` vectors, `unit`), `core_unit_slow`
  (`--ddr-lat 100:200 --ddr-wait 30 --ddr-bw 0.5`), `core_unit_fwd` (`--fwd 1`), `core_xr`, `core_sr_wr`
  (`--sr 200000:0` on a 150:400, 70% wait DDR3: a SOFT_RESET between a copy's write beats), `core_sr_rd`
  (`--sr 1300000:1`, 150:400, 50% waits: reads in flight), `core_sr_any` (`--sr 500000:2 --fwd 1`); `core_cube_tex`,
  `core_fbo`, `core_3D_Light1`, `core_240p_menu` (`full`, recorded at test time as `sim_*`, each with its own DDR3
  timing or GUEST_FWD 1). Pass: 0 mismatches. A vector that ends inside a record, or without its END (or whose END
  record count is not the stream's), is a mismatch: a vector being recorded again under a run passed on the checks
  before the cut; `core_cut` (the unit vectors cut inside a record at half the file and w/o END, both must fail).
- **Rayman 3 (local only):** vectors recorded with `nullGC_headless --cpu jit --gx-inline --disc <image> [--input
  pads] --gx-golden <r3vec>/<name>.ngv --gx-golden-frames <f>:2` into `nullgc-build/rtl-scratch/r3vec/`, run with
  `core_sim -q --dump <r3vec>/rtl/<name>`; only numbers (checks, mismatches, clocks a frame, port MB a frame, the sim's
  rate) go into section 14. Never a ctest, never a commit.
- **Planted bugs** (`fpga/sim/core/plant.py build_dir [n ...]`, on the vectors the ctests recorded; each must
  fail `core_unit` or a program): `pe.zb` not inverted, no drain tile, a SWAP before the tile's load, a ref before
  its state load, `t_tv` without `lin`, the `t_pl` fields `k` and `lin` swapped, the inv mux stuck on the cp, the
  drain tile's SWAP without the STORE's `te_tbf`. The table is in 14.

## 8. Synthesis flow (fpga/synth)

    fpga/synth/synth.sh [--pnr] [--seeds n] [--save] [--hier] [-P name=value] <key> <top> <files...>
    fpga/synth/ledger.py [--check]

- `synth.sh`: sv2v, then yosys `synth_intel_alm -family cyclonev -noiopad -noclkbuf` (flattened), products to
  logic except in `multstyle = "dsp"` modules, then the counts, the ALM estimate (section 9), the DSP blocks
  (27x27 + 18x18 / 2 + 9x9 / 3), the MLABs as whole LABs (`mlab.py`, 9.1) and the LUT levels (`depth.py`).
  `-P` sets a top parameter (and goes on the harness' instance). `--pnr` builds a register harness around the
  top (`harness.py`: every input from a shift chain, every output into a loadable shift chain, so every path is
  register to register on 4 pins) and places and routes it with nextpnr-mistral on the 5CSEBA6U23I7: routed or
  not, and its fmax; `--seeds n` places and routes with `n` seeds from `NGC_PNR_SEED` (default 1) and gives
  their median (9.1). `--save` writes `fpga/synth/results/<key>.txt`. `--hier` synthesizes w/o flattening and
  prints each module's counts (`hier.py`, the same estimate; for finding where the ALMs go, not a result).
- Memories: a memory w/ `(* ramstyle = "M10K" *)` is mapped to M10K whatever its depth (`m10k.txt`, yosys's
  rules w/o the efficiency floor), so wide shallow stores need not take MLAB (half an ALM a 32x1 cell in the
  estimate); others as yosys chooses.
- `fpga/synth/core.sh [--board] [synth.sh options]`: the whole core (`crl_core`, the files of the core bench's
  `core_rtl`), or with `--board` crl_board around it (`CORE_STUB` 0, `SYNTH_1CLK` 1, key `board_core`), w/ a
  12 GB cap: yosys runs out at the default 6 GB on the whole core (`std::bad_alloc` in AUTONAME).
- `fpga/synth/quartus.sh [--board] [--save] [--report]`: the Quartus fit of the same tops (9.4).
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
  (32 x 1) half an ALM; flip-flops are taken as packed with the LUTs, but the estimate is at least FF / 2 (a
  module of mostly registers: valid bits, row masks, per slot state). This is a count of yosys' cells, not a
  packing. The FF floor changes none of the calibration numbers below.
- **Whole LABs** (`mlab.py`, the `mlab:` line): an MLAB is a whole LAB (10 ALMs) with one write port and one read
  address (32 x 20, 64 x 10), so a narrow memory or each read port copy of one takes a LAB of its own; yosys
  also puts 4 deep arrays in MLABs. The line gives the LABs (20 cells with the same addresses and write enable a
  LAB) and the estimate with them in place of the half ALM a cell. The estimate's half an ALM a cell is
  optimistic, so an MLAB heavy module reads this line too (the TEV: +277). Not calibrated (polly2's MLAB
  buffers are M10K in Quartus). The ledger (AREA.md) sums this number, the conservative one, and gives the
  half-ALM total under it.
- **fmax spread:** nextpnr-mistral's fmax moves with the placer's seed by more than most changes do: the first
  TEV netlist gave 83.2, 75.9, 88.9, 77.9 and 32.8 MHz with the seeds 1-5 (the last a router that fought
  overuse for 1,734 iterations, against 65 for seed 1: 28 ns of routing, 2.3 ns of logic). A module near the
  80 MHz rule quotes the median of several seeds (`--seeds`).
- **LUT levels** (`depth.py`): the longest register to register path, a LUT 1, a carry bit 1/16 (a 16-bit adder
  is one level more), a DSP block 5, an MLAB read 1. Optimistic in two ways the calibration (9.2) does not
  cover, since its polly2 stages have neither: an M10K read is a path start (level 0), but `crl_sdp` has no
  output register, so the block's clock-to-out (slower than a flip-flop's) comes before the logic after it; and
  a combinational MLAB read counts 1 even when two are chained in a clock (the TEV's `u_qm` then `sl_n`). And a
  module alone maps shallower than in the merged netlist: in the fit top the same RTL is 1-3 levels deeper
  (`depth.py --per`, the fit's `levels by unit:` line, 13). The 8 level rule is checked on the module's own run.
- **fmax:** nextpnr-mistral has a timing model, approximate: cell delays from a Cyclone V corner of another part
  ("1.1V 100C timing corner of sx120f", `mistral/delay.cc`) and routing delays from Mistral's analogue simulation
  of the routing nodes; it is not Quartus' model and does not know the DSP blocks (nextpnr-mistral has no DSP
  bels: the harness maps products to logic). Its fmax is a relative number. **No fmax in this repository is a
  Quartus number** but `results/quartus_*.txt` (9.4) and copy's cross-check (6.11).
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

- nextpnr-mistral reads 0.56-0.80 of what Quartus reached on these stages, so **80 MHz in nextpnr-mistral is
  100 MHz or more in Quartus** at the worst of these data points (75 MHz would be 94 MHz there); 8 levels or less
  in `depth.py` is the other bound.
  Three points, all Quartus claims from commit messages: treat it as a rule of thumb. The whole core's Quartus
  fit (9.4) is the first point of our own: 69.1 MHz in Quartus where its units read 41-110 MHz alone in nextpnr.
- crl_pe / crl_tpe, as SIM.md 3 expected, are far from 100 MHz in one stage (27-28 levels): the pe module
  pipelines them.
- Soft products: an 8x8 product in logic is 112-121 yosys LUT cells (about 56-62 estimated ALMs, booth or not)
  against about 23 ALMs in Quartus (the owner's number): the estimate over-counts logic products about 2.5x. The
  whole of polly2 `main` fits the 41,910-ALM device in Quartus and estimates 45.7k (46.3k by `synth.sh`'s
  formula on the same stat file), but that run (`nullgc-build/synth/run.sh`) is another flow: not flattened,
  booth only on 6 modules, the other products in DSP, no M10K rules (its 3,137 MLAB cells at half an ALM). So
  it is weak support that the estimate is high on a whole design, not a calibration of `synth.sh`'s number.

### 9.3 The whole-core fit (`fpga/synth/fit`)

    fpga/synth/fit/fit.sh [--stub] [--pnr] [--save] [-o dir]

`crl_fit` (generated by `fit.py` from each module's `dut.json`) puts the eight wave 1 modules side by side at their
r0 defaults, every port a port of the top (`<key>_<port>`), one clock and one reset; `synth.sh`'s harness then
registers every port (a shift chain in, a loadable shift chain out, 4,181 + 3,409 bits), so nothing is optimized
away. The modules are not wired to each other: the wave 2 glue (cp, mem, copy, fog) is what connects them.
`--stub` swaps the DSP modules (`multstyle = "dsp"`: isp_raster's start products, tsp_att's start products and
divides) for their timing stand-ins in `fpga/rtl/<unit>/syn/`, because nextpnr-mistral has no DSP bels and
places those products as logic (tsp_att alone is 17k COMB cells that way), which Quartus puts in 18 DSP blocks.
`fit.sh` asks for 12 GB (`NGC_SYNTH_MEM`): nextpnr on the full device takes about 2.6 GB and a long time.
Results in `fpga/synth/results/fit.txt`, `fit_stub.txt` (the ledger does not read them), as the flow writes them:
`NGC_PNR_TIMEOUT=60 fit.sh --pnr --save`, `NGC_PNR_TIMEOUT=30 fit.sh --stub --pnr --save`; a crl_fit result has a
`levels by unit:` line (`depth.py --per`). Numbers: section 13.

### 9.4 Quartus (`fpga/synth/quartus.sh`)

    fpga/synth/quartus.sh [--board] [--save] [--report] [-o dir]

Quartus Prime 25.1 Lite (it has the 5CSEBA6U23I7) on this host: crl_core (or crl_board around
it, `--board`: `SYNTH_1CLK` 1, `CORE_STUB` 0), every port but `clk` a virtual pin (the real top has the board's
pins and the HPS atoms, not these), `clk` 10 ns, `quartus_sh --flow compile`. The result (`results/quartus_core.txt`,
`quartus_board.txt`; the ledger does not read them): the fit's ALMs needed, registers, M10K, DSP blocks, the worst
slow model's setup slack and its fmax (1000 / (10 - slack)), the ALMs of each unit (the fit's entity table, and
the top's own: the glue and the virtual pins), each unit's worst setup slack (`quartus_sta`'s default model, the
paths that end in it) and where the 100 worst paths end. One of synth.sh's two slots; about 16 minutes and 4 GB.
Unlike nextpnr-mistral it places the products in DSP blocks and packs LABs itself, so it settles what 9.1-9.3
could only estimate:

- **crl_core** (`results/quartus_core.txt`): fits, **38,012 ALMs (91%)**, 47,126 registers, 435 M10K (79%:
  Quartus takes M10K for memories yosys left in MLAB), 30 DSP blocks; **69.1 MHz** (slack -4.48 ns at 10 ns).
  The flow's estimate of the same core is 36,276 ALMs w/ whole LABs: Quartus is 5% over it on the whole core,
  where 9.2 had it under on polly2's stages. By unit (Quartus ALMs, the flow's in brackets): tev 6,622 (3,360),
  cp 4,736 (4,295), tsp_att 4,243 (4,051), pe 3,811 (5,316), tex_addr 3,367 (3,309), copy 3,355 (3,925),
  tex_l1 3,195 (3,551), tex_filt 3,120 (3,914), isp_hsr 2,143 (1,618), fog 1,370 (1,319), isp_raster 1,276
  (1,482), mem 446 (454), the top's own 326 (the glue and 605 virtual pins). The tev is twice the flow's number
  (its lane RAMs as Quartus mapped them: registers and M10Ks, not MLABs; 9.5). Worst setup slack by unit: cp -4.09 ns, tex_addr
  -3.68, tex_l1 -3.02, tex_filt -1.91, tev -1.80, copy -1.76, pe -1.50, isp_hsr -1.38, fog -1.38, isp_raster
  -0.99, tsp_att -0.86, mem +0.01: every unit but mem misses 100 MHz, the cp most (`crl_cp_st`'s group pointer
  into `crl_cp_mm`'s request address: the 100 worst paths).
- **board + core** (`results/quartus_board.txt`): fits, **38,617 ALMs (92%)**, 48,407 registers, 446 M10K (81%),
  30 DSP blocks; **70.4 MHz** (slack -4.20 ns). The core 37,644 of it, the board's units 708 (vi 299, vif 224, lw
  117, aud 67) and its top 265 (the virtual pins, 527); the board's own paths all meet 10 ns (its worst +0.87 ns,
  the lw bridge), the 100 worst end in the core. The real top (crl_de10: pins, the HPS atoms, the PLL) loses the
  virtual pins and adds polly2's terminator and the PLL.
- **What it says:** the design fits the device (8% left, where the 85% ledger rule wanted 15%), and it runs at
  about 70 MHz, not 100: the units' nextpnr numbers (41-110 MHz) were the right warning. The flow's ALM estimate is
  near Quartus' on the whole design (37,113 against 38,617 for board + core, 4% under), not the 2.5x over-count
  of 9.2's logic products.

### 9.5 Toward 100 MHz (`skmp/clipper-b2-core`)

    fpga/synth/quartus.sh --top crl_tev          # a unit alone
    fpga/board/de10nano/build.sh --clk "100.0 MHz"

What Quartus did that 9.4 did not show, and what changed (every step bit exact: core_sim on the vectors the tests
make and on local retail vectors, 0 mismatches; a few pipeline stages move the clock counts, under 1%):

- **Async read RAMs.** Quartus keeps an asynchronous read out of the RAMs it infers on its own: a memory read
  combinationally became registers, or an M10K w/ the read address absorbed when that address was a register (the
  pop / next pointer logic then on the block's address path). The ramstyle `MLAB, no_rw_check` makes it an MLAB,
  but only on a memory outside a generate block, and copies that share a write port (crl_tev_lram's read ports)
  are merged into one memory of many read ports (registers) unless each is its own instance: `common/crl_mlab.sv`
  (one copy, one instance). The projects set `MLAB_ADD_TIMING_CONSTRAINTS_FOR_MIXED_PORT_FEED_THROUGH_MODE_SETTING_DONT_CARE`
  so a read the clock after a write is timed to see the new word (the RTL's semantics). Now MLABs: crl_tev's lrams,
  crl_fifo (every instance: copy_fetch's u_lr was an M10K w/ copy_rf's pop logic on its address), tsp_att's sqf (8 deep; `ML`), hsr_cut's rmt, fog's RANGE_K
  tables, tex_addr's diagonal flags (32 x 1: an M10K that had taken the flag's register w/ it).
- **crl_tev** alone (10 ns, virtual pins): **7,439 -> 3,539 ALMs**, 8,440 -> 3,022 registers, 31 -> 13 M10K, 0 ->
  20,672 MLAB bits (53 LABs), 107.5 -> 117.9 MHz. In the board: 3,206 ALMs, 1,872 its own logic w/ 2,475 of its
  3,242 registers: the rest of crl_tev is a rigid 8 stage pipe for LANES pixels whose stage registers carry the
  operands and the z (t3: texel / ras swizzles 128 , konst 128 ; t4: the ALU operands 280 , the z texture 48 ; t5-t7:
  the z sums , compares and the quad word ~450 ; the half wait 140 ; the output word 290 ; the register file's write
  registers 112 ; the contexts 164 , the slots 150) and the operand selects (7 way AND-OR of 11 bits , 32 a lane ,
  and the bypass). Less of it means fewer stages or lanes, not a mapping fix.
- **Indexes in DSP blocks.** sv2v (in front of Quartus then) wrote a packed array's variable index as a part select at index x width; for a
  width not a power of 2 Quartus made the product in a DSP block (9x9, ~3 ns) on the path: 10 of the 30 DSP blocks.
  cp_st's slot arrays, cp_mm's requests and tex_l1 fill's keys are unpacked, tex_addr's pixel coordinates and the
  TEV's fog z a case: 20 DSP blocks, all real products.
- **Retimed by hand:** cp_st sums the request addresses a clock ahead (the cp limited the 75 MHz build); tex_addr's
  word group registered w/ e_rem; tex_l1's fill master takes the slot's key a clock before it sums the address;
  the TLUT write and copy_rf's row write registered (rf_lseq w/ it); fog picks E's argument in s15; copy_xfb's next
  line and copy_fetch's strip span registered; cp_mm registers mem's read beats.
- **M10K address muxing** (the owner's preference: a buffer / way / slot select as address bits): already so where
  the reads are exclusive (tex_l1's way in the word address, the TEV quad FIFO's half, cp_st's group pointers by
  slot and group, the TEV colour registers by context or slot); the separate blocks left are read in the same clock
  (tex_l1's 8 banks, tsp_att_quad's lanes, tex_addr's even and odd levels, the PE's A / B), so no change.

| build (seed 1 , 100 MHz asked) | ALM | registers | M10K | DSP | fmax , slowest corner |
|---|---|---|---|---|---|
| the 75 MHz bitstream (9.4's RTL) | 38,746 (92%) | 51,195 | 434 | 30 | 78.4 MHz |
| + the MLABs of crl_tev | 35,626 (85%) | 46,001 | 416 | 30 | 79.5 MHz (cp_st -> cp_mm) |
| + no index DSPs , the retimes above | 32,959 (79%) | 43,060 | 415 | 20 | 95.3 MHz (fog , copy) |
| + fog , copy_xfb / fetch | 32,658 (78%) | 43,011 | 415 | 20 | 92.8 MHz (mem -> cp_mm 9.5 ns route , copy_rf) |
| + crl_fifo MLABs , cp_mm's read beats registered | 33,423 (80%) | 42,405 | 388 | 20 | 95.9 MHz |
| + the clock switch and the stats band (BOARD.md 9.4) , the TLUT copies' write registers dont_merge | 32,981 (79%) | 43,992 | 372 | 20 | 97.5 MHz (f2sdram -> the TLUT's write address) |
| + cp's TLUT address / data w/o the memory's ready | 32,895 (78%) | 43,843 | 372 | 20 | **101.0 MHz** , closes |
| + the band's buffer flip , the terminator's quiet registered , the TLUT write registered once before the copies | 33,053 (79%) | 44,092 | 372 | 20 | **101.2 MHz** , closes (`results/de10.txt`) |
| + crl_tev at `LANES` 4 (6.7) | 34,987 (83%) | 45,472 | 376 | 20 | 98.2 MHz , misses by 0.181 ns (`results/de10_tev4.txt`) |

The 95.9 MHz fit failed 100 MHz by 0.43 ns at one corner (0.09 at the slowest): the TLUT's registered write address,
which Quartus keeps as one register for the 4 copies (`g_c[3].w_a` feeding copy 0's block; the copies need
their own: a dont_merge / preserve, not tried), then copy_walk's y5 adder (+0.09), cp's wait state from
tex_l1 fill / tex_addr (+0.06 .. +0.3). Hold: -0.007 ns, crl_fifo u_lq's write pointer into its MLAB (the fitter's
hold fixing at one corner). The other clocks: hdmi 183 MHz, aud 133, clk50 148. The TLUT's registers kept apart
moved the worst path to the F2SDRAM read data through cp's TLUT write select (the select waited for the memory's
ready); w/ only the enable waiting, 100 MHz closes on every corner (setup 0.102 ns at slow 0 C, hold 0.092 ns at
fast 0 C; worst paths cp_reg's `ctrl` and copy_fetch's `u_lr` read address; BOARD.md 9.4). That margin was the
fitter's: the next small board change missed by 0.058 ns (seed 1: cp's `tm_tl` into the copies' write data) and
0.261 ns (seed 2: the F2SDRAM ready into their enable); a shared register stage ahead of the copies' (TLUT writes
two clocks late, the cp's barrier as before) closes again: setup 0.117 ns (slow 0 C), hold 0.093 ns (slow 0 C).

The `LANES` 4 fit (one seed) is 1,934 ALMs over the row before it, all of it crl_tev (5,105 against 3,156), and 4
M10K. The TEV has 0.504 ns left; the miss is one path outside it, tex_l1's round credits to its `t_rdy`
(`crl_tex_l1_tag`'s `t2_nh`, `crt`, `w_last`) through tex_addr's enable and `rq_take` into its count of tags in flight
(`tg_n`: bits 3, 1 and 4 fail, by 0.181, 0.115 and 0.007 ns at slow 100 C). tex_filt's TLUT misses by 0.017 and
copy_fq's count by 0.046 (slow 0 C). Changed since, not fitted yet: `tg_n` counts from registers, a clock late (6.4;
the next path from tex_l1 into tex_addr had 0.960 ns left in this fit); tex_filt takes `guest_fwd` with the word at
S0 (it went from the cp's register through the decode to the TLUT's address); the copy's load record has the strip's
x - 2, one adder less before the read FIFO's pop. The last two change no clock.
At 140 MHz it is 3.04 ns short at the slowest corner (2.74 before).

The full core (crl_su with 16 vertex slots, `LANES` 4), three seeds each round:

| RTL | ALM | M10K | DSP | Setup, seeds 1 / 2 / 3 (ns) | Hold | fmax |
|---|---|---|---|---|---|---|
| each unit's reset its own, merged with the `LANES` 4 changes (a7a4aca) | 36,679 / 36,720 / 36,691 | 380 | 33 | -0.359 / -0.140 / -0.569 | -0.060 / 0.114 / -0.051 | 96.5 / 98.6 / 94.6 MHz |
| + the paths below (6e33f2e) | 36,709 / 36,683 / 36,702 (88%) | 380 | 33 | **0.394 / 0.117 / 0.300** | 0.078 / 0.086 / 0.077 | **104.1 / 101.2 / 103.1 MHz**, all close (`results/de10_full_tev4.txt`) |
| the same at `LANES` 2, the default (ca7d211) | 34,778 / 34,704 / 34,752 (83%) | 376 | 33 | 0.095 / **0.481 / 0.654** | -0.005 / 0.068 / 0.071 | 101.0 / 105.1 / **107.0 MHz**, seeds 2 and 3 close |
| + the slots freed at the last quad (185bb1e) | 34,734 / 34,714 / 34,724 (83%) | 376 | 33 | 0.575 / -0.030 / 0.283 | -0.073 / 0.056 / -0.018 | 106.3 / 99.7 / 102.9 MHz, none closes |
| + the setup lookahead, 256 prims read ahead (c115dec) | 34,819 / 34,797 / 34,736 (83%) | 383 | 33 | **0.338** / 0.608 / **0.537** | 0.082 / -0.081 / 0.113 | 103.5 / 106.5 / **105.7 MHz**, seeds 1 and 3 close (`results/de10_full.txt`) |

The paths: the PE's tile buffer read into the factor select (a stage of its own now, 6.8), isp_raster's record RAM into
the end compares, copy_xfb's limits, the TEV's written bits into the operand select; for hold, 0.1 ns more
uncertainty on the core clock in the fitter only (`clipper.sdc`: the sign-off is as before). At 140 MHz it is 2.46 to 2.74
ns short (2.20 to 2.76 at `LANES` 2, whose seed 1 misses hold on one path, a setup store word into isp_raster's DSP). Nearest after: cp_mm's credits to cp_list's `lr_ok` (0.117), isp_raster's divide (0.300), tex_addr's level (0.363).

What fails hold from one seed to another at `LANES` 2 is one kind of path: a register placed right by the MLAB whose write address it is (crl_su_pl's `u_sd`,
the cp's small `crl_fifo`s), 0.02 to 0.08 ns short at the slow corners. The fitter's margin (0.1, then 0.15, now 0.2 ns) does not cure it: a build tries more than one seed.

**The slow paths by hand** (`skmp/timing-paths`; **no full fit yet**, so no slack on the chip is known). Synthesis' timing
before placement (it charges a flat 5 ns for a net of about 200 loads or more: good for comparing, not a slack), 10 ns:

| path | what changed | before | after |
|---|---|---|---|
| the lists' entry FIFO into cp_mm's cut address | loaded while nothing is cut; the prim's address a register | -4.20 | 0.03 |
| copy_walk's `f4` into y5 | `rgb_yuv` in two levels of three-term adders | -2.86 | 1.05 |
| the port's ready into the copy | a request goes to an idle port or is held; the write data's select from registers | -8.28 | -2.49 |
| the port's ready into copy_fetch | the ack doesn't wait for it | -7.14 | none |
| tex_l1's `t2_nh` to its `t_rdy` | the credits as a one-hot sum of products | 5.2 ns | 2.3 ns |
| tex_filt's S0 into the TLUT's address | the byte select registered with the word | -2.83 | 3.79 |
| the cp's `tm_ty` into cp_mm's write data | the type's flags set as the load starts | -1.57 | 1.48 |
| tsp_att's task counter into its RAMs, its entry FIFO into the span queue | a slot's flags and the FIFO's room registered | -6.38, -6.65 | 2.22, 4.37 |
| the cp's state into the tile engine | the op's fields load whenever it is free | -1.58 | 3.60 |
| the arbiter's grant into `lm` | loaded outside a write burst, taken or not | 0.94 | 4.39 |

| isp_hsr's pixel groups into the span queue | the queue's RAM holds the count as three terms, added behind it | 3.61 | 4.95 |
| tex_l1's ready into tex_addr's take | a `pen` of its own for the take and the next word, no adder in the payload's room | -9.16 | -4.09 |

Still long: the port's ready into cp_mm's write data (-4.83 before, -4.70 now), and tex_l1's ready through tex_addr's
`pen` and `ren` into the R stages' registers (-10.21 before, -8.88 now), two wide nets in a row (since cut between E and the
pixel stages, 6.4). The delay lines are no longer merged between units (`clipper.qsf`). Whole chip, synthesis, with the DSP's changes
(DSP.md): 37,988 -> 38,059 ALMs, 46,080 -> 46,624 registers, 38 DSP blocks as before, 2,188,955 -> 2,190,619 memory bits (the
span queue is 169 bits wide, still 5 M10K). `core_sim` over
five vectors at two DDR3 speeds: +0.02% clocks in sum. isp_hsr alone, fitted (seeds 1 / 2 / 3, worst setup slack): 1.75 / 1.35 / 1.62 ns
before, 2.69 / 2.49 / 2.83 now, 1,880 -> 1,865 ALMs. The copy alone, fitted at 8.333 ns (seeds 1 / 2): 101.3 / 97.4 MHz before its
setup, load record, stale line, lerp, line tests and clear rows were taken in registers (6.11), 129.1 / 124.3 MHz now, 3,580 / 3,562 ->
3,653 / 3,661 ALMs, 3,704 / 3,712 -> 4,218 / 4,188 registers; 3 clocks a copy more. Simulation assertions compare the
registered forms with the old ones (the prim's address, the type's flags, the slot's flags, the FIFO's room, the credits,
`wr_idle`, tex_addr's coordinates and take, the payload's room, the span's pixel count).

Units alone asked for 8.333 ns (the board's settings, virtual pins, seeds 1 / 2, the worst slow corner), before -> after: fog 123.0 / 123.1 ->
139.5 / 140.3 MHz (the reciprocal's M10K w/ its output register, fsub's shift and sum a stage each: 2 clocks more a quad, the
same rate); isp_hsr 137.9 / 126.9 -> 140.4 / 130.3 MHz (the forwards' compares a clock ahead); isp_raster 118.2 / 121.5 -> 119.8 / 129.1
MHz (the record's constants read ahead into the RAM's output register; its limit is S2, the edge signs to `rb_v` and `sent`).

Units alone asked for 7.5 ns (as above, seed 1), before -> after:

| Unit | Path (the worst slack it had -> has, ns) | Fix | MHz | ALMs |
|---|---|---|---|---|
| crl_pe4 | the colour word's format through the factors into the DSP blocks (-0.82 -> 0.33) | the word decoded as it is read; factor 1 in bit 8 alone | 112.6 -> 120.3 | 3,269 -> 3,106 |
| crl_pe4 + crl_fog | the fog factor through the products (-0.20 -> 0.25) | a copy a product, the block's input register | the late z is the limit | 4,152 -> 3,996 |
| isp_raster | the edge signs to `rb_v` (-0.29 -> 1.01), `sent` (0.03 -> 0.78); the load to `rl` (0.48 -> 1.49) | 3 dx in S1; the flags compared as the record is written | 125.8 -> 135.1 | 1,555 -> 1,586 |
| tsp_att | the events into a context's count (0.89 -> 1.72) | the events' sum in a register: a context is seen free a clock later | 119.2 -> 119.6 | 4,710 -> 4,705 |
| tev | the compare into the product's register (0.12 -> 0.95), the head's entry into `c_rem` and its context (0.47 -> 1.75) | a == b and the sub's flag from t4; a context's fields written whether a quad enters or not | 115.9 -> 125.8 (the lerp's product, not touched, is the limit: noise) | 3,547 -> 3,508 |

crl_pe4's SWAP test (its stages' valids to `held` and the clear's registers) is short in the unit alone and long only in a full
chip: it is one register now, and BEGIN does not look at it. `core_sim`, four vectors at two DDR3 speeds: the same clocks in seven of
the eight runs, -0.02% in one. Simulation assertions compare each registered form with the old one.

## 10. What comes from polly2-rtl

| r0 module | polly2-rtl source (branch) | Taken |
|---|---|---|
| isp_raster | `isp/isp_primitive_iterator_pf.sv`, `isp/isp_raster_line.sv` (main) | record prefetch, overlapped prim start, lanes of edge tests |
| isp_hsr | `buffers/taginvw_tile_buffer.sv`, `isp/isp_depth_cmp_lp.sv`, `spanner/spanner_v2.sv` (main); pixel credits and flags on items (r8) | tag buffer with fast invalidate, lane compare, span cutting |
| tsp_att | `setup/tsp_setup_stream.sv`, `fp/fp_rcp_fast.sv` (main) | streamed plane setup, the reciprocal's table guess + Newton step |
| tex_addr | `tsp/tex/tex_addr_pp.sv` (main) | pipelined address |
| tex_l1 | `tsp/tex/tex_cache_4p_1c.sv`, `tex_fetch4_ob.sv` (main) | the request queue walker, misses issued at once, in-order results, the pre-cache FIFO |
| tex_filt | `tsp/tex/tex_decode.sv`, `tex_filter.sv` (main) | decode and filter structure |
| tev | `tsp/color_combiner.sv`, `tsp/tsp_shade_v2_pp.sv` (main) | combiner lanes, skid-buffered shade pipe |
| pe | `tsp/tsp_blend.sv`, `buffers/color_tile_buffer.sv` (main); `rtl/v1/tsp/p2_pp_blend.sv`, the P10 forward (r8) | 2-stage blend, banked tile buffers, forwarding |
| cp | `spanner/record_fetcher.sv`, `lists/` (main); `polly2-de10nano/rtl/pvr_mmio.sv` (main) | record bursts and realign, the list chunk walker, the register decode |
| mem, board | `mister/sysmem.sv`, `f2sdram_safe_terminator.sv`, `polly2-de10nano/rtl/*` (main); clock options (r7/dual-peeling-4) | the F2SDRAM port, HPS bridge, scan out, audio |
| mem (arbiter) | `polly2-core/rtl/peel_core.sv` (main) | the order FIFO that routes read beats by issue order |

polly2 is a PowerVR2 renderer in floats; r0 is GX in the integers of COMMANDS.md 6.8. The structure carries over,
the arithmetic does not. The table lists the sources a file of r0 derives from, each credited by an `after
polly2-rtl <path>` line in that file. The plan (and the module sections' **polly2** lines) also named
`tsp/stage_interp.sv`, `tsp/span_expander.sv`, `tex_uvmap.sv`, `tsp_miplevel.sv`, `tex_add_mip.sv`, `tex_mem.sv`
and `peel_tile_buffer.sv` as references; no r0 file credits them, so they are not listed as sources.

## 11. Working in parallel

- Each module agent works on `skmp/rtl-r0-<key>` from `skmp/rtl-r0` and touches only:
  `fpga/rtl/<key>/`, `fpga/sim/<key>/`, `fpga/synth/results/<key>.txt`, its section of this file (6.x) and, if
  it needs a model export, a new `fpga/model/mdl_<key>.h` plus non-static wrappers appended at the end of the
  one model file it reads (tex modules: a block headed by `//<key> exports` at the end of `mdl_tex.cpp`; append
  conflicts between the three tex branches are resolved by keeping every block).
- Wave 2 (6.9): the same rules from `skmp/rtl-r0-w2`, keys fog, copy, cp, mem, board; a model export goes in a
  `//<key> exports` block at the end of `mdl_fuzz.cpp` (fog, copy) or of the model file the unit reads.
  `fpga/sim/tb_ddr3.h` is a shared file (its fixes go to the base branch first); the wave 1 units' `idle`
  outputs, `fpga/rtl/core/` and `fpga/sim/core/` are the core agent's, after the five merge (6.15, 6.16, 7.5).
- Shared files are changed only on the base branch: `mdl.h`, `mdl_unit.h`, `fpga/rtl/common/`, `fpga/sim/tb.h`,
  `fpga/sim/CMakeLists.txt`, `fpga/synth/*` (scripts, `budget.txt`), `docs/fpga/AREA.md`.
- A model change must not change a bit: `model_fuzz`, `model_unit`, `model_wii` and the `gold_*` tests pass.
- Synthesis through `fpga/synth/synth.sh` only (its memory cap and job limit); builds with `nice` and `-j6` at
  most. Scratch under `nullgc-build/rtl-scratch/<key>/`.
- Clean room: no Dolphin, libogc, GPL or Nintendo SDK code; no retail game bytes; tests use homebrew vectors and
  fuzz.

## 12. Rates the fill budget does not count

CACHES.md 10 counts sample clocks per covered quad row (2 px/clk) and one clock per flat quad; its worst frame is
at 99%. These r0 choices cost clocks that it does not count. None changes a bit; each is a parameter or a later
measurement, and all of them want the profiler (`gx_prf`) run on Rayman 3 before wave 2 is integrated:

- **TEV stages.** The TEV does one stage a clock for 4 pixels at `LANES` 4 and for 2 at the default `LANES` 2 (an owner decision), so a
  flat quad of n stages takes 2n clocks. Measured, it is 0.1% to 9.8% of the clocks
  of a frame (6.7), since the TEV is not what limits one. The C model's timing assumes 4 stages a clock
  (`--tev-par 4`, MODEL.md 4); `--tev-par 1` is `LANES` 4.
- **TEV texel FIFO.** A quad holds its texel words from its entry to its retire, so the 32 word FIFO (`TLG` 5)
  bounds textured quads of many stages: with no texture latency at all, 16 textured stages take 44 clocks a quad
  instead of 32 at `LANES` 2 (43 for 16 at `LANES` 4, 12 for 8). Words in flight in tex_addr, tex_l1 and
  tex_filt count against the same credits. `TLG` 6 is the same 4 M10K for the words and 5 more LABs for the bump
  bytes' copy.
- **The divide** at `DIV` 2 takes 2 clocks a divided coordinate a quad even when one quad row is covered
  (6.3); `DIV` 4 (1 clock) is +11 DSP blocks (which fit) and about 1,200 ALMs (2 lanes and a texcoord front, which
  do not).
- **Copies.** An XFB copy of 640 x 448 is 287 k pixels: 1.4 ms at 2 px a clock, 8.6% of a 60 Hz frame, on top of
  the fill; it reads the stored tiles from DDR3 (COMMANDS.md 15.6 fuses it into the tile store).
- **ISP start.** A prim reference costs at least 6 clocks (its 22 record words, 6.1).
- **The indirect chain** (6.4) takes 9 clocks a step (`ind_px` a component a clock) where 6.4 asks 4 (a pixel a
  clock): a quad of n stages w/ IND_CMD coordinate bits takes 9n clocks of tex_addr, 4n of the pipes. A second
  chain is about 550 ALMs. The profiler should count those stages per quad.
- **Level builds.** A TEX word makes its map's levels again (11 + 14 a level clocks); the map's requests wait. A
  slot loaded w/ all 8 maps is about 1,300 clocks of the builder (the TEX words are not compared w/ the old ones),
  behind the maps requests wait for. The profiler should count TEX loads per frame.
- **PE hot pixel.** crl_pe4 has no forward: a quad on a pixel that a quad in flight writes waits, a quad every
  5 clocks on one pixel (6.8). The vectors lose under 1% back to back; stacked tiny blended prims (particles)
  are where it shows, and those are ISP-start bound first.

## 13. Wave 1 status (merged on `skmp/rtl-r0`)

The eight wave 1 branches were built, reviewed and fixed on their own branches, then merged here. The numbers
below are from the merged tree's flow (`synth.sh --pnr --seeds 3 --save`, `ledger.py` -> AREA.md) after the
review fixes (below); every fmax is nextpnr-mistral's approximate model (9.1), the median of the placer seeds
that routed (3, tex_l1 4; an even count the mean of the middle two), never Quartus. The module sections (6.x)
keep their branch's numbers; where they differ, these are the merged ones.

| Module | ALM / budget | whole LABs | M10K / budget | DSP | LUT levels | fmax median (seeds) | Defaults that differ from the plan |
|---|---|---|---|---|---|---|---|
| isp_raster | 1,461 / 1,500 | 1,486 | 0 / 0 | 5 / 5 | 8.7 | 63.9 (63.9, 60.8, 66.3) * | first block `PR_LAT` + 14 clocks (12 planned) |
| isp_hsr | 1,602 / 2,600 | 1,608 | 23 / 36 | 0 / 0 | 7.0 | 97.8 (73.0, 97.8, 97.8) | `TYW` 5 (161-bit span queue, 169 since: 23 M10K, was 22) |
| tsp_att | 4,023 / 4,200 | 4,038 | 71 / 72 | 13 / 13 | 8.0 | 62.9 (58.5, 62.9, 67.4) * | `DIV` 2, `NCOL` 1 |
| tex_addr | 3,248 / 2,800 | 3,292 | 30 / 30 | 0 / 0 | 9.0 | 70.9 (45.7, 70.9, 72.6) | indirect chain 9 clocks a step (4 planned), latency 12 |
| tex_l1 | 3,567 / 2,600 | 3,567 | 48 / 52 | 0 / 0 | 10.0 | 55.0 (40.7, 70.5, 69.3, 32.8) ** | `NFILL` 8, hit latency 9, RGBA8 as two words |
| tex_filt | 3,914 / 3,400 | 3,919 | 32 / 34 | 0 / 0 | 8.0 | 86.8 (86.5, 86.8, 89.9) | `PIPES` 2, `MIPL` 1, TLUT 4 simple dual port copies, latency 10 |
| tev | 3,079 / 3,100 | 3,356 | 16 / 18 | 0 / 0 | 8.0 | 81.4 (70.1, 81.4, 83.5) | `LANES` 2 (4 planned: 6.7, 12) |
| pe | 5,265 / 5,800 | 5,307 | 24 / 24 | 0 / 0 | 7.4 | 83.4 (82.9, 83.4, 85.5) | no forward: a hot pixel waits (6.8) |
| **wave 1** | 26,159 / 26,000 | **26,573** | 244 / 266 | 18 / 18 | | | |

\* the DSP products placed as logic (nextpnr-mistral has no DSP bels); with the `syn/` stand-ins isp_raster's
own paths routed at 79.7 MHz on its branch. \*\* seed 1 is not repeatable: one run hit a router2 assertion
(`cursor_fwd == dst_wire_idx`), others routed at 37.0 and 40.7 MHz (`--threads 2`); `synth.sh` now runs a crashed
seed once more and counts it as `crash` if it fails again (the first merge quoted 69.3, the median of seeds 2-4
only, which left the slow seed out). The spread between seeds (tex_l1 70.5 against 32.8, tex_addr 72.6 against
45.7; the TEV's median moved from 42.0 to 81.4 with one bit more of FIFO width) is larger than most RTL changes
move it: these are routing detours in a congested corner, not logic depth, and need a Quartus run to settle.

**Simulation rate** (7.5's target, measured with the whole core): `core_sim` runs `gold_unit` at 245 k clocks a
second with 1 thread, 280 k with 2 or 4; the homebrew and Rayman 3 vectors at 237-252 k with 1 thread (14).

**Tests.** `-DNGC_WERROR=ON` RelWithDebInfo build (as CI) clean; at the merge `ctest -L sim` 93 / 93, `-L unit`
87 / 87, `-L fpga` (without gx_study) 109 / 109; after the review fixes `-L sim` 112 / 112, `-L unit` 106 / 106, `-L fpga` (without gx_study) 128 / 128;
`scripts/format_check.sh` clean. (A Release build stops on a gcc 15
`-Wstringop-overflow` in `tests/gx_xf_test.cpp:829`, a file this branch does not touch: the same on main.)

**What the merge changed** (beyond the module branches):

- **Tile field:** `TYW` 5 (ty 0-16, 528 EFB lines) in every unit; isp_hsr's default was 4. Its `lat2` bench now
  covers `TYW` 4.
- **Late-z drain:** the isp_hsr and PE branches fixed the same review finding two ways (a `pez_ret` pulse a PEZ
  quad, against a `pez_rn` count of PEZ prims retired). The merge keeps the PE's count (4.5): it needs no per
  quad match between isp_hsr's mask bits and the PE's quads, an alpha-killed quad still retires, and `last_prim`
  already rides on a span's last quad word (no `lq` field). isp_hsr compares `pez_em` (its PEZ prims whose
  `last_prim` span left) with `pez_rn`; its bench retires a prim with its last quad; 3 planted drain bugs fail it.
- **Model:** one `mdl_fz_seed(u64)` for the isp_raster and tsp_att benches (isp_raster passes its old seed mix,
  so both random streams are as on their branches).
- **Flow:** `synth.sh` has the union of the branches' options (`--hier`, the `ramstyle` M10K rules, `--seeds`
  from `NGC_PNR_SEED`, `-P` on the harness, the `mlab:` line); every module was synthesized again with it, so the
  ledger is one flow's numbers (tex_addr maps one more memory to M10K: budget 29 -> 30).

**Review fixes** (after the merge):

- **TEV tile width:** `crl_tev` had a 9 bit `q_tile` / `o_tile` against tsp_att's `5 + TYW` = 10; it takes `TYW`
  (5) now, the bench draws all 10 bits, and `glue_lint` (SIM.md 5) wires tsp_att -> tev -> pe port to port so a
  width one unit changes alone fails lint (the old TEV gives two WIDTHTRUNC warnings there).
- **Reset:** `crl_tex_addr_ind`'s valid pipe had no reset (3.1): a reset of 4 clocks or fewer with a stale valid
  shifted pixel 3's coordinates a request for the rest of the run. Reset now, whatever `en`. Every bench has an
  `_xr` build (random initial registers and inputs, SIM.md 5); isp_hsr, pe and tev needed only their benches to
  drive the valids low before the reset. 3.1 states the reset rules.
- **tex_l1 bench:** the directed stale cases also hit a stale line without `keep` and twice before the kind 4
  drop: a kind 4 that drops only kept stale lines (9 failures) and a hit that clears the stale bit (every later word)
  fail it; the random fuzz still misses both. 6.5 now says what is not exact (open item 5).
- **Flow:** `synth.sh` takes the median of the seeds that route (a crash runs again, then counts as `crash`), the
  mean of the middle two for an even count, `NGC_PNR_TIMEOUT` (minutes a seed), and writes a failed run's device
  use; `depth.py --per` gives each unit's worst levels in the fit (`levels by unit:`); the ledger sums the
  whole-LAB ALMs (9.1). `results/fit.txt` / `fit_stub.txt` are flow output again (they had hand-written `pnr:`
  lines).
- **Docs:** 10's table lists only what r0 files credit; 9.1 / 9.2 the depth and calibration limits; 6.7 the
  merged TEV numbers.

**Whole-core fit** (9.3; `results/fit.txt`, `fit_stub.txt`, flow output after the fixes): `crl_fit`, the eight
modules with registered ports, is 25,968 estimated ALMs (62.0% of 41,910; 26,384 with whole LABs), 28,578 FF, 244
M10K (44%), 18 DSP blocks (16%), 1,467 MLAB cells (115 LABs), 11.0 LUT levels at its worst. The merged netlist
maps deeper than the modules alone (`levels by unit:`): tex_filt 11.0 (8.0 alone: the lm5 lerp, `m1_h` ->
`m2_hm`), tsp_att 11.0 (8.0; 10.0 with the stand-ins), tex_addr 10.0 (9.0), tex_l1 10.0 (10.0), isp_raster 9.6
(8.7), isp_hsr 9.0 (7.0), tev 8.3 (8.0), pe 8.0 (7.4): 7 of the 8 are over the 8 level rule in the netlist that
goes to the device, against 3 on their own. Place and route with nextpnr-mistral on the 5CSEBA6U23I7 (harness
included: 4,181 + 3,409 port bits) does **not** finish for the whole of wave 1: with the products as logic it is
63,969 of 83,820 COMB cells (76%) and the placer stops (`Unable to find legal placement`); with the `--stub` DSP
stand-ins it is 51,541 (61%) and gives no result in 30 minutes (`NGC_PNR_TIMEOUT` 30; the merge's run was killed
after 49 minutes in the heap legaliser's first iteration). In two halves (`fit.py` on 4 keys each, stand-ins, scratch only) both route, congested: isp_raster + isp_hsr +
tsp_att + tex_addr 21,686 COMB (25%), 34.1 MHz after about 1,000 router iterations (worst path isp_raster's record
load, 3.4 ns logic and 25.9 ns routing); tex_l1 + tex_filt + tev + pe 29,804 COMB (35%), 26.6 MHz after about
3,200 iterations (worst path tex_l1's tag front). Alone each module routes at 42-98 MHz (above); together the
router spends the clock on detours. This is nextpnr-mistral's placer and router, not Quartus (whose fitter packs
LABs and control sets differently); it says the core is routing bound before it is ALM bound, and the whole-core
number has to come from Quartus.

**Does the core still fit?** The ledger (wave 1 measured with the MLABs as whole LABs, fog / copy / cp / mem at
their budgets, the board reserve 2,800) is **36,073 ALMs, 86.1%**: 450 ALMs over the 85% rule (35,623), 5,837
under the device, M10K 343 (62%), DSP 18 (16%); with half an ALM an MLAB cell it is 35,659 (85.1%, 36 over).
Wave 1 is 573 over its budgets: tex_l1 +967, tex_filt +519, tex_addr +492 and tev +256 (2,234), paid in part by
the others (1,661 under). The estimate over-counts logic products about 2.5x against Quartus (9.2); that the
whole estimate is high is only weakly supported (polly2 `main` fits at 45.7k, but in another flow, 9.2). So the
core is over the plan's rule by its own numbers and may fit in Quartus; that is unshown. It does not fit at the
planned rate: the TEV at `LANES` 4 (5,603 with whole LABs) would make it 38,320, 91.4%. And place and route (above) is not
shown: nextpnr-mistral cannot place wave 1 alone.

**Open (owner decisions first):**

1. (decided: `LANES` 2, 6.7; 4 is built and tested.) TEV `LANES` 2 against 4: the 4 px/clk flat path and a stage a clock for a quad cost about 2,200 ALMs the
   total does not have (6.7, 12). Without it Rayman 3 is over its frame (CACHES.md 10).
2. The texture unit is 1,943 over: tex_l1's output crossbar (about 1,000: narrow the output to the texel bits,
   an interface change, 6.5), tex_filt's GUEST_FWD swap (221: do it once at tex_l1's fill), tex_addr's second
   tier options (6.4). Or move budget.
3. fmax: under the 80 MHz rule in nextpnr for tex_addr (70.9) and tex_l1 (55.0) (medians; tev 81.4 at a median
   that moved 40 MHz with a bit of FIFO width) and, with the DSP products as logic, isp_raster and tsp_att; LUT
   levels over 8 alone in isp_raster (8.7), tex_addr (9), tex_l1 (10), and in the fit's merged netlist in 7 of
   8 units (9.6-11: tex_filt's lm5 lerp and tsp_att at 11), with `depth.py` optimistic on M10K reads w/o an
   output register and chained MLAB reads (9.1). A Quartus run of the whole fit top is the next real number.
4. ~~Wave 2 glue the merge left open~~: closed by the wave 2 specs (6.15: who drives what, `t_tv`, the `t_pl`
   layout, `in_lp` / `in_pez`, `pe.zb = !isp_hsr.zb` and the drain tile; 6.12: the state and setup slot rules,
   the BEGIN / LOAD / refs / SWAP / STORE order, `pf_flush` before a drain). Left to the core agent: the units'
   `idle` outputs (4.16).
5. tex_l1 is **not bit exact** for TMEM RGBA8 words whose `a2` line of a tap shares a set with the `a` line of
   a later tap (odd TMEM base not a multiple of 16 KB from the even one): the LRU order differs, and a kept RAM
   line made stale by a later EFB copy can then be returned stale by one and fresh by the other (6.5). Not
   generated by its bench. Fix in the RTL (a tap by tap pass for such words) or in the model (pass order).
6. CI: no Verilator job yet (SIM.md 1).
7. Routing: nextpnr-mistral cannot place the whole of wave 1, and its halves route at 26.6 / 34.1 MHz. A Quartus
   fit of `crl_fit` (with the real DSP blocks) is the next measurement; if it agrees, the congested corners
   (tex_l1's tag front and output crossbar, isp_raster's record load, the TEV's MLAB tables) come before any
   new logic.

## 14. Wave 2 status (`skmp/rtl-r0-w2`)

The five wave 2 branches (mem, board, fog, copy, cp) merged on `skmp/rtl-r0` (`--no-ff`; conflicts only in
`mdl_fuzz.cpp`, both export blocks kept, and AREA.md, made again by `ledger.py`), then crl_core (6.16) and
`core_sim` (7.5) built on them. Every number is the flow's (9.1: yosys estimate, nextpnr-mistral) but the Quartus
fits of the core and of board + core (9.4).

**Modules against budget** (AREA.md; ALMs with whole LABs):

| Module | ALM / budget | M10K / budget | DSP | LUT levels | fmax (nextpnr) |
|---|---|---|---|---|---|
| isp_raster | 1,482 / 1,500 | 0 / 0 | 5 | 8.8 | 62.7 * |
| isp_hsr | 1,618 / 2,600 | 23 / 36 | 0 | 7.0 | 100.3 |
| tsp_att | 4,051 / 4,200 | 71 / 72 | 13 | 8.0 | 64.1 * |
| tex_addr | 3,309 / 2,800 | 30 / 30 | 0 | 9.0 | 61.9 |
| tex_l1 | 3,551 / 2,600 | 48 / 52 | 0 | 10.0 | 41.5 |
| tex_filt | 3,914 / 3,400 | 32 / 34 | 0 | 8.0 | 87.8 |
| tev | 3,360 / 3,100 | 16 / 18 | 0 | 8.0 | 74.3 |
| pe | 5,316 / 5,800 | 24 / 24 | 0 | 7.6 | 83.5 |
| fog | 1,319 / 700 | 1 / 1 | 0 | 8.0 | 91.6 |
| copy | 3,925 / 2,000 | 3 / 4 | 0 | 13.0 | 63.7 |
| cp | 4,295 / 3,000 | 67 / 70 | 0 | 9.0 | 70.5 |
| mem | 454 / 1,000 | 3 / 8 | 0 | 8.0 | 110.2 |
| board | 955 / 2,800 | 11 / 16 | 0 | 6.0 | 112.5 |
| **ledger** | **37,549 / 35,500 (89.6%)** | 329 (59.5%) | 18 | | |

\* the DSP products as logic (13). Over budget: tex_addr, tex_l1, tex_filt, tev (wave 1, 13), fog +619, copy
+1,925, cp +1,304. The ledger is 1,900 ALMs over the 85% line (35,623).

**Whole core** (`core.sh --save`, 8: `results/core.txt`, informational, not a ledger key; it needs the 12 GB cap
core.sh asks, yosys stops at the default 6 GB): 35,643 estimated ALMs, 36,276 with whole LABs (86.6% of the
device), 38,960 FF, 317 M10K (57%), 3,054 MLAB cells (216 LABs), 18 DSP blocks, 13.0 LUT levels at its worst.
The units' results sum to about 300 ALMs more: yosys shares and drops logic across the ports once flattened
(mem's unused outputs among it), so this does not bound the glue; Quartus' entity table does (9.4: the top's own
326 ALMs, the 605 virtual pins in them). Board + core (`core.sh --board --save`, `results/board_core.txt`:
`CORE_STUB` 0, `SYNTH_1CLK` 1): 36,480 ALMs, **37,113 with whole LABs, 88.6%**, 40,502 FF, 328 M10K (59%), 18
DSP, 13.1 levels. nextpnr-mistral cannot place the core (`--pnr`, `NGC_PNR_TIMEOUT` 40: 79,520 of 83,820 COMB
cells, 94%, `Unable to find legal placement` after about 40 minutes), but synth.sh's harness maps all 22
products to logic (`-nodsp`; tsp_att's alone are 17k COMB cells), so that is the flow's limit, not a fit
verdict. **Quartus** (9.4) is the verdict: the core fits at 38,012 ALMs (91%) and 69.1 MHz; board + core at
38,617 (92%) and 70.4 MHz.

**core_sim** (7.5; Verilator 5.032, `-O3`, `CORE_THREADS` 2): every program 0 mismatches, bit for bit against
the model (tiles, guest RAM including every copy's bytes, TMEM, aperture, registers):

| Vectors | Checks | Mismatches | Frames | Clocks a frame | DDR3 timing / layout |
|---|---|---|---|---|---|
| `gold_unit` | 1,520 | 0 (INEXACT tiles reported, resynced: GOLDEN.md 4.7) | 6 | 25 k-789 k | 40:80; 100:200, 30% waits, bw 0.5; `--fwd 1`; `core_xr` |
| cube_tex | 943 | 0 | 2 | 892 k | 20:200, 20% waits |
| fbo | 2,147 | 0 | 2 | 3.16 M | `--fwd 1` |
| 3D_Light1 | 1,118 | 0 | 2 | 692 k-727 k | bw 0.5 |
| 240p_menu | 1,063 | 0 | 2 | 475 k-485 k | `--fwd 1`, 30% waits |

**Rayman 3** (local only, 7.5: the image's vectors, dumps and logs stay in `rtl-scratch/r3vec/`; numbers only).
Four scenes of two frames each (menu, three level 1 views): 1,463 checks each, **0 mismatches**, 2 XFB frames
dumped each. Clocks a frame 2.34-2.40 M (menu: 42 fps at 100 MHz), 5.25-5.35 M (level 1 a: 19 fps), 3.63-3.73
M (level 1 c: 27 fps), 3.99-4.11 M (level 1 f: 25 fps); 8-16 MB of DDR3 a frame. Against the plan's 1.67 M a frame
(60 fps) every level frame is 2.2-3.2x over, the menu 1.4x: TEV `LANES` 2 (open item 1, 13) and the late-z and
state drains (PERF 29: 3,800-6,200 a frame pair in level 1). The XFB bytes are checked bit for bit (CHECK_RAM);
the dumped images differ from the model's own images by at most 1 in a channel in 0.6-7% of the pixels, which is the
two tools' YUV -> RGB rounding, not the RTL.

**Simulation rate** (7.5's target 30 k): 237-252 k clocks a second with 1 thread on every vector, 280 k with 2
or 4 (`gold_unit`): a Rayman 3 frame in 10-22 s.

**Planted bugs** (`fpga/sim/core/plant.py`; mismatches on the first vectors that fail, in the order unit,
cube_tex, fbo, 3D_Light1, 240p_menu; "abort" a `$error` / assertion in a unit):

| Bug | Fails |
|---|---|
| `pe.zb` not inverted | unit: abort |
| no drain tile (the last tile stored without its SWAP) | unit: abort |
| a SWAP before the tile's load (`te_tbf` not waited for) | unit: abort |
| a ref before its state load | unit: 41 |
| `t_tv` without `lin` (tap 0 only) | unit: 396 |
| `t_pl` fields `k` and `lin` swapped | unit: 392 |
| the inv mux stuck on the cp | unit: 3 (none before the unit test had a texture copy over a cached map, below) |
| the drain tile's SWAP without the STORE's `te_tbf` | unit: 5 (the bug the core found, below) |
| `t_tv` 1 on every tap | none: only extra tex_l1 reads; a point sampled tap's other three are not used |

**What the core changed:**

- **cp, the drain tile's SWAP:** `Q_DSW` issued D's SWAP without waiting for the last STORE's `te_tbf`; with
  DDR3 slow enough the SWAP landed mid STORE and the rest of the tile's z plane was read from the render buffer
  (5 mismatches on `gold_unit`, their number moving with the DDR3 timing). Fixed (`tc_v` in `Q_DSW` waits for
  `ofree`); 6.12 step 1 says so; `cp_tb` now fails a SWAP while a STORE reads the other buffer (`cp_rand_s1`,
  `cp_rand_long` fail the bug), which it did not check before.
- **idle outputs (4.16):** isp_raster (no block in the ring or the output), isp_hsr (no span, batch, cut, cutter
  or span queue word), tsp_att (counts of the spans and quads in its FIFOs), tex_addr (the plan's stages and FIFOs,
  the tags in flight), tex_filt (its stages and the bilinear delay line), tev (its queues, the output, the colour
  register reads in flight), pe (`empty`, no clear). tex_l1 and fog had theirs.
- **gx_golden:** a texture copy over the map the rect before it sampled (its lines stay cached, stale, until the
  XFB copy drops them): the inv mux bug failed nothing before.
- **ctests:** `core_lint`, `core_board_lint`, `core_unit`, `_slow`, `_fwd`, `core_xr`, `core_cut`, `core_cube_tex`,
  `core_fbo`, `core_3D_Light1`, `core_240p_menu` (7.5).
- **Debug round 1:** every vector again 0 mismatches (homebrew: the ctests and 12 seeds of DDR3 timing, 1:2 without
  waits to 150:400, bw 0.25-0.75, 0-70% waits, both GUEST_FWD, 60 runs; Rayman 3: the four scenes with the default,
  slow and forwarded timings). One run cut short (its vector recorded again under it) passed on its first 1,204
  checks; core_sim now fails a vector without its END (7.5).

**Review fixes** (the second review of the branch):

- **SOFT_RESET hung the core** when it came between a copy's two write beats: `srst` reset the copy at once, its
  `m_wr` dropped mid burst, mem's arbiter kept `lock` (it waits for the locked master's last beat) and shut every
  master out, the VI too, and the gate waited for `wr_idle` for ever (`core_sim --sr`, old RTL: "SOFT_RESET never
  finished" on 3 of 4 DDR3 timings with 70-90% waits). And the units left reset with their reads in flight (the
  gate did not wait on mem's `idle`, which nothing read): stale beats into a fresh copy and tex_l1 (67-398
  mismatches on the vector run again after the reset). Now (6.12, 6.13, 6.15) the gate holds the cp's requests,
  its tile engine ops and COPY hand over, and mem's new bursts for tex_l1 and the copy (`sgate` -> mem's `gate`,
  a write burst going on), the units run on, and `srst` (16 clocks, the units' reset) comes only after mem's
  `idle` (no burst of masters 1-4, the VI's run on). PERF 31 is mem's `beat`. Tests: `mem_fuzz` gates now and
  then as the cp does (two new planted bugs fail it); `cp_tb` fails a tile engine op or COPY word under the gate
  and an `srst` before mem's idle; `core_sim --sr` (7.5) and the ctests `core_sr_wr` / `_rd` / `_any`.
- **Core coverage:** gx_golden's `more()` (GOLDEN.md) reaches what only the unit benches did: a tile LOAD of a
  pending partial CMASK and a FLUSH of a pending ZVAL (the cp -> tile engine `te_cm` / `te_zv` wiring), the
  copy's box filter, gamma 1.7 / 2.2, y scale, filter saturation and an RGBA6 clear's alpha, the fog's 320
  clamp, the PE's blend saturation. Each of these one-line mutations, which passed every core ctest before, now
  fails `core_unit` (mismatches of 1,616 checks): `te_zv` ^ 1: 5, `te_cm` bit 0: 10, the fog clamp at 319: 20,
  copy filter saturation 0xFE: 2, box filter + 2: 2, the y scale lerp + 127: 1, gamma 1.7 ^ 1: 1, gamma 2.2 ^ 1:
  2, the RGBA6 clear's alpha bit 0: 22, blend saturation 0xFE: 15, the filter's + 32 rounding: 2. An RGB565 clear
  is left out: the model and sw disagree on its EFB words (gx_model's own mismatches on such a vector, the RTL
  equal to the model), a model question, not the RTL's.
- **Quartus** (9.4): the whole core fits at 91% and 69.1 MHz; board + core at 92% (38,617 ALMs, 446 M10K, 30
  DSP) and 70.4 MHz. Every unit but mem misses 10 ns in the core, the cp by the most (-4.09 ns).
- **Flow:** `core.sh` (the whole core w/ its 12 GB cap, `--board` for board + core, `results/board_core.txt`),
  `quartus.sh`; AREA.md's status says `slow` past 8 levels or under 80 MHz; cp, mem and the wave 1 units whose
  RTL changed after their results (the idle outputs) synthesized again (3 seeds each): the ledger 37,523 ->
  37,549 ALMs (89.6%); cp 4,295 / 70.5 MHz, mem 454 / 8.0 levels / 110.2 MHz, tex_l1 3,551 / 41.5 MHz (seeds
  41.5, 34.2, 48.2: the same 10 levels as the earlier 55.0, nextpnr's seed spread), tex_addr 61.9 (70.9), tev 74.3 (81.4), the rest
  within 2 MHz and 20 ALMs. tex_l1's three `== '0` in a loop
  became reductions (sv2v gave Quartus a non-constant replication; same logic).
- **Style:** the lines over 120 columns the branch added are wrapped.
- **Rayman 3** again (numbers only): the four scenes 1,463 checks each, 0 mismatches, the same clocks a frame;
  with a SOFT_RESET mid run (`--sr`, 150:400 DDR3 w/ 50-70% waits, a read or a copy write in flight, one
  forwarded) and the vector again: 1,744 checks each, 0 mismatches.

**Tests.** `-DNGC_WERROR=ON` RelWithDebInfo clean; `ctest -L sim` 204 / 204, `-L unit` 186 / 186, `-L fpga`
(without gx_study) 220 / 220; `scripts/format_check.sh` clean.

**Open:**

1. Area: the ledger is 37,549 ALMs (89.6%) and the flow's board + core 88.6%, over the 85% rule; Quartus fits
   board + core at 92% (9.4), 8% of the device left. Wave 2 is over its budgets (copy +1,925, cp +1,295, fog
   +619 against mem and board under), wave 1 too (13). Owner decision: move budget, shrink copy / cp, or take
   Quartus' 92% as the line.
2. Clock: Quartus closes board + core at 70.4 MHz, not 100 (9.4); every unit but mem misses 10 ns in the core,
   the cp (-4.09 ns), tex_addr (-3.68) and tex_l1 (-3.02) most. Owner decision: retime toward 100 MHz, or bring
   up at about 70 MHz first (the Rayman 3 rates of item 3 scale down with it).
3. Rate: Rayman 3's level frames at 19-27 fps at 100 MHz; TEV `LANES` 4 (since: 6.7) takes 7-10% off them.
4. (closed: SOFT_RESET waits for mem's `idle`, review fixes above.)
5. `t_tv` on every tap passes every vector (extra fills only): no test sees tex_l1's fill count against the
   model's misses in the core.
6. 13's open items 3, 5, 6 and 7 stand.

**Bring-up** (`skmp/clipper-bringup`, the board side; BOARD.md 9): the DE10-Nano Quartus project
(`fpga/board/de10nano`: qsf / sdc / `build.sh`) around crl_de10 compiles board + core at **75 MHz** with positive
setup and hold slack on all four corners (`clk` 0.581 / 0.062 ns at its worst, fmax 78.4 MHz; 80 MHz fails by
0.74 ns in the cp; 70 MHz closed too), 38,746 ALMs (92%), 434 M10K, 30 DSP, no critical warning, no
unconstrained path. Quartus found one latch, in the cp (`crl_cp_st`'s `touch`: its result variable not set on
every path, an LRU order that never occurs): set before its loop, the same logic (the cp and core ctests pass).
crl_de10 changed (6.14, as built): its own `altera_pll` instances (`CLK_FREQ`), `crl_de10_term` and
`crl_de10_adv` (ctests `de10_term`, `_nostall`, `de10_adv`). `clipper-load` loads the rbf from the board's Linux;
`clipper-dumpload` (`fpga/clipper-dumpload`, its README; 7.5) runs a golden vector or `--selftest` on the board through
`/dev/mem` with core_sim's ARM side (`--mhz` 75, the bitstream's clock). A clean checkout's compile gives the same rbf
bit for bit. Tests: `-DNGC_WERROR=ON` clean, `ctest -L 'sim|unit|fpga' -E gx_study` 233 / 233, format_check clean.
On hardware: `clipper-load` loaded it and `clipper-dumpload` ran a recorded vector on a DE10-Nano: 1463 checks, 0
mismatches, 2 frames at about 4.5 M core clocks a frame (owner, 2026-12-20).
