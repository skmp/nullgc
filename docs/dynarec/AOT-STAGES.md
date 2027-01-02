# AOT stages 1 to 8: the design

How the stages of [AOT.md](AOT.md) ("Order of the next stages") are built: the IR between them, what each may rely on, who edits what. Written as the plan the stages were made by, and kept as that: who does what when, and what "is a stub", is history. The stubs change no output; three things of this design are real already, since the code was wrong without them: `chg` (below), the rule for context functions, the passes' table.

All examples are made up. Numbers with "guess" are guesses; the others were read from the analyser's output of a retail game, weighed by how often its code runs.

## What the final code looks like today

From reading the hottest functions, `before` to `final`:

| seen | why | stage |
|---|---|---|
| every block loads its values again (90 % of the context loads are at a block's head), with r0-r3, r12 and lr free | values don't cross blocks: a pin for the whole function, or the context | 2 |
| a register held by a value the hot loop never reads | a pin is for the whole function | 2 |
| `lr`, arguments and everything dirty stored before each call; all of it stored at the return | the context is the convention | 1, 2, 4, 8 |
| a vertex loop with many single pipe writes, ten instructions each, over several blocks | runs end at a block | 3 |
| `index * size + base` and its host pointer made in each iteration, the same pointer of a global in each block | cse is per block; host pointers exist only after select | 5 |
| compare and carry results made in each iteration, only the last one is wanted | a store of a slot is a use | 2 (a map entry isn't), 5 (moves it out) |
| 5 % of the time in one bit by bit `sqrt` | | 6 |

Per guest instruction, weighed: 1.68 A32 rows, 0.157 context stores, 0.122 context loads, 0.043 constants, 0.057 pipe writes at about 10 instructions each. So the context traffic (stages 1, 2, 4, 7, 8) and the pipe (3) are the two big ones, address arithmetic (5) comes next. By cycles, of 332 per 100 guest instructions: loads of RAM 68 (the largest kind), time checks 19, host pointers 16.

FP scheduling (the A9 has no out of order VFP: a `vmla` followed by its user waits) and NEON for loops of singles are not in any stage. They were seen in the matrix code and are worth a stage of their own later.

## Decisions in short

1. **The optimising stages (3, 5, 6) work on the M level in SSA form**, before select. irint runs that form, so `aot_fuzz` checks them on any host, without an allocator. What they need to see (host pointers, the pipe's position) becomes an M value of its own.
2. **Values stay values up to the allocator.** Guest slots become SSA values too. What the context lacks at a site that may leave is said by a **value map** on that site, not by stores.
3. **One allocator** turns SSA into registers: first what is in a register where (spill), then which (colour). A slot's context word is one of the spill places.
4. **The old way stays**: `nopass alloc` is today's `ossa` + pins + ra, on the output of the same M passes. So each stage can be tested, measured and merged alone, in any order. (Later the pins went: it is `ossa` + ra, the slots in memory between blocks.)
5. **The frame is made last**, from what the allocator says. It needs nothing of the others but state maps.
6. **Conventions are data** (`aot_conv`), standard for every function until stage 4.

## The rules everybody has to have the same way

Each of these was open or wrong in the first version, and five people would have filled it in differently.

1. **What a call leaves alone is `chg`, not `out`.** `ir_eff.chg`: every slot written in the call or in anything under it, brought back or not (`out` is in it). A function that saves r31, changes it and restores it has it in `chg` only. A forced exit in the middle of it writes *its* r31 to the context, and its frame in guest RAM has the caller's r31, read from the context. So a caller's dirty r31 has to be in the context before that call. **A site over a call never lists a slot in `chg` or `in`** (`nir_validate` for `vm=`, `ra_valid` for `sm=`; `home` is allowed, it writes nothing). With it no slot is written by two frames, whatever order they are unwound in.
2. **A map is one parallel assignment.** All sources are read (registers, spill slots, context words), then everything is written: slots, then guest memory. `cmp*` entries come last, they use the slots' new values (so).
3. **Unwind first, then deliver.** The interrupt or exception is taken by the dispatcher when the context is whole and no frame is left: the handler may switch threads.
4. **Whole context functions are never called natively** (`AFN_CTXSW`: the OS's save and load of a context, setjmp, longjmp). A call of one is a forced exit at the call: the map lists all that is dirty, the frames above go, the dispatcher enters the callee with an empty host stack. About 100 a second, so its price is nothing. The indirect calls' table has no native entry for them. After that `rfi`, `longjmp`, a thread that goes on elsewhere never see a host frame that isn't theirs, and a "return" into a frame that is gone is just the dispatcher going to a resume entry.
5. **Native code is for one mode** (`mtag`). Everything that changes it leaves.
6. **The dispatcher may be given a pc without an entry** (an exception's return to the middle of a block, after a fault or FP unavailable). The JIT or the interpreter goes on until a pc that has one. No entry is made for such places.
7. **Time is up when r10 <= 0**, as in the JIT (`subs ; ble`). Not "negative".
8. **What a pass takes for granted it writes to `aot_cur.assumed`**; what it needs of the program comes from `aot_cur.p`, `aot_cur.fn` (p can be 0: a test's ir, then nothing is known).

## Pass order

| # | pass | level | in | out | switch |
|---|---|---|---|---|---|
| 1 | gdead, lift (with `hle`), adrop, ctrack, adrop, join, gchk | G > M | G | M, SSA, the context right at every block's end | hle: `ANP_HLE` |
| 2 | cse, dse, dce | M | SSA | the same; event heads may have dse's lazy compares | cse, dse |
| 3 | `pipe` | M | known pipe writes `gp_w*` | `gp_put*` off a position that is a value | `ANP_PIPE` |
| 4 | `share` | M | SSA | SSA; values over blocks, out of loops, `hptr` and accesses off it | `ANP_SHARE`, `ANP_HPTRS` |
| | `unswitch`, `note` | M | SSA | `note`: `nt_open`, `nt_put`, `nt_end` in the copies of a loop | `ANP_UNSWITCH`, `ANP_NOTE` |
| 5 | dce | M | | | |
| 6 | `promote` | M | `ld_slot` / `st_slot` of guest slots | slots are values, `vm=` on every site | `ANP_ALLOC` |
| 7 | a32_legal, select over SSA | M > H | SSA | H, SSA (`h_phi`), `vm=` kept | with 6 |
| 8 | a32_mem | H | per block | what 3 and 4 left: `al4`, tested pipe runs, pointers used in one block | gpruns, hptr |
| | `copies`, `fold`, `early` | H | SSA | see AOT.md | `ANP_COPIES`, `ANP_FOLD`, `ANP_EARLY` |
| 9 | `alloc` | H | SSA, `vm=`, a convention | `P_RA`, no phi, `sm=`, the saves | `ANP_ALLOC` |
| 10 | a32_peep, `charge`, `frame` | H | `P_RA` | prologue, native calls and returns, cold parts | `ANP_FRAME` |

`nopass alloc`: 6, 7 and 9 are `ossa`, today's select and ra (the pins too, until they went). `before` is the JIT's way: 3 to 6 don't run for it.

What a pass may rely on, always:

- `nir_validate` holds. A pass keeps `vm=` of a node it makes in another's place (`f.vmap[new] = f.vmap[old]`), and counts a map's operands as uses.
- A pass that isn't there left the plain form: the next one takes both. `share` without `pipe` sees `gp_w*`; `alloc` without `share` sees `a32_hptr` in one block only.
- After 6 the context holds a guest slot's value only where a `h_stctx` says so. Before 6 it is right at every block's end and every sync op.
- Block frequency is `pins_weights` for all of them (8 per loop level, halves at branches), so two passes never disagree about which block is hot.

3 before 4: the pipe's position and what is written are values `share` can move (the position itself it leaves alone: `gp_*` rows have side effects). 5's dce has to come before `promote`, or dead values would be put into maps.

## Shared: value maps

`nfn.vmap[node]`, text `vm=[slot:kind:operand ..]`: at this site the slot is worth that, and the context doesn't have it. A slot that isn't listed is right in the context, or nobody reads it.

```
%9 = gblk aux=0x80004010 gi=4 vm=[r31:val:%12 r9:val:#0 cr0:cmps:%3,#8 f1.0:f32:%7 r4:hptr:%20,%21 r5:add:%3,#4 cr1:word:%8]
```

| kind | the slot is | after `alloc` (`sm=`) |
|---|---|---|
| `val` | the operand | `reg`, `spill`, or `k:-:value` for a constant |
| `word` | a cr field: its context word | `word` |
| `f32` | an fpr lane: an f32, widened | `f32` |
| `hptr` p,k | key - pointer: a guest register that steps with a host pointer (`hpkey`, see AOT.md) | `hptr:r4/6`, `hptr:r4/255:..` for a constant key |
| `add` a,b | a + b, made at the exit only | `add:r4:0x10` |
| `cmps` `cmpu` a,b | a cr field: the compare, with so as the slot holds it once the others are stored | `cmps:r3/255:0x8` (/n the second register, 255: the constant) |
| | made by `alloc`: the value is in *another* slot's context word (a move of r3 to r31, r3's word still right) | `r31:ctx:r3` |
| | made by `frame`: the guest address this function returns to, where the next site up goes on (lr, and the word lr is saved in) | `lr:ret:0` |

- Allowed on ops that sync or may leave (gblk, call, call_ind, al4, interp, chk_npc, exits, ret). The entry `gp` alone (`S_GP`, the pipe's position, see stage 3) may stand on any op that may run C.
- The uses are weak: they never force a value into a register at the site. A value in a spill slot is written as register `h7.n` in `word`, `f32` and the operand kinds (`sm_sp`), n from 0 to 30, slots 31 to 62 are `h6.n`, 63 to 94 `h5.n`: those over that are for `spill` entries only, so `alloc` gives the low ones to such values.
- `add` and `cmp*` are what "only the last one is wanted" becomes: a loop that compares each time has the compare in the maps, and no instruction in the loop but the branch's own.
- A `vm=` entry is not a store. Memory gets the value by a `st_slot` / `h_stctx` where somebody reads the context: before a call whose record has the slot in `in` or `chg`, before `interp` for the slots its insn reads, at a `ret` for `live_out`, before exits (there the exit's cold part does it: the entry stays an entry).
- Maps list **dirty** slots only. Sites with the same map may share the list (`nir_compact` keeps it one). The pool has 65,000 words: a function that runs out is refused. If one does, the lists get a pool of their own.
- irint writes the whole map to the context before it runs the node. A wrong entry shows as a wrong register at once when an event is taken there, which `aot_fuzz` does at random.

## Stage 1: the frame

Files: `aot_frame.cpp` (rows, entries, records), `aot_charge.cpp`, `ops_a32_frame.def`.

### Shape

One native function per guest function (and variant). r11 base, r10 cycles left, r12 and lr scratch, sp the host stack. `bl` of a known function is a host `bl` to its body.

```
body:    push {r4, r5, r6, lr}        ; only what alloc used, lr unless it calls nothing. An even number (r6: only for that)
         vpush {d8}
         sub sp, sp, #8               ; spill slots and names, 8 bytes each, sp is 8 aligned at every call
         ...
         bl  body_of_callee
         ble cold_12                  ; time is up (flags of the callee's last subs r10)
         ...
         subs r10, r10, #5            ; the last block's charge
         add sp, sp, #8
         vpop {d8}
         pop {r4, r5, r6, pc}
```

- **The save area moves to the context.** The runtime's stubs (`s_time`, `s_evall`, `s_gpb`) save registers at fixed offsets from sp today, in the dispatcher's only frame. With a frame per function they save to an area off r11. One CPU thread, never nested: the stubs run C, C doesn't call guest code.
- A function saves only what it uses. A leaf with r0-r3, r12 only has no prologue at all.
- The frame record belongs to the *site*, not the function: a function whose hot way needs nothing saved (an early return) may have `a32_prol` behind it, in the block that dominates all uses of what it saves. Sites before it have the empty frame. In a loop never.
- `alloc` gives the register set, spill slots and names; `frame` adds no register use. Reach: a slot past 1 KB (`vldr`) is reached by r12, past 4 KB (`ldr`) the function is refused.

### Rows and text

A line after `rgn`, as the `pin` lines: `frame saves=r4,r5,lr,d8 slots=1 conv=std`. In `nfn` it is a struct (saves per bank, slots, flags), printed only when set.

| row | meaning | hot size |
|---|---|---|
| `a32_prol` | push, vpush, sub sp. First node of block 0 | 0-3 insns |
| `a32_call <eff> aux=pc sm=[..]` | `bl body` ; `ble cold` | 2 |
| `a32_calli %v, <eff> sm=[..]` | the target's native entry by table, `blx`, `ble cold` | 5 |
| `a32_tail <eff> aux=pc` | epilogue, `b body` (terminator) | 1 + epilogue |
| `a32_fret _, <in ..>` | the last charge as `subs`, epilogue. With a guest address (`lr_paired` off): r12 = it | 1 + epilogue |
| `a32_sw %i, b20, b6` ; `a32_swc b21, b7` | a jump table, below | 2 |
| `h_gblk`, `h_chk_npc`, `h_exit*` | as today, their cold parts by records | |

`a32_call` replaces `h_call` one for one: same operands, same record. `nopass frame` leaves `h_call` and `h_ret` as they are.

### Returns: one flag

- The callee charges its cycles. The last charge is `subs r10, r10, #n` right before the epilogue (`add sp`, `vpop`, `pop` leave the flags alone), so LE says "time is up" at the return point. If anything comes between the charge and the epilogue (an access that may see time, a compare), the epilogue starts with `cmp r10, #0` (one instruction more).
- The caller's return point tests it once: `ble cold`. That is the check of returns the board's setting asks for; the callee's return has no other.
- **`lr_paired` off**: the callee leaves the guest address it returns to in r12. The return point is `movw lr, #lo ; movt lr, #hi ; cmp r10, #1 ; movlt lr, #0 ; teq r12, lr ; bne cold`: still one branch for both, 6 instructions instead of 1; the cold part has the address in r12. Not there with the assumption on. The option is the assumption itself, no second switch.
- A forced exit doesn't come back through the return point, so no third status exists.

### Time and the scheduler

- Checks as `--cycle-checks reduced`: loop back edges (`h_gblk`), function entry (the first block's), returns.
- A function that calls nothing and has no loop has no check at entry and no resume point ([AOT.md](AOT.md), stage 7): its caller tests at the return.
- The longest way without a check is then a straight one through one function and its leaves: bounded by the code, not by the data.
- Idle skips (a loop that waits) stay a C call that returns, not an exit through the dispatcher.
- Time up at any of them goes to one shared routine `s_time` with the site's record: registers to the save area, `pc` and the clock from the record, C runs the scheduler. **Nothing to deliver: registers back, go on.** The host frames stay. Only a pending interrupt (or a stop) makes it a forced exit.
- C may have moved the gather pipe to `gp_buf` meanwhile: with a `gp` entry in the map the routine writes `gp_fill` before C and gives the register its new value after it.
- The clock is the guest's, exactly as now: every site's record has the cycles it is away from the charge.

### Fewer charges (`charge`)

Today each block has a `sub r10`. A site knows its distance from its block's head; let it know the distance from the charge instead (`dt=`, a signed 16 bit number per block, in `irb.ann`, printed on the block line). Then a charge can move:

```
b1 .. g=0+4                b1 .. g=0+4   charges 4+2 = 6
  cbr %c, b2, b3           b2 .. g=4+5   dt=2: charges 3 more
b2 .. g=4+5                b3 .. g=9+2   dt=2: charges nothing
b3 .. g=9+2
```

The dominator takes the least of its successors when every path to a check, call or return charges the same in total. Never over a loop's head, a call or a check. Exact: tested by comparing the clock at every exit.

### Forced exits

An interrupt is taken, an exception, `mtmsr` that lets a pending one in, code nobody compiled, a mode change. Guest state goes to the context, the host frames are gone, the dispatcher goes on at the guest pc.

- Each call site has a record, found by its native return address (sorted table, binary search: rare). The innermost site's record comes from the exit itself.
- `s_unwind`, one routine: with the registers in the save area, write the innermost map to the context; take the frame's record: read back the r4-r9 / d8-d15 it saved (now the save area has the caller's registers), step sp, look up the return address, write that site's map, go on until the dispatcher's address.
- A frame writes what it owns: the slots its map lists. They can't collide: rule 1. The debug build asserts it (each slot written once).
- `ctx:` entries read the context as it is when their frame is reached. A frame further in has written nothing they read: that slot would be in its `chg`.
- Memory entries (stage 7) need the r1 of *their* frame. The site's record has the distance from r1 here to r1 at the function's entry; the routine starts with the context's r1 after the innermost map and adds it up on the way out. A function whose distance isn't static at each site has no memory entries.
- lr: where a function's guest return address is, is said by its maps as any slot (`home`, `reg`, `ret`). `ret` is the next site's guest pc; for the outermost frame it is what the standard entry or the resume stub pushed beside its return address.
- Then `sp` from the context (the dispatcher's), jump to the dispatcher.
- Threads of the guest OS need nothing: a switch happens in an exception handler or behind `mtmsr` / `rfi`, all of which unwound. The host stack never holds more than one thread's calls.

Record of a site (cold data, 4 byte aligned):

| | bytes |
|---|---|
| native return address, offset in the function | 4 |
| guest pc to go on at, as an offset from the function's | 2 |
| cycles away from the charge | 2 |
| map: index into the function's list of maps, shared between equal ones | 2 |
| frame: index (one per function and place of the prologue), r1's distance with it | 2 |
| map entries | 4 each, 8 with a constant |

Guess: 12 bytes a call plus 12 for its map, with half of the maps shared.

### Entries

- **Body**: native callers.
- **Standard entry**: `push {lr} ; bl body ; pop {pc}` with the arguments loaded and the results stored around it as the convention says. With the standard convention it is the body. Unknown callers and the dispatcher take it.
- **Resume entries**: one per resume point (after each call, checked loop heads, after ops that may leave). `bl s_resume ; .word record`, 8 bytes: the shared routine makes the frame from the frame record, puts the return stub's address where lr is saved, and jumps to the point's resume block (below), which loads the registers.
- Variants: only the generic function has resume entries. A variant's site resumes in the generic one, from the context alone: what the variant knows as a constant is dirty from its entry on, and its maps list it (`k`), unless the caller stored it.
- **Return stub**: a resumed function's caller has no host frame. Its return address is the stub: results to standard form, `pc` = guest lr, dispatcher. One per result form, so one with the standard convention.

`alloc` makes the **resume blocks**: normal IR, cold, behind the hot code. A slot's value is loaded from the context; any other value alive at the point (a hoisted `index * 36`, a host pointer) is made again from slots:

```
b40 (resume of b12)
  %90:i32 = h_ldctx r31
  %91:i32 = a32_lsl %90, #5
  %92:ptr = a32_hptr %91
  h_br b12                ; the edge's moves put them where b12 has them
```

So resume points are extra edges into the function, and the allocator treats them like any edge (weight 0).

Rule for everybody: **a value alive over a resume point is a slot's at that point, a constant, pure in those, a frame word's (stage 7), or has an `rmk`.**

`rmk %v, %x` (M, `ops_share.def`) says how: %x is made of slots at that place and is worth %v. It is needed for what a phi steps: of `phi [i0 * m + b, a + k * m]` nobody can see any more that it is `i * m + b`, and `share` knows it when it makes it. One row at each resume point the value lives over, right behind it. No code; its operand %v is a weak use as a map's; `alloc` puts %x's nodes into the resume block and nowhere else. irint compares both sides (`rmk_bad`, asked by `aot_fuzz`), so a wrong recipe is found without an allocator. Select drops the row today; its H form is stage 2's.

A resume block may load memory only from this function's own frame. `aot_alloc_valid` checks the rule for each value alive over a resume point.

### Jump tables

M: `aot_form`'s chain of `BF_SW` blocks stays the CFG (two successors a block), no pass has to learn of a third. When all targets are known and the index is proven to be in the table, the first block's compare becomes `switch`:

```
b5: switch %i, b20, b6         ; %i: 4 * the index
b6: swcase b21, b7             ; no code, only the edge
b7: swcase b22, b7             ; (the last one)
```

A32: `adr r12, table ; ldr pc, [r12, %i]`, the table (a word an entry, `count` words, several to one block) in the literal pool. The chain's blocks have no code, so no edge out of it may need a move: `alloc` splits those edges at the case blocks. The guest's load of the target dies unless ctr is wanted later. A table that isn't sure keeps the compares and ends in `exit_ind` as now.

### The host stack

The deepest chain of frames without recursion is computed from the call graph and reported. Functions in a recursive group, and the standard entry when an unknown call came through it, look at a limit: `ldr r12, [r11, #stack_lim] ; cmp sp, r12 ; bls cold` (3 instructions, there only). The limit is the end of the stack plus D plus what C needs: D is the deepest chain that has no such look in it, so nobody between two looks can run out. Cold: a forced exit at the function's own entry, the dispatcher starts again with an empty host stack.

### Size

Hot, against today's placeholders (a word a site): a call 2 words, a return 1 to 4. Cold: per call 8 bytes of code and about 24 of record, per resume point 8 and its block, per checked head 8. `aot_a32_stats` gets `cold` and `data` bytes apart from `bytes`.

### Tests

- `aot_a32` on ARM: functions call each other natively (no callee in irint). The state in the context after a normal end, and after a forced exit at every site in turn (the test's C hook of `s_time` says "interrupt" at the n-th time), against irint's.
- Resume: leave at site n, enter again there, end as if nothing had been. For every n.
- Every map, of ways in and out, and the clock at each site against the code itself (`aot_enter_valid.cpp`, [AOT.md](AOT.md)), in each function the tests or `--analyze` write.
- `lr_paired` off with returns to elsewhere; recursion past a small stack limit; `mtmsr` under two frames; clock equal at each exit with `charge` on and off; jump tables with every index and doubles.
- A callee that saves, changes and restores a slot its caller has dirty; an exit inside it.
- setjmp and longjmp over three frames; a context switch written as code of the test; a return into a frame that was unwound.
- Broken on purpose: `chg` taken as `out`; a record's frame size, one missing save, a map entry of the caller left out, `dt=` off by one.

## Stage 2: the allocator

Files: `aot_promote.cpp`, `aot_alloc.cpp`, `aot_alloc_valid.cpp`, `aot_alloc.h`; select over SSA in `a32_sel.cpp`.

### Promote

Guest slots become SSA values: Braun's construction over the M function, pruned with `gd_live` / `gd_after`. `ld_slot` goes when the value is known; it stays at the entry, after a call that changes the slot, after `interp`. `st_slot` goes; the dirty value is put into the maps of the sites it reaches; a `st_slot` is made again only where the context is read (list above), once, at the latest point outside of any loop that dominates all those readers. dse's lazy compares become `cmps` / `cmpu` entries.

```
b1: %3:i32 = ld_slot r3           b1: %3:i32 = ld_slot r3
    st_slot r4, #0                    br b2
    br b2                         b2: %5:i32 = phi [#0, %6]
b2: %5:i32 = phi [#0, %6]             gblk vm=[r4:val:%5]
    gblk                              %6:i32 = add %5, #1
    %6:i32 = add %5, #1               cbr %c, b2, b3
    st_slot r4, %6                b3: st_slot r4, %6      ; the ret reads r4
    cbr %c, b2, b3                    ret _, <in r4>
b3: ret _, <in r4>
```

### Select over SSA

`a32_sel` walks blocks in reverse post order. Changes, about 150 lines: phis make `h_phi` with the lists filled at the end; a value used outside its block (one scan before) is materialised at its def, not deferred; a deferred compare used in several blocks is made again in each (its operands are values, they live there); a cr field that crosses blocks crosses as its word. With `P_SSA` not set it does what it does today, bit for bit (`jit_hash`).

### The algorithm

Two steps, both a walk over the blocks: **spill** decides what is in a register at each point, **colour** gives the registers. Chosen over a linear scan with splitting: that one decides both at once in program order, and the loop's register pressure is known only when it is inside. With the spill step first, a loop's head decides what the loop keeps, reloads land before the loop by themselves, and the colouring can't fail for want of registers, only for want of an aligned pair. Chosen over graph colouring: no graph, no iterations, bounded time on the board. It is also today's ra (Belady, the farthest use goes) carried over block edges.

**Spill** (Braun and Hack's, extended). Reverse post order. For each block the set W of values in registers, at most K units per bank: K = 12 general registers, 62 single units (d0-d30; singles only in the low 32, a second limit). A row that clobbers r12 or lr lowers K for what lives over it.

- *Next use distance* over the CFG, in instructions, a loop's exit counted as + 100,000: from a backward pass over the blocks, two rounds. This is what makes values not used in a loop leave their register at its head, once.
- *At a loop's head*: W starts with the live values used in the loop, the closest first; what is only live through gets a place if the loop's own pressure leaves one.
- *At another head*: what all predecessors have; what some have, by distance. Edges bring the rest: a reload or nothing.
- *At a node*: operands in; over K the farthest next use goes. **Going costs nothing when a place has the value already**: preference order for what goes (at similar distance) is constant or cheap to make (`aot_remake` <= `RM_CHEAP`), in its context home, already spilled, else spill.
- *At a call* K drops to the callee saved ones: 6 general, 8 doubles; with a convention (stage 4) to what isn't in the callee's `clob`.
- The store of a spill is at the def, or at the highest place with less weight between the def and the reloads that dominates them. Never in a deeper loop than the def.

**A slot's context word as a spill place.** While value v is slot s's current value, storing v to s's word is always right: nothing may read it before the slot's next value. So v has the home (s) from its def (as `st_slot`'s value, or loaded from it) up to s's next def. A spill of such a value is `h_stctx s, v`, its maps then leave it out (the context has it), its reload `h_ldctx s`. Loaded and never changed: no store at all. If s gets a new value while v is still wanted, v moves to a frame slot before the new value is *stored* there (the new value may sit in a register: then the word is still v's).
Form: the word holds standard form. An f32 spilled there costs a widening; it goes to a frame slot (4 bytes, `vstr s`) unless the home's store is needed anyway.

**What is made again instead of loaded**: constants, host pointers of constants, an add or shift by an immediate of a value that is in a register there. `aot_remake(f, id)` (in `aot_opt.h`) is the one place that says so, for `share` too.

**Reloads make new values**: SSA is repaired with phis where they meet (the same Braun construction, per spilled value).

**Colour.** Dominator tree walk (reverse post order), a mask of free units per bank. For each def the wanted register, first of:

1. fixed by the row, or tied (`=k`: the operand's if it dies here, else a copy before);
2. the phi it feeds or comes from, the value it copies, the argument place it goes to (weighed, the heaviest first): this is the coalescing of slots over blocks: a slot's chain of values hangs together through phis and gets one register;
3. live over a call: callee saved; else caller saved, r0-r3 first, r12 and lr next;
4. a callee saved register nobody used yet costs its save and restore (2 x the entry's weight): taken only when the alternatives cost more. The spill step gets the number of callee saved registers as an input: it runs once with the count at which the marginal value (weights of what would be spilled) still pays, from one pass over the values that live over calls. No six tries.

Pairs of singles whose rows all take `d` operands could live in d16-d30 (class `p` is d0-d15 today, so vector leaves save d8-d15 for nothing): a class of its own if the count says so.

A value whose only uses are map entries costs at most the store at its def: it never keeps a register from another.

Row constraints (`evcall` r0-r2, `crpack` ! r12, call clobbers): what lives over it in a unit it takes is moved in one parallel copy before it. `d` and `q` in the VFP bank: values are coloured by width in the order of defs, singles from the bottom, doubles from d16 up when nothing needs them low, so the low bank doesn't break up. No aligned pair free though enough units are: one value moves (a copy), else the farthest is spilled and the block is coloured again; at most once a block, then the function fails.

**Edges.** After colouring each edge has a parallel copy (phis, reloads, values in other registers). At the end of a predecessor with one successor, at the head of a successor with one predecessor, else in a new block (cold when the edge is). Cycles by r12 / d31, both never coloured over an edge that needs one; the critical edge of a hot loop's latch is what rule 2 is for.

### Output

`f.hreg` per result, no phi, `P_SSA` gone, values still cross blocks: **a value's register is its def's, from the def to its last use, over blocks too.** A value that changes register is a new value (`h_copy`). So `final`'s text stays as it is, `hr=` on the def; the `pin` lines are gone. New: the head line of a block lists what is in registers there, for the reader and for the validator: `in=[%5:r4 %9:d8]`.

`sm=` on each site from its `vm=`: every operand where it is. Memory accesses that may fault keep no map (they save all registers and come back), except `gp`.

### Validator (`aot_alloc_valid`)

A forward simulation over the CFG, independent of the allocator, on the code before and after:

- State at a point: for each host unit, spill slot, name and context word: which SSA value of the *input* it holds (canon number; copies, reloads, made again constants map to the number of what they copy, a `h_phi`'s number at its block's head).
- Merge: a place holding different values on two ways holds none; except a phi's number, when on each edge the place holds that edge's operand. Goes round until nothing changes; a place only ever loses its value, so it ends.
- Checked: each operand's register holds the operand's number; fixed and tied; nothing in a clobbered unit used after; at a site every `sm=` entry holds what `vm=` says, and every dirty slot of `vm=` is there; the context word of a slot that is *not* listed holds the slot's current value or the slot is dead there; callee saved units used are in `frame saves`.
- It never trusts `in=`, NF_RA or any other note of the allocator.

A bad allocation must not pass: the test changes one register, slot number, map entry or edge copy of each of 1,000 random functions (`sm` entries, `hr=`, spill numbers, a dropped copy), and every change that alters the outcome on ARM must be refused by the validator.

### Compile time

Bound: O(nodes x log live + edges x live at them), two passes over the CFG for distances, one each for spill, colour, edges. Sets at block borders are sorted lists of value ids, not bit matrices (4,096 blocks x 30,000 values would be 15 MB). Memory: the 8 MB scratch, no heap. Measured on the PC (Crash, 2,872 functions): 0.46 ms per 1,000 H nodes and try, up to 1.2 in the largest functions (11,000 nodes: 29 and 39 ms for all tries); promote and sink 0.3 s for all, the last step as a whole 11.9 s, 16.5 s the old way. 15-20 times that on the A9 is a guess. `--analyze` prints the time per pass; the largest function counts, not the sum.

### As it is done

What differs from the text above:

- **One walk, not two.** What is spilled and which register a value gets are decided together, in reverse post order. A register wanted by a phi's web, a row or a loop's head weighs in where the farthest use is chosen, which two steps couldn't do. The price: a loop's head can be wrong about what the loop keeps. A value that was in a register there and that no way back has is left out, and the function is done again (at most twice more).
- **Callee saved registers** are tried in three sets (6 + 8 doubles, 2 + 8, none), the cheapest by `aot_a32_stats` stays. A function that saves nothing takes one run.
- **No SSA repair with phis.** Ways are made equal on the edges: moves, fills, a ring through a free register, else through a slot. A reload is a node with NF_RA and the value it stands for, not a new value.
- **Webs.** Values tied by phis want one register and share one spill slot, the heaviest webs first. Slots are given by places in blocks; a map names a slot in a byte, so only the first 95 fit a word, a float or a compare in a map, of 255. More: the function is refused.
- **Heads.** No `in=` list: `h_phi` nodes with a register or with `aux` (spill slot, context slot, dead). The validator takes each phi's row for true at the head and at the end asks every way in for it (induction over the ways, nothing to get stuck in loops).
- **`promote` stores a slot on the ways that have it dirty** when these run less than the ones where the context has it: then the slot's word stays its home.
- **`sink`** is a pass of its own on M, not in the design: equal phis become one, phis of widened singles are singles, pure values go down behind a loop or up out of it. No value is made on a way it wasn't made on before.
- A compare whose word another block wants is made once at the compare, not again in each block.

Not done: resume blocks (`rmk`, stage 1's entries), the class for pairs in d16-d30, callee `clob` sets (stage 4). `K` in the tests goes from 6 general registers and 8 units up, not from 5.

Where it is worse than the old way (of the functions that are): more values want registers than there are, and the old way left them in the context, one load a use. Here they come as a store, a load and a move; or a value kept over a call costs a callee saved register whose save runs on every way through the function.

### Tests

`aot_a32` runs its functions through it (new option: allocator off / on / limited to K registers, K from 5 up: every path gets used), ARM code against irint, maps at every call and event. `aot_fuzz` runs `promote`'s and `sink`'s M output in irint. Hand cases (`aot_a32_test.cpp`): loops that turn 2 to 28 general registers and 2 to 31 floats round, singles among them; what `sink` moves, leaves and merges. The rest (a home over a call, critical edges, maps shared or in spill slots) comes from the random programs only. `t_mutants` changes a register, a slot, a map entry, an order or drops a store in finished allocations: what the validator lets through is run and has to do the same.

## Stage 3: the pipe

Files: `aot_pipe.cpp`, `ops_pipe.def`, `ops_a32_pipe.def`.

### What is there

With relaxed sync `gp_fill` points straight into the GX ring in guest RAM when it is armed (`gpipe.h`), else into `gp_buf`. RAM is laid out like `gp_buf`, so generated code doesn't know which. `gp_lim` is before the armed end by `GP_OVER` = `GP_RUN_MAX` = 64 bytes: **up to 64 bytes may be written between two looks at `gp_lim`**. The other thread (the GX) sees bytes only when the CPU thread moves the write pointers (`gp_publish`, `s_gpb`, with the barrier there): written but unpublished bytes are nobody's, so holding the position in a register is invisible to it. Whatever in C reads or moves the pipe goes through `gp_settle`, which believes `gp_fill`.

So the one rule: **whenever C may run, `gp_fill` is right, or the site's record says which register has it.** And when C comes back, the position may be elsewhere (`gp_settle` moves it to `gp_buf`).

### Rows

| M | A32 | |
|---|---|---|
| `%p:i32 = gp_open` | `ldr p, [r11, #gp_fill] ; sub p, r11, p` | the position. In irint: `gp_fill` itself |
| `gp_put32 %p, %v, #o` (8, 16, f32) | `str v, [p, #-(o+k)]` | o bytes after the position |
| `%q:i32 = gp_adv %p, #n` | `sub q, p, #n` | no look |
| `%q:i32 = gp_chk %p, #n` | `sub q, p, #n ; ldr r12, [r11, #gp_lim] ; add r12, r12, q ; cmp r12, r11 ; bls cold` | advances and looks; the burst stub gives the new position |
| `gp_done %p` | `sub r12, r11, p ; str r12, [r11, #gp_fill]` | |
| `gp_close %p, #n` | the same with n added, `ldr lr, [r11, #gp_lim] ; cmp ; bhs cold` | a look and the end in one |

`%p` is a plain i32, in A32 code `r11 - gp_fill` (the runtime's cold parts turn a `gp` entry back): phis, registers and spills are the allocator's business.

```
b1: %10:i32 = gp_open
    br b2
b2: %11:i32 = phi [%10, %15]
    gblk vm=[r31:val:%5 gp:val:%11]
    %12:i32 = ld32 %30 vm=[gp:val:%11]
    gp_put32 %11, %12, #0
    cbr %c, b3, b4
b3: gp_put32 %11, %40, #4         ; both arms write the same count: the offset stays static
    br b5
b4: gp_put32 %11, %41, #4
    br b5
b5: %15:i32 = gp_chk %11, #8      ; one look an iteration
    cbr %d, b2, b6
b6: gp_done %15
```

At an event head with an offset pending the entry is `gp:add:%p,#o`. A resume block starts with `gp_open`: the position is never a slot's.

One iteration's ten writes: about 100 instructions today, 10 + 5 then.

### How it is made

- Only writes at an address proven to be the pipe (`gp_w*`). The region is grown over blocks from the writes: along edges, while nothing on the way needs the position in memory. Loops whole or not at all.
- Pending bytes are a static offset per point. At a merge of different offsets each edge gets a `gp_adv`. Before the total since the last look can pass 64, a `gp_chk`; in a loop one at the latch, more only when an iteration can write more than 64.
- The first write after `gp_open` needs no look: `gp_fill` < `gp_lim` holds whenever nothing is pending (every look leaves it so; to be asserted in `gp_arm`).

### What writes it back

| | |
|---|---|
| a call, interp, evcall of anything not pure | `gp_done` before, `gp_open` after. The callee may write the pipe, and any event under it settles. A call in the loop with no writes around it: the region ends there |
| an event head | the map's `gp` entry (`gp:val:%11`), stored in the cold part; the register is loaded again after C (stage 1's `s_time`). With `nopass alloc`: `gp_done` before the head, `gp_open` after it (3 instructions an iteration) |
| exits, ret, a call | with bytes pending since the last look: a `gp_chk` first, then `gp_done`. Else `gp_fill` is left at or past `gp_lim` and the next opener's first write isn't covered |
| a memory access that may be mmio | the map entry `gp:add:%p,#o` on the access, and the position as its row's last operand (as built: the register is **not** written back. The handler puts what C left aside and sets `gp_lim` to 0, the next look joins the bytes; so the region has to end with a look after an access) |
| an access proven to be RAM or the stack | nothing |

### Writes that turn out to go elsewhere

- Proven pipe addresses can't.
- A store by a pointer the analysis doesn't know (`gst*`, tested against 0xCC008000) stays with `a32_mem`: test, run, miss as today. When all writes of a loop are off one pointer that doesn't change in it, the test can move before the loop: `gp_is %ea` once, two copies of the loop (pipe, plain stores), only up to 64 guest instructions, only when measured to pay. Not in the first version; count how many weighed writes it would be.
- `pipe_words` (off) only changes what is proven.

### Neighbours together

Not made: `gp_fill` has any alignment, `stm`, `vstm` and `strd` fault on an address that isn't a multiple of 4, and `vst1` of values from core registers costs more than the `str`s. No affinity for `alloc` then.

### Tests

`aot_fuzz`: programs with loops of pipe writes, branches between with other counts, pointers to RAM and to mmio that reads the PI FIFO pointer in the middle, calls that write the pipe; the byte stream and the pointers against the interpreter, with the ring armed and with `gp_buf` (`gx_relaxed` on and off). ARM: the same through `aot_a32`, `gp_lim` set to a few bytes ahead so that looks go cold all the time. Broken on purpose: a `gp_chk` left out, a `gp` entry left out, an offset at a merge.

## Stage 5: shared values

Files: `aot_share.cpp`, `aot_hp.cpp`, `ops_share.def`, `ops_a32_share.def`.

### Level

M. Everything that is worth sharing can be said there: constants, conversions (`fcvt_*`), `fsbits` are M ops already. Host pointers become M ops:

| M | A32 | value in irint |
|---|---|---|
| `%h:ptr = hptr %ea` | `a32_hptr` | the address in the window (`ea & gmem mask`) |
| `%h:ptr = hpadd %g, %i` / `#k` | `sub` | sum, no wrap |
| `hld32 %h, #d` (8, 16, 16s, f32, pair, f64), `hst*` | `a32_hld*` / `a32_hst*` | the access at `h + d` |

On A32 a pointer is `r11 - window address`: it falls when the guest address grows. Only select knows. The rows select makes are today's (`a32_hld*`, pool aux), so emit, fault records and `a32_mem` don't change. New rows only where a scaled index helps (`ldr r, [h, -i, lsl #2]`): `a32_hldx`.

### Value numbering

Reverse post order over the dominator tree, a scoped hash of (op, ty, aux, operand numbers); commutative operands sorted.

- Pure ops (`OF_PURE`), `hptr`, `ld_slot` of the same slot value (promote does it anyway).
- **Loads**, by the memory class of the analysis: a load is shared over what can't write its class. `stack` (own, address not out): over everything but its own stores. `sda`, `global`: over no call that writes them (`mwr`), no store that may alias, **no loop back edge and no event head** (AOT.md: ordinary memory may change on every iteration). `ptr`, `unknown`: see below. mmio, pipe: never. `const` config words and `code_constant` tables are constants.
- **Loads by a pointer aren't shared at all today.** cse wants proof that the access was RAM (`GF_RAN`, the JIT's profile), and AOT never has it. In the hottest draw loops of the game measured the same index is loaded 4 times a vertex, with only pipe writes in between, each time with its `* 36 + base` and host pointer: 0.79 % of all guest instructions by weight, each 6-8 cycles with its chain (guess: 2-3 % of the CPU thread). So:
  - a proven pipe write changes no other class; a store changes its own class and what may alias it.
  - sharing goes by a dataflow over all paths (what is killed between), so that a diamond in between doesn't end it.
  - never over a `gblk`, a call, `interp`: other threads and devices write memory there.
  - that it was RAM and not a device needs a proof or a word of the owner: **`ramchk %p, #n`**, a row at a place where the state is exact (right behind a `gblk`, a block's head): `sub r12, r11, h ; cmp r12, #RAM ; bhs cold`, 3 instructions; cold leaves with a kind that makes the JIT or the interpreter run at least this block, else the resume entry leads right back. Or an assumption `ptr_ram`, off, the owner's to decide. The first version has the row, and reports the counts of both.
  - next step, `ramchk` out of loops (agreed with the owner): being in RAM is a property of the address, no store, call or event changes it, so a check holds wherever it dominates and the pointer is the same value. A pointer that doesn't change in the loop: one check before it. One that steps by at most 64 KB with an access at each step: one check of its start, since it can't get to a device without an access outside of RAM first, which faults and is done by the address (as for stepped host pointers below). The same for a base that stays and a counter that steps (`indexed`): their sum on the way in is made and checked in front. Any other index: only with a proven bound, else the check stays. When the check before the loop fails the whole loop is left to the JIT or the interpreter; a resume entry into the loop makes the check again, as such a run may come back there.
- **On some ways only** (partial redundancy): at a merge where the value is there on one or more ways and wanted on all ways after it, the missing ways compute it at their end, if the sum of their weights is less. One round, for `hptr`, loads as above and chains costing more than `RM_CHEAP`.

### Loops

- **Out before**: pure and with operands from outside, `aot_remake` > `RM_CHEAP` or the whole chain that ends in a value that is. Loads: `stack` and constants only. An op that may trap isn't pure and stays.
- **Out after**: a value only used behind the loop (a flag result, a conversion for a store to a slot) moves to the exits that use it. With value maps most of it needs nobody: an unused compare is an entry.
- **Induction**: `i = phi [i0, i + k]`. Then `a = i * m + b` in the loop is `phi [i0 * m + b, a + k * m]`. For addresses only when the steps cost less than they save (one `add` an iteration against the chain), and when the guest register isn't needed the counter itself stays for the branch.
- **Host pointers** step the same way: `h = phi [hptr(a0), hpadd(h, k)]`. The guest register the pointer comes from is then only wanted in maps: `r4:hptr:%h,#8`, no instruction.

```
b2: %4:i32 = phi [%1, %9]            b1: %20:ptr = hptr %1
    gblk vm=[r4:val:%4]                  br b2
    %5:i32 = ld32 (add %4 #4)        b2: %21:ptr = phi [%20, %22]
    ..                                   gblk vm=[r4:hptr:%21,#8]
    %9:i32 = add %4, #32                 %5:i32 = hld32 %21, #4
    cbr %c, b2, b3                       %22:ptr = hpadd %21, #32
                                         cbr %c, b2, b3
```

### Asked for early (`aot_ahead.cpp`)

The A9 has no prefetcher that helps here, and a miss holds up everything behind it. Two rows, made behind the host pointers, in loops that don't say themselves that they are short (fewer than 8 times around):

- `ahead p, base`: a list's pointer steps, the number there is made into an address, `base + number * size + c`, and that is loaded from each time. Size 32 to 4095, both ends of what is read get a `pld`, and one each 32 bytes between. The number is the one 3 steps on, 2 where a time around is longer than a miss (a call in the loop, 160 rows).
- `pld p, d`: a pointer that steps by 32 bytes or more with a load each time, 4 steps on. Not for stores alone. One `pld` a line: what the next step asks for anyway is left out, so a walk over all of memory by 32 bytes has one a step. Not where a loop around it walks the same lines again (`again()`): it begins less than 32 bytes further on each time (a matrix by its columns, 7 of 8 columns are in the lines of the one before), unless the walk says itself that it is longer than 512 steps, half the L1; or it begins at the same place and says that it is shorter than that.

`pld` never faults, the load of the number can: 2 or 3 further on may be past the end of RAM. A test or a clamp would cost each time around, so it is a fault record of its own (`AFL_AHEAD`, AOT-FILE.md 4): 0 then. That is right because nobody can read the value: it is made and used up in one row, in ip, which the checker knows to hold nothing behind the row. The checker has a place for what was asked for (`XL_PLD`), so a wrong address or a missing `pld` is refused like a wrong store.

What is always in the L1 loses by it, 2 to 7 cycles a time around; nbench's assignment (101 by 101 words, by rows and by columns) took 9.2 s and not 8.9 with a `pld` in its column walks. Nobody can know that from the code: only the loop's own count, the element's size and, for steps, the loop around it are looked at. `nopass ahead strides` shows what it does to a program.

`cmpk` goes with it: `lfs`, `fcmpu` with a number that isn't 0 or a NaN, `beq` or `bne` only, no other use of the single: its word is compared in the core. Only where the element was asked for: a core load that misses holds up the core, a VFP load only its queue.

### Vertices by their numbers (`aot_note.cpp`)

A game's own copy loop loads a vertex's number from a list, makes base + number * size and copies the bytes there into the gather pipe. The GX thread then looks for equal vertices by comparing those bytes. The loop had the numbers in a register, so it stores them beside the FIFO, 2 bytes a pass (`gx_note.h` has the format, the order in memory and who ends one). Nothing in the FIFO changes, and without a note the GX thread searches.

`P_note` runs behind `unswitch`, so each copy of a loop with a test that doesn't change is a loop of its own here. It takes an inner loop that

- has one way in, one way around and one way out, no call, no store but to the pipe, and the pipe's position in a value over its head;
- is counted by 1 up or down against a value from outside (`!=`, `<`, `>`, signed or not; `<=` and `>=` signed, against a number), so the passes are known in front. Too many would be a wrong picture, so a count it can't work out exactly is no note;
- writes the same number of bytes on every way around, a multiple of 4, 128 at most, all in front of the test;
- loads a number of 8 or 16 bits by which 8 bytes or more come.

Each value in the loop has a class: made of the number, read from memory at an address made of the number, or of something else that changes. A 4 byte word of the vertex is covered if all of it was read at such an address or stays the same over the loop. All else is the note's `rest`, which the GX thread compares: a second pointer that steps along, the number itself, a word that a changing test picks.

| Row | Where | What |
|---|---|---|
| `nt_open pos, passes, rest` (aux: bytes of a pass) | the block in front of the loop | calls `an_note`, that opens a note or puts 0 in the context's word `NT_CTX` |
| `nt_put n` | behind the number's load | `ldr ip`, `cmp`, `strhne`, `strne`: 4 instructions, 5 cycles of the cost model |
| `nt_end` | the block behind the loop | `NT_CTX` = 0 |

`NT_CTX` says where the next number goes; 0 is nowhere. That makes each other way out and in safe without a row there. An event, a slow access or an exit gets to `gx_note_end` (`gp_settle`, `gp_hold_in`, `unwind`), which cuts the note to the passes that are whole and clears the word. A way in from the dispatcher into the middle of the loop finds 0 and stores nothing until the next start. The end of a slice that the stub books itself (`ANT_TIME`) lets nobody else run, so the note goes on.

There is no barrier: the numbers are in the ring before the look that publishes the pass's bytes, and that has one. A full ring (16 KB, a note is 16 bytes and 2 a pass) costs the call in front of the loop, then 4 instructions a pass that store nothing.

A note costs the call in front of the loop and 4 instructions a pass. It pays where the vertices repeat and the GX thread has to search for them; a loop that only draws strips gains nothing. The code doesn't show which it is, so the config says it: `fn ADDR nonote` [owner: a line, no rule that guesses]. The pass still looks at that function's loops, in all its variants, and counts those that would take notes, but changes nothing: the code is the one of `nopass note`. The log and the .sum have the count; a line for a function without such a loop is said to do nothing and doesn't stop the build. Unlike the other `fn` lines it makes no function of an address inside one (a loop's, from a profile): that stops the build, and the message says whose address it is.

The validator (`nv_step`, beside the pipe's, on M and H) follows each way from `nt_open` to `nt_end`: one number a pass, in front of any look at the pipe that could show the pass's last byte, as many bytes as were said, no call, no way out of the function. The checker has rules for the three rows like for any other.

Test `aot_note`: loops of all these shapes and random ones, as IR and as A32 code, left at each look at the time and entered again there, with other bytes in the table behind it. Each note is asked of the FIFO's bytes: two passes with one number have the same bytes but for the rest. `gx_note` runs such loops against the GX thread, `aot_fuzz` has them in its random programs.

### When is a stepped pointer right

`hptr(a) + k` is `hptr(a + k)` as long as the sum doesn't leave the window's mirror. The memory below r11: a 64 KB guard, the window, RAM's end, then the context above r11. A pointer that runs **up** in guest addresses by steps of at most 64 KB hits the guard: it faults, the handler goes by the address in the record, exact. A pointer that runs **down** past guest address 0 of the segment, or an index added in one go, could reach the context: silent damage. So:

- exact, always on: steps up of at most 64 KB with an access (or the end of the loop) at each step; offsets within an access group as `a32_mem` has them today.
- with a proof: the base is a known object (stack, a global with a known array) or the index has a bound from a mask or a compare.
- otherwise an **assumption of its own, `ptr_segment`: "an address made of a pointer and an offset, index or step stays in the pointer's segment"**. A new name, a row in AOT.md's table, listed where used. It is the owner's to switch on; until then off, and the counts with it on and off are reported. Later the narrow half of it, `ptr_down`, became one of its own, on by default: down, by at most 64 KB, with an access every time around ([AOT.md](AOT.md), "Default assumptions").

The segment (the high 4 bits for maps) must be known to rebuild the guest address: r1, r2 / r13 and constants are; a loaded pointer isn't. Then the guest value stays in the map as `add` of the original, or the guest register keeps its own value: the pass counts that register in its choice.

### How it shares the decision with the allocator

`share` makes values; `alloc` may undo each of them. The line between them:

- What `aot_remake` says is at most `RM_CHEAP` (2) instructions, `share` never moves or keeps for its own sake: `alloc` makes it again if there is no register. It does replace a copy in a dominated block (that costs nothing: at worst it's made again).
- Dearer: `share` counts the values alive over each loop (per bank, over calls apart) and takes candidates by *gain x weight / 1 register* until 12 (6 over calls; 24 doubles, 8) minus 2 are in use. The 2 are for the loop's own temporaries.
- If `alloc` still has to spill one, its reload costs a load, never more than what `share` removed (it doesn't take chains of less than 2 loads' cost).
- The rule of stage 1 holds: what `share` keeps over a resume point is pure in slots and constants, or it writes an `rmk` there. A shared *load* over a call goes only if the class says so, and the resume block loads it again.

### Tests

`aot_fuzz` with programs made for it: nested loops with `i * k + b`, pointers up and down (down: only shared with a proof), loads with stores between, calls that write a class, partial paths; irint against the interpreter with each piece off in turn (`share`, `hptrs`). The segment: with `ptr_segment` and `ptr_down` off a program that walks a pointer from 0x80000010 down past 0 gives the interpreter's result. Broken on purpose: a load over a store of its class, over a back edge, an induction step of the wrong sign, a hoisted division by zero op.

## Stage 6: functions we do ourselves

Files: `aot_hle.cpp`, `aot_hle.h`, `ops_hle.def`, `ops_a32_hle.def`; `lift.h` / `lift_brls.cpp` (one hook), `aot_cfg.cpp` (one line kind), `aot_sum.cpp` (the record).

- **Config**: `fn 80012340 hle sqrt [cycles=N] [crc=XXXXXXXX len=N]`. An unknown name is an error; a crc that doesn't match is said and the line doesn't count. Assumption: `config`.
- **Table**, one entry each:

```
struct aot_hle { const char* name; sset in, out, def; u8 mrd, mwr; u16 cycles; opnd (*lift)(lctx& L); };
{ "sqrt" , in f1.0 , out f1.0 , def f1.0 , none , none , cycles , hle_sqrt }
```

- `out` is what the call may leave changed in the caller's eyes. The real routine also changes f0, cr0, r0 and others; a caller that reads those after the call would see the difference. They are listed in `clob` of the entry and the analysis treats them as written with an unknown value; `live_out` shows whether a caller reads one: then the line is refused for that caller (the real call is made).
- **Effect record**: `aot_sums` takes the table's sets in place of what the code does. So callers' summaries, `live_out`, saves are right before any lifting.
- **Lowering**: in the lifter. `bl` to a listed function asks `lift_env.hle(u, L, target)`: it emits the op with `l_rd` / `l_wr`, sets lr as the `bl` does, and charges the cycles; no call, no sync, the block goes on. In the lifter and not in a pass after it: the SSA module then never flushes the context there.

```
%7:f64 = ld_slot f1.0
%8:f64 = fsqrt %7                     ; vsqrt.f64
st_slot f1.0, %8
%9 = gcyc #N                          ; the routine's guest cycles
```

- **Clock**: `gcyc #n` (`sub r10, r10, #n`; joins the block's charge in `charge`). `cycles` is a fixed number, the real routine's varies with its input for some: the table says the common way, a deviation from "exact as it is now" that has to be named where the line is used. For `sqrt` the bit loop is constant but for zero, negative, inf and nan.
- Special inputs: the entry says what the routine does with them; `sqrt` of a negative number is a nan and may set `errno` in the C library: an entry with memory writes. If the image's routine does, the negative case is a cold call of the real one: `fsqrt` ; `vcmp` ; `bvs cold`.
- **Unknown callers** get the function's own code: it is still compiled. No wrapper needed.
- `vsqrt.f64` takes 32 cycles on the A9 and blocks the VFP pipe: the bit loop is about 60 iterations of 8 or more.

Tests: `fsqrt` against the C library over random and special doubles (qemu's result is the ARM's); a program with a bit by bit routine written for the test, called hot, with and without the line; a caller that reads a clobbered register; crc right and wrong; the clock.

## Stage 4: the calling convention

After 1, 2, 3, 5, 6 are merged. File: `aot_conv.cpp`.

`aot_conv` (there from the start): for each guest slot a place at the body's entry and at its return.

| place | in | out |
|---|---|---|
| `ctx` | the context has it | stored by the body |
| `reg` | in `hr`, in `form` | the same |
| `known` | the callee knows it: a constant, or lr (it's the address after the call: the site's record has it) | |
| `extra` | | in `hr`; the context's word is stale, only a caller that wants it stores it (stage 8) |

Forms are the value map kinds `val word f32 hptr`, so a place turns into a map entry and back without a table. Text: `conv in: r3=r0 r1=r9:hptr f1.0=s0:f32 lr=known  out: r3=r0  saves: r4 r5  clob: r0-r3 d0`.

- **Made from the summaries before any code is**, for all functions, so callers and callees agree in any order and in recursion. In: the slots of `in`, by weight (the callee's reads by block weight plus the callers' defs): general r0-r3, r12 stays free for the call itself; floats s0 / d0 up. Out: slots of `out` that `live_out` has: r3 in r0, f1 in d0 or s0, cr0's word in r1. Past 4 general and 8 float places: the context.
- **Form**: f32 when every caller's value and the callee's use are single (a summary fact, up and down until nothing changes); f64 else; hptr when the callee only uses the argument as an address.
- **`clob`**: bottom up, the callee's real one. In a recursive group and for unknown callees all caller saved ones. A caller can then keep values in caller saved registers over a small leaf: `alloc`'s K at a call is `~clob`. Where both sides want the same register the cheaper one saves: `alloc` gets the callers' weight (calls x block weight) as the price of a register outside of the ones the callers have to take as changed, against its own spill. ARM's split holds only at standard entries and calls of C, whose stub saves what the body changes past it; a leaf may use all of s0-s31 and of r0-r9 and r12 (r9 unless it is r1's; lr too when it saves the return address), without a save of its own. So `alloc` reads the callee saved set from the convention from the start (stage 2: always ARM's), never from `kA32`.
- **r1**: a host pointer in one callee saved register for the whole program (`r9`, candidate): in = out = the same place, no function saves it. Measured against giving r9 to `alloc`.
- **Unknown callers**: standard entry loads the places from the context, `bl body`, stores the results. Taken by the dispatcher, call_ind, the return of a resume. **Unknown callees** and whole context functions: the standard convention, arguments to the context.
- **Forced exit**: an argument in a register is the callee's from the `bl` on: its map lists the slot while it is dirty. The caller's map lists it as well only if the caller wants it afterwards and it isn't in `chg`: then both have the same value. The validator's rule "not in `in`" gets this one exception, by the call's `in=` list. r1 in its register is listed by the innermost frame only. lr `known` is `ret` in the callee's maps.
- **Resume in a function with places**: the resume block loads from the context, as any.
- **Tail call**: a jump if `aot_conv_same_out`, else a call and a return. The target's `chg`, `in`, `out` are in the function's own record.
- **Variants** have their own convention; the generic one's is separate (a call names its variant).

In the IR: places are fixed registers on the call and ret, `cv=` lists on the node like `vm=`: `a32_call <eff> aux=pc in=[r0:%3 s0:%7] out=[r0:%9]`. Results are values defined by `h_res #k` rows right after the call (a node has two results at most). `alloc` sees fixed uses and defs, nothing new.

Tests: random programs with random conventions (a test hook gives places at random per function, all legal ones), so that the machinery is tested apart from the choice.

**As it is done** (what is different; the rest is in AOT.md):

- `aot_conv` is `nir_conv` in nir.h: two short lists of (slot, register, flags), so a node's `aux` is one entry and no list of places is on calls. Results are `cv_get` rows, not `h_res`.
- One form: the slot's own (word, f64). `val` in a map says the same.
- An argument is stored at the callee's entry in the IR (`st_slot`), as if it came by the context; `promote` leaves the store out where nobody reads it. So exits, maps and the old way need no case of their own. The validators' exception for `in` is by the puts in front of the call.
- Tail calls are always jumps: classes of functions (union over the tail calls) share their `out`.
- The standard entry is made by the linker and only where the convention isn't standard. It is the general case, any convention to any other, so a call and its function can't disagree.
- `clob`, r1 in a register for the program: not done.
- Host pointers as a form, r1 as one: measured, not built (AOT.md, "Pointers as arguments").

## Stage 7: guest saves become host saves

File: `aot_hsave.cpp` (M, before `promote`).

A proven save and restore (`aot_save` with `ASV_PURE`) is a guest register's entry value put into the frame and taken back. In SSA the restore *is* the entry value: replace the restoring load with it, delete the store. The entry value then lives through the function: `alloc` keeps it in its callee saved register if nobody needs that, else spills it once at the top, to the host frame, in the caller's form. Most of the time it isn't in a register of ours at all: a slot kept by the caller over the call (`preserved`) needs neither.

Until the function *changes* the slot its context word still has the entry value: no save is needed for the sites up to there, the entry is `m0:ctx:r31`. If it changes the slot in a register only, the word stays right all through, and the save is gone with nothing in its place. If it has to store the slot (a call with it in `chg` or `in` while it is changed), the entry value needs a place first: a callee saved register or the host frame. At the ret the word is the entry value again.

The one duty: at a forced exit the guest's stack must have the word, since the restore after a resume loads it from there. Map entries for memory: slot numbers `m0`.. (`S_MEM0` = 128 up to 255, in maps only, as `gp`), each standing for a word of the function's frame at a fixed distance from r1 at entry, by `aot_prog.sv`. `m2:val:%1` at every site between the save and the restore. The unwinder writes them as it writes slots, but through the window; it needs the r1 of that frame (stage 1, "Forced exits").

lr is one of them: its save becomes `m0:ret:0`, the address in the caller's record, and no guest lr is made at all: `in: lr=known`. What reads the lr really (`other_lr`, a printed return address) has it in `in` and gets it.

`address_out` functions without `local_bounds` have no pure saves and keep theirs.

**As it is done** (what is different; the rest is in AOT.md):

- It happens in the lifter, not before `promote`: `lift_env.save` asks about each load and store of the frame, so the load and store are never there. The restored value is `ld_ent slot`, a row in `ops_hsave.def` that `P_hsave` takes out again.
- A map's memory slot is `S_MEM` (128) + the guest slot, not a number in a list: `m.r31`. The distance is in the function's line.
- `chg` and the maps have a rule the text above lacks: a callee may be entered with the slot dirty in a caller's register. So "the context's word is the entry value" isn't known to the function, only that it is what it must leave there.
- A frame may not know the word it owes the guest's stack. It says so (a hole), an outer frame fills it.
- r1 has to be known at every insn of the function, or a frame that was left can't be written: such functions (`AFN_HSP`) keep their saves and can't be called with a caller's dirty slots.
- lr is `told` by the convention of stage 4 and not a place of its own; without `lr_paired` it stays in the guest's stack.
- A function the allocator or the encoder can't do this way is made with its saves in the guest's stack.
- cr: not done.

## Stage 8: floats over calls, results only some want

- Form f32 for f14-f31 kept over calls (they are saved with `stfd` + `psq_st`: after stage 7 no memory form forces f64), and in arguments and results as in stage 4.
- **Extras**: a slot in `out` that some caller's `live_out` has and others don't: place `extra`. The body leaves it in the register it is in at the return (the convention fixes which: the one `alloc` preferred in a first run, so this is made after the callee's allocation; bottom up; in a recursive group: the context). The caller that wants it takes it as a result; one that doesn't ignores it, and lists nothing: that slot isn't in its own `live_out`, so by the summaries nobody above reads it (a function with unknown callers has every slot of `out` there).
- What doesn't fit in registers: a second epilogue that stores the rest, picked by the call site (`bl body_all` is another entry that sets nothing up but the return: `push` of a stub's address). The standard entry always takes the full one.

No assumption about unknown code: it always finds everything in the context.

**As it is done** (the rest is in AOT.md, "Floats over functions"):

- Measured first: singles as `f32` in arguments and results are worth little (0.6 of about 227 cycles per 100 guest instructions in all, `cvget` and `ld_slot` that are narrowed again). What costs is widening for the context, 5.8 cycles and the stores of it 3.5. So the slot has two forms, said by a mark, in place of a form in the convention. f0-f13 only: f14 up are stored and loaded by saves (stage 7).
- **Extras are not built.** Their limit was measured with `unknown_abi` (nobody reads what the abi doesn't pass): 0.16 % of the CPU thread's time. That is before what the stubs and the second epilogue would cost.
- `bits` is an addition.

## Files: who edits what

Stages 1, 2, 3, 5, 6 at the same time, each in a worktree of its own from the commit that has both stage 0 and this design.

| stage | owns (edits freely) | adds lines to |
|---|---|---|
| 1 | `aot_frame.cpp`, `aot_charge.cpp` (new), `ops_a32_frame.def`, `rt.h`, `rt_a32.cpp`, `a32_emit.cpp` | |
| 2 | `aot_promote.cpp`, `aot_alloc.cpp`, `aot_alloc_valid.cpp`, `aot_alloc.h` (new), `aot_a32.cpp`, `a32_sel.cpp`, `hreg.*`, `ops_h.def`, `aot_conv.*` | |
| 3 | `aot_pipe.cpp`, `ops_pipe.def`, `ops_a32_pipe.def`, `gpipe.h`, `mem.cpp` | `rt_fault.cpp` (the `gp` entry) |
| 5 | `aot_share.cpp`, `aot_hp.cpp` (new), `ops_share.def`, `ops_a32_share.def` | |
| 6 | `aot_hle.cpp`, `aot_hle.h` (new), `ops_hle.def`, `ops_a32_hle.def`, `lift.h`, `lift_brls.cpp` | `aot_cfg.cpp`, `aot_sum.cpp`, `aot.h` (`aot_cfn`) |
| 4, 7, 8 | later: `aot_conv.cpp`, `aot_hsave.*`, `ops_hsave.def` | |

Everybody:

- `nir.h`, `nir_*.cpp`, `irint.cpp`, `aot_opt.*`: shared, done. Each stage has its own `a32_emit_*` and `a32_emit_*_tail` (cold parts, 16 kinds a stage) in its own file. A change there is small, a commit of its own, and named in the report.
- One line each: the row `{ "name", ANP_BIT }` in `aot_cfg.cpp`'s `kPass` (the bits are in `aot.h`, given out; `aot_pass_all` and `nopass` follow from the table), the name in `PASSES` of `tests/aot_run.py`, one in AOT.md's list, one in `tests/CMakeLists.txt`. `aot_nopass` has what can't be done without what: no `alloc`, no `frame`; no `frame`, no `conv` and `hsaves`; no `conv`, no `fconv`.
- `aot_ir` calls `aot_opt_m(f, err, errcap)` after the M profile, not for `before`. Nobody of the five edits `aot_ir.cpp`. What is left out and what was assumed is in `aot_cur`.
- Row costs: stage 0's table (`aot_cost.cpp`) gets the new rows of each stage, at its end.
- Tests: a file each: `tests/aot_frame_test.cpp`, `aot_alloc_test.cpp`, `aot_pipe_test.cpp`, `aot_share_test.cpp`, `aot_hle_test.cpp` (globbed). The program generator (`aot_fuzz.cpp`) takes one new kind per stage, in a function of its own.
- AOT.md: each stage a section "The n-th, as it is done", at the end of the passes.

Merged in the order 6, 3, 5, 2, 1. 6 is small; 3 and 5 only meet in `aot_opt_m`'s table; 2 then sees both; 1 is last since the maps it reads come from 2. Each merge runs all tests with everything on, everything off, and 20 random sets of `nopass`.

Until 2 is there, 3 closes the pipe at event heads and 5 keeps to values that `ossa` can name (any value; they get names in the frame, and pins). 1 is built and tested on `sm=` maps of today's pins, and on hand written ones with the new kinds.

## What every stage brings

1. Its passes with a `nopass` name, off = the code before the stage, byte for byte.
2. Text form, parse, print, for each row; validator rules for each new rule; a test that breaks each important one.
3. `aot_fuzz` / `aot_a32` programs that need it: at least 1,000 with the thing in question in them (counted), final code under qemu-arm against the interpreter, the large run on the Pi.
4. `jit_hash` with `NGC_AOT` off as before.
5. The game's numbers in stage 0's three forms, all on, and with this one left out; compile time of the whole and of the largest function; the other images go through.

## Decided by the owner

- `hle_abi` (stage 6) goes with the config's line, for that function only: `fn 80012340 hle sqrt` says that what the real routine leaves in the registers a call may change is read by nobody. Listed as assumed where a call was done by it. No global switch needed; a word in the line turns it off (`hle sqrt strict`), then calls are refused as without the assumption. Done.
- `ramchk` moves out of loops (stage 5, above). Done, but for the resume entries: a loop with its test in front has none.
- `ptr_segment` (stage 5): an assumption of its own, off by default; the counts with it on and off are reported.
- `sqrt`'s cycles (stage 6): one fixed number for every input.
- r9 for the guest stack pointer all through the program (stage 4): the measurements decide.

## Left for later

Seen in the hot loops, in no stage: three tests of cr fields that don't change in the loop, each vertex (two or three copies of the loop would do); the VFP and NEON pipe of the A9 is in order, the integer one isn't, so a list scheduler for float code alone; the pairs as NEON.
