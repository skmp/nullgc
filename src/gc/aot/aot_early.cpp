//P_early (H , ssa , the last before the registers) : a value the context wants at the end of a block goes there right before the last
//row of the block that wants it , not where all of them are stored : its register may be that row's result , and one that lives on
//needs no slot of its own . up over what neither leaves nor looks at the slot . singles left as they are (ltst) not over what may go to C : that
//makes doubles of what the marks say is there , and their mark comes later
#include "aot_late.h"
#include "aot_opt.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"

#define EA_FAR 600//rows
u32 ea_n;

static u32 val_of(const irn& n, u32 k)
{
	return okind(n.a[k]) == K_VAL ? val_id(n.a[k]) : ~0u;
}
//row id wants what s stores
static bool wants(const nfn& f, const irn& s, u32 id)
{
	const irn& n = f.n[id];
	for (u32 k = 0; k < kOps[n.op].na; k++)
		if (const u32 v = val_of(n, k); v != ~0u && (v == val_of(s, 1) || v == val_of(s, 2)))
			return true;
	return false;
}
//store s may go over row id
static bool over(const nfn& f, const irn& s, u32 id)
{
	const irn& n = f.n[id];
	const u32 op = n.op, a = slot_of(s.a[0]);
	if ((kOps[op].fl & OF_PHI) || op == OP_h_cvget)
		return false;
	for (u32 r = 0; r < kOps[op].nr; r++)
		for (u32 k = 1; k < 3; k++)
			if (val_of(s, k) == id)
				return false;
	if (op == OP_h_stctx || op == OP_h_ldctx || op == OP_a32_ltst)
	{
		const u32 b = slot_of(n.a[0]);
		return a != b && (s.op != OP_a32_ltst || a + 32 != b) && (op != OP_a32_ltst || b + 32 != a);
	}
	//(a look makes doubles of its own only)
	if (op == OP_a32_ltmk || op == OP_a32_ltlk)
	{
		const u32 b = slot_of(n.a[0]), l = op == OP_a32_ltlk ? 1 : f.aux[id] & 15;
		return a - b >= l && a - 32 - b >= l;
	}
	return aot_quiet(f, id) || (s.op == OP_h_stctx && ((op >= OP_a32_fld8 && op <= OP_a32_fst32) || (op >= OP_a32_fmld && op <= OP_a32_fmst2)));
}
static u8 to[NIR_MAXN];//it goes
static u16 nxt[NIR_MAXN], hd[NIR_MAXN + NIR_MAXB], tl[NIR_MAXN + NIR_MAXB];//those behind a row that stays , in front of a block , as they were
static void keep(nfn& f, u32 at)
{
	for (u32 k = hd[at]; k; k = nxt[k - 1])
		nb_keep(f, (u16)(k - 1));
}
static void early_run(nfn& f, const jit_profile&)
{
	bool any = false;
	memset(to, 0, f.nn);
	memset(hd, 0, sizeof(hd));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 beg = blk_beg(f, b), i = beg; i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& s = f.n[id];
			if ((s.op != OP_h_stctx && s.op != OP_a32_ltst) || val_of(s, 1) == ~0u || f.n[val_of(s, 1)].op == OP_h_const)
				continue;
			u32 q = i;
			while (q > beg && i - q < EA_FAR && over(f, s, f.seq[q - 1]) && !wants(f, s, f.seq[q - 1]))
				q--;
			if (q > beg && over(f, s, f.seq[q - 1]))
				q--;
			if (q == i)
				continue;
			while (q > beg && to[f.seq[q - 1]])
				q--;
			const u32 at = q == beg ? NIR_MAXN + b : f.seq[q - 1];
			to[id] = 1;
			nxt[id] = 0;
			(hd[at] ? nxt[tl[at] - 1] : hd[at]) = (u16)(id + 1);
			tl[at] = (u16)(id + 1);
			ea_n++;
			any = true;
		}
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		keep(f, NIR_MAXN + b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!to[f.seq[i]])
			{
				nb_keep(f, f.seq[i]);
				keep(f, f.seq[i]);
			}
	}
	nb_end(f);
}
const jit_pass P_early = { "early", early_run, P_HIR | P_SSA, 0, P_USES };
