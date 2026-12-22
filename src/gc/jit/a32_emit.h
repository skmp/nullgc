#pragma once
//A32 emit's state and helpers (a32_emit.cpp) for the row modules (a32_emit_fp.cpp) , sel module
#include "a32.h"
#include "a32_enc.h"
#include "hreg.h"
struct rt_bld;

#define EMAXFIX 1024
#define ECOLD_MAX 512
#define ECOLD_BR 8
//cold tail kinds : fp 0..63 (a32_emit_fp.cpp) , mem from 64
#define ECK_MEM 64
#define ECK_GP 64//gst* , another ea
#define ECK_GPB 65//a full burst in gp_buf
#define ECK_GPM 66//gptst , another ea
#define ECK_AL4G 67//al4g , not aligned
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
