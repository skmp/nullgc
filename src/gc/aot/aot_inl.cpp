//small functions as part of their callers (docs/dynarec/AOT.md , "Small functions in their callers") : which calls , and how a function
//looks w/ them . the program's tables stay as they are : the call is one of its callers' still , so what the function's own code (the
//generic one , copies) leaves and takes for known holds for them too . aot_form puts the bodies in , before anything is lifted
//
//only what nobody leaves : no loop (it would look at the time) , no insn that goes through the interpreter or may raise something , no
//call that isn't done so itself . so there is no place in a body , no map has to say that the guest is in a call there
#include "aot.h"
#include "aot_flow.h"
#include "aot_hle.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/jit_hint.h"
#include <algorithm>

#define INL_ANY 12//insns (its blr too) , up to so many wherever it is called : about what the call takes
#define INL_ONE 24//.. from the one place there is
#define INL_LOOP 48//.. in a loop
#define INL_MOST 96//.. if the config says so
#define INL_ROOM 256//what one function takes besides as many as it has itself
#define INL_NI 6000//.. and all of it , at most
#define INL_NB 1500

static const char* const why_[] = { 0, "no code", "it has code another function has too", "it calls itself", "a context switch", "it saves or restores its caller's registers", "it doesn't return", "it changes r1", "it changes lr", "it has a call", "it has a loop", "a jump table", "it uses the stack", "the config says what it does", "it may be left (an insn for the interpreter , an exception)", "too big", "noinline" };
enum : u8
{
	IW_OK,
	IW_CODE,
	IW_DUP,
	IW_REC,
	IW_CTX,
	IW_HELPER,
	IW_NORET,
	IW_SP,
	IW_LR,
	IW_CALL,
	IW_LOOP,
	IW_TABLE,
	IW_STACK,
	IW_GIVEN,
	IW_LEFT,
	IW_BIG,
	IW_NO,
	IW_COUNT
};
static struct
{
	avec<u8> why;//by function
	avec<u32> ni, nb;//w/ what is in it
	u32 calls, dir, insns, none;//inlined , direct ones , insns of the copies , copies of functions nobody calls any more
	u32 no[IW_COUNT];//calls by what is in the way
} I;

//nothing in its ir leaves it but the return
static bool stays(const aot_prog& p, u32 i, nir_arena* ar)
{
	static nfn f;
	char err[256];
	f.ar = ar;
	const aot_curt was = aot_cur;
	bool ok = aot_ir(f, p, i, 0, AIR_AFTER, err, sizeof(err));
	aot_cur = was;
	hint_clear();
	for (u32 k = 0; k < f.nseq && ok; k++)
	{
		const u32 op = f.n[f.seq[k]].op;
		ok = op == OP_gblk || op == OP_ret || !(kOps[op].fl & (OF_EXIT | OF_SYNC | OF_TRAP));
	}
	return ok;
}
//can fn[i] be a part of who calls it ? its callees are done
static u32 can(const aot_prog& p, u32 i, nir_arena* ar)
{
	const aot_fn& f = p.fn[i];
	const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
	if (!f.nb || !f.fa.ok || (f.fl & (AFN_BIG | AFN_BAD | AFN_LEFT)))
		return IW_CODE;
	if (f.fl & AFN_DUP)
		return IW_DUP;
	if (f.fl & AFN_REC)
		return IW_REC;
	if (f.fl & AFN_CTXSW)
		return IW_CTX;
	if (f.fl & AFN_HELPER)
		return IW_HELPER;
	if (f.fl & AFN_NORET)
		return IW_NORET;
	if (c && (c->fl & (ACF_GIVEN | ACF_CARRY)))
		return IW_GIVEN;
	for (u32 b = 0; b < f.nb; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		for (u32 a = k.pc; a < k.pc + 4 * k.ng; a += 4)
		{
			const u32 w = g_fetch32(a), g = gisa::decode(w);
			if (g >= gisa::GOP_INVALID)
				return IW_LEFT;
			const gisa::defuse d = gisa::ud(g, w);
			if (d.def.gprs & 2)
				return IW_SP;
			if (d.def.xs & gisa::XS_LR)
				return k.site == AOT_NONE ? IW_LR : IW_CALL;
		}
		if (k.jt != AOT_NONE)
			return IW_TABLE;
		if (k.site != AOT_NONE && !p.site[k.site].inl)
			return IW_CALL;
	}
	if (!(f.fl & AFN_LR) || !(f.fl & AFN_BAL) || (f.fl & AFN_LRX))
		return IW_LR;
	if ((f.fl & (AFN_ESC | AFN_SARGS)) || f.fa.nv)
		return IW_STACK;
	for (u32 k = f.fa.a0; k < f.fa.a0 + f.fa.na; k++)
		if (p.acc[k].cls == AMC_STACK || p.acc[k].cls == AMC_UNK)
			return IW_STACK;
	aot_depths(p, i);
	for (u32 b = 0; b < f.nb; b++)
		if (aot_loop_w(b) > 1)
			return IW_LOOP;
	if (I.ni[i] > INL_MOST)
		return IW_BIG;
	if (c && (c->fl & ACF_NOINLINE))
		return IW_NO;
	return stays(p, i, ar) ? IW_OK : IW_LEFT;
}
//the calls of fn[i] , the ones run most first , as long as there is room
static void sites(aot_prog& p, u32 i)
{
	struct cnd
	{
		u32 at, to, w;
	};
	static avec<cnd> v;
	aot_fn& f = p.fn[i];
	v.n = 0;
	aot_depths(p, i);
	for (u32 b = 0; b < f.nb; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		if (k.site == AOT_NONE)
			continue;
		const aot_site& s = p.site[k.site];
		if ((s.kind != LE_CALL && s.kind != LE_TAIL) || s.nt != 1 || !s.all || aot_hle_at(p, s))
			continue;
		I.dir++;
		const u32 t = p.tgt[s.t0], y = I.why[t];
		//(nobody gets there , or some don't)
		if (y || s.cond || (k.fl & (AB_DEAD | AB_NO)) || (s.kind == LE_CALL && k.fall == AOT_NONE))
		{
			I.no[y]++;
			continue;
		}
		const aot_cfn* c = aot_config_fn(*p.cfg, p.fn[t].pc);
		const u32 n = I.ni[t], w = aot_loop_w(b);
		if (n <= INL_ANY || (n <= INL_ONE && p.fn[t].nc == 1) || (n <= INL_LOOP && w > 1) || (c && (c->fl & ACF_INLINE)))
			av_add(v) = { k.site, t, w };
		else
			I.no[IW_BIG]++;
	}
	std::sort(v.p, v.p + v.n, [&](const cnd& a, const cnd& b) {
		if (a.w != b.w)
			return a.w > b.w;
		return I.ni[a.to] != I.ni[b.to] ? I.ni[a.to] < I.ni[b.to] : a.at < b.at;
	});
	const u32 most = std::min(2 * f.ni + INL_ROOM, (u32)INL_NI);
	for (u32 k = 0; k < v.n; k++)
	{
		if (I.ni[i] + I.ni[v[k].to] > most || I.nb[i] + I.nb[v[k].to] > INL_NB)
		{
			I.no[IW_BIG]++;
			continue;
		}
		p.site[v[k].at].inl = true;
		I.ni[i] += I.ni[v[k].to];
		I.nb[i] += I.nb[v[k].to];
		I.insns += I.ni[v[k].to];
		I.calls++;
	}
}
void aot_inlines(aot_prog& p)
{
	const u32 n = p.fn.n;
	I.why.n = I.ni.n = I.nb.n = I.calls = I.dir = I.insns = I.none = 0;
	memset(I.no, 0, sizeof(I.no));
	for (u32 i = 0; i < p.site.n; i++)
		p.site[i].inl = false;
	for (u32 i = 0; i < p.var.n; i++)
		p.var[i].none = false;
	for (u32 i = 0; i < n; i++)
	{
		av_add(I.why) = IW_CODE;
		av_add(I.ni) = p.fn[i].ni;
		av_add(I.nb) = p.fn[i].nb;
	}
	const aot_config& c = *p.cfg;
	if (!aot_on(c, ANP_INLINE))
		return;
	nir_arena* const ar = nir_arena_new();
	verify(ar != 0);
	for (u32 o = 0; o < p.order.n; o++)
	{
		const u32 i = p.order[o];
		if (p.fn[i].nb && !(p.fn[i].fl & (AFN_BIG | AFN_BAD | AFN_LEFT | AFN_HELPER)))
			sites(p, i);
		I.why[i] = (u8)can(p, i, ar);
	}
	nir_arena_free(ar);
	for (u32 k = 0; k < c.fn.n; k++)
	{
		const u32 i = c.fn[k].fl & ACF_INLINE ? aot_fn_at(p, c.fn[k].pc) : 0;
		if (!(c.fn[k].fl & ACF_INLINE) || (i != AOT_NONE && !I.why[i]))
			continue;
		printf("aot: fn %08X inline : %s\n", c.fn[k].pc, i == AOT_NONE ? "no function starts there" : why_[I.why[i]]);
		p.cfg_bad = true;
	}
	//copies all of whose calls are done so : who is called from the others on
	static avec<u8> on;
	static avec<u32> wl;
	on.n = wl.n = 0;
	const auto call = [](u32 i) {
		if (!on[i])
			on[i] = 1, av_add(wl) = i;
	};
	for (u32 i = 0; i < n; i++)
		av_add(on);
	for (u32 i = 0; i < p.var.n; i++)
		if (p.var[i].at == p.var[i].fn || p.var[i].chk)
			call(p.var[i].at);
	for (u32 k = 0; k < wl.n; k++)
		for (u32 q = p.fn[wl[k]].s0, e = q + p.fn[wl[k]].ns; q < e; q++)
			for (u32 j = 0; j < p.site[q].nt && !p.site[q].inl; j++)
				call(p.tgt[p.site[q].t0 + j]);
	for (u32 i = 0; i < p.var.n; i++)
	{
		p.var[i].none = !on[p.var[i].at];
		I.none += p.var[i].none;
	}
}
void aot_inl_say(const aot_prog& p)
{
	if (!aot_on(*p.cfg, ANP_INLINE))
		return;
	aot_say("inlined     calls %u  of direct ones %u  insns %u  copies w/o a call that is left %u\n", I.calls, I.dir, I.insns, I.none);
	for (u32 k = 1; k < IW_COUNT; k++)
		if (I.no[k])
			aot_say("not inlined %u : %s\n", I.no[k], why_[k]);
}

//---- where an insn is from ----
const aot_in& aot_in_of(u32 gi)
{
	static const aot_in none = { AOT_NONE, 0, 0, 0, 0 };
	u32 lo = 0, hi = aot_cur.nin;
	while (hi - lo > 1)
	{
		const u32 m = (lo + hi) / 2;
		(aot_cur.in[m].g0 <= gi ? lo : hi) = m;
	}
	return hi && gi < NIR_MAXG ? aot_cur.in[lo] : none;
}
bool aot_inlined(u32 gi)
{
	const aot_in& x = aot_in_of(gi);
	return x.fn != AOT_NONE && x.up != AOT_NONE;
}
u32 aot_owner(u32 gi)
{
	const aot_in& x = aot_in_of(gi);
	return x.fn == AOT_NONE ? aot_cur.fn : x.fn;
}
u32 aot_call_pc(const nfn& f, u32 gi)
{
	if (gi >= f.ng)
		return f.pc0;
	const aot_in* x = &aot_in_of(gi);
	u32 pc = f.g[gi].gpc;
	for (; x->fn != AOT_NONE && x->up != AOT_NONE; x = &aot_cur.in[x->up])
		pc = x->at;
	return pc;
}
