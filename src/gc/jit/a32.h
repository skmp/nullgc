#pragma once
//a32 : the A32 back end (design sec. 10 , 13 , docs/dynarec/A32.md A.5 - A.10) for armv7-a hosts (the MiSTer's
//cortex-a9 : no sdiv / udiv , vfpv3-d32 + neon , hard float) . owner : sel module (a32_sel.cpp , a32_emit.cpp ,
//ops_a32.def , tests/jit_a32_sel_test.cpp) on enc's base (a32_enc.* , a32_regs.h , tests/jit_a32_test.cpp) . this
//header is the contract (enc)
//
//P_a32_legal (M -> M , needs P_MIR) : i64 has no register class on A32 (kA32.ty_cls) : a region w/ an i64 value (a
//  node's result or value operand , a 64 bit const pool word used as a value) fails ("a32_legal: i64 value") , it
//  runs on irint and every ctest flags it . P2's lifters make none (memory , fp : helper / interp calls) ; the split
//  into lo / hi i32 values is P6's . nothing else to rewrite (divides , 6 bit counts , wide constants are select's)
//P_a32_sel (M -> H , needs P_MIR , gives P_HIR , kills P_MIR) : x64_sel's shape (A.8) : a streaming rewrite per
//  block , first matching row per M op , a32_evcall of the eval for any op w/ one and <= 1 result , nir_fail
//  otherwise . native rows for every int , cr , xer , branch condition and context spr op x64 has native ;
//  evcall for memory (the evm_t ram path in C , no fastmem) , mmio / gather pipe , rdtime , the trapping ops ,
//  divs / divu / divsov (no divide on the a9) ; interp for fp / ps . deferred compares
//  (cmp4s cmp4u cmpeq crbit , i1 select) materialize at their consumer ; every operand is materialized before a
//  flags producer is emitted (a deferred compare between cmp c , #1 and adcs would clobber C) . flags (sec. 10.4) :
//  a compare against 0 is cmp r , #0 (V = 0) , never the flags of adds / subs / ands for a signed condition ; tst
//  feeds eq / ne / mi / pl only ; C after subs / sbcs / rsbs / cmp is CA (no inversion) . imm operands only where
//  a32_imm_ok (a32_enc.h) says the row takes them , else an h_const . sets nothing else (f.hd is jit_lower's)
//P_a32_peep (H , after ra , needs P_RA) : a32_lsl / lsr / asr / ror t , b , #k + the next dp row whose operand 1 is
//  t , killed there , t not also its operand 0 , no shifter yet -> the dp row reads b w/ the shifter (the shift
//  NF_FUSED , the emitter writes the pair as one insn)
//a32_emit : layout (block 0 , the body in index order , exit blocks last ; every branch reaches , one pass : forward
//  branches patched when their block is bound) and emit into b.cb after rt's entry check , rows per A.7 , the
//  runtime protocol through the rt_a32_* site emitters (rt.h) , the literal pool (apool) flushed at the end ; false
//  + nir_fail if it can't . NGC_JIT_DUMP=a32_emit prints the body's host code (jit_dis)
#include "jit.h"
#include "a32_regs.h"
#include "gc/gc_context.h"

//the target's context offsets : armv7 is le , the context at base+4 (GC_CTX_OFS) , fpr_pair ps1 then ps0 . select /
//emit take a host offset from mem_base (slot_inf , CTX_OFS , spr_ref) through a32_cofs , so the bytes are the same on
//any build host (the tests check them on every one ; a be host has the context below base , ps0 first) . the struct
//itself has no host dependent layout up to spr[] (no pointers , the u64s alignas(8))
#define A32_CTX_OFS 4
static_assert(HOST_BIG_ENDIAN || GC_CTX_OFS == A32_CTX_OFS, "the le context is at base+4");
static INLINE constexpr s32 a32_cofs(s32 ofs)
{
	s32 r = ofs - GC_CTX_OFS;
#if HOST_BIG_ENDIAN
	if (r >= 0 && r < (s32)(offsetof(gc_context, fpr) + sizeof(fpr_pair) * 32))
		r ^= 8;
#endif
	return A32_CTX_OFS + r;
}

extern const jit_pass P_a32_legal;
extern const jit_pass P_a32_sel;
extern const jit_pass P_a32_peep;
//H , between select and ra : gather pipe runs , shared host pointers , alignment checks once (a32_opt_mem.cpp)
extern const jit_pass P_a32_mem;
//host pointers : 0 off , 1 on , 2 w/ --fp fast only (the default)
extern u8 a32_mem_hp;
extern bool a32_mem_near;//.. , a pointer that takes as many insns as doing without is made too (gc/aot : near)
//al4 dropped , pipe runs / the writes in them , pointers / the accesses off them (rows made , all compiles)
struct a32_mem_stats
{
	u64 al4, runs, gpw, hptr, hacc, copies;
};
extern a32_mem_stats a32_mst;
struct rt_bld;
bool a32_emit(nfn& f, rt_bld& b);

//stats , accumulated : M nodes selected , evcalls , fused compares , peephole pairs , blocks emitted , body insns
//(words : host insns per guest insn = insns / jit_st.ginsns) , body bytes , literal pool words
struct a32_stats
{
	u64 sel_nodes, evcalls, fused, peep;
	u64 blocks, insns, bytes, pool;
};
extern a32_stats a32_st;
//tests (sel) : bool a32_emit_t (nfn& f , rt_bld& b , u32 tmode) is a32_emit w/o a runtime (rt_begin) , on every host ,
//declared by its users . tmode 1 : a placeholder (udf #0xA5n , n the site's kind) for each rt site instead of the
//rt_a32_* emitters . 2 : run sites for the tests' trampoline (a32_emit.cpp e_site) . 0 : a32_emit
#if NGC_AOT
//whole functions (docs/dynarec/AOT.md) : h_call , h_call_ind , h_ret , h_chk_npc have placeholders only . the sites of the
//last a32_emit_t of mode 1 , a word each
u32 a32_emit_sites();
//mode 1 : told of each row's code , its cold tail's too (gc/aot/aot_cost.cpp) , 0 : nobody listens
struct cbuf;
extern void (*a32_row)(const nfn& f, u32 id, const cbuf& c, u32 l0, u32 l1, bool cold);
#endif
