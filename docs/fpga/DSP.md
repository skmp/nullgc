# The audio DSP core (crl_dsp)

The GameCube's audio DSP in SystemVerilog: the whole instruction set, its memories, DMA, the ADPCM accelerator, the
mailboxes. It is a unit by itself; in the DE10-Nano's bitstream it sits next to the renderer (9). What the DSP does is in `docs/hw/DSP.md`; the
reference is our C++ core (`src/gc/dsp`), which it is compared with instruction by instruction. It runs on a
DE10-Nano in the r3 test builds: games have sound with it.

- RTL: `fpga/rtl/dsp`, top `crl_dsp_top` (`crl_dsp` without the CPU side's clock crossing)
- bench: `fpga/sim/dsp`, `ctest -R '^dsp_'`
- fit: `fpga/synth/quartus.sh --dsp [--seed n]`

## 1. Structure

Five stages: fetch, D (decode, flow control), A (addresses, memory reads), R (memory data, operands), E (arithmetic,
stores); the flags are written a clock after E. One instruction a clock when nothing has to wait.

| File | What |
|---|---|
| `crl_dsp_seq` | fetch, D, hazards, the four stacks (`crl_dsp_stk`), loops, exceptions |
| `crl_dsp_dec` | decode |
| `crl_dsp_agu`, `crl_dsp_step` | address registers, circular buffers |
| `crl_dsp_mem` | DRAM and coefficient ROM, forwarding, the check against a DMA |
| `crl_dsp_alu`, `crl_dsp_sh` | accumulators, product, flags; the shifter in two DSP blocks |
| `crl_dsp_io` | hardware registers, mailboxes, control register, boot |
| `crl_dsp_acc`, `crl_dsp_cache` | accelerator, its cache of ARAM |
| `crl_dsp_dma`, `crl_dsp_port` | DMA, the memory port and its arbiter |
| `crl_dsp_cdc` | the CPU side's clock crossing |

The two ROMs are RAMs without contents, filled through the load port (6). Their contents are nowhere in the RTL, the
tests or the bitstream.

## 2. What follows a DMA

Real programs start a DMA and go on at once, right behind it, without looking at the busy bit: the original moves 32
bits a clock from about the 8th clock on, and they are written for that. DDR3 is later than the original's memory, so
this breaks (one of the local recordings did). Therefore DRAM that a DMA hasn't moved yet can't be touched: a load or
store there waits in A (`a_dma`, blocks of 32 bytes). A DMA to main memory starts to read DRAM within 8 clocks. A start
while another DMA is running waits for its end. IRAM has no such check: programs wait for the busy bit there.

## 3. Clocks

What these take in a loop, the loop's own clock taken off, from `dsp_tb --programs`, whose bounds are part of the test. The C++ core's counts are the original's as measured on a Wii (`docs/hw/DSP.md`).

| In the loop | C++ core | here |
|---|---|---|
| 4 MACs with two loads each | 4 | 4 |
| load and store a word | 2 | 2 |
| 4 adds | 4 | 4 |
| an accumulator, then a multiplier operand from it | 2 | 3 |
| address register from memory or an accumulator, then used | 2 | 3 |
| jump | 3 | 3 |
| test and conditional jump, taken | 4 | 8 |
| test and conditional jump, not taken | 6 | 9 |
| call and return | 5 | 5 |
| `loopi` of 10 | 11 | 11 |
| `bloopi` of 2 | 6 | 8 |
| write of a product register | 3 | 6 |
| hardware register read | 2 | 3 |
| hardware register write | 2 | 2 |
| ADPCM sample to memory | 2 | 4.2 |
| raw sample to memory | 2 | 5.9 |

**Recordings.** `dsp_rec` records what the DSP gets from outside in a real game; `dsp_tb --replay` runs it through the RTL
in lock step with the C++ core. Local only: they hold game data. Clocks of the busiest audio buffer, DMA waits included,
memory ready 75% of the time, read latency at random from the number given to 1.5 times it:

| Game | C++ core | 20 clocks | 100 clocks |
|---|---|---|---|
| Burnout 2 | 371,435 | 405,256 | 423,950 |
| Super Mario Sunshine | 415,496 | 529,052 | 547,748 |
| Crazy Taxi | 65,082 | 81,213 | 94,362 |
| Animal Crossing | 95,955 | 143,409 | 188,517 |

**Burnout 2 decides.** Its buffer is 5 ms, 450,000 clocks at 90 MHz. The recording's busiest one is 91.7% of what the
original has at 81 MHz; the busiest known (`docs/hw/DSP.md`) is 95.5%, 386,787 clocks with its DMA waits. The last column
takes that one times the recording's ratio, so it is an estimate; the other is measured in simulation.

| Read latency, clocks (at 90 MHz) | Clocks | against the C++ core | recording's load | 95.5% buffer's load |
|---|---|---|---|---|
| 10 (0.11 us) | 404,007 | 1.088 | 89.8% | 93.5% |
| 20 (0.22 us) | 405,256 | 1.091 | 90.1% | 93.8% |
| 40 (0.44 us) | 408,492 | 1.100 | 90.8% | 94.5% |
| 60 (0.67 us) | 412,841 | 1.111 | 91.7% | 95.5% |
| 100 (1.1 us) | 423,950 | 1.141 | 94.2% | 98.1% |
| 200 (2.2 us) | 462,693 | 1.246 | 102.8%, late | 107.1%, late |

All the clocks here and in 4 are from before the read data's register in `crl_dsp_port` (8), a clock of latency more: with it Burnout 2 takes
0.03% more at latency 20 and 0.04% at 100, the other three at most 0.38% (Animal Crossing at 100).

DDR3 latency from the fabric is said to be 100-200 ns (BOARD.md, a secondary source), 9-18 clocks. The latency next to a
busy renderer hasn't been measured. Most of the 9% at low latency is in five places: a sample read and stored, an address
loaded and used at once, flags before a conditional jump, loops whose count is in a register, the start of a loop.

**Down to 81 MHz?** Not needed for speed, and it can't be afforded: 9% more clocks at 81 MHz is over 100% in Burnout 2.
The CPU sees the DSP's time through mails, interrupts and the ends of DMAs; on average those come about as early as
the original's here, a short piece of code can be up to 11% early. If a game turns out to mind, D can be held one clock in
ten (`run` in `crl_dsp_seq`, a small counter, switchable); it isn't built.

## 4. The accelerator's cache

`crl_dsp_cache`: 2 ways of 16 sets, lines of 64 bytes: 2 KB, 2 M10K of data and 2, almost
empty, of tags. After each lookup the next line is looked up too and read ahead. What the accelerator or an
ARAM DMA writes goes out of the cache; what the CPU side writes to ARAM has to be reported (6).

The recordings with other sizes, 64 byte lines, latency 20 / 100. "there" is the part of the lookups (8 bytes each) that
found their line, "waits" the clocks all of them took, 2 or 3 each at least.

| Recording | Data | lines read | there | waits | busiest buffer |
|---|---|---|---|---|---|
| Burnout 2, 9,327 lookups | 256 bytes | 1,511 | 97.5% / 94.2% | 27.1K / 58.1K | 405,256 / 423,950 |
| | **2 KB (2 M10K)** | 1,511 | 97.5% / 94.2% | 27.1K / 58.1K | 405,256 / 423,950 |
| | 8 KB (8 M10K) | 1,491 | 97.6% / 94.6% | 26.6K / 55.9K | 405,137 / 423,042 |
| Super Mario Sunshine, 1,955 | 256 bytes | 772 | 84.8% / 83.1% | 15.2K / 47.0K | 530,828 / 555,313 |
| | **2 KB** | 512 | 91.5% / 90.3% | 10.1K / 28.2K | 529,052 / 547,748 |
| | 8 KB | 252 | 98.1% / 97.7% | 5.3K / 9.8K | 527,153 / 541,118 |
| Crazy Taxi, 327 | 256 bytes | 141 | 82.6% / 82.3% | 2.8K / 8.7K | 81,137 / 94,726 |
| | **2 KB** | 74 | 94.2% / 93.9% | 1.4K / 3.4K | 81,213 / 94,362 |
| | 8 KB | 49 | 97.6% / 97.6% | 1.0K / 1.8K | 81,191 / 94,202 |

- In Burnout 2 the size makes no difference: 1,229 of the 1,511 lines are read once only, and a line that comes back does so
  after 317 or more others. 4 KB gives the same as 2 KB. What helps is the read ahead and the length of a line: with 32
  byte lines the same buffer took 16,000 clocks more at 20 and 28,000 more at 100 (an earlier version of the RTL, both
  sizes of line measured on it).
- 2 M10K are enough. 8 would save Super Mario Sunshine half its waits, but it is at 11% load.
- At a loop's end the line of the start address isn't read ahead: that is one miss a turn of a voice's loop.

## 5. The memory port

One 64 bit Avalon port on the DSP's clock, made for an F2SDRAM port of its own (BOARD.md 6.2), whose FIFOs do the clock
crossing. DMA and accelerator writes share it with the cache's reads, which go first.

| Port | | |
|---|---|---|
| `mem_a[31:3]`, `mem_n[7:0]` | out | address, beats: 1 to 128, never 0 |
| `mem_rd`, `mem_wr` | out | a command, held as it is till `mem_wait` is low, never withdrawn |
| `mem_wd`, `mem_be` | out | a write's beats, one after the other |
| `mem_wait` | in | not taken in this clock |
| `mem_rv`, `mem_q` | in | read data, in the order of the reads |

- Two reads at most are on their way, one of the DMA, one of the cache.
- Main memory lies upside down below `GUEST_TOP` as in COMMANDS.md 3.3, ARAM the right way up at `ARAM_BASE`, 16 MB.
  0x33000000 is reserved for it (COMMANDS.md 3.2).
- `rst` must not come while a command waits or a read is on its way: it needs a terminator like `crl_de10_term`. The
  reset in the control register needs none.

## 6. The CPU side

On a clock of its own (`h_clk`, any frequency). `h_v` holds `h_we`, `h_a`, `h_d` till `h_ack`, `h_q` is valid with it. A request
takes 8 to 10 clocks of the slower side. `h_irq` and `h_st` are levels on `h_clk`, read without a request.

| `h_a` | | |
|---|---|---|
| 0, 1 | r/w | mail to the DSP, high and low half |
| 2, 3 | r | mail from the DSP, high and low half; reading the low half takes it |
| 3 | w | takes the DSP's interrupt back and nothing else: a write of 5 would also write HALT, and undo one the CPU didn't see yet |
| 6 | w | the deadline that the counters of 9 use, in units of 1,024 clocks (10 bits) |
| 7 | r/w | counter `d[4:0]` of 9 (32 bits); a write clears all of them |
| 5 | r/w | control register |
| 8 | w | ROM load: `d[15:0]` a word, `d[27:16]` its address, `d[28]` 0 IROM, 1 coefficients |
| 9 | w | ARAM was written: `d[17:0]` the first 64 byte line, `d[31:24]` how many, 0 all of them |
| 10, 11 | r | mail from the DSP, high and low half, not taken |

The ROMs have to be loaded before the DSP is taken out of reset.

## 7. How it is checked

`ctest -R '^dsp_'`: 35 tests, under a minute each, none needs the ROMs. A block RAM that reads a word in the clock it is written
gives garbage in simulation, as it may in the FPGA.

- **Lock step**: the C++ core runs along, and every register, flag, stack and memory write is compared after each instruction.
  Each opcode by itself from random states (`dsp_single_*`), random programs (`dsp_random_*`: 350,000, at latency 0 to 150),
  random initial registers (`dsp_xr_*`). They cover 125 of 125 instructions, 25 of 25 parallel halves, all 1,574 pairs, and
  exceptions 1, 3, 4, 5 and 7; the coverage is part of what the random tests have to show.
- **Measured on a Wii**: the 1,772 vectors in `tests/data/dsp_wii_ops.bin`, none differs.
- **Our own programs**: mails, interrupts, DMA, also past the end of main memory, accesses right behind one, the accelerator and a
  DMA at once, resets in the middle of both, the table in 3.
- **Clock crossing**: `dsp_cdc*`, two unrelated clocks with jitter, 20 pairs of them. A simulation doesn't show
  metastability; the synchronizers and the fit's bounds on the crossing paths (10 ns) are there for it.
- **Planted bugs**: `fpga/sim/dsp/dsp_mut.py build-dir`. 53 of them, 52 are
  seen. The other takes away the guard that keeps the cache from looking a tag up while it is written: the lookup then nearly always
  misses and the line is read again, so nothing goes wrong that a program could see.
- **Recordings**: the four above, all bit exact: every register, and every word that leaves by DMA.

Not compared, on purpose: undefined opcodes; jumps and loops inside `loop` / `loopi`; a parallel operation whose two
addresses are both hardware registers. Random programs start no DMA; the programs and recordings do.

One known difference: a program that writes only the high half of the DMA's DSP address changes it at once here, and in
the C++ core with the next write of the low half. Which is right is not measured.

## 8. Size and speed

`quartus.sh --dsp`: `crl_dsp_top` alone on the 5CSEBA6U23I7 with registers around it, 90 MHz (11.111 ns), `h_clk` 100 MHz,
Quartus 25.1 Lite, optimized for area (`fpga/synth/results/quartus_dsp*.txt`). Worst of the four corners:

| Seed | ALMs of the core | registers, wrapper's too | M10K | DSP blocks | setup slack | hold slack | Fmax |
|---|---|---|---|---|---|---|---|
| 1 | 2,441 | 2,092 | 51 | 5 | +0.452 ns | +0.118 ns | 93.8 MHz |
| 2 | 2,458 | 2,117 | 51 | 5 | +0.161 ns | +0.065 ns | 91.3 MHz |
| 3 | 2,442 | 2,103 | 51 | 5 | +0.441 ns | +0.083 ns | 93.7 MHz |

The wrapper's 135 ALMs aren't in the second column. `h_clk` has 4.8 ns to spare. The margin is thin, and a full chip is
harder to route than an empty one: seed 2's path is an address register through the check against a DMA to the fetch's
enable, then come the accumulators.

ALMs by unit (seed 1): arithmetic 673 (the shifter 38), fetch, D and stacks 604 (decode 154), addresses 311, accelerator 297
(its cache 81), DMA 149, memory and forwarding 136, hardware registers 99, port 14, clock crossing 16, the rest between the
stages 142.

What was traded for ALMs, from 2,836 in the first version with this port: DRAM twice for the second read port, the
shifter in two DSP blocks, address registers and stacks in MLABs, the mails and hardware registers in block RAM. Clocks were traded only
in the rare flows of 3.

**The longest paths** were shortened by hand after the first fits of the whole chip, where nets are longer. Only the
read data's register takes a clock; the simulation asserts what they rely on.

- **Shifter**: a shift into an accumulator that the next instruction shifts again. What goes to the multipliers is a register
  (`v` in `crl_dsp_sh`): in R it takes what the accumulator is going to be (`vn` in `crl_dsp_alu`). Its registers have no enable: when
  nothing comes to E nothing looks at them.
- **Read data**: the port's read data and valid go into registers first (`crl_dsp_port`), a clock more a read. Nothing can hold a
  beat back, so nothing else changes. The counters of 9 take what the port did from registers too, all of it a clock late.
- **DMA**: the port's ready comes late. It only picks or enables; the next beat's number is there already, and
  the place in the buffer steps a clock after ready, when nothing looks at it yet.
- **Address registers**: each has a flag, "a hardware register's address", written with it. A step makes it of both its sums, before
  the carries pick one.
- **Terminator** (`crl_de10_term`): a drain ends by the counts' registers, a clock or two later than it could.

`crl_de10_dsp` alone (the terminator and the counters in it, 90 MHz less 0.1 ns, registers around it, 6.1 ns for what comes from the port, about
what the chip's fits leave it), slow corners, seeds 1 / 2 / 3:

| | ALMs | worst setup slack, ns | from the shifter | from the port |
|---|---|---|---|---|
| before | 3,074 / 3,061 / 3,053 | 0.48 / 0.27 / 0.81 | 0.48 / 0.28 / 0.84 | 0.86 / 0.72 / 0.97 |
| shifter | 3,051 / 3,050 / 3,056 | 0.77 / 0.59 / 0.72 | 1.12 / 1.33 / 1.06 | 0.77 / 0.59 / 0.72 |
| and DMA, terminator | 3,087 / 3,105 / 3,092 | 0.66 / 0.95 / 1.08 | 1.40 / 1.68 / 1.13 | 0.74 / 0.95 / 1.29 |
| and address registers | 3,039 / 3,038 / 3,017 | 0.89 / 0.82 / 0.98 | 0.97 / 1.22 / 1.58 | 1.01 / 0.82 / 1.43 |

The whole chip has not been fitted with these. The table at the top of this section is from before them.

**Next to the renderer** (BOARD.md 9.8) it takes 3,330 ALMs, 53 M10K and 5 DSP blocks, 214 ALMs and 2 M10K of them for the
counters of 9, and closes 90 MHz on two of three seeds with 0.22 and 0.31 ns. The fitter makes it
larger than alone, the synthesized logic is about the same size. Smaller still, not done: decode in block RAM (80-100 ALMs, estimated), and a
slower multiplier operand or accumulator write, which costs clocks Burnout 2 doesn't have.

## 9. On the board

In the DE10-Nano's bitstream (BOARD.md 9) the DSP runs on `clk_dsp`, 90 MHz from a PLL of its own, which the core clock's
switch doesn't touch, and has F2SDRAM port 1 (64 bits) to itself behind a `crl_de10_term`: a reset waits for the command and
the beats that are out. `crl_de10_dsp` is the wrapper. `BOARD_REV` is 3.

Registers, offsets from the bridge's 0xFF200000:

| Offset | Name | | |
|---|---|---|---|
| 0x12C | CAPS | r | bit 0: there is a DSP (bit 1: the VI's alternating fields, bits 2-3: HDMI_MODE, bit 4: AUD_CNT, RTL.md 6.14). 0 on a core without one, and before `BOARD_REV` 3 |
| 0x130 | DSP_KHZ | r | its clock, 90000 |
| 0x140, 0x144 | CMB | r/w | mail to the DSP, high and low half |
| 0x148 | DMB_H | r | mail from the DSP, high half |
| 0x14C | DMB_L | r | the low half; this takes the mail |
| 0x14C | | w | takes the DSP's interrupt back (6) |
| 0x150 | STAT | r | levels: bit 0 mail to the DSP waits, 1 mail from it is there, 2 halted, 3 interrupt, 4 in reset or starting, 5 DMA, 6 idle, 7 runs |
| 0x154 | CSR | r/w | the control register, 0xCC00500A's bits |
| 0x158 | DEADLINE | w | 1,024 clocks a unit, 10 bits; the largest after a reset |
| 0x160 | ROM | w | a word of a ROM (6, register 8) |
| 0x164 | ARAM | w | ARAM was written (6, register 9) |
| 0x168, 0x16C | PEEK | r | the mail from the DSP, not taken |
| 0x180-0x1FC | CNT | r/w | the 32 counters below; a write to any clears all |

STAT is answered in the bridge's clock. The others cross into `clk_dsp` and hold the bridge for about 11 clocks. A request is taken into
registers of `clk_dsp` before it reaches a block RAM's address: that one may not move at its clock's edge even when the word
isn't used. `f2h_irq[2]`
(GIC 74) is the interrupt's level, and only with the mask bit (DSPMSK, 0x100) set in CSR; STAT bit 3 is before that mask. The
emulator sets it when it uses the interrupt (10).

**Counters**, in clocks of 90 MHz:

| | |
|---|---|
| 0 | reads (bursts) |
| 1 | sum of their latencies |
| 2 | clocks a command waited for the port |
| 3 | beats, both ways |
| 4 | busy clocks |
| 5 | clocks that it ran |
| 6 | busy clocks past the deadline |
| 7 | busy stretches that passed the deadline |
| 8 | the largest latency (12 bits, stays at 4,095) |
| 9 | the longest busy stretch (24 bits) |
| 16-31 | reads by latency, 16 clocks each; the last one takes all from 240 |

A latency runs from the clock the port takes the read to its first beat. When a second read is taken behind one that is still
sending, the wait for that one is in it. A wait before the port takes a command is in 2 and not in the latency.

Busy is what isn't idle, and idle is a loop on the mailboxes: two reads that found nothing within 32 clocks. A busy stretch so
ends up to 32 clocks late, and a program that waits in another way counts as busy all the time.

**ARAM** is 0x33000000-0x33FFFFFF. Nothing of the renderer's layout is there (COMMANDS.md 3.2). `clipper-dumpload --selftest`
uses 64 KB of it as scratch, so not while the emulator runs.

**Crossings**: requests by toggles with their payload held, levels through two flops. `clipper.sdc` bounds each way between
`clk` and `clk_dsp` with 10 ns.

## 10. The emulator

`--dsp fpga` (`src/gc/dsp/dsp_fpga.cpp`), next to `hle` (the default) and `lle`. It needs `--gx-backend clipper` with guest RAM in
the window (docs/de10/DE10.md 3.1), CAPS bit 0, and both `--dsp-rom` and `--dsp-coef`. If one is missing it says which, and HLE
stays. The ROM images are the user's files, loaded at every start; no bitstream holds them.

- **Mail, control**: the guest's accesses go to the registers.
- **Its interrupt** (`--fpga-irq async`, the board's default; docs/de10/DE10.md 3.2): `mem_wc.ko` writes 0x14C and sets a
  flag (an abi 2 or 3 module sends a signal, whose handler does). The emulation thread takes the flag, then reads STAT and the mail, then raises the guest's
  interrupt (`dsp_irq_poll`). It looks at the flag where it looks at the guest's interrupts: after every timeslice and event,
  when the guest enables interrupts, when it reads PI's INTSR, before an idle skip, and at the guest's mailbox and CSR accesses.
  Translated code isn't left early, so the longest wait is a timeslice, 16,384 guest cycles (34 us), and the block it ends in. A
  skip that began just before the signal goes on to the next event, never past the point below.
  - A look that finds STAT bit 3 up without the flag waits for it, normally a few us. If none comes within 5 ms
    it says so once in the log, takes the interrupt itself and polls for the rest of the run.
  - A mail without an interrupt sets no flag. The guest's own look finds it, and a guest that polls has the event within 50 us,
    so an idle skip of its loop is short. A HALT without one is seen at the guest's look or the next event.
- **Polled** (`--fpga-irq sync`, `--test`, an old module): an event reads STAT every 50 us of guest time while the DSP is busy
  and every 5 ms while it is idle (a kick makes it 50 us again), and raises the guest's interrupt.
- **Time**: the DSP runs in real time. A guest that is ahead of it waits while it is busy. With a program that never looks idle
  the emulator is held to real time. With interrupts the event isn't periodic: it comes 50 us of guest time after the first cycle
  at which the guest could have caught up with the DSP, i.e. later by what the DSP had more than the guest since its work
  began, 5 ms at most. So the guest is never more than about 50 us ahead, whatever it skips, and a slow guest has few events.
  Work given to a DSP that is found idle starts that count anew.
- **Loose** (`--dsp-sync loose`, the default but for `--test`, `--jit-lockstep`, `--frame-crc`; `strict` is the above): the guest's time goes on while
  the DSP works, until it is 2.5 ms ahead; then the event waits. An answer reaches the guest when it comes, up to that later in guest time.
  2.5 ms is half a sound frame. A guest that has something to run in the meantime doesn't wait for work that is done by then; one that only
  sleeps is at the bound at once and still waits for the rest of the work, so what loose saves depends on the game. It isn't enough for all
  (3's programs take up to 4.7 ms of 5), so at the start of each AI DMA buffer the lag is taken down to 0.

  The 2.5 ms are for the whole buffer, not for each answer: what the guest gives the DSP at an answer comes as late as the answer did. So the
  lag at each answer is taken off what is left for the rest of the buffer. When a program has more than one answer in a buffer, there is also
  no more than the buffer's length less the DSP's time in the busiest buffer of the last 256 to 512, less an eighth. A buffer with more answers than
  any of those is strict from there on, with the two after it, and so is the first after a reset. A program that begins to do more can so have one buffer late, once.
  While no buffer plays it is 2.5 ms for each 20 ms of guest time. Where the guest waits, and why:

  | Place | |
  |---|---|
  | 2.5 ms ahead, or what is left of it | waits until it is no more |
  | the first 50 us after a mail, a mail read, PIINT or a start | the lag doesn't grow, also while the DSP is at other work: a short answer is in time. After it the event comes at twice the time each, so an idle skip doesn't jump to the bound at once |
  | an AI DMA buffer's start | down to 0, before the guest's interrupt: the buffer's samples are mixed, and the next frame isn't given to a DSP still at the last one |
  | a start, a ucode's boot mails (0x80F3xxxx) | strict until its next interrupt: uploads by DMA from memory the guest reuses, handshakes with time outs |
  | RES, HALT, PIINT | down to 0 before it: they hit it in the middle of its work |
  | the guest polls: a mailbox twice without the answer, the CSR 16 times within 10 us each | the event comes within 50 us and waits for the answer, or down to 0. An idle skip of such a loop so goes no further |
  | a mail over one not taken | until it is taken, or down to 0: it would be lost |
  | the guest's ARAM DMA, its reads of what the DSP wrote | no wait: a mail, an interrupt or a new buffer tells it that memory is done, not the time |
  | its interrupt is up, the flag not yet | as strict, a few us |
- **Guest RAM**: before a mail or a start the caches are cleaned where the guest's own cache instructions said so, as for the
  renderer. The JIT doesn't see a DMA over code it has translated, only the guest's `icbi`.
- **ARAM** is mapped write combined. After a write by the emulator the buffers are drained, then ARAM is told the lines.
- **Log**: at exit, and every 4 seconds with `--dsp-stats`: interrupts taken, looks by the event and by the guest, waits.
- **The lag** at exit: how far the guest was ahead where an answer reached it, on average and at most, the most answers in a buffer, and the waits by place (number, ms).
- **Counters** are printed at exit, with `--dsp-stats` every 4 seconds too: reads, average and largest latency, the histogram,
  command waits, busy time, and the stretches past the deadline (the length of the guest's AI DMA buffer).

It is checked without a board: `ff_emu_sim` runs this file against the RTL behind the same registers and compares it with the
LLE core, also with a guest that is slower and faster than real time and at times only waits for the interrupt, polled
(`--pace`), with the interrupts (`--irq`, as signals `--sig`), with none ever coming (`--irq-lost`), and with `--loose`.
`dsp_fpga` in `ngc_unit` has a fake DSP that answers late, never, in bursts and several times a sound buffer, both ways. `nullGC_dspsim` and
`nullGC_ffsim` are the emulator linked to the RTL.

## 11. Open

- The latency next to a busy renderer on a board isn't recorded here yet: the numbers in 9's counters are
  what to look at first. Burnout 2's deadline fails somewhere above 100 clocks.
- The memory models of the benches give 42 to 97 clocks on average with both on it, up to 999. They say that nothing locks up
  and nothing is wrong, not how fast the real DDR3 is.
- For a console: which half of the DMA address counts when, what a DMA start during a DMA does, and undefined opcodes.
