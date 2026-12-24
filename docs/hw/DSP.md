# The audio DSP

What `src/gc/dsp/dsp_lle.cpp` and `dsp_exec.cpp` (`--dsp lle`) implement, and where each fact comes from. The core is meant as the reference for a hardware version, so what is not known is said.

Marks: **D** documented, **M** measured on a Wii's DSP with our own code, **A** assumed.

Sources of D: the community's *GameCube DSP User's Manual* (the document only), YAGCD chapter 5, the WiiBrew page Hardware/DSP, US patents 6,643,744 and 7,369,665. No emulator, library or SDK source was read. M: `hw-tests/wii/dsp_vec.py` (one instruction per case, random registers) and `hw-tests/wii/dsp_prog.py` (small ucodes), results in `tests/data/dsp_wii_ops.bin` and `hw-tests/wii/dsp_prog.txt`. A Wii in Wii mode was used. Its DSP runs at 121.5 MHz, its accelerator reads main memory in place of ARAM, and its bus differs, so DMA and accelerator *speeds* are a Wii's.

`dsp_prog.txt` is not one clean run. All groups were run in one go at the end, but in that run the accelerator misbehaved: in `raw` most first reads returned an older word (the `ACDRAW` note under Time), and from the group `ax` on every ACDSAMP read timed out until a power cycle. The rows of `raw` and `ax` that differed (23) and the ACDSAMP / ACDRAW rows of `time` (10) are therefore from the sessions before it, where the same programs ran through. They have not been repeated since. What hung the accelerator is not known.

## Memory (D)

Everything is addressed in 16 bit words.

| space | address | |
|---|---|---|
| instruction | 0x0000-0x0FFF | IRAM, written by DMA only, read by `ilrr` |
| | 0x8000-0x8FFF | IROM |
| data | 0x0000-0x0FFF | DRAM, keeps its contents over a reset (M) |
| | 0x1000-0x17FF | coefficient ROM |
| | 0xFF00-0xFFFF | hardware registers |

DRAM behaves as banks of 1K words. Two parallel loads (`'ld`, `'ldax`) from the same bank are one access: the second register gets the first one's word (M). A load and a store in the same bank are both done (M).

## Registers

`ar0-3` addresses, `ix0-3` steps, `wr0-3` buffer lengths - 1, `st0-3` stacks (call, data, loop end, loop count), `ax0/1` 32 bit, `ac0/1` 40 bit (h 8, m 16, l 16), `prod`, `cr` (8 bit page of `lrs`/`srs`), `sr` (D).

**Product**: h:m1:l + (m2 << 16), kept unresolved. After a multiply h is 0xFF and m1 + m2 carries out when the product is >= 0 (M). Which bits sit in m1 and which in m2 follows the multiplier's adder tree and is **not modelled**, only the sum is. It shows when a ucode reads `prod.m1` / `prod.m2` separately, and in the carry of `movp`, `addp` and their relatives after a `madd`.

**Status register**: 0 C, 1 O, 2 Z, 3 S, 4 AS (above s32), 5 TB (bits 31 and 30 equal), 6 LZ, 7 OS (sticky O), 9 IE, 11 EIE, 13 AM, 14 SXM, 15 SU (D). Bit 8 reads 0 (D).

- Adds: C is the carry. Subtracts: C is set when there is no borrow (D, M).
- With the product as an operand C and O are the exclusive or over the two or three additions. `subp` gives a borrow, the reverse of the other subtractions (M).
- The bit operations take Z and S from the 16 bit result, AS from the whole accumulator. C and O are 0 (M).
- Rounding (`clrl`, `movpz`, `mul..mvz`, `addpaxz`) is to the nearest, halves to even. `addpaxz` rounds the total. The rounding carry flips C (M).
- `sbset` / `sbclr` do not reach bit 13, only `m0` / `m2` do (M).
- SU changes only the `mulx` family: the .l operands become unsigned, .h stay signed. `mul`, `mulc`, `madd*`, `msub*` ignore it (M).
- SXM (40 bit mode): a load of ac.m sets l to 0 and extends the sign. A move or store of ac.m saturates (D, M).

**Shifts**: `lsrn` / `asrn` (0x02CA/CB) count to the right and to the left when negative. The register forms (`lsrnr`, `lsrnrx`, ..) count to the left and to the right when bit 6 is set (M).

**Circular buffers** (M): with m = `wr | 1` filled with ones below its top bit, a buffer is the *last* `wr` + 1 words of a block of m + 1. Up: if the low bits carry out of the block, `wr` + 1 is subtracted. Down: `wr` + 1 is added if the step leaves the block or ends below m - `wr`. `subarn` is `ar + ~ix + 1`, so a step of 0 counts as down.

## Parallel operations

Opcodes 0x3000 and up carry a second operation in their low 7 or 8 bits (D). It reads registers and memory before the main one writes. If both write the same accumulator: `'l` to ac.l or ac.m gives the OR of the two values. In 40 bit mode ac.m's load clears l and leaves h to the main operation. The mode is the one before the instruction, also for `set40'l` (M).

## Stacks, loops

Stacks are rings of 8, 4, 4, 4 values, the top included (M). One push too many or a pop of none raises exception 1. Only `bloop` writes st2 (M).

`bloop n, end` runs up to `end` (the address of the last *word*) n times, `loop n` repeats one instruction. Measured corners, modelled:

- `if` and `loop 0` skip one **word**. Before a two word instruction its second word is executed.
- A block of a single one word instruction is missed: it runs once and the loop stays on the stacks.
- A jump or call as the last instruction counts the turn but does not loop back.
- `loop` as the last instruction loops back, and the block's first instruction is repeated.

Measured, **not modelled** (no ucode seen does these): `loop` over a two word instruction; `end` on the first word of one; `if` false or `loop 0` at `end` itself; a `ret` or `jmpr` not taken right before `end`.

## Exceptions

Vector n is at 2n (D): 1 stack, 3 accelerator raw read at the end, 4 raw write, 5 sample read, 7 interrupt from the CPU. Entry pushes pc and sr, and clears no enable (M).

- 1 is not maskable, and is taken one instruction late (M).
- 3, 4, 5 need IE. If it is clear when they happen they are lost (M).
- 7 needs EIE (D). It stays pending (A). **Open**: a Wii left CSR bit 1 set and took nothing with bits 9, 10, 11, 14, 15 tried. The games' ucodes also set bits 8 and 12. Super Mario Sunshine depends on this interrupt.

## Time (M)

A cycle per instruction word, except: one word `jmpr`, `ret`, `rti`, `callr` 2, taken or not (a `ret` or `jmpr` not taken: A, their probes gave no time); two word jumps and calls 2 taken, 3 not; `ilrr` 3; `bloopi 0` 4; a skipped word 1. Memory and register accesses cost nothing extra, two loads and a multiply included. ACDSAMP is ready 4 cycles after the last read, an earlier read waits. ACDRAW does not wait: read right after its address was set it can return old data without stepping (seen in some runs, not modelled).

81 MHz (D) is 1/6 of the 486 MHz CPU clock.

## Hardware registers (0xFF00 +)

| | | |
|---|---|---|
| A0-AF | ADPCM coefficients, 8 pairs | D |
| C9 | DSCR: bit 0 to main memory, bit 1 IRAM, bit 2 busy | D |
| CB | DSBL: bytes, a multiple of 4, writing it starts the DMA | D |
| CD | DSPA: DSP address, even | D, M |
| CE CF | DSMAH DSMAL: main memory address | D |
| D1 | FORMAT, 6 bits | D, M |
| D3 | ACDRAW: raw access | D |
| D4-D9 | ACSA ACEA ACCA: start, end, current. ACCAH bit 15: write | D |
| DA | predictor and scale, 7 bits | M |
| DB DC | YN1 YN2 | D |
| DD | ACDSAMP: decoded sample | D |
| DE DF | GAIN, ACIN | D |
| EF | AMDM: ARAM DMA off. Kept, no effect | D |
| FB | DIRQ: bit 0 interrupts the CPU | D |
| FC FD | mailbox to the CPU. FC reads back as written, bit 15 while the mail waits | D, M |
| FE FF | mailbox from the CPU. Reading FF takes the mail, the value stays readable | D, M |

A mail to the CPU written over an unread one replaces it (M).

## DMA

Cycles, setup included (M, a Wii): about 8 + bytes / 4. The core moves the data at once and keeps the busy bit for that time (A: nothing sees the difference except code that reads the target before the end).

## Accelerator

Addresses count nibbles, bytes or words, as FORMAT says. After the end address comes the start address (D, M). FORMAT has to be set before ACCA: the scale is taken when ACCA is written (M, not modelled).

FORMAT bits 1:0 size (4, 8, 16 bit), 3:2 source (0 ADPCM, 1 ACIN, 2 PCM, 3 ACIN with stepping), 5:4 gain scale (D):

    x = nibble * 2^scale * 2048 + 1024      ADPCM
        sample * GAIN                       PCM, 4 and 8 bit samples unsigned (M)
        ACIN * GAIN
    y = (x + c1 * YN1 + c2 * YN2) >> 11, 0, 16  (gain scale 0, 1, 2)
    YN2 = YN1, YN1 = y                      in every format

- y saturates, except with gain scale 1, which keeps the low 16 bits. The gain scale applies to ADPCM too (M). Scale 3 leaves only the sign (M).
- ADPCM frames are 16 nibbles, the first two are predictor and scale. They are taken together with the sample before them (M). A header step past the end goes to the start with no exception (M).
- The unit is one sample ahead: a read returns the sample that is ready and starts the next with the registers as they are. Writing YN2 starts it (M).
- Reading the end address raises exception 5. From then on the last sample is returned until YN2 is written (M). The manual says 0. With source 3 it goes on (M).
- Size 3 is not understood: it read 0 and hardly stepped (M, not modelled).

## Boot

The CPU sets CSR bit 0 (reset), then clears HALT.

- **Bit 11 set**: the ROM's loader. It mails 0x8071FEED and takes pairs (0x80F3xxxx, value): A001 / A002 / C002 main memory address, bytes and IRAM address of the code, B001 / B002 / C001 the same for data, D001 the entry point, which starts it (D). `rom_boot()` does this natively. After it sr is 0x2060 and the product is a cleared one (M).
- **Bit 11 clear**: 1024 bytes from main memory 0x01000000 go to IRAM 0 and run from there (D). All six games come up this way.

## The ROMs

Neither ROM is in the tree. `--dsp-rom` and `--dsp-coef` take images from outside. Without them a call into the ROM is logged once per address and returns, which leaves out what the routine does, and table reads give 0. With `--dsp-rom` the ROM's own boot loader runs in place of `rom_boot()`.

The images are big endian words, all of each ROM. A **Wii's** have (M, read twice):

| | bytes | CRC32 |
|---|---|---|
| `--dsp-rom` | 8192 | 47DAAA65 |
| `--dsp-coef` | 4096 | D2777C90 |

Whether a GameCube's are the same is not verified.

The free replacement images that come with Dolphin work with both options too. Nothing of either is bundled here.

## In time with the CPU

The core runs on the emulation thread from a scheduler event, 128 DSP cycles at a time, up to the CPU's time. A backward jump that finds all registers as at its last turn, with no store or accelerator access between, is an idle loop: its turns are counted and skipped, up to the end of a DMA, or until the CPU mails, reads a mail, interrupts, resets or halts. Everything is deterministic.

## To measure

- Exception 7 on a Wii with sr bits 8 and 12 set (`dsp_prog.py int`, the programs are there), and all of it on a GameCube.
- DMA and accelerator speed, address masks and ARAM writes on a GameCube. A Wii has 14 bits in ACxAH and 13 in DSMAH where the documents give 11 and 10.
- The multiplier's split of m1 and m2.
- The two ROMs of a GameCube against the checksums above.
- Whether FORMAT's scale is latched on a GameCube too.

## Numbers for an FPGA core

60 seconds of guest time per game from power on, inputs through the first menus, `--dsp-stats`. Idle is the part of the DSP cycles spent in loops the core recognises as idle. The two rates count executed instructions, with and without the ones of idle loops that were run rather than skipped. DMA in is from main memory. The four games marked ROM ran with both ROM images. A buffer is one AI DMA buffer: its length is the deadline of the audio frame, and the load is work plus DMA waits against it.

| game | M instr/s | idle | busy M/s | IRAM words loaded / run | DMA in KB/s | DMA out KB/s | ARAM KB/s | buffer ms | average load | busiest: instructions | cycles + DMA waits | load |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Animal Crossing | 4.00 | 95.95% | 2.49 | 3328 / 1189 | 9840.3 | 138.9 | 1.8 | 17.5 | 7.1% | 82113 | 100744 + 44410 | 10.2% |
| Super Mario Sunshine | 15.96 | 78.51% | 15.41 | 3696 / 1724 | 1901.0 | 1353.3 | 184.6 | 17.5 | 22.5% | 657104 | 744159 + 33075 | 54.8% |
| Crazy Taxi (ROM) | 10.98 | 84.59% | 10.40 | 3312 / 786 | 4313.9 | 2713.8 | 34.5 | 5.0 | 16.6% | 62091 | 72909 + 4630 | 19.1% |
| Burnout 2 (ROM) | 17.27 | 76.52% | 16.58 | 3984 / 1027 | 4828.6 | 3252.6 | 481.2 | 5.0 | 25.2% | 358305 | 381102 + 5685 | 95.5% |
| Crash Bandicoot (ROM) | 5.61 | 91.49% | 5.04 | 3312 / 783 | 4313.9 | 2713.8 | 0.5 | 5.0 | 9.6% | 30307 | 39810 + 4585 | 11.0% |
| Rayman 3 (ROM) | 5.94 | 90.96% | 5.32 | 3984 / 532 | 4365.0 | 2819.3 | 0.0 | 5.0 | 10.7% | 27564 | 37963 + 5180 | 10.7% |

- **Burnout 2 decides the clock.** In its demo race about 31 looping 16 bit voices and one ADPCM voice play, and the 5 ms buffers of the last 5 seconds take 92% of the cycles there are at 81 MHz on average, 95.5% at most. With the original's cycle counts that is 77.4 MHz at least. A slower clock needs fewer cycles an instruction, or misses the deadline in this scene (A: nothing here shows how the game would react). The other games stay below 55%.
- These are the first minutes of six games. Races or levels with more voices were not measured.
- Instructions seen in the six games: `abs` `add` `addarn` `addax` `addaxl` `addi` `addis` `addp` `addpaxz` `addr` `andcf` `andf` `andi` `andr` `asl` `asr` `asr16` `asrnrx` `bloop` `bloopi` `call` `callr` `clr` `clr15` `clrp` `cmp` `cmpaxh` `cmpi` `cmpis` `dar` `dec` `decm` `halt` `iar` `if` `ilrr` `ilrri` `inc` `incm` `j` `jr` `loop` `loopi` `lr` `lri` `lris` `lrr` `lrrd` `lrri` `lrrn` `lrs` `lsl` `lsl16` `lsr` `lsr16` `lsrn` `lsrnr` `lsrnrx` `m0` `m2` `madd` `maddc` `movax` `movp` `movpz` `movr` `mrr` `mul` `mulac` `mulc` `mulcac` `mulcmv` `mulmv` `mulmvz` `mulx` `mulxac` `mulxmv` `neg` `nop` `not` `nx` `ori` `orr` `ret` `rti` `sbclr` `sbset` `set15` `set16` `set40` `si` `sr` `srr` `srrd` `srri` `srs` `sub` `subax` `subr` `tst` `tstaxh` `xori`.
- Parallel halves seen: `'l` `'ld` `'ldax` `'ln` `'ls` `'lsnm` `'mv` `'s` `'sl` `'slnm`.

## Sketch of an RTL core

- **Pipeline**: fetch, decode and register read, execute with memory, write back. The cycle rules above (a word a cycle, 2 for flow, 3 for a jump not taken) suggest a short pipeline like this. A Cyclone V needs care for 81 MHz: a 40 bit add behind a 16 x 16 multiply in one cycle is the critical path. The hardware avoids it by keeping the product as sum and carry, and so should the core.
- **Memories**: IRAM 8 KB and DRAM 8 KB in block RAM, about 7 M10K each. Two reads or a read and a write of DRAM a cycle fit a true dual port RAM, the bank rule means one port is enough for `'ld` in one bank. The ROMs' 8 KB + 4 KB more, loaded from the user's files.
- **Arithmetic**: one DSP block for the multiplier, a 40 bit adder with a third input for the product's carries, a 40 bit barrel shifter.
- **Address units**: two circular steps a cycle, each two adders and a compare.
- **Accelerator**: a decoder of its own with one multiplier used three times, there are 4 cycles a sample. It needs a small ARAM cache: ARAM would live in DDR3, and a burst per 32 bytes per voice covers the measured rates easily. The latency is what matters: a prefetch line per stream position, or stalling the DSP on a miss.
- **DMA**: a port to main memory in DDR3, bursts of 32 bytes. The rates above are a few MB/s.
- **Outside**: mailboxes, CSR and interrupts stay in a register block the ARM side sees. If the CPU is emulated on the ARM, mail round trips over the bridge are its cost, a few hundred to a few thousand a second.
- **Check**: `dsp_wii_ops.bin` as the instruction test bench, `dsp_prog.txt` for the rest, `--dsp-trace` for lock step against this core.
