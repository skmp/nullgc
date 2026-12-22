# nullGC dynarec: merged design ("nir")

Status: accepted design, revision 3. Revision 2 went through the owner-fidelity and feasibility reviews (review log in sec. 28); revision 3 records the owner decisions on sec. 25 (D1 accepted, D2-D15 accepted as recommended, D16 replaced by the block-boundary event rule of sec. 17) and what P0 landed in the tree (sec. 23.1). Section numbers 7 and 11 are intentionally unused.

## Executive summary (one page)

**What it is.** "nir" is one IR for the Gekko dynarec: guest, mid and host ops all use the same 16-byte node. SSA is optional per pass. One register allocator (NRA v2, the owner's hex-emu backward allocator with its known defects fixed) serves x86-64, A32 (MiSTer, primary) and ppc64 (PS3). There are two pipelines, and both are plain `constexpr` arrays of passes:

```
                gekko_ops.def --constexpr--> gisa decoder + op_desc (def/use, flags, mem, vclass)
                                  |
                    region former -> G-IR (1 node / Gekko insn, def/use derived from op_desc + raw word)
                                  |  G passes (all profiles): SOM idioms, dead-flag elim,
                                  |  const-track seeded with runtime values (r2, r13, so==0) + entry guards
             +--------------------+---------------------+
   FULL (tier 2, x86-64 / A32)                  LIGHT (tier 1 everywhere; the ONLY pipeline on PS3)
   lift -> Braun SSA -> M passes                  virtualizer: bind guest slots -> host homes
   (SCCP, memclass, hptr, GVN, guards,           per op: COPY (pre-coloured, skips select/RA)
    strength, fpfacts, DCE)                              FPFIX / RCFIX / CAFIX / MEM
   out-of-SSA: every cross-block value                   LOWER -> slot-mode lift (no SSA)
    becomes a name; name pinning
             +--------------------+---------------------+
          legalize -> select -> cold regions -> flag fusion -> H-IR
          -> NRA v2 (per block, backward; on PS3 only over LOWER temps) -> peephole
          -> [PS3, hot regions only: list scheduler] -> layout -> emit -> TCB
```

**Key choices**
- **Guest IR is materialized.** That gives the PS3 virtualizer its input and lets every profile share dead-flag elimination.
- **Cross-block values are always names.** Out-of-SSA turns every value that crosses a block into a guest or synthetic slot. Name pinning (the owner's "pass 3") puts hot names in callee-saved registers. Unpinned names spill at the def and fill once per using block (the owner's "pass 1"). NRA itself stays strictly per-block.
- **Events at guest block boundaries, charged per block.** Scheduler events and interrupts are delivered only between guest basic blocks: after any branch (taken or not), after `sc`/`rfi`/`isync` and the other block-enders the decoder flags, after an exception, or after 64 instructions. The interpreter follows the same rule (owner decision, sec. 17), so there are no exact variants and no interpreter tails. Every block head carries a downcount check and is a sync site with a state map. Exits refund cycles they did not execute. `mftb`/DEC reads stay exact mid-block.
- **Fastmem fault path.** A site table plus `si_addr` identify the access exactly. One generic save-all stub does the slow access, then makes a precise exit at pc+4 and retires the block for recompile. It never touches the downcount.
- **Mode tag with a per-block relevance mask.** A GQR or FP-mode change recompiles only the blocks that depend on it.
- **PS3 is genuinely lighter.** It has no SSA. V_COPY words are pre-coloured and bypass select and RA. The scheduler runs only on hot regions. It still gets runtime-value seeding and hoisted entry guards (owner decisions).
- **FP follows `cpu_ops_fp.cpp`, not the host ISA.** Single multiplies round frC (`fp_round_c`). Single results write both lanes. Sticky FPSCR bits are harvested from host cumulative flags. Nothing single-precision is copy-encoded blindly on the PPU.

**Owner decisions** (sec. 25): D1 accepted (4 GB window on x64, 1 GB with `bic` on A32, instead of 512 MB). D2-D15 accepted as recommended. D16 (exact variants vs interpreter tails) is void: the owner replaced per-instruction event exactness with the block-boundary rule, implemented in the interpreter in P0.

**Not prototyped yet:** the IR, NRA v2, state maps and the A32 instruction counts. Prototyped: the constexpr decoder, the encoders (41/41 match llvm-mc), the `mfcr` trick and the CR-flag hazard (`rev_tf/cr.S`).

---

This document merges two independent designs:
- **[A]**, a MiSTer-first design: compile cost and host instruction counts on the Cortex-A9.
- **[B]**, an architecture-first design: one IR, pipelines as data, testability.

For each point the stronger choice is taken, with the reason in a line or two. Where both choices are defensible, the alternative is listed in sec. 25, "Open decisions".

The owner's PS3 note ("guest -> guest IR -> virtualizer & lightweight opt passes -> host IR -> host bin") is treated as a first-class pipeline. It is also reused as the cheap tier-1 compiler on every host.

**Citation keys** (research reports):

| key | report |
|---|---|
| [HX] | hex-emu RA deep dive |
| [FEX] | FEX upstream |
| [NDC] | nullDC v1 / svn |
| [RC] | nullDCe / reicast / PPC host ports |
| [DEC] | nulldc3 decoders and the constexpr prototype |
| [EM] | xbyak and emitters |
| [IF] | nullGC interface and hazards |

`[A sec. n]` and `[B sec. n]` point to the source designs.

Prototypes backing specific claims were built during the design review (outside the tree; the decoder became gisa in P0):
- `cxdec/`: constexpr Gekko decoder (masks and keys identical to ovh for 222 ops, 20 M-word fuzz with 0 mismatches, a GCC 7 variant).
- `emit_proto/`: x64, A32 and ppc64 encoders, 41 of 41 rows matching llvm-mc.
- `proto/optable_constexpr.cpp` and `proto/dual_semantics.cpp`.
- `ctxofs.cpp`: real `gc_context` offsets.
- `crmagic.c`: mfcr multiply trick verified for all 16 nibbles.
- `cr.S` (reviewer's prototype, qemu-arm): demonstrates the N/V hazard behind the sec. 10.4 materialization rules.

The IR, NRA v2, state maps and the A32 instruction counts quoted below have **not** been prototyped yet.

---

## 0. What is special about this design (summary)

1. **One 16-byte node format for guest, mid and host ops.** The *level* belongs to the op, not to the container. Operands are *names* (non-SSA guest slots), *values* (SSA) or *host registers*, so SSA is optional per pass [A sec. 4, B sec. 2].
2. **Guest IR is a real, materialized level.** It holds one node per Gekko instruction. Exact def/use is *derived* on demand from the decoder table and the raw word, never stored (sec. 3.2). Dead-flag elimination runs on it once, for every profile. The PS3 virtualizer consumes it directly. SSA is rebuilt on lifting with Braun et al.: free inside a trace, phis across loop regions.
3. **Pipelines are data.** A profile is a `constexpr` array of passes. The *light* pipeline (the PS3 shape) is a strict subset of the *full* one and serves as tier 1 everywhere. The *full* pipeline is tier 2 on x86-64 and A32.
4. **NRA v2.** This is the owner's hex-emu backward per-block allocator with every known weakness fixed:
   - Belady victim choice, rematerialization and spill-to-home;
   - unit-mask banks (A32 S/D/Q aliasing, ppc CR fields);
   - operand constraints taken from the host-op rows;
   - **state maps** at sync sites;
   - a validator.

   Out-of-SSA turns every cross-block value into a name, which stands in for the owner's "pass 1" (spill globals). Region-level name pinning finishes the owner's unwritten "pass 3".
5. **Same event timing as the interpreter.** Both deliver events only at guest block boundaries (sec. 17); the JIT reproduces it with per-block charging and exit refunds. That makes a lockstep differential harness, the `hw_*` tests and the `hb_*` frame CRCs usable on the JIT unchanged.
6. **Fastmem faults need no instruction decoding, no per-register stub matrix and no code patching.** The site side table plus `si_addr` give the access exactly. One generic save-all slow-path stub performs the access and makes a precise exit at pc+4 through the site's state map, and the block is retired for recompile.
7. **One PPC field-spec text format feeds three things:** the Gekko decoder, the disassembler and the ppc64 host encoder. The virtualizer's copy-through re-encoding falls out of this.

---

## 1. Goals, non-goals, budgets

**Goals**
- Full speed on MiSTer (Cortex-A9 at about 800 MHz, about 12 usable GPRs, VFPv3-D32 plus NEON, **no hardware divide, no VFP FMA**). The CPU thread gets one core; GX and T&L get the other.
- Guest-visible behaviour identical to `gekko_int.cpp`, including event timing [IF C3].
- One IR and one register allocator for x86-64 (dev), A32 (primary) and ppc64 BE (PS3, light only). wasm and AOT/Ghidra must fit with no change to the IR core.
- Fresh MIT code in drk 2006 style. Shared headers are C++17 and GCC-7-safe, because the PS3 toolchain is `ppu-g++` 7.2 [DEC sec. 4.4].
- No heap allocation in the compile path, no globals, and a reentrant `jit_ctx` [NDC sec. 15.1]. That keeps a plat.h worker-thread compile possible later.

**Non-goals for v1**
- MMU and BAT translation. Blocks are still keyed by MSR.IR/DR.
- Multi-core guest.
- A global graph or interval allocator [HX sec. 3.4].
- Polymorphic IC chains, which were measured as counterproductive [NDC sec. 10].
- Superblocks on a non-SSA IR [NDC sec. 5].
- f32 lane storage or NEON paired-single math in accurate mode [IF sec. 3.7]. This may come later as an opt-in inaccurate mode.

**Budgets** (targets to measure)

| | A9 light / tier 1 | A9 full / tier 2 | PPU (PS3, light only, single tier) |
|---|---|---|---|
| compile cycles per guest instruction | <= 3 k | <= 15 k | <= 2 k without the scheduler; <= 4 k when the scheduler runs (hot regions only) |
| region cap | 64 instructions, 1 trace | 255 instructions, <= 16 blocks | 64 instructions, 1 trace (128 is a tunable, raised only if measurements show exit and link overhead dominates) |
| IR working set | <= 16 KB (L1D) | <= 64 KB (L2); scratch arena 512 KB fixed, reset per compile | <= 16 KB (PPU L1D is 32 KB) |
| host code per int/ls guest instruction | about 3.5 A32 | about 2.0 A32 | about 1.3 PPU words (most ops are V_COPY) |

**Why PS3 is cheaper than A9 light.** Compared with tier 1 on the A9, the PS3 path:
- has no SSA and no lift for V_COPY, V_FPFIX, V_RCFIX, V_CAFIX and V_MEM ops;
- runs select and NRA only over V_LOWER temporaries;
- has a fixed global pin map, so it needs no pinning pass;
- makes the list scheduler opt-in for hot regions (sec. 19).

---

## 2. Pipelines

```
 gekko_ops.def (constexpr gisa) - decode + op_desc (use/def, flags, mem info, recipe, vclass)
        |
 region former -> G-IR  (one node per Gekko insn, aux = raw word; def/use derived from op_desc + aux)
        |  G passes (ALL profiles): idiom/SOM marks, dead-flag elim (CR bits, CA, OV, SO),
        |  const-track seeded by metadata (mtag + r2/r13/so==0 preconditions) -> entry guards
        +-----------------------------------------------+
 FULL (tier 2: x86-64, A32; AOT)                         LIGHT (tier 1 everywhere; ONLY tier on PS3)
  lift + Braun SSA, fold-on-emit, metadata seed          virtualizer: bind slots -> host locations
  M passes: SCCP+known-bits, memclass, hptr CSE,           per-op vclass: COPY / FPFIX / RCFIX / CAFIX / MEM / LOWER
   GP inline / const-MMIO, GVN-lite, guards,             COPY: pre-coloured host words, skip select + RA
   strength-red, fpfacts, BTP, DCE                       LOWER ops lifted in *slot mode* (no SSA)
  exit-tail merge, out-of-SSA: every cross-block         light: entry guards, guard reuse (PS3), cmp/bc fusion
   value -> name; name pinning                            pins = virtualizer map
        +--------------+--------------------------------+
   legalize -> select (per-target tables, shared; COPY nodes pass through) -> cold regions -> flag fusion
   -> H-IR -> NRA v2 (per block, backward) -> peephole (+A32 predication) -> [PS3, hot only: list scheduler]
   -> layout (sizes, relax, pools) -> emit (+sites, state maps, exit records, relocs, pc map) -> TCB
```

**Choice: guest IR is materialized [B], not fused into the builder [A].**
- The owner's PS3 shape needs a guest-IR level for the virtualizer to consume.
- Dead-flag elimination on guest def/use is shared by every profile.
- The extra cost is one linear pass of 16-byte nodes, roughly one per guest instruction.
- [A]'s fused lift is kept as an option (sec. 25 D6).

### 2.1 Profiles are data

```c++
struct pass { const char* name; void (*run)(nfn&, const jit_profile&); u32 needs, gives, kills; };  // P_SSA P_CFG P_USES P_KILL P_RA P_LAYOUT
struct jit_profile { u8 max_insns, max_blocks; bool loops, merges; u8 acc; const pass* pipe; u8 npipe; };
constexpr jit_profile kLight = {64, 1,  false, false, ACC_B, light_pipe, ...};
constexpr jit_profile kFull  = {255,16, true,  true,  ACC_B, full_pipe,  ...};
constexpr jit_profile kPS3   = {64, 1,  false, false, ACC_B, ps3_pipe,   ...};   // + guard reuse; list sched gated on hotness
// ps3_pipe = { g_som, g_deadflags, g_consttrack(seeded), g_guards, virtualize, lower_slotmode,
//              select(LOWER only), cold, fuse_cmpbc, nra(LOWER temps), peephole, [sched if hot], layout, emit }
```

- The pass manager checks `needs` against the current property set. Validator, dump (`NGC_JIT_DUMP=pass,...`) and translation validation (sec. 21) hook between any two passes [B sec. 0, FEX sec. 3.3].
- Adding a target or an AOT pipeline means writing a new array.

### 2.2 Tiering [A sec. 3.2]
- **Tier 0:** the interpreter. Used for interp-fallback ops. It is never needed for event tails, because events wait for the end of the block (sec. 17).
- **Tier 1:** light. Compiled on first dispatch. A tier-1 entry carries a 4-instruction hotness countdown. The counters live in a separate data array indexed by block id, never in TCB code lines, because on x86 a data store near executing code causes an SMC machine clear.
- **Tier 2:** full. Compiled when the countdown expires. Regions are seeded from loop headers that tier 1 saw through back-links.
- **Rationale:** compile latency on the A9 is the real risk (level loads), and the light front end is cheap. The pass-array design makes tiering a configuration choice.
- On x86-64 dev builds the default can be full-only, for simpler debugging (sec. 25 D7).

---

## 3. IR data structures

### 3.1 Operand word

```c++
typedef u32 opnd;                      // kind:3 | flags | idx
enum opk : u32 { K_NONE, K_VAL, K_SLOT, K_IMM, K_POOL, K_BLK, K_HREG, K_EXT };
// K_VAL : [15:0] node id, [16] result# (0/1), [17] KILL (last use; RA pre-scan) [FEX sec. 1.2], [18] WEAK (state-map use)
// K_SLOT: [8:0] name: guest slot or synthetic region slot (out-of-SSA names, loop counters) -- non-SSA.
//         Appears only as a USE operand or as the target of st_slot; never as a def (see "Definitions" below)
// K_IMM : [28:0] signed immediate (wider / f64 -> K_POOL)
// K_POOL: index into u64 pool: wide imms, f64 consts, variadic lists (phi, call args, smap)
// K_BLK : block id ; K_HREG: PhysicalRegister byte {class:3|reg:5} [HX sec. 2] ; K_EXT: helper/stub id
```

### 3.2 Node

```c++
struct irn {                            // 16 bytes, static_assert'd (no lying sizes [NDC sec. 15.3])
	u16 op;                             // level = kOps[op].lvl (G / M / H range)
	u8  ty;                             // type of result 0 (result 1 type from the op table)
	u8  fl;                             // NF_DEAD NF_COLD NF_SITE NF_SYNC NF_FUSED NF_NOFLAGS...
	opnd a[3];                          // variadic ops put a K_POOL list in a[2]
};
static_assert(sizeof(irn) == 16, "irn");
```

**Choice: inline operands and "node id is the SSA value" [A], over [B]'s separate operand array and `nval` table.**
- Per node it costs 28 B including side arrays, against roughly 44 B for [B].
- One fewer indirection per operand, and node ids are dense.
- A ~500-node region (128 instructions) stays in A9 L1D.

**Multi-def.** At most **2 results** per node, selected by `K_VAL.result#`. Examples:
- `addc` -> (value, CA)
- `lwzu` -> (value, EA)
- `smull` -> (lo, hi)
- `adde` -> (value, CA)

OE forms lift as the op plus a separate `ovf` node. [B]'s 3-def allowance was only needed for `addco`, which is rare. This is multi-def designed in from day one, not FEX's bolted-on `Out*` sources [FEX sec. 1.1].

**Definitions: one convention for every level and both SSA modes.** A node defines only its own values (result 0/1). There is no def field, and `K_SLOT` is never a def. The rules per level:
- **G level.** `a[]` is unused. Def and use sets are *derived*, never stored: `g_uses(n)` and `g_defs(n)` iterate `op_desc.opr[]` (roles `!`/`+`) plus implicit effects, decoded from `aux` (the raw word). Ops with many effects therefore cost nothing extra:
  - `stwux` uses rS, rA and rB and defines rA;
  - `addeo.` uses rA, rB, CA and SO and defines rD, CA, OV, SO and CR0.

  Dead-flag elimination writes its result into `fl` (NF_NOFLAGS sub-bits) and a per-node u64 kill mask in the side arena.
- **M and H levels, SSA mode.** Results are node values, and guest state is written by explicit `st_slot S,%v` nodes at exits and sync points (sec. 6.4).
- **Slot mode** (PS3 V_LOWER, sec. 6.4). It is identical, except that every guest write is an immediate `st_slot S,%v` after the producing node, and reads are `K_SLOT` uses. The 2-result limit therefore applies unchanged in both modes.

### 3.3 Region arena (structure of arrays, one per compile)

```c++
struct nfn {                            // "function" = one region
	const target* tgt; u32 props;       // P_SSA, P_CFG, P_USES, P_KILL, P_RA, P_LAYOUT
	irn* n;        u16 nn;              // append-only, dense ids
	u16* nuses;                         // DCE, single-use folding (FEX keeps NumUses only)
	u16* gidx;                          // guest insn index -> pc, cycles, sites
	u32* aux;                           // per-node payload: raw guest word, cond, memsz|sign|rev, helper id, site id
	u8 (*hreg)[2];                      // host level: register per result (needed by smaps/emit)
	u16* ann;                           // annotation index (0 = none)
	u64* pool; vec<nann> anns;
	irb* b; u16 nb; u16* seq;           // program order, sliced per block
	rgn_info rgn;                       // pc0, mode tag, preconditions, exits
};
struct irb { u16 seq_beg, seq_len, pred_ofs, npred; u16 succ[2]; u32 gpc; u8 depth, fl; u16 ann; };
```

- **No linked lists.** Program order is a separate `seq` vector [A, B agree; FEX's 12 bytes of links per node is avoided].
- Reverse iteration is a reversed slice walk, which the backward RA needs.
- **Insertion is a streaming rewrite.** A pass reads `seq` and writes `seq'`, appending new nodes. Dead nodes stay in the arena as garbage until the per-compile reset.
- Edits that only change an op or an operand happen in place.

### 3.4 Types, slots

```c++
enum ir_ty : u8 { T_NONE, T_I1, T_I8, T_I16, T_I32, T_I64, T_F32, T_F64, T_V2F64, T_CR4, T_PTR };
enum gslot : u16 { S_GPR=0/*32*/, S_PS0=32/*32*/, S_PS1=64/*32*/, S_CR=96/*8*/, S_CA=104, S_OV, S_SO,
                   S_LR, S_CTR, S_FPSCR, S_GQR=110/*8*/, S_MSR=118, S_HID2, S_XERBC, S_GUEST_END,
                   S_SYN0=256 };        // synthetic region names
struct slot_info { s16 ofs; u8 ty, fl; };   // from CTX_OFS(); fl: SL_RO (changes only via block-ending ops)
```

- `T_CR4` is a CR-field nibble (lt, gt, eq, so). Keeping it as a distinct type lets lowering choose where it lives: host flags, a host CR field, or a GPR nibble.
- **FPRs are split into lanes at guest and mid level [A], not `T_F64X2` values [B].** There are 64 f64 slots, `ps0[i]` and `ps1[i]`.
  - Scalar code never touches ps1, and dead-lane elimination comes for free.
  - Single-precision scalar ops write the same SSA value to both lanes [IF sec. 1.10].
  - On A32 a lane is one D register, matching the owner's "armhf = 2 D regs" rule.
  - At host level, x86 and ppc may fuse the two lanes of a pair into one `T_V2F64` op (`addpd`) through a peephole.
  - A32 gets a *pair hint* so that `psq_l` and `lfd`-pairs can use adjacent D registers (`vld1 {d2n,d2n+1}`) [B sec. 6.1].
  - [B]'s whole-pair representation is sec. 25 D8.
- At the context boundary, `st_slot` lowers to the representation fixed by [IF C2]:
  - CR is a byte per bit; the LE field word is `lt|gt<<8|eq<<16|so<<24`.
  - XER is split into bytes.
  - FPR lanes are raw f64 in host lane order.

### 3.5 Annotations (optional; every pass stays correct without them)

```c++
struct nann { u32 kz, ko;              // known-zero / known-one bits
              u32 lo, hi;              // unsigned range (address folding, hptr legality)
              u8 ac;                   // AC_UNK AC_RAM AC_STACK AC_SDA AC_GP AC_MMIO AC_LC
              u8 ffl;                  // FA_SINGLE (exactly f32-representable), FA_NONAN, FA_NODENORM
              u16 home; };             // slot the value came from / goes to (out-of-SSA + RA hint)
```

Block and region annotations hold hotness (from tier-1 counters), loop depth, the precondition set and the mode tag.

### 3.6 Text form, parser, validator [B sec. 2.6, A sec. 4.4]

```
rgn 80003100 mtag=0013 pre{ r13==80421f00 }
b0 @80003100:
  %1:i32  = ld32 %0, #8                  !site0 gi=0 {ac=STACK}
  %2:i32  = add %1, #1                   gi=1
  %3:cr4  = cmp4s %2, #10, so=#0         gi=2
  cbr %3.lt -> b0, b1                    gi=3
host:
  %22:i32{r4} = a32.add_ri %15{r5}^, #16 ; ^ = kill
```

- The text round-trips. The parser is a test-only TU of about 300 lines and loads `tests/jit/ir/*.ir` fixtures.
- **Validator** (assert builds, after every pass when `NGC_JIT_VALIDATE=1`) checks:
  - operand kinds legal for the level;
  - arity and classes per op row;
  - with `P_SSA`: defs dominate uses, phis at the block head with arity equal to the predecessor count;
  - no `K_SLOT` operand in a def position, and a G node's derived def/use set agrees with `op_desc`;
  - after out-of-SSA (and always in the light profile): **no `K_VAL` operand references a node in another block** (sec. 10.1);
  - `nuses` consistency;
  - exactly one terminator per block.

  After RA it also runs the unit simulator in sec. 12.8.

---

## 4. Op definitions: the single source of truth

There are three kinds of X-macro `.def` files, built with plain constexpr aggregate initializers. That is GCC-7-safe: no consteval parsing, no `continue` in constexpr loops, no `string_view` literals [DEC sec. 4.4]. One `.def` macro expands to:
- the enum;
- `constexpr op_info kOps[]`;
- the builder helpers;
- the name strings.

This is reicast's 5-mode `shil_canonical.h` trick, done in C++ [RC sec. 1.2].

```c++
// nir_ops.def  (guest-pseudo + mid)
OP(add,    L_M,  "i32 i32 > i32",       OF_PURE|OF_COMM,         ev_add,   FI_NONE)
OP(addc,   L_M,  "i32 i32 > i32 i1",    OF_PURE|OF_COMM,         ev_addc,  FI_W(CA))
OP(ld32,   L_M,  "i32 > i32",           OF_MEMR|OF_TRAP|OF_SITE, nullptr,  FI_NONE)
OP(interp, L_GM, "imm >",               OF_CALL|OF_SYNC|OF_TIME, nullptr,  FI_ALL)
// a32_ops.def  (host rows: RA constraints + layout size + emitter in ONE row)
HOP(a32_add_ri,  "r r i:modimm > r", 4, HF_NONE,      e_dp_imm<DP_ADD>)
HOP(a32_adds_rr, "r r r > r",        4, HF_SETF,      e_dp_reg<DP_ADD,1>)
HOP(a32_ldr_neg, "r r > r",          4, HF_SITE,      e_ldst_reg<L,W,NEG>)
HOP(a32_call,    "x > r0",           8, HF_CALL,      e_call_rec)
```

```c++
struct op_info  { const char* name; u8 lvl, na, nr, fl; u8 aty[3], rty[2]; u64 (*eval)(const u64*); flaginfo fi; };
struct hop_info { const char* name; u8 na, nr, maxsz; u16 hf; u8 cls[4], fixed[4]; s8 tied; u8 immk[4];
                  u32 clob[NBANK]; void (*emit)(asm_ctx&, const nfn&, u16 node); };
```

- **G ops are generated.** For every `gekko_ops.def` row there is a G op. `aux` holds the raw word. Its def/use set is derived from `op_desc.opr[]` (register fields with their roles, immediates) plus implicit effects (CR0 when Rc, CA, LR when LK, CTR, SO). Nothing is stored in `a[]` (sec. 3.2). The guest IR thus has exact def/use without any per-node storage [DEC sec. 3.6].
- **`eval`** is the canonical semantics. It serves three purposes:
  - constant folding;
  - the IR interpreter (`tgt_irint`, the test oracle in sec. 21);
  - a call-lowering fallback, so a fresh backend can run any M op as a call to its evaluator from day one [RC sec. 1.2].
- **`flaginfo`** is FEX's `{Read, Write, Replacement, ReplacementNoWrite}` over a u64 of 32 CR bits plus CA, OV and SO [FEX sec. 3.1].
- **Immediate-legality predicates** (`modimm`, `~`/`-` complements, `imm12`, `s8/s32`, `s16/u16`, rlwinm mask) are constexpr. One copy is shared by select, layout and emit, so lowering can never produce an unencodable form [EM sec. 0.1].
- **Generic host pseudo-ops** are implemented by every target: `h_fill`, `h_spill`, `h_copy`, `h_remat`, `h_ldctx`, `h_stctx`, `h_call`, `h_exit`, `h_site`, `h_pool`, `h_cold_begin`. NRA and the peephole touch only these plus row metadata, so they stay target-independent [B sec. 2.5].

No Python is needed for the IR. `ovh.py` survives only as a fuzz cross-check until gisa replaces it.

---

## 5. Op set sketch (Gekko)

**G level.** About 222 generated ops, `g_addx`, `g_rlwinmx`, `g_lwzu`, `g_psq_l`, `g_bcx`..., plus pseudo-ops:
- `g_som(kind)`: a recognised idiom spanning N instructions [NDC sec. 5]. Examples: `lis+addi/ori`, `addc/adde` chains, `mtctr;bctr`, idle and poll loops, `bl` to known memcpy/memset.
- `g_end`.

**M level** (about 130 ops):

| group | ops |
|---|---|
| values | `const copy phi ld_slot st_slot ldctx stctx select` |
| int | `add sub neg and or xor andc orc nand nor eqv not mul mulhs mulhu divs divu` (PPC-defined x/0 and INT_MIN/-1 baked into `eval` [IF sec. 3.4]), `clz sext8 sext16 rotl rotlmask(sh,mb,me) ubfx bfi` |
| carry/ovf | `addc adde subfc subfe addme addze` (CA as an explicit i1 value), `sar_ca`, `ovf` |
| shifts | `slw srw sraw` with **6-bit count** semantics (32..63 give 0 or sign fill) |
| CR | `cmp4s cmp4u fcmp4u fcmp4o -> cr4`, `crbit cr4,k -> i1`, `crset`, `cr4_make`, `crpack` (mfcr), `crunpack` |
| memory | `ld{8,16,32}{z,s} ld64 st{8,16,32,64} ldbr stbr dcbz gp_append mmio_rd mmio_wr lcache_*`; each memory op carries a site id |
| FP | `fadd fsub fmul fdiv fmadd{fused,c_round25} rnd_s fneg fabs fnabs fsel fctiw fctiwz lfs_cvt stfs_cvt fres frsqrte quant_ld quant_st(type,scale) fpscr_*` |
| control | `br cbr exit.{fixed,cond,ind,ret,call,csc,exc,precond} guard` |
| runtime | `call interp time(gi) dcchk sync(smap)` |

- `lfs_cvt` and `stfs_cvt` are exact bit slicing and never use host conversion [IF sec. 3.7].
- `fres` and `frsqrte` use the Gekko tables.

**H level.** About 60 x64 forms, about 80 A32 forms, and the PPC subset generated from spec rows [EM sec. 1]. Examples:
- `a32.ldr_neg` = `ldr rt,[rn,-rm]`, `e7180001`, verified with llvm-mc;
- `x64.mov_rm32` with SIB/disp shapes;
- `p64.raw(word)`, which carries V_COPY re-encodings.

---

## 6. Front end

### 6.1 Decoder: gisa [DEC sec. 3], used by both designs
- **Source.** `gekko_ops.def` lines such as `X(lwzu,"lwzu","100001 rD rA+ d",F_LOAD)`.
  - Typed fields: `rX`, `fX`, `crfX`, `crbX`, `i`.
  - Role suffixes: `!` = write only, `+` = read and write.
- **Derived at compile time:**
  - mask and key, with overlap detection as a compile error;
  - `opr[]` holding bit position, class and role;
  - Rc, OE and LK flags;
  - read and write masks;
  - typed `fld<G,K>(op)`. Asking for a field the op lacks is a compile error.
- **Tree.** drk's 2006 ohv "longest common run" split with replication (maxbits 10). It has ovh's shape and speed, with an 8384 B lut against ovh's 10368 B.
- **Dual mode.**
  - gcc >=10 or clang: the tree is built at compile time.
  - ppu-g++ 7.2: the same constexpr function runs at startup (87 us). The compile-time build did not finish in 110 s.
- **Columns to add, in this order:**
  1. access size, sign, byte-reverse and update form;
  2. implicit effects: CTR from BO, LR, SO for Rc, FPSCR.RN, GQR;
  3. `F_ENDBLK`, `F_TRAP`, `F_TIME`;
  4. the typed lift recipe;
  5. `vclass` (PS3).

  Unit and latency columns come only when a cost model consumes them [DEC sec. 2].
- **One descriptor, many consumers:** interpreter dispatch, G-IR generation, lifter, disassembler (generated from metadata), analyser, virtualizer and ppc64 encoder. This also retires rec_v1's parallel `dyna_opcode_*` set.

### 6.2 Region formation
- **Light.** A single trace. Follow fall-through; a not-taken `bc` becomes a side exit. Stop at an unconditional branch, an `F_ENDBLK` op, or 64 instructions.
- **Full.** Worklist over direct targets within the caps (255 instructions, 16 blocks).
  - A back edge to an in-region block becomes a loop. A preheader is added, so `bdnz` loops get real phis [FEX sec. 7 "loop-level units"].
  - `bl` ends the region with exit kind CALL.
  - Seeds come from tier-1 back-edge profiles.
- **Block-ending (`F_ENDBLK`) ops** [IF C4]:
  - `mtmsr`, `rfi`, `sc`, `isync`;
  - `mtspr` of HID0, HID2, GQR0-7, WPAR, DMAL, DEC, TBL/TBU (exactly `gisa::mtspr_ends`). The HID0 helper flushes **all** blocks (`jit_flush_all`) when the written value has ICFI set, because `ICFlashInvalidate` after CPU-written code must drop stale translations. Since P0 the interpreter's `mtspr HID0` calls `cpu_code_flush()` on ICFI too (sec. 23.1);
  - `mtfsf*`/`mtfsb*`;
  - `icbi`;
  - a taken `tw`/`twi`.
- Rare ops lower to `interp` and **do not** end the block unless they can write PC or mode. That is nullDC's "fallbacks need no exit check" invariant [NDC sec. 8].
- **Exit kinds** [NDC sec. 5]: FIXED, COND, FIXED_CALL, DYNAMIC, DYNAMIC_CALL, RET, CSC, EXC, PRECOND.

### 6.3 G-level passes (shared by all profiles) [B sec. 4.2]
1. **SOM marks.** The lifter may consume them.
2. **Dead-flag elimination.**
   - Backward over the region CFG with a u64 live set (32 CR bits plus CA, OV, SO) and a small fixpoint.
   - Sets per-node `NF_NOFLAGS` sub-bits, for example dropping the Rc, CA or OV update.
   - Uses FEX-style replacements: `addc` with dead CA becomes `add`; a compare with an unused result becomes a no-write form.
   - Running at G level means PS3 gets it for free.
3. **Const-track, seeded with runtime values.** A cheap forward constant tracker over slots (`lis/addi/ori`, `li`).
   - At region entry it is seeded from the mode tag and from the runtime-value preconditions of sec. 8: `r2`/`r13` as constants, `xer.so==0`, and (full only) the r1 range.
   - The light profile uses it for MMIO and GP detection, SDA-relative constant addresses, constant shift counts, and folding `cr0.so` to 0. That last fold removes the SO read from every PS3 V_RCFIX `cmpwi`.
4. **Entry guards** (all profiles). Each seeded fact the region actually used becomes a `guard` at region entry (sec. 8). The light and PS3 pipelines emit them too: a few compares at entry, with the same "interpreter at the region pc, recompile without the fact after N failures" recovery.

### 6.4 Lifter: three tiers [DEC sec. 1.4] plus Braun SSA [A sec. 7.3, B sec. 4.3]
Each instruction is handled by the first that applies:
1. a hand lifter (branches, SPRs, `rlw*`, psq, CR ops);
2. a **typed recipe**, which covers about 60% of ops, through one generic engine: `{ir_op, dst, a, b, imm_mode, rc, oe, ca}`;
3. `interp(insn)`.

**Lifters are independent of the interpreter bodies on purpose.** Two implementations is what makes differential testing meaningful [B sec. 4.3]. nullDC's `#include`-the-interpreter trick and the templated dual-semantics prototype stay available as an op-by-op option [NDC sec. 3].

There is one side effect per builder call, because C++ operand evaluation order is unspecified [NDC sec. 3 caveat].

```c++
opnd rd_slot(blk b, gslot s) {          // Braun et al. readVariable
	if (cur[b][s]) return val(cur[b][s]);
	u16 v;
	if (b == ENTRY)         v = emit_pre(LD_SLOT, s);                 // live-in (or seeded metadata, sec. 8)
	else if (!sealed[b])    v = new_phi(b, s), add_incomplete(b, s, v);
	else if (npred(b) == 1) v = rd_slot(pred0(b), s);
	else                    v = new_phi(b, s), cur[b][s] = v, v = add_phi_ops(v);  // + trivial-phi removal
	return val(cur[b][s] = v);
}
void wr_slot(blk b, gslot s, opnd v) { cur[b][s] = id(v); dirty[b] |= bit(s); }
```

- **Light / trace mode.** Every block has one predecessor, so no phis are ever made. This is FEX's register cache for free [FEX sec. 2.2].
- **Slot mode** (the virtualizer's V_LOWER ops). The same lifter runs with `ssa=false`: `rd` returns a `K_SLOT` use, and `wr` immediately emits `st_slot S,%v` after the producing node (sec. 3.2: slots are never defs). Temporaries stay SSA but never cross an instruction. This is "optional SSA" in practice: same code, different operand kinds [B sec. 4.4].
- **Fold-on-emit:**
  - all operands constant -> `eval`;
  - algebraic identities;
  - a 32-entry constant ring per block [FEX sec. 1.3].
- **Exits.** For each slot with `cur[s] != livein[s]`, emit `st_slot s,cur[s]`. That is lazy writeback, which gives dead context-store elimination implicitly [NDC sec. 6].
- **Helper sites** (`call`/`interp`). Flush only the op's read set and reload its write set. Everything else is covered by the site's state map (sec. 12.5) [B]. For an unknown `interp` op, flush all.
- **Weak uses.** At every sync-capable site the builder appends a `sync` list: the current values of dirty slots, with `WEAK` set [A sec. 7.3].
  - Sync-capable sites include the downcount check at every block head and loop back edge (sec. 17).
  - Weak uses are **real liveness** for NRA. The value must have a defined location at the site.
  - They differ from strong uses only in eviction: a weak-only-live value is the preferred victim, and it is evicted by a writeback to its guest home right after its def, never by a stack slot (sec. 12.2).
  - NRA turns the locations into state maps (sec. 12.5).
- **Dead flags and sync sites.** Dead-flag elimination (sec. 6.3) uses ordinary continuation liveness. A flag that is dead in the continuation is therefore not in the smap, and it may be stale if an interrupt or exception is delivered at that site. Execution after the site is unaffected, because the flag is overwritten before any read. Only a handler that inspects the saved CR, XER or FPSCR could see a difference. This is the one deliberate relaxation of bit-exactness. `NGC_JIT_STRICTFLAGS=1` makes every event-capable sync site read all flags, for lockstep runs (D15).

---

## 8. Mode tag, metadata seeding, preconditions

**Choice: [B]'s mode tag including an interned GQR-config id, over [A]'s per-region GQR entry guards.**
- Mode-changing exits are never linked. Linked code therefore runs under the mode it was compiled for, at **zero runtime guard cost**.
- [A] would pay 3 A32 instructions per distinct GQR at every region entry.

Details:
- **Block key** = `(pc, mtag)`. `mtag` is a u16 in the context, recomputed by the `msr_write`, `mtspr` HID2/GQR and exception helpers. It contains:
  - MSR.FP, PR, IR, DR;
  - HID2.PSE, LSQE, LCE;
  - a u8 *quant-config id*: the 8 GQR values interned in a small table. If the table overflows, id 0 means "generic psq".
  - an FPSCR-enables bit: VE/ZE/OE/UE/XE and NI all zero. It is recomputed by `fpscr_write`, which is already block-ending.
- **Effect:** `fp_check`, `ps_check` and `psq_check`, GQR decoding, FP exception enables and locked-cache fastmem legality all become compile-time facts [IF C4, NDC sec. 5].
- **Relevance mask.** Without one, every block, including the ~95% with no FP or psq, would be keyed by the full mtag, and each new GQR configuration or lazy MSR.FP toggle would recompile everything. To avoid that, the compiler records `relmask`: the mtag bits the block's code actually consumed.
  - Examples: the quant id only if it contains `psq_*`; MSR.FP only if it contains FP ops; LCE only if a memory site was classified using it.
  - Lookup accepts a block when `((cur ^ hdr.mtag) & hdr.relmask) == 0`.
  - A direct link from S to T is allowed only when `T.relmask subset of S.relmask` and the two mtags agree on `T.relmask`. Under those conditions S's own entry check already guarantees T's assumptions. Otherwise the exit goes through the dispatcher lookup.
- **Runtime-value preconditions** cover stable but not mode-tagged values:
  - `r2`/`r13` (SDA bases) as constants;
  - `xer.so==0`, which makes `cr0.so` fold to 0;
  - in the full profile, "r1 in RAM with a +-64 KB margin", which enables 1-instruction stack accesses (sec. 15.2).

  They seed G-level const-track (sec. 6.3) in **every** profile and full-profile SCCP (M1). The facts a region used become `guard` nodes hoisted to region entry (owner decision: "preconditions hoisted to entry blocks"). Light and PS3 emit them as well (sec. 6.3 item 4).
- **Guard failure at entry** needs no state sync: jump to the interpreter at the region pc and bump a counter. After N failures, recompile without that speculation [A sec. 8].

## 9. Mid passes (full profile)

| # | pass | does | cost | light? |
|---|---|---|---|---|
| M1 | `sccp_kb` | SCCP with known bits and ranges, seeded by metadata. Folds through `eval`. Constant branches become `br`. | O(n+e) | seeded const-track at G (sec. 6.3) |
| M2 | `memclass` | `ac` per address: STACK (r1 provenance), SDA, RAM (known bits prove segment 0/8/C and in-RAM), GP (0xCC008000), MMIO (0xCC00xxxx), LC (0xE000xxxx with LCE in mtag) | O(n) | PS3 lite |
| M3 | `hptr` | per-region host-pointer CSE: `h = rbase - pa(base)` for bases with a range fact (sec. 15.2) [A] | O(n) | -- |
| M4 | `gvn` | dominator-scoped hash CSE of pure ops and `ld_slot`; conservative load forwarding | O(n) | -- |
| M5 | `guards` | hoist preconditions (sec. 8), FPSCR enables+NI==0 for the native-FP fast path | O(n) | entry guards from G const-track (sec. 6.3); PS3 also: memory-check guard reuse |
| M6 | `strength` | mul/div by constant (magic numbers; **A9 has no divide**); `rotlmask` -> `shl/shr/and/ubfx/bfi`; constant shift counts (removes x86 count fix-ups and PPU microcoded variable shifts) | O(n) | -- |
| M7 | `fpfacts` | forward `FA_SINGLE` (from lfs, psq_l, single ops, frsp, ps_*) and `FA_NONAN`; picks exact or fast fmadd/stfs/fctiw; proves `FA_SINGLE(c)` to drop `fp_round_c` on **every** single multiply (fmuls, fmadds family, ps_mul, ps_muls0/1, ps_madd family, ps_madds0/1) | O(n) | PS3: per-trace single bit per FPR lane in the virtualizer (sec. 19) |
| M8 | `btp` | branch-target promotion: `exit.ind` with a constant target becomes fixed or call [NDC sec. 6] | O(exits) | -- |
| M9 | `dce` | use-count DCE, respecting MEMW/CALL/TRAP/TIME; exit-writeback minimization | O(n) | yes |
| M10 | `loopctr` (opt) | the CTR of a `bdnz` loop becomes a pinned synthetic counter | O(n) | -- |

- Order is M1...M9. M1 and M9 may run again once if M6 changed anything; there is never a fixpoint loop (contrast nullDC's 10x rebuild [NDC sec. 6]).
- Total is about 10 linear sweeps over roughly 500 nodes.

## 10. Lowering (M -> H), shared by both profiles

### 10.1 Out-of-SSA and name pinning [B sec. 5.1, A sec. 12.2]
- **Exit-tail merge (first).** A successor block with one predecessor that is straight-line and ends in an `exit` (typically only `st_slot`s plus the exit) is merged into its predecessor as an *exit tail* after the branch. Its uses then become block-local. This keeps CR and flag values that are used only on exit paths out of the cross-block rule below, so CR bytes are still materialized only on the exit path.
- **Phi destruction.** A phi whose `home` is guest slot S, with all incoming values homed in S, *is* S (the common loop case). Otherwise it becomes a synthetic name. Parallel-copy cycles go through a scratch name.
- **Every other cross-block value becomes a name.** This is the single cross-block rule, and it is what replaces the owner's NRA "pass 1" (`SpillGlobals`). A non-phi value defined in block X and used in another block Y is handled like this:
  - it is renamed to its guest home if it has one and the home is not redefined on any path in between;
  - otherwise it gets a synthetic `S_SYN` name;
  - X gets `st_slot name,%v` right after the def, and each using block reads the name with `ld_slot`, at most once per block.

  Pinned names make those nodes trivial (the peephole deletes them). For unpinned names this *is* the owner's Pass 1: spill at the def, fill once per using block. The slot is a frame slot for synthetic names and the context home for guest names. **Afterwards NRA never sees a cross-block `K_VAL`**, and the validator (sec. 3.6) enforces that.
- **Name pinning.** This is the owner's unfinished NRA "pass 3" [HX sec. 6.5].
  - Weight each name by `uses x 4^loopdepth`.
  - Pin the top K into callee-saved units:
    - A32: <=6 GPRs (r4-r9) and <=8 lanes (d8-d15);
    - x64: <=5 GPRs;
    - PPU: the virtualizer map.
  - Reserve at least `maxpressure(block)+2` units for temporaries.
  - Rewrites follow the owner's SRA hazard rules (pre-write coalescing, read-alias) from `OptimizeStaticRegisters`, or FEX's simpler "no intervening access to the same register" check [HX sec. 4, FEX sec. 3.2].
  - Unpinned names live at their context home and are filled lazily.
- **Boundary invariant.** At every region boundary guest state is canonical in the context, except for the target's *boundary map*:
  - empty on x86 and A32;
  - the static map on PS3.

  Linking therefore needs no state reconciliation.

### 10.2 Legalize
- `i64` splits on A32. `ld64` becomes two word loads on 32-bit hosts, as `g_r64` does.
- `divs`/`divu` become `call div_helper` on the A9 unless M6 reduced them. On x86, `idiv` gets guards for /0 and INT_MIN/-1, because #DE would trap [IF sec. 3.4].
- Variable shifts:
  - A32 register shifts use the bottom byte, so emit `and t,n,#63` first; counts 32..63 then give 0 (LSL/LSR) or sign fill (ASR) natively.
  - x86 needs no explicit >=32 handling. Zero- or sign-extend the operand to 64 bits, then `shl`/`shr`/`sar r64,cl`. The hardware 6-bit count mask gives exact `slw`/`srw`/`sraw` (the `sraw` CA still comes from the shifted-out bits).

### 10.3 Select
- Per-target constexpr rows `{mop, predicate(operands, annotations), H-sequence emitter}`. The first match wins: nullDC-2008 row ordering, moved to compile time [NDC sec. 12].
- Patterns match only single-use operands.
- Immediates: `modimm` -> `~`/`-` alternatives (`mvn/bic/sub/cmn`) -> `movw(+movt)`. Literal pools only for f64 constants and patchable words [EM sec. 3.6].

### 10.4 CR, carry and flag fusion [NDC sec. 6, RC sec. 5.2, FEX sec. 2.3]
- `cbr(crbit(cmp4s(a,b),LT))` with a single-use compare becomes `cmp a,b; blt`. CR bytes are materialized only on exit paths that need them.
- **Two flag sources, two condition sets.** Using the wrong set is a correctness bug, not a missed optimization. The reviewer's `rev_tf/cr.S` shows all three failure modes on qemu-arm.

  | CR source | host flags | LT | GT | EQ |
  |---|---|---|---|---|
  | `cmp4s` (`cmpw`) | `cmp` (N, Z, V valid) | `lt` (N!=V) | `gt` | `eq` |
  | `cmp4u` (`cmplw`) | `cmp` | `lo` | `hi` | `eq` |
  | Rc=1 result vs 0 (`adds`, `subs`, `ands`, `orrs`...) | **only N and Z are meaningful.** V is overflow for `adds`/`subs` and stale for logical ops. | `mi` | `pl && ne` | `eq` |

  - On x86 the same rule applies: after `add` with OF set, an Rc-derived CR0 uses `js`/`jns` plus `jz`/`jnz`, never `jl`/`jg`.
  - Flag-fusion rows for Rc-derived CR0 use only mi/pl/eq/ne. GT needs two branches, or the `cmp rd,#0` is kept (it clears V).
  - SO comes from the slot only if cr0 is materialized. It folds to 0 under the `so==0` precondition.
- **A32 CR materialization:**
  - from `cmp4s`: `mov t,#0; orrlt t,t,#1; orrgt t,t,#0x100; orreq t,t,#0x10000; orr t,t,so,lsl#24; str t,[rbase,#cr]`;
  - from `cmp4u`: the same with `lo`/`hi`;
  - from Rc: `mov t,#0; orrmi t,t,#1; orrpl t,t,#0x100; biceq t,t,#0x100; orreq t,t,#0x10000; ...`.
- **`mfcr`:** the multiply trick (`x0x08040201 >>24 &0xF`), verified in `crmagic.c`. `mtcrf` uses a 16-entry LUT.
- **Carry.** ARM C after `subs` is NOT-borrow, which equals PPC CA:
  - `subfc` = `subs rd,b,a`;
  - `addc`/`adde` become `adds`/`adcs`.

  On x86, polarity is tracked symbolically and `cmc`/`setnc` is emitted only when CA is materialized (FEX `CFInverted`, reversed).

### 10.5 FP on A32: accuracy levels A (exact) / **B (default)** / C (fast) [A sec. 11.5]
> **Landing 1 ("B exact", as built).** The first landing of level B is bit exact with the interpreter instead of the plan below : each insn is lanes (pure M ops , the interpreter's `fp_lane` fast path w/ rn = 0 , each w/ a status word : FAIL or FI/FR/XX) and one commit (`fpx*`) that updates FPSCR in software (FI FR FPRF , XX sticky w/ FX) or , on FAIL , runs the interpreter for that insn on the flushed operands. No host flag harvest , no lazy FI/FR/FPRF , no `FA_SINGLE` analysis (deferred to landing 2). Compiled only under `MT_FP` and `MT_FPX0` (enables + NI == 0 **and rn == 0**) ; Rc = 1 , estimates , `fsel` , `mffs`/`mtfs*` , double `fdiv` , psq and a pc whose commit failed `FPX_MAXFAIL` times (`HINT_FPX`) stay interp. On A32 the fast paths are inline and every edge case is a cold tail (`s_evall` : all registers saved , the M op's eval , restored).
- **Single ops:** `vadd.f64`, then `vcvt.f32.f64` + `vcvt.f64.f32` (`rnd_s`). The result is written to both lane slots, matching `fp_store(D,1,v)`.
- **`fp_round_c` on every single multiply** (`#define FPCS` in `cpu_ops_fp.cpp`): `fmuls`, `fmadds`/`fmsubs`/`fnmadds`/`fnmsubs`, `ps_mul`, `ps_muls0/1`, the `ps_madd` family and `ps_madds0/1`. All of them see frC rounded to 25 bits unless M7 proves `FA_SINGLE(c)`. The lowering source of truth is `cpu_ops_fp.cpp`, not the host or PPC ISA manual.
- **`fmadds` / `ps_madd`** (VFPv3 has no FMA):
  - If `FA_SINGLE(a,c)`: the product is exact in f64 (24x24 <= 53 bits). Emit `vmul`, `vadd`, a 2Sum round-to-odd fix-up (about 6 ops, as `ps_fmadd_s` does), then `rnd_s`.
  - Otherwise: pre-round c to 25 bits (`fp_round_c`) first, as for every single multiply.
  - Double `fmadd`: helper (software fma).
- **`lfs`:** `ldr; vmov s,r; vcvt.f64.f32`, plus a 3-instruction integer SNaN test into a cold path. Level C drops the test.
- **`stfs`:** exact `vcvt.f32.f64` when `FA_SINGLE`; otherwise the bit-slice sequence.
- **NaN order.** PPC uses a, b, c order; SSE and VFP differ [IF sec. 3.6]. At level B, a result-NaN check (`vcmp d,d; vmrs; bvs cold`) sends NaNs to the interpreter's exact helper. It is skipped when all inputs are `FA_NONAN`. Level C skips it entirely.
- **FPSCR.**
  - VE/ZE/OE/UE/XE + NI == 0 is a mode fact (mtag bit, sec. 8). With any enable set, FP ops lower to the exact helpers.
  - **Sticky exception bits are harvested from the host's cumulative flags.** The NaN check catches neither ZX (`cpu_ops_fp.cpp` /0) nor OX, UX or XX, because those results are inf, denormal or merely inexact.
    - Clear the host cumulative flags (VFP FPSCR IOC/DZC/OFC/UFC/IXC; MXCSR on x86) at region entry.
    - Harvest them at every exit, helper call and `mffs`/`mcrfs` into the guest ZX/OX/UX/XX (plus FX when a bit goes 0->1).
    - IOC is used only as a "go to the exact helper" hint, because the VX* sub-bits need the operands.
    - UX depends on tininess detection: the interpreter's definition must agree with each host's (before or after rounding; not yet verified per host). The op fuzz checks this. On a mismatch, tiny results go to a cold exact check.
  - FI/FR/FPRF are per-op, non-sticky, and **deferred**: store `{last_op, operands}` to `ctx.fp_last` at exits, and let `mffs`/`mcrfs`/Rc=1 recompute lazily (FEX lazy-PF style) [IF sec. 3.5 iii]. Sticky bits never depend on `fp_last`.
- `fctiw`/`fctiwz` need saturation fix-ups (x86 `cvttsd2si` returns 0x80000000 for positive overflow too). The cold saturation path also sets VXCVI (and XX), as the interpreter does.
- `fres`/`frsqrte` use Gekko tables, never `rcpps`/`vrecpe`.
- The measured rules are in `docs/hw/FPU.md`. Two matter for native singles: ps1 of a scalar single is computed from the ps0 operands cut to 24 bits (the same bits as ps0 when they are singles already), and results below 2^-126 set the denormal mark (`ctx.fpden`). Native code can do the case of single operands with a normal or zero result and leave the rest to the handler, like the interpreter's fast path.
- **Host rounding mode** belongs to `fpscr_write`; JIT code assumes host RN == FPSCR.RN [IF C7]. VFP D registers only for f64; NEON is FTZ.

### 10.6 Cold regions [RC sec. 6.2]
All slow paths go into **cold regions** after the main body, reached by forward not-taken branches with a branch back to the join: explicit-check fallbacks, NaN paths, guard failures, FP fix-ups. This is the owner's nullDC4Wii "coldpath memops", made a generic lowering feature. PS3 depends on it.

### 10.7 Calls [A sec. 11.6]
`call` lowers to `bl stub_call; .word {fn:12, rem:8, gidx:8, fl:4}`. Here `rem` is the number of guest instructions charged by the current block's downcount check but not yet executed at this site, which is path-relative (sec. 17). `gidx` is used only for pc and diagnostics. The shared stub handles time sync, the call through a veneer, resync and the event check (sec. 17). Per site this is about 2 words, which matters for the A9's 32 KB I-cache. ABI arguments use fixed-register operands.

---

## 12. Register allocation: NRA v2 (base: owner's hex-emu `NewRegisterAllocator.cpp`)

### 12.1 Register description (constexpr per host) [HX sec. 6.2]

```c++
struct rbank  { u8 nunits; u64 alloc, callee; };
struct rclass { u8 bank, units, align; u64 mask; };   // aliasing = overlap in unit space; locks = u64 per bank
```

| host | GPR bank | FP bank | pinned / reserved |
|---|---|---|---|
| A32 | r0-r9, r12, lr = **12** (callee-saved r4-r9). r12 is call-clobbered (veneers). | 64 S-units: f32 = 1 unit (units 0-31), f64 = 2 units align 2 (all 32 D), pair hint = 4 units align 4 (Q). Callee-saved d8-d15. | r11 = `rbase` (mem + ctx), r10 = `dc`, sp, pc |
| x86-64 SysV | rax rcx rdx rbx rsi rdi rbp r8-r14 = **14** (callee-saved rbx rbp r12-r14) | xmm0-14 (pair = 1 XMM via lane fusion) | r15 = base, rsp, xmm15 scratch; `dc` in `[r15+dc]` (memory operand, saves a register) |
| ppc64 | r3-r12 temporaries; r14-r29 virtualizer map | f0-f13 temporaries; f14-f31 map; CR bank of 8 units (cr2-cr4 callee-saved) | r0 (scratch, reads as 0 in addressing), r1, r2 TOC, r13, r30 = `dc`, r31 = base |

- [A]'s A32 set (12 GPRs including r12) is preferred over [B]'s 11: helper calls clobber r12 anyway, so the call constraint covers veneers.
- **Callee/caller split** [HX sec. 4, RC sec. 7.2]. Pinned guest names go in callee-saved registers and temporaries in the rest. A temporary that crosses a call is steered to callee-saved in O(1): `callcnt[lastuse] - callcnt[def] > 0` [HX sec. 6.3]. Most helper calls then spill nothing.

### 12.2 Per-block backward scan

Precondition: out-of-SSA (sec. 10.1) has run, so every operand value is defined in B, and cross-block traffic is explicit `ld_slot`/`st_slot` of names. In PS3 mode, V_COPY nodes arrive pre-coloured (pinned host registers, no temporaries), so NRA only allocates the V_LOWER temporaries between them (sec. 19).

```
nra_block(B):
  forward pre-pass: fpos; call prefix counts; home_valid (ld_slot s with no later st_slot s in B);
                    prevref[n][i] = fpos of the previous reference (use or def) of the same value  // u16 per operand
  occ[bank][unit]=0; free=alloc&~pinned
  for n in reverse(seq(B)):                                            // walking backward
    h=hops[n.op]; lock=0
    for val arg v (strong or WEAK) with reg(v): chain_push(v,n,i); lock|=units(v); far[v]=prevref[n][i]
    for u in h.clob & occupied: evict(occ[u])                          // call clobbers
    for result r of n:                                                 // def ends range (walking back)
      if !reg(r): reg(r)=pick(cls(r),lock,hint=h.fixed[r])             // dead-but-side-effect def
      elif fixed mismatch: ins_after(n, copy); reg(r)=fixed
      if spilled(r): ins_after(n, spill_store(r))                      // ONCE at def; never for remat/home-valid
      free(reg(r)); release_slot(r)                                    // block-local slot recycling
    for val arg v without reg (order: fixed, tied, others, then WEAK): // first sighting = last use
      hint = fixed ?: (tied ? reg(result0) : 0) ?: (crosses_call(v) ? callee : 0)
      reg(v)=pick(cls(v),lock,hint); lock|=units(v); far[v]=prevref[n][i]
      if strong: set_kill(n,i)
      chain_push(v,n,i)
    if n has WEAK args: smap[n] = {slot(v) -> loc(v)} for each weak v     // loc = reg, or home/slot if spilled
    if n.fl&NF_SITE: site_live[n]=occupied                             // slow-path save mask, handler
pick(c,lock,hint):
  run = free & (free>>1) & ALIGN ... (generalized aligned-run trick [HX sec. 3.5.6])
  if run: hint&run ?: lowest(run&~callee) ?: lowest(run)
  victim = argmin over unlocked occupants of (far[v] - bias)    // Belady, backward: the occupant whose
                                                                 // previous reference is furthest back
         bias: remat constants, home-valid guest loads, weak-only-live values first   [FEX sec. 3.2]
  evict(victim)
evict(v): // v's register is free from here back to far[v]; v needs a fill before its nearest forward use
          f = remat(v) ?: home_valid(v) ? ld_slot(home)
            : weak_only(v) && home(v) ? home_wb(v)               // st_slot home right after def (see below)
            : fill(slot(v) ||= alloc_slot(cls)); spilled(v)=1
          insert f before v's nearest forward (already allocated) use; retarget chain(v) -> f; reg(v)=NONE
```

- **Belady, stated for a backward scan.** Evicting v frees its register from the current point back to v's *previous* reference. That is where the scan will see v again and give it a register. The fill cost is fixed: one fill before the forward use, plus one store at the def. So the victim to choose is the one whose previous reference is furthest back. `prevref` is recorded in the forward pre-pass. The nearest forward use is used only to place the fill.
- **Weak uses are real liveness.** A value referenced only by `WEAK` operands (a dirty guest value kept alive for a state map) gets a register like any other. When it is evicted:
  - **home writeback**, if it is a dirty guest value: `home_wb` inserts `st_slot home,%v` right after the def. The smap then says "home" for every later site. Sites before the def still see the old home, so this is correct.
  - **stack slot**, otherwise: a spill store at the def (`spilled`).

  In both cases every smap location is written on all paths to the site. The validator checks exactly that (sec. 12.8).

**Properties of the owner's NRA kept unchanged:**
- per-block backward scan, with the first sighting being the last use;
- **fills are never re-spilled.** `GenerateRegisterFill` already inserts the fill before the forward use, which the backward loop never revisits, so a fill's range is complete and can never be chosen as a victim. A fill's slot is its source's slot;
- spill at the def, once;
- the PhysicalRegister byte `{class, reg}`;
- the `RegisterAllocationData` POD output.

**Fixes to the owner's NRA** [HX sec. 3.6]:
- Belady victim choice (above) instead of `ffs(~Locked)`.
- The original assigns a spill slot and emits the store *before* trying `TryRemat`. Here remat'd and home-valid values get no slot and no store.
- **Spill to home:** an unmodified guest-register load is refilled from the context and needs no stack slot. A dirty weak-only value is written back to its home instead of a stack slot.
- O(uses) chain retargeting instead of an O(N) `ReplaceAllUsesWithRange` per eviction.
- The GPRPair `FillArgs` bug (it looks up `lastraw[{GPRClass, ArgReg.Reg}]` instead of units Reg*2 and Reg*2+1) is gone, because units are generic.
- Banks are not limited to two.
- Hard-coded scratch registers are replaced by `fixed`/`tied`/clobber constraints from the rows: x86 CL, EDX:EAX, ABI registers.
- No `NodeCount*2` over-allocated side tables, since node ids are dense.
- Cross-block values: the original `SpillGlobals()` pass is subsumed by out-of-SSA naming (sec. 10.1), with unpinned names spilled at the def and filled once per using block, as before.

**Spill slots** live in the host stack frame set up by the dispatcher (`[sp,#k]`, `vldr` reach). They are not in the context, because the context's `vldr` window is full of FPRs.

### 12.3 Cost
One backward walk plus a forward pre-pass. The pre-pass keeps a u16 `prevref` per operand (about 1 KB for a 500-node region) and a last-reference table per value. The Belady argmin runs over <=64 units. Everything is linear in practice.

### 12.4 Fixed registers and calls
- **A32:**
  - helpers take r0-r3, return in r0, and clobber r0-r3, r12 and lr;
  - `smull`/`umull` need no fixed registers;
  - fastmem sites clobber nothing;
  - cold slow paths push and pop the `site_live` caller-saved mask, one instruction each way.
- **x86:**
  - two-address ALU (tied);
  - shifts by CL;
  - `idiv` uses EDX:EAX;
  - `mulhw` becomes `movsxd; imul r64; sar 32` to avoid fixed registers.
- **ppc64 ELFv1:** r3-r10 arguments, r2 preserved, every helper called through a TCB veneer [EM sec. 3.10].

### 12.5 State maps (smaps): one mechanism for all precise-state needs [A sec. 12.5 + B sec. 9.4]
- For each sync-capable site the RA records `{slot -> hreg | stack slot | home-valid}` for every dirty guest slot, taken from the weak operands.
- Consecutive identical maps are deduplicated. A map averages about 6 entries x 2 B.
- Uses:
  - the fastmem fault path (always a precise exit at pc+4, sec. 15.3);
  - **every downcount check**: each block head, including loop back edges, and the region entry. The timeout tail flushes the smap and continues at that block's guest pc (sec. 17);
  - an exit after a helper moved `sched_next`;
  - `exc_taken` after exception-capable helpers;
  - mid-region guards;
  - a debugger or tracer.
- PS3 light has a static map, so its smaps are trivial.

### 12.6 Optional flag bank (later) [A sec. 12.6]
NZCV or EFLAGS as a one-unit bank, so CA and fused CR survive across non-clobbering ops. Until it lands, the fusion peepholes cover the adjacent cases.

### 12.7 Output
Registers go into `hreg[]`, and operands are rewritten to `K_HREG` with kill bits. `h_fill`/`h_spill` are explicit host ops. Per-site live masks and smaps are emitted too. Everything is POD and serializes for AOT (the hex-emu `RegisterAllocationData` property).

### 12.8 RA validator
A forward unit and stack-slot simulator that allows multiple fills per slot. This is Scott Mansell's RAValidation without the consuming `Unspill`, which is what made it incompatible with NRA [HX sec. 1].

It also checks the state maps. At every site with an smap, each `{slot -> loc}` entry must hold the slot's current guest value on **all** paths to the site:
- a register: it holds that value;
- home: the last `st_slot` to the home wrote that value;
- stack slot: the spill store at the def dominates the site.

It further checks that no `K_VAL` crosses a block.

---

## 13. Peephole, layout, emitters

**Peephole.** Forward, table-driven, 2-3-op windows:
- delete trivial `mov r,r` and `ld_slot`/`st_slot` of pinned homes (FEX `IsTrivial`);
- fold `add t,rA,#d` into the next load's offset;
- `add`+`lsl` -> A32 shifted operand;
- drop `cmp #0` after a flag-setting op **only if every consumer of the flags reads just N and Z** (mi/pl/eq/ne, or x86 s/ns/z/nz). For a GT or signed-LT consumer, keep the compare (sec. 10.4);
- x86 `mov`+`add` -> `lea`;
- pair adjacent **context** stores into `strd`/`std`. Guest addresses never use `ldrd`/`vldr` pairs, because of the alignment hazard [IF sec. 1.8].
- **A32 if-conversion** of diamonds of <=3 instructions per arm (`srawi` CA, min/max, abs, `cntlzw`-boolean) [A sec. 13].
- context store->load of the same slot becomes a move.

**Layout.** Exact offsets. Every row has `maxsz` (exact on fixed-width ISAs).
- x86: `jcc` rel8/rel32 fixpoint in 2-3 iterations.
- A32: pool flush points before the +-1020 B `vldr` reach.
- ppc: an out-of-range `bc` becomes `bc !c,+8; b` decided up front, not by gligli's post-scan [EM sec. 2.5].

**Emit.** Single pass, since every label is known.

**Emitters** [EM sec. 0, sec. 3.2]. Hand-written per-ISA cores with typed functions in **assembler operand order**; the prototype's rA/rS bug is the lesson [EM sec. 4]. There is no runtime operand matching.
- **x86-64:** `rex` and `modrm_m`, covering the SIB, RSP/R12, RBP/R13 disp0 and RIP cases, verified. xbyak (BSD-3) is a reference only, not vendored: exceptions, hash maps and AVX-512 are not wanted.
- **A32:** class helpers (dp-imm with constexpr `modimm`, ldst imm12 or register +-, misc ldst, VFP/NEON split-bit register packing verified for d16/d17/d31/s3). Default `cond=AL`, the reicast idiom without its `static u32 Instruction` global [RC sec. 4.1].
- **ppc64:** `enc(fspec, fields...)` from rows parsed at compile time, in the **same format as `gekko_ops.txt`**. Host-only 64-bit rows go in `ppu_ops.def` [RC sec. 3.2].

**Host IR -> machine code contract.** The emitter writes into `cbuf{base,p,end,rx_delta}` at TCB offsets and produces:
1. code;
2. fixups `{u32 at; u32 lbl; u8 kind}`;
3. a sorted `site{hofs, len, kind(size,sign,dir,fp), rt, ra, gidx, smap}` table;
4. exit records;
5. `reloc{at, kind, sym}`, empty for most blocks;
6. a delta-encoded `(host_off, gidx)` pc map [FEX sec. 4.3].

Block layout in the TCB is `[main][cold regions][exit records][pool]`. The emitter has no globals.

---

## 14. Runtime: TCB, dispatch, linking, inline caches

### 14.1 TCB (owner decision kept: 24 MB inside `.text`, remapped RWX)
- Stubs sit at offset 0 and survive flushes (reicast `LastAddr_min`):
  - dispatcher;
  - link, timeout, call/sync, IC-miss, precondition-fail and slowmem stubs;
  - **veneers for every C helper**, because `.text` + 24 MB may exceed the +-32 MB `bl` reach [EM sec. 5].
- Blocks are bump-allocated. When the TCB is full: flush, rewind to the end of the stubs, clear the tables, recompile [NDC sec. 9].
- Before emitting, check `bound = sum maxsz + pool + exits`.
- All values are offsets, so an RW/RX dual mapping or AOT reload only changes `rx_delta`.
- I-cache maintenance:
  - A32: `__builtin___clear_cache` per block and per patched word;
  - ppc: `dcbst; sync; icbi; isync`.
- Alternative: [A] proposes an `mmap` next to `.text` instead, to avoid bloating the SD-card binary (sec. 25 D4).

### 14.2 PC -> block lookup
- **Linux hosts (x86-64, A32):** a direct table of u32 TCB offsets, one per RAM word: 24 MB reserved with `MAP_NORESERVE`.
  - **Entry 0 = TCB offset 0 = the `compile` stub** [A], so untouched pages read as "not compiled" with no initialization.
  - Memory cost tracks the code pages actually touched.
  - On A32 the lookup is 4 instructions.
  - The block header holds `{gpc, mtag}`. On a mode mismatch, a per-page list is searched.
- **PS3 / wasm:** a two-level page table plus a small direct-mapped L1 `{pc, mtag, off}` [FEX sec. 4.5, RC sec. 5.1].

### 14.3 Exits and linking: the BL trick with an inline record (owner decision) [HX/EM sec. 2.9]

```
exit:  bl  stub_link            ; A32/ppc one word; x64 call rel32
       .word gpc | kind         ; LR -> record: reverse lookup is free
```

- `stub_link` looks up or compiles `(gpc, mtag)`, rewrites the `bl` word to `b target` (one aligned word), flushes, and jumps.
- Each target keeps an in-link list so that invalidation can restore the `bl`.
- Conditional exits: `b<cc> exitA` plus a fall-through record.
- **Never linked:** CSC, EXC, megamorphic indirect, and cross-mode exits. Also targets whose `relmask` is not covered by the source's relmask (sec. 8).
- An exit record also carries `rem`, the instructions charged at the block head but not executed on this path. The exit code does `add r10,r10,#rem` before the `b`/`bl` (omitted when rem=0) (sec. 17).
- Reverse lookup for faults and the profiler: `upper_bound` on a monotonic `u32 blk_start[]` (the TCB is bump-allocated). No `std::map` [RC sec. 5.2].

### 14.4 Indirect branches
- **`bctr`/`bctrl`:** a monomorphic IC whose key and target are **pool data words**, so patching is a plain store with no I-cache flush [EM sec. 3.6]:

  ```
  ldr ip,[pc,#key]; cmp rT,ip; ldreq pc,[pc,#tgt]; bl stub_ic_miss; .word rec
  ```

  A second miss makes the site megamorphic: jump to the dispatcher [NDC sec. 10].
- **`blr`:** a return-address ring in the context `{guest_ret, host_ofs}`, 8 entries by default [A], configurable.
  - Call exits push. `blr` compares the guest LR with the top entry and takes it on a hit (about 6 A32 instructions).
  - The guest-LR check is mandatory, because code edits LR.
  - The host return stack is not used, because LR-editing guests would break host call/ret pairing [NDC sec. 10].
- **Invalidation.** IC pool words and ring entries hold host offsets, so they must be invalidated together with blocks:
  - An IC site that caches target T is registered in T's in-link list, with link kind IC. Retiring T resets the site's key word to 1, which never matches an aligned guest pc. A plain store is enough, because pool words are data.
  - The return ring is cleared on any retire and on a TCB flush. It is 8 entries, so a clear costs about the same as checking a generation tag.

### 14.5 Block metadata (outside the TCB)

```c++
struct jblock { u32 gpc, tcb_ofs, tcb_len; u16 mtag, relmask; u8 tier, len, nexit; u16 nsite; u32 site_ofs, smap_ofs,
                inlinks /* b-patches and IC sites */;
                u16 page_next, hot /* tier-1 countdown: data, not TCB */; };
```

---

## 15. Memory

### 15.1 Windows. **Owner decision D1: accepted** (x86-64 4 GB, A32 1 GB with `bic`).
The prior decision was a 512 MB window. Both designs found the same problem: a `0x1FFFFFFF` mask folds **0xE0000000, the locked cache, onto RAM page 0**, which is a silent correctness bug, since psq and GX code use the locked cache heavily [IF sec. 1.5]. Proposed:
- **x86-64: a 4 GB window, no mask.**
  - RAM mapped three times (segments 0, 8, C).
  - Locked cache (16 KB, x4 mirror) at 0xE when LCE=1.
  - The rest `PROT_NONE`.
- **A32: a 1 GB window, `bic t,ea,#0xC0000000`** (a valid modified immediate).
  - 8 and C fold to 0, and 0xE folds to 0x20000000, where the locked cache is mapped.
  - Guard page below RAM.
  - Known deviation: segment 0x4 aliases 0x0. Document it, with a debug flag that forces checks.
  - Needs a 1 GB contiguous reservation test on the MiSTer kernel.
  - **Full alias table** of the `bic` fold (top nibble of ea -> window). Odd nibbles land above RAM and fault correctly.

    | ea segment | lands at | behaviour | interpreter |
    |---|---|---|---|
    | 0, 8, C | RAM | correct | RAM |
    | 4 | RAM | **deviation**: aliases RAM | unmapped |
    | E | 0x20000000 (LC) | correct when LCE=1; `PROT_NONE` when LCE=0, so it faults to the slow path | LC / unmapped |
    | 2, 6, A | 0x20000000 (LC) | **deviation when LCE=1**: aliases LC. Faults correctly when LCE=0. | unmapped |
    | 1, 3, 5, 7, 9, B, D, F | 0x1xxxxxxx / 0x3xxxxxxx (`PROT_NONE`) | faults to the slow path; correct | unmapped |

    `NGC_JIT_FORCECHECK=1` (a debug flag) forces explicit checks so the deviations can be compared.
  - **As landed (A32, P3 fastmem):** `GMEM_WINDOW_SIZE` is 1 GB on armv7 builds with `NGC_FASTMEM_WINDOW` (512 MB
    elsewhere), reserved as `[64 KB guard][window: pa 0x3FFFFFFF .. 0][context)` with `mem_base = ram_top - 4`; only
    RAM (24 MB) and the context are committed. Any `bic`-folded pa with N <= 8 lands in `[ram_top - 1 GB - 8,
    ram_top)`, never in the context. The locked cache is not mapped yet, so 0xE (and 2 / 6 / A) always fault to the
    slow path; segment 0x4 is the one live deviation. A failed reservation leaves the check form everywhere.
- **PS3 / wasm / no-window:** explicit checks (sec. 15.4).

### 15.2 A32 access forms (LE negative addressing, no byte swaps)

| case | sequence |
|---|---|
| generic `lwz rD,d(rA)` | `add t,rA,#d` (if d!=0); `bic t,t,#0xC0000000`; `ldr rD,[rbase,-t]` |
| `lhz/lha/lbz` | `sub t,rbase,t`; `ldrh/ldrsh/ldrb rD,[t,#(4-N)]` |
| `lfd` | `sub t,rbase,t`; `vldr d,[t,#-4]` (LE native load of reversed storage gives the {ps1,ps0} order; SIGBUS if unaligned, handled like a fault) |
| **hptr** (base has a range fact; M3) | once per region `bic h,rA,#0xC0000000; sub h,rbase,h`; then each access is **`ldr rD,[h,#(4-N-d)]`**, 1 instruction (`ldr` imm12, `ldrh` imm8, `vldr` +-1020) |
| constant RAM address | `ldr rD,[rbase,#-(pa-4+N)]` if within imm12, else `movw/movt` plus the `[rbase,-t]` form |
| GP (constant or `AC_GP`) | inline append [IF sec. 1.6]: `ldrb f,[rbase,#gp_fill]; sub p,rbase,f; str v,[p,#gp_buf+64-N]; add f,f,#N; strb f,...; cmp f,#32; blge stub_gp_burst`. Several GP stores: check the total once, then constant offsets. |
| constant MMIO | direct handler call (`regs_read`/`regs_write` resolved at compile time) through `call` |

**The range fact is a correctness requirement, not an optimization.** Without it, a base near 0 combined with a negative d gives a negative pa, and `rbase - pa` lands **in the context** (`GC_CTX_OFS=+4` on LE). That corrupts state silently instead of faulting [A sec. 15.2, B sec. 9.1].

On x86 the equivalent is `mov ecx,rA; neg rcx; add rcx,r15` followed by `[rcx+k]`. The plain form is `t=ra+d; neg t; mov eax,[r15+t+(4-N)]` (a forced disp8 makes the site >=5 bytes; verified encoding `41 8b 44 0f fd`).

### 15.3 Fastmem fault path (CPU thread only; SIGSEGV and SIGBUS)

**Choice: a merge.** It keeps the robustness of [A] (no code patching, no per-register stub matrix, no decoding) and the property of [B] that emulation runs in normal context, not inside the signal handler.

```
handler:  blk = find(uc.pc); site = bsearch(blk.sites, uc.pc - blk.tcb_ofs); if !site -> real crash
          ctx.fault = {site, pa = base - si_addr + (4-N) [exact, no decode]}
          // dc is NOT touched: it is the exact time at this site
          mark (blk.gpc, gidx) in slowmem bitset; queue retire(blk)
          uc.pc = stub_slowmem           // return from signal
stub_slowmem (generic, one per host): push all GPRs (+ vpush d0-d31 / xmm) ; call jit_slowmem(&frame)
          jit_slowmem: sched_cyc = sched_next - frame.dc - site.rem        // exact, before the access (MMIO sees it)
                       ctx.pc = gpc(site)
                       mem_slow_{r,w}N(pa | segment) ; load -> frame.reg[site.rt] ; store <- frame.reg[site.rt]
                       flush smap(site) from frame -> ctx (incl. the load result) ; ctx.pc += 4
                       frame.dc += site.rem - 1                            // refund the unexecuted remainder
                       -> dispatcher (never resumes the retired block)
```

- **The precise exit is unconditional.** The block is being retired anyway, so after the slow access it always leaves at pc+4 through `smap(site)`, with `dc` refunded to exactly the instructions executed. Loops therefore cannot re-fault, and time is never lost or invented. The dispatcher runs due events exactly as the interpreter would at that boundary.
- No resume address is needed. If D5's in-place rewrite is adopted later, it resumes at `site.hofs + site.len`, not `uc.pc + 4`, because x86 sites are variable length.

- **No per-register stub matrix** (reicast `_mem_hndl`, [B]'s ~8 KB) and no instruction rewriting. The faulting instruction does not need a fixed size, and nothing on the hot path is constrained.
- Emulation, including `gp_burst`, which may block on the GX mutex, runs in normal context with full stack depth (`--gx-inline`). Nothing runs in the signal handler beyond table lookups.
- **"Hotpatch (retire + recompile)" per the owner's decision.**
  - Retire unlinks the block and resets its table entry to 0 (the compile stub).
  - The recompile consults the slowmem bitset and lowers those sites to an explicit check plus cold call, or to a GP inline when the address was the gather pipe.
  - The running block leaves immediately through the precise exit above.
- An in-place `ldr -> bl stub` rewrite ([B]) remains a possible later optimization if retire latency ever matters (sec. 25 D5).
- The GX thread writes through `gptr` and never touches `PROT_NONE` pages, so faults come only from the CPU thread [IF C5].

**A32 amendment (as landed in P3): resume, not a precise exit.** The precise exit above needs a full state map at
every access; the P2/P4 code has none (ssa flushes at `l_sync` and terminators only, ra's smaps cover weak operands).
A32 instructions are 4 bytes and the fm row's access is its last word, so the fault path **resumes** instead:
- handler: pc in the TCB, `rt_find_host`, a bsearch of the block's fm sites (`rt.fm[]`, by TCB offset) -> `rt.fm_cur`,
  `rt.fm_ret = pc + 4`, `uc.pc = s_fmslow`. Anything else chains to the previous action (or restores it and returns,
  so the access faults again with the default action).
- `s_fmslow`: `rt_a32_save_all` (r0-r12, lr, APSR, FPSCR, d0-d31), `ctx.dc = r10`, `rt_c_fmslow`, `restore_all`,
  `ldr pc,[sp,#RET]`. `rt_c_fmslow` runs the site's evcall record exactly as `rt_c_evt` (sched_cyc / pc / npc before,
  the block end after, r10 written back into the frame), a load's result into its register in the frame.
- Then `hint_bump(gpc, HINT_SLOWMEM)` and `rt_retire(blk)` (only for a pa outside RAM). The retired block runs on to
  its exit (code is reclaimed only by a flush, at compile time); a loop in it faults again until it leaves
  (`fm_refaults`). The recompile lowers hinted sites to the check form (`ram_fast` + the evcall).
- Nothing leaves the block: non-RAM accesses raise no guest exception and are not smc; `gp_burst` may block on the GX
  mutex, which is fine in normal context. x86-64 keeps the precise-exit text above for when it gets fastmem.

### 15.4 Explicit-check form (PS3, wasm, no window)
- Inline `mem_ram_pa` (segment test with `0x51 >> (ea>>29)` plus a bound), about 4 instructions plus a cold call [IF sec. 1.5].
- On PPU the access is `lwzx rD,rbase,t` (BE forward, no swap).
- Guard reuse keeps "base checked" results in callee-saved cr2-cr4 [RC sec. 7.2]. A host field is used only while the same-numbered guest CR field is dead, per the dead-flag info (sec. 19).

---

## 16. Exceptions and precise state

- **Where state must be exact:**
  - helper calls that read or write guest state (`interp`, `mtspr`/`mfspr`, `mtmsr`, `rfi`, `sc`, FP-exact helpers);
  - fault sites;
  - guards;
  - post-helper timing exits.
- **Ordinary loads and stores never raise guest exceptions.** There is no MMU, unaligned access works, and a bus error becomes a PI interrupt later [IF sec. 1.8]. So the common case pays nothing.
- **Alignment-trapping ops** (`lmw/stmw/lwarx/stwcx./eciwx/ecowx`, `dcbz` on 0xC) carry an explicit alignment check leading to a cold `interp`.
- **Helper protocol:**
  1. Flush the op's read set (sec. 6.4).
  2. Set `ctx.pc`, `ctx.npc=pc+4` and time.
  3. Call.
  4. Reload the write set.
  5. `if (ctx.exc_taken) exit through smap`.

  `exc_taken` is a new byte set by `raise_exception`. It replaces the `npc != pc+4` test [IF C4].
- `msr_write` can raise a program exception (FE on with FEX set, SRR0=npc), so `mtmsr`/`rfi` use the check.
- **Update-form loads** commit rA only after the access, which keeps them restartable (the `ex_fixup` analogue [NDC sec. 2]).

## 17. Time, events, interrupts (exactness contract C3)

- `CPU_CPI = 1`. `sched_cyc`/`sched_next` move from globals in `sched.cpp` into `gc_context` (tree prerequisite), with `dc = sched_next - sched_cyc_at_block_end`.
- **Charging is per IR basic block, not per region.** Every block head, including the region entry and every loop header reached by a back edge, first tests the downcount and then charges that block's own guest length. The test comes first because a block that starts with time left runs to its end even if its charge crosses `sched_next`, as in the interpreter (`while (scyc < snext) run_block()`). A light trace is one block, and its side exits refund:

  | host | sequence |
  |---|---|
  | A32 | `cmp r10,#0; ble tail; sub r10,r10,#blen` (blen <= 255 is always encodable) |
  | x86 | `cmp dword [r15+dc],0; jle tail; sub [r15+dc],blen` |
  | ppc | `cmpwi r30,0; ble- gate; addi r30,r30,-blen` |

  Where a block's only predecessor is a linked exit, the charge can move into that exit so the head is just the test.

- **Refunds.** Any exit taken before the block's last instruction has executed (a side exit from a not-taken `bc`, an `exc_taken` or guard exit, a fault exit) carries `rem`, the number of charged but unexecuted instructions. It adds `rem` back to `dc` before leaving (sec. 14.3). All time records (`stub_call`, sites, exits) hold the **path-relative** `rem`, never a region-global `gidx`. Within one block the path is linear, so `rem` is exact. This is why charging is per block.
- **Each check is a sync site** with weak uses and an smap (sec. 6.4, sec. 12.5). The tail is `bl stub_timeout; .word rec`. The stub:
  1. flushes the smap into the context (nothing of the block has run or been charged);
  2. sets `ctx.pc` to the block's guest pc and `sched_cyc = sched_next - dc`;
  3. returns to the dispatcher, which runs the due events and interrupts and then re-enters at that pc.

  Loop-carried dirty values, such as guest r3 living in r5 across iterations in sec. 22, are thus written back correctly on any iteration.
- **The block-boundary event rule (owner decision, replaces D16 and the old exactness contract).** Scheduler events and interrupt checks are delivered only between guest basic blocks. A block ends:
  - after any branch (`b`, `bc`, `bclr`, `bcctr`, taken or not);
  - after `sc`, `rfi`, `isync` and the other ops whose decoder metadata says so (`F_ENDBLK` ops are `mtmsr`, `mtfsb0/1`, `mtfsf`, `mtfsfi`, `icbi`); `mtspr` to HID0, HID2, GQR0-7, WPAR, DMAL, DEC or TBL/TBU ends one too (`gisa::mtspr_ends`), `mtspr` to SRR0/1, LR, CTR, SPRGn and the rest does not. **`gisa::ends_block(id, op)` is the normative rule** and any list in this document is only a summary of it: the JIT front end calls it, and the interpreter's handler table is derived from the same flags (sec. 23.1);
  - after an op that raised an exception (`exc_taken`);
  - after `GISA_BLK_CAP` = 64 instructions.

  The interpreter (`gekko_int.cpp`) implements the same rule, default on, so the JIT and the interpreter deliver every event on the same instruction boundary and the `hw_*`/`hb_*` expectations hold for both. There are **no exact variants and no interpreter tails**. The JIT simply charges each block at its head; a block whose charge crosses `sched_next` still runs to its end, exactly as the interpreter does. `--cpu-exact-events` keeps the old per-instruction delivery in the interpreter (cap 1) for debugging; the JIT does not support it.
- **Time stays exact inside a block.** `sched_cyc` advances per instruction in the interpreter and is materialized from `dc - rem` at every helper call in the JIT, so `mftb`, `mfspr TBL/TBU/DEC` and MMIO see the exact cycle mid-block.
- After `sched_run_due()` and `check_interrupts()`, execution resumes at the next block's pc, which is always a block head, so there is no mid-region resume.
- **Time-observing ops** (`F_TIME`: slow memory, `mftb`, `mfspr DEC/TB`, `interp`, `mtmsr`...):
  - `stub_call` materializes `sched_cyc = sched_next - dc - rem` from the record.
  - After the call it recomputes `dc` from a possibly changed `sched_next`.
  - It does **not** exit when `sched_next` moved below `sched_cyc`: the event waits for the block end, as in the interpreter. Helpers that end the block (exceptions, `mtmsr`, block-ending `mtspr`) exit there anyway.
- **Downcount in a register is legal** because only the CPU thread writes `sched_next` [IF sec. 1.9], and it is reloaded after every call.
- **Interrupts** are taken only in the dispatcher. EE 0->1 is a CSC exit (plus `sched_break`). `gx_poll` stays inside `ext_irq_pending`. JIT code holds no locks around `gp_burst`.
- **Idle-loop skip** (later): only for loops proven side-effect-free, advancing by `ceil((sched_next-cyc)/L)*L` to keep determinism.

### 17.1 Wall-clock guest time (later, owner note)

An optional mode, like minicast's freerunning mode. Guest time follows the host clock instead of executed cycles. Deterministic cycle time stays the default, and every test and CRC uses it.

- **Time source.** The scheduler's notion of "now" comes from a host timer: the A9 global timer on MiSTer, scaled to guest cycles with a Q24 factor from the CPU clock. Time spent compiling (JIT) is subtracted, so a compile stall does not look like guest time passing.
- **Clamp.** Guest time never falls more than 1/60 s behind the host. Anything beyond that is dropped, not caught up.
- **Audio back-pressure.** When the audio output buffer is nearly full, time does not advance and no more audio is generated.
- **Rendering.** PE finish and token completion can wait on the real backend's completion (WebGPU, or the FPGA's done flag) instead of a modelled time.
- **What this design keeps open for it.** Nothing in sec. 17 assumes where `sched_next` comes from. The dispatcher already reloads `dc` at every entry and after every helper call, so a host-driven time source only changes how `sched_cyc` is computed at those points. The JIT and the interpreter need no changes.

## 18. SMC and invalidation [IF C6]

- **`icbi`** ends the block and calls `jit_inval(ea&~31, 32)`. That walks the per-4 KB-page block lists, retires overlapping blocks (unlink b-patches, reset IC keys, table entry -> 0) and defers the free to a safe point [NDC sec. 9]. Any retire clears the return ring (sec. 14.4).
- **HID0.ICFI** written through `mtspr` flushes all blocks (sec. 6.2).
- **`gmem_dirty(pa,len)`** is called from:
  - `g_copy_in` and `g_fill`;
  - DI, DSP/ARAM and EXI DMA;
  - `l2c_dma`;
  - write-gather-pipe bursts into the linked CP FIFO (`gp_burst`);
  - the bootrom/DOL loaders.

  EFB copies on the GX thread instead do an atomic OR into a page bitmap, drained at the next dispatcher entry. A "has code" page bitmap filters first.
- **Optional:** a per-page entry hash check for thrashing mixed code/data pages, with a decaying counter (not one-strike). **No page protection by default**, because it would fault on the GX thread.

---

## 19. PS3 light profile in detail (the owner's note, ppc64 PPU, ppu-gcc 7.2, C++17)

`guest -> G-IR -> virtualizer + light passes -> H-IR -> bin`:

1. **Decode** with gisa (tree built at startup on GCC 7) into a **G-IR** trace (<=64 instructions; 128 is a tunable, sec. 1).
2. **G passes:**
   - SOM;
   - dead flags (Rc/CA/OV);
   - const-track **seeded with the mtag and runtime values** (r2, r13, `so==0`), with **entry guards** for the facts used (sec. 6.3, sec. 8; owner decisions). This folds SDA addresses and removes the SO term from every V_RCFIX.
3. **Virtualizer: a global static map.**
   - 16 hot guest GPRs (r1, r2, r13, r3-r12, r31..., from a per-game profile or a heuristic) go in r14-r29. The rest live at `[r31+ofs]` (d16 reach, `CTX_REACH` +-32 K).
   - Guest CR fields map 1:1 onto host CR fields within a block and are materialized with `mfocrf`/`mtocrf`, **never `mfcr`** (microcoded). Guard reuse may borrow host cr2-cr4 only while the same-numbered guest field is dead (dead-flag info). Otherwise the guard result goes in a GPR.
   - CA stays in host XER.CA only within V_CAFIX-safe chains.
   - FPR lanes go in f14-f31 plus temporaries. The virtualizer keeps a per-trace "single" bit per lane, set by `lfs`, `psq_l`, single ops and `frsp`. This is the light substitute for M7's `FA_SINGLE`.
4. **Per-op `vclass`** (a gisa column) [DEC sec. 4.4, RC sec. 7.2, EM sec. 3.10]. **Every entry is audited against `cpu_ops_*.cpp`, the semantics the JIT must match, not only against the PPU book.**
   - **V_COPY:** re-encode the original word with renamed fields through the shared spec. Covers `add/subf/neg`, logical ops, `mullw`, `mulhw(u)`, `slw/srw`, `rlw*`, `cntlzw`, `extsb/h`, `cmp*` with L=0, and CR logical.
     - Double-precision FP (`fadd`, `fsub`, `fmul`, `fdiv`, `fmr`, `fneg`, `fabs`, `fnabs`) qualifies only under the mtag fact "FPSCR enables+NI == 0". Its FPSCR effects follow sec. 10.5: sticky bits are harvested from the host FPSCR at exits, and FPRF/FI/FR are deferred.
     - V_COPY nodes are **pre-coloured**: their operands are already pinned host registers, so they skip select and NRA (`p64.raw`).
     - **Removed from V_COPY after review:**
       - `divw`/`divwu`: the interpreter defines x/0 and INT_MIN/-1 (`cpu_ops_int.cpp`) but the PPU leaves them undefined. They are now V_LOWER, or V_COPY plus a cold guard for the edge cases.
       - Single FP: see V_FPFIX.
   - **V_FPFIX** (single FP: `fadds`, `fsubs`, `fmuls`, `fdivs`):
     - a native single op;
     - `fp_round_c` on frC first for `fmuls`, skipped when the lane's single bit is set;
     - then `fmr` of the result into the ps1 lane register, because a single result of single operands writes both lanes alike (`docs/hw/FPU.md`).

     It applies only when **all inputs carry the single bit**. With f32 inputs, f64-op-then-round equals the correctly rounded f32 op, so there is no double-rounding difference. Otherwise the op is V_LOWER. The `fmadds` family is always V_LOWER, because round_c plus fused-multiply-add semantics need the exact sequence.
   - **V_RCFIX:** emit with Rc=0, then `cmpwi`. CR0 in 64-bit mode is computed from 64-bit results.
   - **V_CAFIX / V_OVFIX:** short 64-bit-mode emulation sequences.
   - **V_MEM:** explicit check plus `lwzx` (BE forward, no swap).
   - **V_LOWER:** slot-mode lift, then the shared select tables. Covers ps ops (as 2 FPR ops), `fres`/`frsqrte` tables, psq, SPRs, branches, `fmadds` and friends, and non-single-input single ops.
5. **Light passes:**
   - constant shift counts (variable shifts are microcoded);
   - `cmp`/`bc` fusion;
   - entry guards, plus guard reuse in free cr2-cr4;
   - GPR<->FPR moves via `stfiwx`/`lfs` through context slots, avoiding double load-hit-store;
   - cold-region placement;
   - **optional list scheduler** for the in-order PPE [RC sec. 7.2]. It runs only on regions whose hotness counter has expired: a re-compile, which is the PS3's only form of tiering. It is costed separately in sec. 1.
6. **NRA v2** allocates only the ~10 volatile temporaries of V_LOWER, V_MEM and V_FPFIX sequences in the gaps between pre-coloured V_COPY nodes. Pins are fixed.
7. **Emit:**
   - relaxed `bc`;
   - `b`-patch linking;
   - a sys-gate `bl` stub returning with `bltlr`;
   - **no fault path**, because there is no recoverable DSI;
   - TCB in `.text` (NotDC's probe: lv2 grants execute only there).
   - **Upper-word invariant:** the virtualizer keeps pinned values sign- or zero-extended so V_COPY low-word semantics hold. This must be decided and tested [RC sec. 7.2].

## 20. wasm and AOT (later)
- **wasm:** a target whose H ops are wasm opcodes.
  - NRA runs with about 64 units and no spill path, so it only compacts locals.
  - Small regions are stackified with `loop`/`br_table`.
  - Linking is `call_indirect` table patching.
  - Explicit memory checks (linear memory is LE, so negative addressing works).
- **AOT/Ghidra:** Ghidra function CFGs become region descriptors and go through the full pipeline. Output is an object with typed relocations `{at, kind, sym}` (named stub, guest pc, context field; hex-emu `CPURelocations.h` taxonomy), or `tgt_c`, which prints M-IR as C from the `eval` semantics. IR and RA output are POD, so serialization is a memcpy.

## 21. Testing (union of both designs)

1. **Static:**
   - gisa `self_check()` and ovh mask/key parity;
   - `static_assert`s on op tables and POD sizes;
   - golden encodings, e.g. `enc(addi,3,1,-16)==0x3861fff0`, `modimm(0xFF000000)==0x4FF`.
2. **Op differential fuzz** (core CI). Per Gekko op, over random contexts and edge operands (NaN, denormal, tiny results for UX, `0x80000000/-1`, x/0, shift counts 32..63, CA chains, signed-overflow results for Rc=1 and `cmpw` with mixed signs, e.g. `0x80000000` vs 1, and FPSCR sticky bits), compare:
   - the interpreter;
   - lift + `tgt_irint`;
   - lift + all M passes + `tgt_irint`;
   - the native JIT.

   Compare the whole `gc_context` plus memory. On mismatch, print the IR after each pass [B sec. 13].
3. **Translation validation** (`NGC_JIT_TV=1`): `tgt_irint` runs each region on K random entry states before and after each pass [B].
4. **Host-IR interpretation:** generic and simple target ops carry `eval`, so post-RA A32 and ppc64 IR can execute on the x86 dev box. That finds MiSTer and PS3 lowering and RA bugs without hardware [B].
5. **RA validator** (sec. 12.8), including smap-location and no-cross-block-`K_VAL` checks. **Fault injection**: every fastmem site faults once, exercising the handler, smaps and retire across all tests [A].
6. **Emitter oracle:** diff against llvm-mc (x86_64, armv7a+neon+vfp3, powerpc64), plus random-operand disassemble/reassemble round trips [EM sec. 3.12]. 41 of 41 match today.
7. **Golden codegen JSON** (FEX InstructionCountCI): per (snippet x target x profile), the host asm and instruction count, diffed in PR review. This suits the adversarial-review merge flow.
8. **Lockstep harness:** a `cpu_if` wrapper replays each JIT block on the interpreter in a shadow context with a write log and compares at every exit and event. It uses the existing hooks (`int_max_cycles`, `int_stop_on_self_branch`, `cpu_halt_on_invalid`). This is only possible because of sec. 17.
9. **End to end:**
   - 61 `hw_*` DOLs (qemu-750 oracle where available), `cpu_core_test`, `quant_test`, `gmem_*`, `pi_irq_test`;
   - `hb_*` frame CRCs bit-identical under the JIT in inline and threaded GX;
   - the armhf build under qemu-arm in CI (qemu delivers SIGSEGV/SIGBUS);
   - an on-target smoke test on MiSTer and PS3 for RWX, I-cache and veneer reach.
10. **Tooling:** perf map and jitdump; `NGC_JIT_DUMP`; TCB dumps for `llvm-objdump -b binary`, with no in-tree host disassembler (binutils `ppc-opc` is GPL); per-block counters and a "pslow" ranking [NDC sec. 13].

## 22. Worked example (A32, full profile)

```
80003100: lwz r3,8(r1) ; addi r3,r3,1 ; cmpwi r3,10 ; blt 80003100
G-IR:  g_lwz r3<-r1,#8 ; g_addi r3<-r3,#1 ; g_cmpi cr0<-r3,#10 ; g_bc cr0.lt -> b0,b1   (dead-flag: cr0 live)
M-IR (SSA):
       pre: %0=ld_slot r1  guard(r1inRAM+-64K) ; %h=hptr %0 ; %r=ld_slot r3
       b0:  %1=phi(%r,%3) [home r3] ; time(4) sync{r3:%1 WEAK} ; %2=ld32 [%h,#-8] !site0 sync{r3:%1 WEAK}
            %3=add %2,#1 ; %4=cmp4s %3,#10 ; cbr %4.lt b0, b1
       b1:  st_slot r3,%3 ; st_slot cr0,%4 ; exit.fixed 80003110
after sec. 10.1:
       exit-tail merge: b1 has one predecessor and is straight-line -> it becomes b0's exit tail (%3, %4 are block-local)
       phi %1: all incoming homed r3 -> it IS name r3 ;  %h crosses pre->b0 -> synthetic name S0
       pinning (uses x 4^depth): S0 -> r4, r3 -> r5 ;  st_slot/ld_slot of pinned names become moves/no-ops
       pre: ... st_slot S0,%h ; ld_slot r3 (-> r5)        b0: ld_slot S0 (trivial) ; ... ; %2 -> r3's name
A32:   ldr r4,[r11,#r1ofs] ; (guard: 3-4 insns) ; bic ip,r4,#0xC0000000 ; sub r4,r11,ip    ; S0 pinned in r4
       ldr r5,[r11,#r3ofs]                                                               ; name r3 pinned in r5
   L:  subs r10,r10,#4 ; bmi tail_L                ; sync site: smap {r3->r5}
       ldr r5,[r4,#-8] ; add r5,r5,#1 ; cmp r5,#10 ; blt L
       str r5,[r11,#r3ofs] ; <cr0 bytes: orrlt/orrgt/orreq, sec. 10.4> ; str ... ; bl stub_link ; .word 80003110|FIXED
tail_L: bl stub_timeout ; .word {smap {r3->r5}, gpc 80003100, blen 4}   ; flush r5->ctx.r3, exact mode at 80003100
```

- The loop body is 4 instructions plus a 2-instruction timing check. There is no context traffic.
- CR bytes exist only on the exit tail, and they use the `cmp`-derived condition set (lt/gt/eq).
- The hptr load offset is `4-N-d = 4-4-8 = -8`.
- The pre block costs one extra load (`r3` into its pin). That load is what makes the loop-carried r3 precise at `tail_L` on every iteration.
- `cr0` is dirty at `L` but dead in the continuation, because `cmpwi` rewrites it before any read. It is therefore not in the smap (sec. 6.4, D15). Under `NGC_JIT_STRICTFLAGS=1` it would be in the smap, which forces CR materialization before the back edge.
- **Fault at `site0`** (the first instruction of the block, so `rem` = 4 including the site itself):
  1. The stub sets `sched_cyc = sched_next - dc - 4` and performs the load into `frame.r5`.
  2. It flushes `{r3->r5}`.
  3. It refunds `rem-1 = 3`.
  4. It exits at 80003104.

---

## 23. Phased plan

| phase | content | milestone |
|---|---|---|
| **P0** tree prep (interpreter-only PRs, done, sec. 23.1) | `sched_cyc`/`sched_next`/`dc` into ctx; hot SPRs inside the first 4 KB (LR, CTR, GQR0-7, HID2, WPAR, SRR0/1, DEC state; GQR/HID2 were at +4520 before P0, out of `ldr` imm12 reach [IF sec. 1.4]); `exc_taken`; `mtag` upkeep (incl. the FPSCR-enables bit); HID0.ICFI hook for the JIT flush; wire `ls_icbi_hook` and `gmem_dirty` (plus the GX-thread bitmap); gisa with use/def/flag/mem columns, keeping `ovh.py --check` parity; CR pack/unpack via multiply/LUT; the block-boundary event rule in the interpreter | all existing tests green; the only behaviour change is event delivery at block boundaries |
| **P1** nir core | arena, `.def` tables, printer/parser/validator, pass manager, G-IR, recipes + hand lifters (int/br/ls), Braun SSA, `tgt_irint` as a `cpu_if` | int/br/ls `hw_*` pass on the IR interpreter; op fuzz clean |
| **P2** x86-64 minimal | select, NRA v2 + validator, emitter, TCB, stubs, dispatcher, linking, block-boundary timing (per-block charge, exit refunds), `interp` fallback | all `hw_*` and `hb_*` CRCs bit-identical; lockstep clean |
| **P3** memory + FP | fastmem window + fault path + retire, smaps, GP inline, constant MMIO, IC + RAS, FP/PS exact with cold regions | FP/PS `hw_*` at level A; measured speedup |
| **P4** A32 (primary; P2 parity landed before P3, sec. 23.6) | encoders (llvm-mc oracle), unit classes, veneers, 1 GB window (D1), A9 divide lowering, `stub_call` records; develop with host-IR interpretation, then qemu-arm CI, then MiSTer | same CRCs on qemu-arm and MiSTer; compile budget measured |
| **P5** light tier | virtualizer (usage-count pins on A32/x64), tier-1 + hotness promotion | MiSTer compile-stall measurements |
| **P6** full tier | loop regions, phis, SCCP/known-bits, hptr + guards, GVN, strength, fpfacts, name pinning, A32 predication, deferred FPSCR, accuracy levels; TV in CI | >=1.5x over P5 on hot loops; golden JSON tracked |
| **P7** PS3 | ppc64 encoder from `ppu_ops.def`, vclass column audited against `cpu_ops_*.cpp`, light pipeline with seeded const-track + entry guards, explicit checks + guard reuse, optional list scheduler | `hw_*` on RPCS3/hardware |
| **P8** | wasm, AOT/Ghidra, optional flag bank | -- |

### 23.1 P0 as landed

What the tree has now, for the P1+ agents. Everything is interpreter-side; no translated code exists yet.

- **gisa** (`src/gc/gekko/gisa.h`, `gisa_cx.h`, `gisa.cpp`, `gisa_ops.def`).
  - `gisa_ops.def` is the one op table: `X(name, "mnemonic", "pattern", flags, mem, vclass)`, 222 rows in `ovh/gekko_ops.txt` order. Patterns are the prototype's `0/1/-` runs plus fields (`rD`, `rA0`, `SIMM`, `BO`, `crbD`, `spr`, `fsfD`, ...); `!`/`+` suffixes mark Rc/OE/LK and similar.
  - `gisa_cx.h` parses the strings with `constexpr` code into `op_desc` rows (mask, key, operands with kind/position/role, flags, mem, vclass, trap class, kinds bitmask) and builds the decode tree: drk's 2006 ohv "longest run all candidates fix" split, widened to 10 bits with replication. Only `gisa.cpp` and tests include it.
  - Runtime API (`gisa.h`, light): `decode(op)` -> `gop` id (or `GOP_INVALID`), `desc(id)`, `field(id, kind, op)`, `has(id, kind)`, `spr_num(op)`, `ud(id, op)` -> `regset` use/def (GPRs, FPR lanes `fps0`/`fps1`, CR bits, extra state `XS_*`: CA OV SO BC LR CTR FPSCR MSR SRR0 SRR1 HID2 SPR TB SR RESV MEM PC, GQRn), `ends_block(id, op)`, `mtspr_ends(spr)`, `time_obs(id, op)`, `vclass(id, op)`, `GISA_BLK_CAP` (64), and `template<u32 G, u32 K> fld(op)` for compile-time field extraction.
  - **`ud()` def sets are must-defs.** A slot an op writes only in part, or only sometimes, is listed in `use` as well, so `live_in = use | (live_out & ~def)` and DCE may treat `def` as a kill. Partial writers: the shared slots `XS_SPR`, `XS_TB`, `XS_SR` (`mtspr`/`mtsr` into them) and `XS_MEM` (every store also uses it); `lswx` (XER[BC] picks the registers, all 32 are in use and def). FPRs are tracked per lane: double ops, moves (`fmr`, `fneg`, `fabs`, `fnabs`, `fsel`), `fctiw(z)`, `mffs` and `lfd*` write ps0 and keep ps1; singles (`fadds`..., `frsp`, `fres`), `lfs*` and the ps ops write both lanes; only the ps ops read ps1. The one mode-dependent case: with FPSCR[VE] or [ZE] set, an fp op that hits an invalid operation or a zero divide leaves frD alone. `defuse.fpx0` marks those ops; their fpr defs are exact only under `MT_FPX0`, which is the mode the JIT compiles fp code for. `tests/gisa_ud_test.cpp` checks all of this against the interpreter handlers for every op (random words and state; whatever changed is in `def`; perturbing a slot outside `use` leaves every `def` slot the same).
  - The tree has a primary-opcode root at `lut[0]`, 6 nodes, 4192 `u16` entries (8.4 KB), all nodes one level below the root (`pack_tree` fails the build if a tree ever grows a second level, `decode()` walks exactly one). `l1[64]` is the root with each node's `shift`/`msk`/`base` copied into the entry, so decode is the same two table loads as the ovh decoder. Leaves whose op fixes no bits outside the path carry no `GISA_CHK` and skip the mask/key test; the others test it.
  - **Parity with ovh is proven three ways:** a compile-time `static_assert` in `tests/gisa_test.cpp` that every mask, key, order and name matches `gekko_decode.inc`; 2M random and primary-forced words in the unit test; and a one-off exhaustive run over all 2^32 words (0 mismatches, 3 s on 16 threads). The interpreter now dispatches on `gisa::decode`; `ovh/ovh.py --check` and the `ovh_*` tests stay as the independent cross-check.
  - **Compile time** at `-O2` on a loaded box (`gisa.cpp` / `tests/gisa_test.cpp`, which also includes `gisa_cx.h` and the ovh-parity `static_assert`s): g++ 13.3 1.0 s / 1.3 s, clang 18 1.6 s / 0.3 s, g++ 7.5 (docker, PS3 ppu-gcc stand-in) 2.5-10 s / 4-12 s (two runs at different load). On GCC < 10 (`GISA_RT_TREE`) only the op table and the overlap check are `constexpr`; the tree is built at startup (well under 1 ms) and checked against the keys. Forcing the compile-time tree on g++ 7.5 (`-DGISA_RT_TREE=0`) works but costs 20-30 s for `gisa.cpp`; the real ppu-g++ 7.2 was not measured with this code (the earlier `cxdec` prototype did not finish there in 110 s).
  - GCC 7 rules for constexpr code in these headers: no lambdas, no `continue` in constexpr loops, copy big constexpr arrays into locals before looping over them, and give runtime calls a `volatile` argument so GCC 7 does not try to fold them.
- **Context** (`gc_context.h`). New fields after `resv_valid`: `spr_lr, spr_ctr, spr_srr0, spr_srr1, spr_gqr[8], spr_hid2, spr_wpar` (the hot SPRs are **relocated**, not mirrored: `LR`, `CTR`, `SRR0`, `SRR1`, `GQR(n)`, `HID2`, `WPAR` and `spr_ref(n)` point at them, and `spr[]` slots for them are unused), then `s32 dc`, `u64 scyc` (`sched_cyc`), `u64 snext` (`sched_next`), `u16 mtag`, `u8 exc_taken`, `u8 ileft` (the interpreter's ops-left-in-block counter). `CTX_REACH` asserts keep them in A32 `ldr` reach (+-4095) and ppc d16 reach. Offsets with `CTX_OFS` (LE hosts, the context at base+4): `pc` 680, `msr` 688, `fpscr` 692, `spr_lr` 712, `spr_ctr` 716, `spr_srr0` 720, `spr_srr1` 724, `spr_gqr` 728, `spr_hid2` 760, `spr_wpar` 764, `dc` 768, `scyc` 772, `snext` 780, `mtag` 788, `exc_taken` 790, `ileft` 791 (same on i686 and armhf; ppc64be, context below base: `spr_lr` -5820, `dc` -5764, `scyc` -5760, `mtag` -5744). DEC state (`dec_tick`, `dec_base`, `tb_ofs`) was already in reach. On LE hosts the u64s are 4-aligned at run time like `fpr`, fine for x86 and A32 `ldrd`/`vldr`.
- **D1 layout note.** Guest memory grows down from `mem_base` on LE hosts (word 0 at base..base+3) and the context sits above it at base+4 (`GC_CTX_SIZE` 32 KB); on BE hosts RAM grows up and the context ends at base. Either way the context is outside the guest window, so widening today's 512 MB reservation (`GMEM_WINDOW_SIZE`, `gmem.cpp`) to 4 GB (x86-64) or 1 GB (A32, `bic #0xC0000000`) only grows the guest side and leaves every `CTX_OFS` unchanged; `mem_base` stays the single base register for memory and context. Nothing in P0 assumes the 512 MB mask; the window itself changes in P3/P4.
- **Block-boundary events** (`gekko_int.cpp`): the run loop executes whole guest blocks (sec. 17) and only then runs `sched_run_due()` and `check_interrupts()`. Per op the loop does `decode`, the handler call, `scyc += CPI` and one decrement-and-test of `ctx.ileft` (set to the cap at block start). Everything else that ends a block sets `ileft = 1`, so the decrement hits 0 after that op: `raise_exception` and the halting invalid-op path; the four branch handlers (`blk_end()`, hot, so inline); and the other block enders through a `cpu_op_table` wrapper chosen at compile time from the `gisa_ops.def` flags (`endb<h>` for `F_ENDBLK`, `endb_mtspr` checking `gisa::mtspr_ends`). `ngc_unit jit_prep` runs every op on random words and checks that the table ends the block exactly when `gisa::ends_block` says so. `b .` (0x48000000, the idle loop of most software) is short-cut in the loop: one cycle, pc unchanged, block over, the same result as running `bx` (the old loop got this for free because GCC constant-folded the visible ovh tables on that path; `hb_unlimited3d` spends 92% of its guest instructions there). `exc_taken` is set by the exception paths for the JIT; the interpreter does not read it. `--cpu-exact-events` (`gc_set_exact_events`) restores per-instruction delivery (cap 1). Interpreter cost against the pre-P0 tree (gcc x86-64, callgrind host instructions): 240p menu 3 frames 1.052 G vs 1.089 G (-3.4%), swiss 12 frames 5.686 G vs 5.806 G (-2.1%), unlimited3d 20 frames 8.16 G vs 10.13 G (-19%); the first P0 loop was +11% / +6.3% / about +19%. Wall time for swiss (128 frames, concurrent runs) is within 2% of the pre-P0 tree on gcc and i686; under qemu (40 frames, 2 runs each) armhf is 16% faster and ppc64be equal. Same frame CRCs. On a loaded box the long qemu `hb_*` tests (240p menu, swiss) exceed their ctest `TIMEOUT` for the pre-P0 tree too (swiss 128 frames: armhf 1326 s, ppc64be 804 s against 600 s); run without the limit, armhf `hb_240p_menu(_threaded)`, `hb_swiss(_threaded)` and ppc64be `hb_swiss(_threaded)` give frame CRCs identical to gcc x86-64.
- **Expectation changes.** One: `hw_pi_irq` check 15/16 assumed the external interrupt is taken right after the `stw` that unmasks INTMR. That is not a hardware guarantee (the interrupt is asynchronous), so the test now ends the window with `sync; isync` and accepts SRR0 within the next two instructions; it passes in both event modes. No `hb_*` frame CRC changed.
- **mtag** (`mtag.h`, `mtag.cpp`): `MT_FP, MT_PR, MT_IR, MT_DR` (MSR), `MT_PSE, MT_LSQE, MT_LCE` (HID2), `MT_FPX0` (FPSCR VE/OE/UE/ZE/XE/NI all clear), bits 8-15 the interned GQR-set id (0 = table full, generic psq; `mtag_qid_gqrs(id)` gives the 8 values). Recomputed by `msr_write`, `fpscr_write`, `raise_exception`, `mtspr` HID2/GQR, and reset. Any new code that pokes MSR/HID2/FPSCR/GQRs directly must call `mtag_update()` (or `mtag_gqr_changed()`).
- **Invalidation hooks.** `cpu_if` gained `inval(pa, len)` and `flush()` (null for the interpreter); `cpu_code_inval()`/`cpu_code_flush()` call them when set. `icbi` -> `cpu_code_inval(pa of the line, 32)`; `mtspr HID0` with ICFI -> `cpu_code_flush()` (the bit is stored as before). `gmem_dirty(pa, len)` is called from `g_copy_in`, `g_fill`, L2C DMA, boot stub writes and EFB copies (XFB/texture copies on the GX thread). It only marks pages registered with `gmem_code_mark(pa, len)` (none until a JIT registers code pages), into an atomic 4 KB-page bitmap; the dispatcher calls `gmem_dirty_pending()` / `gmem_dirty_drain(cb)` at entry. `gmem_code_clear()` drops all marks (TCB flush).
- **CR helpers** (`regs.h`): `cr_pack(word)` / `cr_unpack(nibble)` turn the 4 bytes of a `cr` field into its 4-bit value and back with one multiply (host-endian variants), `cr_field_word`, `cr_set_field_word`; `get_cr`/`set_cr`/`cr_get_field`/`cr_set_field` use them.
- **Tests.** `ngc_unit gisa` (parity, fields, use/def, block rules, runtime tree == compile-time tree), `ngc_unit gisa_ud` (`ud()` against the interpreter handlers, every op) and `ngc_unit jit_prep` (block rule incl. cap, branch, mtspr, exception and exact mode; the handler table's block ends == `gisa::ends_block`; CR helpers; hot-SPR mapping; mtag bits, interning; icbi/ICFI hooks through a fake `cpu_if`; dirty-page marking and draining, incl. a gather-pipe burst).
- **Not done in P0 / open.** `vclass` is provisional until the P7 audit against `cpu_ops_*.cpp`. `tw`/`twi` are not `F_ENDBLK`; they end the block only when they trap. `gc_stop_emu` still pokes `sched_next` from another thread (as before), so stop requests land at the next block end.

### 23.2 P1 core as landed

The nir core is in `src/gc/jit/` (module map and contracts in `src/gc/jit/README.md`). It is what the P1 module work (integer lifters, branch/CR/load-store lifters, Braun SSA + cheap passes + irint) builds on.

- **IR** (`nir.h`): the sec. 3.1 operand word and the 16-byte node, as designed. G ops are the gisa ids (`OP_g_<name>` == `gisa::GOP_<name>`), M ops follow. Op rows are `OP(name, level, "signature", flags, eval)` in one `.def` per owner (`ops_core.def`, `ops_int.def`, `ops_brls.def`, `ops_fp.def`), listed by `nir_ops.inc`; the signature string (`"i32 i32 > i32 i1"`, `#ty` immediates, `slot blk ext list`, `?` optional) is parsed at compile time and a bad row fails the build. No `flaginfo` column yet: at M level CA/OV/SO and CR fields are explicit values, and dead flags are a G-level side array (`nfn.dead`, `NF_NO*`).
- **Arena**: one fixed allocation per compile context (8192 nodes, 256 blocks, 256 guest insns, 4096 pool words, 256 KB pass scratch), reset by `rgn_form`. Blocks are built as chains and laid out into `seq` by `nb_end` (a pass is a streaming rewrite: `nb_begin`, `nb_keep`/`nb_add`, `nb_end`); garbage nodes stay until the next compile. Overflow sets `nfn.oflow`; the compile then falls back to the interp profile.
- **Text form** round-trips (`print(parse(print(f))) == print(f)`, node ids kept). The parser is in the core (tests and tools use it), not a test-only TU.
- **Region former**: guest blocks end exactly where the interpreter ends them (`gisa::ends_block`, cap 64, 1 with `--cpu-exact-events`). A block that runs into another block's head goes on through its instructions (the interpreter's block doesn't end there, so they are in the region twice), and a non-entry block that would not fit whole is not formed. Light profiles take one guest block; `irint_full` follows direct targets and fall throughs (no calls) up to 16 blocks / 255 insns, with loops. In test mode a mid-block `b .` ends the region with `EK_STOPB`, so the stop happens where the interpreter's does.
- **Time in irint**: per-block charging as in sec. 17: a `gblk` at every guest block head tests `sched_cyc >= sched_next` (an event exit there needs nothing more, the context is canonical at block boundaries) and charges the block's length; time-observing nodes (`mftb`, DEC, MMIO) see `end - len + ofs`, exits refund what was not run and set `ctx.dc`. Same delivery points as the interpreter.
- **Lifter core**: G block -> M block with the same id, `gblk` at its head, then per insn a module lifter or `interp`. An interp'd block ender exits through `exit_npc`; an open block gets its fall through. SSA is Braun et al. on lift (`ssa.h`, `P_SSA`): phis at merges and loop heads, the entry's live-in loads in a preheader (block 0), writes stored before every terminator and helper.
- **`--cpu irint`**: the interpreter's dispatch loop over regions, a 16 MB code cache keyed by `(pc, mtag, region flags)`. The cache re-reads a region's words at every entry and recompiles if they changed, so it needs no invalidation for correctness: the `inval`/`flush` hooks only count (libogc flash-invalidates the icache through HID0[ICFI] many times a frame; dropping the cache there made gl2gears 8x slower). Only ctrack's blacklisted seeds drop it (`irint_cache_drop`). `ctest -L irint` runs all `hw_*` tests under it.
- **Differential fuzz** (`tests/jit_fuzz.h`): interpreter vs lift + irint per profile, single ops and straight-line sequences, whole cpu context + a 192 KB RAM window; it checks that it catches a wrong lifter.

### 23.3 P1 as landed

- **Lifters**: every integer op (`lift_int`, `ops_int.def`: XER CA/OV/SO as `i1`, cr0 from `cmp4s`, the dead-flag bits honoured, fold on emit so `lis`+`ori`/`addi` is one const, the rlwinm idioms, carry chains as SSA values; `tw`/`twi` stay interp), every branch / CR / SPR / system / cache / integer load-store op (`lift_brls`, `ops_brls.def`: all BO forms with CTR, in-region edges and `BF_EXIT` side exits, loads/stores through `gptr` with the slow path, constant-ea MMIO and gather-pipe stores, `rdtime` for exact TB/DEC mid-block, `lmw`/`stmw`/`lswi`/`stswi`/`lwarx`/`stwcx.`/`dcbz`/`icbi`). `sc rfi mtmsr mtsr(in) mfsr(in) eciwx ecowx lswx stswx dcbz_l`, block-ending and side-effect `mtspr`s (HID2, WPAR, THRM1/2, supervisor SPRs in user mode) and all FP/PS stay `interp` nodes.
- **Passes** (`passes.h`): `P_gdead` (G-IR flag liveness, D15 at `gblk` heads only, trapping insns keep all flags live), `P_ctrack` (copy/select/phi propagation, pure folding, cbr folding, r2/r13/`so=0` seeds with `EK_PRECOND` entry guards and a blacklist after 4 failures), `P_dce`, `P_ossa` (out of SSA, sec. 10.1: homed phis become `ld_slot`, other cross-block values get synthetic slots). Profiles: `irint_noopt`, `irint` (default), `irint_full` (multi-block regions, loops), `irint_interp` (the fallback).
- **Tests**: ctest `jit_fuzz` (label `jit`: `ngc_unit nir jit_fuzz jit_int jit_brls jit_ssa`, the op / sequence / random-program differential fuzz against the interpreter over every profile), `ngc_unit_irint` (the whole unit runner, `cpu_core` included, on `--cpu irint`), `hw_*_irint` (every hw test) and `hb_*_irint` (every homebrew frame-CRC test, inline, native only), all under label `jit`. Every one passes with the interpreter's CRCs, FP/PS included through `interp`.
- **Speed**: irint is the oracle, not a fast path. Lifting + passes + IR interpretation run 1.0-3.5x the interpreter's time on the homebrew; the slow cases, `3D_CubedTileDemo` (3.5x) and `240p_menu` (2.4x), are open; the code cache makes compile cost negligible once the ICFI flushes only count.
- **SMC**: irint's only invalidation is the entry check (a region's guest words are compared on every entry; `inval`/`flush` only count). Plain stores, `dcbst`/`icbi`/`isync` and DMA writes over code that already ran are seen from the next entry on. A region that stores over its own later words keeps running the old words until it exits, where the interpreter runs the new ones at once (on hardware without `isync` either can happen). This is the one known divergence and `jit_brls` pins it.
- **Not yet**: TV hooks, `site` ids / fastmem annotations (P3), the hreg / annotation side arrays, `flaginfo` column, exit-tail merging in `P_ossa`, a const-tracking source for MMIO ops beyond a visible constant ea.

### 23.4 P2 core as landed

The framework the three P2 modules (ra, x64, rt) work in, on disjoint files (`src/gc/jit/README.md` has the map). Written before the modules landed; sec. 23.5 is the state after them.

- **Pipeline** (`jit.h`, profile `jit`, target `kJitX64`): `gdead lift ctrack dce ossa x64_legal x64_sel ra x64_peep`, then `x64_emit` into an `rt_bld` and `rt_end` publishes the `jblock`. `jit_lower` stops after the passes (tests, lockstep reports), `jit_compile` emits. A pass fails through `nir_fail(f, fmt, ...)`; `pm_run` returns `"<pass>: <msg>"` and gives no props for a failed pass.
- **H level** (sec. 3.1, 12.1): H rows are nir rows (level `L_H`, `OP_H_FIRST` on), in `ops_h.def` (generic: `h_copy h_const h_fill h_spill h_ldctx h_stctx h_gblk h_interp h_br h_exit h_exit_npc h_exit_ind`) and `ops_x64.def` (`x64_*`, x64 module). Each row has a constraint string (register class, fixed register, tied result `=k`, named clobbers, `! call`) and flags (`HF_WF` writes host flags, `HF_RF` reads them, `HF_REMAT`, `HF_CALL`, `HF_RA`), parsed at compile time into `kHops` (`hreg.h`). `P_HIR` marks a region of H nodes only; the validator then runs `h_validate` (target rows only, a flags reader has a flags writer before it in its block, and with `P_RA` the register classes, fixed and tied registers).
- **Register descriptions** (`hdesc`, constexpr): banks of units (alloc / callee-saved masks), classes over a bank, type -> class, base register, frame register, scratch per bank, spill slots. `kX64`: GPR class `g` (r15 = `mem_base`, rsp; 14 allocatable, rbx rbp r12-r14 callee saved), XMM class `x` (xmm0-14, xmm15 scratch), 64 spill slots in the frame. `ctx.dc` stays in memory (`sub [r15+dc], len` at `h_gblk`).
- **RA contract** (`ra.h`): operands stay `K_VAL`, the register of each value is the side array `f.hreg[id][res]` (text form `hr=rax`, `@rax` operands for hand-written tests); spill code and remat are `h_spill`/`h_fill`/`h_const` nodes RA inserts; smaps are a pool list per node (`f.smap[id]`, empty in P2, P3 fills them). `ra_validate` is the module's dataflow check, run by `pm_run` under `NGC_JIT_VALIDATE` once `P_RA` is set.
- **Select skeleton** (`x64_sel.cpp`, the x64 module grows it): native rows for the core ops (`const copy ld_slot st_slot gblk interp br cbr exit*`) and an **evcall fallback** for every other M op with an `eval` and at most one result: `x64_evcall a0, a1, a2` (rdi rsi rdx -> rax) with the op and its M aux in a pool word; rt's evcall stub applies the op's time / pc / exception rules (as irint does for the node). Every region the lifters make selects today; the native rows replace evcalls op by op.
- **Encoder base** (`x64_enc.h`, `x64_enc.def`): rows like `"W? 81 /0 id"` parsed at compile time, one `x_enc`, typed emitters (mov/alu/test/lea/shift/neg/not/setcc/movzx/push/pop/call/jmp/jcc/ret), a `cbuf` with rel32 patch points. `ngc_unit jit_x64` checks 49 encodings against known bytes on every host and against `llvm-mc --show-encoding` where it is installed (44 texts).
- **Runtime API** (`rt.h`, rt module): TCB (24 MB, W^X or RWX fallback), `jblock` table by `(gpc, mtag)`, `rt_run` (dispatcher until something needs C: miss, time, exit, `RT_MISS / RT_TIME / RT_EXIT / RT_DONE`) and `rt_step` (one block), BL-trick exits linked by patching, the site emitters `rt_x64_gblk / exit / exit_npc / exit_ind / evcall / interp` the x64 emitter calls, `rt_inval` / `rt_icfi`, smaps lookup `rt_find_host`. Header comment = the contract (frame, time, self-modifying code).
- **`--cpu jit`** (`cpu_jit.cpp`): the irint dispatch loop; per region `rt_lookup` or `jit_compile`, else irint (`irint_region`); exact events always irint; `EK_PRECOND` exits handled as irint does (guard count, ctrack blacklist -> flush). Stats and fail reasons at exit. Other hosts: `--cpu jit` and `--jit-lockstep` print an error, exit 2; the jit code still builds and its host-independent tests run.
- **Lockstep** (`lockstep.cpp`, `--jit-lockstep`): per guest block, the interpreter first with every insn checked replayable and its stores' old bytes logged (RAM only, no `MF_EC`, `mtspr` only to context SPRs), rollback, the jit side, then compare the CPU context (to `cp`, minus `dc ileft exc_taken`) and the stored bytes. In lockstep every region is one guest block on the light profile. A divergence prints `jit-lockstep: diverged at <pc>`, the words, the fields, the region IR (`jit_lower`) and the host code (`jit_dis`, objdump when installed), stops, exit 3. Non-replayable blocks (MMIO, external control) run on the jit side alone (counted as skipped).
- **Tests**: ctest `jit_p2` (`ngc_unit jit_core jit_ra jit_x64 jit_rt`, label `jit`, every host), x86-64 only (label `x64`): `ngc_unit_jit`, `hw_*_jit` (every hw test), `hw_*_lockstep`, `hb_*_jit`, `hb_*_lockstep` (sec. 23.5 has the final set). `jit_fuzz`'s `fz_cfg.jit` runs lift + lower + rt on every fuzz state too (skipped while the back end can't, counted).

### 23.5 P2 as landed

`--cpu jit` runs translated x86-64 code for every region the lifters make: 0 compile failures and 0 irint runs on every hw test and homebrew program (`jit_p2` and every `x64` ctest, `ngc_unit_jit` and the lockstep runs included, fail on a `jit : N x <reason>` line, so a fallback shows up as a failure; the codegen fuzzes in `jit_core`, `jit_x64` and `jit_rt` fail on any region they could not compile). irint stays as the safety net for a region that fails to compile, and runs `--cpu-exact-events` (no exact variants in translated code, sec. 17). FP/PS run as `interp` calls; memory goes through helper calls (D1 fastmem is P3).

- **Lowering** (`x64_sel.cpp`, `x64_emit.cpp`, `ops_x64.def`): every integer, CR, XER, branch and SPR op the lifters make has a native row; memory, time and rare ops (`sar_ca` with a register count, the MMIO / gather-pipe rows, `lwarx` / `stwcx.` / `dcbz`, `mftb` / DEC) are evcalls. Compares are deferred to their consumer (`cmp` + `jcc`, `setcc` straight into the cr bytes, flags reused while nothing wrote them); guest CR slots keep the context's byte-per-bit word (`x64_crpack` / `x64_crunpk`, one `imul`). Carry chains use `bt` + `adc` / `setb`. Peephole: `h_copy` + `add` / `shl 1..3` -> `lea` when the flags are dead. Layout: entry, body, then exit blocks as the cold part; a sizing dry run picks rel8 / rel32, a block that comes out larger is emitted again with long branches.
- **NRA v2** (`ra.cpp`, sec. 12): hex-emu's backward per-block scan with Belady eviction, remat, spill to home (unmodified `h_ldctx` values, and values already stored by `h_stctx` that nothing wrote since; frame names survive calls), dropped dead const / load defs, callee-saved preference for values live across calls, fixed / tied / clobber constraints from the row strings, unit-mask banks (nothing x64-specific in the code; the tests also run a 6-GPR / 2-XMM description). `ra_validate` (sec. 12.8) simulates registers, spill slots and context slots per block and checks every use, kill bits, fill / refill sources, spill-once, slot ranges, smap entries; three injected allocator bugs were each caught on 60-95% of random regions. It runs under `NGC_JIT_VALIDATE=1` and in `jit_ra`. smaps exist only for WEAK operands, which nothing produces yet, so they are empty in P2; name pinning (sec. 10.1 pass 3) is not done.
- **Runtime** (`rt_*.cpp`): 24 MB TCB in `.text` (section `.text.ngc_rt_tcb`) remapped RWX, mmap RWX fallback (logged, `NGC_RT_MMAP=1` forces it, far calls through veneers); stubs emitted at init (no asm files). Blocks are keyed by physical address + `mtag`; each block starts with one `cmp dword [r15-pa], word; jne stale` per guest word, so correctness never depends on HID0[ICFI] (counted only) and a changed block is caught at its next entry. Exits are `call stub_link; dd gpc; dd kind|blk` records patched to `jmp`/`jcc` targets (the BL trick, sec. 14.3); `rt_inval` (icbi, the dirty-page drain) retires a block only if its words changed and unpatches its in-links. Timing as sec. 17: `cmp [dc],0; jle tail; sub [dc],len` at each guest block head (test first), refunds on early exits, `sched_cyc = dcref - dc - rem` materialized for timed calls. Calls go to the leanest C side their record allows: per-op template copies for pure (`ev_t`) and timed (`evt_t`) evals, `evm_t` for RAM loads / stores (straight to guest memory, only MMIO takes the timed path), `rt_c_call` (returns `{v, x}`, `jnz stub_cont`) for ops that may leave the block (traps, interp nodes, sync stores). Indirect branches look up a hash (inline caches are P3).
- **SMC**: a sync store (`dcbz`) or an `interp` store into a later word of its own block retires the block and the rest of the guest block runs on the interpreter (the interpreter's result, case (d)). A plain native store (`stw` ...) into a later word of the running block is not a sync site: dirty guest values live in host registers and there are no smaps there, so the block finishes on its old words (as irint, sec. 23.3) and the entry check catches the change next time. `jit_rt` pins both (own later word via `stw`: interpreter 4, jit 3; via the interp'd `stfd`: 6 / 6).
- **Idle skip**: a `b .` at the dispatcher sets `sched_cyc = sched_next` in all three cores (interpreter, irint, jit) instead of looping one cycle at a time; nothing runs in between, so the result is the same as one cycle at a time (frame CRCs unchanged). A `b .` reached inside a block (after other ops, `sched_cyc` may be past `sched_next` already) is one cycle and ends the block, as before: the interpreter skips only while `sched_cyc < sched_next` (the first version skipped there too and moved guest time back by up to 63 cycles), the jit and irint charge it with their block and skip at the next dispatch. `jit_rt` sweeps an event over `5 x addi ; b .` and checks interpreter and jit deliver it at the same time. It was 92% of the jit's host time on fbo (626 M dispatcher iterations in 80 fields) and makes the interpreter faster too (fbo, null gx, 600 fields: 6.96 s -> 0.82 s).
- **Lockstep**: every hw test (`hw_*_lockstep`), 240p's libogc init (`hb_240p_lockstep`) and every frame-CRC program but swiss (`hb_<program>_lockstep`) run in ctest, 0 divergences. Swiss was run once by hand: 518 M blocks, 515 M checked, 0 diverged (39 minutes). `jit_core` checks that lockstep catches a wrong lifter on the translated side and prints its report (IR + host code).
- **Tests** (ctest): `jit_p2` (every host: `jit_core` (rows, descriptions, text round trip of H-IR, select, the jit fuzz, lockstep), `jit_ra` (validator negatives, adversarial and random regions on two descriptions, an execution fuzz), `jit_x64` (75 encodings against `llvm-mc` where installed, known bytes always; every safe gisa op and integer / memory / carry-chain sequences through lift + select + ra + emit + rt against the interpreter), `jit_rt` (step, timeouts, refunds, link / unlink, inval, stale entry, calls, stores, exceptions, SMC, a differential fuzz)); x86-64 only (label `x64`): `ngc_unit_jit`, `hw_*_jit`, `hw_*_lockstep`, `hb_*_jit`, `hb_*_lockstep` (240p's mmio-trace init and the frame-CRC programs, inline gx). Elsewhere `--cpu jit` exits 2 and the runtime tests skip.
- **Fixes found in review**: the `lea` peephole fused `h_copy d <- s ; add d, d` (ra gives both operands of `add rD,rA,rA` the copy) into `lea d,[s+d]`, reading `d` before the copy wrote it (a miscompile of ordinary code, wrong CA / CR0 downstream); it no longer fuses that pair, `jit_rt` runs the two found sequences and its fuzz also draws operands from short register pools (r3-r5, r3-r8) so values chain. A const-track guard failing in a block entered through a link with an event due ran the guest block before the event; the guard exit now returns to the dispatcher first when `sched_cyc >= sched_next` (nothing of the block ran or was charged), `jit_rt` checks it against the interpreter. The interpreter's mid-block idle skip (above). `ra_validate` checked a home refill of a load ra dropped against the slot as it was at the refill, so a write between the load and the refill was not caught: ra now leaves the node that followed a dropped load in its aux and the validator loads the slot there; it also keeps its own list of rows that write guest state instead of calling ra's `ra_gwrite` (`jit_ra` has both cases, and an injected bug in either ra check now fails it). The codegen fuzzes counted a region the back end refused as skipped and passed; they fail on it now.
- **Fixes found integrating**: `hreg.cpp` didn't compile under gcc `-fsanitize=undefined` (a null `hdesc*` compared in constexpr code; the generic rows take an empty description now); lockstep read its partial context snapshot as a whole `gc_context` (UBSan); the lift / select scratch cleared ~250 KB per compile (`ssa_st.cur` is cleared per block on first use, the counted arrays not at all, select clears `f.nn` entries); `jit_core`'s fuzz and lockstep start the runtime so they test translated code.
- **Measurements** (gcc x86-64, a shared box at load 12-45, so wall times are noisy; host instructions from callgrind are not):

  | program (null gx, inline) | fields | interp Ir | jit Ir | jit / interp |
  |---|---|---|---|---|
  | swiss (lzma unpack, integer + memory) | 40 | 20.03 G | 4.47 G | 0.22 |
  | gl2gears | 100 | 7.43 G | 5.26 G | 0.71 |
  | unlimited3d | 400 | 8.53 G | 7.32 G | 0.86 |
  | 3D_Light1 (FP-heavy, interp calls) | 60 | 11.03 G | 11.39 G | 1.03 |

  Wall time, 600 fields with the null gx backend (cpu bound), interp / jit: swiss 29.7 / 23.6 s, Light1 17.3 / 9.5 s, Light2 17.0 / 13.1 s, gl2gears 8.2 / 3.8 s, sample3 8.6 / 6.6 s, CubedTileDemo 4.8 / 3.5 s, 240p 3.5 / 2.3 s, unlimited3d 1.7 / 1.3 s, cube_tex 1.1 / 0.7 s, fbo 1.0 / 0.7 s; Light3 and Light4 equal, sample4/5 (~0.5 s, compile bound) jit slower by ~0.1 s. The ctest frame-CRC runs (sw gx) are dominated by the rasterizer and short: jit and interpreter within noise of each other (e.g. swiss 128 fields 20.4 / 17.2 s, fbo 5.3 / 4.9 s). Where the jit is not clearly faster the time is in FP/PS `interp` calls (`rt_c_call` + the interpreter's FP handlers are ~45% of Light1) and in compiling short runs; translated integer code itself is a few percent of the profile. The callgrind rows are short runs (60-400 fields) where compiling is a large share, so they understate the jit against the 600-field wall times; the wall times swing by up to ~1.5x between runs on this box. Re-measured after the review fixes (same box, 600 fields, null gx, interp / jit): swiss 28.4 / 15.3 s, 240p 6.1 / 4.0 s, gl2gears 7.2 / 4.1 s, unlimited3d 1.9 / 1.4 s, fbo 1.4 / 1.1 s, Light1 13.6-18.8 / 9.5-13.2 s (about 1.4x over three runs each), Light2 10.2-10.6 / 10.1-12.9 s (equal or slower). So: clearly faster on integer / memory code (swiss 4.5x in host instructions, about 2x wall), modestly faster to equal on FP-heavy code (Light1 about 1.4x, Light2 equal), where the time is in `interp` calls; P3's FP lifters and inline RAM access are where the rest is. (The fixes changed codegen only for `add rD,rA,rA` after a copy: fbo 9365 `lea` pairs against 9.3 K before.)
  - Compile time: 8-11 us per region to lower (all passes) and 2.5-3.5 us to emit (fbo: 7742 regions, lower 61-85 ms, emit 15-27 ms across runs); before the scratch-clearing fix lift + select spent ~60% of their time in `memset`.
  - Code size: 47.8 host bytes per guest instruction in the TCB (fbo 2.14 MB for 44.8 K guest insns), of which ~11 B is the per-word entry check and the rest body, exit records and timeout tails.
  - RA (fbo, 7742 regions, 188 K H nodes): 971 spills, 1524 fills, 81 remats, 2546 home refills, 20325 copies (mostly two-address `add` on a base that lives on), 1721 dropped dead defs, max 14 live GPRs. Select: 162 K M nodes, 13.4 K evcalls, 10.9 K compares fused into flags, 9.3 K `lea` pairs. `--cpu jit` prints these at exit.
- **Deviations / open**: smaps empty (no WEAK operands yet), so precise state at a plain native store is not available (the SMC note above); unused results of non-const rows still get a register; name pinning not done; `sar_ca` with a register count is an evcall; per-op `ev_t` / `evt_t` template copies are ~2x the M op count of small functions; the gather pipe writing over its own block was not exercised.

### 23.6 P4 as landed

P4 was done before P3, at parity with P2 (the spec is `docs/dynarec/A32.md`, its A.16 the state as landed): the A32
back end for the MiSTer's Cortex-A9 runs translated code for every region the lifters make, with the coverage x64 has
in P2 (native int / CR / XER / branch / SPR / time-check rows; evcalls for memory, MMIO, time and the divides, since
the A9 has no SDIV / UDIV; FP / PS `interp` calls). NRA v2 runs unchanged on `kA32` (r11 = `mem_base`, r10 = `dc`,
12 GPRs, d0-d30); rt is split behind host hooks (`rt_x64.cpp`, `rt_a32.cpp`, the shared C side `rt_call.cpp`) and
x86-64's emitted bytes are unchanged. Not in P4 (as on x64): the 1 GB window / fastmem, veneers (C calls are `bl` or
`movw/movt ; blx`), smaps, name pinning. Under `qemu-arm -cpu cortex-a9` every hw test and every homebrew program
ctest registers there passes on `--cpu jit` with the interpreter's frame CRCs, and every lockstep run is clean (A.16
has the numbers; under an emulator ctest leaves out unlimited3d, 400 fields, and swiss's lockstep as on x64). The
MiSTer launcher defaults to `--cpu jit` in a new config; the board numbers (speed, compile budget next to the GX
thread) are still to come.

### 23.7 P3 fastmem (A32) as landed

The A32 half of sec. 15.1 - 15.3 (spec: `docs/dynarec/A32.md` A.17): the 1 GB window with a guard, `a32_fld*` /
`a32_fst*` rows for `ld8 ld16 ld16s ld32 st8 st16 st32` (`bic ip,ea,#0xC0000000` + one access below r11, flag
neutral, no call clobbers), SIGSEGV / SIGBUS -> `s_fmslow` -> resume (sec. 15.3 A32 amendment), per-pc
`HINT_SLOWMEM` + retire -> the check form on recompile. Byte-reversed accesses, `lwarx` / `stwcx.`, `dcbz` and `al4`
stay evcalls; hptr / constant-address forms (sec. 15.2) and the locked cache mapping are later steps. x86-64 is
unchanged (512 MB window, check form). Merge note for the guest-RAM-window work (`gmem_fast`, a WC view for 0xC):
while `gmem_fast == 0` either mprotect the RAM part of the window (RAM faults then go through `rt_c_fmslow` into
`mem_*`, with no hint / retire, which is why hints are only set for a pa outside RAM) or compile every site in the
check form (`a32_fm_ok` is the one predicate, keyed by rfl, with `rt_flush` on change). The `bic` fold maps 0xC onto
the cached RAM view, so 0xC can't reach a WC view through the window: keep known-0xC bases on the check form, or a
2 GB window with `bic #0x80000000` (8 -> 0, C -> 0x40000000 = a memfd second mapping of RAM, E -> 0x60000000) if 2 GB
reserves on the DE10.

## 24. Risks
1. **A32 register pressure:** 12 GPRs minus up to 6 pins; K is adaptive, to be measured. FP: 32 D registers hold 16 lane pairs.
2. **Compile stalls on the A9** while the second core runs GX. Mitigation: tiering, caps, and compile on the Nth dispatch.
3. **A9 VFP:** denormal behaviour with FZ off, and `vmrs` latency, both affect NaN-check placement. Micro-benchmark first.
4. **Segment aliasing** (0x4<->0x0) on A32. The masked-pa slow path must pass segment bits to `_vmem`; verify.
5. **PS3:** RWX in `.text`, ELFv1 descriptors and pointer width, 64-bit CA/CR0 semantics, and the GCC 7 constexpr limits (runtime fallback exists) all need confirming on hardware or SDK.
6. **Two independent semantics** (interpreter and lifter) can drift. That is intentional, so the op fuzz runs on every PR.
7. **Smap complexity.** Fallback: a debug mode that flushes dirty names before every site, compared against smap mode.
8. **Event latency.** Events can wait up to 63 instructions (the block cap) or a long branch-free run. Hardware has no instruction-exact interrupt timing either; tests that relied on it were made robust (sec. 23.1). `--cpu-exact-events` keeps the old per-instruction delivery in the interpreter for bisecting.
9. **Patching thread-safety:** patches happen only on the CPU thread. With a worker compiler, publish after flush plus `dmb ish`, and never patch live code cross-thread [EM sec. 3.9].

---

## 25. Owner decisions

D1 accepted. D2-D15 accepted as recommended. D16 replaced (see sec. 17): no exact variants, no interpreter tails; the interpreter adopts the JIT's block-boundary rule.

| # | decision | recommended | alternative(s) | trade-off |
|---|---|---|---|---|
| **D1** (accepted) | fastmem window size (changes the prior "512 MB" decision) | x64 4 GB no mask; A32 1 GB with `bic #0xC0000000` | keep 512 MB plus an explicit segment check on every access (+2-3 instructions); or 512 MB and accept the 0xE->RAM alias (incorrect) | correctness of locked-cache accesses vs address-space use on 32-bit MiSTer |
| D2 | A32 sub-word bias | `sub t,rbase,t` + `ldrh [t,#2]` (2 instructions) | pin `rbase+2`/`rbase+3` (costs 2 GPRs out of 12) | register pressure vs 1 instruction per halfword/byte access |
| D3 | context hot-SPR placement | hot-SPR mirror in the first 4 KB | second pinned `ctx_hi = base+4096` | one-time re-layout vs a GPR permanently lost |
| D4 | TCB placement on Linux | owner's 24 MB inside `.text` (kept) | `mmap` adjacent to `.text` [A] (smaller SD-card binary; still needs veneers) | decision as made vs binary size; PS3 must stay `.text` |
| D5 | fault recovery | retire + generic save-all slow-path stub (sec. 15.3) | [B] in-place `ldr->bl stub[kind][rt][ra]` rewrite with an ~8 KB stub matrix; [A] emulate inside the signal handler | simplicity vs faster per-site recovery; in-handler emulation is fragile with `gp_burst` blocking |
| D6 | guest IR materialization | materialized G-IR [B] | fused lift into the builder, recording G-IR only for dumps [A] | shared dead-flag + PS3 virtualizer input vs one fewer pass |
| D7 | tiering | light tier 1 + full tier 2 on A32; full-only option on x64 dev | full-only everywhere [B default] | compile latency on MiSTer vs a single code path while debugging |
| D8 | FPR representation in mid IR | lane-split slots `ps0[i]/ps1[i]` [A] | whole-pair `T_F64X2` values, legalized to 2xf64 on A32 [B] | free scalar code and dead-lane elimination vs natural x86 `pd` codegen |
| D9 | lifter source | independent lifters + recipes (differential value) | templated dual-semantics shared with the interpreter [NDC sec. 3 proto] | bug-catching vs a single source of semantics |
| D10 | default FP accuracy on MiSTer | level B (NaN/denormal slow paths, deferred FPRF) | A exact (slow); C fast (games that tolerate it) | speed vs bit-exact `fp_*`/`ps_*` |
| D11 | return prediction | context ring, 8 entries | host `bl`/`ret` with LR validation; 16 entries | simplicity vs host RAS hits |
| D12 | PS3 upper-word invariant | keep pinned guest GPRs sign-extended (extsw after V_COPY ops that can overflow) | never trust 64-bit Rc/CA; always `cmpwi` / explicit carry | cost spread over ALU ops vs cost on flag consumers |
| D13 | x86 emitter | fresh hand-written core | vendor xbyak (BSD-3, header-only) | no dependency vs less code |
| D14 | PS3 pin set | static global map chosen per game or by heuristic | per-region usage-count pinning (as on A32) | near-zero compile vs adaptivity; global map simplifies linking |
| D15 | dead flags at event delivery | flags dead in the continuation are not in smaps, so a handler that reads the saved CR, XER or FPSCR may see stale bits; `NGC_JIT_STRICTFLAGS=1` makes event-capable sync sites read all flags (lockstep, debugging) | strict always: dead-flag elimination stops at every block head and every helper call | speed of flag elimination across loop heads vs bit-identical saved CR in handlers |
| D16 (replaced) | event tails | ~~interpreter for the first tail hit, then a lazily built per-instruction-checked exact variant~~ | owner: events only at guest block boundaries in the interpreter and the JIT alike; no tails | event latency of up to one block vs code size and complexity |

---

## 26. Requirements traceability

| requirement (source) | addressed in |
|---|---|
| Emitters for x86-64 and arm32, inspired by nullDC, nullDCe, reicast, xbyak, hex-emu (brief) | sec. 13 (cores, rows, fixups, pools), sec. 14.3 (hex-emu exit records), [EM]; prototype `emit_proto/` 41/41 |
| Efficient multi-level IR: guest, mid, host ops in the same format (brief) | sec. 3 (one 16 B node, level per op), sec. 4, sec. 5 |
| Optional SSA; no SSA at source; SSA reconstructed on lifting (brief) | sec. 3.1 (`K_SLOT` vs `K_VAL`), sec. 6.4 (Braun, trace mode, slot mode) |
| Opt passes on mid IR as needed (brief) | sec. 9 (M1-M10, profile-selected) |
| High-level IR annotations (brief) | sec. 3.5 (`nann`), sec. 8, sec. 9 (memclass, fpfacts) |
| Lowering passes to host IR with regalloc and peephole (brief) | sec. 10, sec. 12, sec. 13 |
| Regalloc based on the owner's hex-emu RA (brief) | sec. 12 (NRA v2: properties kept, each fix), sec. 10.1 (Pass 1 via out-of-SSA names, Pass 3 via name pinning) [HX] |
| Look at FEX-Emu for smarts (brief) | dead-flag table sec. 6.3, register cache sec. 6.4, const ring, kill bits sec. 3.1, SRA affinity sec. 10.1, Belady sec. 12.2, InstructionCountCI sec. 21.7, pc map sec. 13 [FEX] |
| Table-driven decoders, more elegant with constexpr constructors (brief) | sec. 6.1 gisa; prototype `cxdec/` (ovh parity, fuzz, GCC 7 dual mode) |
| PS3 profile: guest -> guest IR -> virtualizer + light opts -> host IR -> host bin, *much lighter* (brief / user request) | sec. 2, sec. 2.1 `ps3_pipe`, sec. 19; PS3 budget column sec. 1 (no SSA, pre-coloured V_COPY bypasses select and RA, scheduler only when hot); light pipeline reused as tier 1 (sec. 2.2) |
| ppc64 host backend in scope (brief) | sec. 13 (spec-driven encoder), sec. 19, D12/D14 |
| Inspiration only from nullDC-family; fresh MIT; licenses noted (brief) | sec. 27 |
| Negative addressing, `base - pa + (4-N)`, BE forward (prior decision) | sec. 15.2, sec. 15.4, sec. 19 |
| Context at `[base+off]`, FPRs within vldr reach (prior decision) | sec. 2/sec. 12.1 (`rbase` = mem+ctx), P0 hot-SPR mirror, D3 |
| 512 MB fastmem window (prior decision) | sec. 15.1, **D1** (change proposed, with reason) |
| Interpreter uses explicit checks (prior decision) | unchanged; JIT explicit-check form sec. 15.4 reuses `mem_ram_pa` |
| FPR model: ps0/ps1 as f64 pair, LE {ps1,ps0}; f32 round on writeback; armhf = 2 D regs (prior decision) | sec. 3.4, sec. 10.5, sec. 15.2 (`lfd` lane order), D8 |
| Signal-handler hotpatch for fastmem faults (retire + recompile) (prior decision) | sec. 15.3 (precise exit, dc untouched), D5 |
| Inline caches (prior decision) | sec. 14.4 (incl. invalidation on retire) |
| Runtime values as initial metadata + const propagation/folding (prior decision) | sec. 8; **all profiles, PS3 included**: seeded G const-track sec. 6.3, sec. 19 step 2; full: sec. 6.4 fold-on-emit, sec. 9 M1 |
| Block preconditions hoisted to entry blocks (prior decision) | sec. 8 (mtag + relmask + entry guards); **all profiles**: sec. 6.3 item 4, sec. 19 step 2; full: sec. 9 M5 |
| Strength reduction (prior decision) | sec. 9 M6 (incl. A9 divide by constant) |
| BL trick to shared stubs with reverse lookup from LR (prior decision) | sec. 14.3, sec. 10.7 (`stub_call` records), sec. 17 timeout stub |
| 24 MB TCB inside .text remapped RWX (prior decision) | sec. 14.1 (kept), D4 |
| Later: wasm-jit backend, AOT static recompiler (Ghidra) (prior decision) | sec. 20, sec. 3 POD serialization, relocs sec. 13 |
| Threads only via plat.h (prior decision) | sec. 1 (no globals, reentrant `jit_ctx`), sec. 18 (GX-thread dirty bitmap), sec. 24.8 |
| Targets x86-64, wasm, PS3, MiSTer primary (prior decision) | sec. 12.1 table, sec. 15, sec. 19, sec. 20; P4 is the first non-dev host |
| drk 2006 style, clang-format pinned (prior decision) | sec. 1; terse X-macro tables, bit-pattern rows (style itself is applied at implementation time) |
| No edits to the nullGC repo in the design run (brief rule) | honoured then; P0 is the first tree change (sec. 23.1) |
| Bit-exact with interpreter, test suites usable (implied by tree and tests) | sec. 17 (block-boundary rule shared with the interpreter, per-block charge, refunds), sec. 10.4/sec. 10.5 (CR conditions, FP vs `cpu_ops_fp.cpp`), sec. 21; one documented relaxation, D15 |

## 27. Provenance and licenses
All proposed code is fresh MIT (holder skmp).

| source | license | use |
|---|---|---|
| hex-emu NRA / SRA | owner's own lines; repo MIT | ideas reimplemented |
| FEX | MIT | inspiration |
| xbyak | BSD-3 | reference only; not vendored (D13) |
| xbyak_aarch64 | Apache-2.0 | API ideas |
| vixl helpers in FEX | BSD-3 | not used |
| nullDC / nullDCe / reicast / nulldc3 | owner lineage, mixed or no license | inspiration only, per the brief |
| reicast x64 backend | GPL-tainted (flyinghead) | ideas only |
| NotDC-PS3 | GPL-3 | hazard knowledge only |
| nulldc-360 | GPL | ideas only |
| binutils `ppc-opc` | GPL | not used; llvm-mc and objdump are test-time tools |
| Dolphin | GPL | not consulted |

## 28. Review log (revision 2; revision 3 owner decisions at the end)

Two adversarial reviews were run: **owner fidelity** (O1-O9) and **technical feasibility** (F1-F15). Every point was checked against `NewRegisterAllocator.cpp` or the nullGC sources before it was applied. All points were accepted, some with a different fix from the one proposed. No point was rejected outright.

| # | point | outcome | where |
|---|---|---|---|
| O1 | cross-block SSA values had no rule (Pass 1 dropped) | accepted, fix (b): out-of-SSA turns every cross-block value into a name; unpinned names spill at the def and fill once per block (= Pass 1); exit-tail merge keeps CR uses local; validator rule; sec. 22 redone. Fix (a) alone was not taken, because (b) subsumes it and gives pinning one mechanism | sec. 10.1, sec. 3.6, sec. 12.2, sec. 22 |
| O2 / F10 | Belady backwards | accepted: `prevref` per operand, evict the furthest previous reference | sec. 12.2 |
| O3 | "fills never re-spilled" is not a fix | accepted: moved to "properties kept"; the real defects are listed precisely | sec. 12.2 |
| O4 | no encoding for slot defs | accepted, first option: G def/use derived from `op_desc` + aux; `K_SLOT` never a def; slot mode uses explicit `st_slot` | sec. 3.1, sec. 3.2, sec. 4, sec. 6.4 |
| O5 / F9 | single FP and `divw(u)` cannot be V_COPY on PPU | accepted: new V_FPFIX (round_c, ps1 `fmr`, needs single-bit inputs); `divw(u)` -> V_LOWER/guard; double FP V_COPY only with enables==0; audit against `cpu_ops_*.cpp` | sec. 19 |
| O6 | light/PS3 lacked metadata seeding and entry guards | accepted: seeded G const-track and entry guards in all profiles | sec. 2, sec. 6.3, sec. 8, sec. 9, sec. 19, sec. 26 |
| O7 | PS3 not demonstrably lighter | accepted: PS3 budget column; V_COPY pre-coloured and bypasses select/NRA; scheduler only on hot recompiles; cap lowered to 64 (128 is a tunable), instead of justifying 128 without data | sec. 1, sec. 2.1, sec. 19 |
| O8 / F2 | fault handler clobbers dc | accepted, F2's fix: dc untouched; sched_cyc exact before the access; unconditional precise exit at pc+4 with refund; x86 resume note | sec. 15.3 |
| O9 | weak uses could point at unwritten slots | accepted, variant of (a): weak uses are real liveness; a weak-only victim is written back to its guest home at the def; the validator checks every smap location on all paths | sec. 6.4, sec. 12.2, sec. 12.8 |
| F1 | A32 CR materialization / `cmp #0` peephole wrong for LT/GT | accepted: separate condition sets for cmp vs Rc sources; peephole restricted to N/Z consumers; x86 too; fuzz cases added | sec. 10.4, sec. 13, sec. 21 |
| F3 | region-length charge inexact for side exits and multi-block | accepted: per-block charging plus `rem` refunds; records path-relative | sec. 10.7, sec. 14.3, sec. 17 |
| F4 | interpreter tails cost 20-100% | accepted: lazily built exact variant after the second tail hit (D16). Superseded in revision 3: the owner moved event delivery to block boundaries, so there are no tails | sec. 17, sec. 2.2, sec. 14.5 |
| F5 | back-edge timeout tails need state maps | accepted: every downcount check is a sync site with an smap; resume at the block pc. Side finding: dead flags at those sites are a deliberate relaxation (D15) | sec. 6.4, sec. 12.5, sec. 17, sec. 22 |
| F6 | IC and return ring not invalidated | accepted: IC sites in in-link lists (key reset); ring cleared on retire or flush | sec. 14.4, sec. 18 |
| F7 | FPSCR sticky bits dropped | accepted: harvest host cumulative flags; enables as an mtag fact; tininess to verify per host; VXCVI on the fctiw cold path | sec. 8, sec. 10.5 |
| F8 | `fp_round_c` only for fmadds | accepted: every single multiply | sec. 9 M7, sec. 10.5 |
| F11 | GQR id in mtag duplicates every block | accepted: per-block `relmask`, plus a link-subset rule | sec. 8, sec. 14.3, sec. 14.5 |
| F12 | A32 alias list incomplete | accepted: full table; debug force-check flag | sec. 15.1 |
| F13 | CR map vs guard reuse on PS3 | accepted: host cr2-cr4 are borrowed only while the guest field is dead | sec. 15.4, sec. 19 |
| F14 | HID0.ICFI does not invalidate | accepted: flush all on ICFI | sec. 6.2, sec. 18, P0 |
| F15 | nits: x86 shifts; hotness counters in code lines | accepted both | sec. 10.2, sec. 2.2 |

Revision 3 (owner decisions, then P0):

| # | point | outcome | where |
|---|---|---|---|
| D1 | fastmem window | accepted: x86-64 4 GB no mask, A32 1 GB with `bic` | sec. 15.1, sec. 23.1 |
| D2-D15 | as recommended | accepted | sec. 25 |
| D16 / C3 | per-instruction exact events (exact variants, interpreter tails) | replaced by the owner: events only at guest block boundaries (branch, block-ending op, exception, 64-op cap), the same rule in the interpreter (default) and the JIT; `--cpu-exact-events` keeps the old interpreter timing | sec. 17, sec. 23.1 |
| P0 | hot-SPR mirror | done as a relocation instead (one copy, no sync) | sec. 23.1 |

