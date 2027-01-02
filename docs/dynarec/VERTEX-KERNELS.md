# Vertex kernels

The GX thread's vertex work on the A9 (read, transform, light, texgen, pack) by one NEON kernel for each type of vertex, made when the
type is first drawn: one pass over 4 vertices, from the stream right to their final place in the arena. Until a type's kernel is
there, today's kernels (`xc_*.h`) draw it. The output is the same bits either way.

    GX state -> key -> [who waits: generator -> nir -> back end -> code] -> table -> the draw

| step | file | function |
| --- | --- | --- |
| key, constants, kernel's convention | `gx/xf/xk_gen.h` | |
| a key's text | `gx/xf/xk_name.cpp` | `xk_name`, `xk_read`, `xk_bad`, `xk_pos_key` |
| generator | `gx/xf/xk_gen.cpp` | `xk_cant`, `xk_consts`, `xk_gen` |
| nir's evaluator, for the check | `gx/xf/xk_eval.cpp` | `xk_eval` |
| rows, their notation and check | `jit/ops_a32_vec.def`, `jit/nir_vec.h`, `.cpp` | `xv_begin`, `xv_valid` |
| encoder | `jit/a32_vec.h`, `.cpp` | `xv_emit` |
| back end | `gx/xf/xk.h`, `xk_back.cpp`, `xk_sched.*` | `xk_back` |
| key to code, for everybody | `gx/xf/xk_make.cpp` | `xk_make_as`, `xk_par_run`, `xk_par_file` |
| kernels in a `.ngcaot` ([AOT-FILE.md](AOT-FILE.md) 1.5) | `gx/xf/xk_file.cpp` | `xk_file_make` `xk_file_check` `xk_file_use` |
| table, maker, code memory | `gx/xf/xk.h`, `xk_run.cpp` | `xk_init` `xk_get` `xk_ready` `xk_log` `xk_term` |
| the maker in idle time | `gx/xf/xk_poll.h`, `xk_run.cpp` | `xk_idle` `xk_field` `xk_poll` `xk_yield` |
| the draw's side | `gx/xf/xc_one.h`, `xc_sel.h` | `x1_key`, `x1_fill`, `x1_run` |

## 1. nir

The same `nfn`, nodes, lists, printer and parser. What is new:

- **Types**: `v4f32 v4i32 v8i16 v16i8` (a q) and `d2f32 d2i32 d4i16 d8i8` (any d). `v2f32` stays the jit's pair of d0-d15.
- **Rows**: `ops_a32_vec.def`, level H, behind all the others: no other row's number changes. The node's type picks the insn's
  element. Each row has a shape (sizes of its operands, for the check) and the scheduler's class and issue cycles.
- **Halves and lanes** in a value operand's free bits: `%5.lo`, `%5.hi`, `%5[1]`.
- **Ties**: `=0`, and `=0 =1` for vtrn, vzip, vuzp, vswp, whose two results are in their two operands' registers. If the operand is used
  again later in the list, the back end copies it first.
- **Lists**, `[%3, %4]`: 1 to 4 neighbouring registers, for `vstl` (vst1 - vst4 of a lane). A value is in one list; the same list can be
  stored from many times (its 2 or 4 lanes). A value wanted in two lists is copied (`vmov`) by the generator.
- **Loads of many**: a `vldc` (constants) or `xld` (core registers) for each value, one behind the other and with the same number in aux: one
  vldm / ldm.
- **Memory operands**: a pointer value and an offset in aux. A32's NEON loads have no offset, so the back end moves the pointer
  between them once it knows the order.
- A region has `P_HIR | P_VEC` and **one block, one round of the loop**, no terminator. `nir_validate` sends it to `xv_valid`. The loop, frame,
  arguments' steps and saves are the back end's.

What the guest's code is made of doesn't change. All of it counts for the aot's version, the kernels are in its files too.

## 2. Key

`xk_key`, 164 bytes, compared as bytes; what nothing reads is 0. In it: whatever changes the insns. Per attribute the mode, format,
count, fraction bits and place in the vertex; per channel lit, sources, the lights in order with what they are on for, all grey or
not, diffuse and attenuation of color and alpha; per texgen kind, source row, input form, q row, identity, q is 1, post matrix; ortho;
matrix index per vertex; the packed vertex' size.

- The lights' **numbers** aren't in it, only their count and what each is on for: light 3 alone and light 5 alone are one type. The order
  is kept, the sums are clamped after each.
- An array's **stride is not in it** but in the constants (negated, for one mla). It costs what a fixed one would (an A9 has no better way
  for most strides) and an array with another stride needs no new kernel.
- **Fraction bits are**: vcvt takes them as an immediate, a scale would be a multiply for each vector.

### 2.1 Its text

One word that has every bit of a key, for the log and for a game's `aotconfig` (`vertex NAME`, [AOT.md](AOT.md)). `xk_read` takes it only as
`xk_name` writes it, so a type has one name; `xk_bad` says what no key is.

    vb24,nt1,nc1/1,p:1.4.3.0+0,n:1.4.3.0+12,c0:1.5.1.0+24,L0.m3.on3.a0.d22.at33.l3,g0:2.5.0.p0.id.q1
    pos,ortho,p:1.4.3.0+0

| part | is |
| --- | --- |
| `vb nt nc`, `q ortho pm` | bytes of a packed vertex, texcoords, its colors / the xf's channels; `qo`, `ortho`, `pm` |
| `p n c0 c1 t0`-`t7` | an attribute: mode . format . components . fraction bits + offset |
| `U0.m` / `L0.m .on .a .grey .d .at .l` | a channel, unlit or lit: material's source, what is lit, ambient's source, one color, `df`, `at` of color and alpha, the lights |
| `g0:` | a texgen: kind . row . input . `p` post, `r3 id q1`, `m` the matrix index's place |
| `pos` | a position kernel (9) |

## 3. Constants

What changes from draw to draw without a new kernel. `xk_consts` says which pieces (`XKC_*`) are where; `x1_fill` copies them from the
state when it changed. A piece has one layout everywhere, its order in the block is the generator's: what is used together, a vldm.

## 4. The kernel

`xk_fn(s, n, k, o)`, in `xk_gen.h`. It leaves the packed vertices, and for the triangle tests x | y << 16, the clip coordinates and a mask a
vertex. Inside means code 0; the codes of the few others are made by the caller (`xc_code4`), so a kernel has none of that work.

The draw's side (`x1_win` for a window of a draw or of strips in a row, `xc_list_win` for lists after their search for equal vertices)
takes strips, fans, triangles and quads, with any size of packed vertex. A window's vertices go first, then its prims, or for a core
that takes them records of 8 triangles (`xc_rec.h`, docs/fpga/COMMANDS.md 5.4.2: one tile box for 4 or 8 of them).

**The triangles of records**: one loop right behind the kernel (`x1_tb`, `xc_rec.h`) tests 8 places at a time (view, facing, size, scissor) and makes the tile boxes of their
groups while it has them; `x1_refs` writes the references. Strips and strips in a row are read where the kernel left `xy`, the next vertices by unaligned loads; lists and quads are put in
three rows by their indices first (`x1_gather`). It looks at codes only when a vertex of the window has one (`x1_out`). A triangle for the clipper is only noticed: then `xc_test` does the
window again, as `x1_rest` wants it. Fans, a scissor that can drop triangles (`xg.lim`), prims and all that has no kernel go through `xc_test` as before, `x1_boxes` makes the boxes from its results.
Why it isn't in the kernels: 8.3.

**Kept vertices without a place** (the window before drew nothing, went today's way, or the segment has ended since): the kernel does them again, 4 more
vertices in front of the new ones.

**A window with a triangle for the clipper**: it isn't done again. Its vertices are put alone (`x1_rest`), `xw.at[]` is set to the places and
today's `xc_emit` makes the prims and runs the clipper in the draw's order. The clipper's own new vertices are today's (`xl_full`). So are
windows with more tile references than the lists have left.

**Mostly rejected windows**: when the last window drew less than half of its triangles (`x1.few`) the next one's positions go through a position kernel
(9), then the tests and today's `xc_emit`, and the full kernel makes the vertices that got a place. One pass would light vertices nobody sees and leave holes in the arena.

**Today's steps** (`xl_draw`, the list of kernels for the attributes) are built when a draw wants them, not at each state change (`xc_dsteps`). From a draw's first window by a kernel on
(`x1_whole`) all of its attributes are the kernel's, also those of windows too small for it: nobody reads or writes the first words of a vertex twice, and none of today's
attribute kernels is in the L1I for that draw. They stay for types without a kernel, draws of few vertices, lines and points, and the clipper.

**Few vertices**: a key and its constants cost about 1400 insns, more than a kernel saves on a small draw. Today's kernels draw the first ones
after a state change: less than 24 vertices when a kernel is chosen again (`X1_NEW`; 48 before today's steps were built on demand), less than 8 when only constants were written (`X1_OLD`).
They also have windows of less than 8 vertices (`X1_MIN`): gl2gears draws nothing else, and there the code of both ways in the L1I made every
other function slower (5 % in all). Not in the tests' `sync`.

**Triangles and quads by windows** (vertices without a position, `xo.find` 0): the kept vertices are always done again, their prims count on one row.

## 5. Making one

A type has the first of these that is there: from the game's `.ngcaot` (in the table before the first draw), made at run time, today's assembled kernels.

The state is looked at in the first window that could use a kernel, not when it is written: `xf_changed` and `xc_state` only set bits
(`x1.cd`: which constants' sources were written, `x1.kd`: something a kernel is chosen by was). `x1_look` makes the key and asks the table;
`x1_run` fills the pieces whose bit is set. A type that waits costs one acquire load a draw, a known one nothing.

`xk_get` puts a new key in the table (hashed, 512 places for 256 types), without a lock, and counts it in `xk_todo`. The one with the most vertices drawn without it is
made next (at most 256 entries are looked at; the count is another thread's, a hint). All memory is taken in `xk_init`, and touched: the
entries, a nir arena, the scheduler's, the maker's stack, the code region (1 MB, rwx like the JIT's). Without it the start stops and says so. `gc_reset` leaves the table
alone, nothing in a kernel is of the state; `xk_term` drops the kernel that is being made and the rest. A kernel is written, the icache is cleaned, then `fn` is stored with release. Code
is never freed or moved. A full table or code region is counted and named in the log.

The back end (`xk_back`), one call from nir to bytes, the same bytes on every host:

1. **tie**: a `vmov` where a tied result would take a register somebody still reads, or a value would be in two lists.
2. **core**: r0-r12, lr by the order the rows came in, the one free for longest first (the scheduler keeps the order of what shares a
   register, so the generator should finish one pointer's work before the next; an indexed attribute reads the 4 stream pointers again, they
   don't fit beside its own, a base and a stride). The round count goes to the stack when they don't suffice.
3. **fill, `qs_run`**: values tied to each other are one, a store's list has fixed registers from d31 down (none of a list that is there at the same time),
   a vldm's are anywhere side by side. The last orders tried are close to the one the rows came in.
   When no order fits: values that aren't touched for long leave the registers (a `vimm`, `vldc` or `vfil` is done again, others go to one of the 24
   slots), until 2 d registers less are needed at once than before, and again, 12 times at most.
4. **plan**: a pointer moves by the access before (`!`, or a step register if one is left and the distance comes twice), else by an add.
   Constants are `[k, #]` alone, a vldm in a group.
5. **replay**: the finished list on registers that know which value (and half) they have, against a copy of the nir as it came in: each row
   once, each operand the value it was, each address, accesses that may be the same bytes in order, the next round's pointers.

Not needed by it: spills for the 7 kernels of the trial but one (3 lights, 4 at a time); 8 lights 4 at a time need them, 2 at a time don't.

### 5.1 In idle time

No thread of its own. Who waits runs a piece of the making.

- **The maker** is a stack of its own (`XK_STACK`, 256 KB) and the saved registers of where it stopped. `xk_idle(w, p)` takes it (one word, exchange with acquire; it
  is taken: false, the caller waits as ever), goes over to its stack, and comes back when `w(p)` is false or nothing is left; then the word is given back with
  release. So the other thread may go on with it at the next wait, on the other core. The switch (`xk_ctx_go`) keeps r4-r11, d8-d15 and the fpscr of both sides; on a PC it's
  `swapcontext`, for the tests.
- **Where it stops**: at every `xk_poll()`, which asks `w(p)`: in the loops of the generator, `xv_valid`, the scheduler, the back end, `nb_end`, the encoder of a kernel. Nothing is held there and
  nothing of a thread is in use (no `__thread`, no lock, no printf). Without a maker (builder, `sync`) it is a load and a branch, on another stack than the maker's a call for
  nothing. A stop changes no byte of a kernel. **New code that loops needs them too**: `memcpy` and `memset` of more than 1 KB are `xk_copy`, `xk_fill`.
- **How far apart**: counted on a PC, insns between two looks at the waiter: 550 in the middle, 1300 for 99 of 100, 2770 at most (173 random types, spills too); bytes cleared or moved by `memset` and `memcpy` in one: 1.9 KB at most. From "the wait is
  over" on the other core to being back, on the same PC: 0.8 us in the middle, 1.0 for 99 %, 1.7 for 99.9 %, 10 at most (a plain waiting loop: 0.1, 0.13, 0.36, 3.6). On the DE10
  (20,000 waits, three times, the MiSTer app running beside it on core 1): 3.6 us in the middle, 4.5 for 90 %, 6.2 to 6.8 for 99 % (the plain loop: 1.2, 1.2, 1.6), so the maker costs some 2.4 us a wait, 5 at 99 %. Between
  two looks 1.8 us in the middle, 3.6 for 99 %. The few of ms are in the plain loop too: the core was somebody else's.
- **Full stack**: at a stop less than 64 KB left ends the run and says so; below it are 64 KB nobody can write to. 54 KB are used (a PC; the deepest way in the ARM build by gcc's `-fcallgraph-info=su` is as deep, nothing in there calls itself but the printer of a region that is
  wrong). So nobody gets to the 64 KB; a signal handler would have no stack to say so.
- **The share a field**: `xk_field()` (`gx_field`), by the CPU thread at the start of each field: `XK_SHARE` (250) us less what the waits have done since the last one. A type is then there after some 80 fields
  even if nobody ever waits, one w/ many lights on two channels after some 1000 (a guess: 2.7 ms the mean of 173 random types on a PC, 25 at most, times 14). That is `--gx-inline`, `--gx-spin 0` and one CPU; with
  two threads the waits make it. The way around it is the file.
- **States**: `XKS_WAIT` until the end, also while it is being made; `fn` with release, then `st` with release, `xk_todo` one less. The icache is cleaned by address, in pieces, by who is at it (both
  cores see it), the `isb` is `x1_look`'s.
- **`gc_reset`** touches nothing: the table stays, a kernel half done goes on. **`xk_term`** waits until who runs the maker is back; the half done kernel is dropped with its stack (no heap, nothing to
  give back) and is "not done" in the log.
- `sync` and the builder make on the caller's stack.

The waits (`gx_fifo.cpp`). All look at `xk_todo` (one relaxed load) every 256 turns, some 10 us; after 128 stops, about 100 us, the maker is left for the loop's other jobs (the yield, the
sound's queue) and taken again:

| wait | who | makes |
| --- | --- | --- |
| `gx_thread`, nothing in the fifo | GX | yes |
| `gx_fifo_reserve`, no room; `hi_wait`, the hi watermark | CPU | yes |
| `idle_wait` (syncs, `gx_park`, efb access, `--gx-wait`) | CPU | yes |
| `gx_idle_wait` while the GX thread works (async, the guest idles) | CPU | yes, every 64 turns, they are longer |
| `gx_idle_wait` for the FPGA (`fpga_irq_wait`) | CPU | no: the GX thread has nothing to do then, it makes |
| the pace of the fields, the time reconciliation, the FPGA's DSP | CPU | no: sooner or later the GX thread has nothing to do, it makes |
| the backend for room or a fence (`arena_wait`, `fq_push`) | GX | no: under the backend's lock; the CPU thread waits for the GX thread in time, and makes |
| hosts that sleep (not A32: `SPIN_WHILE`, condvars) | both | no: no kernels there |
| one CPU, or `--gx-spin 0` | both | no: who is waited for needs it |
| `--gx-inline`: nobody waits | | the share a field |

`gxreplay` has no waits and no fields: it makes what there is after each frame, outside its times. `--kernels-of x.ngcaot` has a file's from the start, whatever program it is for.

### 5.2 How long it looks

`xk_par_run` is what a kernel gets while the game runs, `xk_par_file` one for a file. The model's cycles a round, on a PC (an A9 takes 14 times as long, measured with two of the file's).
The table is of the search alone, nothing put on the stack first:

| lists, moves | ms | unlit | 1 light, grey | 3 lights, spills | 5 lights, spills | matrices by the vertex |
| --- | --- | --- | --- | --- | --- | --- |
| 8, 2000 (run) | 1 to 3 | 266 | 614 | 1117 | 1936 | 520 |
| 50, 20000 | 6 to 11 | 261 | 535 | 974 | 1596 | 495 |
| 200, 100000 | 28 to 45 | 261 | 521 | 909 | 1512 | 487 |
| 200, 300000 | 77 to 106 | 261 | 520 | 900 | 1439 | 485 |
| 200, 1000000 (file) | 244 to 322 | 261 | 517 | 892 | 1424 | 484 |

Another seed is worth less than 2 %, more lists nothing.

**On the stack first** (`qs_par::to`): a full register file leaves the scheduler no room, and a kernel with one or two values on the stack has fewer cycles than one with none. So `xk_back`
brings the values needed at once down to `to` before the first order. Mean of the model's cycles (insns):

| at once | 10 common types | 10 types of the homebrew | 144 types of 1 to 4 lights |
| --- | --- | --- | --- |
| as they are | 274 (162) | 486 (257) | 767 (357) |
| 30 | 271 (164) | 491 (260) | 752 (362) |
| 29 (run) | 271 (164) | 463 (260) | 749 (364) |
| 28 | 275 (165) | 465 (263) | 739 (367) |

(8 lists, 3000 moves, two seeds.) A file's kernels are made with 28, 29 and as they are, 200 lists and 1000000 moves each, and the best is taken: 3 lights 592 -> 560, unlit 261 as before,
7 mixed types 837 -> 806. When nothing had to go on the stack the first one is all. A type takes 0.2 to 1.3 s on a PC (0.6 the mean of the homebrew's). The model knows nothing of the caches: what of this the A9 shows isn't measured yet.

### 5.3 Two kinds of no

- **can't yet**: `xk_cant` has a reason, or the back end runs out of registers even with spills, or of the scheduler's sizes. The type
  stays on today's kernels, and the log has its name, the reason and its vertices.
- **wrong**: an invalid region, no encoding, a register that has another value: `xk_die` prints the region and stops.

`--gx-kernels on` (the default on 32-bit ARM), `off`, or `sync` for tests: a draw waits for its kernel.
At the end the log has: kernels made, time and size of each, vertices through them and not, and by
name each type without one. What never gets a key (lines and points, emboss, binormal and tangent, arrays past ram's end) is counted by its reason.

## 6. Order of the types

1. The homebrew's 14 keys (`gxkjit`'s counter): f32 x 3 and x 2, u16 x 2 positions, direct rgba8, f32 x 2 and u8 x 2 texcoords with an
   identity texgen, or no color or no texcoord; ortho and perspective; unlit; 1, 2 and 5 lights, diffuse 2 with spot or distance; a
   second channel with a specular light; index 16 position + normal and position + texcoord.
2. Index 8 and 16 for every attribute; s16, u8, s8, u16; the other color formats.
3. 1 and 2 texcoords, matrix texgens, color texgens.
4. 1 to 8 lights: grey, colored, alpha, spot / distance, specular.
5. q texcoords, post matrices, matrix indices in the vertex, more than 2 texcoords.

Today's kernels keep: emboss (bump) texgens and what uses the binormal and tangent; lines, points; arrays that can reach past the end of
ram (`arr_ok`); the clipper's new vertices.

## 7. Checks

- `gx_vfile`: random keys to text and back, each bit of one changed, damaged text; random types to code, the same bytes on every host and for every address; a file's kernels
  made, in the table, each bit of the section changed.

- `ngc_unit nir_vec`: every row through print, parse and the check; what the check refuses.
- `gx_vgen`: `xk_eval` of `xk_gen`'s region against today's kernels, before the back end, bit for bit: random types, states and vertices,
  hard values, planted faults. Runs on a PC too (`tests/neon_pc`: today's kernels on SSE). `NGC_VGEN_N`: times as many. `NGC_VGEN_SAY`:
  every kernel's rows, values and groups. `NGC_VGEN_SWEEP`: every row of some kernels changed, what isn't seen is listed.
  One place isn't today's: of two texcoords, one as it is and one through a matrix, `xc_fuse` takes both through theirs, so an inf or nan in
  one of s, t makes the other 0 there; the generated kernel leaves the other alone, as today's other kernels do.
- `xk_all`: the same types down to code: the interpreter before and after the back end, the code (arm, qemu) and today's kernels, the same bits.
- `gx_vtri`: random windows of triangles, quads, strips and strips in a row, all facings, codes, scissors and offsets: `x1_tb` against `xc_test` and its boxes, `x1_refs` against every triangle's own
  tiles. On a PC too. 1.2 million windows with `NGC_VGEN_N=20`.
- `gx_vback`: the encoder against llvm-mc over random forms of every row; random regions through the back end, on an arm against each row on
  its own with all values in memory; faults planted in the plan.
- `xk_enc`: the trial's kernels and more lights, nir's text to code, on an arm against c++.
- `gx_vrun`: the table and the maker, any host: new types while two threads wait and draw, off in the middle of one, a full table and code region; the generator's kernels made in some 2000 pieces
  on two threads, the same bytes as in one go; the order; the share a field alone; registers and the fpscr over a stop (arm); a stack that gets full. Clean in a
  ThreadSanitizer build, which follows the switch as a fiber: the table, the word and what the two threads share. What is on the maker's stack and in its memory is one fiber's to it, whichever thread
  runs it: there it relies on the word.
- `gx_vgen`, `xk_all`: the position kernel of each of their types too, its three results, and that no vertex is written.
- `gx_xk`: one state that lasts, up to 3 writes anywhere in the xf (over its memories' borders too) or other changes between draws, each draw with and
  without kernels, every bit; lights that turn grey and back; vertices without a position in pieces; the last post matrices, whose rows go on in light 0's words;
  draws in pieces of which 0 to 8 of 8 are out of view, all kinds of primitives, with writes between, kernels there or late (15 to 80 % of the vertices by position kernels).
- `gx_xc`: whole draws, kernels (`XKM_SYNC`) against today's, bit for bit, and with kernels that come late and resets between.
- `gx_xrec`: whole streams of draws as records of 8 against prims, every triangle in every tile, by kernels, today's way, in pieces, each draw
  alone; 16 kinds of faults planted in the stream.

## 8. Measured

On the DE10 (A9, 800 MHz), 2026-12-31, medians of 4 or 8 rounds in turns, ms a field of the GX thread. Synthetic fields shaped like a game's
(36,198 vertices, 1917 draws, two types: unlit, 3 lights), its parts, and the worst cases:

| field | off | on | | 50 lists, 20000 moves |
| --- | --- | --- | --- | --- |
| all | 19.31 | 17.95 | -7.0 % | 17.66 |
| its lists alone | 12.09 | 11.58 | -4.2 % | 11.47 |
| its strips alone | 8.36 | 8.23 | -1.6 % | 8.12 |
| lists, more at the screen's edge | 14.63 | 13.33 | -8.9 % | 13.19 |
| mostly rejected | 10.42 | 10.38 | -0.3 % | 10.36 |
| a quad a state change | 14.43 | 14.45 | +0.1 % | 14.39 |
| a strip of 4 a state change | 14.62 | 14.66 | +0.3 % | 14.63 |
| 24 vertices a state change, another type each | 21.61 | 21.79 | +0.8 % | 21.65 |
| 36 .. | 25.56 | 25.59 | +0.1 % | 25.64 |
| 60 .. | 32.70 | 32.18 | -1.6 % | 31.85 |

Homebrew, recorded and replayed (`gxreplay`), ms a field:

| program | off | on | |
| --- | --- | --- | --- |
| 3D_Light1 | 3.355 | 2.733 | -18.5 % |
| 3D_Light2 | 9.660 | 9.090 | -5.9 % |
| 3D_sample4 | 1.239 | 1.185 | -4.3 % |
| cube_tex | 0.367 | 0.361 | -1.6 % |
| unlimited3d | 0.857 | 0.851 | -0.7 % |
| 3D_sample5 | 0.960 | 0.958 | -0.2 % |
| 3D_CubedTileDemo | 2.992 | 2.995 | +0.1 % |
| gl2gears | 12.759 | 12.854 | +0.7 % |

- Whole programs (3D_Light2, 3D_sample4, gl2gears, 600 fields, the CPU too): -1.9, -0.8 and -0.2 %. Their first 60 fields: -0.1, +1.5 and -0.7 %, the
  runs of one kind are up to 15 % apart.
- Key to code: 10 to 18 ms for the homebrew's types with nothing beside it, 72 ms for 5 colored lights. With both cores busy the two types of the field
  are there after 0.3 s, and the 11 fields until then took about 22 ms instead of 19.3. With 50 lists and 20000 moves that's 2.3 s.
- Few moves (8 lists, 0): 17.93 to 18.20 where 2000 moves have 17.50 to 17.62. The trial's kernels, ordered offline, were at 16.5 in the trial's tree.
- The code of a field got larger, not smaller: 32 byte lines run 72 times or more are 48.6 KB, 42.6 KB before (from a qemu trace), and the A9's counted
  L1I refills are the same (about 280 k a field). Both ways are in use: mostly rejected and small windows are still drawn by today's kernels, and
  `xc_build` still makes their list at every change of state.
- 3 % of `xk_all`'s random types can't be yet: more rows or values than the scheduler takes (many lights on two channels: from 3 a channel with
  attenuation, from 6 without), too many constants, a few without registers.

Records of 8 triangles (`docs/fpga/COMMANDS.md` 5.4.2) against prims, both with kernels, same board and day, output to `/dev/null` (no core ran), best of 4 rounds, ms.
The same prims alone differ by up to 2 % from round to round:

| | prims | records | |
| --- | --- | --- | --- |
| the synthetic field above | 17.76 | 16.19 | -9 % |
| .. its lists alone | 11.29 | 10.32 | -9 % |
| .. its strips alone | 8.16 | 7.71 | -6 % |
| lists of 702 vertices, a state each | 13.14 | 11.58 | -12 % |
| a quad a state / a strip of 4 a state (no kernel) | 14.47 / 14.54 | 14.64 / 14.72 | +1 % |
| 3D_Light1, replayed, a frame | 5.43 | 4.66 | -14 % |
| 3D_Light2 | 9.10 | 8.49 | -7 % |
| 3D_sample4 | 1.18 | 1.11 | -6 % |
| 3D_CubedTileDemo | 2.97 | 3.03 | +2 % |
| gl2gears, 3D_sample5, cube_tex, unlimited3d | | | 0 to +2 %, no more than the rounds differ |

- Runs of small quads and lists gain nothing: a list record of 2 triangles is as long as the two prims (one alone stays a prim).
- The records' functions next to the others in `cmake/gx_hot.ld`: no difference that isn't in the noise, so they aren't in it.

### 8.1 Position kernels, steps on demand, 24 vertices

Insns a field of the GX thread (qemu, prims, without the bench's own), in 1000:

| field | off, before | on, before | on | |
| --- | --- | --- | --- | --- |
| all (a game's shape) | 9128 | 8073 | 7996 | -1.0 % |
| its lists alone | 5964 | 5515 | 5414 | -1.8 % |
| its strips alone | 4256 | 3937 | 3862 | -1.9 % |
| 24 vertices a state change, another type each | 13634 | 13656 | 13097 | -4.1 % |
| a strip of 4 a state change | 11033 | 11058 | 11103 | +0.4 % |
| lists, 5 of 6 out of view | 5234 | 5099 | 5031 | -1.3 % |
| lists, none out of view | 7641 | 6575 | 6528 | -0.7 % |
| .. 2 of 8 out | 6882 | 6170 | 6148 | -0.4 % |
| .. 4 of 8 | 6267 | 5845 | 5757 | -1.5 % |
| .. 6 of 8 | 5519 | 5315 | 5212 | -1.9 % |
| .. all | 4987 | 4882 | 4809 | -1.5 % |

- Lines of 32 bytes run 72 times or more a field: a game's shape 52.3 -> 49.3 KB (43.7 without kernels), 4 of 8 lists out 33.0 -> 30.2 KB, 24 vertices a state 36.1 -> 40.8 KB (kernels weren't in it).
- A game's shape: the trial's tree has 7912 k for the first line with its search at the same length. The kernels themselves have as many insns as the trial's; of the 88 k more, 24 k were
  the odd triangles' masks for records and what built today's steps, both gone; the rest is key, table and constants (`x1_look`, `xk_get`, `x1_fill`), some 1400 insns a state.
- Of the 1.4 ms between the trial's kernels ordered offline (16.5) and 17.9: 0.3 to 0.6 the search, about 0.15 those insns, and the trial's kernel for 3 lights had two values put on the stack by hand,
  which let its order get to 562 cycles where the back end's got to 592; it does that by itself now. What is left, some 0.3 ms, isn't in the insns: caches, places of the code, or the board's day (8.2: a file's kernels are at 18.09).

### 8.2 As it is now

On the DE10, 2027-01-01, `/dev/null` for a core, the MiSTer app running (core 1; the GX thread is alone on core 0). ms a field or frame of the GX thread, medians of 4 rounds in turns; the runs of one kind are 1 to 3 % apart. Before: r4-pre6 (kernels
by a worker thread, no position kernels). Run: made while it runs, all there. File: `xk_par_file`'s.

| | off | prims, before | run | file | records, before | run | file |
| --- | --- | --- | --- | --- | --- | --- | --- |
| all (a game's shape) | 19.97 | 18.49 | 18.31 | 18.09 | 17.01 | 16.81 | 16.52 |
| its lists alone | 12.60 | 11.89 | 11.67 | 11.56 | 10.95 | 10.58 | 10.52 |
| its strips alone | 8.86 | 8.61 | 8.51 | 8.36 | 8.23 | 8.01 | 7.86 |
| lists, more at the screen's edge | 15.09 | 13.70 | 13.42 | 13.36 | 12.21 | 12.04 | 11.74 |
| lists, 5 of 6 out of view | 10.60 | 10.69 | 10.52 | 10.50 | 10.14 | 9.97 | 9.91 |
| lists, none out of view | 16.09 | 14.21 | 13.89 | 13.84 | 12.54 | 12.17 | 11.94 |
| .. 2 of 8 out | 14.39 | 13.23 | 13.15 | 12.82 | 11.95 | 11.71 | 11.54 |
| .. 4 of 8 | 12.94 | 12.44 | 12.31 | 12.23 | 11.51 | 11.33 | 11.13 |
| .. 6 of 8 | 11.29 | 11.27 | 11.08 | 11.00 | 10.59 | 10.46 | 10.42 |
| .. all | 10.10 | 10.21 | 10.09 | 9.98 | 9.84 | 9.63 | 9.57 |
| a quad a state change | 15.10 | 15.23 | 15.10 | 15.09 | 15.34 | 15.25 | 15.24 |
| a strip of 4 a state change | 15.48 | 15.33 | 15.41 | 15.40 | 15.48 | 15.63 | 15.62 |
| 24 vertices a state change, another type each | 22.57 | 22.38 | 22.13 | 22.06 | 22.49 | 21.54 | 21.40 |
| 3D_Light1, replayed | 6.81 | 5.59 | 5.56 | 5.28 | 4.78 | 4.74 | 4.46 |
| 3D_Light2 | 9.76 | 9.24 | 8.51 | 8.09 | 8.69 | 7.87 | 7.47 |
| 3D_sample4 | 1.27 | 1.22 | 1.21 | 1.21 | 1.15 | 1.14 | 1.15 |
| 3D_sample5 | 0.99 | 1.01 | 0.97 | 0.95 | 1.02 | 0.96 | 0.96 |
| 3D_CubedTileDemo (no kernels) | 3.00 | 3.11 | 3.01 | 3.03 | 3.14 | 3.03 | 3.05 |
| gl2gears (none) | 13.14 | 13.17 | 13.17 | 13.19 | 13.28 | 13.22 | 13.26 |
| unlimited3d (none) | 1.71 | 1.79 | 1.72 | 1.72 | 1.81 | 1.73 | 1.74 |
| cube_tex (8 rounds, 80 passes) | 0.378 | 0.379 | 0.382 | 0.378 | 0.378 | 0.384 | 0.389 |

- `off` is measured with prims. The slowest against it: records of a quad a state +0.8 %, cube_tex +1.1 % run, +2.1 % file with records: 4 and 8 us of a frame, less than its runs are apart. Nothing else is over 1 %.
- With kernels off this tree is up to 1.9 % slower than r4-pre6's with kernels off (a game's shape +0.9), others are 1 to 4 % faster.
- **Until a type is there** (3D_Light1, the CPU too, wall clock from its first draw): 34.9 ms for 33.3 ms of making (one light type), 14.8 for 14.2 (its position type), so with two threads somebody waits nearly all the time there. With no waits
  (`--gx-spin 0`, the share a field alone) 2.8 to 2.9 s and 0.7 to 0.8 s. A program that keeps both threads busy hasn't been measured; it's between the two.
- **A file** on the board (`--aot-build`, 3D_Light1 with 2 types): 734 s, 202 MB at most, 21 s of it the kernels; the same bytes as the PC's.

### 8.3 The triangles' tests

On the DE10, 2027-01-01, as 8.2, a file's kernels, records; before: a pass of tests, 4 triangles at a time, lists gathered in front of it, then a pass of boxes and references.

Cycles a window, alone, all in the L1 (58 places of strips in a row, 30 of them triangles; 48 triangles of lists):

| | gather | tests | boxes, references | all |
| --- | --- | --- | --- | --- |
| strips, before | | 2010 | 1848 | 3883 |
| strips | | 1478 (with the boxes) | 909 | 2389 |
| lists, before | 755 | 1594 | 983 | 3358 |
| lists | 529 | 1031 (with the boxes) | 333 | 1931 |

ms a field, medians of 4 rounds in turns. Under 1 % is noise; the scenes were between -1.8 and -3.9 % in five such runs, the last of 8 rounds:

| | before | now | |
| --- | --- | --- | --- |
| all (a game's shape) | 16.52 | 16.02 | -3.1 % |
| its lists alone | 10.40 | 10.19 | -2.1 % |
| its strips alone | 7.81 | 7.79 | -0.3 % |
| lists, more at the screen's edge | 11.61 | 11.35 | -2.2 % |
| lists, 5 of 6 out of view | 9.82 | 9.79 | -0.3 % |
| lists, none out of view | 11.81 | 11.44 | -3.2 % |
| .. 2 of 8 out | 11.29 | 11.18 | -1.0 % |
| .. 4 of 8 | 10.91 | 10.93 | +0.2 % |
| .. 6 of 8 | 10.27 | 10.25 | -0.1 % |
| .. all | 9.57 | 9.50 | -0.7 % |
| strips of 700 vertices | 15.11 | 14.30 | -5.3 % |
| a quad a state change | 14.93 | 14.99 | +0.4 % |
| a strip of 4 a state change | 15.36 | 15.34 | -0.1 % |
| 24 vertices a state change | 21.12 | 21.33 | +1.0 % |
| a recorded scene, 8 rounds | 14.13 | 13.57 | -3.9 % |
| another one, 8 rounds | 31.14 | 30.00 | -3.7 % |

**In the kernels it would be slower.** By the scheduler's model (`xk_sched`), the loop's rows put into a kernel's round of 4 vertices, x and y taken from its registers, the vertices before by `vext`:

| cycles a round of 4 | kernel | with the tests in it | more |
| --- | --- | --- | --- |
| unlit, 1 texcoord | 251 | 377 | 126 |
| the same, halfwords in | 251 | 377 | 126 |
| unlit, 2 texcoords | 322 | no registers for it | |
| one light | 432 | 564 | 132 |

Behind the kernel the same work is 158 for 8 places by the model in gcc's order (185 measured, calls and ends included), so 79 to 92 for 4. What a kernel saves is one look at `xy`: 3 `vld2` of 3 cycles for 8 places, and not
even the store, the next window and the clipper's way want it. What it loses is half of the width: `xy` are halfwords, 8 to a register, a kernel has 4 vertices. The table is kind to it: tied registers
aren't counted, nor that each of the types would be there for each facing and kind of primitive, 2 KB each in an L1I of 32.

Left: the best order the model finds for the loop is 130 cycles, 28 under gcc's. gcc's own first scheduling pass (`schedule-insns`) for this function alone isn't it: lists 7 % faster, strips 12 % slower.

## 9. Position kernels

For the window after a mostly rejected one (`x1.few`), 25 % of a real game's vertices: positions first, then the attributes of what is drawn.

- **Key**: `kd` `XKK_POS`, `ortho`, `pm`, `pos`, all else 0 (`xk_pos_key` of the full one). So a game has few, they are types like any other: in the table, the config (`vertex pos,..`), the file, the log.
  `x1` asks for it when it needs one for the first time (`x1_plook`), not with each full type.
- **Kernel**: an `xk_fn` like all, `o` is 0. It leaves what the tests and the clipper want: `xy`, `p` and `ins`; no packed z, no 1 / w. 75 to 83 insns for floats, 148 cycles of the model for 4 vertices (128 ortho).
  Its constants are a block of its own (`x1.pk`), the pieces `XKC_POSM PROJ PROJZ VPXY VPO K12` and `ARR`, `FILL` or `MEM`, filled by `x1_fill` with a `cd` of their own (`x1.pcd`).
- **In the generator** (`kgen::all`): `position()` without the packed vertex; `xk_consts` and `xk_cant` by `kd`.
- **What is drawn**: `xc_emit` and `xc_emitl` give the vertices their places and gather their `s` as they do today; then `x1_attrs` runs the full kernel on that list, right to the arena, positions a second time.
  So the prims, their order and the arena are today's to the byte. No third kind of kernel, no layout between the two.
- **No records** for such a window, as before: a core that takes them gets prims (counted, "after a mostly rejected window").
- No position kernel yet, or no full one: today's way. Nothing drawn: no full kernel runs, nothing is put.

## 10. Equal vertices

Most vertices of lists (triangles, quads) are in the stream twice or more. Only the distinct ones of a window (at most 144 vertices) go to the kernels (`xf/xc_list.h`). Which ones are equal comes from one of two places:

- **The bytes.** `xc_find9` (36 byte vertices, A32): a key of all 9 words, two vertices at once; places by the key in one pass without a branch; then the 36 bytes of each vertex that was found are compared with the other's. If one of these compares fails, the window is done again by `xc_find`, which compares before it gives a place. Other sizes and the PC use `xc_find`.
- **A note.** A copy loop of the guest loads a number from a list and copies the bytes at base + number * size. The same number is the same bytes in one run of it, so the loop's code can store its numbers beside the FIFO (`gx_note.h`: the format, who may note, the order in memory). `xc_findn` takes them in place of the bytes. 4 byte words that don't come by the number (`rest`) are compared. Nothing in the FIFO changes, and without a note the draw takes the search.

The notes come from the AOT code's loops (`aot_note.cpp`, [AOT-STAGES.md](AOT-STAGES.md), "Vertices by their numbers"); the JIT and the interpreter make none. `gxreplay --notes` makes them from equal bytes, the best case. `--feed other` writes the ring from a thread on the other core, as in a game.

Both leave the picture as it was. Which vertices are sent once differs (a table entry can be lost to another vertex, which is then sent again), so the prims' vertex places do too. `gold_cmp -tris` and the test `gx_xc` compare the triangles. The test `gx_note` plays the loops' part: cut anywhere, left early, with other sizes, with a part not by the number, and from a second thread through the gather pipe, there also by AOT code.

A note holds only for bytes that get to the FIFO. When the guest moves the pipe (WPAR, the PI's write pointer) while a loop's last bytes are still in it, other bytes come to their place: the GX thread is parked then and all notes are dropped (`gx_note_unsent`). The same test does that and asks the notes that are left. Rings under 256 bytes get no notes: the CPU doesn't wait for room there, so the two threads may not be in the same lap.

`gx_xstate` is the test of the cheaper draws: any registers between the draws, there and back, masked, by display lists, with copies and TMEM loads, against a run where each draw makes all of its state anew.

`gx_xrec` has notes too: the same random streams as records, in one piece and in many, with numbers made from equal bytes (some bytes with two numbers, some words not by the number, loops that were left). There they meet the draws in a row and the triangles' tests by the window's index list (8.3). With a wrong number planted in each list about half of the streams (59 of 114) differ; in the others no such number is used or its triangles aren't drawn.

With the cheaper draws and the tests of 8.3, on the DE10, 2027-01-02, `gxreplay --feed other`, records, a file's kernels, ms a frame, medians of 4 rounds in turns (8 rounds the day before gave the same within 1 %):

| | a recorded scene | | another one | |
| --- | --- | --- | --- | --- |
| before all of it | 14.11 | | 30.98 | |
| all, no notes | 12.18 | -13.7 % | 25.83 | -16.6 % |
| all, every list with notes | 11.43 | -19.0 % | 24.33 | -21.4 % |
| all but the search in one pass | 12.39 | -12.2 % | 25.85 | -16.6 % |
| all but the cheaper draws | 13.49 | -4.4 % | 30.07 | -2.9 % |
| all but 8.3 | 12.69 | -10.1 % | 26.86 | -13.3 % |

The notes are made from equal bytes here; a game's loops give fewer.
