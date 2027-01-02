//P_ftemp (M , ssa , behind P_fp) : fctiw(z) f , stfd f , n(r1) , lwz r , n + 4(r1) is how a float becomes an integer . the load has had
//the integer from us already (aot_share.cpp) : the double isn't stored if that was all that read it (stack_private , fctiw_low)
//  the code's own : all that is read there , wherever the function does it , is behind its store in the same guest block , was given
//  the value and nobody can leave between the two (who goes on there does the load)
//aot_ftemp_valid : each store that isn't done , by the function's guest blocks from it on
#include "aot_opt.h"
#include "aot_share.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/hreg.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include <stdarg.h>

u32 ft_n;

#define LEAVES (OF_EXIT | OF_SYNC | OF_TERM | OF_TRAP)

static const aot_acc* acc_at(const aot_prog& p, u32 fn, u32 pc)
{
	const aot_fact& a = p.fn[fn].fa;
	for (u32 k = a.a0; k < a.a0 + a.na; k++)
		if (p.acc[k].pc == pc)
			return &p.acc[k];
	return 0;
}
//(a varying size : lmw .. , from its address up)
static u32 bytes(const aot_acc& y)
{
	return y.size ? y.size : 128;
}
static bool hits(const aot_acc& y, u32 at, u32 n)
{
	return y.cls == AMC_STACK && at - y.addr + n - 1 < bytes(y) + n - 1;
}
//nobody but its own accesses , at places that are known , gets to the frame of fn
static bool private_frame(const aot_prog& p, u32 fn)
{
	const aot_fn& x = p.fn[fn];
	if (!(p.cfg->assume & AA_STACK_PRIVATE) || (x.fl & (AFN_ESC | AFN_CTXSW | AFN_CUT | AFN_ILL)) || !(x.fl & AFN_BAL) || !x.fa.ok || (x.fa.mrd & (1u << AMC_UNK)))
		return false;
	for (u32 k = x.fa.a0; k < x.fa.a0 + x.fa.na; k++)
		if (const aot_acc& y = p.acc[k]; y.cls == AMC_UNK || (y.cls == AMC_STACK && !(y.fl & AAC_AT)))
			return false;
	return true;
}

//row id loads , of these rows or of the finished ones (a32_hld32 ..)
static bool loads(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op;
	u32 n;
	bool st;
	if (sh_acc(op, &n, &st))
		return !st;
	return (kOps[op].fl & OF_MEMR) || (is_hop(op) && (hopi(op).hf & HF_MEM) && kOps[op].nr);
}
static u8 cand[NIR_MAXN];//by guest insn : its store may go
//a row of insns (g , h] can leave , insn h still loads
static bool kept_by(const nfn& f, u32 g, u32 h)
{
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], gi = f.gidx[id];
		if (gi <= g || gi > h || gi == NIR_NOGI)
			continue;
		u32 n;
		bool st;
		if (gi == h && loads(f, id))
			return true;
		if (!sh_acc(f.n[id].op, &n, &st) && (kOps[f.n[id].op].fl & LEAVES))
			return true;
	}
	return false;
}
//the load y of the 8 bytes at : is each of them from a store in front of it in its block , was it given those that go ? n : how many
static bool given(const nfn& f, const aot_prog& p, u32 fn, const aot_acc& y, u32 at, u32* n)
{
	for (u32 g = 0; g < f.ng; g++)
	{
		if (f.g[g].gpc != y.pc || aot_owner(g) != fn)
			continue;
		u32 b = p.fn[fn].b0;
		while (b < p.fn[fn].b0 + p.fn[fn].nb && y.pc - p.blk[b].pc >= 4u * p.blk[b].ng)
			b++;
		if (b == p.fn[fn].b0 + p.fn[fn].nb)
			return false;
		for (u32 k = 0; k < bytes(y); k++)
		{
			const u32 x = y.addr + k;
			if (x - at >= 8)
				continue;
			u32 by = 0;
			for (u32 pc = y.pc; pc > p.blk[b].pc && !by;)
				if (const aot_acc* w = acc_at(p, fn, pc -= 4); w && (w->fl & AAC_WR) && w->size && w->cls == AMC_STACK && x - w->addr < w->size)
					by = pc;
			const u32 d = (y.pc - by) / 4;
			if (!by || d > g || f.g[g - d].gpc != by || aot_owner(g - d) != fn)
				return false;
			if (!cand[g - d])
				continue;
			if (x - at < 4 || y.size != 4 || y.addr != at + 4 || kept_by(f, g - d, g))
				return false;
			cand[g - d] |= 2;
			++*n;
		}
	}
	return true;
}
static void ftemp_run(nfn& f, const jit_profile&)
{
	const u32 need = AA_STACK_PRIVATE | AA_FCTIW_LOW;
	if (!aot_cur.p || (aot_cur.p->cfg->assume & need) != need)
		return;
	const aot_prog& p = *aot_cur.p;
	static u16 row[NIR_MAXN];
	memset(cand, 0, f.ng);
	u32 nc = 0;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], g = f.gidx[id];
		const irn& n = f.n[id];
		if (n.op != OP_fmstd || okind(n.a[1]) != K_VAL || g >= f.ng || f.g[g].gop != gisa::GOP_stfd)
			continue;
		const u32 v = val_id(n.a[1]);
		const aot_acc* const a = acc_at(p, aot_owner(g), f.g[g].gpc);
		if ((f.n[v].op != OP_fsctiw && f.n[v].op != OP_ffctiw) || !(f.aux[v] & 2) || !a || a->cls != AMC_STACK || a->size != 8)
			continue;
		row[g] = (u16)id;
		cand[g] = 1;
		nc++;
	}
	if (!nc)
		return;
	//a place at a time
	static u8 gone[NIR_MAXN];
	memset(gone, 0, f.nn);
	bool any = false;
	for (u32 g = 0; g < f.ng; g++)
	{
		if (!cand[g] || (cand[g] & 4))
			continue;
		const u32 fn = aot_owner(g), at = acc_at(p, fn, f.g[g].gpc)->addr;
		const aot_fact& a = p.fn[fn].fa;
		bool ok = private_frame(p, fn);
		u32 n = 0;
		for (u32 k = a.a0; k < a.a0 + a.na && ok; k++)
			if (const aot_acc& y = p.acc[k]; (y.fl & AAC_RD) && hits(y, at, 8))
				ok = given(f, p, fn, y, at, &n);
		for (u32 h = g; h < f.ng; h++)
		{
			if (!cand[h] || aot_owner(h) != fn || acc_at(p, fn, f.g[h].gpc)->addr != at)
				continue;
			if (ok && (cand[h] & 2))
			{
				gone[row[h]] = 1;
				f.g[h].gfl |= GF_GONE;
				aot_cur.assumed |= need;
				any = true;
				ft_n++;
			}
			cand[h] |= 4;
		}
	}
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!gone[f.seq[i]])
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}
const jit_pass P_ftemp = { "ftemp", ftemp_run, P_MIR | P_SSA, 0, P_USES };

//---- the check ----
//from the store on over all ways : who still reads the word is in its block , loads nothing and nobody could leave before it
bool aot_ftemp_valid(const nfn& f, char* err, u32 errcap)
{
	static u8 seen[AOT_MAXI];
	static u32 st[AOT_MAXI];
	for (u32 g = 0; g < f.ng; g++)
	{
		if (!(f.g[g].gfl & GF_GONE))
			continue;
		const aot_prog& p = *aot_cur.p;
		const u32 fn = aot_owner(g), pc = f.g[g].gpc, b0 = p.fn[fn].b0, nb = p.fn[fn].nb;
		const aot_acc* const a = acc_at(p, fn, pc);
		const char* why = !a || a->cls != AMC_STACK || !(a->fl & AAC_AT) || a->size != 8 ? "not to the frame" : !private_frame(p, fn) ? "somebody else gets to the frame"
		                                                                                                                              : 0;
		u32 b = 0, n = 0;
		while (b < nb && pc - p.blk[b0 + b].pc >= 4u * p.blk[b0 + b].ng)
			b++;
		if (b == nb)
			why = "in no block";
		memset(seen, 0, nb);
		for (u32 from = (pc - (why ? 0 : p.blk[b0 + b].pc)) / 4 + 1, first = 1; !why; first = 0, from = 0)
		{
			const aot_blk& k = p.blk[b0 + b];
			u32 left = 0xFF;//bytes of the store that are still there
			for (u32 i = from; i < k.ng && left && !why; i++)
			{
				const aot_acc* const y = acc_at(p, fn, k.pc + 4 * i);
				if (!y || y->cls != AMC_STACK)
					continue;
				u32 m = 0;
				for (u32 q = 0; q < 8; q++)
					m |= (a->addr + q - y->addr < bytes(*y)) << q;
				if ((y->fl & AAC_RD) && (m & left))
				{
					const u32 h = g + (k.pc + 4 * i - pc) / 4;
					why = !first                                                                         ? "read in another block"
					      : y->size != 4 || (m & 0x0F)                                                   ? "its upper word is read"
					        : h >= f.ng || f.g[h].gpc != y->pc || aot_owner(h) != fn || kept_by(f, g, h) ? "a load behind it isn't done by us"
					                                                                                     : 0;
				}
				if ((y->fl & AAC_WR) && y->size)
					left &= ~m;
			}
			if (why)
				break;
			if (left)
			{
				if (k.fl & AB_LEAVE)
					why = "the function goes somewhere";
				const auto go = [&](u32 t) {
					if (t != AOT_NONE && !seen[t])
					{
						seen[t] = 1;
						st[n++] = t;
					}
				};
				//(partly written over on a way counts as not at all)
				go(k.taken);
				go(k.fall);
				if (k.jt != AOT_NONE)
					for (u32 i = 0; i < p.jt[k.jt].nt; i++)
						go(p.tgt[p.jt[k.jt].t0 + i]);
			}
			if (!n)
				break;
			b = st[--n];
		}
		if (why)
		{
			snprintf(err, errcap, "ftemp: the store at %08X isn't done : %s", pc, why);
			return false;
		}
	}
	return true;
}
