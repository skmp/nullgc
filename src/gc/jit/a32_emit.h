#pragma once
//A32 emit's state and helpers (a32_emit.cpp) for the row modules (a32_emit_fp.cpp) , sel module
#include "a32.h"
#include "a32_enc.h"
#include "hreg.h"
#include "rt.h"

#if NGC_AOT
#define EMAXFIX 16384
#define ECOLD_MAX 16384
#else
#define EMAXFIX 1024
#define ECOLD_MAX 512
#endif
#define ECOLD_BR 8
//cold tail kinds : fp 0..63 (a32_emit_fp.cpp) , mem from 64
#define ECK_MEM 64
#define ECK_GP 64//gst* , another ea
#define ECK_GPB 65//a full burst in gp_buf
#define ECK_GPM 66//gptst , another ea
#define ECK_AL4G 67//al4g , not aligned
#if NGC_AOT
#define ECK_AOT 128//.. of whole functions' rows (gc/aot/aot_opt.h has the ranges)
#endif
struct ectx
{
	nfn* f;
	rt_bld* b;
	cbuf* c;
	u16 order[NIR_MAXB], pos[NIR_MAXB];//layout , block -> its index in it
	u32 boff[NIR_MAXB];//block offsets in c (bound ones)
	u8 bound[NIR_MAXB];
	struct
	{
		u32 at;//the b / b<cc> word
		u16 blk;
	} fix[EMAXFIX];
	u32 nfix;
	u32 cur;//current block
	bool bad;
	u8 tmode;//a32_emit_t's mode (0 : the rt_a32_* sites)
#if NGC_AOT
	u32 nsite;//placeholders (tmode 1)
	bool nat;//a function w/ a native frame (nfn.fr) : aot_nat.cpp's sites
	bool tail;//the cold tails
	const u16* nm;//.. its names' places
	s32 spl, pfl;//the spill slots' and the pins' flags'
	s32 syn;//the names' place in the frame : RT_SYN_OFS , a whole function's right after the spill slots it has
#endif
	apool pool;
	//---- step 0 : cold tails ----
	//a b<cc> at `at` (a_b_fwd) to a tail the row module emits after the body (and the literal pool) , kind its own
	//(ECK_*) , id the node . the tail ends w/ a b back
	struct
	{
		u32 at[ECOLD_BR];//its b<cc> words
		u32 back;//where the tail goes back to (an offset in c)
		u16 kind, id;
		u8 nat;
	} cold[ECOLD_MAX];
	u32 ncold;
};

#if NGC_AOT
#define PFLG_AT(E) (E).pfl
#else
#define PFLG_AT(E) RT_PFLG_OFS
#endif
static INLINE u32 hreg_of(const nfn& f, opnd o)
{
	return hr_reg(f.hreg[val_id(o)][val_res(o)]);
}
static INLINE u32 hcls_of(const nfn& f, opnd o)
{
	return hr_cls(f.hreg[val_id(o)][val_res(o)]);
}
static INLINE u32 dreg(const nfn& f, u32 id, u32 r = 0)
{
	return hr_reg(f.hreg[id][r]);
}
static INLINE bool is_kop(opnd o)
{
	return okind(o) == K_IMM || okind(o) == K_POOL;
}
static INLINE u32 kv(const nfn& f, opnd o)
{
	return okind(o) == K_POOL ? (u32)f.pool[pool_idx(o)] : (u32)imm_val(o);
}

//an access row's site flags for its position operand (rt.h FMF_POS)
static INLINE u32 e_gpos(const nfn& f, u32 id)
{
#if NGC_AOT
	const opnd p = f.n[id].a[kOps[f.n[id].op].na - 1];
	return (kOps[f.n[id].op].ak[kOps[f.n[id].op].na - 1] & AK_OPT) && p ? FMF_POS | hreg_of(f, p) << 8 : 0;
#else
	return 0;
#endif
}

//the access in the next word of a native function may be anything but ram (docs/dynarec/AOT-FILE.md 4) : its insn , clock and
//pipe . fl : e_gpos's , go bytes behind the position . ord : an_flt's (0 as they lie)
#if NGC_AOT
void e_fault(ectx& E, u32 id, u32 fl, u32 go, const u8* ord = 0);
void e_ldd(cbuf& c, u32 d, u32 rn, bool one);
#endif

void e_fail(ectx& E, const char* what, u32 id);
void e_chk(ectx& E, bool ok, const char* what, u32 id);
//a branch to block t (b<cc> , AC_AL : b)
void e_branch(ectx& E, u32 cc, u32 t);
//a new cold tail of kind k for node id , its index (ECOLD_MAX : the queue is full , E.bad) . e_cold_br : a b<cc> to it
//(ECOLD_BR of them) , the caller sets .back
u32 e_cold(ectx& E, u32 kind, u32 id);
void e_cold_br(ectx& E, u32 ci, u32 cc);

//a tail that leaves : node id's state map (dirty pins) to the context
void e_smap_st(ectx& E, u32 id);
#if NGC_AOT
//e_smap_st's for maps w/ more than registers and homes (false : it isn't one) (a32_emit_map.cpp)
bool a32_emit_map(ectx& E, u32 id);
#define A32_MAP_MAX(n) (64 + 48 * (n))//its bytes , n words of the map
#endif
void a32_emit_f32st(ectx& E, u32 id, u32 s, u32 v, u32 fl);
//a site w/o a runtime (tmode , a32_emit.cpp)
void e_site(ectx& E, u32 id, u32 kind, u32 r = 0, u32 pc_k = 0, u32 d0 = 0, u32 d1 = 0);

//---- step 0 hooks ----
//the fastmem rows (a32_emit_mem.cpp) : true if the node was one
bool a32_emit_mem(ectx& E, u32 id);
//a node the core emitter has no case for (and h_const of an fp class) : true if the module emitted it
bool a32_emit_fp(ectx& E, u32 id);
//cold tail i (E.cold[i] , its kind < ECK_MEM) , bound by the caller
void a32_emit_fp_tail(ectx& E, u32 i);
void a32_emit_mem_tail(ectx& E, u32 i);//kind >= ECK_MEM
#if NGC_AOT
//whole functions' rows (gc/aot/aot_opt.cpp)
bool a32_emit_aot(ectx& E, u32 id);
void a32_emit_aot_tail(ectx& E, u32 i);//kind >= ECK_AOT
#endif
