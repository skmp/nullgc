# The AOT file, its loader and the ways back in: the contract

Written before the code, as what its two halves both build on, and kept up where it was built differently ("As built", **[done]**). **A** makes better code (inlining, unknown callers, hot code, the cold side entries, the allocators compared). **B** makes it run (the file, the loader, the dispatcher, C calls; nbench first, then 3D_sample5). It says what is between them; how each side does its own part is its own. [AOT.md](AOT.md) has the passes, [AOT-STAGES.md](AOT-STAGES.md) the IR's rules, `src/gc/aot/aot_nat.h` today's records.

- **[owner]**: decided, not open. **[here]**: decided while writing this; all of them are listed at the end. Everything else follows from the code as it is.
- "Loud stop": a message with the function, the pass or part, the node or address and the reason, exit code not 0. There are no silent fallbacks **[owner]**.
- Measured numbers are Crash with its final config, 2,872 native functions, 2,714,856 bytes of code. "Estimate" is one. When this was written nothing had run on a board.

## 1. The file

### 1.1 Name and place [owner]

`games/GameCube/aotcache/<gameid>-<dol>-<build>.ngcaot`, flat. `--aot-cache DIR` replaces that directory. Looked for next to the game first, then there. Configs are in `games/GameCube/aotconfig/` (`aotconfig/` next to the game, then the one next to the cache's directory): `<gameid>-<dol>.cfg`, else `<gameid>.cfg`. Homebrew without a disc has only the first form: `dol` is the id of all of it. A config may have a line `dol HASH` (the name's 16 digits or more): for another dol it is refused, loudly. The builder says which config it took.

| part | is |
|---|---|
| `gameid` | the disc's 6 characters, `dol` for homebrew without one. Anything but `A-Z a-z 0-9` becomes `_` |
| `dol` | the first 16 hex digits of the SHA-256 of the dol **[here: 16]**. The dol: header and all sections, up to the highest section's end, bss not |
| `build` | the first 16 of the SHA-256 of the *key text*: the lines `version:`, `flags:` and `config-sha256:` of the header as they stand there |

16 digits keep a name readable; the full ones in the header decide. Written as `<name>.<pid>.tmp` in the same directory, `fsync`, rename **[owner]**, `fsync` of the directory: a card pulled out leaves no half file under the real name. The next build removes `.tmp` files of its name whose process is gone. The builder reads its own file back with the loader's checks before the rename **[here]**.

**Version** [owner: a hash of the sources]: SHA-256 over the sorted list `path SPACE sha256(contents) LF` (cmake's strings hold no NUL, no path of ours has a space), made by `cmake/aot_version.cmake` at build time, in the PC's build and the MiSTer's, from:

- `src/gc/aot/` except the running side (`aot_run.cpp`, `aot_file.*`, `aot_sha.*`: a fix in the loader doesn't throw everybody's files away **[here]**) and what only prints or names (`aot_rep.cpp`, `aot_elf.cpp`)
- `src/gc/jit/` except `rt*.cpp`, `cpu_jit.*`, `x64*`, `lockstep.*`, `jit_prof.*`, `jit_dis.cpp`
- `src/gc/gx/xf/xk*` except the table and the check (`xk_run.cpp`, `xk_eval.cpp`), and what a vertex kernel in the file (1.5) has to agree with: `xc_one.h` (what a key's fields stand for, what is in the constants, how it is called), `xc_sel.h`, `xf.cpp`, `xf.h` (what those are decoded from), `xc.h`, `xc_pos.h`, `xc_lit.h`, `xc_tg.h`, `xc_rd.h`, `xf_fp.h` (today's kernels, the same bits), `src/gc/gx/setup/compact.h` (the packed vertex), `src/gc/gx/vtx/vtx.h`, `src/gc/gx/gx_regs.h`, with all they include
- `src/gc/gc_context.h` and every header it includes, `src/gc/mem/gpipe.h` (how far a run may write between two looks), `src/gc/cp/cp.h` and `src/gc/pi/pi.h` (the fifo's registers, the pipe's stub in the image has their bits), `src/gc/mem/mem.h` (what is RAM), `src/gc/gekko/`

Only `.cpp .h .def .inc` count, no README, no `.orig`. The two lists, in and out, are in the cmake file: a source in `aot/`, `jit/` or `gx/xf/` that is in neither stops the build. In doubt a file is in: too much costs a new build, too little a wrong file.

A CR before a LF is left out (a checkout on another system). What the two builds could still see differently is checked apart: section `CTX`. A change of a record's layout that only touches the running side's files changes `format:`, by hand.

### 1.2 The text at the start

```
ngcaot 1
game: GXXE01
title: ...
dol-sha256: <64 hex>
dol-bytes: 1234567
version: <64 hex>
flags: a32 fp=fast hptr=2 cycles=reduced irqregs=drop alias=off gx=relaxed fifo=gc trace=off
config-sha256: <64 hex>
binary-offset: 8192
binary-bytes: 4567890
binary-sha256: <64 hex>
module: main
functions: 2872
built: 2026-12-27T10:00:00Z
config: 17
| assume pipe_words on
| ...
end
```

- ASCII, LF, no tabs: any other byte of the title or the config is written as `\xNN`, a tab as a space, a CR at a line's end left out. `name: value`, each name once, in this order; a reader skips names it doesn't know. `config: N`, then N lines with `| ` in front: the config's lines. Then `end`, then LFs up to `binary-offset`, a multiple of 4096. A script does `sed '/^end$/q'`.
- `config-sha256` is of these lines (as written here, without the `| `) with comments, empty lines and spaces at the ends taken away **[here]**: a comment doesn't need a new build. No config: the hash of nothing.
- `flags`: everything outside the config that the code depends on, one function `aot_flags_text()` for builder (`aot_board_config`) and loader. An option of nullGC that isn't what the flags say is a reason to refuse. `fp` is `--fp`'s tier, `fast`, `safe` or `exact`: `--aot-build` takes it from `--fp` too (default `fast`), and a file is good for its own only. `hptr` is `jit_hptr`, `alias` `jit_alias`, `gx` `--gx-sync` (inline is strict). Regions, the idle skip and the code checks are the JIT's own, the AOT's code is the same with any. The 2 GB window (`rt_fm_on`) is no option but what the host can do: `aot_start` asks.
- `built` and `title` are for people, in no hash. All else is the same bytes for the same input.
- The size is bound: the text is 1 MB at most. The builder stops loudly over that, for the loader it isn't one of ours.

### 1.3 The binary part

Little endian, everything 4 byte aligned, no pointers. A big endian host refuses (the code is A32).

```
struct af_head  { char id[4]; u32 format; u32 nsect; u32 crc; };            //"NAOT" , 6 (AF_FORMAT) , crc32 of the section table
struct af_sect  { char id[4]; u32 ofs, bytes, count, esize, crc; };         //ofs from af_head , crc32 of its bytes
```

Sections in the table's order, each start a multiple of 32, the space between is 0. An id the loader doesn't know: refused if its first letter is a capital, else skipped. `esize` that isn't what the loader has: refused. Whole ranges are checked before anything is used: `ofs + bytes` in the file, `count * esize == bytes`, and each record's own indices.

| id | record | esize | what |
|---|---|---|---|
| `INFO` | `af_info` | 64 | sizes, the stubs' places, below; `fault` 0: none |
| `CTX ` | u32 | 4 | `sizeof(gc_context)`, then the offset of each field in `an_ctx_fields[]`: the running build has the same list and compares |
| `TEXT` | `af_text` | 16 | the guest code the AOT stands for: `{ u32 lo, bytes, crc, fn }`, one for each run of guest blocks a function has, `fn` its line in `FUNC`; for 7 |
| `CODE` | bytes | 1 | the image: hot code, stubs, jump tables, then the pieces (2.3). Up to `INFO.cold` it goes to a 32 byte aligned address at the start |
| `RELO` | `af_rel` | 8 | 2.2 |
| `CNAM` | chars | 1 | C function names, each with a NUL; a relocation has the offset |
| `FUNC` | `af_fn` | 32 | sorted by `at` |
| `SITE` | `af_site` | 12 | exit records, sorted by `at` |
| `CYCL` | `af_cyc` | 4 | `{ s16 rem; u16 n; }`, the pairs sites have |
| `MAPS` | u32 | 4 | value maps, equal ones once |
| `HSAV` | `af_hs` | 4 | guest saves of the functions: `{ s16 at; u8 slot, 0; }` |
| `HSTA` | `af_hst` | 20 | `{ u32 own[2], open[2]; s32 sp; }` (low word first), equal ones once |
| `ENTR` | `af_ent` | 8 | sorted by `gpc`, the ways in |
| `FAUL` | bytes | 1 | fault records, a stream a function |
| `LEFT` | `af_left` | 8 | `{ u32 pc; u32 why; }`, functions left to the JIT on purpose, `why` an offset in `CNAM` |
| `WAIT` | `af_wait` | 8 | `{ u32 at; u32 pc; }`, the pieces of the cold area, sorted by `at`, each up to the next one or the end (2.3) |
| `VERT` | bytes | 1 | vertex kernels, 1.5; always there, without a `vertex` line in the config an `xkf_head` with 0 types |
| `ordr` | u32 | 4 | the order the functions were laid in and why; for tools. Not written yet, skipped by the loader |

CRCs beside the SHA-256: the SHA is checked over all once a load (a few tens of ms, a guess), the CRC says *which* part is bad. The records are fixed sizes and stay in memory as read: no parsing, no second copy.

```
struct af_info
{
	u32 image;      //bytes of CODE
	u32 cold;       //what is loaded at the start ends here , WAIT's pieces begin (32 byte aligned)
	u32 enter, back, leave, calli;   //stubs , offsets in the image
	u32 text_lo, text_n;             //the table for calls by pointer covers [lo , lo + 4 n)
	u32 entry;      //the dol's entry pc
	u32 room;       //host stack bytes the frames may take
	u32 mtag;       //the mode the code is for (MT_QID left out)
	u32 module;     //0 main
	u32 fault;      //a stub : where the handler sends a fault (4)
	u32 miss;       //.. : what the table for calls by pointer has where no function is
	u32 go;         //.. : to guest address r12 w/ everything in the context (ANT_GO)
	u32 as;         //AFI_CODE 1 : code_complete , AFI_OBS 2 : as_observed too (AOT.md)
};
struct af_fn
{
	u32 at, len;    //its hot code
	u32 cat, clen;  //its cold code , in the cold area or right behind the hot code
	u32 pc;         //AOT_NONE : a stub between conventions (a frame of r11 , lr)
	u16 g;          //host gprs the frame saves
	u8 d0, nd;      //.. d registers
	u16 slots;      //.. 8 byte slots below them
	u8 spl, pfl;    //where the spill slots and the pins' flags are , in slots from sp
	u16 hs0;        //its part of HSAV
	u8 nhs;
	u8 fl;          //AFF_VAR a variant , AFF_NOSP , AFF_THUNK , AFF_TOLD its convention brings the lr , AFF_SIDE a side block (pc : the guest's it begins at)
};
struct af_site
{
	u32 a;          //at / 4 : 24 | kind : 4 | fr : 4
	u32 b;          //gpc / 4 : 24 (from 0x80000000) | x : 8
	u32 c;          //map : 20 (index in MAPS + 1 , 0 none) | cyc : 12 (index in CYCL)
};
struct af_ent
{
	u32 gpc;
	u32 a;          //at / 4 : 24 | AFE_* : 8
};
```

- **Why the fields fit**: 24 bits of words are 64 MB of code and all of RAM. The largest image seen in a retail game is about 10.7 MB. 14,540 distinct maps of 32,052 sites in Crash are about 0.15 M words of the 1 M. The builder checks each field and stops loudly when one doesn't fit; it never cuts one off.
- A site's function isn't in it: `FUNC` is searched by `at - 4`, the `bl` (`at` may be behind the function's last word) (hot, then the functions' cold ranges, sorted by the loader into one list of ranges).
- `x`: `ANS_IND` the register with the target; else 0. The guest's address is 0 where nobody goes by it: `NPC`, `IND`, a stub between conventions, a burst (`GPB`) that belongs to no instruction.
- **A map** is a header word `n : 8 | hst : 24` (HSTA index + 1, 0 none) and n words: entries `kind : 4 | slot : 12 | loc : 16`; some have a second word or a third, **n counts these too**. n is 0 when there is only an `hst`. That is `sm_ent` packed, the meaning is `an_store`'s: read all, then write all, the compares last. A map longer than 255 words: loud stop.

| kind | | second word |
|---|---|---|
| 0 `REG` 1 `SPILL` 2 `WORD` 3 `F32` 11 `CTX` 12 `RET` | as in `hreg.h` | none |
| 4 `KD` | | a constant that has more than 32 bits, a double's: two words, the low one first. (`HOME`'s number in `hreg.h`, that one is for the validator and never in the file) |
| 5 `CMP` | | b: the constant or the slot's number, as `loc` says. **Today it is in the upper half of the entry behind (`sm_slot`), not in the lower one as all others** |
| 6 `K` 8 `ADD` | | the value, the addend |
| 7 `HPTR` 9 `CMPS` 10 `CMPU` | | the key, b; 0 and unused when `loc` names a register for it |

  A register's byte in `WORD F32 HPTR CMPS CMPU` may be a spill slot, 0 to 94 (`sm_sp`, `sm_spn` in `hreg.h`: classes 5 to 7, but `HR_NONE`). `SPILL` has the plain number, 0 to 254.

  Kinds and slots (`S_*`, `S_GP`, `S_MEM` + slot) are the format's numbers: constants in `aot_file.h`, each with a `static_assert` that the enums have the same.
- Counted for Crash: `SITE` 385 kB, `MAPS` 590 kB at most, `FUNC` 92 kB, `ENTR` 137 kB. `FAUL` see 4.
- **How they are found**: a site by its return address, binary search (15 steps; only when code is left). An entry by its pc through a hash the loader makes from `ENTR` (6.1).

### 1.4 Room for later

- **Side files** for code from disc: the same format, `module: <name>`, `INFO.module` not 0, name `<gameid>-<sha of the module>-<build>.ngcaot`. `TEXT.lo`, `gpc` and `FUNC.pc` are then offsets in the module, and `RELO` gets kinds for guest addresses (16 and up are kept). The loader of now refuses `module` not `main`.
- **An order by profile** [owner: the format must allow it]: `FUNC` has two ranges, nothing says a function's parts are neighbours, and nobody but `ordr` knows the order. Today `cat = at + len`: a function's own cold tail (4 kB in all of nbench) lies behind its hot code and is loaded with it. The area behind `INFO.cold` is for the ways in alone.
- **Function entries are 32 byte aligned** [owner], the fill is `udf`: the A9's line, and a stray branch stops. Entry code, side blocks and stubs are 4 byte aligned. Loop heads aren't aligned: on a Pi 4 nbench's mean was the same or worse with them at 8, 16 or 32 bytes (the `nop`s lie in the outer loop, one test lost up to a quarter); not measured on an A9.

### 1.5 Vertex kernels: the section `VERT` [owner: a section of their own]

The GX thread's kernels ([VERTEX-KERNELS.md](VERTEX-KERNELS.md)) for the types the config names, a line `vertex NAME` each. The lines count for `config-sha256` like any other, one version and one build id hold for the whole file: no part of a file is ever made alone.

```
struct xkf_head { char id[4]; u32 n, npc, code; };                          //"XKRN" , types , xk_pcs , bytes of code
struct xkf_rec  { xk_key key; u32 at, len, pc; u16 np, kb; s32 cyc; u16 ins, spills; u32 sum; };   //192 , in the config's order
xk_pc[npc]                                                                  //each one's constants : piece , number , place in the block
0 up to 64 , code                                                           //each kernel 64 aligned
```

- Written and read by `xk_file.cpp`; `aot_file.cpp` carries the bytes, has the section's CRC and compares each type with its `vertex` line in the text: a kernel for a type that isn't the config's is damage. The structs are in `xk.h`.
- **Place independent**: no address and no relocation is in a kernel, all it reads comes by its arguments. What lies at an address (arrays, matrices) is in the constants, filled at run time.
- **`len` 0**: there can't be a kernel for this type yet. The builder names and counts it, the file is made (exit code as without it), at run time it is drawn by today's kernels and named in the log; nobody tries again.
- **`sum`**: FNV-1a of the record (`sum` 0), its `xk_pc` and its code: a kernel under another's key is seen.
- **Checked** by `xk_file_check`: by the builder and the loader with the other sections, and again when it goes into the table. Sizes, every place, padding, `xk_bad`, no key twice, the constants are `xk_consts`' of the key, `sum`. What the code *does* was checked when it was made: `xk_back` replays each kernel against its nir and stops the build. A section that isn't right stops the start, with AOT Code off too.
- **At load** all of the code goes to the front of the vertex kernels' own region (`xk_run.cpp`, 1 MB, rwx), not to the TCB, in `xk_init`: `xk_file_use(p, n)` before `gc_init`, the module stays until after `gc_term`. The table has them before the first draw. 192 types and 768 KB at most, the rest is for those made at run time; more stops the build.
- **The search** is `xk_par_file`, 0.2 to 1.3 s a type on a PC, 14 times as long on the MiSTer: 3.4 s for a position kernel, 17.9 for 3 lights, some 9 the mean of 21 types (from their time on a PC). It is a stage of its own, `vertex kernels`, before `code`: what it needs is gone again before the build takes the most.
- **With `--aot off`** a file is looked for too (when there are kernels at all: 32-bit ARM, `--gx-kernels on`), and only `VERT` is used. `flags:` isn't compared then, a kernel depends on none of them. None of the CPU's code is read, checked or run: nullGC reads the text, the section table and `VERT`. The line at the start says so, with the file's name:

```
aot: off : the cpu's code in the file isn't used , only its vertex kernels , 23 types : /media/fat/games/GameCube/aotcache/GXXE01-..ngcaot
aot: off : no file for GXXE01 w/ vertex kernels fits , they are made while it runs (1 don't , the first : GXXE01-..ngcaot : another config ..)
```

  None fits: the second line, no error. One that fits by its text and is damaged (its text's end, size, section table, `VERT`): loud stop, exit code 3; damage in another section isn't seen. More than one fits in one directory: loud stop as with `on`, unless their `VERT` is the same bytes (a file for each `--fp`), then the first by name. A config that can't be read stops too.

  `flags:` still says which one goes first: a file `--aot on` would take, in either directory, before one for another `--fp`, and then neither a damaged one for another `--fp` nor other kernels in it are a reason to stop. So what starts with `on` starts with `off`.
- **`--aot-kernels off`**: no file's kernels are used, with `--aot on` neither (the CPU's code is), and with `--aot off` nobody looks for one. To compare, and to look for a bug.
- **At the end** the log says how many vertices went through the file's kernels, and has a line `vertex NAME` for each type the file didn't have, those included that weren't done yet.

## 2. The image and what is patched in it

### 2.1 Where it goes [owner: its own area in the TCB]

`[aot_lo, aot_hi)` right behind the TCB's stubs, 32 byte aligned, then the JIT's part. `rt.base` is where the JIT's allocator starts and what `rt_flush` traps from; with AOT off it is `stub_end`, as today. In front and not at the end: the area's place doesn't depend on its size, and JIT code reaches it with `b`. Less than 8 MB left for the JIT: refused, with the sizes **[here: 8 MB]**. The largest retail game seen has about 10.7 MB of code today and with the ways in some 16 MB (estimate, from Crash's share) of 24, so about 8 are left: the first thing to look at when such a game is built.

Loading: read, check, copy what is in front of `INFO.cold`, relocate it, make the veneers, build the tables, `__builtin___clear_cache` over it. Behind that is room for the pieces (2.3): what all of them take, if the JIT keeps its 8 MB; `--aot-side-room` (KB) says less. Without the option at least 1 MB, or enough for all, has to be there, else it doesn't start. Behind that are the stubs of accesses that aren't RAM (4.1, 256 KB).

### 2.2 Relocations

`af_rel { u32 at; u32 k; }`, `k = kind : 8 | v : 24`, sorted by `at`.

| kind | at | |
|---|---|---|
| 1 `AFR_CALL` | a `bl` or `b`, any condition | to the C function `CNAM + v` |
| 2 `AFR_WORD` | a word of a jump table | it has an offset in the image; the image's address is added |
| 3 `AFR_MOV` | a `movw` and the `movt` of the same register right behind it | the same for the pair, v 0 |
| 4 `AFR_TAB` | two `add` or `sub` with an immediate, one right behind the other | bits 20-27 and 28-31 of the address of the table for calls by pointer (6.1), v 0 |
| 5 `AFR_POOL` | v words of constants in a piece (2.3) | nothing to do, and no code |

- Everything between functions, stubs, entries and tables is resolved by the builder: `b` and `bl` are relative. Crash: 13,078 calls and 23,104 branches to stubs need nothing at load; 16 tables with 1,346 words do.
- The emulator's stubs (`an_link`'s: enter, back, leave, calli, late, look, fault) are **in the image [here]**: they are made by the same generator, so they can't be of another version, and only their calls of C are patched.
- Until it is linked a call of C is `ANB_CALL | number` (`ACF_*`) with an `an_reloc` of `AFR_CALL` for it. A module that runs in the process that made it (tests, `an_run`) goes the file's way: `an_pack`, `aot_start`.
- **C functions by name**: `an_cfn[]` in `aot_cfn.def`, one list for builder and loader: name, address, class (3). A name that isn't there: refused.
- A C function that is out of `bl`'s reach (32 MB) or is Thumb: a veneer (`movw ip ; movt ip ; bx ip`) behind what is loaded at the start, one for each function in `RELO`, used or not, made at load. `ip` and the flags are lost at each C call anyway.

### 2.3 The pieces: loaded on their first use [owner]

The ways in (5) are nearly half of the image and hardly any is ever used. They are made and checked on the PC with the rest and are in `CODE`, linked where they stand there, but the loader leaves them in the file's memory.

| | image | loaded at the start | pieces | their bytes |
|---|---|---|---|---|
| nbench-gc | 875,260 | 454,816 (52.0 %) | 3,154 | 420,444 |
| nbenchf-gc | 842,136 | 453,280 (53.8 %) | 3,226 | 388,856 |
| 3D_sample5 | 6,994,588 | 3,965,760 (56.7 %) | 24,271 | 3,028,828 |
| Crash | 6,555,656 | 3,151,584 (48.1 %) | 22,925 | 3,404,072 |

- **A piece is one way in**: the code of one joined place, or one side block. Half of them have less than 70 to 140 bytes. All of a function's ways in together would be 350 to 460 bytes in the middle but 73 to 147 kB at most, for one place in them.
- **`WAIT.pc`** is the guest address whose line in `ENTR` has this `at`. 0: nobody comes to it from the dispatcher (the side block a place's failed tests go to when the place is joined, a jump from a side block to a standard entry). Such a piece comes along with the one that goes to it: by the dispatcher its test would only fail again.
- **What a piece may do**: `b` and `bl` to what is loaded at the start, `b` to where another piece begins, C functions and addresses by `RELO`. It never asks where it is, but for constants of its own (`ldr` and `vldr` off pc). Those are named in `RELO`, kind 5 `AFR_POOL`, v words: nobody may take one for a branch. Nothing in front of `INFO.cold` goes to a piece, no jump table and no pointer has one. `aot_a32_image.cpp` checks that on the linked image by the decoder. The loader checks it again by the words: the pieces (`WAIT n isn't right`), the tables' words (`RELO`), each `b` and `bl` in front of `INFO.cold` (`CODE +N goes to a piece`; a constant that code loads off pc isn't one). It doesn't ask what a `movw`, `movt` pair there makes: a switch's is its table's address less the lowest number, that may be any.
- **The first use** (`bring` in `aot_run.cpp`, `aot_pcs_get`): the dispatcher finds the line, nothing is there. The piece, and those with `pc` 0 it goes to, are copied behind the last one, relocated, their branches made to fit where they are now, the caches told for that range, the line and `ANT_GO`'s table get the address. The next time it is like any other way in.
- **A branch to a piece that isn't there** goes to 12 bytes behind the new code, one for each such target: its guest address to ip, `b` to `ANT_GO` (`INFO.go`). Where one piece goes to another everything is in the context, just as where a side block goes to code that isn't its own. `ANT_GO` finds no word in its table and leaves to the dispatcher, and that loads it. Then all branches that waited for this piece go to it directly.
- **Where it is and what it is**: every record (`FUNC`, `SITE`, `FAUL`, `ENTR`) has the offset in the file's image. `aot_pcs_was` makes that of an address in memory, `aot_pcs_now` goes back. A return address is asked with `- 4`: what is behind a piece's last call is another piece.
- **No room**: said with the sizes and with what all of them need, the run ends, exit code 3. Never the JIT instead.
- **Printed at the end**: bytes loaded at the start, side entries that were used, pieces and bytes loaded for them, room used, time for each, the longest, in all.
- Measured on a Pi 4 (nbench, no picture): 75 and 93 first uses, 8.0 and 11.3 kB of pieces, 5 to 6.5 us each, 52 us the longest, 0.4 to 0.6 ms in all; the program's time is the same as with everything loaded at the start.
  3D_sample5, 3000 fields: 385 first uses, 52 kB, 5.7 us each, 116 us the longest, 2.2 ms in all.
- **It saves room, not time at the start**: 3D_sample5 up to its first instruction is 452 ms, with everything loaded it was 443. What isn't copied is still read, hashed and checked, its branches too.

## 3. Calls of C [owner: no call records]

The code puts the operands in registers, passes the guest pc and the remaining cycles and does `bl` to the exact function. What the callee needs isn't looked up. An exit record stays for those that may leave: only the way out reads it.

| class | in | out | may |
|---|---|---|---|
| `P` pure | r0-r2, d0-d1, as the C function's own types | r0 / r0:r1 / d0 | nothing else: no time, no context, no exception |
| `X` context | the same | the same | reads and writes the context slots its effect record names |
| `S` | | | only the stubs call it |
| `T` time | r0, r1 operands; **r2 the guest pc; r3 the cycles left at that instruction**: r10 + the site's `rem` | r0 the value, **r1 the cycles left then, or 0x80000000: leave** | mmio, events, exceptions, a mode change |

- `T` in code: `add r3, r10, #rem ; movw / movt r2 ; bl f ; cmp r1, #0x80000000 ; bleq leave ; sub r10, r1, #rem`, an `ANS_INTERP` record for the `bleq`. An op that can't leave (`nir_leaves`) has neither the compare nor a record; its function stops the emulator if it was an exception all the same.
- `f` sets `scyc = dcref - r3`, `pc`, `npc`, does its work, then sees whether it leaves (an exception, another mode, `npc` isn't the next instruction). No: it answers `clk_out(0)`. `dcref` is `aot_run.cpp`'s, set at each way in and by `clk_out`.
- **Leave: the clock is the context's.** `f` has written `scyc` with all that is charged, the instruction's own cycle too (`raised()` adds it today), and `npc`, and has not called `clk_out`. For `ANS_INTERP` `leave` takes both as they are and never looks at r10, which is old there.
- The slow ways of fp rows are the ops' own evals, `ev_<op>(u64* r, const u64* a, u32 aux)`, called with pointers to the stack: `P` or `X`, no clock. Wider values need no words in the context.
- An op's function is `aotc_<op>`; where a second operand is `aux` the table says so. An op that may become a call and has no line in the table stops the build.
- One instruction by the interpreter: `aotc_int_<name>(insn, 0, pc, left)`, one a guest op, the `cpu_op_table` one with the clock around it. The decode is done at build.
- AAPCS: r4-r11, d8-d15 are kept, all else is lost. The allocator has it so already (`HF_*` of these rows), but not for calls out of a cold tail that keep every register (`al4`, `an_c_all`): those have a stub in front of and behind the call that save and bring back the rest (`ANT_KEEP`, `ANT_KEPT`), and leave behind it, so their maps hold. `al4g` puts its bytes on `gp_fill` first (`ty` today); `fr` bit 4 (C sees f0-f13) goes, `X` and `T` functions that look at them have it in their effect record, so the values are stored before.
- `aot_late()` before C that reads floats: the generated code calls the `late` stub first, only where a late one can be there (`aot_late.cpp` knows).
- `ANS_EV`, `ANS_EVALL` are gone from the file. Site kinds are: 0 `CALL`, 1 `TIME`, 2 `BACK`, 3 `EXIT`, 4 `NPC`, 5 `IND`, 6 `INTERP`, 7 `GPB`. `ANS_GPM` (a tested run that isn't to the pipe) can't be done today either: loud stop. Crash has none.

**In the context** [owner: `gmem_fast`]: unused words of the `spr` array, as `AN_SP_LIM` and `AN_LATE` are **[here]**. A new field would move the others and with them the JIT's output, which has to be main's with `NGC_AOT=OFF`.

| word | |
|---|---|
| `spr[2]` | host stack limit (is there) |
| `spr[3]` | `gmem_fast`, a copy: `gmem.cpp` writes both, atomic; the cpu's reset clears the sprs, so it is written again behind that (`gmem_fast_ctx`) |
| `spr[32..39]` | late marks (is there) |
| `spr[56]` | `AN_SEVENT`: 1, `sched_free` is an event's time, the stub may end a slice there; 0, it is that of something C looks at behind a slice. By `own_slices` |
| `spr[57..58]` | `aot_dcref`, a u64 |
| `spr[59]` | `AN_SLICES`: slices the stub `ANT_TIME` booked by itself, a count |
| `spr[60]` | `AN_QUIET`: 1, no other thread and no device has something for the guest's interrupts. 1 by `gx_poll_irq` before it looks, 0 by who has something, behind it (`an_busy`; `mem_wc.ko` in its interrupt). A new source of interrupts from another thread that isn't in `pi.intsr` at once has to call it |
| `spr[61]` | where `gmem_code` is, for the burst's stub |
| `spr[62]` | `AN_WANT`: 1, another thread wants the cpu loop for something that is no interrupt: `gc_stop`, code written to (`gmem_dirty_pages`). By `an_want`; `an_c` puts it back to 0 before it looks for both |
| `spr[63..66]` | the clock for `mftb` and `mfdec` without C, by `aot_clk_out`: how far `aot_dcref` is from a whole tick, the decrementer and the time base at that tick. Who sets `aot_dcref` in another way has to write them too; `ANT_TIME` does, only the first changes |
| `spr[67..68]`, `spr[69..70]` | `sched_free` and `sched_slice` (`gc/sched.h`), u64s, in every build. `sched_break` puts 0 in `sched_free`: at the last cycle of a slice `snext` alone looks like the slice's end |
| `spr[40..55]` | side blocks' spill area, 8 doubles (5.4). Past `vldr`'s reach (1160 and up, it has 1020): `add ip, r11, #1152`, then `[ip, #8 + 8 k]` |

**divw / divwu**: `vcvt.f64 ; vcvt.f64 ; vdiv.f64 ; vcvt`, exact for every pair of 32 bit numbers. x / 0 and 0x80000000 / -1 give what the instructions give; `assume div_defined` leaves that out (first on by default [owner]; off since a game was found that divides by 0). A signed quotient may be made in ip, and the rows have `HF_ECLOB`: an operand may be in ip otherwise.

**The slice's end** (`slice_end` in `aot_ccall.cpp`): every look at the time (`ANS_TIME`) calls `ANT_TIME`, but for an idle loop's head, which goes to `ANT_C`: the JIT skips the loop at each slice. The scheduler has the slice apart from its events: `sched_next` is the smaller of the first event and `sched_slice`, `sched_free` how far slices may go without an event. The stub

1. saves r0-r9 and the flags, at their places in the frame `an_c` gets, no VFP register;
2. finds what the site has charged, `n`, in the instruction in front of its return address (`subs r10, r10, #n`, or the push of a cold tail and the `subs` in front of its way back). `an_link` refuses the module where that isn't what the site's record says (`an_charged`);
3. was there time, less than was charged: back. That was a whole trip to C, for most slices one more;
4. the slice is over, `snext == sslice`, `AN_WANT` is 0, with `msr[ee]` on `AN_QUIET` 1 and `intsr & intmr` 0 (off: `an_c` asks nobody either): it writes `scyc`, `snext`, `sslice`, `aot_dcref`, `AN_TCYC`, counts, and gives r10 the new slice less `n`, as `sched_run_due` and `aot_clk_out` would. An event before the next slice's end (`sched_free`, `AN_SEVENT` 1) cuts it: `snext` is the event's cycle then, `sslice` stays the slice's, so the next look is C's. With the pipe in the ring (`gp_lim`, `gpipe.h`) and full bursts in it nobody has been told of, it tells of them first, by the code of `ANT_GPB`: a program that draws has some at nearly each slice's end. `gp_fill` may be old there, the code can have the position in a register: what is before it is written, so it is some of them. None by `gp_fill`, or what `ANT_GPB` leaves to C: C, which knows the register and leaves the ring. So bursts wait for one slice more at most than by C, and only where the code holds the position;
5. brings r0-r9 and the flags back. Else it saves the rest of the core registers and goes on in `ANT_C`, which saves the VFP ones, calls `an_c` and brings all of them back.

`own_slices` (`aot_run.cpp`) takes off `sched_free` what C does at a slice's end besides: the next look at the sound, the end of `--max-cycles`; with `--time-rec audio`, `--gx-wait` and without `--gx-sync relaxed` it is 0, each slice goes to C.

**Stubs without C** (`aot_ccall.cpp`): `ANT_GPB`, a full burst in the ring, the JIT's own code (`rt_a32_gpb`), else `ANT_C`; `ANT_EE`, `mtmsr` that lets interrupts in when none waits. Both read `pi_state` and `gx_shared` at the board's offsets: `static_assert`s hold them on every host that builds files.

## 4. Accesses that aren't RAM

An access of native code has no test where it may be RAM, so any may fault: mmio, the pipe, the unmapped half. A record for each, or the emulator is gone.

**What isn't in a record**: which registers, how wide, what distance. The handler decodes the A32 instruction at the fault, it is one of a dozen forms (`ldr str ldrb strb ldrh ldrsh strh ldrd strd vldr vstr vld1`). The guest address needs only the host address A it reaches and its width n, for every form, because RAM lies downwards: `ea = mem_base + 4 - A - n`, with the bit a mask dropped put back as `hp_ea` does.

**What is**: a stream for each function, `FAUL` starts with `count` = functions + 1 words, the offsets, as `FUNC` goes. Then for each access, in the order of `at`:

```
v(at delta in words)  z(gpc delta in words)  v(z(rem) << 1 | more)
if more : u8 the pipe position's register : 4 | POS 0x10 | GO 0x20 | ORD 0x40 | SAID 0x80 ; [GO : u8 go] [ORD : 4 bytes , an_flt.ord : 4 bits for each word] [SAID : u8 1 the config , 2 moved]
```

`go`: bytes the run has already put behind the position (`rt_fm.go`, the access row's own bits); `gp_fill` is `r11 - position + go` for the slow access. Left out it is 0. It is there without `POS` too (`a32_mem`'s runs, with `pipe` off: `gp_mid_in` / `_out`).

`SAID`: this has to be RAM, a fault there stops the run (`aot_said_ram`), exit code 3, and never becomes a stub. 1: the config says so (`access ADDR ram`, `fn X fastmem`), the line that is wrong is printed. 2: an assumption (`float_ram`, `ptr_ram`), the access is made at another place than the guest's or once for two; what is printed is the line to paste: `the config needs : access ADDR mixed`. Any other value: the file is damaged. (Format 1 had no such byte.)

`v`: 7 bits a byte, low first; `z`: signed as unsigned. The first deltas are from the function's `at` and `pc`. Mostly 3 bytes; Crash has 115,000 at most (the rows' instructions, some need two), so 350 kB at most (estimate). A table of 12 byte records would be 1.4 MB. A fault reads one stream from its start: microseconds, beside a signal.

- **The way**: `rt_fault.cpp`'s handler, pc in `[aot_lo, aot_hi)` -> `aot_fault_at(pc)` (table lookups only, signal safe) -> pc = `INFO.fault`, the fault's pc in a global -> `aot_c_fault(frame)`: clock by `rem`, `pc`/`npc`, the pipe's position given back (`gp_hold_in` / `_out`) if there is one, the access by the emulator's slow path, the result into the register, r10 made again, a stub for the next time (4.1), on behind the instruction. No record there: loud stop with pc and address.
- **The stub is the AOT's own**, in the image, B's code. The JIT's `s_fmslow` saves into the JIT's frame above sp (`[sp, #RT_SAVE_OFS]`); here that is the function's own frame and its callers'. This one makes room below sp first, saves r0-r12, lr, the flags, `fpscr`, d0-d31 there, calls C, restores all and goes on at pc + 4 by a `pop {pc}`.
- `--aot-count FILE` writes all places that met something else than RAM as lines for the config (`access ADDR mmio ..`), which make C calls of them (`iord*`, `iowr*`, `accis` in `aot_cfn.def`).
- **Stores that test instead** (`aot_prog.gst`, `aot_gst_hints`): where the pointer was loaded from a word of initialised data that holds the pipe's address when the program starts (`pipe_maybe`), and `pipe_words` isn't assumed, each store by it is an `a32_gst*`: the address is compared, the pipe's goes to the ring, any other to RAM or C. Nothing is believed, so nothing can be wrong; a load of such a pointer isn't touched. Left out with `nopass pipe`. A program that reaches the pipe this way goes by a stub otherwise.
- **An instruction that wrote its base back or one of several**: the generator makes no such access. `a32_emit` checks it.
- **`gpcp`, `gpcpw`, `gpcps`**: the `vld1.32` (up to 8 words, into d27 and up, `gpcps` into d0 and up: the instruction says which) may fault, the `vst1` goes to the context and can't. The handler does 2k words one by one, in the guest's order (the row's `gpcp_ord`: falling host addresses, unless the stream has `ORD`), puts them in those registers, goes on behind the `vld1`. The word that goes to a register is taken from there by the row itself.
- An access may be across the end of RAM: word by word, as the JIT's.
- An exception out of a slow access: none is raised by today's slow paths. If `exc_taken` is set there, loud stop. That holds for a stub's C too.

### 4.1 The first fault makes a stub [owner]

A signal each time is slow (some 8.5 us on a Pi 4), so the first fault at a site is the last: `aot_c_fault` does the access, makes a stub for it (`ap_stub`, `aot_patch.cpp`) and writes `b stub` over the instruction. A `b`, not a `bl`: lr may be alive. The file is as it was, all a stub needs is in the fault's record and the instruction's word.

- **Where**: 256 KB in the TCB behind the room for the pieces (2.3), in reach of a `b`, filled with `udf`. The first 256 bytes are the common way to C (`ap_common`), then 256 a stub (`AP_SLOT`): 1023 (`aot_met_max`). How often a stub went on by itself is counted outside of the code (`A.cnt`): nobody writes to a stub once it is made. One more: loud stop, exit code 3, with that access as a line for the config (`mixed`).
- **What it does**, the access's registers and offset as they are, in this order (the second in front of the first where the pipe was what it met first):
  1. All of it in RAM (`mem_base` - host address against `RAM_SIZE`): done in the stub, back behind the site. A form that faults on an address that isn't a multiple of 4 (`vldr vstr ldrd strd`) is done by one that doesn't: it may have been RAM all the time. The first such fault is a stub like any other.
  2. A store of one word or less, or a double, to exactly 0xCC008000, no position held (`POS`, `GO`) : into the ring as `gst*` does it, at `gp_fill`. At `gp_lim`: C.
  3. C: `ap_common` saves what the fault stub saves (but `fpscr`), `aot_c_met` finds the record by the stub's number and does what `aot_c_fault` does: clock by `rem`, `pc`/`npc`, the pipe's position, the access, the register, r10.
- **Registers and flags** are the same behind it as behind the fault. Those it needs are ones the access doesn't use, pushed and popped. The flags are kept (`mrs`, `msr`) unless the code behind the site makes all four anew before anybody can read them: `ap_dead` reads up to 32 words on, straight ahead, and takes what it doesn't know for a reader. Keeping them costs some 25 ns a time on a Pi 4 (3D_Light1's 30 million pipe writes: 3.68 s with, 2.90 without, middle ones of three).
- **What must not be patched**: an access that stands for two or was moved. Those have `SAID` 2 and stop. Not among them: neighbours' stores joined by `ldrd`, `strd`, `vstr` and `gpcp`, they are done word by word in the guest's order, by C as by the fault; loads shared behind a test (`share`, `hptrs`), the test sends what isn't RAM another way. Where only the config's word says that it is RAM (`GF_RAN`), the access that is left is marked too, whichever of the two the line is for; so is a `gpcp` whose words are all RAM, one of them by a line.
- **`--aot-count`**: every run of a stub goes by C, so each has its address counted. Slower.
- **At the end**: `aot: N accesses met something else than ram and have a stub now (room for 1023) : by a fault , by C , straight to the pipe , to ram`, and the 16 places that ran most, a guest pc each.
- **An access in a piece** (2.3) is patched where it lies, in the piece's copy: `a_met.at` and `aot_pword.at` are offsets in memory, only what is printed is the file's (`aot_image_at`). A piece is there once and never goes, so there is one stub for it, and its way back is into that copy. What comes later is copied from the file, which has the access. The branches between pieces that change are other words. `ap_dead` reads up to the last piece's end; a piece never runs on into the next one.
- **`--aot-check`** compares once more after the run, the start's part and each piece: a word that isn't the file's has to be the branch to its own stub, and what stood there the file's.

## 5. Cold side entries

Everywhere native code can be left it can be entered again [owner]. "Place": behind a call that has a record, a head that looks at the time, behind an instruction that may leave, a head whose test for RAM leaves to itself (`BF_TEST`, its `EK_PRECOND` exit). All where the clock is right. 5.6 has them by record.

**As built**, where it differs from the text below:

| below | as built |
|---|---|
| 5.2 r1 is tested before the first load off it | not tested: the loads go by the stub `ANT_STK`, `an_stk` copies the words when they aren't in RAM. A stack in the locked cache is joined too |
| 5.2 nothing is charged | the way in charges what the hot code has charged ahead at that place (0 at a head in front of its look) |
| 5.3 a row `h_rcp`, checked by irint | no row: the validator finds how to make each value at the place from the final IR, evaluates it again and compares. The hot code is the same bytes. What was found is in `an_mod` (`x`, `to`, `tst`), not in the `.nir` |
| 5.4 side blocks are a function's own, in its frame, with native calls | one set for the whole program, by pc, each with a small frame of its own; a call, a return and a jump by pointer leave to the dispatcher. No known values anywhere |
| 5.4 a fault in a side block | can't be: a pointer that isn't r1, r2 or r13 goes by the C call. About half more bytes |
| 5.5 every loop head can be joined, else the function is made again without `share` and `hptrs` | not made again: such a loop runs on by side blocks. Counted (`loop heads h , by side blocks l`) |
| 5.5 a plain block's head may be joined | some are, if side blocks come by there (`joined for the side blocks alone`); no guest slot that nobody reads any more is used there, nor the pipe's position |
| 5.6 standard entries | a function that returns to an lr from its caller's frame has none in `ENTR` (`an_fn.part`), its start is a side block |
| 6 a return to the dispatcher | it puts the address into `ctx.lr` as well: a function that keeps its lr to itself has left a callee's there |
| 6 a tail call to a function that isn't there | ip bit 0 says that it is told its lr; the unwinder or `an_c` stores it then |

### 5.1 What there is now

17,108 places in Crash. C loads the registers by a map, for 6,671 of them; 10,437 have none. (Counted before the entries' checker. With it, and what it found wrong taken out: 5,671 and 11,436.) Why, for those:

| | |
|---|---|
| a branch comes to the place too, and what it knows differs | more than half of those behind calls |
| a value in a register that no slot has (an f32 -> f64, a host pointer, a sum) | most of the rest |
| old r1, old lr, an old value of a slot the code has overwritten | 473 behind calls, 317 heads by the first count; as an operand of others far more |

The registers' maps are the wrong place to ask: at the end of the pipeline nobody knows any more what a value *is*. In SSA form it is known.

### 5.2 An entry is code

Entry maps, `an_load` and `SMK_HOME` lists go. Each place gets a piece of code in the cold area, loaded when it is needed (2.3), and a line in `ENTR`. A map word is 4 bytes, a load is 4 bytes, and the dispatcher has nothing to interpret.

**The agreement (A writes it, B calls it):**

- At its first instruction: r11 `mem_base`, r10 the cycles left (> 0), lr the `back` stub, sp 8 byte aligned with 8 bytes on top that the dispatcher pushed, [sp] is free for the guest's return address. The host stack has `INFO.room`. All else is anything. **All of the guest is in the context**: no late floats, `gp_fill` right, `mtag` the file's.
- It does, in this order: the `{r11, lr}` frame, if results come back in registers (`an_fn.back` today); the hot function's frame; its tests; the guest's return address to its place above them ([sp] at the start: `ctx.lr`, or from the guest's stack where the function saved it); the loads; `b` into the hot code. The frames come first, so a side block finds them whichever test fails.
- **The time isn't looked at** in it and nothing is charged: the hot code's own row does both. A head is joined in front of its `a32_gblk`.
- If that row finds less time than the block charges but more than 0, `an_c` goes back into the code (as it does now, `dc + n > 0`). So each way in gets somewhere, the dispatcher can't go round in circles.
- The hot path has no instruction for it.
- **r1 is tested before the first load off it** (`r1 + k` in RAM for the lowest and the highest k, the return address's too): a stack in the locked cache or an r1 that isn't one yet would fault, and an entry has no fault record. Not RAM: on to the side block; [sp] keeps the `ctx.lr` the dispatcher put there, no side block reads it.

**The tests**: that one, where something is loaded off r1; a value that has to be the same as another slot's; a pointer that the hot code takes to be RAM (`BF_RAM`, `BF_TEST`, `BF_NOENT`). One fails: on to the place's side block (5.4), which takes nothing for granted. For testing, the pointers' RAM test may be left out, `--aot-entry-noram`, counted (`entries without their ram test N`), a known limit in AOT.md [owner].

### 5.3 Values made again: recipes

To get in, every value that is alive in the hot code has to be made from the context. `promote` knows at each place which SSA value each slot holds. From that a pure function:

```
make(v) :  v is what slot s holds now              -> load s                (its place in the context is up to date, all of it is)
           v is a constant                         -> const
           v is the function's r1 or lr at entry   -> r1 there + the known distance ; the guest's return address
           v is guest register s at entry, saved   -> load from the guest's stack (aot_hsave has where)
           v is an op without effects of such      -> that op
           v is a stepped pointer or i * m         -> its rmk row (aot_hp , aot_share)
           else                                    -> none
```

- **How it goes through the pipeline** **[here]**: a row `h_rcp %v = recipe` at the place, in M, in H, and so to the emitter; it has no code in the hot part. The allocator says where %v is at the place (as it does for a map), the entry's code is `make(v)` into that register or slot. A slot that is a leaf and is dead in the guest there is in the map of the ways out all the same: it is written when the code is left (82 places of Crash need one).
- One value into another's place: a parallel move, as at an edge. Scratch: ip, and what is dead at the join.
- The text has `ent @pc : r5=ld r31 r6=hptr(ld r31)+24 s16=cvt(ld f31) ..` in the final IR, prints and parses.
- **irint** checks it: at each place it makes every value by its recipe out of the slots and compares. So `aot_fuzz` covers it on any host.

What it gives, counted with a walk over the promoted IR (`share`, `hptrs` on):

| Crash, 17,108 places (10,347 different ones without an entry) | left without |
|---|---|
| today | 10,347 |
| recipes, without r1 / lr at entry | 5,006 |
| with them | **1,903**, of them 740 heads |

What is left are phis of a loop (675 places have only that: `rmk` does most of the stepped pointers, the count didn't have it), `fmld` results alone in a register, old values.

### 5.4 Side blocks: for the rest

A place that can't be joined runs the guest's blocks from there in **standard form**, until a place that can.

**Made from**: the guest's code, lifted once more, not the optimised IR: that has forgotten the state at the place, and its values are the problem. `lift` for one guest block, with what the function has *proven for every way there* (its `known` list at that block; not a variant's values; nothing at all in shared code, 5.6), `cse dse dce`, the old way of select and registers (pins off, ra per block). So a side block is what the JIT makes of a block, with native calls.

**Rules of the form:**

1. At its head, at its end, and in front of and behind each call and each instruction that may leave, everything is in the context; registers live between those. Its sites have no map, `rem` and `n` as ever. **The guest block is split behind each instruction that may leave**: every part is a block of its own, with head, charge, look at the time and way in. (Faults don't leave, their stub keeps the registers.)
2. It runs **in the hot function's frame**, already made; it doesn't use it but for sp. Its sites have `fr = 1` and the function's own `FUNC` line, so the unwinder needs no new case. A frame that doesn't hold lr (a leaf) gets it pushed on top by the entry, for as long as side blocks run (`fr = 3`): each `bl` of theirs takes lr. The join gives it back, and takes the frame off where the hot code has none. Spills go to `spr[40..55]`, never over a site. More than 8 doubles: the block is split at an instruction.
3. The guest's saves and restores in it are really done, `HSTA` is none: the way out wrote the guest's stack, and above a side block there is only `back`, no frame that would ask where r1 is.
4. A call: arguments to the context, `lr` too, the standard entry of the callee (`calli` for a pointer). The place behind it is a place again: joined there, else its side block. In Crash the callee's results are in the context then: standard entries give them so.
5. A return: `ctx.lr` to ip and `leave` with `ANS_IND`, **the frame still on** (as `a32_fret` with an unknown target): the unwinder takes it off. With the frame gone the way back would only be in lr, and the `bl leave` overwrites that. The dispatcher finds the caller's place, or `ANT_GO` does (6.2): once for each way into a function.
6. **It looks at the time at its head**, always, with a record: a side block can be a loop's body until 5.5's join.
7. An exit inside it (time, an exception, an unknown target, a mode change) is the same as in hot code, with no map: the context is right. So it leaves at a place, and that place has an entry: this one. No exit from an entry's own code (loads and tests only) exists.

**Shared**: a guest block (each part of a split one) is made at most once for each function. Places that are neighbours fall into each other's blocks by `b`: at every border the state is the same. So the size is bound by the function's size in standard form.

### 5.5 Where it joins

A join is the place's entry from its tests on, the return address too. One fails: the side blocks go on.

- **Every loop head can be joined**, the latest place: a side entry never runs a whole loop in slow form. That holds when the hot code keeps stepped pointers there: a pointer that steps with a guest register is `hptr(ld s) + k`; with none, the pass that made it (`share`, `hptrs`) has to write an `rmk`, or it doesn't step there.
- **It is checked like any way in**: `an_enter_valid` (`aot_enter_valid.cpp`) takes a join as one more `an_pt`, the row it joins in front of, the guest pc, and as map what has been loaded. A refusal is a loud stop.
- Behind any call where all values have a recipe, and at any other head that looks at the time.
- A plain block's head may be joined as well, if all has a recipe. That is A's choice, it only saves bytes; it is then no line of `ENTR`.
- **A loop head without one**: the function is made again without `share` and `hptrs`, listed (`entry: made again without share`), as `one_alloc` can do it. Still none: loud stop. That is no silent fallback, it is in the `.sum` and in the totals, and A's aim is 0.
- **Two kinds never join**, nor are asked to: shared code (5.6), and a function whose r1 isn't known all the way (`AFF_NOSP`): nobody can say where its return address is. It has its standard entry and side blocks, which need no r1; it isn't called natively, as today. A function that jumps out with r1 not back (a `bctr` whose table nobody knows, a tail of its own code) is one of them: its host frame is gone then, and the frames above would take r1 for theirs. Both are listed at the end with their number.

### 5.6 How the build counts, and refuses

After the emitter, for each function not a variant: the set of places from its records against `ENTR`. One that is missing: **loud stop** with the function, the place, the values without a recipe and why no side block was made. A place in a variant needs an entry in the generic function; its code goes on from there **[here]**, so variants have none of their own.

| record | its place |
|---|---|
| `CALL`, `TIME` | `gpc` |
| `BACK` | `gpc`: the site is behind the call, in the caller, and time may be up there. Another address in ip is a pc like any |
| `INTERP` | `gpc + 4`, if the function goes on there (behind an `rfi` it doesn't) |
| `EXIT` | `gpc`, if it is in this function (a failed test's head, the start for `a32_stk`). Else it needs a standard entry or a line in `LEFT`; neither: counted, `exits to no function`, no stop |
| `NPC`, `IND`, `GPB`, a fault | none |

**Who enters may have been left in other code than he enters.** So the code behind an entry has to be right for everybody who can be left at that pc: it leaves in the context what all their callers read, and takes for known only what holds for all of them.

- Variants and inlined bodies: the generic function has that, as long as its `live_out` and `known` count the calls of its variants and the calls that were inlined. A keeps it so.
- **Shared code** (`AFN_DUP`, a tail two functions have): each copy is made for its own callers. F's copy doesn't store what only G's callers read, and may have F's constants in it. An entry into F's copy for somebody left in G's gives a wrong result (shown with a small dol). So a place whose pc is in more than one function gets side blocks **without any known values and without a join**, up to the return (`AFE_SHARED`) **[here]**. They store all they write, so they are right for all. One set for each such pc, in the first function by `FUNC`.
- A function's start that is inside another function: its standard entry serves both, so it counts as called from anywhere: everything in `live_out` (`unknown_abi` or not), no `known`.
- The builder looks up each line's pc in the blocks of all functions: in more than one and neither of the two, loud stop.

In Crash 14 of 2,758 functions share 129 instructions (counted), two pairs of them with a different `live_out`. So this should cost little.

An unwound inlined function's place belongs to the function's own generic code, as its caller's place behind the call does to the caller's. **A must keep the guest's call visible in the maps of an inlined body** (pc, lr, r1 as if called); a leaf whose body can't be left needs nothing.

The `.sum` has, a function and in all: `entries N = joined a + side b ; recipes r values ; side blocks k , bytes ; shared s ; tests t , left out u`.

### 5.7 How many bytes to expect

From a script over the `.cost` file's `before` rows and the places; estimates. Standard form will be somewhat larger than `before` (that has pins and values over the function's blocks where it can), how much isn't measured.

| | guest blocks | bytes |
|---|---|---|
| side blocks only, no recipes, heads as they are | 33,959 | 2,190 kB |
| .. every head that looks at the time joined | 25,359 | 1,590 kB |
| recipes, without r1 / lr, heads as they are | 18,970 | 1,260 kB |
| recipes with r1 / lr, heads as they are | 7,672 | 530 kB |
| **.. every such head joined: what this contract asks for** | 4,096 | **300 kB** |
| the same, nothing shared between places | | 1,250 kB |

- One place alone, in the last form: 150 instructions in the middle, 654 for the worst tenth, 2,469 at most.
- The entries' own code: some 6 instructions (return address, frame, branch) and 10.5 values: 1.1 MB for all 17,108. A shared piece a function for the frame (`bl`) brings it near 0.95 MB. That is about what the entry maps for all of them would take.
- So Crash: 2.7 MB hot, about 1.4 MB cold for the ways in. Never in the cache unless used. If the SD card or the TCB minds: places with the same recipes share their code; and `calls that can't leave` (no loop, no `T`, no unknown call below) need no place at all, which A can prove from the call graph.

## 6. The dispatcher

### 6.1 Tables, made at load by B

- **Ways in**: a hash guest pc -> `at | flags`, from `ENTR`. `AFE_STD` 1: a function's standard entry, everything in the context (the thunk's address if it has another convention). `AFE_SIDE` 2: a place joined or in a side block. `AFE_TEST` 4: with a test left out. `AFE_KNOWN` 8: of a function all of whose callers are known, closed once other code than the program's runs ([AOT.md](AOT.md), `code_complete`). `AFE_IDLE` 16: 6.4. `AFE_SHARED` 32: code of more than one function (5.6). `AFE_NOFP` 128: 6.4. `AFE_NOCALL` 64: not to be called natively (`AFF_NOSP`, `ctxsw`), so not in the table below. A standard entry wins over a place at the same pc; the builder writes one line for a pc.
- **Calls by pointer**: a word a guest text word from `text_lo`, the host address of the standard entry (without `AFE_NOCALL`), else of the miss stub. Built from `ENTR`, not in the file: it is 1,054,752 bytes of Crash, nearly all the miss. It is data and lies outside of the TCB, at a multiple of 1 MB: B maps it, `calli` gets its address by `AFR_TAB` **[here]**, the only register it has is ip. `text_lo` is a multiple of 4096. `calli` checks the range, adds the address, loads pc; the miss takes the address off again. A miss leaves with `ANS_CALL`'s record, target in ip.

### 6.2 Entering

`aot_run(u32* why)` from `cpu_jit.cpp`'s loop, before `rt_run`, when armed (7) and `scyc < snext`:

1. The hash has `ctx.pc`, `mtag` is the file's (6.4), and `pc` isn't `skip`. Else the JIT. No handler runs, or the JIT has it (6.4).
2. The way in isn't loaded yet: now (2.3).
3. `r10 = clk_out(0)`, `AN_SP_LIM = sp - room`, `[sp] = ctx.lr`, lr = `back`, r11, jump. The stub saves r4-r11, d8-d15 for C. Reentrancy: one level, C functions never call `aot_run`.

| comes back with | dispatcher |
|---|---|
| `AOW_PC` | a pc that isn't native, `bctr`, a return to an unknown place: around again |
| `AOW_TIME` | events, then interrupts, then around |
| `AOW_EXC` | an exception was taken or the mode changed, `pc` is right: around |
| `AOW_ROOM` | the host's stack is used up: around, the stack is empty now |
| `AOW_MISS` | a function that isn't here: around (the JIT finds it) |

Counted by kind, both ways [owner]: `aot->jit` {call, pointer, return, exit, time, exception, room}, `jit->aot` {standard, place}, `to the interpreter`, and how many cycles ran in each, the JIT's for the mode alone (6.4) apart; printed at the end.

**Without the dispatcher**: a return and a jump by pointer with no native frame below them go on by themselves (`an_way_on`, aot_link.cpp). `back` with a return's lr, or `ANT_GO` for a side block's jump, brings the f32s in the context back to f64s, and then takes the way in of the word it goes to from a table (`AN_GO`: mode, first word, how many, the table; one for `msr[fp]` on, one for off, the runtime sets them where it changes the mode) if the dispatcher would: the mode is the table's, the word is in it and has a way in, and there is time left. A way in that isn't loaded has 0 in the table. Else, and always with `--aot-count` or `AN_GO`'s table 0, it goes to the dispatcher as before, which counts it. Which of the two came is told by lr (`AN_BACK_RET`, `AN_BACK_GO`). 3D_sample5: 747,000 of 783,000 ways round in 3000 fields stay in the code. The checker has it word by word (aot_a32_chk.h), `aot_a32_valid` plants a fault in each instruction.

### 6.3 Leaving

`leave` saves the registers on the host stack and calls `an_c(regs)`, today's: record by return address, clock = `dcref - r10 - rem` (- `n` at a time look; `INTERP`: the context's, 3), then frame by frame `an_store`, the frame's registers, the caller's site, up to `back`. Then, and only then, **the interrupt or exception is delivered** (AOT-STAGES, rule 3): the handler may switch threads and never come back to this stack. The guest's stack and context are whole.

- **Time up**: r10 <= 0, at heads and returns. `an_time()` runs what is due; if nothing has to be delivered it goes back into the code with a new r10, no unwinding. An interrupt that is due while `msr[ee]` is off doesn't unwind.
- `sched_break()` from C sets `snext`; the `T` function answers the new r10 (0 or less), the next look leaves.
- **Host stack room**: 256 kB; functions in a recursive group or with calls by pointer ask (`a32_stk`). Used up: unwound, goes on at the same pc with an empty stack.
- `ctxsw` functions are never called natively: a forced exit, and the JIT or their own standard entry from an empty stack.

### 6.4 The JIT beside it

- **No JIT block runs into a pc with a line in `ENTR`, or is linked to one**: `aot_stop_at(pc, mtag)` (0 when not armed) ends a region in front of it, the exit goes to the dispatcher. So the JIT hands back at the next place. Nor does an indirect exit get there: such blocks exist (next sentence), so `rt_c_link`, `rt_c_disp` and `rt_c_cont` answer `RT_MISS` for such a pc and never put it in `rt_dc`, which `s_dispf` asks. Else one failed entry would keep the function in the JIT for good. Only the C loop starts such a block, and it asks the AOT first, behind a miss too. A region may *begin* there, when the dispatcher itself gives the pc to the JIT (`skip`, another mode, an idle loop). Arming flushes the JIT: older blocks may run through such places. With AOT off the JIT's output is what it was: the hook is asked by the driver (around `rgn_form`), not by a pass, and the code it adds isn't compiled without AOT.
- **Another mode** [owner, changed]: an exception clears `msr[fp]`, and a thread has it off until its first float. The two are told apart:
  - *Interrupt handlers* and what they call stay in the JIT. **Which one is a handler** isn't asked of `msr[fp]`, `msr[ee]` or `msr[ri]`, a thread may have any of them off, but of what happened: `cpu_in_exc` (`gekko/exceptions.cpp`) is set by every exception that is taken and cleared when `msr[ee]` is on again, by the handler's `rfi`, or by an `rfi` or `mtmsr` into a thread. An exception that was taken with `msr[ee]` off already (a system call or a first float in a critical section) can't be told by that: it is over when an `rfi` goes back to where it was taken, or to the instruction behind it. A handler that turns interrupts on for a nested one counts as a thread from there; a thread that a scheduler goes to with `msr[ee]` off counts as a handler until it turns it on. Both are slower or faster, never wrong: the flag says who runs it, the code is right for either.
  - *A thread with `msr[fp]` off* runs AOT code. A function that has no instruction that needs `msr[fp]`, nor has one that it calls by address (the greatest set for which that holds; a call of something that isn't in the file leaves anyway), has `AFE_NOFP` 128 in its ways in, and is entered whatever `MT_FP`, `MT_FPX0`, `MT_PSE` and `MT_LSQE` are. `calli` goes to the dispatcher for every pointer while it runs like that (one word of the image is another one: its range test finds nothing), so nobody gets into a function with floats by a pointer. A place's flag needs it of every function that has the place.
  - *A function with floats* entered with `msr[fp]` off isn't: the JIT has it up to the first one, which raises the exception with exactly that instruction's pc, as always. The handler turns `msr[fp]` on and `rfi`s; from the next place on it is the AOT's again.
  - Everything else (`msr[ir]`, `msr[dr]`, `hid2` for a function with floats) has to be the file's mode. `MT_QID` is left out everywhere.
  - Code behind an instruction that may change the mode compares with the mode it had in front of it (the `T` functions do), not with the file's.
  - **`--aot-fp-on`**, off by default, for measuring only: `MT_FP` is left out of all of it, so code with floats runs with `msr[fp]` off. It is **wrong** for a system that switches the float registers when a thread uses them first: the exception that would save one thread's and load the other's doesn't come. The output names it and counts how often it was used.
  - The cycles the JIT has for the modes are counted apart: handlers, `msr[fp]` off, others.
- **EK_PRECOND**: a JIT region whose guard fails, or an AOT miss at the pc it was entered at, leaves with nothing done. The interpreter does that guest block, unless an event is due (then `EK_FIXED`), as `exit_c` does. For AOT: `aot_run` that returns with the same pc and the same `scyc` sets `skip = pc`; the block runs in the JIT or the interpreter, `skip` holds as long as the clock stands. It is counted, and more than 0 in a test is a failure.
- **From the interpreter, or back from an interrupt**: both come by `ctx.pc`, but not with the same right. *Back from an interrupt* (`rfi`) lands where the code was left: a place, always in the table. *From the interpreter or the JIT* it may be any instruction: behind an exception's instruction, a thread that was stopped in the JIT, a function's middle block. Then it's not in the table, the JIT goes on to the next place. An `rfi` to a pc in an AOT function that isn't in the table is counted apart (`back to no place`); it is right only for places left by the JIT.
- Lockstep and `--exact-events` refuse to start with AOT on.
- A place in the *middle* of a JIT block ends no region: the JIT's block goes over it to its end and hands back at the next one.
- Idle loops: a function whose loop the idle skip knows (`rgn_idle_len`, or `b .`) leaves at that head with `EK_IDLE`'s meaning: the entry has `AFE_IDLE` 16, the dispatcher gives the pc to the JIT **[here]**: the idle skip stays in one place. No sleep, no other wait.

## 7. When it may run, and when it stops

- **`--aot MODE`**: `off` the JIT as today, the default for now (a file's vertex kernels are used all the same, 1.5); `on` needs a file **[here: names]**. The launcher has it as an option, for all games or one, offers to make a file that isn't there, and has a menu for the files (`mister/README.md`). With another `--cpu`, `--jit-lockstep` or `--cpu-exact-events`: refused, exit code 3.
- `NGC_JIT_PERFMAP=1` names AOT functions `aot_<guest pc>`, their cold parts `aotc_`, side entries `aots_` and the place, when they are loaded.
- **At start, on**: the dol is read from the disc image (or the `.dol`) and hashed, the config and the flags too. Candidates: every `<gameid>-*.ngcaot` in both directories. The config: found as in 1.1 and its hash isn't the file's, refused, with both hashes; **none there, the file's own lines hold**, and that is printed (who copies only the file has a file that works) **[here]**. More than one fits in one directory (two configs, none beside the emulator): loud stop with their names. None fits: **nullGC refuses to run** [owner], exit code 3:

```
aot: no file for GXXE01 (dol 1a2b3c4d5e6f7081 , build 99aabbccddeeff00)
aot: looked in /media/fat/games/GameCube , /media/fat/games/GameCube/aotcache
aot:   GXXE01-1a2b3c4d5e6f7081-0123456789abcdef.ngcaot : another version of the code generator (77.. , this one is 88..)
aot:   GXXE01-ffff0000ffff0000-99aabbccddeeff00.ngcaot : another dol
aot: make it : the launcher's AOT Cache , or nullGC_aot (a pc's nullGC_headless) --aot-build ...
```

- **Armed late**: with `--disc` the disc's own apploader runs first, in the JIT, and the dol isn't in RAM at reset. The dispatcher arms AOT when `ctx.pc` is `INFO.entry` for the first time and the words of all of `TEXT` in RAM have their CRC **[here]**. They haven't: loud stop with the first function that differs. Never armed: said at the end, exit code not 0. A reset disarms, before it drops the JIT's blocks: RAM is another one by then, that is no changed code.
- **Functions left to the JIT** are in `LEFT`, and counted.
- **No self modifying code** [owner]: armed, `TEXT`'s pages are `gmem_code_mark`ed (again behind each `rt_flush`). An `icbi`, a `hid0[icfi]` or a drained dirty page that touches a `TEXT` range compares the words with the CRC of that function: the same, nothing happens (programs flush what they loaded); others (`hid0[icfi]` names no address: it looks at the pages that were written to, not at all of `TEXT`): loud stop with function, address and who did it. A page has data too, so the page alone is no reason.
- A side effect of the page marks: a store to such a page from AOT code isn't seen, as from the JIT today; `icbi` is.

## 8. The builder

`nullGC_headless --aot-build DIR --disc game.iso | game.dol [--aot-config f]`: the analysis, all functions into one module, the file. `--analyze` stays what it is.

- **A validator that refuses stops it** [owner]; done for `--analyze` in the base both start from ([AOT.md](AOT.md), "A refusal stops it": all refusals of a run are listed, no output, exit code 3). `--aot-build` does the same; `--aot-keep-going` for work on the passes, exit code 1 then. Known limits (not code, over 8192 instructions, `left` in the config) are listed at the end and in `LEFT`; r1 not known and shared code (5.5) are listed at the end, they have entries.
- A config line `vertex NAME` (1.5): a text that is no name of a type, or one twice, is an error, exit code 2. 192 at most. Each one made is a line in the build's log (bytes, cycles, spills, time), so is each that can't be, with the reason; at the end how many of both. A config with nothing but such lines is fine. The end-of-run log of a game prints each type that was made at run time as such a line.
- A new config line `left ADDR` leaves a function out on purpose; no function starts there: an error, exit code 2.
- The image is linked at 0: what needs an address is in `RELO`. `TEXT` has the guest instructions each function was made of (an inlined body's too).
- Standard entries for functions left out: none, callers have `ANS_CALL` to a miss.
- The same input gives the same bytes, whatever the number of threads, and on the MiSTer the PC's (`hb_aot_same`; only `built:` differs). For that no two calls that emit may stand in one argument list: the order they are done in is the compiler's, and gcc has another one for ARM than for x86.
- What the code depends on it takes from the same options as a run: `--fp`, `--gx-sync` (`--gx-inline` is strict). With `--cycle-checks full` (an inlined body can't be left at each of its blocks), `--jit-irq-regs keep`, `--jit-alias-guard on`, `--wii-fifo` or `--trace-mmio` it refuses, exit code 2: tried, the first two are refused by the validators in 196 and 17 functions of 3D_sample5.

### 8.1 On the MiSTer: `nullGC_aot`

The player's `nullGC_headless` has `NGC_AOT_RUN` alone: with the analyser the IR's sizes are those of whole functions, fixed when it is compiled, and the JIT is slower. So the release has a second binary of the same sources, `NGC_AOT=ON`, as `nullGC/nullGC_aot`; `make-dist.sh` stops when the two don't say the same `--aot-version`. The launcher starts it (`mister/README.md`).

`--aot-progress` with `--aot-build` is for who starts it. The build runs in a process of its own; the one that was started passes on its lines and prints, once a second at most,

```
aot-progress: PERCENT SECONDS REST STAGE
```

seconds since the start and, a guess, to the end; the stage is what the `aot: .. s  STAGE` lines say. The percent never goes back. The stages' weights (`kStage`) are the times of one game on a MiSTer, corrected by how long the first stages took; in `code` the instructions done count. The vertex kernels hang on the config and not on the program: they count apart, 8 s each (about their mean, 0.6 on a PC), and after the first one what that took. A file that was made ends with `100.0 .. done`.

Exit codes of `--aot-build`:

| | |
|---|---|
| 0 | the file is there |
| 1 | it is there, with `--aot-keep-going` something refused was left to the JIT |
| 2 | wrong options or config |
| 3 | a validator refused, no file |
| 5 | the file can't be written: no space, read only, no such directory |
| 6 | the image or the program in it can't be read |
| 7 | not enough memory (`--aot-progress` only) |
| 8 | it crashed (`--aot-progress` only) |
| 128 + n | stopped by signal n |

- The file is written as `<name>.<pid>.tmp` in the same directory, `fsync`ed, checked, renamed. With `--aot-progress` a `SIGTERM`, `SIGINT`, `SIGHUP`, or a reader that is gone kills the build and takes the half file away. Without it, or when both are killed by `SIGKILL`, it stays; the launcher takes such files away before the next build.
- Before it starts, 8 times the program's bytes + 1 MB have to be free (files are 5 to 7 times).
- When memory runs out the kernel is told to take the build first (`oom_score_adj`), not the launcher.
- Measured, a DE10-Nano at 800 MHz, a retail game with a program of 1.5 MB: 467 s, 180 MB at most. `code` takes 275 s of it, the summaries 72 s, `link` 44 s.

## 9. Who has which files

(How the work was split while it was made.)

Both start from the merge of this branch. A file has one owner. The other asks for a change there by a commit of its own that does only that, small, first thing in the branch, so the merge sees it alone.

**First, by B, before anything else**, merged into A at once: the split of `aot_nat.cpp` with no change of behaviour (the tests pass, `--analyze`'s output is the same bytes). `an_c_site`, `an_c_all`, `an_c_al4`, `an_c_gp`, the stubs that call C (`an_cstubs(m)`, called by `an_link`), `aot_hcpy`, `aot_hset` and `an_late` go to `aot_ccall.cpp`. The loud stops (8) are in the base already, so `aot_a32.cpp` is A's from the start.

| files | owner | |
|---|---|---|
| `src/gc/aot/`: all that isn't named below, `aot_a32.cpp`, `aot_nat.*` (`an_begin .. an_end`, the records as code is made: what a site, a function, an entry *is*), `aot_enter.cpp` | A | |
| new `aot_side.cpp` (side blocks), `aot_rcp.cpp` (recipes), `aot_link.cpp` (`an_link`, thunks, the order, `an_data`) | A | B only reads its result |
| new `aot_run.cpp` (`an_c`, `unwind`, `an_store`, `aot_run`, the tables, faults), `aot_patch.*` (4.1), `aot_file.*` (1.3's structs), `aot_sha.*`, `aot_cfn.def`, `aot_ccall.cpp` | B | |
| `aot_main.cpp aot_out.cpp aot_load.cpp aot_elf.cpp aot.h` | B | A adds its counters to `aot_tot` |
| `src/gc/jit/`: `rt* cpu_jit.* jit* region.* idle.* lockstep.* x64* cbuf.h`, `a32.h a32_regs.h a32_enc* a32_emit*` | B | A's rows are emitted in its own files (as `aot_pipe.cpp`), one line of `a32_emit.cpp` each |
| `src/gc/jit/`: all else (`lift* nir* irint* cpu_irint* ops* pins* ra* cse dse ssa pass* hreg* a32_sel* a32_opt_mem.cpp`) | A | B adds the C call and divide rows in new `ops_a32_ccall.def`, its `HF_*` by a commit of its own |
| the rest of `src/`, CMake, `cmake/aot_version.cmake` | B | |
| tests: `aot_frame_test.cpp`, `aot_run.py`, new `aot_file_test.cpp`, `aot_run2.py` (nbench, homebrew) | B | `aot_frame` uses the real `aot_run` |
| tests: all other `aot_*`, new `aot_side_test.cpp`; `tools/aot_*.py` | A | |
| programs at the end of `aot_a32`'s and `aot_frame`'s lists, a line a new test in `tests/CMakeLists.txt` | both | |
| `AOT.md` | both | each its own section, new text at the end of it |
| this file | neither alone | a change is agreed by both and is a commit of its own |

Without `NGC_AOT` nothing of all this is compiled. New: `NGC_AOT_RUN` **[here]**, the running side alone (`aot_run aot_file aot_sha aot_ccall`), for the MiSTer: no analyser, the IR's sizes stay the JIT's. `NGC_AOT` has it on too. What is under `#if NGC_AOT` today splits in B's first commit:

- **names**, on with either: `S_GP`, `S_MEM` and their `slot_inf`, `SMK_K .. SMK_RET`, `sm_sp sm_spn sm_sph`, `sm_words`, `gp_hold_*`
- **the rest**, `NGC_AOT` only: capacities, operand widths, ops, passes

`aot_flags_text()` and the config's hash are in `aot_file.cpp` and read the options as they are; `aot_board_config` stays with the builder. The JIT's code is main's with both off, and with `NGC_AOT_RUN` alone as long as nothing is armed. `jit_hash` alone doesn't prove it (its programs miss some pin code): `jit_region` and `jit_a32` too.

**What goes over the border** (the headers are there: `aot_file.h`, `aot_run.h`, `aot_cfn.def`, `aot_nat.h`; where they say more than this file, they hold). `u32 aot_run(u32* why)` answers 0 when `ctx.pc` has no way in and nothing ran, else 1. In `an_flt`: `pos` 0xFF none, `ord` 4 bits a word, all 0: as they lie. Fields of a word (`4 : 24 | kind : 4 | ..`) go from bit 0 up:

```
//A gives (aot_nat.h , aot_link.cpp) , one module of everything
bool an_link(an_mod& m, u32 lo, u32 n);
an_mod : c (the image) , fn , site , sm , hst , hs , ent , flt , relo , wait , stubs , cold     //sorted , offsets
struct an_ent { u32 gpc, at; u8 fl; };                                                    //AFE_*
struct an_reloc { u32 at; u8 kind; u32 v; };                                              //AFR_* , what an_link leaves to the loader (its own rel is an_mod.rel)
struct an_flt { u32 at, gpc; s16 rem; u8 pos, go; u8 ord[4]; u8 said; };                  //the emitter adds one a ram access
//B gives
bool an_pack(const an_mod& m, aot_mod* o, char* err, u32 cap);                            //its records as the file has them
bool aot_file_write(const an_mod& m, const aot_about& a, const char* path, char* err, u32 cap); //a : the game , config , flags , LEFT
const aot_mod* aot_file_load(const char* path, const aot_want& w, char* why, u32 cap);    //why : for the list in 7
u32 aot_file_room(m);  bool aot_file_place(m, p, at, tab, cfn, err, cap);  void aot_file_tab(m, at, tab);  //2 : bytes , copy and relocate , the table
bool aot_file_check(m, p, at, tab, cfn, t, err, cap, w, nw);                              //.. : is it what lies there (--aot-check) , w : the words that are branches now
void aot_pcs_init(s, m, p, at, tab, cfn, hi);  bool aot_pcs_get(s, k, err, cap);  bool aot_pcs_check(s, k, err, cap, w, nw);  //2.3 : piece k , .. as aot_file_check
u32 aot_piece(m, at);  u32 aot_pcs_was(s, q);  u32 aot_pcs_now(s, at);                      //.. : offset in memory <-> in the image
bool aot_flt_next(const u8*& p, const u8* e, aot_fltr& x);                                //4's stream , a record a call
bool aot_armed();  bool aot_stop_at(u32 pc, u32 mtag);  u32 aot_run(u32* why);
const aot_flt_at* aot_fault_at(uintptr_t pc);  uintptr_t aot_c_fault(u8* frame);
void aot_c_met(u8* frame, uintptr_t ret);                                                 //.. from a stub (4.1)
void aot_code_changed(u32 pa, u32 len, const char* who);                                  //7's compare
void an_ccall(ectx& E, u32 id, u32 cf);                                                   //3's sequence , cf : an_cfns (aot_cfn.def , ACF_*)
const aot_mod* aot_open();  bool aot_start(const aot_mod* m, char* err, u32 cap);         //find and check it ; into the tcb , the tables
extern u64 aot_dcref;  s32 aot_clk_out(s32 rem);                                          //the clock , for T functions
void an_cstubs(an_mod& m);                                                                //the stubs that call C , fault's too
```

**So that neither waits:**

- B needed no side entry to begin: until A's were there, `ENTR` had the standard entries and the places with a map, for the rest the JIT went on (`--aot-missing-entries`). **[done]** Every place has a way in now, option and count are gone; a place without one stops the build.
- A needs no file. `aot_frame` with `an_run` as it is runs its code under qemu; when B's `aot_run` is there, that.
- The fault records are the emitter's (B's `a32_emit_mem.cpp`, A's `aot_pipe.cpp` one call for `gpcp`).

## 10. What has to hold, and its test

| rule | test | broken on purpose |
|---|---|---|
| builder and MiSTer have one version | the armhf build's `--aot-version` is the PC's | a changed comment in `aot_share.cpp`; a changed README changes nothing |
| a file that is damaged isn't loaded | `aot_file`: each section one bit, cut off, `esize`, indices | no crc |
| what is written is what was linked | `aot_file`: write, load, compare with `an_mod`; `CMP` with a constant and with a slot in it | a map word's slot; `CMP`'s b from the low half |
| each place left can be entered | `aot_side`: forced time up at each look in turn, in again there, the end as the interpreter's | one recipe with + 4 |
| recipes are right | `aot_fuzz`, irint | the same |
| side blocks: calls, returns, time in them | `aot_side` with `nojoin` (every entry by side blocks) | no store of lr |
| .. an `mtmsr` in the middle of one that lets an interrupt in, a leaf, a return | the same | no split; lr not pushed |
| who enters shared code gets what all callers read | `aot_side`: two functions with one tail, their callers read different results, left in each | the first function's copy entered |
| r1 not in RAM, r1 not known | `aot_side` | no test of r1 |
| r1 not back where a function jumps out | `aot_side`: a `bctr` with the frame still there, the caller's save of r31 deferred | the rule left out: the encoder refuses; both left out: the save is 32 bytes too low |
| the clock | `aot_frame` compares pc and `scyc` at each way out, a `T` call that leaves too | rem + 1; the instruction's own cycle |
| faults, `gpcp` from mmio too | `aot_frame` on ARM: addresses of mmio, the pipe, the end of RAM, three calls deep; an mmio load in the middle of a run (`go` not 0) | rem of a record; `go` 0 |
| a stub does what the fault does | `aot_patch` on ARM: each form of access (84) by a fault and by its stub, to a device, the pipe (filling, full, in the ring), RAM, its end, the locked cache, unaligned: registers, d registers, flags, clock, context, memory, the stubs' bytes as they were; on every host the stub's words by the checker's decoder, and what `ap_dead` takes for a reader | the flags never kept; a RAM address 4 off; one byte too many behind `gp_fill` |
| an access of a side entry is patched in its copy | `aot_meet`: no place is joined, side blocks go to devices, the pipe and RAM by r2 and r13; one is patched, then the next comes and is joined to it; registers, memory, pipe and clock are the interpreter's, `aot_fault_at` and `aot_image_at` say the guest's access, `--aot-check`, `--aot-count`; both areas as big as what is used, then a word and a stub less: said, the end | a patched word that goes to another's stub |
| what stands for two isn't patched | `aot_patch` (`SAID` 1 and 2, the area full), `aot_access`: two floats at once from a device stop, with the line that is printed the program runs; a load that stands for two and a `gpcp` with another load among its words, with a wrong `access` line | the line for the second load alone |
| changed code stops | `icbi` on changed and on the same words | |
| the code is the file's as it lies in memory | `--aot-check`: `aot_file_check` reads what `aot_file_place` has written, each word, where each relocated one leads, the veneers, the table; each piece when it is loaded and at the end (`aot_pcs_check`) | `aot_file`: a bit of any word, of any piece |
| a piece does the same wherever it is and whoever came before it | `aot_file`: all pieces of random programs, asked for in random order; the whole checker on what lies in memory then, put back where the file has it | a branch into the middle of a piece; a piece that says it is nobody's |
| a way in that isn't there is loaded once, then never costs the dispatcher anything | `aot_go`: every way round the dispatcher is a first use; `aot_side` | |
| no room for one stops it | `aot_go`: `aot_side_room` 32 | |
| after a reset it is armed again at the entry pc | `aot_go`: three runs with a `gc_reset` between them | the disarming behind the flush |
| a program does what it does on the JIT | `hb_aot_*` (`aot_run2.py`): homebrew, the frames of the JIT with `--fp exact` are the interpreter's, the AOT's are the JIT's with `--fp fast`, with `--gx-wait` (relaxed GX sync by itself gives other frames on a faster host) | |
| the JIT hands back | a JIT caller of a function whose entry failed once: it is in the AOT again the next time | `rt_dc` filled for it |
| the JIT is main's | `ngc_unit jit_hash jit_region jit_a32`, `NGC_AOT=OFF`, and with `NGC_AOT_RUN` alone | |

qemu shows neither a missing cache clean nor real time. A first run on a board needs its own look at both.

## 11. Decided here

1. 16 hex digits of each hash in the name (1.1); the builder checks its own file before the rename.
2. The running side's files aren't in the version (1.1), a change of format is a number by hand.
3. Comments in a config don't change its hash (1.2).
4. The stubs are in the image, not the emulator's (2.2).
5. 8 MB are the least the JIT keeps (2.1).
6. Unused `spr` words instead of new context fields (3).
7. All entries are code, C loads no maps (5.2); recipes and side blocks from the guest's code, not from the hot IR (5.3, 5.4).
8. Side blocks return through the dispatcher or `ANT_GO` (5.4, 5; 6.2), variants have no entries (5.6).
9. A loop head without a join: made again without `share`, `hptrs`, listed (5.5). The alternative is a stop at once.
10. AOT is armed at the dol's entry, the apploader runs in the JIT (7).
11. Idle loops go to the JIT (6.4).
12. `--aot on | off`, `--aot-build DIR`, the config's `left ADDR`, exit code 3; `NGC_AOT_RUN`.
13. The fault record is a byte stream and the handler decodes the instruction (4). A stub's place is 256 bytes, 1023 of them (4.1).
14. The split of files (9), and that B splits `aot_nat.cpp` first.
15. Code two functions share is entered by side blocks only, without a join (5.6).
16. The table for calls by pointer is outside of the TCB, with a relocation of its own (2.2, 6.1).
17. Without a config beside the emulator the file's own lines hold; configs are named by dol, homebrew only so (1.1, 7).
18. [owner] Handlers stay in the JIT, counted; threads with `msr[fp]` off run AOT code where it has no floats (6.4).
19. Ways in cost about half as much again as the hot code (5.7). If that is too much: proving which calls can't leave comes first.
