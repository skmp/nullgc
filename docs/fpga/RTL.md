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
  clock. Lane counts are parameters; the defaults fit. **Not met as built:** the TEV's default is `LANES` 2 (half
  a quad a stage a clock: flat quads at 2 px/clk too), since 4 lanes do not fit its budget; an owner decision
  (6.7, section 12).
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
      |  texcoords of each quad -----> [tex_addr] fetch plan, indirect chain -> requests,   |
      |                                  lod, level, wrap, texel lines (2 pipes, 4 taps)    |
      |                                     v                                              |
      |                               [tex_l1] 32 KB 2-way, 8 banks, miss queue -> [mem]    |
      |                                     v                                              |
      |                               [tex_filt] decode, TLUT, bilinear, trilinear          |
      |                                     v texels, in request order                     v
      |                               [tev] LANES pixels a stage a clock (2 as built, 4 the plan), bump, z texture,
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
  carries that mark.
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

- A slot is not reloaded while any quad or prim of it is in any unit, the quad FIFOs included (the TEV's holds
  64): the cp has to know when a slot's last prim has left the PE (no unit exports a per slot busy bit).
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
  the round trip (the request, tex_addr's 12 clocks to its first tap, tex_l1, tex_filt, the TEV's read): at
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
| tev | 1 | 3,100 | 18 | 0 | `LANES` 2 (the plan's 4 is over, 6.7), a stage a clock, bump, z texture, alpha test |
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
  store 56 (4.1) + state store 4 + ring prefetch 4 + per-tile state 1 + spare 5, copy ring 2 + gamma 1 + line 1,
  fog ROMs 1, DDR3 FIFOs 8, VI and audio 16.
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
  the steps, the offsets). Per quad: `pl_quad` and `pl_px` adders, the clamps. Texcoords: a texcoord front a
  plane a clock (`ceil(3 / NG)` of them, `NG = 4 / DIV`), per pixel the 60-bit uncovered value from a covered
  one (`pl_px` with `c0`) as `b' + o[i] - 2^47 M` (one add a pixel), `>> 14`; then a divide lane a pixel a
  clock: the leading one, `mdl_rcp21` (32 x 12 table, an 8 x 7 in logic, a 21 x 13 and a 13 x 13 product),
  `mul_sr` as two 27 x 21 products side by side (no second pass), the shift and `gx_tc_wrap`; `gx_tc_aff` for TCA
  coordinates. Flat prims (no texcoord) run at a quad a clock. Spans issue in order (the pe blends in that order),
  so a span whose prim is not started yet holds the ones behind it: the start is hidden behind the span queue.
- **Params:** `DIV` 2 (divides a clock, pixels of one coordinate), `NCOL` 1 (colour lanes of 4 channels: a 2
  colour prim takes 2 clocks a quad, which the TEV takes anyway: it needs a stage for each colour, 12), `NTC` 8,
  `TYW` 5. **Latency:** a quad 5 clocks after its issue, about 9 after its span when the prim is started; a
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
- **Params:** `PIPES` 2. **Latency:** about 6 clocks request to first tap (built: 12).
- **Budget:** 2,800 ALM, 4 M10K, 0 DSP.
- **Built (r0):** `fpga/rtl/tex_addr` (README there), bench `fpga/sim/tex_addr`. 3,285 ALM (485 over budget, paid
  as in 5; the README has the blocks and the ways down), 29 M10K, 0 DSP, 9 LUT levels; nextpnr-mistral
  (approximate) 76.3 MHz routed at seed 1, 35 .. 76 over 5 seeds (82 .. 105 post-place; the worst paths router
  detours around a congested spot): below the 80 MHz rule, open until a Quartus run (README). Latency 12 clocks request to first tap. The chain runs a component a clock w/ the next step issued
  while one drains: 9 clocks a step back to back, 11.3 on average in the bench; a stage whose coordinate is its
  `tc` and an indirect fetch w/o a scale a clock for all 4 pixels. The level builder rebuilds a dirty map in the
  background (11 clocks a map, 14 a level), the map a request waits for first.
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
  credits come back 2 clocks after a round issues), `QD` 32. **Latency:** hits 9 clocks; a full rate of 2 pixels
  (8 taps) a clock without bank conflicts (4 tag banks, a hashed bank of the set: 1.3 rounds a 2 x 2 footprint
  over pitches 1-256; `tex_l1 --rate`).
- **As built** (the neighbours take these): RGBA8 words come out as two words (`o_hi` 0: the `a` groups, 1: the
  `a2` groups; tex_filt pairs them, half rate for RGBA8); the tap's `fu`, `fv`, `f`, `bx`, `by` ride in an
  opaque payload `t_pl` (`PLW` 64, packed by tex_addr, unpacked by tex_filt); `inv_rdy` (an invalidate is taken
  when the tag side is idle), `idle` (nothing in flight: a copy waits for it before it writes memory, a fill may
  be reading), `guest_top`, `guest_fwd`, `tmem_base` (the fill addresses, COMMANDS.md 3.3).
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
- **Params:** `LANES` 2 as built (the plan's 4: below), `QLG` 6 (a 64 quad FIFO, covers the miss latency), `TLG` 5,
  `TYW` 5 (the tile's y bits, 4.6: `q_tile` / `o_tile` are `5 + TYW` bits as tsp_att's).
- **Budget:** 3,100 ALM, 18 M10K (quad FIFO 64 x about 530 bits, 14; texel FIFO 4), 0 DSP.
- **Tests:** random TEV states (all registers, 1-16 stages, 0-4 indirect stages, z texture, alpha tests) and
  random quads, against `mdl_tev_shade` (colour, z, zf, mask); the bench's sampler records the texels it gives
  the model (in call order) and the DUT gets the same words with random delays.
- **polly2:** `tsp/color_combiner.sv` (calibrated in section 9), `tsp/tsp_shade_v2_pp.sv` (the shade pipeline
  with a skid buffer).

**As built** (`fpga/rtl/tev/`: `crl_tev.sv`, `crl_tev_alu.sv` a lane, `crl_tev_lram.sv` the MLAB copies;
`fpga/sim/tev/`).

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
- **LANES:** a parameter, 2 or 4. **The default is 2, not the plan's 4**, and this is **an owner decision**: a
  context is half a quad (pixels 0 1, then 2 3, both reading the quad's texel words), a quad of n stages takes
  2n clocks, flat quads too (the quad FIFO takes one every 2 clocks), half 0's results wait for half 1 in t7.
  `tev_rate` / `tev_rate4` pin it (2n / n clocks a quad, no stalls). `LANES` 4 is a quad a stage a clock but
  measures 5,301 estimated ALMs (`results/tev_l4.txt`), 2,201 over the 3,100 budget, and the 85% total
  is already 450 over (13; AREA.md). So the plan's rate (section 1, CACHES.md 10) and the fit cannot both be had:
  - `LANES` 2 (as built): fits the budget's units; the flat path is 2 px/clk, and CACHES.md 10 without the
    flat path is 104-110% of a 60 Hz frame on Rayman 3's mean, 124% worst, before the stage counts (section 12).
  - `LANES` 4: the rate; 2,201 ALMs from other units or the board reserve, and its fmax
    (35.4 MHz, nextpnr-mistral) wants the register file and operand fanout pipelined first.
  - Either way, the profiler's stages per quad on Rayman 3 (section 12) tell how much the rate matters.
- **Order and credits:** a quad enters a context in ring order once all its texel words (the slot's plan
  length, computed in the 2 clocks after the slot's words) are in the texel FIFO and it ends after the quad
  before it (n > the stages that one has left), so quads leave in order. When a quad leaves, its words go to a
  counter that gives one back a clock on `tx_cr` (a word a pulse, 4.7: tex_addr's `cr_v`); the FIFO's own
  free count moves at once. The texel FIFO is 32 words (`TLG`), the quad FIFO 64 quads (`QLG`); the texel FIFO
  bounds textured quads of many stages (section 12).
- **Latency:** 4n + 4 clocks from a quad's entry to `o_v` (n stages, 1 if `sm` is 0), plus about 3 through the
  quad FIFO and the texel wait; LANES 2 one more for the second half. Credits 2 or more clocks after `o_v`.
- **Rules** (4.2): a state slot's last word at least 3 clocks before a quad of that slot and no word while one
  is in the TEV (its quad FIFO included); a colour register word holds the pipe a clock (it uses the register
  file's write port). No skid: the output is a register, the pipe holds on `!o_v || o_rdy`.
- **Area** (`fpga/synth/results/tev.txt`, LANES 2, with the 10 bit tile): 3,079 ALM estimated (3,356 with the
  MLABs as whole LABs, 9.1: 58 LABs, the ledger's number), 2,878 FF, 16 M10K (the quad and texel FIFOs, the
  stage ops), 606 MLAB cells, 0 DSP, 8.0 levels. Over the 3,100 budget by 256 with whole LABs (the small per
  slot and per context arrays as registers instead measured no better). LANES 4 (`results/tev_l4.txt`):
  5,301, 4,330 FF, 20 M10K, 8.0 levels.
- **fmax** (nextpnr-mistral, its approximate model, 9.1): LANES 2 81.4 MHz, the median of the seeds 1-3 (70.1,
  81.4, 83.5; `results/tev.txt`). The same RTL with a 9 bit tile gave 80.3, 42.0, 38.4 (median 42.0) and the
  branch's netlist 42.0, 82.0, 80.6: one bit of FIFO width moves the median by 40 MHz, so the seeds' spread, not
  the RTL, sets this number. It sits at the 80 MHz rule (9.2) at best, so 100 MHz in Quartus is not shown; the
  critical paths are 70-90% routing (t6's sum and clamp, t5's product). The deepest logic is 8.0 levels alone,
  8.3 in the fit's merged netlist (10 in the merge's netlist: two combinational MLAB reads in one clock, `u_qm`
  then `sl_n`, 9.1).
  LANES 4: 35.4 MHz, one seed (2,680 router iterations).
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
  1257 / 1074; a quad's credits a word short (the credit checks). Two are no bug (0 / 0): == excluding > (they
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
  so back-to-back quads on one pixel never stall. **r0 deviation (crl_pe4):** no forward. The blend takes 4
  stages at 100 MHz (crl_pe's one stage is 27 LUT levels), so a forward cannot hide it; a quad with a pixel that
  a quad in flight writes waits in A, and a hot pixel takes a quad every 5 clocks. Measured back to back (a quad
  offered every clock, `pe_sim`'s summary): `sim_unit` 0.03% of the clocks wait, 3D_Light1 0.84%, cube_tex, fbo,
  240p_menu 0; the fuzz's hot spots 35%. It binds only for ordered (blended) prims of fewer than 4 quads stacked
  on one quad (batch winners are one a pixel), and such prims cost at least 6 clocks of ISP start each (12).
  A forward of D's word into B would make it 4 clocks. Colour plane in 4 banks by (x + 2 (y & 1)) & 3 at y * 8 +
  (x >> 2), so that both a quad and 4 pixels of a row (a 16-byte beat of the DDR3 tile, COMMANDS.md 3.2) are one
  word of every bank: (x & 1, y & 1) banks would put a beat in 2 banks and halve the load / store rate. z in 8
  banks by (x & 3, y & 1) (4.5). Clears at bank width. Products in logic; the fog blend as one product a channel
  (`s + ((c - s) f + 128 >> 8)`, the same bits as `crl_pe`'s two).
- **Params:** `LANES` 4 (the quad of the PE input: no other value is built). **Latency:** 6 stages; a quad a
  clock.
- **Budget:** 5,800 ALM, 24 M10K, 0 DSP.
- **Tests:** the existing `crl_sim` flow with this DUT behind the hooks (`tile_begin`, `pe_px`, `tile_end`, and
  `isp_z` through the z port): `sim_unit` and the program vectors, 0 mismatches; a fuzz like `sim_fuzz` with
  quads (random states and quads against `mdl_pe_px`, many quads on one pixel back to back, random stalls), and
  SIM.md 4's planted bugs.
- **polly2:** `tsp/tsp_blend.sv` (2-stage blend, 125 MHz in Quartus), `buffers/color_tile_buffer.sv`; r8's
  `rtl/v1/tsp/p2_pp_blend.sv` and P10 forward; the plan's `peel_tile_buffer.sv` is not a source (10).

### 6.9 Wave 2

Built after wave 1, on the interfaces above. One line each; their specs come with wave 2.

- **fog:** `mdl_fog_factor` (`gx_fog_setup` state, `gx_fog_z` picks `zf`), a quad a clock; the 256 x 16
  reciprocal ROM and the curve table in one M10K; products 12 x 13 and smaller in logic. Smallest; first.
- **copy:** `mdl_copy`: EFB -> XFB / texture through the 2 KB ring, filter, gamma, y u v, y scale, every format,
  clears (whole tiles pending, partial written). Lockstep on guest RAM and tiles (the model's copy fuzz). At
  least 2 px a clock (section 12).
- **cp:** the ring (COMMANDS.md 4), segments, tile table and lists, the setup store (64 slots in the `gx_prim`
  layout with two read ports, 4.1), state slots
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
build the benches (SIM.md 1: ubuntu-24.04's apt Verilator is 5.020, untested here, and the lint ctests fail on
any warning, which moves between Verilator versions).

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

- nextpnr-mistral reads 0.56-0.80 of what Quartus reached on these stages, so **80 MHz in nextpnr-mistral is
  100 MHz or more in Quartus** at the worst of these data points (75 MHz would be 94 MHz there); 8 levels or less
  in `depth.py` is the other bound.
  Three points, all Quartus claims from commit messages: treat it as a rule of thumb, and add a Quartus run of
  one wave 1 module when a Quartus host is available.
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
| mem, board | `mister/sysmem.sv`, `f2sdram_safe_terminator.sv`, `polly2-de10nano/rtl/*` (main); clock options (r7/dual-peeling-4) | the F2SDRAM port, HPS bridge, scan out, audio |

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

- **TEV stages.** The plan's TEV does one stage a clock for 4 pixels (`LANES` 4). As built (6.7) the default is
  `LANES` 2, one stage a clock for 2 pixels: a quad of n stages takes 2n clocks (`tev_rate`), flat quads too, so
  the flat path is 2 px/clk, not CACHES.md's 4, and a textured quad of more than one stage falls below 2 px/clk.
  CACHES.md 10's row without the flat path (2 px/clk, a sampler each) is 104-110% of the frame on the mean, 124%
  worst, before counting the stages; with `LANES` 2 r0 does not fit Rayman 3 at 100 MHz. `LANES` 4 costs about
  2,200 more estimated ALMs (5,301 against 3,071), which the 85% total does not have: **an owner decision** (6.7
  lists the options). The C model's timing assumes 4 stages a clock (`--tev-par 4`, MODEL.md 4); `--tev-par 1`
  is one stage a quad a clock (`LANES` 4), and `LANES` 2 is half of that. The profiler should count stages per
  quad (flat and textured) first.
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
| isp_hsr | 1,602 / 2,600 | 1,608 | 23 / 36 | 0 / 0 | 7.0 | 97.8 (73.0, 97.8, 97.8) | `TYW` 5 (161-bit span queue: 23 M10K, was 22) |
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

1. TEV `LANES` 2 against 4: the 4 px/clk flat path and a stage a clock for a quad cost about 2,200 ALMs the
   total does not have (6.7, 12). Without it Rayman 3 is over its frame (CACHES.md 10).
2. The texture unit is 1,943 over: tex_l1's output crossbar (about 1,000: narrow the output to the texel bits,
   an interface change, 6.5), tex_filt's GUEST_FWD swap (221: do it once at tex_l1's fill), tex_addr's second
   tier options (6.4). Or move budget.
3. fmax: under the 80 MHz rule in nextpnr for tex_addr (70.9) and tex_l1 (55.0) (medians; tev 81.4 at a median
   that moved 40 MHz with a bit of FIFO width) and, with the DSP products as logic, isp_raster and tsp_att; LUT
   levels over 8 alone in isp_raster (8.7), tex_addr (9), tex_l1 (10), and in the fit's merged netlist in 7 of
   8 units (9.6-11: tex_filt's lm5 lerp and tsp_att at 11), with `depth.py` optimistic on M10K reads w/o an
   output register and chained MLAB reads (9.1). A Quartus run of the whole fit top is the next real number.
4. Wave 2 glue the merge left open: tex_addr -> tex_l1 (a valid per tap `t_tv` = pixel valid and `ok` and tap 0
   or `lin`; the `t_pl` payload, 6.4 / 6.5), the PE's `in_lp` = the quad stream's `last_prim` and `pez`, the cp's
   slot rules (4.2), the PE's BEGIN / SWAP / store order (4.9), isp_raster's `pf_flush` from the cp.
5. tex_l1 is **not bit exact** for TMEM RGBA8 words whose `a2` line of a tap shares a set with the `a` line of
   a later tap (odd TMEM base not a multiple of 16 KB from the even one): the LRU order differs, and a kept RAM
   line made stale by a later EFB copy can then be returned stale by one and fresh by the other (6.5). Not
   generated by its bench. Fix in the RTL (a tap by tap pass for such words) or in the model (pass order).
6. CI: no Verilator job yet (SIM.md 1).
7. Routing: nextpnr-mistral cannot place the whole of wave 1, and its halves route at 26.6 / 34.1 MHz. A Quartus
   fit of `crl_fit` (with the real DSP blocks) is the next measurement; if it agrees, the congested corners
   (tex_l1's tag front and output crossbar, isp_raster's record load, the TEV's MLAB tables) come before any
   new logic.
