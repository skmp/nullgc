# AOT: a program's code made ahead of time

nullGC finds the functions of a whole program, without running it, compiles them with what is known of all of them, and saves the A32 code in a file (`--aot-build`) that it runs on the board (`--aot on`; the file and how it runs: [AOT-FILE.md](AOT-FILE.md)). This page has the analysis, the passes, the config and `nullGC --analyze`, which writes the same functions as IR with their costs. It began as that alone, an experiment that made no machine code: sections that speak of "later" or "the next stages" are from then.

## Decisions (owner)

- A mode of nullGC, not a separate tool. It loads the executable the way the emulator does, analyses it, writes the result, exits. No emulation.
- It always models the **MiSTer's configuration**, whatever the host is: A32 target, `--fp fast` (`safe` or `exact` if `--fp` says so; where these pages say `--fp fast` it is both `fast` and `safe`, but for A32.md A.20's looser forms), regions on, reduced cycle checks, the threaded GX FIFO's gather pipe runs, the idle skip's normal level, IRQ registers dropped, `--smc flush`, fast memory on, 2 GB window (address mask 0x80000000), two views of guest RAM (so cache maintenance ops are what they are on the board). A PC is only used because it is faster to work on.
- First game: Crash Bandicoot. Its output and any config made for it stay out of the repository.
- 8192 guest instructions per function at most. A bigger one is reported and skipped.
- **No silent fallbacks.** Whatever can't be compiled stops the compilation, see "A refusal stops it".
- About 256 MB of memory: only a few functions are held as IR at a time.
- Facts are **proven** or **assumed**, never mixed up. An assumption has a name, can be turned off, and every function lists the ones it relied on.

## Build

`-DNGC_AOT=ON` (default off). Off: nothing changes, the JIT's code and data are what they were. On: the IR's capacities are raised at compile time and `--analyze` exists. Node, block and pool ids stay 16 bit.

## Use

```
nullGC_headless --analyze out.nir --disc game.iso | game.dol
    [--aot-config file]         assumptions , passes left out
    [--aot-elf file]            function names from the symbols of an ELF of the same program
    [--aot-nojit]               no JIT baseline in the .cost file (about half of the time)
    [--aot-entry-noram]         the ways in don't ask whether a pointer is in RAM (testing, counted)
    [--aot-crossings file]      what a run with --aot-count wrote: the .sum says what leaving the code cost there
    [--aot-only addr[-addr]]    functions whose IR is written (the analysis is always of everything)
```

`--aot-build DIR` instead of `--analyze out.nir` makes the file the MiSTer runs, on a PC or there ([AOT-FILE.md](AOT-FILE.md), 8): all functions, one module, `DIR/<game>-<dol>-<build>.ngcaot`. The config is `--aot-config`'s, else the game's own in `aotconfig/`; which one is said. Two lines of a config are for this: `left ADDR ..`, functions the JIT runs, and `dol HASH`, 16 digits or more of the sha-256 of the program the config is for (any other: exit code 2). A refusal: no file, exit code 3; with `--aot-keep-going` the refused functions are left to the JIT, the file is written, exit code 1. `--aot-version` prints the version and the options a file has to be for.

Next to `out.nir` it writes `out.nir.cost` (what the code would cost, for `tools/aot_weigh.py`, see Measuring; `h SITE FUNCTION.VARIANT` is a call done at its site, or inlined: that function has so many runs less) and `out.nir.sum`: the headers only, and at the end the program in numbers (`program` .. `endprogram`), which stdout gets too. stdout also has the progress and, last, the memory. Two runs write the same bytes; times and memory are on stdout only. Exit code 0; 2 when it couldn't begin or write (bad file, bad config line, no function in `--aot-only`); 3 when a function was refused.

### A refusal stops it

- **The rule.** A pass that gives up, a validator that finds something wrong (they always run in this mode) or the encoder that can't take a row **refuses** the function. Nothing else is tried in its place: not the old allocator, not the function with its guest saves as they are, not the function left out. The cause gets fixed.
- **What it looks like.** The other functions are still looked at, so one run shows all there is. Then stdout and the end of `out.nir.sum` have a line for each, `refused     80012340.1  insns 90 : after: after a32_sel: %12 h_ldctx: ..`: function and variant, the part (`before`, `after`), the pass and, where there is one, the node and the reason. The ways in and out are looked at when the code is written: `after: the encoder: entries: %12 a32_gblk: .. (not proven)`, see "The maps are checked against the code". `out.nir` and `out.nir.cost` are removed and the exit code is 3. (`NGC_JIT_DUMP=<pass>` with `--aot-only` shows the IR.)
- **`before` counts too**: what the new code is compared with has to be all there.
- **Known limits** are no refusals. They are listed as `skipped`, with the exit code 0: what isn't code (`not code`), and functions over 8192 instructions (`too big`). Those stay with whoever runs the rest.
- **A pass left out by name** (`nopass`) is the only way to the older forms: `nopass alloc` for registers in a block, the slots in memory between blocks, `nopass hsaves` for guest saves as they are.
- A search is no fallback: the allocator does a function again with what it learned (`alloc_again`), with up to three sets of registers. Each of the sets has to work out.

`tools/aot_diff.py old.sum new.sum [-n 20] [-b cost|bytes|insns|nodes|'ctx ld'|..]` compares two runs: the program's numbers that changed, and the functions that changed most by one of theirs. A variant is matched by its values, not its number.

Memory: the analysis is a few functions' IR and the tables. Crash: 71 MB for the process at most, 46 of them the emulator's own (guest RAM's window and tables, from start up), 25 the analysis, its tables 6.

## Steps

1. **Load.** The disc's executable (or a .dol) into guest RAM, sections known (text / data / bss).
2. **Find functions.** From the entry, follow direct calls; then pointers to code in data and built in code (lis/addi); then gaps between functions. Each function records how it was found: `entry call tail ptr gap`.
   Nothing is run through twice by guess: a branch to another function is a tail call, a tail two functions share is in both, code nobody reaches inside a function is left out. A function whose address is in the data, built in code (any `lis` / `addi` or `ori` pair of a function counts, and a `lis` alone: the low half may be 0) or named by a branch in unreached code is `address_taken`: not all its callers are known.
   **What is one function.** A branch over another function's start with no frame up looks like a call in the place of a return, and makes a function there at first. It stays one if somebody calls it, its address is somewhere or the config names it (a `nonote` line alone doesn't), or if all of this holds: more than one function goes there, each without a frame, and it never gets back to one of them (it would be a piece of that one's loop). Else it is a part, and a branch to it is one inside a function: of the one all ways to it go through (the dominators of the graph of who goes to whom), or, where there is none, of each that gets there, with a copy each (`PART_COPY`, 1024 instructions in all; above that it stays a function). So a tail call to a function nobody else has is part of its caller. (`parts`)
   - **Too large.** One that gets over 8192 instructions with its parts is cut at the part that is the largest one a function may be; that line is on stdout: `aot: X : over 8192 insns w/ its parts , cut at Y`. No image has one. One that is that large without parts is still `too big`.
   - **Code behind a call that doesn't return** that only goes on in the middle of a function is nobody's.
   - **A jump table's address kept in the frame** (`vfprintf` in newlib) is found for a guess even if a pointer into the frame got out; and a table whose index has one constant before the cases are known. Else each case becomes a function, as its label is in the data. Whether the table is closed is still asked by the facts, without that guess.
3. **Blocks.** The function's own control flow: jump tables (bctr), tail calls (b to another function), calls that never return, conditional returns. A `blr` to an address the function was given, loaded or made (not the lr it was called with, nor one off the stack) goes to an unknown place, it isn't a return: `blr_by_pointer`.
4. **Call graph**, strongly connected components, bottom-up order.
5. **IR** of the whole function. A `bl` does not end the function: it is a `call` node. `blr` is `ret`.
6. **Summaries**, callees first, a recursive group until it is stable. Then the way down: what callers need after a return, the constants they pass.
7. **Passes** (below).
8. **A32**: select, register allocation. The result is written with the registers, nothing is emitted or run.

## Call semantics in the IR

`call` names its target (or a register for an indirect one) and an effect record:

- `in`: guest state the callee (and all below it) may read before writing
- `out`: guest state it may leave changed
- `chg`: guest state written in it or in anything below it, brought back or not. `out` is part of it
- everything not in `out` is preserved: its value stays known across the call. What isn't in `chg` either may also stay in a register *only*: what is in `chg` has to be in the context (the register then is a copy). An exit in the middle of the callee writes the callee's value of the slot to the context, and the callee's save in the guest's frame was read from there

An unknown callee reads and changes everything, unless an assumption says otherwise. A register that is saved in the prologue and restored in the epilogue is **preserved**, neither `in` nor `out`: the save itself is listed separately (`saves`), because removing it is the first optimisation. For an unknown callee, `indirect_abi` too, `chg` is everything. `ret` reads what the callers need (`live_out`), which is everything if some caller is unknown.

In the text: `%9 = call <in r3-r5 f1 out r3 cr0 chg r29-r31 rd=stack,ptr wr=-> aux=0x80012340` (`chg` without what `out` has, `f1` both lanes, `f1.0` one, `*` every slot, `rd=` / `wr=` left out when any memory), `<*>` reads and changes everything, `noret` doesn't come back, `%12 = ret _, <in r3>`. The records are in `nfn.eff`. An instruction that ends its guest block but doesn't branch (mtmsr and the like) is followed by `chk_npc`: leave unless it went on to the next instruction in the same mode. A tail call is a call and a `ret`; a jump table is a chain of compares of ctr, one block per target.

What the passes make of it:

- At a call the context holds what is in `in` and what the caller itself still reads after it. The second part is for the special returns: an event in a callee leaves everything, and the guest goes on from the context. A dead slot may be stale there (`context_private`).
- A slot not in `out` keeps its value and its register over the call. A slot in `out` is read again. `lr` is in `in` of every function whose `blr` uses it.
- The `ret` of a tail call goes to the lr from before the call: after it lr is whatever the callee left.
- `bl .+4` (the way to read the pc) writes lr and goes on, it is no call.
- A psq in a function is lifted by what is known about its GQR at that place (constants of the function, summaries, `gqr` lines of the config file), not by the values seen at run time. Not known: the interpreter's op, a barrier for everything.
- No guards on values seen at run time either (gather pipe pointers and the like): a function has only what is proven or assumed.

## Memory accesses

Each is one of: `stack` (own frame, private unless its address escapes), `sda` (off r2/r13), `global` (constant address), `mmio`, `gpipe` (0xCC008000), `ptr` (off a pointer argument or loaded pointer), `unknown`. By default ordinary memory may change at unknown calls and on every loop iteration; private stack slots may not.

More exactly, as `aot_facts` sorts them (`aot_fn.fa`, `aot_prog.acc`): `stack` is the own frame with its back chain and lr word, only at a known place in it; `ptr` can be anything but the own frame, unless the frame's address gets out (`address_out`); `unknown` can be the own frame too (an array on the stack, arguments the caller left on its stack). r2 and r13 are constants when the start up code sets them once and only code that restores a context touches them otherwise.

### What the config says of an access [owner]

An access whose address nobody knows goes straight at RAM by default: nothing is tested. The first time it meets hardware is a fault, which makes a stub for it (AOT-FILE.md 4.1): from then on it is tested there, and goes to RAM, the gather pipe or C without a fault. So no program needs lines; one an access, by the address of the load or store, spares the way through the stub:

| line | code | when it is wrong |
|---|---|---|
| `access ADDR ram` | none more: as an access known to be RAM. Its fault record says so | the fault handler stops |
| `access ADDR mixed` | a test in the code (`mld*`, `mst*`: 3 or 4 insns), RAM inline, all else by C. No fault | can't be |
| `access ADDR mmio` | C at once (`iord*`, `iowr*`), no test, no fault. Never shared, moved or left out | C compares once, RAM stops it |
| `access ADDR mmio REG` | one compare (`accis`), a constant address from there on: the register's function is called as for a known one, a store to `pipe` goes the way of all writes to the gather pipe | the compare fails, stops |

- Loads and stores, floats, paired singles with a known GQR, `lmw` / `stmw`. What can't have a line is refused, loudly: cache instructions, byte reversed ones, `lwarx` / `stwcx.`, `eciwx` / `ecowx`; `REG` for more than one word; `ram` and `mmio` for what the interpreter does (`stfiwx`, a psq whose GQR isn't known, floats with `--fp exact`).
- A line is an assumption (`config` in the function's `assumed`); the `.sum` lists the lines in use, and how many accesses have none.
- It doesn't count where the compiler knows the address. One that contradicts what is known, one for an insn that is no such access, a range nothing in it needs, an unknown register, two that disagree: the build stops, exit code 2, before any code is made.
- A wrong one stops the run, exit code 3: `aot: 80112BBC went to vi.dpv , the config says : access 80112BBC ram . it is wrong`. There is no way on.
- Checked: `aot_lines_valid` (the finished rows do what the line says), the A32 checker (`accis`, `mld*`, `mst*`, the record's flag), the ways in (what a `mixed` or `mmio` load has read is another thing each time). Test: `aot_access`, 40 insns, each kind right and wrong, `--fp exact` and `fast`; random programs of `aot_fuzz` get lines too.
- **Where to get them**: a run with `--aot-count FILE` writes a line for each access that wasn't RAM, ready for the config, with the register it saw and how often. It has seen that run only: a register for an access that takes a channel's address is right until another channel comes. `tests/aot_cfg/*.cfg` are made so, with 3D_sample5's registers left out where the function takes them as an argument.
- **The default stays "straight at RAM"**: with `mixed` for all accesses Crash goes from 1.251 to 2.927 insns a guest insn and from 64.5 to 95.3 % of the JIT's time (one function left out of that: refused, see below). Side blocks test anyway.
- Not done: reading a plain register inline from the context; it is a call of its function.
- Known limit: with every access of a big program `mixed`, a double that is loaded as two words and stays in a loop as such can be refused by the ways' validator ("the map's value of slot N can't be it", 1 of Crash's functions).

## Default assumptions

| name | meaning |
|---|---|
| `os_transparent` | interrupts and thread switches bring every register back, GQRs too |
| `context_private` | nobody inspects a thread's saved context: dead registers and flags may be garbage there |
| `stack_private` | nobody inspects another function's frame unless given its address |
| `code_constant` | code doesn't change after loading, jump tables are code |
| `code_complete` | no other code is loaded (overlays, rel files): the calls and writes found are all there are. It is watched while the program runs, see below |
| `lr_paired` | a function that returns goes back to where it was called from |
| `sp_paired` | a call comes back with the stack pointer it was made with |
| `ps1_single` | only with `--fp fast`: ps1 is in a float's range, psq_st / psq_l with a GQR of 0 bring it back |
| `float_ram` | only with `--fp fast`: a single's load or store that is made in another order than the guest's, two at a time (`pairs`), goes to RAM. One that doesn't stops the run, exit code 3, with the line the config needs (`access ADDR mixed`): it can't have a stub, it isn't made where the guest makes it. Accesses with a `mixed` or `mmio` line, and those known to be a device's, are never moved |
| `ptr_down` | only with `--fp fast`: a pointer that steps down in a loop by at most 64 KB, with an access every time around, doesn't walk past the start of RAM. Guest RAM lies backwards: up, past its end, is unmapped and a fault gives the address; down, past its start, is nullGC's own context, right above the window, and nothing would fault. Only functions with such a loop list it. `noassume ptr_down` in a game's config makes the pointer again at each access, as before |
| `fctiw_low` | only with `--fp fast` and `safe`: nobody reads the upper word of what `fctiw` and `fctiwz` leave. The architecture gives it no value; the console and the JIT have 0xFFF80000 there |
| `root_consts` | only with `--fp fast`: a number in initialised data that no store with a known address writes keeps its value. Asked for the .5 and 3 of the steps behind `frsqrte` (`root`) and the number of an `==` in a loop (`cmpk`) |
| `hle_abi` | goes with a config's `hle` line, for that function only: what the real one leaves in a register a call may change is read by nobody outside the function that made the call. `strict` in the line turns it off for this one: then a caller with unknown callers of its own keeps the real call, as everything is read after it |

**When other code does run** (a module loaded from the disc, code the program writes): the first instruction outside the program's text that the JIT or the interpreter meets ends `code_complete`. The exceptions' vectors, below 0x80001800, don't count: they are copies of the program's own.

- Such code may call any function with anything, and read whatever that leaves. A function with unknown callers is made for that. One whose callers are all known isn't: what they pass may be built in, and what they don't read is anything. Its ways in are marked (`AFE_KNOWN`, those of code it shares with others too) and are closed from then on, for the dispatcher, `ANT_GO` and the table for calls by pointer. The JIT runs it instead, and what it calls of the same kind.
- AOT code goes on calling these functions directly: those calls are the ones the analyser saw.
- Closed for everybody, not only for the other code: a function the JIT runs for a module passes its arguments on, and after an interrupt or a thread switch nobody can tell for whom a place in the middle was left. It costs: a game that lives in its module had a quarter to two fifths of its guest cycles in the JIT then.
- It is said once in the log and again at the end, with the address and how many ways in were closed. Nothing is tested in the code for it: a program that loads none pays nothing.
- r2, r13 and the GQRs have the program's values for all code. Other code that writes one stops the run, exit code 3: an instruction that names it as a target, whatever it writes (an `lmw r13` of what was saved before, any `lswx`), and as soon as the JIT makes code of it, run or not. So does any other code with `as_observed`, as a pointer's callee is taken to be one of the program's then.
- `noassume code_complete` in the config makes a file where nothing rests on it: every function has unknown callers, r2, r13 and the GQRs are unknown. Right for all programs, but bigger and slower.
- Limit: "outside" is outside the range from the first to the last of the dol's text sections. Code that is loaded to a place between them, where no function is, isn't noticed, nor in front of the first one in the same 4 KB, nor in a vector. Nor is a changed function that was left to the JIT (one with AOT code stops the run, part 7 of [AOT-FILE.md](AOT-FILE.md)).

Not default:

| name | meaning |
|---|---|
| `div_defined` | `divw` and `divwu` aren't given 0 to divide by, nor 0x80000000 / -1. Without it the result is what the interpreter and the JIT have there, by 2 instructions more for `divwu`, 5 or 6 for `divw`. It was a default until a game turned up that divides by 0 and uses the result |
| `indirect_abi` | unknown callees preserve r14-r31, f14-f31, cr2-cr4, r1, r2, r13 |
| `local_bounds` | who has the address of a local, or an index into one, keeps to that local: saved registers in the same frame aren't reached through it |
| `pipe_words` | a word of initialised data that holds the gather pipe's address, and that no store with a known address writes, keeps it |
| `ptr_segment` | an address made of a pointer and a step stays in the pointer's segment: a host pointer may step by more than 64 KB, or past ways without an access (and down, with `ptr_down` off) |
| `ptr_ram` | a load that is made twice with the same address is from RAM, not from a device: no test before it is shared; one that isn't, and was moved or stands for two, stops as for `float_ram`. Only to measure what the tests cost; the owner's to decide |
| `as_observed` | who isn't known is among those that are ("Unknown edges" below): a call through a pointer reads what the functions somebody may point at read, together; their unknown callers read what is read after the calls through pointers |
| `sibling_private` | what a call leaves in a scratch register (r0, r5-r12, f0, f2-f13, cr0, cr1, cr5-cr7, ctr, ca, ov) is read by no later call, only by the instructions of the functions it comes back to; r3, r4, f1, what the ABI preserves and what the call doesn't change stay as they were. Wrong for hand-written assembly with its own conventions and for compilers that use what they know of a callee's registers across calls: the later call finds garbage, and nothing stops |
| `abi_fprs` | off: f14-f31, as a function leaves them that writes them itself and doesn't bring them back (written by hand, it doesn't keep to the abi), are read by no later call, only by the instructions of the functions it comes back to. Who saves them itself expects its own there, not those, unless it calls that function directly. A register that is only loaded by `lfd`, from wherever, and not read in the function counts as brought back. The build names every function that reads f14-f31 where such a function's may be left (`abi_fprs ..` in its log): if one means them, the assumption is wrong for the program |
| `result_last` | off: what a call leaves in r3, r4, f1 is taken by the instructions it comes back to, by the next call, or is returned with no other call in between. A function that changes one of them and always calls something else after it has no result there. A function that gives its caller registers back (`_restgpr` and the like) is a part of the end, not another call |
| `unknown_abi` | unknown callers read only r3, r4, f1 (and what the ABI keeps) after a call, unknown callees only the argument registers. Only to measure the best case, never for code that runs |

`noassume` turns any of them off: what it gave is gone, and it isn't in any function's `assumed` (`ngc_unit aot_find`, t_assume). What a line of the config file gave is `config` there.

Functions that save or load a whole register context, setjmp / longjmp and the like are recognised by their pattern and get no such treatment: they read and change everything. (Loading f14-f31 by `lfs` alone is no such pattern: matrix code does it. A context has doubles.)

## Config file

```
# comment
assume indirect_abi              noassume stack_private
fn 80031000 name foo             # optional name
fn 80031000 fastmem              # all its accesses are RAM (one that isn't stops the run)
fn 80045678 context_switch       # reads / changes everything, transparent under os_transparent
fn 80045678 noreturn
fn 80045678 once                 # nobody goes on behind a call of it by a context it saved: it returns once, or not at all
fn 80031000 in r3 r4 out r3      # given, not analysed
fn 80012340 hle sqrt             # done at the call: sqrt memcpy memset [cycles=N] [crc=X len=N] [strict]
site 80012410 targets 80020010 80020020
site 80012410 abi                # who is called there reads the abi's arguments and preserves what it says
fn 80031000 abi                  # callers of it that aren't known read r3, r4, f1 and what the abi preserves
fn 80031000 carries              # what it stores , or an exception it raises looks at , is only kept for somebody
access 80112BBC mixed            # what this load or store meets: ram mixed mmio, next section but one
access 8010E2BC mmio si.inbufh0  # .. always this register: a name, an address (0xCC006404), pipe
access 80030100-80031000 mixed   # all in a range, both ends too; a line for one insn goes before a range
junk                             # to test: the standard entries fill what an assumption calls unread
gqr 0 = 0
const 80301234 = 5               # a word that never changes
variants 4                       # at most, per function
nopass cse hptr                  # passes left out, names below
fn 80031000 inline               # part of whoever calls it, up to 96 instructions; can't it be: exit code 2, and why
fn 80031000 noinline             # never
fn 80031000 nonote               # its loops tell the GX thread no vertex numbers, as with nopass note, this function alone; ADDR is where it starts, a loop's own address: exit code 2, and whose it is
fn 80031000 variant r3=5 cr1.eq=0 gqr2=7   # a copy for these values, whatever it gains
vertex vb16,nt0,nc1/1,p:1.4.3.0+0,c0:1.5.1.0+12,U0.m3   # a vertex type the game draws (VERTEX-KERNELS.md 2.1), as the log of a run prints it
```

## Passes

Each can be left out alone with `nopass <name>`, in any combination; everything stays correct (`aot_fuzz` and `aot_a32` take random sets), only slower. The .sum says `nopass` and the names.

| name | without it |
|---|---|
| `consts` | nothing is known at a function's entry but what it makes itself |
| `variants` | no copies |
| `lean` | no copies for the callers that read little after a call |
| `branches` | a branch whose bit is known is still tested |
| `sums` | a call reads and changes everything, a return is read in full |
| `saves` | proven saves and restores stay |
| `join` | blocks aren't joined |
| `cse` | values aren't shared in a block |
| `dse` | dead stores to the context stay |
| `gp_runs` | each gather pipe write is on its own |
| `pipe` | the gather pipe's position is read and written back at each run of writes |
| `hptr` | no host pointers in memory accesses |
| `inline` | each call is one, a config's `inline` line counts for nothing |
| `hle` | the config's `hle` lines count for nothing |
| `peep` | no peephole pass at the end |
| `share` | values and loads aren't shared over blocks, nothing leaves a loop, `i * m` stays a product |
| `pairs` | singles are loaded, calculated with and stored one at a time (goes with `share` too) |
| `hptrs` | host pointers don't step in loops and aren't shared over blocks (without `hptr` neither) |
| `indexed` | the test for RAM of a pointer that is a base and a counter stays in the loop, or isn't made |
| `ahead` | no `pld` of the element two or three numbers further on in a list (`base + list[i] * size`, 32 bytes or more). Worth it where the elements aren't in the L1; where they always are it costs 2 to 7 cycles a time around |
| `strides` | no `pld` four steps ahead of a pointer that steps by 32 bytes or more with a load each time (there is none anyway where an outer loop walks the same lines again) |
| `cmpk` | a single that is only compared with a number for `==` is loaded as a float in the loops of `ahead` too |
| `note` | a loop that copies vertices by a list of their numbers doesn't tell the GX thread the numbers: it looks for equal vertices in the FIFO's bytes, as with the JIT. `fn ADDR nonote` does it for one function |
| `alloc` | the old way: slots in the context over blocks, registers in a block |
| `unswitch` | a test that doesn't change in a loop is made each time around |
| `order` | a loop's blocks stay as the layout has them, its last one jumps to the head |
| `sink` | slots' values stay where the guest computes them, floats that are singles on every way are doubles over blocks, and so are the ops and compares of such (a `fmadds` of them is two single ops then, as the JIT's is where the lifter knows it within a block: with `--fp fast` its last bit may be another than the JIT's). In `fast` a double's product that only an add or sub behind it in its block takes becomes one `a32_fd3` with it (two roundings as before, only a nan can differ); the JIT doesn't do that |
| `fctiw` | `fctiw(z)` makes the word above its integer too |
| `ftemp` | the double that `fctiw(z)`'s integer went through is stored into the own frame |
| `root` | `frsqrte` and the steps behind it are calculated as they are written, a root in double stays one |
| `fuse` | a single's `fmuls` and `fadds` are two instructions |
| `frame` | no native function: calls, returns and heads are the JIT's sites (`charge` goes with it) |
| `charge` | each guest block charges its own cycles |
| `conv` | every function takes its arguments from the context and leaves its results there |
| `hsaves` | a function keeps its callers' r14-r31, f14-f31 and lr in the guest's stack (without `alloc` or `frame` too) |
| `bits` | a single that is loaded only to be stored again is an f32 on the way |
| `idiom` | `x != 0` by carries and fields put together with and / or stay as the compiler wrote them, `mfcr` a field at a time , negs as they are |
| `copies` | words that go from memory into the gather pipe go one at a time |
| `known` | a mask or a zero extension that changes nothing is done |
| `unit` | singles that go into pairs are loaded, summed and put in by the VFP, half by half; `fctiw(z)`'s integer goes through a d register |
| `high` | no pair in d16-d30 |
| `carry` | CA is taken out of the host's flags after each addition and put back before the next, made in a loop though only wanted behind it (`sink`), `srwi.` is a shift and a compare (goes with `fold` too) |
| `near` | no host pointer where it takes as many instructions as going without (two or more words, or floats, which have one in ip anyway) |
| `fold` | a shift is an instruction of its own unless its user is the next one, a compare with 0 is always made |
| `early` | context stores stay where all of them are made, at the block's end |
| `fconv` | f0-f13 are always doubles in the context (needs `conv`, `frame`, `alloc`, and `--fp fast`) |
| `kept` | what a callee only keeps for somebody counts as read at every call no return of the function can follow |
| `varargs` | a call that says it passes no floats reads f1-f8 all the same |
| `halves` | an instruction reads its sources whoever wants its results: both halves, whole cr fields, `crclr` and `crset` too |
| `again` | a float that is loaded twice from one place (`lfs` and `psq_l`) is loaded twice, in code where `pairs` finds nothing |
| `lanes` | a pair is put together from both halves, whoever reads it |

A new pass: a bit in aot.h (`ANP_*`), a row with it in `kPass` (aot_cfg.cpp), and `aot_on(cfg, bit)` where it runs, or a row in aot_opt.cpp. The parser, the .sum and the random tests take it from there; `PASSES` in tests/aot_run.py needs the name.

1. **Dead saves and flags across calls.** With summaries both ways: stores to guest slots nobody reads, callee-save stores / loads nobody needs, compare and carry results no caller looks at.
2. **Constants across functions, and variants.** Arguments, GQRs, r2 / r13, gather pipe addresses. All callers agree: the function has the constant. They don't: a variant per combination, at most `variants`, most used first, and always a generic one. A psq with a known GQR is lifted as a plain access; a store to a known pipe address is a pipe write.

### The first one, as it is done (`aot_sum.cpp`)

- Bottom up: `in` (read before written; storing a register only to bring it back reads nothing), `def` (surely written), `keeps` (the same after). Functions that call each other are gone round until nothing changes.
- Top down: `live_out` of a function is what any of its callers reads after the call, or needs itself. All of it when a caller may be unknown (address taken, found by a pointer or a gap), with a function of whole contexts, or without `context_private` / `code_complete` / `code_constant` / `os_transparent`.
- `out` is all but what is kept **and** needed: a register no caller needs may be garbage after the call, its save may be gone.
- A save goes when nothing reads what is restored from its place, no other access can touch the place (`stack_private`, and `local_bounds` once the frame's address is out), no save / restore helper is part of it, and the frame is gone wherever the function goes on in another one (two functions that share their end: the end brings the registers back). Without that proof only a restore nobody reads goes. lr's save stays. The insn is a `nop` in the IR's guest words: it still takes its cycle.
- The tests don't compare the stack area of runs with summaries (dead places differ): what is loaded from it wrongly shows in the registers and the other memory.

### The second one, as it is done (`aot_var.cpp`, `aot_flow.cpp`)

The order is `aot_facts`, `aot_vars`, `aot_facts` again with the constants, `aot_sums` (`aot_prove` does all of it).

- **What is known** is by a walk over the machine code: gprs, GQRs, cr bits. A conditional branch whose bit is known is decided: the other way is dead and counts for nothing (accesses, `in`, constants passed on), and its blocks leave the IR before the other passes (`adrop`). A register that holds the constant it had at entry again is preserved.
- **r2 / r13** are constants when only the start up code sets them, to one value, and nothing can read them before (from the entry on, through the calls it makes until then). Anything else that writes them brings a context back (`os_transparent`). `indirect_abi` doesn't count here (nor for GQRs and jump tables): that a function preserves them is proven for each writer, or they aren't constants. What the proof took is with the function's assumptions.
- **GQRs**: each function may write some (`aot_fn.qw`, with all it calls; code that restores a context doesn't count under `os_transparent`), and leaves some with a value it always leaves (`qr`, `qv`). One nobody writes stays 0.
- **All callers agree**: down from the entry, optimistic, until nothing changes. Only for functions whose callers are all known. Code nobody reaches is taken as calling with anything.
- **Variants** are copies of a function behind the others in `aot_prog.fn` (from `nbase` on, `base` / `var` say of what), with their own blocks, sites, facts and summaries. A direct call names one when what is proven at the call implies its values. What a variant passes on makes more of them, at most 6 deep. A call whose target isn't in the instruction takes the generic one.
- **When one is made**: it makes a psq's GQR, a gather pipe or an mmio address known: always. Only branches are decided: when a quarter of the function's instructions can't run any more, or 8 calls want it, and 16 instructions go in all (instructions gone x calls, a loop counts 8 times). RAM addresses are neither a reason nor in the key. At most `variants`, the best first.
- **The generic one** knows only what all callers pass, the variants' callers too: a special return in a variant goes on in it. So what a variant's callers read after it counts as read after the generic one (also where nobody knows the variant's callers: until r4-aot-j those were left out, and a copy from a config line that was left in the middle came back without its results), and the context holds a constant when a call may leave.
- **Unknown callers**: the generic one is the standard entry. `check` lines list the variants it could go to after a look at the values. Without a direct call one is made only for a GQR that never gets another value than 0 and one, or by the config file.

### Unknown edges, as it is done (`aot_lean.cpp`, `aot_sum.cpp`)

A function anybody may call gives all it changes, a call through a pointer reads all there is, and both go on down and up through whoever is called and calls. Four things against that:

- **Lean copies** (`lean`, on, no assumption of its own). A function whose direct calls read little after it, but which has to give much for others, is compiled twice: the copy (a variant with no more constants, `lean` in the .sum) is for those calls, the generic one for everybody else: unknown callers by the standard entry, calls behind which much is read. The full one calls full ones, a copy's calls are among those that read little, so the next round may part them too, until nothing changes (at most 24 rounds). The calls are sorted by what they read of what the function changes; the cut is where (calls, a loop counts 8) x (places less to give, an fpr counts 3) is the most. It has to be 6 places a call at least, and a quarter of the function's instructions in all: below that the code grows and little comes of it. A special return in a copy goes on in the generic one, so what the copy's callers read counts there too.
- **Kept registers**. Code that saves a context stores registers it never looks at. They don't count as read (`in`), they are its `carry`: they belong to whoever ran before, and that one's own reads show behind the return. Where no return of the function can follow (`AB_BACK` missing) nothing shows it, and all of the carry is read there, but in one case (`kept`): only the program's start gets to the function, by calls and jumps that are all known (`AFN_MAIN`; `code_complete` is with its assumptions then), and the way from there can't lead to where somebody else goes on (`AB_AWAY`: a function that loads a context, one the config says `noreturn` of, a jump nobody knows, or a function that ends in such). That is a main loop, or one that stops for good (`AFN_HALT`): what was kept would have to be given back behind that very call, where its readers show, or behind a return, and there is none. **Anybody else may have been called for somebody who was interrupted.** A handler that brings the registers back, saves them for that one and then loops on a scheduler that may come back, or does nothing until the next interrupt, never returns and calls nobody who surely goes away, and still they are read: by who goes on where he was. Recognised without a line only by shape and only for what the shape proves: 16 or more of r14-r31 or f14-f31 stored (all 32 fprs: those too), under `context_private` and `os_transparent`. One that loads a context too goes back to somebody else: what it keeps is read at its return. `fn PC carries` says it of the others (they call the system, flush caches, have the volatile ones stored too): what it stores, and what `sc`, a trap or `rfi` would look at, but for r1, r2, r13, lr and the modes. What such a function changes stays "anything".
- **Who comes back by a context** (`AFN_AGAIN`, `aot_again.cpp`, on, no assumption; `fn PC once` or `noreturn` says otherwise). By its own branches a function may never return, and still its caller goes on: a thread that waits stores the lr it was called with as the pc of its context and loops on the scheduler, and who loads the context goes on behind the call. Taken for the end of its caller, the code behind it was gone, with its loops, and values that change were constants. It is found by where the lr goes: followed through registers, the frame, r14-r31 over calls; any store of it that isn't in the stack counts, and handing it to a function that looks at it. The same for the address of code that takes down a frame it didn't put up (the function's own end), and where a function without a frame stores what its caller's frame has as the return address (the caller is such then). One that does return is such only if r1 goes out of the stack too (setjmp, however little it saves); the address alone is a log. A jump to such a function makes one too. Giving away the address of a function that loads a context (longjmp) doesn't. The program's start never is: it has no caller. Such a function is a whole context function (`AFN_CTXSW`): a call of it reads and changes everything, nothing is known behind it. Where it doesn't get back by itself, all that is in the registers is read behind each of its calls, also in functions it goes on in for good: a saved register that is used and brought back before the context is stored has to come back. Not seen: an address made in some other way (computed, taken from data), two frames up, or stored as halves; those need `fn PC context_switch`. The checker looks for it in its own way (`aot_again_valid.cpp`: each place the lr gets to, insn by insn, at most half a million states a function: more is a refusal) at every call that is said to be an end, or to return only once. Test: `aot_reads`, five ways to wait for good and a small setjmp, with the rule taken out (`ARP_AGAIN`, `ARP_HELD`) too.
- **`as_observed`** (off). `obs_in`: what all functions with unknown callers read, a config's `in` line taken as it is; a call through a pointer reads that, and r1, r2, r13, lr. `obs_out`: what is read behind the calls through pointers; a function with unknown callers gives that, what its known callers read, and what the abi has it return or preserve. It is stricter than "it takes the known callers' reads" and so it can be tested: with `code_complete` it is true of every program where a pointer only leads to functions the analyser has as address taken, and the random programs are such. One function that reads everything makes it worthless: the `observed` lines of the report show both sets, `*` is all. Exception handlers and debugger stubs are what does it; the config gives them `in` / `out`, or `carries`.
- **The abi, by line**: `site PC abi`, `fn PC abi`. Never for all (`unknown_abi` only measures).

**`sibling_private`** (off): liveness kills only what is surely written, so a register written on some ways only, one behind a varargs' test or a call that doesn't return looked read all the way up. A second set, `own` (`own_out` of a function), has what is read by insns; behind a call only that stays of the scratch registers the call may change. Own is: the insns, what who is returned to reads so, the own insns of a function that is jumped to (it may be a part of this one), everything where nobody knows what a jump goes to. Not own: an exception, `rfi`, code of another function behind a last call, who a context switch goes back to. A call of a context switch leaves all as it was.

**`abi_fprs`, `result_last`** (off; both go by `own`). Hand written code uses f14-f31 and brings nothing back. All the way up somebody is said to read them: unknown callers by the abi, calls through pointers that lead to a function that saves them where the proof doesn't reach. The way down goes as ever, so that what a function calls is still told to keep them for whoever called it; only at the end such a function's own `live_out` loses what `own_out` hasn't (`own_cut`). It is a function that has an insn that writes the register, no save of it, no load of it off r1 or r11, no `lfd` of it off anything that is all the function does with it (somebody put it away elsewhere), and doesn't read it at its entry (that may be a save elsewhere). One that only calls such a function isn't cut: it may as well have called one that keeps them. For r3, r4, f1 `own` has a part that ends at the first call (`lset.r`): what the next call reads (`g(f())`, no insn has it) or the caller is given. It goes on past a call that gives registers back (`res_kept`: a helper, or one that writes some of r14-r31, f14-f31 for its caller): before that was so a function's result made in front of `_restgpr` was lost if nobody knew its callers. `aot_fprs_read` goes over the program once more for the log: where what a cut function left can still be when an insn or the next call reads it; targets of pointers that aren't known are not in it. `made` is what a function makes of them on a way with no call behind it; of what it doesn't make, seeds for unknown callers want nothing, a known insn that reads it still counts. Checked by `unsaid` with a scan of its own (`own_fprs`, `own_res`), of a function that is part of this one too; planted (`ARP_SAVED`, `ARP_TAKEN`, `ARP_MADE`, `ARP_THRU`) in `aot_reads`, `aot_find`'s `t_own`.

**What isn't a read** (`kept` above, `varargs`, `halves`; on, they need `sums`, none needs an assumption of its own: `kept` goes by `context_private` and `os_transparent` like the carry).

- `varargs`. A function with variable arguments saves f1-f8 if cr1.eq is set. The way up is done a second time with the branches on that bit decided, as long as it is the caller's: what is read then no more is `va`. A call in whose block the last writer of cr1.eq is a `crclr` (`crxor` or `crandc` of a bit with itself) doesn't read `va` (`aot_site.nofp`). A call whose bit isn't known, or through a pointer, does. What the convention hands over in a register is still what is in the slot at that time: who is called may be left and puts it in the context, and the caller's ways in go by what is there.
- `halves`. An instruction that only makes registers reads nothing if none of them is wanted. A paired one is two: the first half of `ps_sum0` is made of fA's first and fB's second, its second half is fC's. cr fields count by the bit, a `crclr` is made of nothing. The FPSCR is a result like another but with `--fp fast`. Going up, what a return leaves may be wanted by any caller, so every result there counts; once the way down has said what each function leaves that somebody reads, the way up is done once more by that, and the way down again (last: `ASV_NEED` goes by it). A third round changes nothing. `psq_st` with its W set reads ps0 alone. The ways in, the maps and the stores in front of events go by the same (`aot_half_at`, in `P_gdead`; the JIT goes by the table).
- With `lr_paired` off: a return that isn't shown to be to the function's own lr may be to anybody, all that the function didn't write is read there, and so at the calls of it.
- Checked in the finished code (`unsaid` in `aot_enter_valid.cpp`): the reads are collected once more from the finished rows and the guest's instructions, with tables of its own; a slot read at the entry that `in` hasn't, one read behind a call that the callee's `live_out` (behind a pointer: `obs_out`) hasn't, and a call that leaves out a carry or `va` without the reason for it are errors. Who gets to a function it finds by itself, up from the function (`a_guest_of`); a call whose row has no list of what it reads (one that saves for somebody) is asked by what the analysis took it for.
- Test: `aot_reads`. Random programs of three threads with yields, a handler that goes on with somebody else, loops on a scheduler or waits for the next interrupt, functions that stop, varargs, paired floats, run by the interpreter as they are and with junk in all that nobody is said to read, at every call and behind it; `aot_fuzz` does the same with its programs. Each rule made wrong (`aot_reads_plant`) is found both ways.

**`junk`**: to see a wrong assumption in a run. For each function whose unknown callers are only assumed to read less than all, the standard entry's thunk writes a pattern (`7FF8BAD0` + the slot's number, both halves of an fpr) on the way in to the scratch registers (r0, r3-r12, f0-f13, ctr) the assumption says the function doesn't read (and writes, or nobody reads after it), and behind it to those nobody reads after it. Direct calls don't go there. The compares, ca and the like aren't filled, neither is anything for `carries` and for functions with an `in` / `out` line: a wrong line of that kind doesn't show. A build with it is for tests only.

Tests: `aot_find` (t_edges), `aot_fuzz` and `aot_frame` (calls through pointers that may go anywhere, functions anybody calls, `as_observed`, `junk`).

### Functions done at the call, as it is done (`aot_hle.cpp`)

`fn ADDR hle NAME` says that the function at ADDR is one of the table (`kHle`). A name that isn't there is an error. `crc=X len=N`: the line counts only if the first N bytes have that crc32, else it is said, with the crc found, and the analysis goes on without the line. What such a line gave is `config` in `assumed`.

| name | in | out | how | guest cycles |
|---|---|---|---|---|
| `sqrt` | f1.0 | f1.0 | `fsqrt`: vsqrt.f64 | 1054, or `cycles=` |
| `memcpy` `memset` | r3-r5, memory | memory | `hcpy` `hset`: a C call, in native code by `bl` (`aot_hcpy`, `aot_hset`), no site | by the length and the alignment, newlib's plain C routines, or `cycles=` |

- **At the call**: `fn_call` in the lifter asks `lift_env.hle` first. The op stands in the block like any other, no context is written for it, then `gcyc` takes the cycles off the clock. lr is set as the `bl` does. A `b` to the function (a tail call) is the op and a return.
- **What the function would have changed** and the entry doesn't write keeps its value here. So a call is done only when none of that is read after it (`aot_hle_refuse`: the caller's liveness, with its `live_out`). Else the site stays a real call, the header says which registers: `hle      sqrt@80010000 memset@80010040:not(r9 cr6)`. Refusing one makes more live, so it goes round until nothing changes. `hle_abi` looks inside the calling function only; it goes with the line (`assumed` has it where a call was done by it), not with a `strict` one.
- **`sqrt`** only with `--fp fast`, and in code for rounding to nearest without enabled exceptions; IEEE's result is one value for every input there, so are zeros, infinities and subnormals. A nan is a nan, its bits are the host's. FPSCR isn't written. The routine's cycles depend a little on the input, one number stands for all (decided).
- **`memcpy`, `memset`** give 0 when they did nothing, then the function's own code is called, a cold way: a range that isn't plain RAM all through (mmio, the pipe, locked cache, the EFB, past the end), ranges that overlap, a length of more than 4096 cycles (no event is looked at meanwhile), or while cache maintenance is queued. Their record is the function's own with its real `in` and `out`, for that way.
- The function itself is compiled as before: unknown callers and refused calls go there, nothing stands around it.
- A new one: a row in `kHle`, its op in `ops_hle.def` with the `ev_*` for irint, a select row or none (then it is a C call), its guest routine in `tests/aot_hle_test.cpp` (`hle_put`), and with that it is in the random programs.

Tests: `aot_hle` (the ops against the C library and against guest routines made for it; which sites are left and why; config lines), `aot_fuzz` kinds 4 and 6 (int, fp fast, with calls of the three), `aot_a32` (`NGC_AA_HLE=1` only those programs, `0` only the others): on ARM it compares the clock too.

### Small functions in their callers, as it is done (`aot_inl.cpp`)

A small function becomes part of who calls it before anything is lifted, so every pass after that sees one function. `aot_prove` decides last, when all is known of every function (`aot_site.inl`); `aot_form` puts the bodies behind the caller's blocks (`aot_cur.in`: whose instructions are where, which call they are in).

**Which can be.** Only one that nobody leaves: then there is no place in the body, no map has to say that the guest is inside of the call, and there is no way in to make (AOT-FILE.md 5.6: "a leaf whose body can't be left needs nothing"). It is tried out: the function's own IR, with the passes, must have no op but the time at its blocks' heads and the return that may leave. Where the time is looked at is loop heads only, so a body without a loop just charges its cycles. If the body in the caller has such an op after all, the build stops (`inline: OP at PC may leave a function that is part of this one`).

| what | what is done |
|---|---|
| calls itself, directly or by others | stays a call |
| changes r1 (has a frame), saves or restores for its caller | stays a call. The bulk: in Crash six of ten direct calls. Their bodies call others, so they can be left |
| brings a context back, `context_switch`, `in` / `out` lines | stays a call |
| changes or keeps lr | stays a call |
| has a loop, a jump table, a call that isn't inlined | stays a call |
| a jump to a small function at its end | both are part of the caller |
| reads what its caller left on the stack | stays a call |
| varargs' cr1.eq | a value like any other: what the caller set decides the body's branch, if it is known |
| an `hle` line that counts | done as the line says. One that was refused is a function like others |
| doesn't return, shares code with another function | stays a call |
| `sc`, `mtmsr`, `lwarx`, a psq with an unknown GQR, .. | stays a call. A device at a known address is no reason: it is read by C, nobody leaves |
| a conditional call, a call through a pointer | stays a call |

**Which are**: up to 12 instructions (the `blr` too) everywhere, up to 24 if there is one place, up to 48 in a loop, 96 with the config's line; the calls in the innermost loops first, the smallest first, until the caller has twice its own instructions and 256 more. There are no counts of a run to go by. The callees come first, so what is in a small function goes along. A call that named a variant gets the variant's body.

**What stays as it was.** The program's tables: the call is still a site of the caller. So `in`, `out`, `live_out` and `known` of the function's own code count the calls that were inlined, and the function itself is there as before for whoever comes by a pointer. lr is written as the `bl` does it (and goes, if nobody reads it). The instructions keep their addresses and their cycles, the clock is the same to the cycle. A variant whose calls are all inlined, and those of who is left, has no code (`skipped  all its calls are inlined` in the .sum, not in the list of the known limits).

**What the passes have to know**: a G block with `BF_INL` ends in a `bl` that goes on in `succ[0]`; a `blr` with a `succ[0]` goes on there. `BF_PART` blocks may not leave: a float at a known address that isn't RAM goes the slow way instead of the interpreter's. Who asks what is known of an instruction asks for its owner (`aot_owner(gi)`), who asks where the function is asks `aot_call_pc(f, gi)`. A pointer the body was given may point into the caller's own frame: its accesses are `ptr` ones, and the caller's frame's address is out.

Measured on an estimate, no run (`aot_weigh.py`), without the pass to with it: Crash 1.250 to 1.224 instructions and 1.819 to 1.786 cycles a guest instruction, NUMERIC SORT 2.20 to 2.16, FOURIER 2.74 to 2.68, the other tests of nbench the same. Crash's code is 2 % bigger, its records 9 % smaller: a call is a place. The validator had to learn what two stores in one and a float's bits out of half a pair have: only in a function this big does somebody read them back.

Tests: `aot_find` (each row above, the config, the ir's calls, a body that may be left refused), `aot_fuzz` and `aot_frame` (one program in three calls four small functions: with ways around and back early, with a pointer into the caller's frame, with a jump to another at the end).

### The third, as it is done (`aot_pipe.cpp`)

The position of the gather pipe (`r11 - gp_fill` in A32 code) is a value from one write to the next, over blocks.

- **A region** is what lies between two writes, on some way, with nothing in between that may look at `gp_fill`: calls, interp, exits, time, memory ops that don't go through the fastmem rows (the others may stand in it, see below). `gp_open` in front of its first write, `gp_done` or `gp_close` (a look too) behind its last. A write is `gp_put*` at a fixed offset; where ways with different counts meet the longer ones step (`gp_adv`); 64 bytes at most between two looks (`gp_chk`).
- **Event heads** end a region, unless the allocator can hold a value over them: then the head has a `gp` entry in its map, and a loop has one look an iteration. With the allocator (`alloc`) that is what happens. With `nopass alloc` `P_pipe_off` closes the position before each head and opens it behind (`a32_gpend`). A loop that writes nothing is never held over.
- **An access that may be the hardware** has the position in its map, and as a last operand of its A32 row. The slow path (the fault handler, irint too) settles the pipe with all bytes before the access, runs it, puts what is left aside and sets `gp_lim` to 0. The code goes on writing where it was: its register stays what it is, so the allocator has nothing to bring back. The next look is cold then and joins the bytes. That is why the last look can't be left out when an access came after the one before (`gp_close`, not `gp_done`), and `gp_lim` 0 is never seen by the JIT's code: a region ends with a look.
- What a slow access that *writes* the pipe adds arrives at the next look: a read of the PI's write pointer between the two is a burst short. The runs the JIT makes are the same.
- **Neighbours** aren't stored together. `gp_fill` has any alignment, and `stm`, `strd`, `vstr` fault on an address that isn't a multiple of 4; what is left (`vst1`) needs an address and a move from the core registers. In Crash all word writes come from core registers, one `str` and one cycle each.
- The validator goes over all ways of a function: every write follows the last without a gap, never more than 64 bytes without a look, the same offset on all ways into a block, nothing that may look at `gp_fill` while a position is open without it in its map, no end without a look where one is due. In the final form too, where the position is known by its register.

`aot_pipe` (unit test) runs random leaf functions with loops, branches and pointers to RAM, the PI and the pipe, as IR and as A32 code in the runtime, with real faults, bursts and events, the ring armed and not, wrapping, and with a consumer thread behind a full ring; `aot_fuzz`'s fourth kind has calls that write the pipe too. `NGC_PI_N` / `NGC_PI_BASE`, `NGC_AF_KIND=3`.

### Values over the whole function, as it is done (`aot_share.cpp`, `aot_hp.cpp`)

One pass, `share`, on M in SSA behind the block passes, in four parts. AOT-STAGES.md, stage 5, has the reasons.

- **Values**: a pure i32 row with the same operands as one in a block that dominates it is that one. Not what is made again in 2 instructions (`RM_CHEAP`), not a sum with a constant (it goes into an access's offset), no compares, no floats (a name for one has no register yet).
- **Loads** of the same address and size with nothing in between, on any way, that may write there. An event test, a call and an op that isn't known kill them all, but for the own frame's under `stack_private`; a store kills all but what is apart from it off the same root, or frame against anything else. A gather pipe write kills nothing.
- **Tests for RAM**: what is loaded by a pointer may be a device. A test (`root + k + 0x80000000` below RAM's size, 3 instructions) goes to the head of a block with an event test where the pointer is there already, before the block has done anything; a miss leaves with `EK_PRECOND` at the block's pc, and the block runs the JIT's or the interpreter's way. Only when it saves more than it costs, by weight. 0xC0000000 addresses miss too. No row of its own: `add`, `cmp4u`, `crbit`, `cbr`. Not at a head where `dse` left a cr field to the event's state map.
- **A miss** leaves at a block's head as the event does: the state is the event's (what `dse` took out only for the way on is there), the clock is the block's start. The interpreter does the block. Who enters at a head with a test (`BF_TEST`) comes in front of the test, and behind it there is no entry before what was tested is done.
- **Tests for RAM in front of loops**: a pointer that is the same all the time, or that steps by at most 64 KB with an access every time around, is tested once, before the loop: from RAM it can't get to a device without an access outside of both first. The loop's head has `BF_RAM`. Nobody comes back into such a loop from the middle (`an_points` gives no entries there), as who does hasn't made the test; the design's test at the resume entry isn't made. When the test fails, `EK_PRECOND` leaves the whole loop to the interpreter. No such test for a loop with calls in it, or with a load that isn't made every time around: the first could be left for good by one event in a callee, the second be thrown out for an address the guest never reads. What is left has a price: an interrupt that is delivered in such a loop gives the rest of its turns to the interpreter. Crash (when it was made): 72.9 % of the CPU thread's time instead of 74.4 %; `assume ptr_ram` (no tests at all) would be 72.6 %.
- **The own frame's loads** are shared over calls and events only under `stack_private`, and only while its address isn't out (`address_out`; an array of the own frame that a store may reach by an index counts as reached). Without the assumption they are like any other memory.
- **Loops**: what is the same every time around and more than 2 instructions goes in front of the outermost loop it is the same in, 8 values a loop (4 with a call in it). `i * m` becomes a sum; the resume points make the product again (`rmk`).
- **Two singles at a time** (`pairs`, `aot_pairs.cpp`, `--fp fast` only): what matrix and vector code does to one float after the other, NEON does to the two of a d register. Looked for in a block, between two calls, from the stores up: stores to neighbouring words whose values are made by the same ops, down to neighbouring loads or to one float for both (`vmul d, d, d[x]`). Two stores the guest makes with the upper word first go to RAM too (`float_ram`), also right behind each other. A function has room for 64 tests for overlap and for RAM; what comes after that stays as it is. No function is looked up by its shape as a whole: 4x4 products, a vector by a matrix, scales and sums all come out of it. A float somebody else wants stays a single's row too; what is left in insns, all in all, says whether it is done.
  - Order: a pair is loaded where its first word was and stored where its last one was. What is in between has to be apart from it: the same root, the own frame against anything else, or a **test for overlap** in front of the block (`root - root + k` unsigned above the length, 5 insns, at most 4 a block). A miss leaves there with `EK_PRECOND` before anything is done, as a test for RAM does.
  - A pair's row says which other insn it loads for (`FMA_TWO`, `FMA_LOW`, a32_sel.h): the ways' validator takes each word at its own insn's address, and has the tests for overlap (`far_t`) to step over a store.
  - Not looked at, for the general NEON pass later: loops (two rounds at once), values that go over a block's end as pairs, four at a time (the A9 does q registers as two d's, only the insns are fewer), i32 and doubles, a sum over a pair's two (`vpadd`), lanes crossed (`vrev`), a test for overlap anywhere but at a block with an event test.
- **Host pointers** (`hptrs`): `hptr` (guest address to pointer), `hpadd` (a step, in guest direction), `hpea` (the address back). An access keeps its row, its address is `hpea %h` and an offset, and `a32_mem` takes the pointer from there; so fault records and the encoder are as before, and an access that wants the address after all gets it (`sub`, `sbfx`). In a loop the pointer steps with its root, by at most 64 KB, with an access every time around: up without an assumption, down with `ptr_down`; else it takes `ptr_segment`. A loop whose start and number of passes prove that it stays in RAM gets no exception: `trips` is an estimate for the weights, not a proof. Over blocks a pointer serves the accesses it dominates when that saves more than a register over the calls between costs.
- **A guest register that only follows a pointer**: when the loop's root is a guest register nobody in the loop wants but the accesses, it isn't stepped. root + pointer is the same all the time (a host pointer falls as the address rises): `hpkey` makes that key in front of the loop, `hpval` (key - pointer) is the register for whoever asks. `promote` makes a map entry `hptr` of it, two operands, so nothing is left in the loop but the pointer's step. Entered again in the middle, the key is made of the slot, and of the same address as the pointer it goes with (of several pointers the highest, the others are made from that one by adding): `hptr` drops the address's top bit, and behind the last pass of a loop that went down to RAM's first word the stepped value lies on the other side of that bit; made of two addresses, key - pointer would be 0x80000000 off. `aot_enter_valid.cpp` refuses such a pair (`way_in`), and any other pointer into the same memory that isn't made from the key's address (the stack's, next to a loop over the stack): that place has a side block then (nbench: 1 % more bytes, all of them ways in). Test: `aot_share`'s `t_low`. Then the step costs nothing, one access is enough to be worth it (a search through a table), unless the loop says itself that it runs only two times (`trips`: a phi from a constant to a constant).
- The validator: an `EK_PRECOND` exit of a whole function leaves in the middle of it, so all of the state must be in the context there (a JIT block's is before anything has changed).

Not done: values that are there on some ways only, results that are only wanted behind a loop, loads out of loops, a stored value for a load in another block, a scaled index in the access (`a32_hldx`), floats but for `pairs`.

Open: the 64 KB guard makes the **first** access past the window fault, the handler does it by its guest address. A loop that goes on then steps over the guard in the end, where the guest's address has wrapped to 0. No sane program does; the runtime's handler should leave the function there rather than return into the loop.

### Registers over the whole function, as it is done (`aot_promote.cpp`, `aot_sink.cpp`, `aot_alloc.cpp`, `aot_alloc_valid.cpp`)

The design is stage 2 of [AOT-STAGES.md](AOT-STAGES.md), with what came out different. In short: `promote` turns guest slots into SSA values with value maps at the sites where the guest may leave, `sink` cleans up what that leaves, select works on SSA, `alloc` gives the registers, a validator that knows nothing of the allocator compares the result with what it was made of. The JIT has none of it.

- A function the allocator gives up on, or its validator refuses, stops the compilation.
- 255 spill slots, as many as the function wants (the encoder goes past `vldr`'s reach by r12). A map names a slot in a byte for some kinds: values that need that get the first 95 (`sm_sp`).
- What is in a register at a block's head is a line `h_phi` with `hr=`, or `aux` for a spill slot or context slot. They make no code.
- The times are on the screen only (`alloc's time`), so two runs' .sum are the same.

### Loops, as it is done (`aot_unswitch.cpp`, `aot_order.cpp`, `aot_alloc.cpp`)

- **`P_unswitch`** (M, behind `share`): the tests of an inner loop without calls that don't change in it are made once in front of it, and the loop is there once for each way they come out: at most 5 ways, 400 rows more, 32 loops of a function. A test that hangs on another is only in the ways that get to it. One of the ways (the one with the most rows) stays the loop, with its ways in; the others have `BF_COPY`: the guest's addresses in them are entered in the loop itself. When it has no way in anyway (`BF_RAM`, `BF_NOENT`, a variant) all are copies. Behind the loop each of its ways out has one block where the copies meet, with a phi for each value that is wanted there.
- **Weights**: a way out of a loop is taken one time in eight, for all the phis there once (`P_bits`). A loop in a big function counts as one that runs, however far down it is.
- **What a value costs in a register calls take** depends on how often such a call runs against the block (`xw`, `over()`): a call on a rare way in a loop doesn't push the loop's values out of the free registers. A register the function would have to save costs what the saving costs against the block's runs.
- **A phi that gets its value from behind a call** is in a register calls leave alone from the start: no move each time around.
- **Constants** in the rows of an inner loop without calls are one value in front of it (`lift_k`). It takes a register when one is left over, else it is made at its use as before.
- **The moves of a way back** stand in front of the loop's branch when nobody on the other way has a value in what they write, and that way runs so much less that it can pay for them (`in_front`). Else they are a block of their own, with a jump.
- **`aot_order`** (at the emitter's layout): a loop's blocks are turned so that the last one has a branch that leaves it. The jump back is gone.

`aot_weigh.py` spreads a guest block's runs over the copies it is in, so that each guest block of a loop comes out with the runs it was counted with. Which copy ran how often isn't measured: with tests that split a loop unevenly it is a guess.

### The selected rows once more, as it is done (`aot_comb.cpp`, `aot_early.cpp`)

On H, in SSA, before the registers are given. Each is per block.

- **`P_idiom`** (M, `aot_idiom.cpp`, before all others): `neg ; addic -1 ; subfe` of a value with one bit is that bit; `x & ~m | y` with y known to lie in the field m is `rotlmi`, a `bfi`. With `--fp fast` a negated operand of a single's sum or of `fs3`'s product goes into the operation (`fneg` in front of a loop of `fmadds` is `vmls` in it); only a nan's sign can differ. Of doubles in `fast` alone, not in `safe` (code looks at their bits as integers). `mfcr` puts two fields together at once: the context has a bit a byte, so two words, one four bits higher, go through `crpack`'s sum as one does (`a32_sel.cpp`). Not done: only those fields an `mtcrf` reads back from the frame, a `fctiwz`'s low word alone where only that is loaded again. Both need to know that nobody else reads the place (`pure` in `aot_flow.cpp` has it for saves) and the ways in would have to know that the rest of the word is anything; about 0.15 points of Crash by the weigher.
- **`P_lanes`** (M, `aot_lanes.cpp`, behind it): which halves of each pair somebody reads, back from its users over phis, `fp2` and the like lane by lane, `ps_sum`'s across. A pair put together for one half only is the pair that half came out of, another one with it in the same place, or twice itself. The conversion, the load with its look and the move for the other half go with the next dce.
- **`P_copies`**: words loaded off one pointer that go into the pipe one behind the other are one row, `gpcp`: `vld1` and `vst1` of 16 to 32 bytes through d27-d30. It stands where the first of them was written.
  - From the first load to the last write there may be only pure rows, charges, loads and pipe writes. A load that stays between the writes says how many bytes the guest has written there, fewer than the buffer has: what is too much is written again when it leaves. The checker of the position takes that for loads only.
  - Each word is read once. When the pointer may be a device's (not the stack, not a constant RAM address) no other load may lie between the first and the last of the loads.
  - A word in the middle that the guest writes with another value, but loads all the same, is copied and written over by its own row.
  - Words somebody wants besides: of RAM their loads stay. Up to two that are only wanted as singles (an `lfs` whose register lives on, behind the loop most often) stay in the vector: `gpcps` goes through d0-d3, so they are s registers and cost nothing. One of any other kind comes out by `gpcpw`. More than that: fewer words at once.
- **`P_fold`**: a shift by a constant that only data processing rows of its block want is their operand (`add r0, r1, r2, lsl #3`), also when they aren't next to it. A compare with 0 that only eq and ne are asked of is gone when the value is a sum made in the block and nobody has the flags in between (`adds`), or is a `tst` when it is an `and` nobody else wants.
- **`P_early`**: `h_stctx` and `ltst` go up to right before the last row of the block that wants the value, or to its head. Its register may be that row's result, and values that were kept only for the stores at a return needed slots. Not over a load or store of the slot, not over a look or mark of the same register; `ltst` not over anything that may leave or go to C (`aot_quiet`), because C makes doubles of what the marks say. A moved store keeps the guest insn it was made for, so who asks a block's first row where the guest is (`aot_enter.cpp`) looks past stores and what the allocator put there.

- **Known bits** (`known`, `aot_known.cpp`, before `fold`): of each word the bits that are surely 0 and surely 1. A mask or a zero extension that changes nothing is its operand (only one of the same type). It may not know more than the entries' checker finds out by itself (`clear_of`, `alu`), or right code is refused and the build stops: nothing of phis, and nothing of a value behind a place where ways meet, where the checker gives it a new name. So it goes over blocks only as long as one way leads there. Left out for that reason: what all ways of a phi have, copies of the sign, and words that come out constant (a shift's 0, whose ca the checker keeps as what it is made of). `aot_share`'s `t_ints` plants a mask that goes wrongly.
- **`P_unit`** (`unit`, `aot_unit.cpp`, after `P_early`): which unit makes what a pair is made of. The A9 hands a VFP result to NEON some 8 cycles late (12.1 cycles a pass against 4.1), a half written by `vmov.f32` and a copy by `vmov.f64` too; `vldr` and `vld1` in front of NEON cost nothing. So:
  - A single that goes into a pair is loaded into both halves (`vld1.32 {d[]}`), or next to a 1.0 (`vmov.f32 d, #1.0 ; vld1.32 {d[1]}`) if (x, 1.0) is all it is for. The VFP reads it as a lane. A constant is in both halves, by NEON's `vmov` if that can make it.
  - `+ - *` and a product with a sum of singles are a pair's if only pairs read the result and nothing in it is the VFP's. `--fp fast` only: NEON takes denormals for 0.
  - A pair is put together by one NEON instruction (`a32_fppn`: `vdup vext vrev`, two for some; `a32_fpin`: `vsri vsli` into the pair that ends there). What the VFP has made is put in both halves once, right before the first pair that takes it, so that other work stands in between.
  - The VFP puts a pair together as before if only stores read it, or if it has made both halves and nobody else wants them in a pair.
  - `fctiw(z)`'s integer, if only it is read, stays in an s register: `vcvt.s32.f32 s, s ; vmov r, s`.
- **`P_ftemp`** (`ftemp`, `aot_ftemp.cpp`, M, after `P_fp`): `fctiwz ; stfd n(r1) ; lwz n+4(r1)`. The load has the integer already (`share`), the store into the own frame goes. Only if every read of these bytes, anywhere in the function, either is such a load in the store's own guest block with nothing between them that can leave, or has its bytes from other stores in its block; and only if all accesses to the frame are at known places and nobody else has its address (`stack_private`, `fctiw_low`). `aot_ftemp_valid` looks at each store left out again when the code's rows are final, from the store on over all ways of the guest's blocks, and refuses the function if somebody may read it: the checker of entries follows the guest's own stores and would not see that one isn't done.
- **Pairs in registers** (`high`, in the allocator): d16-d30 first, as no callee keeps them and they aren't saved, d0-d15 for a pair whose halves are used as s registers (`a32_p_low`, over all of its phis; a hard rule that `aot_alloc_validate` checks too) and, if there is one, for a pair that is tied to become such a one. The rows that put pairs together have no scratch in d7 any more, which is what pushed values out of it by `vmov.f64`.
- **Carry** (`carry`, in `fold`): `adds ; mov ca, #0 ; movcs ca, #1 ; cmp ca, #1 ; adcs` is `adds ; adcs` when nothing between them writes the flags or calls (`HF_WF`, `HF_CALL`: looks at the time, whatever has a cold tail). `cmp r, #0` for eq / ne goes behind `adds`, `subs` and `sbcs` whose carry is asked for in between too, and behind a `lsr` (`lsrs`, the one new row). Not over two stores or more: a store that isn't RAM is patched, and keeps flags somebody wants with 4 insns more. 3D_Light1 writes vertices into the pipe by a pointer nobody knows for one, and ran 1.3 % more insns for it before this, 1.8 % more when only the compares whose carry went out of the loop did it (the cost model doesn't see it: run it). A sum's carry that is wanted only behind its loop (`addic.` counts, and CA is stored at the end) isn't made in it (in `sink`): behind the loop it is the carry of `((x + c) - c) + c`, made of the sum, three insns there for two each time around. Only for a constant c, and only if nobody in the loop wants it, a place it can be left at included. Crash 141 of them, 0.2 % of the CPU thread by the cost model.
- **Ties for pointers** (`near`, in `a32_mem`): a group whose pointer would save nothing gets one, unless it is a single word. By the cost model only; a single word too was tried (3D_Light1 +0.9 % cycles, it takes a register where `[fp, -ip]` takes ip), and so was sharing over blocks at a tie (Crash +0.3 %).
- **Compares that an earlier branch has decided** aren't folded: in Crash 851 cr fields and 149 branches are, and 0.07 % of the CPU thread's estimated cycles hang on them (the branches run practically never); the entries' checker would have to carry what each branch says of its operands.

### The function's frame, as it is done (`aot_frame.cpp`, `aot_charge.cpp`, `aot_enter.cpp`, `aot_nat.cpp`)

The design is stage 1 of [AOT-STAGES.md](AOT-STAGES.md). `P_frame` makes a final function native: a line `frame saves=r4,lr,d8 slots=1 ret=paired` in the text (`nfn.fr`), and rows for what was a site.

- **Rows** (`ops_a32_frame.def`): `a32_prol`, `a32_call` / `a32_calli` (`bl`, `blle` to the stub), `a32_tail` / `a32_taili`, `a32_fchg` and `a32_fret` (the last charge's flags are the caller's look at the time), `a32_gblk` / `a32_gchg` with the cycles they charge, `a32_sw` / `a32_swc` (a table of branches), `a32_stk` (a function in a recursive group, or with calls by pointer, looks whether the host's stack has room).
- **Registers.** `P_frame` runs behind the allocator and takes what it left over. A table's index register comes from what is free behind the compares; a compare of the chain whose registers somebody wants later keeps the chain. When a tail call's moved stores take every register there is, the call's target waits in a spill slot of its own.
- **The prologue** is in the block that dominates everything that needs it, never in a loop or a table's case, and no block is come to with and without it: each may be left. A function that needs nothing has none.
- **Code**: functions are put into one module (`an_add`), `an_link` adds the shared stubs, the branches between them and a table of the guest's code for calls by pointer: a word per guest instruction. A stub is reached by `bl`, its return address finds the site's record, there is no word in the code. The registers are saved on the host's stack by the stub, not off r11 as the design has it.
- **Leaving**: `an_c` writes the site's map to the context, brings back what the frame saved, goes on with the caller's site, until the dispatcher. Time up with nothing to deliver goes back into the code.
- **A compare that waits in a map** (`cr5:cmps:..`) takes so as the context has it when the frame is left. So not at a site whose callee or own instruction may change so: the field itself is there. And not where so is dead for the guest and the map doesn't list it: the context has an old one.
- **Entering again**: at every place the code can be left, by code behind the functions: see "Ways in" at the end.
- **The maps are checked against the code** (`aot_enter_valid.cpp`, asked by `an_begin` for each function written, always in `--analyze` and in the random tests, a refusal stops the compilation as any other). It knows nothing of `an_points`, `P_promote` or `P_hsave`: it follows by names which value is in each register, spill slot and context slot over all ways, and does the guest's instructions next to it. A way in: every place that is read behind it, the context's old words too, gets by the map what it has on each way through the code; no cycle is charged ahead; r1 is as far below as the record says, the return address is where it says; nobody comes past a test for RAM. A way out: the map and the context have all that is read from there on, or by a way in that asks for it. The clock: `site()` compares its own count with the one made here.
  - **What it can't prove is an error**: function, node, what, and `(a way shows it)` if a walk along some way of the code had two different values, `(not proven)` if none did. Of 3,360 random programs (1 to 420 of each kind) 4 are refused so, of 1,600 from 500,001 and 800 from 600,001 none, after what those had shown was mended, of 800 from 700,001 2. Of 4,800 with other `nopass` sets (`NGC_FR_SALT` 1 to 3) 3 are. They are integer values and conditions that a loop carries in another form than the guest does; for one (pipe, 700,047) a walk shows a difference, in a cr field that a loop loads, changes and stores for nobody. All 8 programs ran right on ARM without the checker, so they are the checker's limit as far as is known. Settled since: two `psq_l` of one address, `ps_sum1` twice around a loop, `crorc` of a bit with itself (the checker's limits), a compare of a constant in a map and a register with two names in one sum (`alloc`'s, right but not to be proven). Settled later still, each a limit of the proof and not wrong code: int 1,105,010 (cr2 at a return: a cr field two ways bring, with another `so` than theirs, had two forms), fp fast hle 1,105,006 (f7.1 at a call: the sum of a `ps_sum1` was known in one of the two rows that can make it). fp exact hle 953,011, int 900,100 and 920,120 and pipe hle 930,060 (`NGC_AF_NOPASS=0x41A91030`, salt 5) are let through. The last one's refusal was about a way in, and a way in that can't be shown to be right is not made since; whether two loads of one double still are the same is asked by `twice` wherever a place goes by both. Pipe hle 1,210,007 and 1,210,045 (f1.0 at a return behind our `sqrt`, with `ps1_single`): the row of the root had no value of its own in the checker and took the one of f1.1, which is stored with it; it is the call's f1.0 now. Left: int 1,200,120 (xerbc at a block of 1,400, two masks of sums over many meeting ways, "not proven"; refused by the builds before too, and right on ARM without the proof's answer), fp fast hle 1,520, fp exact 900,120 (`so`, a stepped r3 at a head), pipe 960,061 (r10, a load kept over stores) and fp fast 960,131 (r7, a halfword loaded that an insn before has made in another form), both right on ARM with the proof's answer left out, fp fast 970,121 (f1.0 and f5.0 in a function of 11,000 rows; right on ARM where it isn't stopped by a second such question), and with `NGC_AF_NOPASS` fp fast 940,077 (0x1C9E3113, cr5) and pipe hle 940,020 (0x51CA2F3D, r23). 940,077's message has "(a way shows it)" and yet isn't one: the row of a `ps_neg` is taken for the insn's value of another round of its loop, the code is right by reading. With the proof's answer left out all of them were run on ARM and do what the interpreter does. Three more came with the loops' changes (fp exact 820,041 and fp fast 820,032, a float a loop carries in another form, with four `NGC_FR_SALT`s each; pipe 910,020, slow to check); their code ran right on ARM without the checker. The proof goes twice around a loop first and eight times if that isn't enough: with eight at once it could run out of room. The slowest seen is int 936,033 with `NGC_AF_NOPASS=0x4720050`: 17 questions that use up all pairs (`EV_PAIRS`), half a minute, and it is let through. What takes the time is kept from one question to the next: a value along a way for the whole function (`Y.kept`), two sums that were tried by what they are made of (`sig_of`), the ways in by their row. A way in asks each value of the code against all the guest has; those questions stop after 256 pairs (`EV_BRIEF`), and a load that may be from the frame or from memory counts as another value there. A "no" to such a question only means that the place isn't joined. When the second round's branches were merged, int 1,000,001 was refused though right (a cr word in a host register where ways meet that all bring one). So was int 1,030,017: `orc` of a register with itself is all ones, the lifter says so and the checker didn't (`eqv` alike). Later, with more asked of them (below), 4 of 1,920 from 660,001 (60 at four places of each kind) are refused, the same 4 as before. Faults planted in the maps and stores of finished functions on ARM (320 runs) showed what it let through: a map that takes a register a call has clobbered, a compare in a map (its value was never looked at), a slot in a call's map that the callee changes and puts back, a slot not stored in front of a tail call though the caller reads it, a slot written that the summary doesn't list, another register as the pipe's position. Each is an error now (`t_checked`). So is an address of the function's frame that a call gets in r3-r10 where the analysis says nobody else gets to the frame (no `AFN_ESC`): the callee may write there, and a word of the frame would be taken for unchanged behind it. So are two more: a word loaded by one pointer taken for half of the double stored by another with the same offset (that also refused a right function, fp fast hle 1,100,004), and a device's word a loop's copy has read taken for the one read after it. All images, nbench and our dols pass, one function of cube_tex with all five heuristics on does not (the guest's stores to the gather pipe are ram's here unless the address is known).
  - **Taken as said**: a row does what its op says; a row made for an instruction, with its kind of result and not on the way to it, has its result (a wrong sum in the lifter isn't seen); the effects of calls, `keeps`; values known at entry, r2, r13, the gqrs, what `aot_flow` knows at a block's head; `stack_private`, `ps1_single`; how fp instructions round, but for a double that is made a float. Two sums are the same if 44 tried values say so (eight of them small numbers; it was a dozen, and with four words of all kinds two neighbouring bits of one word passed for one: `so` for `ov`, wrong code), and values at the edges of the compares and `cntlzw` in them (one below, the same, one above, as far as the compared sum can be turned around to one of its places: not through a product, a cr field or a byte's range), and where an added or subtracted sum changes its sign or carries (an overflow is there for a few values of 2^32 only), each with the single bits all clear, all set and as they come (`so | overflow` shows nothing while so is set); that isn't a proof. The tried values begin anew with each function, so a function is judged the same whatever was built before it. A row that belongs to no instruction and that nobody can name (a loop's carried value) takes the name the first store or map gives it: a wrong place there is only seen if the value is told twice. A context store alone is no error, what it left is looked at where the code is left: a slot the callers read and the function's summary doesn't list has to be as it was, or what the guest has.
  - **A told lr** (`CVF_TOLD`): who enters such a function from the dispatcher has it in the context, and a tail call may have left an older one there. The unwinder stores it when no frame in between says one. Whether nobody reads that lr as a register's value is asked of the guest's code (`told_ok`), and an instruction the interpreter does reads all of them: with `--fp fast` those are the fp instructions with a record bit and the paired ones whose GQR (or HID2) isn't known (what aot_fuzz fp fast 40,086 was once refused for, by its dump; the generator draws another program for that number now). Known and not mended: a tail call that tells its lr to a function that isn't in the code goes back to the dispatcher with whatever lr the context has. No random program has come by there yet.
  - **A variant that is left** goes on in the generic function. A branch the variant doesn't have may read a slot there that nobody reads in the variant, so the variant doesn't say it and the context has an old one. The generic function's ways in don't go by such a slot, not even for another that has the same value (`vary_ok`; `vary_by` goes over the guest's instructions of each copy). A place that needs it is not joined, the code runs on by a side block. When a variant is checked, each place it can be left at is held against what the way in there takes, and one that is missing is an error. The generic function has to come first, as it does in a file.
  - **It doesn't see** what `an_link` makes (thunks between conventions, variants entered from the context, the unwinder behind stubs), nor how the emitter writes a map.
  - **Cold side entries**: a join is one more `an_pt`: the row it joins in front of, the guest pc, as map what the entry has loaded. Nothing else changes: with all of it from the context, the map is the recipe. Side blocks that run guest instructions first are blocks that only the dispatcher goes to.
- **`lr_paired` off**: r12 is where the callee goes back to, the caller compares it with its own place and the time in one branch.
- **`charge`**: one row charges for all blocks between two places that look at the clock; each site knows how far it is ahead of or behind what ran.
- **Nothing here is loaded by the emulator.** The dispatcher (`an_run`) is used by the tests only. Who links code to run it clears the instruction cache over it (`an_link` doesn't); qemu never shows when that is missing.

**Three faults that made wrong code** came out when the second round was merged; each had been there before, each has a program in `aot_frame`'s list of those that are done again:

- An argument passed in a register, spilled, and never read again: a way in behind a call left its spill slot as it was, and the next map wrote that into the context. For a caller in the code that is his own business, for who came in from the dispatcher the context is the only place (`passed()`). A map's entry of an argument counts as a read now (fp exact 890,003).
- A way in had `so` made of `ov`: the dozen tried values above (fp fast 830,024).
- The unwinder put a cr field's constant of a map into the context as four bits, where the map has the context's word: 1 for F (fp exact 7; a variant whose r5 is known and goes to `mtcrf`). `a32_emit_map` always had it right.

`aot_frame` (tests) links random programs of `aot_fuzz` and runs them on ARM (qemu-arm) with the time up at random looks, some functions left out, unaligned accesses, traps, `sc`, `mtmsr`, returns to other places; the end is compared with the interpreter's, and each place the code is left at with the reference's pc and clock. On x86-64 it makes and links the code, parses each function's text back, and tests the maps. `NGC_FR_N`, `NGC_FR_BASE`, `NGC_FR_KIND`, `NGC_FR_WAY`, `NGC_FR_SALT` pick programs. The runs with "summaries sums" go by what the generator itself says of its functions (`af_sums`), not by the analysis; pipe 25 failed because that left out that a function gives the address of a local to a callee (`AFN_ESC`) and what calls do to memory. The code was right for what it had been told. The passes a program leaves out are drawn after its first runs, and on ARM those draw too: the same number has another set there than on the PC. What an ARM build refuses is had on the PC with `NGC_AF_NOPASS=0x<the nopass it prints>`; `NGC_FR_SALT` has other sets.

### Arguments and results in registers, as it is done (`aot_conv.cpp`)

The design is stage 4 of [AOT-STAGES.md](AOT-STAGES.md), "as it is done" there says what is different. `aot_conv_make` gives every function a `nir_conv` once the summaries are there; `P_conv` puts it into the M level IR in front of `promote`; the allocator, the frame and the linker follow it. A line in the text, before `frame`:

`conv in: r1=r2:both r3=r0 r4=known:0x20 f1.0=d3 lr=told out: r3=r1`

- **`r3=r0`**: r3 is in r0 at the entry (or, in `out`, at the return). The context's word is old. Values are what the slot is: a word, or a double for a lane. General ones are in r0-r3, doubles in d0-d7.
- **`both`**: the context has it too. For a register the function writes and brings back itself (r1).
- **`known`**: every caller passes this constant (`known` in the .sum). No register, no store at the call; the function makes it where it wants it.
- **`told`**: lr of a function that never looks at it, nor anything it goes on to. The caller's map at the call says what it is, nobody makes the address.
- **Rows**: `cv_get slot pl=r0` takes one at the entry or behind a call, `cv_put slot, val pl=r0` gives one to the call or the ret behind it (`h_cvget`, `h_cvput` on the H level). No code of their own: the allocator has the value in that register then (`h_fix_a`, `h_fix_r`), moves are its own rows. Only the allocator's may be between a put and its call.
- **What is passed** is weighed per slot: how likely the function reads it before it writes it (a load gone), how likely its callers have it in a register rather than in the context (a load made for it), a stack pointer in both places at one cycle. Up to 4 words and 8 doubles, the best first. Results: r3, r4, f1 where all that return for each other write them and some caller reads them.
- Functions that go on in one another by a tail call leave their results in the same places. A function whose first block is a loop's head, one without a summary, a context switch, and all of them with `lr_paired` off have the standard one. Recursion needs nothing: all are chosen before any code is.
- **A passed register that is never written** (`aot_conv_keep`) isn't in the ret's `in`: the caller has it still.
- **Who doesn't know** (the dispatcher, calls through pointers) goes through a stub the linker makes (`an_thunk`): arguments from the context into registers, `bl`, results back. Any caller's convention to any function's: what a call passes and what the function takes needn't be the same. `an_run` enters a function by its `std` address, the frame of a function that was entered in the middle returns through the stub (`back`).
- **Leaving**: a map says where a passed slot is as long as anybody wants it; the caller's says nothing of one the function changes. A slot in two frames' maps has one value (`an_st.twice` counts others).

Not done: pointers as arguments, r1 in a register of its own over the program (both measured, below), the registers a callee really changes (`clob`: a caller keeps values over a call in callee saved ones only), f32 as a form (stage 8), more than r3 r4 f1 as results, cr0.

`aot_fuzz`, `aot_frame` and `aot_a32` give functions other conventions than the choice's, any that keep its rules (`conv_mix`, `sums`); `t_places` breaks each rule of the text once.

### Pointers as arguments, measured and not built

The idea: a convention passes a pointer as `h` (r11 less the address in the window) instead of the guest's address, so that the callee doesn't make it again. Of 181 cycles per 100 guest instructions of Crash's final code 8.6 make host pointers, but few of those are made of arguments:

| made of | cycles | |
|---|---|---|
| an index and a base, in the function itself | 2.70 | `hptrs`, `share` |
| a constant | 2.18 | |
| an argument in a register | 1.62 | 0.26 of it r1 |
| several values that meet | 1.25 | |
| a loaded pointer | 0.59 | |
| a register out of the context, a result | 0.26 | 0.13 of it r1 |

`tools/aot_ptrs.py out.nir [--counts .. --minus ..] [--skip idle_loop] [-n 10]` makes this table and the next from the final code. What passing `h` could save at most, r1 apart (an access that makes its own pointer counts with what it would save):

| | cycles | of the CPU thread's time |
|---|---|---|
| all pointers of arguments | 1.47 | 0.37 points |
| .. in functions that only use them as addresses or pass them on, and all of whose callers are known | 1.16 | 0.29 |
| .. less the callers that have no pointer and would make it for the call | 0.43 | 0.11 |
| .. and the address can be said at an exit: the segment is known, or no map names the register | 0.36 | 0.09 |
| .. the segment is known (the stack, a constant, such an argument) | 0.20 | 0.05 |

These are bounds, not results: registers and moves are taken as free. Mostly the pointer is only moved from the callee to the caller. Counted once a block, 22 other games are alike: the third row is 1 to 5 % of all pointers' cycles (Crash: 2 %). nbench and nbenchf: nothing. For that the places would need a form of their own in the text, the allocator, both validators, the ways in, the linker's stubs, the unwinder and the maps in the file. So it isn't built, and the file's `HPTR` stays as it is.

**r1 in a register for the whole program**, by the same tool and a build that took r9 from the allocator:

| | cycles |
|---|---|
| its word in the context (loads, stores), moves, spills | - 1.49 |
| r9 gone for all others (measured by the weigher: the total goes from 64.24 to 64.41) | + 0.6 |
| **as the guest's address** | **- 0.9**, 0.2 points |
| its host pointers, accesses that make their own, sums for accesses only | - 0.95 |
| the guest's address made for who wants it (`&local`, 2 instructions) and for the back chain | + 0.67 |
| **as `h`, on top** | **- 0.3**, 0.07 points |

Both are estimates and lean to the good side: who is called by a pointer, and C, still want the word in the context. So a register for r1 may be worth a look some day, for the context's sake; that it holds `h` isn't what pays.

### Guest saves are the host's, as it is done (`aot_hsave.cpp`)

The design is stage 7 of [AOT-STAGES.md](AOT-STAGES.md), "as it is done" there says what is different. A save and restore of a callee saved register or lr that nobody else can see (`ASV_PURE`) is neither memory traffic nor a new value: the caller's value stays where the caller has it, and the allocator moves it aside only if its place is needed.

- **Which**: `aot_hsaves` runs behind the summaries, before the conventions. Per function a list of slots, each with its distance from r1 at entry (`aot_prog.hs`, `aot_fn.h0 / nh`). A slot is in it when every save and restore of it is pure and agrees on the place. A function whose frame's address goes somewhere keeps its saves in the guest's stack, unless `local_bounds` is on.
- **What a caller sees**: a function's `chg` is without the slots its caller may hold dirty over the call. So the context may be old for such a slot at entry; it is only ever given back.
- **In the IR**: a line `hsaves r31:-4 lr:4`, and in the maps of places the function may leave at `m.r31:val:%7`: the word of the guest's frame that a restore would load. `m.lr:ret` is the address the function was entered with. The validators want each `m.` slot to be in the list and once, `ret` for lr only, and at every site the entries the site's record says are open.
- **lr**: a function that only saves it has it `told` (`AFN_HLR`): it goes by the link register, the context's word isn't made. So nobody may want the word, and that is settled before the conventions are (`told_ok`, over the guest's code): no register that holds it is stored for a call or an instruction that looks at all of them (`wants_all`, or one that may trap), met by another value while somebody reads it, or passed on. Else lr is an argument as any other. The `mtlr` that brings it back is one that gets the entry's lr, not just any (`H.back`: a computed jump may go by lr). An instruction done by the interpreter that is none of those has the lr in its map only. A nop reads no register, a save that is gone is one.
- **Phis one value goes round in** are that value (`promote`, `one_value`): an lr saved and restored around loops leaves nothing in the ir.
- **Leaving**: the site's record (`an_site.hs`) says per slot whether it is the function's own by now (`own`) and whether a restore may come (`open`), and how far r1 has moved. The unwinder writes the open ones into the guest's stack. A frame that hasn't changed the slot itself doesn't know the word: that is a hole, and the first frame further out that has the slot in its map fills it. What nobody has is the context's.
- **r1** is alive at every place the function may leave, whatever the caller does with it: the unwinder finds the frame by it. A step of r1 that isn't a constant (`stwux`) ends what is known of the distance, saves behind it stay in the guest's stack. So is lr in a function that is `told` it, as long as it has the one it was entered with: somebody may come back in there and return by it. Who goes over a function's blocks has to know that a call by a condition that always holds comes back (`AB_YES` with a site: the fall through isn't dead). Behind a frame that was entered in the middle the unwinder goes by the stub's return address, not by a guest one.
- **Coming back in the middle**: the restore's value is loaded from the guest's stack, which has it from the way out.
- **`P_hback`** drops a store to the context of a saved slot that puts back what the context has all the time.
- **When it can't be coded** the compilation stops, as for anything else. With `nopass hsaves` all saves are in the guest's stack.

Not done: the back chain (`stwu`) and what is saved of cr stay stores.

`aot_hsave` has the rules of the text, each broken once, and on ARM frames in frames left at every look at the time, compared with the interpreter's stack. `aot_fuzz` (the IR and the final code in `irint`) and `aot_frame` (native) count the saves that went; `aot_a32`'s programs have none.
### Floats over functions, as it is done (`aot_late.cpp`, `aot_bits.cpp`)

Only with `--fp fast`. A function's singles in f0-f13 were made doubles, both lanes, for whoever might read the context later. Mostly nobody does: they are written again first. That isn't known, so it isn't assumed; the conversion is put off until somebody looks.

- **What is there.** fN's sixteen bytes hold two doubles, or (in the eight of ps1) the two singles as a register pair has them (ps1, ps0), or one single at ps0's place that is both lanes. A byte per register says which (`AN_LATE`, eight unused words of the spr array; `LT_F64`, `LT_PAIR`, `LT_ONE`). 0 is the rule everybody outside knows.
- **`P_late`** (M, SSA, behind `sink`): two stores of fN's lanes that are widened singles (or one single constant) become `lt_st fN.0, x[, y]` (aux 1 + k: only lane k is read, so the validator takes nothing it says of the other for a name), and an `lt_mark` right behind the stores says so, four registers in line with one word. Before a load of fN, or a store of one lane, that may meet singles goes `lt_look`; before two doubles stored over them goes a mark that takes it back. At the function's entry all fourteen may be singles; behind a call those the callee may have written both lanes of (`chg`), all if it isn't known. A store of one lane needs no look if from there on the way goes straight to a return (over accesses, but no call) and nobody reads the other lane there or behind it, or has it in a register: that one gets the same value. Only if the other lane is in the function's own `chg`, or its callers wouldn't expect f32s.
- **Which registers** (`aot_late_regs`, behind the conventions, `aot_prog.f64s`): a function of doubles writes one lane, so it has to look, and what a mark kept back the next look converts after all. A register is left as f32s only if at least 7 functions leave singles in it for every 5 that write one lane of it (a result that goes in a register counts for the second), over the whole program and by the guest's insns. Measured by the weigher one register at a time: Crash wants all but f1, nbench none (Fourier's cycles 14 % fewer). The 7 to 5 is where these two part, not more than that.
- **On A32** a look is `ldrb ; cmp ; bne`; the conversion is a stub per register the cold tail calls. C never sees a mark: `an_c` makes every marked register a double before it does anything (`an_late`), and in front of an instruction the interpreter does the code calls `ANT_LATE`, unless it looks at no fpr (`an_sees`: an interpreted instruction by its uses and defs, an event op by its flags `OF_SYNC` `OF_SLOTR` `OF_SLOTW` `OF_TRAP` `OF_EXIT`; a new op whose C reads fprs has to have one of them), so do the linker's stubs between conventions if a float goes through them (`ANT_LATE`, all registers and flags kept). So the maps, the entries, the dispatcher and what doesn't come from the analyser are as they were.
- **The validator** (`aot_late_valid`, asked by `nir_validate` for a function with `P_LATE`): no plain load or store of an fpr that may be singles; a mark of the kind that was stored, before anything that may leave or go to C (`aot_quiet`; a look at another register may be in between); none of the rows in a function that doesn't know of it. The allocator, its validator, the entries and the frame take `ltst` for a store of both slots that nothing can be loaded back from.
- With `nopass alloc` (`two_ways`) a function gets `ltall` at its entry and behind calls (`P_late_old`).
- **Floats that aren't all the guest's** (`aot_fp.cpp`, M, SSA, before `P_bits`; `P_fuse` behind `sink`):
  - `fctiw` (fast and safe): the integer alone, one `vcvt` into the low half of a d register. The allocator takes d0-d15 for it first; above them it is NEON's `vcvt` of two, or `vcvt` and `vmov`. 2.5 cycles by the model for 7.5. What is in the upper word is whatever was there, so two runs that differ there are both right.
  - `root` (fast alone): `y = frsqrte x`, then `y = k * y * (c - q * x * y * y)` with k * c = 1.5 and k * q = .5, any number of times, is 1 / sqrt x, which is what our `frsqrte` makes already: the steps go. Doubles or singles, in whatever order the factors are, `fnmsub` or a product and `fsub`. x times that, if that is all it is for, is `vsqrt`, without a divide. Where a double's value is read the root is a double's (`vsqrt.f64`, and only for two steps or more); where everything made of it is rounded it is a single's. A root in double of a single (`hle sqrt`, then `frsp`) is the single's, bit for bit.
  - How far off: sqrt x is the nearest single, 1 / sqrt x within 1 ulp, x * (1 / sqrt x) within 2 (40,000 values of all the singles there are, denormals too). The steps make a NaN of 0 and of infinity, here sqrt 0 = 0 and sqrt inf = inf, 1 / sqrt 0 = inf; a negative x and a NaN give a NaN in both. From the exact tier's the results are at most 3 ulps (`ngc_unit aot_fp` says it again).
  - **No `vrsqrte`**: a scalar's estimate and two steps are 7 NEON instructions one waiting for the other, about 43 cycles by the A9's tables and some 5 more to NEON and back, `vsqrt.f32` and `vdiv.f32` are 32, `vsqrt.f32` alone 17. With one step (16 bits) it would be about 29, but NEON takes a denormal for 0, and the error is some hundred ulps.
  - `fuse` (fast alone): `vmla` and its family round twice on VFPv3, so the value is the one two instructions give (a NaN may be another). It is done in a block, where the product has no other reader, the addend ends there, and the block isn't slower for it by the A9's latencies: 5 and 4 cycles for the product and the sum, 8 for both (4 from the addend on), and whatever isn't a `vmla` waits 4 behind one. Pairs aren't fused: NEON's `vmla` is 9 behind another.
- **`P_bits`** (M, SSA, before `sink`): a loaded single whose bits are wanted more often than its value (`lfs`, `stfs` into the pipe around a loop) is loaded as a word; the double is made of the word where it is read, and `sink` moves that behind the loop.

What was tried and left out: telling callers and callees which registers they may take for doubles (agreed per function, from who likely reads them). Whatever the threshold, it was the same or worse: a value that is likely read is in a register already (`conv`), and an agreement has to be kept on ways where nobody reads. So there are no program wide facts about it.

Where it costs: a function that reads f0-f13 from the context without a write before it pays three instructions each, once. The code is a few percent larger.

### Calls of C, as it is done (`aot_ccall.cpp`, `aot_inline.cpp`, `aot_cfn.def`)

The design is part 3 of [AOT-FILE.md](AOT-FILE.md). Each site has the operands in registers and a `bl` to the function that does this one thing; nothing is looked up.

- **The functions**: `aotc_<op>` for an op, `aotc_int_<insn>` for a guest instruction the interpreter does, `ev_<op>` for the slow way of an fp row (the op's own eval, called with pointers to the stack). All of them are lines of `aot_cfn.def`. An op without a line stops the build: `no C function for <op>`.
- **`T`**: `add r3, r10, #rem ; r2 = pc ; bl f ; [cmp r1, #0x80000000 ; bleq leave] ; sub r10, r1, #rem`. The compare and the record are only there if the op may leave. What `f` leaves with is in the context, its own cycle counted.
- **Out of a cold tail** that has to keep everything (`al4`, an access that turns out to be no RAM): `ANT_KEEP` and `ANT_KEPT` around the call.
- **`divw`, `divwu`** (`a32_divs`, `a32_divu`): two `vcvt`, `vdiv.f64`, `vcvt`, exact for all numbers. The interpreter's results for x / 0 and 0x80000000 / -1 take a few instructions more, left out by `div_defined`.
- **`mftb`, `mfspr` of the decrementer** (`a32_rdtime`): the cycle is `aot_dcref - r10 - rem`; `aot_clk_out` leaves in the context what the time base and the decrementer are at a whole tick not long ago and how far `aot_dcref` is from it (`AN_TCYC`, `AN_TDEC`, `AN_TTB`), a 12th of the difference is a `umull`. No C, the same tick as the interpreter's. Only in code with a frame: without one the JIT's runtime runs it, and nobody says the time there.
- **`mtmsr`**: as in the JIT when nothing or only `ee` changes to off. `ee` going on: `ANT_EE` looks at all that could be waiting, the decrementer, `intsr & intmr`, bursts nobody knows of yet, and `AN_QUIET`, and goes on without C if there is nothing. `AN_QUIET` is 1 from `gx_poll_irq` having found nothing until somebody has something (`an_busy`: a draw done of the gx thread, a fence in the queue, an interrupt of the FPGA). It is only ever 1 with `--gx-sync relaxed`. `mfmsr` is a load.
- **A full burst**: `ANT_GPB` does what the JIT's `s_gpb` does, made by the same code (`rt_a32_gpb`): in the ring, linked, no C. Else `ANT_C`.
- **A timeslice that is over** with nothing else to do: `ANT_TIME` books the next one (AOT-FILE.md, "The slice's end").
- **Still C**: devices, `sc`, `rfi`, `mtmsr` that changes more than `ee`, writes of sprs with a meaning, `icbi`, `sync` where the interpreter does it, a first burst, HLE's bytes, an event that is due. A call by pointer is a table (`ANT_CALLI`), a return a compare: neither asks C unless there is no code.

`aot_ccall` (tests): the table against the ops; on ARM each guest instruction in a function of its own, at several places of its block, against the interpreter, registers, context, RAM and the cycle it is left at; the clock at each of a tick's 12 cycles, also behind writes of it; divides; each cause `mtmsr` has to ask C for; bursts in the ring with an undefined instruction where C would be called.

## What generated code will look like (later, the IR must not rule it out)

- One native function per guest function with several entries: the primary one and one per **resume point** (after each call, at loop heads with a cycle check, after ops that can leave). A generic function has every resume point its variants have.
- A guest call is a host call with a new frame. A special return unwinds to the dispatcher (interrupt, exception, code that isn't compiled). A scheduler update alone doesn't.
- Cycle checks: loop back edges, function entry, returns (the callee counts, the return point tests that and the return address with one branch).
- A register may be kept over a call only if the whole call tree under it neither reads nor changes that guest register; else it is in the context at the call.
- ARM callee-saved registers first (r4-r9, d8-d15; r10 cycle count, r11 base). Guest arguments and results in r0-r3 and d0-d7 or through the context, a record per function.

## Measuring

`tools/aot_weigh.py out.nir [other.nir ..] [--counts pc.end [--minus pc.old]] [--crossings file] [--perf file] [--skip idle_loop] [--kinds] [-f name]` compares the JIT, `before` and `final` in three forms:

- **static**: every block once.
- **weighed**: each block as often as it ran. `--counts` is a file of `--pc-counts prefix`, an option of the headless emulator with `NGC_AOT` on and the interpreter: a u64 (little endian) per word of RAM, up to the last that ran, is written to `prefix.NNN` every 5 guest seconds and to `prefix.end` at the end; `--minus` takes an earlier one away, so a part of a run can be looked at. A function's runs are divided between it and its variants by the runs of the call sites that name them; in branches the taken and not taken counts follow from the blocks behind.
- **scaled**: `--perf` has lines `<samples> <thread> <symbol>` of the JIT's run on an ARM. Each function's measured time x cycles of its new code / cycles of the JIT's. Time in C and in the idle loop (`--skip`) stays as it is.

**What leaving the code costs** isn't in these three. `nullGC --aot on --aot-count FILE` counts a run's: `x KIND FROM h|s TO NEXT N` (left at FROM, in hot code or a side block, for TO, which is a `function`, a `place`, a `side` block, or the JIT's: `handler`, `fp_off`, `mode`, `no_way`, `interp`), and a config line for each access that wasn't RAM. `aot_weigh.py --crossings FILE` and `--analyze --aot-crossings FILE` (into the `.sum`) weigh it, dearest places first: by the dispatcher 500 cycles, a return or a jump that goes on by itself (`ANT_GO`) 60, a fault 11,000. The first and the last are from the times of 3D_sample5 on a Pi 4 with and without them (the first between 390 and 620), 60 is by its insns; on the board's A9 nobody has measured any of them.

**Costs.** Each row of `final` ends in `; a9 <kind> n=<insns>[+<cold>] c=<cycles>`: the words the encoder really made for it, those of its cold part apart (they aren't in the cycles), `stub=` cycles in shared code it goes through, `C` a call of a C function, `pipe=` bytes written to the gather pipe. The header's `rows` line has the sums by kind, `before -> final`, and the frame.

A row's cycles are a simple in order Cortex-A9 model (`aot_a9_cyc`): one cycle to issue an instruction, and half of what its result takes beyond that, as if every second one was waited for. Dual issue is ignored, so are caches, the write buffer and mispredicted branches. Latencies:

| | cycles |
|---|---|
| alu, store, branch, single vfp store | 1 |
| alu with a shift by a constant, bit field, extend | 2 |
| shift by a register, `ldr` | 3 |
| `ldrb` `ldrh`, `mul` (2 to issue) | 4 |
| `ldm` `vldm` `vldr` | two registers a cycle, 2 more for the result |
| vfp <-> core, `vmrs` | 3 |
| vfp add, compare, conversion | 4 |
| vfp multiply | 5, double 6 (2 to issue) |
| vfp multiply and add | 8, double 9 (2 to issue) |
| `vdiv` | 15, double 25 (10, 20 to issue) |
| `vsqrt` | 17, double 32 (13, 28 to issue) |

They are from the manuals as remembered, not measured on a board. Two are newer: NEON reading a VFP result waits 8 cycles (measured), less what was issued in between, from one branch or call to the next; and a product by a lane takes as long as one by a register (it was counted 4 cycles for 5 and 8 before, so costs of older reports are a little lower). **Guesses** besides them: the dispatcher's indirect branch, the C fallback of fp rows, what the stubs of native functions take (all registers saved and restored 110 cycles, a look for singles in front of C 30, a call by pointer 8; what a C function does itself is in no row, only its `bl` and what is around it), 87 for HLE's `memcpy` and `memset` before the bytes, 0.4 a guest cycle of theirs for the bytes, 18 for a look that finds singles, 12 for each register C wants back as doubles. Where there is no native frame (`before`, `nopass frame`) a call is 3 instructions and 4 cycles, a return 1, the frame by the registers and slots it uses. With one, calls, returns and frames are the words the encoder made.

**The JIT's side** (`part jit`, aot_jit.cpp) is the regions the JIT makes, with its own profile and region rules, from every address a function is entered at, compiled as they are after the run time hints: stores to the pipe as pipe writes and in runs, mmio not as RAM. Exits that aren't linked go through the dispatch stub, counted apart. It leaves out: blocks of the first tier, regions the timer starts at loop heads, compiling, relinking, C functions, caches, and accesses whose pipe or mmio address only shows when the game runs. `before` is the same IR as whole functions, with the hints but nothing from other functions; it isn't what the JIT does.

**Singles in the context, HLE's bytes.** Both depend on who runs before whom, so no row has them. `aot_weigh.py` follows the marks of f0-f13 over the program (`l=` in the `.cost`) by the weights and books looks that find one and what C makes doubles as `check`; HLE's bytes are `ccall`, by the lengths the counted run had.

**Stalls.** Below the scaled table is a second one: the same if a part of a function's time is stalls, taken from how much slower it is than the quickest 10, 25 or 50 % of the code, and these stay, or shrink with its RAM accesses. The scaled number alone says they shrink with the instructions.

**Against a clock**: nbench from its file on a Pi 4 (an A72 at 1.5 GHz, out of order: the table's cycles are an A9's, so this proves its instructions, not its cycles). `est` is this tool's, `run` what the CPU thread's counters and the clock said, the median of 3 runs; instructions are for one of the guest.

| test | jit est, run | aot est, run | speed est | speed run |
|---|---|---|---|---|
| numeric sort | 2.90 2.95 | 1.91 1.97 | x1.62 | x1.36 |
| string sort | 2.19 2.41 | 1.56 1.63 | x1.34 | x1.49 |
| bitfield | 2.72 2.89 | 2.25 2.33 | x1.21 | x1.14 |
| fp emulation | 1.95 2.11 | 1.24 1.32 | x1.62 | x1.49 |
| fourier, floats | 2.02 2.23, 2.44 2.77 | 1.65 1.71, 1.91 2.07 | x1.21, x1.28 | x1.33, x1.50 |
| assignment | 2.17 2.33 | 1.54 1.63 | x1.39 | x1.35 |
| idea | 2.09 2.12 | 1.38 1.43 | x1.55 | x1.53 |
| huffman | 2.39 2.40 | 1.92 2.02 | x1.25 | x1.08 |
| neural net, floats | 2.43 2.71, 2.46 2.71 | 1.72 1.84, 1.57 1.70 | x1.27, x1.45 | x1.30, x1.53 |
| lu, floats | 2.17 2.29, 2.11 2.26 | 1.62 1.71, 1.38 1.47 | x1.22, x1.38 | x1.02, x1.31 |
| mean of the 10, of the 3 with floats | | | x1.36, x1.37 | x1.30, x1.44 |

The instructions are 0 to 14 % more than said for the JIT (what its side leaves out) and 2 to 8 % for the AOT; the most in the fouriers and string sort, which gain more than said. Where it gains less it isn't the count. Numeric sort: 21 mispredicted branches in 1000 guest instructions in both; without some 17 cycles for each its cycles are x1.5, as its instructions. Huffman: 11 and 12, which explains a part. Lu with doubles: 20 misses of the first cache in 1000, in both, and 1.4 instructions a cycle instead of 1.8; that it waits for its data and the chain of doubles is a guess from that. The cost table has no row for either wait, and none was changed. The JIT's and the AOT's program must be from the same function finder: with one side's loops in pieces a guest instruction counts more than once, and huffman was said to be x2.21.

`measured / estimated` says how good the model is: the measured share of each function over the estimated one. It is far from 1 for many of them (cache misses above all), so the scaled form is only as good as the assumption that a function's misses shrink with its instructions. A change of a percent in one function means little, the sums are better.

The `.cost` file: `fn PC var insns name`, `g pc insns taken fall flags` (guest blocks), `s sitepc kind targets`, `part before|final in ci out co` (the frame) and `part jit` with `rgn PC`, then `b id gpc lastpc succ succ flags cold pipe C h=PC+len kind=n,c .. x=kind:pc` a block, c in half cycles; `h=PC+len@SITE:FN.VAR..` is a guest block of an inlined function, with the calls it is in from the inner one on; `l=` what happens to singles in the context, in order (`kR` a look, `mR.n.kind` marks, `cPC.var` a call, `r` a return, `z` all are doubles behind it); `h sitepc PC.var [C]` a call done at the site, `C` by a C function.

## Output

Text, in address order. Header, then the IR three times:

```
fn @80012340 name=- found=call insns=105 blocks=12 variants=2 variant=0
  callers  80010000@80010120 ...
  calls    80020010@80012388 ... ind@80012410
  in       r3 r4 f1
  out      r3 cr0
  def      r3               ; surely written: not read after a call, whatever it was
  live_out r3
  saves    r29-r31 lr (kept: lr)
  keeps    r1-r2 r13-r31 lr ..      ; the same after it as before: not written, or saved and restored
  frame    64 address_out stack_args unbalanced other_lr blr_by_pointer   ; bytes, and what is unusual
  table    80301000@80012360 entries=12 targets=7          ; a jump table, "?": may go elsewhere too
  mem      stack:9 sda:4 global:2 mmio:0 gpipe:3 ptr:17 unknown:5
  known    gqr0=0 r4=0xCC008000 (all callers)
  variant  cr1.eq=0 : calls 12 weight 40 , gets psq 0 gpipe 0 mmio 0 branches 1 ram 0 , gone 9   ; in a variant: its values, what they give
  check    1 : gqr2=7                                      ; in a generic one: a variant for callers nobody knows
  nonote   loops 1                                         ; with a `nonote` line: loops that would have told the GX thread their numbers
  assumed  os_transparent stack_private
  resume   80012388 80012410 ...
  conv     in: r1=r2:both r3=r0  out: r3=r0  saves: r5 r6    ; its places (Arguments and results in registers), ctx: none , the ARM registers it saves
  regs     ctx ld 12(9)  st ..  names ld ..  st ..  fills ..  spills ..  remats ..  moves .. (in brackets : estimated runs per call)
  calls    sites 2(1)  kept 3 , to write back 1
  code     insns 184(219)  bytes 896 , sites 16  frame: spill slots 1 names 0        ; (`nopass frame`: .. of them a word)
  native   cold 24 bytes , records 210 , entered again at 5 places (1 more can't be)
  stats    nodes 812 -> 604  ctx ld 120 -> 71  ctx st 98 -> 40  mem ld ..  mem st ..  saves 4 -> 1  cr ..  carry ..  interp ..  calls 3 -> 3  a32 nodes 655
  a32      insns 260 -> 184  bytes ..  cost 300 -> 219  ctx ld ..  ctx st ..  names ld ..  names st ..  fills ..  spills ..  remats ..  moves ..  kept 0 -> 3
  rows     ctxld 13 -> 8  ctxst 41 -> 28  hptr ..  cold 0 -> 0  frame in 3 out 1   ; instructions by kind (Measuring)
before
rgn ...      ; M level IR after the cleanup the JIT does, no facts from other functions
after
rgn ...      ; M level IR after the passes above
final
rgn host=a32 ; H level IR with the registers: hr= per result, spills, fills, what is flushed / kept at each call
endfn
```

The three IR parts are the existing text form, `nir_parse` reads each back. `stats` counts the M level IR of `before` and `after`. `a32` is what both would be as A32 code (`before` goes through the register allocation too, only for these numbers); `cost` is the estimate a set of registers is chosen by, per call of the function. A function without IR has `skipped` or `refused` and the reason after `resume`, and nothing else.

A block nothing leads to any more (behind a decided branch, or joined to another) stays in the text as a branch to itself; it is no code and only its `br` counts in `nodes`.

The end of the .sum:

```
program
  functions   2758  insns ..  the largest ..  too big ..  not code ..
  found by    entry .. call .. tail .. ptr .. gap ..
  text words  ..  in functions ..  0: ..  left ..      ; left: neither in a function nor 0
  fn ..                                                ; how many have a property
  sites / indirect / jump tables / accesses            ; indirect: calls whose targets are known, or not
  summaries / saves / save insns
  known alone / known                                  ; insns whose address or GQR is known, w/o and w/ the callers
  constants / variants / variant use / variant for
  psq open / store open                                ; what isn't known, by where it comes from
  pipe words 3  written 0  loads of the others ..  gpipe w/ them .. , tested ..   ; what pipe_words would give, also with it off, and the stores that test for the pipe because of it
  nopass / jit regions                                 ; passes left out ; the JIT's regions in the .cost
  nonote      80031000 : loops w/o notes 1             ; each such line: what it did, or that it does nothing and why (--aot-build's log too)
  assume / assumed X by functions ..                   ; what is on, how many functions relied on each
  generic ir / generic a32 / generic registers over calls  ; before -> after of all functions
  variants ir / variants a32 / variants registers ..      ; the variants are code the program didn't have: `+N`
  both ir / both a32                                   ; before: the functions, after: them and the variants
  both in all                                          ; code, records and the table for calls by pointer (4 bytes per word of the program's text), against before's code
  skipped     80012340.0  insns 9000 : too big         ; the known limits
  refused     80012340.0  insns 9 : why                ; then there is no code, exit code 3
endprogram
```

In `final`:

- `sm=[r31:reg:r5 r30:home:r6]` on a call: what is in registers over it. `reg` / `word` / `f32`: only there, a special return at this call writes it back. `home`: the context has it too. One not written on every way to the call isn't listed when its register may be empty there, and of a float in both lanes ps1 only once the function wrote it.
- `; kept: r31=r5* r30=r6 stored: r3=r7 loaded: r3=r7` on a call, made from the IR: `*` is the write back above, the rest is what was stored before it (the callee reads it, or may leave) and loaded after it (the callee changes it).
- `; ra: spill / fill / made again / from its slot / move`: what the allocator put in. `drop %n = ..`: a load or constant it took out because every use makes it again.

`bytes` is a dry run of the encoder. The runtime's sites (exits, C calls, calls, rets) are a word each in it, so the real code is larger. The allocator runs with up to three sets of callee saved registers (6 + 8 doubles, 2 + 8, none) and the cheapest stays (`aot_a32.cpp` kKept, `aot_a32_stats`).

Variants come after their generic one, `variants=` counts it. `before` of one is the generic function's code compiled again, for comparison: it isn't a saving of the program (the `both` lines are). A call of one is `80020010.2@80012388` in the header and `var=2` in the call's record.

## Checking

Nothing here runs a game. The IR interpreter (irint) runs `before` and `after` of small synthetic programs with calls, recursion, saves and variants against the interpreter: same registers that are live, same memory. `ngc_unit aot_fuzz` does it, with the analyser's own summaries under several sets of assumptions and with the test's, on random programs (`NGC_AF_N` programs per kind, `NGC_AF_KIND` 0 int / 1 fp exact / 2 fp fast / 3 int with gather pipe writes / 4, 6, 7 int, fp fast and pipe with functions done at the call, `NGC_AF_SEED` one program, `NGC_AF_BASE` programs to skip (parts can run side by side; that there were variants, constants and saves to test is only asked of 60 programs or more), `NGC_AF_VARS` variants at most), with and without summaries, with events in the middle, some functions left to the interpreter. In irint a call runs the callee's IR, nested. The runs after `promote` have `sink` done too. `--fp fast` is compared with the lifters run one guest block at a time, as it isn't bit exact with the interpreter. The validators (nir, ra) pass on every function of a real executable. `cli_aot` (tests/aot_run.py) runs `--analyze` on our own dols: the form of the output, the same bytes twice, `--aot-only`, the config file, `aot_diff.py`, a program that is refused. `cli_aot_compiles` (tests/aot_compiles.py) wants all of the programs it is given compiled: the largest one of the repository's homebrew, and what `-DNGC_AOT_PROGRAMS=` lists (nbench isn't in the repository). By hand: `python3 tests/aot_compiles.py [--each] build/nullGC_headless x.dol y.iso ..`, `--each` once more with each pass left out. `aot_loud` breaks what each pass leaves, the registers and a row for the encoder, and wants each told and counted. (Values are followed to the registers by `alloc`'s own validator. What `peep`, `frame`, `charge`, the encoder and the linker make of that is checked as bytes, see [The checker of finished code](#the-checker-of-finished-code).) `aot_a32` (tests) puts random functions with calls through every way to choose the pins; an ARM build of it (qemu-arm will do) runs their A32 code against irint, and compares at every call the state a special return would leave (`NGC_AA_N` programs, `NGC_AA_BASE` to skip: parts can run side by side). Both take random `nopass` sets (`NGC_AF_NOPASS`: one set for all). `aot_share` has small loops by hand for the shared values: what may be shared and what must not, a pointer that walks down past 0x80000000, a test for RAM that misses.

## Owner decisions after the first parts (they override the text above and what the program layer does)

- **`local_bounds` is an assumption of its own, OFF by default**: "a function given the address of a local keeps to that local, not the rest of the frame". It is not part of `stack_private`. Off: once a frame's address gets out (`address_out`), what is stored in that frame, saved registers and lr included, may be changed by whoever can have the address, so such a function's restored registers aren't proven preserved. `assume local_bounds` turns it on. Report the counts (preserved registers, dead saves, before / after) for Crash with it off (the default) and on.
- The same care for the other widened ones: every extra meaning gets a name and a line in the table, none is folded silently into another.
- **`ps1_single` is an assumption of its own, ON by default with `--fp fast`** (the board's setting), off with exact: "ps1 holds a value in a float's range". ps1 has 24 bits of mantissa on the hardware (docs/hw/FPU.md), so only the range can be lost: ps1 of an fpr saved with psq_st and restored with psq_l is preserved. That also needs the GQR they use to be 0 (plain float), proven or from the config; else it isn't preserved. A save with stfd alone never preserves ps1. Count both.

## Later: places and forms (agreed, not part of this stage)

- A function's convention gives every guest register it takes or returns a **place** (a host register or its context slot) and a **form** (f64, f32, host pointer, plain word). It is fixed at compile time: nothing marks a slot's form at run time.
- **Standard form** (the context, doubles, guest addresses) is used only at the borders: exits, resume points, calls from or to unknown code.
- **Exit**: a function converts the slots its call tree reads or changes, its caller the others it put there itself. A table entry per call site, one shared routine.
- **Return stub**: a resume entry sets the return address to the function's return stub. A normal return, or one with only the time up, still has the results in the function's own form: the stub converts them and goes to the dispatcher. A forced exit is in standard form already: the stub passes it on. A native caller never sees any of it, and the body doesn't know who called.
- **Standard entry**: for unknown callers. Converts the arguments, calls the body, converts the results.
- A tail call needs the same return forms in both functions, else it is a call and a return.

## Agreed additions (owner)

- **cr1.eq is a tracked constant, like the GQRs** (part of the constants and variants pass): callers of varargs functions clear it (crclr, no float arguments) or set it (crset). Known clear: the branch over the stfd of f1-f8 is decided, the stores go, and f1-f8 leave the function's `in`. Variants may be made on it.
- **Later, before host pointers: guest saves become host saves.** A proven save and restore of a register is neither memory traffic nor a new value (an lfd restore forces the whole pin to f64 today). The caller's value is set aside in its own form, only if its host register is needed; a forced exit writes it to the guest's stack slot in standard form, where the restore finds it after a resume.
- **When a variant is made** (owner; replaces "at most `variants`, most used first" as the only rule):
  1. always when it makes a psq's GQR, a gather pipe or an mmio address known;
  2. for a decided branch (cr1.eq and others) only when it removes a worthwhile share of the function, or many calls use it: not for one call that saves a few insns;
  3. never only for a known RAM address (a pointer argument), and such an argument isn't part of a variant's key made for another reason.
  A config line forces one: `fn <pc> variant r3=<value> cr1.eq=0 ..`. Report variants made, code bytes and what they gained, before and after these rules.
- **`pipe_words` , an assumption of its own, OFF by default** (a heuristic): a word of initialised data that holds the gather pipe's address (0xCC008000, any mirror) when the program starts, and that no store with a known address writes, keeps it. For programs that load the pipe's address from a variable (libogc's do: 3D_Light4 has 54 such writes, 483 -> 537 known with a `const` line for the word). The totals say how many such words and accesses there are with it off too, so that it's known when to try it.
- **`--aot-elf <file>`** , off unless given: function names from an ELF's symbol table into `name=`. The names are used only when the ELF's sections match the program's bytes in memory, else a message and no names (never analysis facts from it). A disc's own .elf isn't picked up by itself. Names from retail programs stay local.
- **Later, part of places and forms: results only some callers want.** What a function leaves in a guest register that not every caller reads isn't stored by its body: it stays in a host register at the return (its place in the convention) and the caller that wants it stores or uses it; what doesn't fit goes through an exit stub / a second epilogue that stores the extras, picked per call site. The standard entry and the return stub (unknown callers, the dispatcher) always deliver everything. So an unknown caller costs itself, not every other caller of the function. No assumption is made about what unknown code reads.
- **`unknown_abi`** (unknown callers read only r3, r4, f1; unknown callees only the argument registers): OFF, only a measuring aid for the best case the above can reach.

## Seen in the final code (ideas, not decided)

Correct, but more than it needs to be. From reading functions in full, `before` to `final`:

- The epilogue's load of lr is dead (`lr_paired`), but stays: a load may be mmio. One from the own frame can't be, so it (and any dead load from a `stack` place) can go. The store in the prologue could follow it, once a special return doesn't need it.
- Each gather pipe write is on its own. A run of them with nothing between could check and move the pipe's pointer once.
- A jump table whose entries are all known still ends in `exit_ind`, and each case's compare masks the address again. The last case needs no compare; better a real table of the native addresses.
- The same constant is made again for each use in a block, also when registers are free (stores of 0, values stored to several slots).
- ra spills an `a32_hptr` of a constant (store and load), making it again is cheaper; and it spills when r0-r3 and r12 are used up although r4-r9 are free or already saved.
- A known argument (`known r3=..`) stays in `in`, so callers store it. Only entries and special returns want it there.
- Two addresses off r1 and off the new r1 make two host pointers for one frame.
- In functions that load or save a whole context every mtspr / mfspr is an exit that stores and spills around it. They run rarely.

## Order of the next stages (agreed)

How stages 1 to 8 are built, the interfaces between them and the rules all of them keep: [AOT-STAGES.md](AOT-STAGES.md). Read it before working on one.

Numbers first, in theory: no generated code is loaded or run on a board until these are further along. Each stage reports the static counts and the ones weighed by how often the code runs.

0. Done. The tool: the gather pipe runs on, `--aot-elf`, `pipe_words` and `unknown_abi` (off by default), `nopass`, measuring (above), `local_bounds` measured on and off.
1. The function's frame, generated but not loaded: native calls and returns, resume points and their entries, return stubs, the standard entry, exits for interrupts, exceptions and unknown code, time checks. Jump tables with known targets as real tables. All in the final IR and in the size and cost counts.
2. Register allocation over the whole function: the allocator of that time (pins for the function, ra per block) reworked into one near linear time pass over many blocks. Registers stay in place across blocks and loops; better spilling is part of it (none while registers are free, constants and their addresses made again instead, stores moved out of loops).
3. The gather pipe: the pipe's position stays in a host register over a whole loop, one limit check an iteration, written back before calls, exits and events; adjacent words moved together (ldm / stm); writes straight into the GX ring instead of gp_buf and a copy.
4. The calling convention: arguments, results and lr in host registers. In Crash 38 % of the context stores left are arguments and lr just before a call. An argument the callee knows isn't stored by its callers. Which registers a call changes is part of the convention too: functions are done callees first, a caller knows the exact set its callee changes and keeps its values in the others, so ARM's split in scratch and callee saved holds only where the other side is unknown (standard entries, calls of C). A leaf may use all of s0-s31; where caller and callee want the same register the cheaper side saves, by how often each runs. Cycles of the call graph take a fixed set. (d16-d31: only neon and doubles reach them, a lone single there needs a neon op.)
5. Values shared over the whole function: a general pass, not one for host pointers only. It runs once our own operations are visible (host pointers, float conversions, constants, address sums).
   - Reuse of a value computed before on every way there (today's cse is per block), and moving what doesn't change out of loops.
   - Then loop strength reduction: `base + i * 24` and `p += 32` step a (host) pointer instead of computing it again.
   - Host pointers fall out of it: r1 first (it lives over calls, so its place comes from the convention of stage 4), object pointers in saved registers, r2 / r13 as constants, a guest register used only as an address in host form alone.
   - Repeated constants too (Crash: 17,620 of 45,463 are loaded already in the same function).
   - Each value is weighed against the host register it takes, more so over calls (about 6 survive them); a cheap one is computed again instead.
6. HLE functions (below), `sqrt` first.
7. Guest saves become host saves. Leaf functions first, the simplest case: a guest f14-f31 / r14-r31 used only as scratch lives in a host scratch register, the caller's value isn't touched, so no save and no restore, on neither stack. If nothing else needs the guest's frame (its address doesn't get out, `stack_private`) its stwu / addi and slots go too, and with enough scratch registers there is no host frame either: lr stays where it is. No loop: no time check, so no exit and no resume point. A loop's check is an exit that makes the guest's frame and saves on its cold way out.
8. Floats across functions, and results only some callers want, as places and forms of the convention.
9. The next wave, not part of the work on 0-8: neon for straight line code (neighbouring loads, the same op on each, neighbouring stores, two singles at a time), for small matrix and vector leaves; block moves in draw loops on top of the pipe stage. Needs the pointers told apart (a check at the entry or a named assumption).
10. The next wave too: small leaf functions put into their callers (a character's length, interrupts off and on): no call, no frame, their registers are the caller's. By size and by how often a site runs, for every game.

Before any code is loaded: **fault records**. Linked code (`an_link`) has none, for no access: a fastmem access that isn't RAM, and `gpcp`, which needs a kind of its own (several words, in the order the row says, and one of them maybe to a register), would crash in the emulator. The tests have none in their programs' native runs. And the dispatcher must know `EK_PRECOND`: a miss leaves at the pc it was entered at, so the interpreter has to do that block before the code there is asked again, or it never goes on.

How the code gets into a file, is loaded, entered and left, the cold side entries among it, and who builds which part: [AOT-FILE.md](AOT-FILE.md), the contract for the next two workflows.

Later, before any code is loaded: relocations and the rest of that list (calls of C functions and stubs, no call records, `gmem_fast` in the context).

## HLE functions (agreed, AOT only, not in the JIT)

- nullGC has a list of well known functions by name; the game's config says which address is which: `fn 80012340 hle sqrt`. A tool that writes such lines from signatures comes later.
- A call of one becomes the native op or C call in the caller, with the entry's own effect record (sqrt: in f1.0, out f1.0, no memory), so callers keep everything else in registers. An unknown caller gets the function's own code.
- It costs the guest cycles the routine takes (the entry's default, `cycles=N` in the line), the game's clock stays. `crc=X len=N` in the line, optional: the line counts only if the code there matches.
- First: `sqrt`, the C library's bit by bit one, correctly rounded, so the host's instruction gives the same bits (vsqrt.f64). The Gekko has no square root instruction.

## The checker of finished code

`aot_a32_valid.h`. Truth is a function as the allocator leaves it (its validator has passed it). Checked is what is in memory: bytes and the address they are for. It uses nothing of `a32_enc`, `a32_emit` or the passes behind the allocator. On whenever validators are (`--analyze`, `aot_frame`, `aot_a32`): a refusal stops the build as any other, `code: b3 %120 a32_add (+1C4): r5 is .., not ..`. Four parts, side blocks go through the first three as functions do:

1. **`av_rows`** (`aot_a32_same.cpp`), at the end of the function's compilation: the final rows against the ones behind `alloc`. The same rows in the same order with the same operands, registers and maps, but for a list of changes, each with its own condition: `frame`'s rows in for a head, a call, a return; prologue, stack test and charge as extra rows; stores moved over a tail call's place, if the callee has no part in them; a compare chain made a table; a shift marked to be done by the next row. Charges are left to part 2.
2. **`av_check`** (`aot_a32_valid.cpp`, with the rules in `aot_a32_rows.cpp`), once the function's code is written: two machines run next to each other through each block. One does what the rows say, by rule. The other runs the code, decoded by `aot_a32_dec.cpp`. Both start a block with the same names in all places (registers, s registers, frame, context), and values are expressions, each made once (`aot_a32_expr.cpp`): the same number is the same value. Behind each row every place either of them has written has to be the same, unless the row says that nobody asks. So: registers and spill slots at block ends, stores and their order (memory is a value too: a store makes a new one of the old one), conditions, targets, arguments, the frame, saved registers and sp on each way out, the clock at each record and at each look at the time, maps, records, tables, conventions, the places the function may be entered at. Floats: the same operation of the same inputs.
3. **`av_image(m, p, at, ..)`** (`aot_a32_image.cpp`), at the end of `an_link`: where each branch between functions goes, tables, the table for calls by pointer, standard entries, and thunks (each argument and result from where one side has it to where the other looks). `p` is where the bytes are, `at` the address they are for: for a file that was loaded and relocated, call it with the area's bytes and address. It looks at the branches and tables by `m.rel`, so the caller needs that list and `m.fn`; what is inside of the functions is part 2's and doesn't change by relocation, but for C's addresses. Junk (`aot_junk`) is right on the way from outside only, in slots the function's `jin` and `jout` have, behind the byte that says the float is two f64s.
4. **The ways in**, the end of part 3 (`ways` in `aot_a32_image.cpp`, `aot_a32_way.cpp`, `av_way` in `aot_a32_valid.cpp`): `an_mod.ent` has an address once, in order; each is its function's standard entry, its side block, or a joined way. The code of each joined way is run against its recipe (`an_exp`, `an_to`, `an_tst`, said again from what `ANX_*` mean): the tests and nothing else are asked, first, and lead to the side block; then every register, frame and context place the recipe has is right, with it the return address at sp, the frame of the thunk its results go back by, the function's own with what it saves, lr, the clock; nothing else is changed. The guest's stack by `ANT_STK`: r0 on the way there is the recipe's address, all that is read is within `AN_STK` of it. **Every place a record can leave at** (a call, the time, an exit, behind an interpreted insn) has an entry, or is on the list of those nobody has code at (`an_mod.away`): `it can be left at X , there is no way in`.

A **side block** differs in this: every register is its own (the dispatcher keeps C's), but r11, sp and lr; where it goes on by a branch (`ANR_ENT`, `x_side`) they are what the dispatcher left, the clock isn't off, the map is empty, and the branch goes to the entry of that pc (part 3), over the insns that put the guest's lr at sp if it is a function's own.

The decoder takes the forms our compiler makes and no others. `aot_a32_dec` compares its text with objdump's, for words by lot of each form and for the code in the file `NGC_AD_CODE`.

### A new row, a new idiom

- **A new instruction**: a form in `aot_a32_dec.cpp`, with its text, and a line in the test's list of forms; what it does in `step()` of `aot_a32_exec.cpp`. Until both are there the check stops with `isn't an insn anybody makes` or `what it does isn't known`.
- **A new row**: a `case` in `aot_a32_rows.cpp`, in the function for its kind (`ints`, `moves`, `places`, `mem`, `fast`, `frame`, `exact`). Say what it does, not how: `x_res(0, xadd(A(0), A(1)))`. `A(k)` is operand k, `x_res` a result (a word or a double), `x_flags` flags, `x_load` / `x_store` / `x_ctx` memory and context, `x_spill` a frame place. What the row's `HF_*` and `hop_clob` allow to be lost needs no word. Without a rule: `no such row`.
- **Another code for the same row** mostly needs nothing: expressions are brought to one form (sums sorted with their constants together, masks and shifts of constants, fields, selections). If the check says that two things differ which are the same, add the identity to the maker of that expression in `aot_a32_expr.cpp` (`xadd`, `xand`, `xbf`, `xsel` ..), never an exception in the row. An identity is a line of algebra that holds for all inputs; try it on all small ones first.
- **A row whose code branches**: `x_way(cond)` or `x_if(flags, cc)` where it asks: the rule goes on once for each way, with the condition known. Both ways have to end alike. The code may ask in the other sense, but in the same order, and nothing else in between. What it asks may be the same only for values that can come there: then the row has to say why.
- **A call of C**: `x_args(..)`, then `x_stub(f, id, ANT_.., &site, how, results)`: the code has to be at the `bl` with the arguments in r0 on, the same state but for what a call may lose, and a record that says what `site` says.
- **C called without a stub** (AOT-FILE.md 3) will need: a kind of `an_rel` for it (`to`: its number in `aot_cfn.def`; `av_code.rel` is made in `aot_nat.cpp`, from `an_mod.relo` then), and next to `x_stub` one that asks for that kind and has no record. Class P: `XC_CALL` without a new state of memory and context. X: with it. T: arguments 2 and 3 are `xk(gpc())` and r10 + rem, r1 comes back as a new value n; `x_if(x_sub(n, xk(0x80000000)), EQ)`: that way is `x_stub(leave, ANS_INTERP, XC_LEFT)`, on the other r10 is `xsub(n, rem)`. The registers above r3 are free for all of that already.
- **A new value or place in a recipe** (`ANX_*`, `ANO_*`): a `case` in `aot_a32_way.cpp`. Under it is `av_way` (`aot_a32_chk.h`), for a way in by anybody. It is told where the way starts, where it joins, where it goes if a test fails, and by a function what has to be where: a recipe is written with the same calls as above (`xs_load(s, slot)`, `xadd`, `xsh`). It proves: every place listed has its recipe's value at the join; sp, r10, r11, lr as they have to be; each test is asked, no other one; before a test fails, and at the join, nothing in the context, memory or the caller's stack is changed that isn't listed. `aot_a32_valid`'s `t_way` is an example with all of it. It doesn't look whether a load off a guest pointer comes behind that pointer's test. Whether the recipe is right at that place isn't its question: that is `aot_enter_valid.cpp`'s, and irint's.
- **Break it once**: `aot_a32_valid` (tests) plants faults in what the checker has found right. New forms of code are in there by themselves if their instructions are; a new sort of fault is a line in `muts`.

### What it is worth

`aot_a32_valid` changes one thing at a time in code (each kind of instruction: registers, constants, conditions, offsets, order, a missing one, branches one off ..), records, maps, tables, relocations, rows and linked images, some 100 sorts, and wants a refusal. What gets by is listed with an example, and **on an ARM build the program is run with it**: it has to do the same as before. All that got by so far does the same:

| gets by | because |
|---|---|
| flags set where they weren't | nobody reads them before they are set again |
| `movlt` without its condition, in front of `movgt` and `moveq` | the other two cover the rest |
| `eor` for `orr`, `cmn #0` for `cmp #0` before `eq`, `sub` for `add` of 0x80000000 | the same value: the bits are known, or only Z is asked |
| two instructions of a chain of sums or masks the other way round | the same |
| a branch to the instruction in front of the right one | that one goes there too, or does nothing |
| a field a bit wider, a byte for a word | the rest is known to be 0 |
| the lr taken off the stack behind a call that never comes back | not run |
| a prologue's or stack test's row a place further in the rows | the code is what counts, part 2 has it |

**In our own code it found three faults** that no random program had shown. First: `lfs f0 ; stfs f0 ; lwz r0` of the word just stored, where only a map or a phi has r0. The single had been made a word in a gpr by then, and the row that takes its bits read an s register that nobody had written. 46 functions in the images of 6 games (Crash, nbench and our dols: none); `aot_late` has it now. Second: the prologue was only kept off a *return* that is reached with and without it, not off a jump out of the function: left there with the frame on, the record said there is none (a function of cube_tex, with `noassume lr_paired` only; `aot_frame`'s `t_text`). Third: the prologue in the second case of a jump table, whose table goes past it: those ways took a frame off that was never made (one function of one game; `t_text` too).

### What it doesn't see

- **What the allocator's validator, `aot_enter_valid.cpp` and the rules themselves take as said**: a rule that is wrong in the way the emitter is. What the rows mean is written down twice, by hand; `aot_a32` and `aot_frame` run both on ARM.
- **`nopass alloc`**: the rows are taken from behind its passes for floats that wait (`kLateOld`).
- **The shared stubs' own code** (`ANT_*`: save, call `an_c`, the calls by pointer's sum, enter, leave, `ANT_STK` and `an_stk`), the thunk's record in C, `an_c` and `an_load`. Written once, run by every test.
- **Which C function an address is**, once calls go there without a stub.
- **What the analyser knows of a table** (which addresses can come there), of values at the entry (`known`), of effects of calls: the summaries.
- Alignment of doubles in guest memory, and whether two host addresses are the same place: stores to memory stay in order, so it never has to say.

### Cost

Crash: 637,468 rows, 46,824 ways through some of them, 1.7 to 2.2 s of runs of 42 to 50 s on a loaded machine, about 4 % (`the code's check`, parts 1 and 2; nothing is linked there).

## Whole programs: homebrew and nbench

The submodules' 16 homebrew dols and nbench (`--aot-build`, no config) run from their files. `tests/aot_run2.py` compares, field by field, a crc of each: the JIT with `--fp exact` is the interpreter's, the AOT is the JIT's with `--fp fast` (which isn't the interpreter's by design: 9 of the 16 differ from it somewhere). ctest has 3D_sample5 and cube_tex (`hb_aot_*`, ARM builds with `NGC_AOT_BUILDER` set).

- `--gx-wait`: with `--gx-sync relaxed` and a gx thread what a field looks like when the guest gets to it depends on the hosts' threads. This waits for the thread at each point the guest can see; the code is the same. For comparing only.
- `--aot-check`: the code is compared with the file again as it lies in memory, relocated. On in the tests.

15 of 16 are right in every field. **swiss stops** at its 50th field, loudly: it unpacks itself over its own code (a known limit, not handled by design). With the 31 fields the others are compared for nothing of its file has run yet, that is an exit 3 too. Between 81 and 98 % of the guest cycles are AOT code; the rest is interrupt handlers (the JIT's by decision) and what runs with msr[fp] off and has floats. Nothing worth a number has no way in.

On a Pi 4 (A72, not the board's A9; null backend, `ondemand` governor, the middle one of three rounds; with the ways in loaded on their first use and the stubs of accesses that aren't RAM):

| | JIT | AOT | |
|---|---|---|---|
| nbench-gc, all ten tests | 42.55 s | 32.14 s | |
| nbenchf-gc, the three float tests | 13.18 s | 8.65 s | |
| 3D_sample5, 3000 fields | 1.65 s | 1.61 s | a good part of the AOT's is loading |
| 3D_sample5, 15000 fields | 6.66 s | 6.53 s | before that |
| 3D_Light1, 600 fields, no config | 1.45 s | 1.38 s | not the same work, see below |
| .., `--gx-wait` | 2.92 s | 2.90 s | |

nbench's tests, s (the middle one of three): numeric sort 6.20 and 4.65, string sort 3.04 and 2.09, bitfield 3.96 and 3.04, fp emulation 4.48 and 2.86, fourier 4.20 and 2.66, assignment 3.83 and 2.94, IDEA 3.70 and 2.45, huffman 4.52 and 3.94, neural net 4.33 and 3.32, lu decomposition 4.16 and 4.04. nbenchf: fourier 5.24 and 2.97, neural net 4.40 and 2.90, lu decomposition 3.50 and 2.63. None is slower than the JIT; lu decomposition and 3D_sample5 are 2 to 3 % ahead, that is level.

Both columns are of the release's kind of build (`NGC_AOT_RUN` only). A build with the compiler in it (`NGC_AOT`) has a slower JIT: 2.5 s for the 3000 fields, 43.5 s for nbench; a JIT of that one is nothing to compare with.

The JIT's times are without `--test`: that turns its regions off (66 s for nbench).

The guest's own times in nbench's table are the JIT's to the last digit.

`tests/aot_bench.py` is that measurement: `aot_bench.py [--build pc's nullGC_headless | --files DIR] [--rounds N] [--most X] nullGC_headless [emulator ..] -- nbench-gc.dol ..` times each test by the host's clock, JIT and AOT by turns, and fails if the guest prints another line on one of them, or with `--most` if the AOT takes more than that part of the JIT's time. The dols aren't in the tree: `-DNGC_NBENCH="path/nbench-gc.dol;path/nbenchf-gc.dol"` makes it the ctest `bench_aot` (label `bench`) in ARM builds; built on an ARM it is measured (three rounds, no slower than the JIT), cross built only the first 2000 million cycles are compared, qemu's times say nothing.

**Large functions in parts** (mended, step 2 above) were why IDEA and fp emulation had become slower than the JIT: a part that is entered with the frame up and goes on in another part jumps out with r1 not back, such a function isn't called natively since 3f1065c, so each call in it came back through the dispatcher: 9,496,961 times in nbench, 348 now. (That commit is right, only the parts were wrong. With it taken out of 81a1a40 nbench took 33.1 s instead of 37.7 (one round), IDEA 2.44 instead of 4.46, fp emulation 2.91 instead of 4.65.)

### What a crossing costs

3D_sample5's cpu work is short handlers and calls through pointers: 783,000 ways round the dispatcher in 3000 fields, and 25,800 accesses that weren't RAM, half of them at one load. It took 2.05 s then.

| 3000 fields | s |
|---|---|
| JIT | 1.66 |
| AOT, all by the dispatcher | 2.05 |
| returns and jumps go on by themselves (`ANT_GO`, AOT-FILE.md 6.2) | 1.89 |
| the dispatcher finds sites and functions by an index | 1.83 |
| 15 `access` lines, no fault left | 1.64 |

By kind (`--aot-count`, 600 fields each, 3D_sample5 3000 and with its config, nbench to its end). All but the first and the faults go round the dispatcher. 3D_sample5 and nbench are of functions in one piece, the others of before that:

| | go on by themselves | exception | call | pointer, return to the JIT | time | back from the JIT | faults | handlers | guest cycles in them |
|---|---|---|---|---|---|---|---|---|---|
| 240pSuite-1.10b | 5,591,087 | 619,987 | 1,240,197 | 209,270 | 401 | 622,913 | 155,686 | 435,099 | 23.63 % |
| 3D_CubedTileDemo | 489,683 | 3,557 | 1,179 | 5,887 | 1,790 | 8,858 | 18,574 | 3,950 | 0.49 % |
| 3D_Light1 | 151,057 | 2,998 | 2,393 | 1,338 | 1,811 | 4,348 | 30,660,119 | 3,942 | 0.25 % |
| 3D_Light2 | 102,435 | 2,998 | 1,795 | 750 | 1,811 | 3,760 | 29,555,015 | 3,929 | 0.25 % |
| 3D_Light3 | 184,802 | 2,994 | 1,792 | 2,557 | 1,808 | 5,562 | 18,590 | 3,893 | 0.95 % |
| 3D_Light4 | 97,898 | 2,999 | 1,795 | 910 | 610 | 2,719 | 18,598 | 3,935 | 3.73 % |
| 3D_sample1 | 98,504 | 3,000 | 1,795 | 754 | 17 | 1,970 | 18,599 | 3,950 | 5.36 % |
| 3D_sample2 | 99,510 | 2,988 | 1,786 | 989 | 19 | 2,201 | 18,592 | 3,948 | 3.19 % |
| 3D_sample3 | 1,806,433 | 3,584 | 1,786 | 2,012 | 1,791 | 4,996 | 18,592 | 3,918 | 0.32 % |
| 3D_sample4 | 19,422 | 2,997 | 1,197 | 669 | 13 | 1,881 | 18,598 | 3,587 | 6.10 % |
| 3D_sample5 | 456,130 | 15,000 | 5,997 | 3,151 | 17 | 9,167 | 0 | 16,397 | 4.72 % |
| cube_tex | 48,688 | 4,826 | 1,883 | 31,153 | 1,808 | 34,758 | 29,559 | 5,189 | 2.05 % |
| fbo | 76,335 | 8,416 | 1,851 | 24,537 | 2,408 | 30,540 | 29,776 | 6,325 | 2.33 % |
| gl2gears | 1,195,650 | 173,313 | 1,263 | 1,400,614 | 4,868 | 1,408,831 | 29,512 | 173,165 | 5.39 % |
| nbench-gc | 374 | 0 | 0 | 0 | 430 | 431 | 0 | 0 | 0 % |
| nbenchf-gc | 143 | 0 | 0 | 0 | 149 | 150 | 0 | 0 | 0 % |
| unlimited3d | 140,695 | 2,814 | 2,761 | 2,588 | 104 | 3,883 | 17,437 | 2,713 | 1.05 % |

- nbench-gc and nbenchf-gc have no access that isn't RAM: no lines for them.
- **3D_Light1 and 2 write the gather pipe through a pointer out of memory**, 50,000 times a field, each a fault when the table was made. The JIT finds that out after the first, native code now too (stubs, AOT-FILE.md 4.1): 31 faults in a run, and 31 stubs. 600 fields on the Pi, middle one of three:

  | s | JIT | AOT, no config | AOT, 14 lines `access .. mmio pipe` |
  |---|---|---|---|
  | 3D_Light1 | 1.46 | 1.38 (235 with a fault each) | 1.37 |
  | 3D_Light2 | 1.72 | 2.14 (1.66 to 2.37) | - |
  | 3D_Light1, `--gx-wait` | 2.93 | 2.90 | 2.72 |
  | 3D_Light2, `--gx-wait` | 3.26 | 3.72 (3.27 to 3.82) | - |

  Without `--gx-wait` these runs aren't the same work: the guest draws every field or every second one, as the GX thread keeps up (15 or 30 million pipe writes). With it they are. 3D_Light2 isn't ahead of the JIT, its times go up and down more than the difference. The frames of 60 fields are the JIT's in both (`sw` backend, `--xf-exact`).
- gl2gears' 1.4 million are returns into functions with floats while msr[fp] is off (AOT-FILE.md 6.4), 240pSuite's calls of functions that switch contexts, which are never called natively, and its handlers (24 % of its cycles).
- A config made by a run with `--aot-count` is for speed only: what it saves is the way through the stub.

What is left in 3D_sample5, some 11 a field, is interrupts: an exception out of the code, the handler, the way back in.

**Handlers in the AOT, a proposal** (decided for now: handlers run in the JIT). In 3D_sample5 they are 16,400 of 33,000 times left and 4.7 % of the guest's cycles; their translated code was about 3 % of the thread's samples on the Pi, the ways out and in about 1 % by the numbers above. AOT code for them would take perhaps half of the first and part of the second: 2 % at most here, an estimate. 240pSuite is the other end: 435,000 handlers in 600 fields, 24 % of its guest cycles, a fifth of its ways round the dispatcher; there it may be 10 %, a guess. It needs: exceptions that enter at 0x500 and 0x900 as a mode of its own (translation off), a frame for them without a stack, `rfi` as a way in to any place, and the ways out in the OS's own thread switch. Worth it if a game turns out to be like 240pSuite; the counts say so (`handler`).

## Ways in (AOT-FILE.md section 5)

Every place native code can be left has a line in `an_mod.ent`, sorted by pc. One without any stops the build (`entries: X: no way in`; the checker looks for itself, by the records). Files: `aot_enter.cpp` (which places), `aot_enter_valid.cpp` (what is alive there and what it is), `aot_rcp.cpp` (the code of a way in), `aot_side.cpp` (side blocks, the table).

- **Joined**: the code makes all that is alive at the place from the context and branches into the hot code. What it is made from (`an_exp`, `an_to`, `an_tst`) isn't written down by the passes: the validator, which knows what each register holds in terms of the guest, looks for a way to make it (`make_in`), and on its last walk evaluates what was found and compares (`way_in`). There is no `h_rcp` row, the hot code isn't touched.
- **A slot nobody reads any more** may be used too, if everybody who can be left on the way there says it (`ban`).
- **An argument passed in a register only** has to be right in the context for who comes in from the dispatcher: there is no caller's frame above that would put it there.
- **Cycles**: a head that is joined in front of its own look has been charged for by nobody, another place may have been: the way in charges what the hot code has charged ahead (`an_pt.clk`).
- **The stack** isn't tested: what is read off r1 goes by one stub, `ANT_STK`; if it isn't in RAM (the locked cache) `an_stk` copies the words.
- **Side blocks**: the rest. The guest's insns from the place to the next place in the JIT's block form, everything in the context in between, no pointer taken for RAM (by a call, no fault). A call, a return and a jump by pointer go back to the dispatcher. One set for all functions, by pc; shared code has only these. A place behind a call where another function begins belongs to that one.
- **Not loaded at the start**: a way in is copied into the code area when the dispatcher first needs it (AOT-FILE.md 2.3). nbench loads 52 % of its image at the start and 93 ways in later, 6 us each on a Pi 4. `an_base` (aot_link.cpp) puts everything else in front of them.
- **Return addresses**: a function that loads the lr it returns to from its caller's frame isn't entered at its standard entry by the dispatcher, side blocks do it (`an_fn.part`).
- **Counted** in the `.sum`, a function and in all: `entries N = joined a + side b + start c ; recipes r values ; side blocks k , bytes ; shared s ; tests t , left out u ; loop heads h , by side blocks l`.

- **Return addresses, once more**: in a function that isn't `AFN_LR` the context's lr isn't what a way in returns to (`lr_other`): its first look at the time is at the pc of its standard entry, which nobody from the dispatcher may use, and was joined with the last call's lr. nbench's first test never ended. And who jumps to a function that isn't `AFN_LR` isn't either (`lr_tails`): a part of a large function may be a load and a branch, its own lr is the one it was called with, but it goes on in a part that returns to the frame's (nbench's IDEA test ran back into itself and out of RAM).

Known limits:

- **Loop heads that can't be joined** (about a third in Crash) run on by side blocks until the loop is over or something in it is joined. AOT-FILE.md 5.5 wanted the function made again without `share` and `hptrs`: that would make the hot code worse for a case that comes once in a time slice. Most are values a pass has carried around the loop (a product, a stepped pointer, a value of an earlier time around) that no slot of the guest has.
- **The context's words, once more**: a store the function has made ahead of a way in may be that of an insn further on, of a slot nobody reads until then. What the guest has in it there may even be the same value: who was left on the way still hasn't written it, a dead slot isn't in his map. So a context word counts as there only if somebody reads it behind the way in, or the way in asks for it (then it is live, and the maps have to say it); otherwise the way in stores it. fp fast 970,001 returned with an old r0: r0 = lr at the start, dead in a loop it was left in, loaded again by the epilogue, stored above the epilogue's first insn.
- **Two singles in one slot of the own frame** (a pair the allocator spilled) aren't made by a way in: `ANO_F` fills the low word or both as a double. A place that needs one goes on by a side block.
- Side blocks take about half more room than they need to because no access of theirs may fault.
- **Alignment checks** (`--fp exact`) aren't shared between guest blocks of a function: a way in goes past the ones before it (`al4_run`, the checker's `aligned`).
- `--aot-entry-noram`: a pointer the guest has outside of RAM faults then in code without a fault record.

Tests: `aot_side` leaves random programs at each look at the time in turn and enters right there again: joined, by side blocks alone, without the pointers' tests; and two programs by hand (a tail call to a function that isn't there and is told its lr, two functions with one tail). `aot_frame` enters by the same table.
