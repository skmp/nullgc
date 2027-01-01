# src/gc/jit: nir, the dynarec IR core

Design: `docs/dynarec/DESIGN.md` (sec. 2-6, 17, 21). This directory is globbed into `ngc_core` like the rest of `src/gc/`.

## Pipeline

```
guest code --rgn_form--> G-IR (one G node per insn, aux = word) --pm_run(profile)--> M-IR --irint_run--> context
                          region.cpp                              pass.cpp: G passes, lift, M passes   irint.cpp
```

`--cpu irint` (`cpu_irint.cpp`) is the interpreter's dispatch loop with regions instead of single instructions: form at `ctx.pc`, run the profile (`NGC_IRINT_PROFILE`, default `irint`), cache by `(pc, mtag, region flags)`, run with irint. Events and interrupts are delivered between regions, which end on guest block boundaries (sec. 17), so frame CRCs and `hw_*` results match the interpreter. Every instruction no lifter covers runs as an `interp` node (one instruction by the interpreter), so everything runs under irint today.

Debug: `NGC_JIT_VALIDATE=1` validates after every pass, `NGC_JIT_DUMP=form,lift,...` (or `all`) prints the region after those passes.

## Files and owners

| file | owner | what |
|---|---|---|
| `nir.h`, `nir.cpp` | core | operand word, 16-byte node, op rows (`kOps`), arena, builder (`nb_*`), cfg (preds, rpo, idom) |
| `nir_ops.inc`, `ops_core.def` | core | the op row list; core rows: `nop const copy select phi ld_slot st_slot add cmpeq crbit crins gblk interp br cbr exit exit_npc exit_ind` (`add` and `cmpeq` are shared: effective addresses, update forms, CTR) |
| `nir_slot.cpp` | core | guest slots (`S_*`): names, context offsets, `slot_ld`/`slot_st` |
| `nir_print.cpp`, `nir_parse.cpp`, `nir_valid.cpp` | core | text form (round-trips), validator |
| `nir_vec.h`, `nir_vec.cpp`, `ops_a32_vec.def` | core | vectors in nir and their A32 rows, for the GX vertex kernels only (`docs/dynarec/VERTEX-KERNELS.md`) |
| `pass.h`, `pass.cpp` | core | pass manager, profiles (`kIrint`, `kIrintNoOpt`, `kIrintInterp`, `kIrintFull`) |
| `region.h`, `region.cpp` | core | region former (G-IR) |
| `lift.h`, `lift.cpp` | core | lifter core: drives the module lifters, interp fallback, block ends, builder API (`l_*`) |
| `cpu_irint.h`, `cpu_irint.cpp` | core | `--cpu irint` backend, code cache |
| `lift_int.*`, `ops_int.def`, `ops_int.cpp` | lift_int | integer lifters, integer M ops and their evals |
| `lift_brls.*`, `ops_brls.def`, `ops_brls.cpp` | lift_brls | branch / CR / SPR / load-store lifters, their M ops and evals |
| `pins.*` | core | registers across a region's blocks (fpr lanes that only hold singles as f32), lazy context stores (tier 2, A32.md A.18) |
| `cse.cpp` | core | `P_cse` (A32 pipelines, after ctrack): pure ops and, in regions with `--fp fast`, ram loads a block does twice (A32.md A.18.1) |
| `ssa.*`, `passes.*`, `irint.*` | ssa/passes/irint | Braun SSA behind `l_rd`/`l_wr`, `P_gdead`/`P_ctrack`/`P_dce`/`P_ossa`, the IR interpreter |
| `lift_fp.cpp`, `ops_fp.def`, `ops_fp.cpp`, `jit_hint.*` | lift_fp | FP/PS lifters (level B landing 1 , `acc` 2 : the interpreter's fast paths as lanes + one commit per insn), their M ops and evals ; per pc hints (`HINT_FPX` : commits that keep failing go to interp) |
| `a32_sel.h`, `a32_emit.h`, `a32_sel_fp.cpp`, `a32_emit_fp.cpp`, `ops_a32_fp.def` | sel (fp) | A32 fp rows : native fast paths , cold tails through `s_evall` (`rt_c_evall` : the eval on the saved registers) , `fpev*` for the rest |
| `hreg.h`, `hreg.cpp`, `x64_regs.h`, `a32_regs.h`, `ops_h.def` | core (P2) | host level: register descriptions (`hdesc`, `kX64`, `kA32`), H row constraints (`kHops`), generic H rows, `h_validate` |
| `jit.h`, `jit.cpp`, `jit_dis.cpp` | core (P2) | targets (`kJitX64` profile `jit`, `kJitA32` profile `jit_a32`, `jit_host()`), `jit_lower` / `jit_compile`, time helpers, host disassembly (`jit_llvm_mc()`) |
| `cpu_jit.h`, `cpu_jit.cpp`, `lockstep.h`, `lockstep.cpp` | core (P2) | `--cpu jit` (translated code , irint only for a region that fails to compile), `--jit-lockstep` |
| `cbuf.h` | core | the code buffer (`cbuf`, `cb_*`), every host |
| `x64_enc.h`, `x64_enc.def`, `x64_enc.cpp` | core (P2) base, x64 extends | constexpr encoding rows, typed emitters |
| `a32_vec.h`, `a32_vec.cpp` | core | the encoder of `ops_a32_vec.def` (NEON, a few core rows) |
| `a32_enc.h`, `a32_enc.def`, `a32_enc.cpp` | enc (P4) | A32 encoding rows (`kAenc`), modimm, typed emitters, the literal pool (`apool`) |
| `x64.h`, `x64_sel.cpp`, `x64_emit.cpp`, `ops_x64.def` | x64 | `P_x64_legal`, `P_x64_sel` (M -> H), `P_x64_peep`, `x64_emit` (H -> bytes) |
| `a32.h`, `a32_sel.cpp`, `a32_emit.cpp`, `ops_a32.def` | sel (P4; enc wrote the rows) | `P_a32_legal`, `P_a32_sel`, `P_a32_peep`, `a32_emit` (`a32_emit_t`: the tests' run modes) |
| `a32_sel.h`, `a32_emit.h`, `a32_sel_mem.cpp`, `a32_emit_mem.cpp`, `ops_a32_mem.def` (+ `_fp` files) | sel (P3) | the select / emit internals the row files share; fastmem rows (`a32_fld*` / `a32_fst*`, `a32_fm_ok`) |
| `a32_opt_mem.cpp` | gp | `P_a32_mem` (after a32_sel): gather pipe runs, a host pointer for accesses off one base (`--fp fast`), alignment checks once; `NGC_JIT_NOGPB=1` turns the runs off |
| `jit_hint.h`, `jit_hint.cpp` | core (P3) | per guest pc hints (`HINT_SLOWMEM`, `HINT_FPX`), kept over flushes |
| `ra.h`, `ra.cpp`, `ra_valid.cpp` | ra | `P_ra` (H-IR -> registers, spills, remat), `ra_validate` |
| `rt.h`, `rt_tcb.cpp`, `rt_blk.cpp`, `rt_call.cpp`, `rt_x64.cpp`, `rt_a32.cpp` | rt | TCB, block table, dispatcher, exits + linking, invalidation (host independent, the host parts behind `rt_host_*` hooks); the call records' C side (`rt_call.cpp`); per host the stubs, entry check, site emitters and link patches |
| `rt_fault.cpp` | rt (P3) | the fastmem fault path (A32): SIGSEGV / SIGBUS handler, `rt_c_fmslow` (`s_fmslow` resumes after the access) |

A module edits only its own files. A new op row goes in the owner's `.def`; ids are the row order of `nir_ops.inc` and nothing stores them.

## P2: the x86-64 back end

```
G-IR --gdead lift ctrack dce ossa--> M-IR --x64_legal x64_sel--> H-IR --ra--> H-IR + registers --x64_peep--> x64_emit --> rt (TCB)
                                     jit.cpp kJitX64Prof                    ra.h                          x64.h       rt.h
```

- **H rows** (`ops_h.def`: `HG(name, sig, flags, "constraints", hflags)`, generic; `ops_x64.def`: `HX(...)`, rows `x64_<name>`) are nir rows at level `L_H` after every M row (`OP_H_FIRST`), the same 16-byte node. The constraint string (`"r r > =0"`, `"rcx"`, `"! call"`, grammar in `hreg.h`) is parsed at compile time into `kHops`; a bad row fails the build. `unk` in a signature takes any type (evcall arguments).
- **Registers** (`hreg.h`): an `hdesc` per host (banks of units, classes, type -> class, base register, scratch, spill slots), `kX64` in `x64_regs.h`: r15 = `mem_base` (the context at `r15 + CTX_OFS`), rsp the frame, 14 allocatable GPRs (rbx rbp r12-r14 callee saved), xmm0-14, xmm15 scratch; `ctx.dc` stays in memory.
- **RA output** (`ra.h`): operands stay `K_VAL`; the register of every value is `f.hreg[id][res]` (`hr=` in the text form). RA inserts `h_copy`/`h_spill`/`h_fill`/remat clones and sets `P_RA`. `h_validate` (every `P_HIR` region) checks rows / flags order, and with `P_RA` the classes, fixed and tied registers; `ra_validate` checks the dataflow.
- **Select fallback**: any M op with an `eval` and at most one result becomes `x64_evcall` (args in rdi rsi rdx, result rax, aux = pool word `op << 32 | M aux`); rt's stub calls the eval with the op's time / pc / exception rules. So every region the lifters make can be selected; native rows replace evcalls one by one.
- **Failures** go through `nir_fail(f, ...)`; `pm_run` stops there and gives `"<pass>: <msg>"`. `--cpu jit` would run such a region on irint (a per `(pc, mtag)` negative set, the reasons counted and printed at exit as `jit : N x <reason>`, `NGC_JIT_VERBOSE=1` prints each first time). No region the lifters make fails today; `jit_p2` and the `x64` ctests (`ngc_unit_jit` and the lockstep runs included) fail on any such line, and the codegen fuzzes fail on any region they could not compile, so the irint path is a safety net only. Exact events (`--cpu-exact-events`) are the one case that still runs on irint by design.
- **Runtime** (`rt.h`): TCB in `.text` remapped RWX (mmap RWX fallback, logged), blocks keyed by physical address + `mtag` with a per-word entry check (correctness never depends on HID0[ICFI], which only counts), BL-trick exits patched to direct jumps, `rt_inval` retires blocks whose words changed (icbi, the dirty-page drain). Memory ops are helper calls (`evm_t`: RAM straight to guest memory, MMIO through the timed path); FP/PS are `interp` calls through `rt_c_call`.
- **Idle**: a `b .` at the dispatcher skips to the next event (`scyc = snext`), in all three cores; the result is the same as one cycle at a time.
- **Hosts**: the code generator (select, ra, the encoder, the validators) builds and runs everywhere; only rt executes code (`NGC_JIT_HOST`, x86-64 non-Windows , A32 linux w/ `NGC_JIT_A32_RT`). Elsewhere `--cpu jit` / `--jit-lockstep` are a clean error (exit 2).
- **Lockstep** (`--jit-lockstep`): every guest block runs on the interpreter first (each insn checked replayable: RAM only, no external control, no SPR writes outside the context; the stores' old bytes logged), is rolled back, then runs on the jit side (`cpu_jit_region`); the CPU part of the context (minus `dc`, `ileft`, `exc_taken`) and the stored bytes must match. A divergence prints `jit-lockstep: diverged at <pc>`, the block, the differing fields, the region's IR and its host code, stops the CPU, exit 3.

## P4: the A32 back end (landed , `docs/dynarec/A32.md` A.16)

```
G-IR --gdead lift ctrack cse dce ossa--> M-IR --a32_legal a32_sel a32_mem--> H-IR --ra (kA32)--> --a32_peep--> a32_emit --> rt (TCB)
                                     jit.cpp kJitA32Prof                  ra.h               a32.h       rt.h
```

- **Rows**: `ops_a32.def` (`HA(...)`, rows `a32_<name>`) after the x64 rows (their ids don't move). `kA32`: r11 = `mem_base`, r10 = `dc`, r0-r9 r12 lr allocatable (r4-r9 callee saved), a VFP bank of 64 s units (d0-d30, d31 scratch, d8-d15 callee saved), classes g / s / d / q, i64 has no class.
- **Encoder**: `a32_enc.def` rows are bit patterns (`AE(dp_i, "cccc 001o ooos nnnn dddd iiii iiii iiii")`) parsed at compile time into masks; `tests/jit_a32_test.cpp` checks every row's cases against known bytes and , where an `llvm-mc` is found , every text (and the modimm / shifter / register sweeps) against it.
- **Select / emit**: P2's coverage (native int / CR / XER / branch / SPR / time-check rows, evcall for memory, MMIO, time and divides: the A9 has no SDIV / UDIV, `interp` for FP / PS); `sar_ca` with a register count is native. Compares deferred to their consumer, ARM C after `subs` / `sbcs` / `rsbs` is PPC CA; `crpack` / `crunpk` w/o a multiply. Peephole: an imm shift folded into the next row's shifter. Emit is one pass (fixed 4 byte insns), exit blocks last.
- **Runtime**: rt's A32 hooks (`rt_a32.cpp`): r10 = `dc` (stored to `ctx.dc` around the C calls that read it), the entry check as `ldmda` / `ldm` groups against a table of the guest words, exits `bl s_link` patched to `b target` (one aligned word store + `__builtin___clear_cache`), C calls by `bl` (TCB in `.text`) or `movw/movt ip ; blx ip` (the mmap TCB). Unused / old TCB bytes trap (udf) on both TCB forms.
- **Fastmem (P3, `docs/dynarec/A32.md` A.17)**: RAM loads / stores are `bic` + one access in the 1 GB window; a fault (MMIO, gather pipe, unmapped) runs the evcall's slow path through `s_fmslow` and resumes after the access, hints the pc and retires the block, whose recompile uses the check form there. `NGC_JIT_FORCECHECK=1` keeps the check form everywhere.
- **Hosts**: `NGC_JIT_A32` (arm state , vfp + neon , hard float , linux) builds the A32 target and runs translated code (`NGC_JIT_A32_RT`). The armhf tests run under `qemu-arm -cpu cortex-a9` (the toolchain file's emulator), so SDIV / UDIV or ARMv8 encodings trap.

Module tests: `ngc_unit jit_core` (core), `jit_ra`, `jit_x64` (encoder against llvm-mc where installed, known bytes always), `jit_rt` (skips w/o translated code); ctest `jit_p2` runs all four on every host , `jit_p4` (`jit_a32`, `jit_a32_sel`, `jit_rt`, `jit_fm`) too. Translated code hosts (`NGC_JIT_RT`) only: `ngc_unit_jit`, `hw_*_jit`, `hw_*_lockstep` (every hw test), `hb_*_jit`, `hb_*_lockstep` (240p's mmio-trace init and the frame-CRC programs, lockstep but swiss), `jit_rt_mmap` (label `x64` / `a32`; under an emulator the lockstep runs are also `long`). Exit stats (`jit : ...` lines): compiles, native / irint runs, guest insns, host bytes, lower / emit time, RA and select counters, and rt's block / link / call counts.

## Op rows

`OP(name, level, "signature", flags, eval)`, see `nir_ops.inc`. Signature tokens: `i1 i8 i16 i32 i64 f32 f64 v2f64 cr4 ptr` (a value of that type), `*` (the node's `ty`), `#<ty>` (immediate only), `slot blk ext list`, `?` suffix for optional. At most 3 operands, 2 results. `eval` is `ev_<name>` (`void ev(u64* r, const u64* a, u32 aux)`, operands zero-extended to their types, results masked by irint) or `ev_none`. A row that doesn't parse, or a pure op with side-effect flags, fails the build (`rows_ok` in `nir.cpp`).

Types: `cr4` is a CR field nibble, lt 8 gt 4 eq 2 so 1 (`cr_pack` order); `crbit cr4, #k` reads bit k (0 lt .. 3 so). XER CA/OV/SO are `i1` slots; FPR lanes are `f64` bit patterns (`S_PS0+n`, `S_PS1+n`).

Flags that irint and the passes rely on: `OF_PURE` (folded by eval, dropped by DCE), `OF_TERM`, `OF_EXIT`, `OF_SYNC` (guest state must be in the context: call `l_sync` first), `OF_TIME` / `OF_MEMR` / `OF_MEMW` / `OF_CALL` (irint sets `sched_cyc`, `ctx.pc`, `ctx.npc` exactly for the node's instruction first; memory rows need `OF_TIME` because MMIO sees time), `OF_TRAP` (may raise a guest exception; irint exits at `ctx.npc` when `exc_taken` is set), `OF_SIDE`.

## Lifter API (`lift.h`)

A lifter is `bool f(lctx& L)`, registered in the module's `lift_*_reg(lift_tab&)` by gisa op id. `false` means "fall back to interp" and must not emit anything. `L.op`, `L.gpc`, `L.gop`, `L.gi`, `L.nid` describe the instruction; `L.f.n[L.nid].fl` carries the dead-flag bits (`NF_NORC`, `NF_NOCA`, `NF_NOOV`) and `L.f.dead[L.nid]` the masks from `P_gdead`.

- values: `l_emit(L, op, ty, a0, a1, a2, aux)` returns result 0 (`l_res1(v)` for result 1); `l_k32`, `l_k64` constants.
- guest state: `l_rd(L, slot)`, `l_wr(L, slot, value)`; never `ld_slot`/`st_slot` directly. `l_sync` before an `OF_SYNC` helper node, `l_forget` after one that may write any state.
- control: `l_taken_blk(L)` / `l_fall_blk(L)` are the in-region blocks for the G block's taken target and fall through (`NIR_NOBLK`: leave the region). `l_br`, `l_cbr`, `l_exit(pc, EK_*)`, `l_exit_ind`, `l_exit_npc`. A side exit gets its own block: `u16 x = l_newblk(L, BF_EXIT); l_cbr(L, c, x, next); l_at(L, x); l_exit(L, pc, EK_COND);`. Every block ends in exactly one terminator; a lifter ends a block only at the last instruction of its G block. If the lifters leave the block open, the core adds the fall through.
- time: irint charges a guest block's length at its `gblk` and refunds what an early exit didn't run (sec. 17); a time-observing node of insn k sees `end - (len - k)`. Lifters only give every node `L.gi` (the core does), see `irint.h`.

## SSA (`ssa.h`)

Braun et al. on lift: a read is the slot's current value across blocks (phis at merges and loop heads, `aux = SSA_PHI_HOME | slot`, trivial ones removed), the region entry's live-in loads go to a preheader that becomes block 0 (the G entry block gets a new id). Writes are stored before the block's terminator and before helpers, only the slots written since the last store, so the context is canonical at every block boundary (a `gblk` event exit needs nothing more, and out-of-SSA turns a homed phi into `ld_slot` of its slot). After a helper the block reads the context again. A branch into a block whose preds were all lifted fails the compile. Sets `P_SSA`; the call contract is in `ssa.h`.

## Testing

- `ngc_unit nir`: op rows, region former, text round trip, validator negatives, irint basics, `--cpu irint` against the interpreter on event boundaries (all four profiles).
- `ngc_unit jit_fuzz`: the differential fuzz (`tests/jit_fuzz.h`): interpreter vs lift + irint (`irint_noopt`, `irint`, `irint_interp`, `irint_full`) over every op and over straight-line sequences; it also checks that it catches a wrong lifter. Module tests (`tests/jit_<module>_test.cpp`, `UNIT_TEST(jit_<module>, ...)`) call `fz_op` / `fz_seq` on their ops with a `tweak` hook for edge values.
- `ctest -L irint`: every `hw_*` test again under `--cpu irint`, and `ngc_unit --cpu irint` (the whole unit runner, `cpu_core` included, on the irint core).
- `ctest -L jit`: those, `jit_fuzz` (`ngc_unit nir jit_fuzz jit_int jit_brls jit_ssa`) and `hb_*_irint`, every homebrew frame-CRC test on `--cpu irint` (inline, native builds only).
- The code cache's `inval` / `flush` hooks only count: the entry check re-reads the words, and libogc flash-invalidates the icache (HID0[ICFI]) many times a frame. `irint_cache_drop` is the real flush (ctrack's blacklisted seeds).
