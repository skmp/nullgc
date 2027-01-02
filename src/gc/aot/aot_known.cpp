//what is known of a word's bits over blocks (H , ssa , behind P_copies)
//P_known : a mask that changes nothing is its operand . known is what rows leave clear or set
#include "aot_opt.h"
#include "gc/jit/passes.h"
#include "gc/jit/a32_enc.h"

u32 kb_n;

struct kbits
{
	u32 z, o;//clear , set
};
static const kbits kb_none = { 0, 0 };
struct kst
{
	kbits k[NIR_MAXN][2];
	opnd to[NIR_MAXN];//the row is this operand
	u8 act[NIR_MAXN];
	u16 in[NIR_MAXN];//made in this run of blocks : their first
	u16 top[NIR_MAXB];//the run a block is in : one way only leads from its first to it
	u16 now;
};
static kst S;

//shift t (AS_LSL AS_LSR AS_ROR) by n , 1 .. 31
static kbits shift(const kbits& a, u32 t, u32 n)
{
	if (!n)
		return a;
	if (t == AS_LSL)
		return { a.z << n | ((1u << n) - 1), a.o << n };
	if (t == AS_LSR)
		return { a.z >> n | ~(0xFFFFFFFFu >> n), a.o >> n };
	if (t == AS_ROR)
		return { a.z >> n | a.z << (32 - n), a.o >> n | a.o << (32 - n) };
	return kb_none;
}
static kbits of(const nfn& f, opnd o)
{
	switch (okind(o))
	{
	case K_IMM:
		return { ~(u32)imm_val(o), (u32)imm_val(o) };
	case K_POOL:
		return { ~(u32)f.pool[pool_idx(o)], (u32)f.pool[pool_idx(o)] };
	case K_VAL:
		return S.in[val_id(o)] == S.now || f.n[val_id(o)].op == OP_h_const ? S.k[val_id(o)][val_res(o)] : kb_none;
	}
	return kb_none;
}
//(operand 1 of a dp row through its shifter)
static kbits of1(const nfn& f, u32 id)
{
	const kbits a = of(f, f.n[id].a[1]);
	const u32 x = f.aux[id];
	return okind(f.n[id].a[1]) == K_VAL && x ? shift(a, x >> 5 & 3, x & 31) : a;
}
static kbits low(const kbits& a, u32 w)
{
	const u32 m = (1u << w) - 1;
	return { a.z | ~m, a.o & m };
}
//a + b + c
static kbits sum(const kbits& a, const kbits& b, u32 c)
{
	//(the least and the most there can be , a carry's known where both agree)
	const u32 l = a.o + b.o + c, h = ~a.z + ~b.z + c;
	const u32 cl = l ^ a.o ^ b.o, ch = h ^ ~a.z ^ ~b.z;//the carries into each place
	const u32 k = (a.z | a.o) & (b.z | b.o) & ~(cl ^ ch);
	return { ~l & k, l & k };
}
static kbits inv(const kbits& a)
{
	return { a.o, a.z };
}
//what row id leaves in result r : no more than clear_of (aot_enter_valid.cpp) finds of the guest's insns
static kbits made(const nfn& f, u32 id, u32 r)
{
	const irn& n = f.n[id];
	const u32 x = f.aux[id];
	switch (n.op)
	{
	case OP_h_copy:
		return of(f, n.a[0]);
	case OP_h_const:
		return n.a[0] ? kb_none : kbits{ ~x, x };
	case OP_a32_mvn:
		return inv(of(f, n.a[0]));
	case OP_a32_lsl:
	case OP_a32_lsr:
	case OP_a32_lsrs:
	case OP_a32_ror:
		if (okind(n.a[1]) != K_IMM || (u32)imm_val(n.a[1]) > 31)
			return kb_none;
		return shift(of(f, n.a[0]), n.op == OP_a32_lsl ? AS_LSL : n.op == OP_a32_ror ? AS_ROR
		                                                                             : AS_LSR,
		             (u32)imm_val(n.a[1]));
	case OP_a32_ubfx: {
		const kbits a = shift(of(f, n.a[0]), AS_LSR, x & 0xFF);
		return x >> 8 > 31 ? a : low(a, x >> 8);
	}
	case OP_a32_bfi: {
		const kbits a = of(f, n.a[0]), b = shift(of(f, n.a[1]), AS_LSL, x & 0xFF);
		const u32 m = (x >> 8 > 31 ? ~0u : (1u << (x >> 8)) - 1) << (x & 0xFF);
		return { (a.z & ~m) | (b.z & m), (a.o & ~m) | (b.o & m) };
	}
	case OP_a32_uxtb:
		return low(of(f, n.a[0]), 8);
	case OP_a32_uxth:
		return low(of(f, n.a[0]), 16);
	case OP_a32_fld8:
	case OP_a32_hld8:
	case OP_a32_mld8:
		return low(kb_none, 8);
	case OP_a32_fld16:
	case OP_a32_hld16:
	case OP_a32_mld16:
		return low(kb_none, 16);
	case OP_a32_clz:
		return low(kb_none, 6);
	case OP_a32_setcc:
		return low(kb_none, 1);
	case OP_a32_and:
	case OP_a32_bic:
	case OP_a32_orr:
	case OP_a32_eor: {
		const kbits a = of(f, n.a[0]), b1 = of1(f, id), b = n.op == OP_a32_bic ? inv(b1) : b1;
		if (n.op == OP_a32_orr)
			return { a.z & b.z, a.o | b.o };
		if (n.op == OP_a32_eor)
			return { (a.z & b.z) | (a.o & b.o), (a.z & b.o) | (a.o & b.z) };
		return { a.z | b.z, a.o & b.o };
	}
	case OP_a32_add:
	case OP_a32_adds:
		return sum(of(f, n.a[0]), of1(f, id), 0);
	case OP_a32_sub:
	case OP_a32_subs:
		return sum(of(f, n.a[0]), inv(of1(f, id)), 1);
	case OP_a32_rsb:
	case OP_a32_rsbs:
		return sum(of1(f, id), inv(of(f, n.a[0])), 1);
	}
	return kb_none;
}
//(once , in order : who is used is done . where ways meet the entries' checker gives what is in the registers names of their own and
//knows no more of them : neither do we , of phis and of what was made before)
static void find(nfn& f)
{
	for (u32 i = 0; i < f.nseq; i++)
		S.k[f.seq[i]][0] = S.k[f.seq[i]][1] = kb_none;
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		S.now = S.top[b] = r && f.b[b].npred == 1 ? S.top[f.pred[f.b[b].pred_ofs]] : (u16)b;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			S.in[id] = S.now;
			for (u32 q = 0; q < kOps[f.n[id].op].nr && q < 2; q++)
				S.k[id][q] = made(f, id, q);
		}
	}
}
static bool konst(const nfn& f, opnd o, u32* v)
{
	if (okind(o) == K_IMM)
		*v = (u32)imm_val(o);
	else if (okind(o) == K_POOL)
		*v = (u32)f.pool[pool_idx(o)];
	else if (okind(o) == K_VAL && f.n[val_id(o)].op == OP_h_const && !f.n[val_id(o)].a[0])
		*v = f.aux[val_id(o)];
	else
		return false;
	return true;
}
enum : u8
{
	KA_DROP = 1
};
static void known_run(nfn& f, const jit_profile&)
{
	cfg_build(f);
	if (f.oflow)
		return;
	find(f);
	memset(S.to, 0, f.nn * sizeof(S.to[0]));
	memset(S.act, 0, f.nn);
	bool any = false;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			S.now = S.top[b];
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			u32 m = 0, v;
			if (n.op == OP_a32_ubfx && !(f.aux[id] & 0xFF) && f.aux[id] >> 8 < 32)
				m = ~((1u << (f.aux[id] >> 8)) - 1);
			else if (n.op == OP_a32_uxtb || n.op == OP_a32_uxth)
				m = n.op == OP_a32_uxtb ? 0xFFFFFF00u : 0xFFFF0000u;
			else if (n.op == OP_a32_and && !f.aux[id] && konst(f, n.a[1], &v))
				m = ~v;
			else if (n.op == OP_a32_bic && !f.aux[id] && konst(f, n.a[1], &v))
				m = v;
			const kbits a = okind(n.a[0]) == K_VAL ? of(f, n.a[0]) : kb_none;
			//(who stores it wants the type)
			const bool one = okind(n.a[0]) == K_VAL && res_ty(f.n[val_id(n.a[0])], val_res(n.a[0])) == n.ty && n.ty != T_CR4;
			if (one && m && !(m & ~a.z))
			{
				S.to[id] = o_bare(n.a[0]);
				S.act[id] = KA_DROP;
				kb_n++;
				any = true;
			}
		}
	if (!any)
		return;
	const auto to = [&](opnd& o) {
		while (okind(o) == K_VAL && S.to[val_id(o)])
			o = (o & (OV_KILL | OV_WEAK)) | S.to[val_id(o)];
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			to(f.n[id].a[k]);
		nir_lists(f, id, to);
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!S.act[f.seq[i]])
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}
const jit_pass P_known = { "known", known_run, P_HIR | P_SSA, 0, P_USES };
