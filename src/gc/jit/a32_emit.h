#pragma once
//a32_emit internals (a32_emit.cpp and its row files a32_emit_mem.cpp , a32_emit_fp.cpp) . owner : sel module
//e_node's fallthrough : a32_emit_mem (E , id) || a32_emit_fp (E , id) , true when the row was theirs . cold tails :
//a row queues one (a32_cold_add : a b<cc> / b fixup word , a kind , the node) , emitted after the exit blocks and
//before the literal pool by a32_emit_cold_mem || a32_emit_cold_fp (the fixup bound there , the tail ends w/ its own
//b back)
#include "a32.h"
#include "a32_enc.h"
#include "rt.h"

#define EMAXFIX 1024
#define EMAXCOLD 512
struct ecold
{
	u32 at;//the b / b<cc> word aimed at the tail
	u32 back;//cb offset the tail returns to
	u16 kind, id;
};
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
	ecold cold[EMAXCOLD];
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
static INLINE void e_chk(ectx& E, bool ok, const char* what, u32 id)
{
	if (!ok)
		e_fail(E, what, id);
}
//a branch to block t (b<cc> , AC_AL : b)
void e_branch(ectx& E, u32 cc, u32 t);
//a cold tail for node id : b<cc> to it here (false : the queue is full , E.bad) , it returns to back (the cb offset
//after the branch unless given)
bool a32_cold_add(ectx& E, u32 cc, u32 kind, u32 id, u32 back = ~0u);

//the row files' hooks
bool a32_emit_mem(ectx& E, u32 id);
bool a32_emit_fp(ectx& E, u32 id);
bool a32_emit_cold_mem(ectx& E, const ecold& k);
bool a32_emit_cold_fp(ectx& E, const ecold& k);
