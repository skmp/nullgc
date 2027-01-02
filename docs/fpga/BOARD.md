# DE10-Nano / MiSTer board note for clipper-rtl-lite

Status: research note, 2026-12-16; section 9 (the board project, the first bitstream and how to load it) added 2026-12-20. It describes the resources the FPGA renderer (clipper-rtl-lite) and the ARM side of nullGC have on a MiSTer (Terasic DE10-Nano), and what still has to be measured on hardware. It feeds the memory models of the texture-traffic study (`docs/fpga/TEXTURE_STUDY.md`) and the memory map of `docs/fpga/COMMANDS.md`.

## How to read the numbers

Every number carries a tag:

- **[S n]**: taken from source n in the reference list at the end (datasheet, manual, vendor code, or a published measurement). Checked for this note.
- **[D]**: derived by arithmetic from [S] numbers. The working is shown.
- **[U]**: unverified: an estimate, a secondary source, a forum post, or something recalled and not re-checked. Do not design to a [U] number without measuring it.
- **[M]**: to be measured on hardware (section 8).

"polly2" means the owner's polly2-rtl repository [S 14]. Its `main` branch (polly2-rtl-lite, r6b) is the core that ran on a DE10-Nano. Its `r8/develop` branch is the accurate, not-cut-down core and has no board data.

## 1. Summary

| Item | Value | Tag |
|---|---|---|
| FPGA | Cyclone V SE 5CSEBA6U23I7: 41,910 ALMs, 166,036 registers, 553 M10K (5,662,720 bits), 621 Kb MLAB, 112 DSP blocks (224 18x18), 6 FPGA PLLs | [S 1, 2, 9] |
| HPS | 2x Cortex-A9 at 800 MHz, 32 KB + 32 KB L1 each, 512 KB shared L2, NEON/VFP | [S 1, 2] |
| HPS DDR3 | 1 GB, two x16 chips, 32-bit bus, 400 MHz (800 MT/s): 3.2 GB/s theoretical | [S 2, 3] |
| FPGA access to DDR3 | f2sdram: up to 6 command ports, 4x64-bit read + 4x64-bit write data ports (256 bits each way). Not cache coherent | [S 1, 4, 5] |
| What the MiSTer framework takes | the 128-bit f2sdram port (ascal scaler, 100 MHz) and one 64-bit port (ALSA audio + palette). The core gets ONE 64-bit port (`DDRAM_*`) | [S 6] |
| Measured f2sdram throughput (DE1-SoC, same DDR3 rate, 100 MHz fabric, bare metal, long DMA streams) | 64-bit port: ~800 MB/s read or write (= port peak); 128-bit: ~1570 MB/s; 256-bit read: 2779 MB/s | [S 7] |
| DDR3 read latency seen from the fabric | unknown. A secondary source says 100-200 ns, non-deterministic | [U], [M] |
| SDRAM module | 32 MB: one AS4C16M16SA-6 or W9825G6KH-6 (256 Mbit, x16, 4 banks x 8192 rows x 512 columns), 13 address lines, 16-bit data | [S 8, 10] |
| SDRAM peak | 2 bytes per clock: 200 MB/s at 100 MHz, 266 at 133, 333 at 167 | [D] |
| SDRAM clock in practice | fastest listed MiSTer core 126 MHz; boards are tested at 130-140 MHz; 167 MHz is the chip rating but not a board guarantee | [S 11], [U 18] |

Main conclusions for the design (details in section 7):

1. The FPGA has room for a tile engine but not a lavish one. The framework and the HDMI path take a large, unmeasured share of the device (section 4.3).
2. A 32x32 tile of colour plus Z fits in about 6-8 M10K. The tile buffers are not where the block RAM goes; the texture cache and the queues are.
3. In the standard framework the core has a single 64-bit DDR3 port. A second one is only available if the core drops ALSA and the palette (or the whole framework, as polly2 did).
4. The SDRAM peak is tight for full EFB traffic at 60 fps (section 5.5). Skipping the load of cleared tiles and storing only what is needed is required, not optional.
5. f2sdram is not coherent with the A9 caches. Texture data the CPU writes into guest RAM must be cleaned out of L1/L2 before the FPGA reads it. This sets a CPU cost on every GX sync point (section 6.4).

## 2. The FPGA: Cyclone V SE A6 (5CSEBA6U23I7)

| Resource | Count | Tag |
|---|---|---|
| Logic elements | 110 K | [S 1] |
| ALMs | 41,910 | [S 1] |
| Registers | 166,036 | [S 1] |
| M10K blocks | 553 (10,240 bits each, 5,662,720 bits) | [S 1 Table 18, 9] |
| MLAB | 994 blocks, 621 Kb (32 x 20 bits each; up to 25% of ALMs) | [S 1] |
| Variable-precision DSP blocks | 112 (224 18x18, or 112 27x27, or 336 9x9) | [S 1] |
| FPGA PLLs | 6 | [S 1] |
| FPGA GPIO in the U484 package | 145 | [S 1] |
| Speed grade | I7 (industrial temperature, speed grade 7) | [S 2] |

Notes:

- The Cyclone V overview gives the SE A6 M10K total as 5,570 Kb in its resource table and 5,530 Kb (553 blocks) in its memory table [S 1]. 553 blocks is what Quartus reports for a full design on this part [S 9]. Use 553.
- M10K shapes (single port): 256x40/32, 512x20/16, 1Kx10/8, 2Kx5/4, 4Kx2, 8Kx1 [S 1]. A 1024-deep, 24-bit wide array (one 32x32 tile of 24-bit values) needs 3 blocks in 1Kx10 mode [D].
- polly2 timing results on this part, for scale: units closed at 103-133 MHz after work; its core ran with a selectable clock of 75 / 90 / 100 / 112.5 MHz (polly2 `main`, `polly2-de10nano/rtl/sys_top.v`), and a `r7` branch added 130 MHz and says "Stable @ 130 mhz" (commit 951095c) [S 14]. Plan the tile engine for 100 MHz first [U].
- A full design that fills the part: the Konami Hornet MiSTer core used 39,705 ALMs (95%), all 553 RAM blocks, 103 of 112 DSPs [S 9]. It shows that the full MiSTer framework plus a large core can be fitted, and that block RAM runs out first.

## 3. The HPS (ARM side)

- Dual Cortex-A9 MPCore at 800 MHz on the DE10-Nano (the device allows up to 925 MHz) [S 1, 2]. Each core: 32 KB I + 32 KB D L1. Shared 512 KB L2 [S 1]. NEON/VFPv3.
- nullGC runs the Gekko CPU on one core and GX FIFO / CP / vertex loading / XF / setup / binning on the other (owner decision; `docs/dynarec/DESIGN.md`). Linux and the MiSTer main process also run there.
- The HPS reaches the FPGA through three bridges: HPS-to-FPGA AXI (32/64/128 bit), lightweight HPS-to-FPGA (32 bit, low latency, for registers), FPGA-to-HPS AXI (32/64/128 bit, the only path to the ACP, i.e. cache-coherent access) [S 1, 5].
- polly2 put its register map on the lightweight bridge at 0xFF200000, loaded its VRAM image with `/dev/mem`, and signalled render done on FPGA-to-HPS interrupt 1 = GIC ID 73 (SPI 41), with a small kernel driver turning it into a signal (polly2 `main`, `driver/polly2/README.md`) [S 14]. The same scheme fits nullGC.

## 4. The MiSTer framework (`sys/`)

Source: Template_MiSTer at d6324f2 (2026-11-20) [S 6]. Only the facts below were read from the code; the framework is GPL, and nothing of it is copied here.

### 4.1 What `sys/sys_top.v` instantiates

- `sysmem_lite`: the f2sdram wrapper with three ports:
  - `ram1`: 64-bit Avalon-MM, 29-bit word address, 8-bit burst count, clocked by the core. Exposed to the core as `DDRAM_*` (`DDRAM_CLK`, `DDRAM_ADDR`, `DDRAM_BURSTCNT`, `DDRAM_BUSY`, `DDRAM_DOUT`, ...).
  - `ram2`: 64-bit, clocked by `clk_audio`, shared by `ddr_svc` between the ALSA audio reader (channel 0, unless `MISTER_DISABLE_ALSA`) and the palette loader (channel 1, 128-beat bursts).
  - `vbuf`: 128-bit, 28-bit address, at `clk_100m` (100 MHz), used by the `ascal` scaler.
  - 128 + 64 + 64 = 256 bits: all four read and four write data ports of the f2sdram interface are in use [D from S 4].
- `ascal`: the video scaler, with its frame store at DDR3 0x20000000, size 8 MB (2 MB with `MISTER_SMALL_VBUF`), 128-bit Avalon at 100 MHz. Filters: nearest, bilinear, sharp bilinear, bicubic, polyphase. Single or triple buffering.
- With `MISTER_FB`, the core can point `ascal` at its own frame buffer in DDR3 (`FB_EN`, `FB_FORMAT`, `FB_BASE`, `FB_WIDTH`, `FB_HEIGHT`, `FB_STRIDE`). Formats: 8 bpp palette, 16 bpp (565 or 1555), 24 bpp, 32 bpp. There is no YUV 4:2:2 format, so the GameCube XFB (YUV 4:2:2 in guest RAM) cannot be scanned out directly; something must convert it [S 6].
- The Linux frame buffer path (`LFB_*`, set from the HPS) uses the same `ascal` frame-buffer input [S 6]. Whether nullGC can drive it directly from user space is [U].
- OSD, HDMI PLL and its fractional adjust (`pll_hdmi_adj`), audio filters and outputs, the analogue video path (scandoubler, scanlines, shadow mask, YC out, VGA), `hps_io` (the core's link to the MiSTer main process), and the f2h interrupts (`f2h_irq = {video_sync, HDMI_TX_VS}`).
- Optional second SDRAM (`MISTER_DUAL_SDRAM`, `SDRAM2_*` pins), which takes over pins used by other add-on boards.

### 4.2 What a core gets

- One 64-bit DDR3 port (`ram1`) at the core's clock.
- The SDRAM pins (`SDRAM_A[12:0]`, `SDRAM_BA[1:0]`, `SDRAM_DQ[15:0]`, `SDRAM_DQML/DQMH`, controls, `SDRAM_CLK`, `SDRAM_CKE`). The core brings its own SDRAM controller.
- The video, audio, OSD and HPS I/O interfaces.

If the core needs a second DDR3 port, the choices are:

1. Disable ALSA (`MISTER_DISABLE_ALSA`) and the palette and take over `ram2`. This needs a framework edit; the palette path is used only with `MISTER_FB` palette formats [S 6].
2. Share `ram1` between texture reads and other traffic with an arbiter in the core.
3. Drop the framework, as polly2 did: its own `sys_top` (no OSD, no scaler, no analogue output, a 1080p SPG reading a doubled 640x480 frame from `vbuf`), `ram1` read-only for the renderer, `ram2` write-only for frame-buffer writes, both at the core clock [S 14].

Option 3 frees the `ascal` area but loses the OSD, the scaler and MiSTer integration. It is a valid PoC route; for a released core option 1 or 2 is more likely [U].

### 4.3 How much of the FPGA the framework uses

Not known from a primary source. Data points:

- A secondary guide estimates 15-20% of the fabric for `sys/` [U 15].
- A MiSTer DVD core developer reports that DSP use (60%) was driven mostly by `ascal`, not by the core [U 16].
- The Hornet core fits everything with 95% of ALMs and 100% of M10K [S 9], so the framework is not the dominant cost there.

This must be measured: build the template (empty `emu`) with the same Quartus version and read the per-entity fit report (section 8.4) [M].

## 5. The SDRAM module

### 5.1 Parts and organization

- MiSTer SDRAM boards: 32 MB boards use one 256 Mbit x16 chip: Alliance AS4C16M16SA-6TCN or Winbond W9825G6KH-6 (166 MHz grade). 64 MB / 128 MB boards use 512 Mbit chips (AS4C32M16SB-6TIN / -7TIN) [S 10]. How two chips are selected on the dual-chip boards is not documented on that page [U]. The owner's target is the 32 MB board.
- AS4C16M16SA: 4 banks x 4M words x 16 bits. Row address A0-A12 (8192 rows), column address A0-A8 (512 columns) [S 8]. One row ("page") per bank is 512 x 2 bytes = 1 KB [D].
- CAS latency 2 or 3; burst length 1, 2, 4, 8 or full page; sequential or interleaved; burst stop; auto precharge [S 8].
- The MiSTer connector has the 13 address lines, 2 bank lines, 16 data lines, DQML/DQMH, and the usual controls [S 6].
- Byte masks: MiSTer SDRAM controllers drive `{SDRAM_DQMH, SDRAM_DQML} = SDRAM_A[12:11]` (Menu and Genesis cores) [S 12]. The DQM pins must therefore follow A12/A11. During a WRITE command A11/A12 are free (column address is A0-A8, A10 is auto precharge), so per-word write masks work. Read masking and any cycle that carries a row address on A11/A12 constrain DQM [D]. Why the controllers do this (board wiring vs. compatibility with boards where DQM is not connected) is [U]. Design the tile store so it never needs a read mask and only needs write masks on WRITE cycles.

### 5.2 Timing (AS4C16M16SA, datasheet Rev 3.0)

| Parameter | -6 | -7 | Source |
|---|---|---|---|
| clock (CL3) | 166 MHz (tCK 6 ns) | 143 MHz (7 ns) | [S 8] |
| tCK at CL2 | 10 ns (100 MHz max) | 10 ns | [S 8] |
| tRCD | 18 ns | 21 ns | [S 8] |
| tRP | 18 ns | 21 ns | [S 8] |
| tRC | 60 ns | 63 ns | [S 8] |
| tRAS | 42 ns min, 120 us max | 42 ns | [S 8] |
| tRRD | 12 ns | 14 ns | [S 8] |
| tWR | 12 ns | 14 ns | [S 8] |
| tRFC | 60 ns | 63 ns | [S 8] |
| refresh | 8192 per 64 ms, tREFI 7.8 us | same | [S 8] |

In clocks (-6 part, rounded up) [D]:

| Clock | CL | tRCD | tRP | tRC | tRAS | tRRD | tWR | tRFC | tREFI |
|---|---|---|---|---|---|---|---|---|---|
| 100 MHz | 2 | 2 | 2 | 6 | 5 | 2 | 2 | 6 | 780 |
| 133 MHz | 3 | 3 | 3 | 8 | 6 | 2 | 2 | 8 | 1040 |
| 167 MHz | 3 | 3 | 3 | 10 | 7 | 2 | 2 | 10 | 1300 |

The MiSTer Menu core uses exactly these at 100 MHz: CAS latency 2 below 100 MHz and 3 above, a refresh every 780 clocks [S 12]. The Genesis core comments "accessed at up to 128MHz" [S 12].

### 5.3 Clock in practice

- MiSTer cores run their SDRAM between 35 and 126 MHz; the fastest listed is the Archimedes core at 126 MHz; the SDRAM board test core sweeps 70-167 MHz [S 11].
- Forum statements: 130 MHz is treated as the baseline for an acceptable board (because of the Archimedes core), and better sellers test at 140 MHz [U 18]. Some boards lose about 10 MHz of margin [U 18].
- 167 MHz needs the -6 parts and a good board and is not something a released core can assume [U]. The study should model 100, 133 and 167 MHz as asked, and treat 133 MHz as the realistic upper bound until the measurement core says otherwise [U].
- The SDRAM clock is generated in the FPGA and leaves through a DDIO output or a phase-shifted PLL clock; cores tune the phase per design [S 13]. The board, cable length and phase decide the real limit [M].

### 5.4 Throughput by access pattern [D]

Peak (data bus busy every clock): 2 bytes x f = 200 / 266 / 333 MB/s at 100 / 133 / 167 MHz.

Refresh costs tRFC / tREFI = 6/780 = 0.77% of the clocks at any of the three clocks, plus a precharge-all and re-activation of open rows per refresh (a few clocks every 7.8 us). Under 1.5% in total [D].

Random reads, each to a row that is not open, one at a time (no bank overlap; the controller waits for the data before the next command):

| Access | 100 MHz (CL2) | 133 MHz (CL3) | 167 MHz (CL3) |
|---|---|---|---|
| 8 B (BL4): tRCD + CL + 4 | 8 clk, 100 MB/s | 10 clk, 106 MB/s | 10 clk, 133 MB/s |
| 32 B (16 beats): tRCD + CL + 16 | 20 clk, 160 MB/s | 22 clk, 194 MB/s | 22 clk, 242 MB/s |

With the four banks interleaved (activate the next bank while the current one streams), the data bus can approach the peak for bursts of 8 bytes or more, as long as consecutive accesses hit different banks; a same-bank miss costs up to tRC (6-10 clocks) [D]. Read-to-write turnaround costs about CL + 1 idle clocks each way [U: controller dependent].

These are idealised. A real controller adds clocks for command pipelining and arbitration, and the PoC controller will not reorder. The measurement core (section 8.1) gives the real figures [M].

### 5.5 What the EFB tile traffic costs [D]

GameCube EFB 640 x 528, tiles of 32 x 32 (`src/gc/gx/setup/setup.h`): 20 x 17 = 340 tiles. One tile is 1024 pixels; colour or Z stored as 32-bit words is 4 KB per tile, as packed 24-bit is 3 KB.

Per full-screen pass, 32-bit storage:

| Traffic | Bytes per frame | MB/s at 60 fps | % of 200 MB/s (100 MHz) | % of 266 MB/s (133 MHz) |
|---|---|---|---|---|
| store colour only | 1.39 MB | 84 | 42% | 31% |
| store colour + Z | 2.79 MB | 167 | 84% | 63% |
| load + store colour and Z | 5.57 MB | 334 | 167% (does not fit) | 126% (does not fit) |

So, at 60 fps:

- Colour-only store with load skipped on clear is affordable.
- Keeping Z in SDRAM across passes (the Z is needed after the frame, or the game draws in several passes over the same tiles) is already 63-84% of the bus before any texture traffic.
- A full load/store of both is impossible at 100 or 133 MHz.

Games that render to texture or draw several EFB passes per frame multiply this. This is the main reason the working hypothesis keeps textures in DDR3 and uses SDRAM for FB tiles only. The texture study measures the real mix per program.

## 6. HPS DDR3 and the f2sdram ports

### 6.1 Memory

- 1 GB DDR3 made of two 256M x 16 chips, 32-bit bus, on the HPS hard memory controller, "target speed is 400 MHz" [S 2]. That is 800 MT/s x 4 bytes = 3.2 GB/s theoretical [D], the figure also used in [S 7].
- The controller supports command and data reordering, deficit round-robin arbitration with aging, and high-priority bypass [S 1]. The priorities and weights of the f2sdram ports against the CPU (L2) and L3 ports are set by registers in the SDRAM controller [U: register names and defaults not checked; see the HPS TRM [S 4]].

### 6.2 The f2sdram interface

- Up to six command ports, four 64-bit read data ports and four 64-bit write data ports; total 256 bits each way; an Avalon-MM port of width W uses W/64 read and W/64 write data ports and one command port; a 256-bit AXI port uses two command ports [S 4].
- Port widths on Cyclone V: 32, 64, 128 or 256 bits. No ready-latency support (unlike Arria 10) [S 5].
- MiSTer configuration: 128 (`vbuf`) + 64 (`ram1`) + 64 (`ram2`), all Avalon-MM, burst count 8 bits [S 6]. polly2 raised its maximum burst to 128 beats (commit d29fc18) [S 14].
- polly2 learned on hardware that the f2sdram port does not tolerate a read being withdrawn while it is stalled, nor a 0-beat burst: hold every command until accepted, reset or not, and never issue a 0-beat burst (polly2 `main` commit log) [S 14].
- A forum post says single-word reads are inefficient and bursts of at least 8 are needed [U 17].

### 6.3 Throughput and latency

Measured on a DE1-SoC (Cyclone V SE, DDR3 at 800 MT/s, same as the DE10-Nano), Quartus 18.1, fabric at 100 MHz, MSGDMA, bursts of 16, 32 MiB transfers, bare metal [S 7]:

| Port width | HPS-to-FPGA (read) | FPGA-to-HPS (write) | Duplex |
|---|---|---|---|
| 64 bit | 799.6 MB/s (100% of 800) | 799.6 MB/s | 1580 MB/s |
| 128 bit | 1570 MB/s | 1577 MB/s | 2019 MB/s |
| 256 bit | 2779 MB/s | 2465 MB/s | 2037 MB/s |

- A 64-bit port at 100 MHz is fully usable for long streams; only streams above 512 KiB reached 90% of the theoretical rate in the duplex test [S 7]. Short, scattered texture reads will see far less [U].
- At 100 MHz, 800 MB/s on one 64-bit port is 4x the SDRAM peak at 100 MHz, before latency [D]. Bandwidth is not DDR3's problem; latency and contention are.
- Latency: no primary measurement was found. A secondary source gives 100-200 ns, non-deterministic [U 15]. MiSTer core authors report that DDR3 latency limits the N64 core and that PSX DDR3 access is unpredictable for small random accesses [U 19]. At 100 MHz, 100-200 ns is 10-20 fabric clocks, plus clock-domain crossing in the port [U].
- polly2's simulation DDR model used a fixed read latency of 8 clocks, or 8-23 clocks with an address-dependent spread (`+ddrvary`), and up to 16 outstanding bursts; its comment says the real port's maximum pending reads is in the generated Qsys component [S 14]. These were simulation choices, not measurements.
- A MiSTer DVD core developer measured that read traffic sharing `ram1` with another reader dropped frames where the same traffic on its own port did not, that reads hurt much more than writes, and that halving the traffic cut the cost 8.7x [U 16]. This suggests the cost of contention is very non-linear.

### 6.4 Sharing, coherency and the address map

- The DDR3 is shared by both A9 cores (through L2), the L3 interconnect (DMA, peripherals) and the f2sdram ports [S 1].
- **f2sdram is not cache coherent.** Coherent FPGA access goes through the FPGA-to-HPS bridge into the ACP only; Intel recommends ACP for small data and software-managed coherency for large data [S 5]. Consequences for nullGC:
  - Guest RAM (24 MB MEM1) must live at a physical address the f2sdram port can reach, in memory Linux does not use [U: exact reservation].
  - If the CPU thread maps guest RAM cacheable (it must, for speed), every texture, TLUT and display list the FPGA reads must be cleaned from L1/L2 before the FPGA reads it, and every EFB-to-texture copy the FPGA writes into guest RAM must be invalidated in the CPU caches before the CPU reads it. The natural points are the GX sync points already planned (COMMANDS.md barriers). The cost of cleaning megabytes of L2 per frame is [M]. nullGC's window mode (DE10.md 3.1) does it where the guest's own cache ops are (dcbst / dcbf / dcbi, batched at `sync` and before each doorbell), as a GameCube needs them for its own non-coherent GP.
  - polly2 cleared (flushed) its own texture caches at every render start, because it had no other coherency [S 14].
- MiSTer address map: the wiki recommends cores set the top four address bits to 3, i.e. use 0x30000000-0x3FFFFFFF, because writes elsewhere can crash Linux [S 20]. `ascal` uses 0x20000000 + 8 MB [S 6]. A forum post says Linux frame buffers sit at the 512 MB boundary [U 21]. The memory map in COMMANDS.md should place guest RAM and any FPGA-owned DDR3 region in 0x30000000-0x3FFFFFFF until the kernel's reservation is confirmed [U].
- The dynarec design asks for a 1 GB contiguous virtual window for guest addressing (`docs/dynarec/DESIGN.md`); that is virtual and does not conflict with a 24 MB physical region for MEM1, but both must be checked together on the MiSTer kernel [U].

## 7. What this means for clipper-rtl-lite

These are working assumptions for the C model and the study, not decisions.

- **Clock.** Model the tile engine at 100 MHz with one fragment per clock as the base case, 133 MHz as the stretch case [U]. Per-fragment budget: at 100 MHz and 60 fps, 1.67 M clocks per frame, or 4,900 clocks per tile if all 340 tiles are processed serially [D].
- **Block RAM budget.** Two tile buffers (ping-pong) of 24-bit colour + 24-bit Z: 2 x (3 + 3) = 12 M10K [D]. With 32-bit storage (alpha, or simpler addressing): 16 M10K. A 32 KB texture cache is 32 M10K of data; 64 KB is 64, plus the tag RAM [D]. (262,144 bits / 10,240 is 26, but byte-wide data cannot use the 10-bit-wide modes' extra bits: an M10K holds 8 Kbit of data in the x8/x16/x32 modes.) The framework share is unknown (section 4.3); polly2-lite filled the device without the framework. The texture study should report hit rates down to 8-16 KB caches [U].
- **DDR3 for textures.** One 64-bit port has the bandwidth (800 MB/s streaming) but not the latency. The texture queue (polly2 style: serve hits while misses are outstanding, look ahead and issue misses early) must cover tens of clocks of latency with several bursts in flight [U until measured].
- **SDRAM for FB tiles.** 200-266 MB/s peak, less in practice; section 5.5 shows that load-skip on clear and colour-only store are needed to stay well under the bus limit at 60 fps.
- **Coherency.** The ARM cleans caches for texture ranges at GX sync points; the FPGA invalidates its texture cache at the same points (COMMANDS.md).
- **Display.** XFB is YUV 4:2:2 and `ascal` has no YUV input format. Either the FPGA converts on EFB-to-XFB copy (writing an RGB shadow for scan-out as well as the guest XFB), or the VI path has its own reader as polly2 did [U: to decide in COMMANDS.md].

## 8. Hardware measurement plan

Goal: replace every [U] that feeds the texture study's memory models with a measured distribution. One small measurement core ("membench") plus an ARM program. Results go into `docs/fpga/BOARD.md` (this file) as a new section and as parameter files for the simulator.

### 8.1 SDRAM (32 MB board)

The core contains a parameterised SDRAM controller (CL, tRCD, tRP, tRC, tRAS, tWR, tRFC, tREFI in clocks; bank-interleaved or not; burst length) and a traffic generator with an LFSR data checker. The ARM sets the pattern and reads counters over the lightweight bridge.

Measure, at 100, 120, 133, 150 and 167 MHz (one PLL output per clock, selected at run time like polly2's glitch-free clock mux), and for each SDRAM clock phase in a small sweep:

1. **Reliability:** maximum clock and phase window with zero errors over 10 minutes of mixed traffic, per board. Test at least the owner's boards and one cheap 32 MB board.
2. **Sequential throughput:** read only, write only, alternating read/write blocks, for burst lengths 1, 2, 4, 8 and full page.
3. **Random throughput:** 8, 16, 32 and 64-byte reads and writes at random addresses; same with bank-interleaved address streams (bank chosen round-robin, row random); same with all accesses in one bank (worst case).
4. **Tile patterns:** store and load of a 32x32 tile of 32-bit and packed 24-bit words for the tile layout COMMANDS.md proposes (tile contiguous in one row vs. split over banks); colour-only store; colour + Z store; load + store; measured in clocks per tile.
5. **Refresh:** the clocks lost to refresh with and without "refresh only when idle" scheduling.
6. **Byte masks:** write-mask behaviour with DQM driven from A11/A12 (section 5.1), to confirm the board wiring.

Output: MB/s and clocks per access for each case, and the error-free clock/phase window.

### 8.2 DDR3 latency and throughput (f2sdram)

The core issues reads on `ram1` (and on `ram2` when the framework allows it) and timestamps them with a free-running counter in the port clock.

1. **Latency histogram:** for each read burst, clocks from command accepted (waitrequest low) to first data beat, and to last beat. Bins of 1 clock up to 1023, plus overflow, kept in M10K; also min, max, mean, and the 50/90/99/99.9 percentiles computed on the ARM.
2. **Shapes:** burst lengths 1, 2, 4, 8, 16, 32 beats; 1, 2, 4, 8 and 16 bursts outstanding; sequential, random within 64 KB, random within 24 MB, and replay of a texture address trace from the texture study (uploaded into DDR3, read by the core).
3. **Port clock:** 100 MHz and the planned engine clock (if different), to see the crossing cost.
4. **Load scenarios**, each run for at least 30 s:
   - idle: Linux idle, `ascal` off (standalone top) and on;
   - `ascal` on, HDMI 1080p60, output from a 640x480 frame buffer in DDR3;
   - ARM stress: both A9 cores running a memory streaming loop (memcpy of 64 MB buffers) and a random-access loop (pointer chasing over 64 MB);
   - nullGC running a homebrew program with the software renderer (the real CPU + GX thread load);
   - a second f2sdram port streaming writes at 100, 200 and 400 MB/s (models EFB-to-XFB copies and FB write-out);
   - all of the above together.
5. **Throughput under load:** the same scenarios with the core streaming 4 KB bursts, to measure the bandwidth left to the core.
6. **Controller priorities:** repeat the worst scenario with the f2sdram port priority / weight registers changed, if Linux lets them be changed [U].

Output: a latency distribution per scenario, written as a table that the simulator's DDR3 model loads directly (cumulative histogram), plus the sustained MB/s per scenario.

### 8.3 ARM-side costs

1. Cache clean by virtual address range (`DCCMVAC` loop or the kernel's cacheflush path) for 4 KB, 64 KB, 1 MB, 8 MB; and full L1+L2 clean. Clocks per MB.
2. Invalidate cost for an EFB copy destination of 600 KB.
3. Lightweight-bridge register read and write latency (polling cost), and FPGA-to-HPS interrupt latency to a user-space thread (polly2 driver scheme).
4. Throughput of ARM writes into the FPGA's command FIFO window (if the command stream is pushed by MMIO) vs. the FPGA reading a command ring from DDR3.

### 8.4 Fit and timing baseline

1. Build Template_MiSTer with an empty `emu` and read the Quartus fit report per entity: ALMs, M10K, DSP for `sys/` as a whole, `ascal`, OSD, audio, analogue video. Same with `MISTER_DISABLE_ADAPTIVE`, `MISTER_SMALL_VBUF`, `MISTER_DISABLE_ALSA`, and with the analogue video path removed, to see what can be won.
2. Build the membench core in both shapes (framework and polly2-style standalone top) and record fmax of the SDRAM controller and of the f2sdram clients.

### 8.5 Acceptance

The plan is done when every [U] in sections 5, 6 and 7 that the texture study uses as a parameter has a measured value or distribution, with the board, SDRAM module, Quartus version, MiSTer Linux version and bitstream hash recorded next to it.


## 9. The board project and the first bitstream (`fpga/board/de10nano`)

Status 2026-12-20: the bitstream fits and closes timing on all four corners at 75 MHz; `clipper-load` loaded it and
`clipper-dumpload` ran a recorded vector on a DE10-Nano: 1463 checks, 0 mismatches, 2 frames at about 4.5 M core
clocks a frame (owner, 2026-12-20). Everything here is the standalone top (no MiSTer framework, like polly2), on a
DE10-Nano with the MiSTer SD card's Linux. Since 2026-12-21 the bitstream closes at 100 MHz (9.4), the overclock
140 MHz (not signed off). Since 2026-12-23 the project has the audio DSP in it too (9.8, DSP.md 9). Both run on a board in
the r3 test builds: games play at 100 MHz, w/ sound from the audio DSP. Since 2026-12-30 it closes at 110 MHz (9.4), the
overclock 141.4 MHz (not signed off); that one has not run on a board yet.

### 9.1 Files

| Path | What |
|---|---|
| `fpga/board/de10nano/clipper.qpf`, `clipper.qsf` | the project: device, settings, pins (polly2's `quartus/polly2` pins and IO standards; the unused ones parked) |
| `fpga/board/de10nano/clipper.sdc` | the clocks and the crossings (9.4) |
| `fpga/board/de10nano/build.sh` | the compile of the RTL as it is, `--check` (only: does Quartus take it), the compressed rbf, the timing summary of every corner |
| `fpga/board/de10nano/clipper-load.c` | the ARM program that loads the rbf (9.3) |
| `fpga/rtl/board/crl_de10.sv` | the top: pins, HPS atoms, PLLs (`altera_pll`, parameters after polly2's `plls/`), resets, crl_board |
| `fpga/rtl/board/crl_de10_term.sv` | between crl_board's F2SDRAM master and the port: a reset never cuts a burst (written for this board: it replaces polly2's use of a third-party terminator, which nullGC does not carry) |
| `fpga/rtl/board/crl_de10_dsp.sv` | the audio DSP (DSP.md) and its terminator, on `clk_dsp` |
| `fpga/rtl/board/crl_de10_adv.sv` | the ADV7513's setup over I2C, by the FPGA (9.6), for every output mode (9.9) |
| `fpga/rtl/board/crl_de10_csw.sv` | a clock switch's sequencer on a 50 MHz clock: the core clock's (9.4) and, a second one, `clk_hdmi`'s (9.9) |
| `fpga/rtl/board/stub/crl_de10_stub.sv` | the atoms and `altera_pll` as ports only: `de10_lint` (Verilator), never Quartus |
| `fpga/sim/board/csw_tb.cpp` | ctests `de10_csw`, `de10_csw_s2`: the sequencer against a model of the clock control block (clkselect + clkena) and the terminator's quiet bit (9.4); `de10_vcsw`, `de10_vcsw_s2`: the same with `clk_hdmi`'s two clocks and waits (9.9) |
| `fpga/sim/board/term_tb.cpp`, `adv_tb.cpp` | ctests `de10_term`, `de10_term_nostall` (random resets mid wait / mid burst against a port model that checks the protocol; four planted bugs each fail it), `de10_adv` (the I2C decoded: the table, the bus timing, a pass every 2^26 clocks, 60 switches between the three modes at random places) |

### 9.2 Build

Needs Quartus Prime Lite 25.1std (or any Quartus with the Cyclone V; Lite is enough). It
reads the RTL's SystemVerilog as it is (RTL.md 3.3 has what it wants).

    fpga/board/de10nano/build.sh [--clk "100.0 MHz"] [--oc "140.0 MHz"] [--seed n] [--check] [-o dir]

The default dir is `/tmp/ngc-board-$USER`; the results are `result.txt` (area, slack, fmax), `timing.txt` (each
corner: worst setup / hold slack and TNS per clock, fmax), `paths_*.txt`, `ucp.txt` (unconstrained paths) and
`output_files/clipper.sof` / `clipper.rbf`. About 20-25 minutes on 4 threads (the fitter is most of it), 40 to 65 with the DSP, two or
three at once on a loaded machine.
`--clk` sets crl_de10's `CLK_FREQ` (the base); `--oc` the overclock `CLK_OC` (default the base * 1.4, rounded to
what one VCO makes w/ the base: build.sh searches 50 MHz * m / n in 600-1300 MHz w/ the base an exact divide and
prints the pair, e.g. 75 -> 105 MHz from 1050 MHz / 14 and / 10, 100 -> 140 MHz from 700 MHz / 7 and / 5, 110 -> 141.4 MHz from
990 MHz / 9 and / 7), and
their kHz into `CLK_KHZ0` / `CLK_KHZ1`. `derive_pll_clocks` takes the rest from the PLL, so the SDC does not change
with them. The rbf is compressed (`quartus_cpf -c -o bitstream_compression=on`): the DE10-Nano's MSEL switches
ship at 01010 (FPP x32, AES or compression allowed), which takes it; `clipper-load` reads MSEL and sets the clock
ratio to match (an uncompressed rbf loads too).

### 9.3 Loading the rbf

On the SD card's Linux (MiSTer's), as root, over ssh:

    killall MiSTer                         # the MiSTer main program: it owns the FPGA and its gp register otherwise
    ./clipper-load clipper.rbf

`clipper-load` (build: `make -C fpga/board/de10nano`; static, so the MiSTer image's glibc version does not matter; the Makefiles use the MiSTer toolchain, Arm's gcc-arm-10.2-2020.11 arm-none-linux-gnueabihf from ~/toolchains or /opt (where polly2-rtl expects it), when it is there, else the distro's arm-linux-gnueabihf-) does
what MiSTer's main program does around a core load, through the FPGA manager's registers on `/dev/mem` (the
addresses and fields are the HPS technical reference manual's):

1. the old core held in reset (FPGA manager `gpo` 0xFF706010 bits 31:30 = 01), 10 ms;
2. the bridges into reset (rstmgr `brgmodrst` 0xFFD0501C = 7), hidden (l3 `remap` 0xFF800000 = 1), the
   FPGA-to-SDRAM port resets held (sdr `fpgaportrst` 0xFFC25080 = 0);
3. the configuration: HPS drives it (`ctrl.en`), width and clock ratio from MSEL, nCONFIG pulled (reset phase),
   released (configuration phase), the rbf written word by word to the data port 0xFFB90000, CONF_DONE awaited,
   4 DCLKs, user mode awaited, `ctrl.en` released;
4. the bridges out of reset (`brgmodrst` = 0) and visible (`remap` = 0x19: the lightweight and HPS-to-FPGA
   bridges), the FPGA-to-SDRAM ports out of reset (`fpgaportrst` = 0x3FFF);
5. crl_de10's reset released (`gpo` 31:30 = 00, then 10).

`clipper-load --reset` does 1 and 5 only (crl_core and the board's logic reset, the bitstream kept). To go back to
MiSTer: reboot (u-boot loads MiSTer's menu core again). Other ways, not used: the kernel's FPGA manager
(`/sys/class/fpga_manager`, if the MiSTer kernel has it [U]), or u-boot loading the rbf at boot instead of MiSTer's
menu core (u-boot then also applies the FPGA-to-SDRAM port configuration, 9.6).

### 9.4 Clocks, area, timing

| Clock | Source | Frequency | Domain |
|---|---|---|---|
| `clk` | `u_pll` off FPGA_CLK2_50 | **110 MHz** (`CLK_FREQ`), 141.4 MHz the overclock (9.4) | crl_core, crl_board's logic, the LW bridge atom, the F2SDRAM port |
| `clk_hdmi` | `u_pll_hdmi` off FPGA_CLK1_50 (fractional), two outputs through a clock control block (9.9) | 148.5 MHz, 27 MHz in all modes but 1080p | the VI raster (1080p60, 480p59.94, 576p50, 15 kHz: 9.10), the HDMI pins |
| `clk_aud` | `u_pll_aud` off FPGA_CLK1_50, as `u_pll_hdmi` (fractional; 9.9) | 24.576 MHz | I2S, the ADV7513's MCLK |
| `clk_dsp` | `u_pll_dsp` off FPGA_CLK3_50 (360 MHz / 4, `DSP_KHZ` 90000) | 90 MHz, the overclock doesn't change it | the audio DSP, F2SDRAM port 1 |
| FPGA_CLK1_50 | the pin | 50 MHz | the ADV7513's I2C (`crl_de10_adv`), `clk_hdmi`'s switch |
| FPGA_CLK2_50 | the pin | 50 MHz | the loader's reset handshake (gp 31:30) |

The core clock is the highest round PLL frequency that closed with positive setup and hold slack on all four
corners (slow and fast models at 0 and 100 C, 1.1 V; the junction range is 0-100 C as polly2's and MiSTer's).
**110 MHz** (2026-12-30, `--clk "110.0 MHz"`, the whole project with the audio DSP and the video modes of 9.10; seed 1):

| Corner | `clk` setup / hold (ns) | `clk_hdmi` setup / hold | `clk_dsp` setup / hold | `clk_aud` setup / hold |
|---|---|---|---|---|
| slow, 100 C | 0.113 / 0.181 | 0.400 / 0.387 | 0.497 / 0.365 | 3.444 / 0.417 |
| slow, 0 C | 0.187 / 0.129 | 0.605 / 0.379 | 0.683 / 0.196 | 3.648 / 0.432 |
| fast, 100 C | 2.856 / 0.116 | 2.853 / 0.183 | 4.583 / 0.180 | 6.525 / 0.180 |
| fast, 0 C | 3.209 / 0.079 | 3.167 / 0.163 | 5.114 / 0.119 | 6.827 / 0.171 |
- 37,257 ALMs (89%), 48,691 registers, 464 M10K (84%), 82 DSP blocks (73%), 4 PLLs, 0 critical warnings, 0 latches, no
  unconstrained path; the minimum pulse width's worst slack 0.505 ns. fmax of `clk` 111.4 MHz at its slowest corner (slow, 100 C).
  The worst paths: the tev's indirect texel through the bump alpha into `s3_ras` (0.113), then the read beats' wire into
  tex_l1's fills (0.264).
- **One seed of four closes.** Seed 2 misses hold by 0.056 ns (112.0 MHz), seed 3 setup by 0.224 (107.4 MHz), seed 4 setup by 0.138
  and hold by 0.067. Run several after a change.
- What it took over 100 MHz: the products of the pe in DSP blocks (RTL.md 1; 1,200 ALMs less, about 2 MHz more over four seeds) and
  registers next to what is far away (RTL.md 9.5).
- The overclock in the base's place: setup -1.907 ns (slow, 100 C), hold 0.079 ns: 141.4 MHz is about 27% over what the model
  signs off.

**100 MHz** (2026-12-21, w/ RTL.md 9.5's work, the switch and the band; 100 / 140 MHz, seed 1; the overclock's line
in the base's place, below, from all four corners):

| Corner | `clk` setup / hold (ns) | `clk_hdmi` setup / hold | `clk_aud` setup / hold |
|---|---|---|---|
| slow, 100 C | 0.221 / 0.192 | 0.657 / 0.310 | 5.357 / 0.414 |
| slow, 0 C | **0.117** / **0.093** | 0.885 / 0.290 | 5.556 / 0.424 |
| fast, 100 C | 3.410 / 0.140 | 3.198 / 0.165 | 7.538 / 0.181 |
| fast, 0 C | 3.649 / 0.101 | 3.440 / 0.146 | 7.782 / 0.170 |

- **100 MHz** (seed 1): 33,053 ALMs (79%), 44,092 registers, 372 M10K (67%), 20 DSP blocks (18%), 145 pins, 3 PLLs,
  0 critical warnings, 0 latches; fmax of `clk` 101.2 MHz at its slowest corner (slow, 0 C), `clk_hdmi` 173.8 MHz;
  the minimum pulse width's worst slack 0.714 ns (both core clocks). The worst `clk` paths: tex_filt's `s0_tm` into
  the TLUT's read address, tex_l1's queue read pointer, the cp's `ctrl` register (`crl_cp_reg`). rbf 4,145,704
  bytes; the compile 94 minutes (the machine loaded). The first 100 MHz fit failed by 0.260 ns on the
  TLUT copies' write registers (fed from the F2SDRAM read data through the cp's write select): the copies' registers
  kept apart (`dont_merge`), the cp's TLUT address / data no longer waiting for the memory's ready (only the write
  enable does) and a shared register stage ahead of the copies' (RTL.md 9.5) closed it. The overclock in the base's
  place: setup -2.637 ns (slow 100 C) / -2.741 ns (slow 0 C), hold 0.093 ns (all four corners): 140 MHz is about
  37% over what the model signs off.

At 75 MHz, before RTL.md 9.5 (2026-12-20):

| Corner | `clk` setup / hold (ns) | `clk_hdmi` setup / hold | `clk_aud` setup / hold |
|---|---|---|---|
| slow, 100 C | 0.607 / 0.162 | 0.683 / 0.277 | 5.600 / 0.418 |
| slow, 0 C | **0.581** / **0.062** | 0.851 / 0.256 | 5.738 / 0.432 |
| fast, 100 C | 3.274 / 0.132 | 2.989 / 0.155 | 7.639 / 0.199 |
| fast, 0 C | 3.524 / 0.113 | 3.305 / 0.138 | 7.842 / 0.186 |

- **75 MHz** (seed 1): 38,746 ALMs (92%), 51,195 registers, 434 M10K (78%), 30 DSP blocks (27%), 145 pins, 3 PLLs;
  fmax of `clk` 78.4 MHz at its slowest corner (slow, 0 C), `clk_hdmi` 185.6 MHz. The worst `clk` paths are all
  in the cp: the state slot loader's asked group (`crl_cp_st` `rg`) through the group pointer select into the
  memory request's address (`crl_cp_mm` `ca`); the worst `clk_hdmi` setup is a crossing under its 6 ns bound (the
  VI config into the raster's synchronizer), not a path of the raster. rbf 4,348,312 bytes compressed; the compile
  25 minutes.
- **70 MHz** (before the latch fix below): closed too (`clk` setup 1.091 ns, hold 0.047 ns at their worst corners; fmax 75.8
  MHz), 38,707 ALMs.
- **80 MHz**: fails, setup -0.744 ns (the same cp paths; fmax 75.5 MHz).

Against the core alone at a 10 ns target (RTL.md 9.4: 70.4 MHz w/ board + core on one clock), the real target
lets the fitter reach 78 MHz; nothing in the RTL changed for speed.

Crossings (`clipper.sdc`): every one between `clk` and `clk_hdmi` / `clk_aud` is synchronized (crl_board: the
dual clock line buffers and audio FIFO, toggles with stable payloads, Gray pointers, the VI config through a
synchronizer with a stability filter: RTL.md 6.14), so each pair gets a `set_max_delay` (6 ns to and from
`clk_hdmi`, 10 ns to and from `clk_aud`: about a destination clock, enough for a Gray code or a payload) and a
`set_min_delay` of -10 ns (hold across unrelated clocks means nothing), not a blanket clock group. `clk` and `clk_dsp` have 10 ns
each way (DSP.md 9), and their F2SDRAM ports share nothing in the fabric. False paths only
into the reset synchronizers' first flops (`crl_board_rsync` `s[0]`, and `gd1` for the HPS gp register), to the
HDMI pins (their last register in the IO cell, the pixel clock from a DDIO cell: the ADV7513 samples half a
`clk_hdmi` period after the data leave, fixed by the IO cells, as polly2), and to and from the slow or parked
pins. `report_ucp`: no unconstrained paths, clocks or ports.

Warnings left in the compile, each explained: the PLLs' `rst` tied low (as polly2: they lock once at
configuration), the three PLLs "with no clock to compensate" (direct mode: none needed), the parked pins (outputs
stuck at a level, inputs that drive nothing, no output enable), the RAM inference notes (pass-through logic, dual
clock read-during-write undefined: the board's two dual clock buffers never read a word while it is written), and
the RTL's function "don't care" notes. No critical warning, no latch (the one Quartus found, in the cp's slot LRU
update `touch`, is fixed at the source: its variable is set before the loop; the cp and core ctests pass as before).

#### The core clock switch (CLK)

The core clock is two outputs of `u_pll` (one VCO): output 0 the base (`CLK_FREQ`, timing closed), output 1 the
overclock (`CLK_OC`, about 1.4x, never timing closed). Both go into the hard clock control block of one global clock:
`cyclonev_clkselect` (inclk 2 / 3: a clock select block takes PLL outputs there only, 0 / 1 are clock pins) then
`cyclonev_clkena` (`ena_register_mode` "falling edge"), instantiated as atoms in `crl_de10` (as polly2 r7's
`plls/switch` altclkctrl IP does). The clkselect alone is not glitch free between two
running clocks (polly2 r7 kept its soft mux for that); the clkena's enable register, clocked on the falling edge of
the mux's output, is what makes the switch clean: the gate shuts while the clock is low, the select moves behind it,
and the gate opens on a falling edge of the new clock. `crl_de10_csw` sequences it on FPGA_CLK2_50 (fixed), after
polly2 r6b's `clk_switch_cnt`:

1. CLK's select (crl_board_lw, on `clk`) differs from the one running: crl_core's reset asked (`rst_core`:
   crl_core, the VI fetch and the F2SDRAM terminator; the board's registers, the audio FIFO and the bridge keep
   theirs), held 16 clocks of 50 MHz;
2. the terminator quiet (no command kept up, no write or read beat due; `crl_de10_term.quiet`, synchronized):
   nothing in flight on the F2SDRAM port when its clock stops;
3. the clkena off, 8 clocks; the clkselect flipped, 16 clocks for its output to settle behind the gate;
4. the clkena on, 16 clocks of the new clock w/ the reset held; the reset released (`crl_board_rsync` holds it 16
   more core clocks).

About 1.3 us at 50 MHz plus the drain. CLK reads switching (bit 1) until the sequencer is idle, the running clock is
the one asked and crl_core is out of reset. While the clock is gated a bridge access waits (the bridge is on `clk`).
`clipper_set_clock` (clipper_drv) writes CLK, polls, moves the io's MHz to CLK_KHZ0 / 1 and writes the start
registers again (the ring empty); `clipper-dumpload --clock base|oc` and nullGC's `--clipper-clock base|oc` (at the
backend's open, before the start) use it. A register read of crl_core's under way as its reset comes is never
answered (the bridge, and the ARM's load, wait forever): nothing else may read its registers from CLK's write to the
end of the switch. Both callers do it before any other thread uses the registers. The power up state, and every board reset (the loader's handshake,
`clipper-load --reset`, a relaunch), is the base: CLK resets to 0. LED 5 is on while the overclock runs.

The F2SDRAM port and the lightweight bridge run on the switched clock, as polly2's (its r7 ran them at 130 MHz on
this board). The SDC signs off the base only: `clk` is the PLL's output 0, and every path from or to output 1 is
false (both outputs reach every `clk` register through the clkselect; TimeQuest would time each and the two against
each other), so the overclock never drives the fit. build.sh's summary adds, for information only, the overclock's
setup and hold slack signed off in the base's place (`clipper_oc.sdc`: the SDC w/ the two swapped; the slow corners,
`paths_oc_*.txt`). The minimum pulse width checks (the hard blocks' highest clocks: the F2SDRAM port, the bridge,
the M10Ks) take both clocks whatever the false paths, and pass.

The first fit w/ the switch and the band (75 / 105 MHz, seed 1): 39,334 ALMs (94%), 52,154 registers, 418 M10K
(76%), 30 DSP, 3 PLLs; the base closes on every corner (setup 0.091 ns at slow 0 C, hold 0.058 ns at fast 0 C; fmax
75.5 MHz); the minimum pulse width's worst slack 0.952 ns, none violated. The overclock in the base's place: setup
-3.566 ns (slow 100 C) / -3.719 ns (slow 0 C), the same cp path as the base's worst (`crl_cp_st` `rg` into
`crl_cp_mm` `ca`): a 105 MHz part runs about 38% over what the model signs off at 75 MHz. Hold closes (0.116 ns, the slow corners only).
Whether the silicon runs it is for the board test.

### 9.5 What the ARM sees

- **Registers:** the lightweight HPS-to-FPGA bridge at **0xFF200000**: offsets 0x000-0x0FC crl_core's registers
  (COMMANDS.md 2), 0x100-0x1FC the board's (VI_CTRL, VI_XFB, VI_SIZE, VI_STRIDE, AUDIO_DATA, VI_STATUS, CLK,
  BOARD_REV = 3, CLK_KHZ0, CLK_KHZ1, VI_BAND, CAPS, HDMI_MODE, AUD_CNT, AUD_VS: RTL.md 6.14, COMMANDS.md 2; the audio DSP's: DSP.md 9); the rest of the bridge's 2 MB reads 0 and ignores writes. 32-bit accesses (bursts are taken: RTL.md
  6.14). Map it with `/dev/mem`, `O_SYNC` (strongly ordered), and for posted writes `/dev/mem_dev` (DE10.md 3.1.1).
- **Memory:** crl_core masters the FPGA-to-SDRAM port 0 (128 bits, 16-byte word address: all of the HPS DDR3 is
  reachable) and addresses DDR3 physically, only through pointers the ARM gave it (COMMANDS.md 3). The layout
  `clipper-dumpload` uses (its `clipper_regs.h`) is inside **0x30000000-0x36000000**: the ring at 0x30000000, the
  fence word at 0x30040000, the TMEM image at 0x30100000, the arenas, the EFB tiles at 0x32C00000 (z at +2 MB),
  guest RAM below GUEST_TOP 0x35800000 (GUEST_FWD 0) or from 0x34000000 (GUEST_FWD 1). The whole 0x30000000-
  0x3FFFFFFF range is MiSTer's range for cores (6.4). The audio DSP masters port 1 (64 bits): guest RAM the same way, and
  its ARAM at 0x33000000-0x33FFFFFF.
- **Interrupts:** FPGA-to-HPS interrupt 0 = the VI's vsync (GIC 72, SPI 40), interrupt 1 = crl_core's `irq` (GIC
  73, SPI 41; a level until IRQ_STATUS is cleared, COMMANDS.md 11.2, not polly2's pulse: a kernel driver must
  claim it level high), interrupt 2 = the audio DSP's (GIC 74, a level too; nullGC polls). The first test polls (FENCE_DONE / STATUS), no driver needed.
- **Reset handshake:** FPGA manager `gpo` (0xFF706010) bits 31:30: 01 holds crl_core and the board in reset (the
  F2SDRAM terminator ends a burst first), 00 then 10 releases (MiSTer's convention, polly2's). Writing 0 to the
  whole register is harmless (no reset while 31:30 stay 00).
- **LEDs** (LED[7:0]): 0 a heartbeat on `clk` (a 0.67 s period at 100 MHz: the core clock runs), 1 PLLs not locked, 2 reset,
  3 the ADV7513 setup writing, 4 crl_core's irq, 5 the overclock running,
  6 the audio DSP running, 7 the HDMI out not in 1080p.
- **Alternating fields:** VI_XFB bits 0-1 (CAPS bit 1): a field's lines on their own places of the frame, black between
  them; the bits go with the address, so the lit lines are always those of the field shown. nullGC's `--scanlines fields`.
- **Stats band:** VI_BAND (phys, 32-byte aligned) and VI_CTRL bit 2: a 640 x 30 YUYV image shown over the output's
  top 60 lines, 2x each way (x 320-1599), above a 480-line picture (which starts at line 60) and over a taller one;
  fetched like the XFB's lines, through the same line buffers (polly2's FB_TOP band; the band's buffers flipped so its
  last line never shares one w/ the first XFB line under it, whatever the picture's height). In 480p and 576p the top 30 lines, 1:1 (9.9). nullGC's `--stats-band` draws
  it at 0x30080000 (`cb_stats.cpp`, its own 5x7 font) once a second: speed, VI fields / s, copies / s, core busy,
  the ARM's longest wait, the most core busy time in a field, the clock, the cpu core.

### 9.6 What Linux must provide

- **The memory:** Linux must not use 0x30000000-0x3FFFFFFF. MiSTer's kernel leaves it to the cores (MiSTer's own
  scaler and cores use it; 6.4) [U: confirm with `/proc/iomem` on the board]. Another image needs `mem=` or a
  reserved-memory node for it.
- **The bridges and the FPGA-to-SDRAM ports out of reset:** `clipper-load` does it (9.3, step 4).
- **The FPGA-to-SDRAM port configuration** (port 0 128 bits, ports 1-2 64 bits, which command / read / write
  FIFOs each uses): the fpga2sdram atom in crl_de10 carries MiSTer's `sysmem` configuration unchanged (polly2's
  too). The SDRAM controller takes such a configuration only with `staticcfg.applycfg` while the DDR3 is idle,
  which u-boot does at boot after it loads MiSTer's menu core, and which cannot be done safely under a running
  Linux. Because the configuration is the same, the port works without it. **Do not change the atom's `cfg_*`
  values** without a boot-time apply (u-boot loading this rbf instead of the menu core).
- **The ADV7513:** set up by the FPGA (`crl_de10_adv`): power up, its fixed registers, HPD forced high, 24-bit RGB
  4:4:4 in with separate syncs, RGB out, HDMI mode, 16:9 (4:3 in the other modes, 9.9), I2S 16-bit 48 kHz (N 6144), written once a mode is set (powered down before: 9.10) and again
  every 1.3 s (a monitor plugged in later is set up within that). polly2 did this from the ARM over the HPS I2C
  (minicast); the FPGA owning the bus needs no Linux side tool. The values are from the ADV7513 programming guide,
  not yet checked on the board [U].
- **Caches:** the ring, arenas and the readback through uncached `/dev/mem` mappings (COMMANDS.md 12.2). nullGC's
  window mode (DE10.md 3.1) maps guest RAM's 24 MB cached (`/dev/mem_wb`) and write combining (`/dev/mem_wc`) through
  its `mem_wc.ko` and cleans / invalidates L1 and the PL310 by range where the guest's dcbst / dcbf / dcbi say;
  the mirror mode keeps the uploads and read backs.
- **Running a test:** `clipper-dumpload` (`fpga/clipper-dumpload`), with `--mhz` the core clock (by default the board's `CLK_KHZ`, the running clock; 75 for a `BOARD_REV` 1 bitstream): its timeouts and clock counts come from the wall clock.

### 9.7 Open

1. On hardware so far: the load sequence, the bridges, the F2SDRAM port, the reset handshake and a vector's
   commands (section 9 status). The ADV7513 table (video and audio) and the VI on a screen are not reported yet.
2. The HDMI output timing is fixed by the IO cells, not checked by TimeQuest (as polly2).
3. `/proc/iomem` on the MiSTer kernel for the 0x30000000 range [U].
4. A kernel driver for crl_core's level IRQ (polly2's was edge-triggered for its pulse).
5. Timing toward 100 MHz: done (9.4, RTL.md 9.5); it runs on a board at 100 MHz.

### 9.8 With the audio DSP

The renderer (TEV with 2 lanes, triangle setup) at 100 MHz and the DSP at 90 MHz, mapped for area
(`fpga/synth/results/de10_fullfat.txt`). Worst of the four corners, setup / hold in ns. The fits are from before the crossing's
registers on the DSP's side (`crl_dsp_cdc`: `ar`, `dr`; DSP.md 9): a new one has to be run.

| Seed | ALMs | M10K | `clk` 100 MHz | `clk_dsp` 90 MHz | `clk_hdmi` 148.5 MHz | |
|---|---|---|---|---|---|---|
| 1 | 38,385 (92%) | 464 | 0.134 / 0.109 | 0.222 / 0.130 | 0.079 / 0.038 | closes |
| 2 | 38,341 (91%) | 464 | 0.133 / 0.025 | -0.257 / 0.134 | 0.503 / 0.065 | **misses setup by 0.257** |
| 3 | 38,364 (92%) | 464 | 0.088 / 0.007 | 0.308 / 0.167 | 0.749 / 0.088 | closes |

- 38 DSP blocks, 4 of the 6 PLLs, no unconstrained path, clock or port, no minimum pulse width violated, no critical warning in
  the two that close. Each clock's worst paths of both kinds are in the build's `paths_*.txt`.
- **The DSP adds about 3,600 ALMs** to the renderer's bitstream (which was mapped for speed): 3,330 its own (counters 214), 101
  its terminator. Alone it takes 2,440 (DSP.md 8). The logic that comes out of synthesis is about the same size; the fitter makes
  the difference. Of the 81 M10K more, 53 are the DSP's; mapping for area moves small memories of the renderer into the rest.
- **Mapped for speed**, as before, it is 39,134 ALMs, and seed 1 misses the DSP's clock by 0.733 ns; balanced it is 39,330 and
  closes on seed 1. Quartus has the choice for the whole chip only: on an instance or a module the assignment is taken and
  does nothing.
- **Seed 2** fails in one path, accumulator through the shifter into the accumulator in one clock, one of the DSP's longest when alone too.
  With 92% of the ALMs used a new seed is needed after most changes.
- The overclock in the base's place misses by 2.7 ns (for information, as in 9.4).

**What to run** (the ROM images are the tester's own files):

1. `clipper-load` the rbf. LED 0 blinks, LED 1 and 2 are off.
2. `clipper-dumpload` with a vector, as in 9: the renderer has to be right with the DSP in the chip but not running.
3. nullGC with `--gx-backend clipper --clipper-io hw --clipper-mem window --dsp fpga --dsp-rom <file> --dsp-coef <file>
   --dsp-stats`, `mem_wc.ko` loaded. It prints `dsp: fpga :` and the clock, or why it stays with HLE. LED 6 is on while the
   DSP runs.
4. A scene with music and a lot to draw, and the counters every 4 s and at exit. The sound goes to
   HDMI (AUDIO_DATA, `cb_audio.cpp`; below full speed it breaks up); `--wav <file>` writes what the AI plays.

**What to read back**: the average and largest latency and the histogram, with a still picture and with a heavy scene; the
commands' waits; the stretches past the deadline, which are what one would hear. Then the same with `--clipper-clock oc`, which
changes the load on the memory but not the DSP's clock. An average above 100 clocks (1.1 us) is trouble for Burnout 2.

### 9.9 The HDMI mode: 1080p, 480p or 576p (HDMI_MODE; 15 kHz: 9.10)

**Status:** simulated, and synthesized by Quartus; no fit yet, not on a board yet.

HDMI_MODE (0x134, there when CAPS bits 2 and 3 are set) picks what goes out over HDMI: bits 0 and 2 asked (0 1080p, 1 480p, 5 576p; bit 2 alone
is 1080p), reads bit 1 switching, bits 4 and 6 the one running, bits 8-10 and 12-14 the totals (below). 1080p after every board reset; with CAPS bit 5 no signal at all then, until a program sets a mode or turns the VI on (9.10). nullGC's
`--hdmi-mode 1080p|480p|576p|guest`, `clipper-dumpload`'s first three. A bitstream with one of the two CAPS bits only is treated as 1080p only.

| | 1080p (default) | 480p | 576p |
|---|---|---|---|
| `clk_hdmi` | 148.5 MHz (`u_pll_hdmi` output 0) | 27.0 MHz (output 1) | the same 27.0 MHz |
| active / front porch / sync / back porch, across | 1920 / 88 / 44 / 148 (2200) | 720 / 16 / 62 / 60 (858) | 720 / 12 / 64 / 68 (864) |
| the same, down | 1080 / 4 / 5 / 36 (1125) | 480 / 9 / 6 / 30 (525) | 576 / 5 / 5 / 39 (625) |
| syncs | positive | negative | negative |
| field rate | 60 Hz | 59.94 Hz (31.469 kHz lines) | 50 Hz (31.25 kHz lines) |
| CEA-861 | VIC 16, 16:9 | VIC 2, 4:3 | VIC 17, 4:3 |
| a source pixel / line | 2 pixels / 2 lines, 4 with line double | 1 pixel / 1 line, 2 with line double | as 480p |
| lines of a picture shown | 540, 270 with line double | 480, 240 with line double | 576, 288 with line double |
| VI_STATUS's line | 0-1124 | 0-524, and the totals' difference | 0-624, as well |

**The picture in 480p and 576p** is 640 pixels wide in the middle of the 720 (x 40-679) and centred down. 480p: 480 lines fill it, 448 leave
16 black at the top and at the bottom, a 240 line field is doubled. The raster shows the first 480 lines of a taller XFB; the
software moves VI_XFB so that they are the **middle** ones: of PAL's 576 the top and the bottom 48 are lost (574: 47), of a 288 line
field 24 and 24. 576p: 576 lines, or a 288 line field doubled, fill it; 574 leave 1 and 1 black, 480 leave 48 and 48, as a doubled 240 does.
The TV is told 4:3 and does the scaling; whether it stretches that to 16:9 is its own setting. A TV shows the
640 pixels as 640 / 720 of a 4:3 picture's width, as the console's own output does.

**Alternating fields** in both: with line double one line lit and one black (the upper field on the even ones), 240p as scanlines at the wire's
own resolution. Without line double there's no other line to blank, so the bits do nothing and the picture is whole. **The stats band** is
640 x 30 at x 40-679, lines 0-29, 1:1. Over 480 lines in 480p (576 in 576p) it hides the first 30 lines of the picture; 480 lines in 576p start below it.

**The totals.** HDMI_MODE's bits 8-10 are the pixels a line and bits 12-14 the lines a frame more than the standard's, two's complement,
-4 .. 3 each; one write carries them and the mode, 1080p ignores them. They are for the rate of the game's own video:

| the game's VI | half lines a field, samples a half line | pixels x lines at 27 MHz | rate |
|---|---|---|---|
| 480i | 525, 429 | 858 x 525 | 59.940 Hz |
| 480p (VI_CLK bit 0) | 1050, 429 at twice the rate | 858 x 525 | 59.940 Hz |
| 240p | 526, 429 | 858 x 526 | 59.826 Hz |
| 576i | 625, 432 | 864 x 625 | 50 Hz |
| 288p | 624, 432 | 864 x 624 | 50.080 Hz |

`vi_raster` (`gc/vi/vi.cpp`) works them out from the emulated registers; the test `vi` checks each against the field's length in CPU cycles, to the
cycle. The raster takes new totals at the first blank line, with the other settings, and runs with them from the next line 0 on, so a
frame has one pair from its first line to its last. Their bits may be seen a clock apart: a stability filter takes no mix of the old and the new
(`board_vi_skew` moves each bit by itself around the latch). The active size, the sync widths and the front porches stay; the back porches take the
difference. A change of the totals alone switches nothing: no reset, no black, the ADV7513 not written. The driver takes 480p 856-860 x 524-528 and 576p
862-866 x 623-627 (`clipper_hdmi_total`), all else is the standard's. Whether a given TV holds its picture over a change of a line or two is the TV's
matter [U]: the mode the infoframe names stays.

**nullGC's guest mode** (`cb_hdmi.cpp`) starts in 480p and looks at the timing of every field of the game's VI. A timing is taken when **8 fields in a row**
have had it (0.13 to 0.16 s): the SDK writes the VI's registers one by one over a retrace, and a glitch must not black a TV for seconds. The fields
of a VI that is off neither count nor start the count again. Near 480p's totals it is 480p with them, near 576p's 576p with them; anything else is
the standard mode nearest in rate (below 55 Hz 576p) with its own totals, and one line in the log.

**The clock.** Both outputs of `u_pll_hdmi` (one VCO, no PLL more) go into a second clock control block, `cyclonev_clkselect` (inclk 2 / 3)
then `cyclonev_clkena` on the falling edge, as the core clock's (9.4), with a second `crl_de10_csw` on FPGA_CLK1_50:

1. HDMI_MODE's mode differs from the one running: the raster's reset asked, held 32 clocks of 50 MHz (it needs `clk_hdmi` running);
2. `crl_de10_adv` ends the I2C write it is in, writes 0x41 = 0x50 (the ADV7513 powered down: no picture on the wire
   rather than a torn one) and says so: the sequencer's quiet bit;
3. the gate off, 16 clocks (27 MHz's low half is 18.5 ns); the select flipped, 16 clocks; the gate on, 40 clocks with the reset held;
4. the reset released (`crl_board_rsync`: 16 more of `clk_hdmi`); the raster starts at the top of a frame, whose first picture
   is black; the ADV7513 gets its whole table at once, for the new mode, power up first (about 7 ms), and again every 1.3 s
   from there.

Between 480p and 576p it is the same sequence; the select is 2 bits, and the clock control block's input (bit 0) doesn't move.

At most two I2C writes and 104 clocks, about 0.6 ms, whether or not the ADV7513 answers (its ACK isn't looked at). The TV then takes its
own time to lock. The mode the raster uses is the select itself, so it moves only while the raster is in reset and its clock is
gated. A mode changed again in the middle of a switch is taken up after it. The core, the VI's registers, the fetch and the audio
go on: the vsync interrupt misses the time of the switch. nullGC's guest time doesn't come from it.

**The raster** (`crl_board_vi`) counts half lines in 480p and 576p, two a line, so everything between the counters and the line buffers
is in the units it had: a source line is asked for one output line ahead, 31.8 us (32 in 576p; 1080p: two lines, 29.6 us). VI_STATUS's line is the output's own.
The mode's numbers are registers that stand still while it runs, and a line's and a frame's end are found a clock ahead, so the third set of constants isn't in the
counters' paths.

**The ADV7513.** Its table has four entries that depend on the mode: 0x17 bit 1 (the input's aspect, 16:9 or 4:3), 0x56 (the AVI InfoFrame's aspect: 4:3
in 480p and 576p; its reset value in 1080p), 0x3B and 0x3C (the VIC: found by the part itself in 1080p; given, 2 and 17, in the other two, because its
detection is for the standard's totals and the InfoFrame mustn't change with the game's). The syncs' polarity
goes through as it comes in. The periodic pass writes the mode's.

**The sound's clock.** AUD_CNT (0x138, CAPS bit 4) counts the 48 kHz frames sent out (`clk_aud`'s lrclk), 32 bits, wrapping after 24.9 hours, from the board's reset on. It
goes on when AUDIO_DATA's queue is empty and over switches of the output's mode and of the core clock. AUD_VS (0x13C) is AUD_CNT at the last vertical sync's start, the event of
`f2h_irq[0]`. In a switch of the output's mode no vsync comes and AUD_VS keeps its value. A core clock switch stops the registers' clock for
0.5 us; a frame's edge there is counted when it runs again, so none is lost, but an AUD_VS taken right there can be one off.
From one vsync to the next, standard totals and the game's (pixels x lines x 48000 / `clk_hdmi`): 800 frames in 1080p, 800.8 in 480p (4004 in 5 pictures), 802.32 at 858 x 526,
960 in 576p, 958.464 at 864 x 624. nullGC's use of them: 9.11.

**Picture and sound from one clock.** The DE10-Nano has one CDCE937 clock generator with one 25 MHz input for all three 50 MHz pins (reference 2, "Clock Circuitry",
Figure 3-15 and Table 3-5), so FPGA_CLK1_50 and FPGA_CLK3_50 never drift apart. Still, `u_pll_aud` is off FPGA_CLK1_50 now, `u_pll_hdmi`'s own pin (it was FPGA_CLK3_50). A fit of the
PLLs alone (not of this chip) put all four on dedicated pins this way too.
What is left is the rounding of the two fractional dividers. As fitted there: HDMI M = 11 + 3779571135 / 2^32, C = 4 (148.5 MHz) and 22 (27 MHz); sound M = 8 + 1528321163 / 2^32,
C = 17; N = 1 in both. So 148.5 and 27 MHz are 1.675 ppb low, 24.576 MHz 0.011 ppb high, and the ratio (27 : 24.576 = 1125 : 1024) is off by **-1.686 ppb**, the same for both video clocks.
The sound gets one 48 kHz frame ahead of the picture in 12,355 s, 3.4 hours (740,576 pictures of 480p, 617,764 of 576p). Software takes that out with the totals (9.11): one picture with one
pixel a line less is 0.93 of a sound frame shorter in 480p (1.11 in 576p). A full fit may choose other dividers: its `fit.rpt` ("PLL Usage Summary") has them.

**Timing.** `clipper.sdc` has both clocks on `clk_hdmi`'s registers, logically exclusive; the crossings' bounds (9.4) are for both. The
raster has to close at 148.5 MHz only. Quartus' synthesis (25.1, no fit) of the whole chip, before the modes / with 480p / with 576p, the totals and
the sound's counters: 37,694 / 37,842 / 37,828 ALMs (its estimate), 45,721 / 45,758 / 45,905 registers, the same memory bits, DSP blocks and 4 PLLs. The raster's worst
148.5 MHz path before placement is the same one in all three (the displayed buffer into a request's registers), -2.197 / -2.088 / -2.280 ns: nothing new is on it, the
differences are how its functions were packed. With that comparison (`cf`) in a register of its own, settled for the clock it is used at, the worst one is -0.072 ns, and 1080p's
pins are the same clock for clock. build.sh writes `paths_to_hdmi_480.txt` (27 MHz) next to `paths_to_hdmi.txt`.

**On the board, to check:** a TV and a monitor show all three modes and say 720 x 480 at 59.94 Hz and 720 x 576 at 50 Hz, 4:3; every way while a picture is on; the picture held over
a change of the totals (a 240p game in guest mode); the sound after a switch
(N 6144 with the CTS the ADV7513 measures by itself); AUD_VS's steps against the numbers above; LED 7.

### 9.10 15 kHz: 480i, 576i, 240p and 288p (HDMI_MODE bits 3, 11, 15)

**Status:** simulated, and synthesized by Quartus; no fit yet, not on a board yet, on no display yet.

The console's own video over HDMI, for a cheap HDMI to VGA adapter and a CRT TV, a PVM or SCART. CAPS bit 5 says the bitstream has it. nullGC's
`--hdmi-mode 480i|576i|guest15`, `clipper-dumpload --hdmi-mode 480i|576i`. HDMI_MODE 9 is 480i / 240p, 13 is 576i / 288p. Still `u_pll_hdmi`'s 27.0 MHz: every pixel goes out twice
(13.5 MHz pixels, under the 25 MHz TMDS needs). No PLL output, no clock control block more.

| CEA-861-D | 480i | 240p | 576i | 288p |
|---|---|---|---|---|
| VIC (4:3) | 6 | 8 | 21 | 23 |
| clocks a line: active / front porch / sync / back porch | 1440 / 38 / 124 / 114 (1716) | the same | 1440 / 24 / 126 / 138 (1728) | the same |
| line rate | 15.734 kHz | 15.734 kHz | 15.625 kHz | 15.625 kHz |
| lines | 525 a frame, two fields | 262 or 263 a field | 625 a frame, two fields | 312, 313 or 314 a field |
| active lines a field | 240 | 240 | 288 | 288 |
| vsync | 3 lines, low | 3 lines, low | 3 lines, low | 3 lines, low |
| vsync's start to the first active line | 18 lines (upper), 18.5 (lower) | 18 | 22, 22.5 | 22 |
| HDMI_MODE's bits 12-14 (half lines a field - 525, 625) | 0 | 1 (526: 263 lines), -1 (524: 262) | 0 | -1 (624: 312), 1 (626: 313) |

(Figures 5, 9, 10 and 15 there.) The console's VI counts half lines, so the totals do too here: **an odd number of half lines a field is an interlaced raster, an even one a progressive one.** Nothing
else says which: 480i and 240p are one mode with two totals, and a game that goes from one to the other makes the raster change at a field's start, without
a switch and without black. The pixels a line trim as in 480p (a pixel is two clocks). -4 .. 3 half lines; at 625 not below -3 (no front porch would be left), the driver takes 524-528 and 623-627.

**The fields.** `crl_board_vi` has one bit for the field to come, the upper first; in a progressive raster it stays the upper. The upper field's vsync starts with
an hsync, the lower's half a line after one, so the lower's lines lie between the upper's on the tube. The fetch takes the field's own address: VI_XFB is the upper field's, a
write of VI_XFB with **bit 2** set is the lower field's (a register of its own; reads give the first). VI_SIZE's lines and VI_STRIDE are a field's. VI_STATUS **bit 12** is the field from the end of the last
picture on, its line the raster's (0-262). The vsync interrupt and AUD_VS come once a field: 800.8 sound frames apart in 480i, 960 in 576i.

What nullGC writes (`vo_scan_15k`, `host/video_out.cpp`), once for each field of the game's VI:

- A field goes to its own kind (VTO / VTE say which one it is), whatever field the wire is at.
- Both fields one line apart in one frame buffer: both addresses move together.
- A frame buffer for each field: the one that is due moves, the other stays the last one of its kind.
- So a **slow game** has its last pair of fields on the wire, each on its own lines, again and again: nothing jumps up and down. What moves may judder, by one field.
- 240p / 288p: both addresses the same. On the raster of a fixed `480i` / `576i` those lines are on both fields.
- A 480p game: its even lines on the upper field, its odd ones on the lower. No flicker filter.
- 480 lines on 576i: 24 lines of a field black above and below; 576 on 480i: 24 of each field's 288 cut above and below. `guest15` has neither.

**The picture** is 640 (at most) of the 720 pixels, where the game's VI has it (HTR1's blanking edges: VI_SIZE bits 10-15, -32 .. 31 pixels off the middle, kept on the screen by the driver),
line for line, full range RGB. Wider pictures are cut and nothing is scaled across, as in the other modes. The stats band is 640 x 30 over a field's first 30 lines, an eighth of the picture.
Scanlines and "480i to 480p" mean nothing here: the display draws the fields itself.

**Composite sync** (bit 11, `--hdmi-sync composite`) goes out on hsync's pin: hsync's pulses, and in vsync's 3 lines low but for the 4.7 us (128 clocks) before each half line (six broad pulses, the
serration). No equalizing pulses. vsync's pin stays as it was. For an adapter whose sync outputs go to SCART's or RGBS's one sync pin.

**The ADV7513** (its programming guide, 4.3.4 and 4.7.1): 0x3B = 0x42 (manual, the PLL x1: the pins' clock is the TMDS clock already; the repetition told to the sink x2), 0x3C the VIC of the table (240p's or 288p's with an even total: a change of the
total writes the table again), 0x57 = 0x08 (the InfoFrame says full range RGB), 0x56 4:3. No colour conversion and no sync regeneration in any mode, so pixels and
syncs reach the adapter as they leave the raster. It stays in **HDMI** mode, for the sound: some adapters have a jack for it. Plain DVI mode (0xAF bit 1 at 0) has no InfoFrames, an adapter that can't take them would need it; not an option today.
Nor is limited range, which some adapters want (MiSTer's `hdmi_limited`).

**No signal until a mode is set.** A 15 kHz only CRT must not get 31 or 67 kHz, not shortly either. With CAPS bit 5:

1. `crl_de10_adv` powers the ADV7513 down with its first write after the FPGA is configured, and again every 1.3 s while no signal is wanted. The raster is in its power-on reset for 20 ms more, so no sync has gone out.
   The I2C has no ACK check, so a power down can be missed: `crl_board` also holds the hsync, vsync and DE pins at rest while no signal is wanted and until its mode runs (`vgo`), and no line of 1080p's raster is on them.
   After the power down 0x3B, 0x3C, 0x56 and 0x57 get their 1080p values (the reset ones), the part still down: what is loaded next (an older bitstream, the menu core) may not write them, and would send its picture with 15 kHz's repetition and VIC.
2. HDMI_MODE **bit 15** is "no signal", and the board's reset sets it. A write of HDMI_MODE without it, or of VI_CTRL with any of its three bits, ends that: the
   ADV7513 gets its table. The second is for a program from before CAPS bit 5: it sees 1080p in HDMI_MODE, writes nothing there, turns the VI on and has its 1080p.
3. The ADV7513 is also down whenever the mode asked isn't the one running, so on the wire is what was asked or nothing (9.9's sequence, the same between two 15 kHz modes).
4. A 15 kHz run ends with 0x8000: no signal, 1080p behind it. It starts with it too, before the core's start: a killed run's 1080p goes off at once, and stays off if the core doesn't start. The loader's reset before the next bitstream is a board reset, so again no signal.
5. nullGC and `clipper-dumpload` refuse a 15 kHz mode on a bitstream without CAPS bit 5: the backend does not start, no HDMI_MODE is written, the log says to switch the display off (that
   bitstream sends 1080p from its load on, no program can help it).

What is left: MiSTer's own output before and after nullGC (its menu core, `MiSTer.ini`: `direct_video`); the pins' 148.5 MHz clock, without syncs, for the 0.3 ms the first I2C write takes; nullGC killed (SIGKILL) leaves its 15 kHz mode on till the next load;
and `--interlaced progressive`, below, which is 31 kHz on purpose. Whether an adapter puts out a sync of its own without an input is the adapter's matter [U].

**guest15** follows the game as Match Guest does (9.9: 8 fields in a row with the same timing, one line in the log), and also when interlaced, 240p or 480p change with the same totals. It starts in
480i. A 480p game is sent as 480i. For those 8 fields (0.13 to 0.16 s) an interlaced game is on a progressive raster, its upper field only, or a progressive one on both fields. Totals that aren't near a standard, or odd where they should be even: the standard's.

**guest15 with `--interlaced progressive`**: 240p and 288p at 15 kHz, everything else (480i, 576i, 480p) as 480p or 576p at 31 kHz: both fields woven when they are in one frame buffer, else each field's lines doubled, whatever `--deinterlace` says. It
starts in 480p. The change between the two rates is a mode switch (black, the display locks again). For displays that take both rates only.

**Cost** (Quartus 25.1's synthesis of the whole chip, no fit, without / with it): 37,875 / 37,991 ALMs (its estimate), 45,904 / 46,070 registers, the same memory bits, DSP blocks and PLLs. The worst 148.5 MHz path
before placement -0.188 / 0.000 ns, and none of 15 kHz's own is among the worst (the half line's sum has a register of its own for that).

**On the board, to check:** an adapter's hsync and vsync on a scope first (rates, widths, the half line, csync), from the bitstream's load to the menu core's; then a multisync monitor, then a CRT TV: 480i's fields the right way round (a one line high edge must not
look like two), 240p steady, the sound at the adapter's jack, every change by a game; no line above 15.8 kHz at any time.

### 9.11 One clock: sound, game and picture (`host/av_clock.*`, `gx/clipper/cb_sync.*`)

**Status:** simulated (a board with clocks of its own under the real code, and the lock on the RTL of `crl_board`); nothing of it has run on a board.

**The master is AUD_CNT**: what the FPGA plays is the time. With CAPS bit 4, Prefer Audio's guest time and the 100 % limit's pacing (Prefer Video) come from it, in every HDMI mode. Without it, and with the
deterministic modes (`--test`, `--frame-crc`, lockstep, tapes, traces), all is as before.

- The counter is read every 10 ms (`AVC_LOOK`), so about 100 bridge reads a second; the A9's global timer fills in between. What a read costs is not measured on the board yet (8.3). The lock adds one read a field (AUD_VS), three with an interlaced
  15 kHz raster (AUD_VS, VI_STATUS, AUD_VS again).
- The A9's time is steered, never set: while it is inside the counter's 20.8 us step nothing is done, outside it runs a little faster or slower (0.2 % at most), and its rate is learned. It never jumps or goes back. Simulated with the A9 up to 200 ppm off
  and a thread that is away for up to 2 ms in a read: off by 4.3 us at most without an error of its own, below 40 us in all cases. A read that takes long (the bus held) steers
  it too, as closely as the read was long.
- The wrap (24.9 h) and mode and core clock switches need nothing: the counter goes on, the difference is taken in 32 bits.
- Three looks in a row (30 ms) more than 2 ms and 1/64 away from what the A9 says: the counter stands still or jumped. One line in the log, then the A9 alone at the rate it had, and no lock.

**The same second everywhere.** In guest cycles (486 MHz):

| | cycles | 48 kHz frames |
|---|---|---|
| a sample at 48 kHz / 32 kHz (AI, the DSP's DMA, the stream) | 10,125 / 15,187.5 (a DMA block of 8: 81,000 / 121,500) | 1 / 1.5 |
| a 27 MHz pixel | 18 | |
| a field of 480i, 480p (858 x 525) | 8,108,100 | 800.8 |
| 240p (858 x 526) | 8,123,544 | 802.325 |
| 576i (864 x 625) / 288p (864 x 624) | 9,720,000 / 9,704,448 | 960 / 958.464 |

All whole numbers, and 32 kHz becomes 48 kHz in exact thirds (`ai_stream.cpp`), so a guest second is 48,000 frames and a field is the raster's to the clock. What is left is the two PLLs' rounding, -1.686 ppb (9.9). (The old pacing took the
field rate in mHz and whole us: 20 ppm fast in 480i, one 48 kHz frame a second too many. It is still used where there is no counter.) The emulated machine's sample rate is exactly 48,000; whether a console's is, is not looked at here.

**The lock** (`--av-lock on`, the default), where the game's field has the raster's nominal length: Match Guest, Match Guest (15 kHz), and the fixed modes when they agree (480p and 480i with 480i / 480p games, 576p and 576i with 576i games). Not 1080p: 60.000 Hz
is no game's rate and it has no trims; there, and where the rates differ, fields are shown again or left out as before. It needs Prefer Audio or the 100 % limit. A game whose lines are a pixel or more off 858 / 864 isn't locked either: the driver's range has no room for two pixels both ways there.

- **The phase**: a field is due (VI_XFB and the rest are written) **3 ms before the raster takes the registers**, at the first blank line. The vsync that shows it is 3.29 ms after the due time in 480p and 480i, 3.32 in 240p, 3.16 in 576p and 576i, 3.13 in 288p; its first line 1.14 ms later
  (576: 1.4), so 4.4 ms in all. Unlocked it is anything up to a field, 8 ms more or less. The 3 ms are for the host: a field may be that late and is still shown in its turn. It is a guess until it's measured on a board.
- **Both interlaced**: the game's upper field is due before the raster's upper one (VI_STATUS bit 12), so nothing waits a field more.
- **To get there** (start, a new mode): two pixels a line more or less, 1.87 sound frames a picture, the shorter way: 3.6 s at most (576: 4.3; twice that where the fields count), after 0.8 s at full speed. Then single pictures of one pixel a line to within 1.5 sound frames.
- **To stay there**: the mean of 16 fields (AUD_VS is in whole sound frames). Under 4 sound frames off (83 us) nothing is done; over, **one picture with one pixel a line** more or less (0.933 frames, 1.11 in 576). At -1.686 ppb that is a trim every 3.2 hours, the first after 9 to 19.
- **A slow game**: time that can't be made up is given up by whole fields (two where the fields count), in Prefer Audio and in the limit, and the JIT's compiling is made up as other stalls are. So the phase is where it was when full speed returns: no search, locked again after 0.8 s. No trims meanwhile.
- **The sound** is never changed for the picture. With Audio Stretch, a stall up to 8 ms is made up without a repeat; what a longer one left too much in the queue is played off 2 to 15 % faster (it held the game before, which moves the game against the picture). With it off the queue starts with 10 ms. What a stall left too much there is left out above 32 ms.

**Only pixels are trimmed**, 858 +- 2 or 864 +- 2, never lines, so a 15 kHz raster stays one and an interlaced one keeps its half line. Is it harmless? One pixel is 0.12 % of a line, for one picture; two for some seconds at the start are 0.23 %, and CEA-861 allows the pixel clock 0.5 %.
The picture's clocks and the syncs' widths don't change, the back porch does: on a CRT behind an adapter the picture moves by at most a pixel or two (74 ns each) meanwhile, and its line oscillator follows far larger errors. A TV that measures the totals strictly could still blink [U]: `--av-lock off` then.

**Checked** (`ngc_unit av_lock`, `board_15k_avlock`): 6 hours of 480i on 480i, 1 h 12 min of each other mode, every field shown once, the queue's mean level the same to 2 frames at the end; the lock alone over 5 days (36 trims, 37.5 by the drift); slow stretches, stalls to 150 ms, changes of mode,
a counter that stops or jumps. On the RTL: 20 sound frames off at the start, 11 pictures trimmed, then 1.4 off at most, every pin of every clock right.

**On the board, to check:** the `clock :` line of `--speed-log` (locked, the phase, trims, late fields) over an hour of each mode; a TV and a CRT during the first seconds; the cost of a register read; whether 3 ms are enough or more than enough.

## References

1. Cyclone V Device Overview, CV-51001 / 683694, version 2018.05.07 (Table 10 SE resources, Table 18 memory capacity, Table 19 M10K configurations, HPS block diagram, HPS SDRAM controller subsystem). Mirror used: https://media.digikey.com/pdf/Data%20Sheets/Intel%20PDFs/Cyclone_V_Device_Overview_Web.pdf (Intel's copy: https://www.intel.com/content/www/us/en/docs/programmable/683694/current/summary-of-features.html).
2. Terasic DE10-Nano User Manual, March 13, 2017 (5CSEBA6U23I7; 800 MHz dual Cortex-A9; 1 GB DDR3, 2x256Mx16, 32-bit; DDR3 target speed 400 MHz). Mirror used: https://download.kamami.pl/p564537-p564536-DE10-Nano_User_manual.pdf
3. Terasic DE10-Nano development board user manual page at Intel: https://www.intel.com/content/www/us/en/developer/articles/guide/de10-nano-development-board-user-manual.html
4. Cyclone V Hard Processor System Technical Reference Manual, FPGA-to-HPS SDRAM interface (6 command ports, 4x64-bit read and 4x64-bit write data ports, 256-bit limit, port use per width): https://www.intel.com/content/www/us/en/docs/programmable/683126/current/fpga-to-hps-sdram-interface-97091.html ; Arria V TRM port utilisation table (same controller): https://www.intel.com/content/www/us/en/docs/programmable/683011/21-2/fpga-to-hps-sdram-interface-36440.html
5. AN 796: Cyclone V and Arria V SoC Device Design Guidelines, FPGA-to-HPS SDRAM access and coherency (f2sdram non-coherent; ACP only via the FPGA-to-HPS bridge): https://www.intel.com/content/www/us/en/docs/programmable/683360/18-0/fpga-to-hps-sdram-access.html and https://intel.com/content/www/us/en/docs/programmable/683360/18-0/coherency-between-fpga-logic-and-hps.html ; HPS-FPGA bridge differences (f2sdram widths, no ready latency on Cyclone V): https://www.intel.com/content/www/us/en/docs/programmable/683648/current/hps-fpga-bridge-differences.html
6. MiSTer-devel/Template_MiSTer, commit d6324f2 (2026-11-20): `sys/sys_top.v`, `sys/sysmem.sv`, `sys/ddr_svc.sv`, `sys/ascal.vhd`. https://github.com/MiSTer-devel/Template_MiSTer
7. J. Vieira, "Assessing On-Chip High-Performance Interfaces on Xilinx and Intel FPGA-SoC Devices" (DE1-SoC measurements, Table 5): https://v2.joaomiguelvieira.com/~joaovieira/public/docs/reports/fpga_dma.pdf
8. Alliance Memory AS4C16M16SA-C&I datasheet, Rev 3.0, March 2015 (organization, Table 16 AC timing, refresh). Copy used: https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/imxrt/14546/1/AS4C16M16SA-7BCN.pdf
9. Konami Hornet MiSTer core README, resource table (5CSEBA6: 41,910 ALMs, 553 RAM blocks, 5,662,720 block memory bits, 112 DSPs): https://github.com/ppriest/Arcade-KonamiHornet_MiSTer
10. MiSTer wiki, SDRAM Board Assembly (DIY), BOM per board version: https://github.com/MiSTer-devel/Wiki_MiSTer/wiki/SDRAM-Board-Assembly-(DIY)
11. MiSTer wiki, Cores that use SDRAM (per-core SDRAM clock; board test 70-167 MHz): https://github.com/MiSTer-devel/Wiki_MiSTer/wiki/Cores-that-use-SDRAM
12. MiSTer core SDRAM controllers (read for parameters only; GPL, not copied): https://github.com/MiSTer-devel/Menu_MiSTer/blob/master/rtl/sdram.sv and https://github.com/MiSTer-devel/Genesis_MiSTer/blob/master/rtl/sdram.sv
13. jotego/jtsdram, SDRAM check core for MiST/MiSTer (clock phase notes): https://github.com/jotego/jtsdram
14. skmp/polly2-rtl (owner's code, MIT): branches `main` (polly2-rtl-lite r6b: `polly2-de10nano/rtl/sys_top.v`, `mister/sysmem.sv`, `driver/polly2/README.md`, `polly2-core/tb/sim_ddr_fb.sv`, commit log), `r7/dual-peeling-4` (clock options), `r8/develop` (`docs/reuse.md` section 4, `docs/timing.md` section 6). https://github.com/skmp/polly2-rtl
15. [secondary] alfishe/fpga-bootcamp, MiSTer notes (framework 15-20% of fabric; DDR3 latency 100-200 ns): https://github.com/alfishe/fpga-bootcamp/blob/main/12_open_source_open_hardware/retro_computing/mister.md
16. [secondary] owenb321/MiSTer_DVD pull request 118 (DSP use driven by ascal; DDR3 port contention observations): https://github.com/owenb321/MiSTer_DVD/pull/118
17. [forum] RocketBoards, "FPGA to SDRAM - Cyclone V - can write but cannot read": https://forum.rocketboards.org/t/fpga-to-sdram-cyclone-v-can-write-but-cannot-read/2796
18. [forum] MiSTer FPGA forum, SDRAM module frequency testing (130 MHz baseline, 140 MHz tests): https://www.misterfpga.org/viewtopic.php?p=12978 and https://misterfpga.org/viewtopic.php?p=14982 (not fetched: the forum refused the automated request; statements taken from search-result excerpts)
19. [forum] MiSTer FPGA forum, N64 core DDR3 latency ceiling: https://misterfpga.org/viewtopic.php?t=6947&start=480 ; PSX GPU VRAM moved to SDRAM2 (DDR3 unpredictable for small random accesses): https://misterfpga.org/viewtopic.php?p=119907 (search-result excerpts)
20. MiSTer wiki, DDR Usage (DDR shared with Linux; set the top 4 address bits to 3): https://github.com/MiSTer-devel/Wiki_MiSTer/wiki/DDR-Usage
21. [forum] MiSTer FPGA forum, "Temporarily increase RAM available to HPS": https://mail.misterfpga.org/viewtopic.php?p=3616 (search-result excerpt)
