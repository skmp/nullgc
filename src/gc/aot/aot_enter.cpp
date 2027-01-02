//where a function can be entered again (docs/dynarec/AOT-FILE.md 5) : behind its calls , at the heads that look at the time , behind the
//insns that may leave . what is alive there comes out of the context : aot_enter_valid.cpp says of what , aot_rcp.cpp has the code
#include "aot_nat.h"
#include "gc/jit/passes.h"
#include "gc/jit/ra.h"

//---- heads w/ a test for ram in front (BF_TEST) ---- by block : its first row , the head's own (AOT_NONE : no such block)
struct tst
{
	u32 at, head;
};
static tst T[NIR_MAXB];
static void find_tests(const nfn& f)
{
	const auto last = [&f](u32 b) { return f.seq[blk_lim(f, b) - 1]; };
	const auto miss = [&](u32 b) {
		const irn& n = f.n[last(b)];
		return n.op == OP_h_exit && imm_val(n.a[0]) == EK_PRECOND;
	};
	for (u32 b = 0; b < f.nb; b++)
	{
		tst& t = T[b];
		t = { AOT_NONE, AOT_NONE };
		bool is = false;
		if (!(f.b[b].fl & BF_TEST) || f.rpoi[b] == NIR_NOBLK)
			continue;
		t.at = blk_beg(f, b);
		while (f.n[f.seq[t.at]].op == OP_h_phi)
			t.at++;
		for (u32 x = b, d = 0; x != NIR_NOBLK && d < NIR_MAXB && t.head == AOT_NONE; d++)
		{
			for (u32 i = blk_beg(f, x); i < blk_lim(f, x) && t.head == AOT_NONE; i++)
				t.head = h_was(f.n[f.seq[i]].op) == OP_h_gblk || f.n[f.seq[i]].op == OP_a32_gblk ? f.seq[i] : AOT_NONE;
			const u32 s = f.b[x].succ[0], e = f.b[x].succ[1], m = e != NIR_NOBLK && miss(e) ? e : s;
			if (t.head == AOT_NONE && e != NIR_NOBLK)
				is |= miss(m);
			x = m == s && e != NIR_NOBLK ? e : s;
		}
		if (!is)
			t.head = AOT_NONE;
	}
}
static bool is_pt(const nfn& f, u32 b, u32 i, bool* after, u32* gpc)
{
	if (T[b].head != AOT_NONE && i == T[b].at)
	{
		*after = false;
		*gpc = f.aux[T[b].head];
		return true;
	}
	const u32 id = f.seq[i], op = f.n[id].op, gi = f.gidx[id];
	*after = op == OP_a32_call || op == OP_a32_calli;
	if (*after)
	{
		*gpc = gi < f.ng ? f.g[gi].gpc + 4 : 0;
		return gi < f.ng && !(f.eff[opay(f.n[id].a[h_effk(op)]) & 0xFFFF].fl & EF_NORET);
	}
	*gpc = f.aux[id];
	for (u32 x = 0; x < f.nb; x++)
		if (T[x].head == id)
			return false;
	return op == OP_a32_gblk || (op == OP_a32_gchg && i && f.n[f.seq[i - 1]].op == OP_h_chk_npc);
}
void an_pt_free(an_pt& p)
{
	av_free(p.x);
	av_free(p.to);
	av_free(p.tst);
}
void an_points(const nfn& f, avec<an_pt>& pt)
{
	for (u32 i = 0; i < pt.n; i++)
		an_pt_free(pt[i]);
	pt.n = 0;
	//(a variant is entered by its callers only : who left it goes on in the generic one)
	const aot_prog* p = aot_cur.p;
	if (p && (aot_cur.fn >= p->fn.n || p->fn[aot_cur.fn].var))
		return;
	const auto put = [&](u32 id, bool after, u32 gpc, bool opt) {
		for (u32 k = 0; k < pt.n; k++)
			if (pt[k].id == id && pt[k].after == after)
				return;
		an_pt& x = av_add(pt);
		x.id = id;
		x.after = after;
		x.opt = opt;
		x.gpc = gpc;
		x.why = ANW_VALUE;//(until it is made)
		x.ret = ANX_NONE;
	};
	find_tests(f);
	bool after;
	u32 gpc;
	//(a loop's copies are entered in the loop itself . one w/o that nowhere : told once)
	const auto copy = [&f](u32 b) { return (f.b[b].fl & BF_COPY) != 0; };
	const auto told = [&](u32 pc) {
		bool r = false;
		for (u32 k = 0; k < pt.n; k++)
			r |= pt[k].gpc == pc;
		return r;
	};
	for (u32 k = 0; k < 2 * f.nrpo; k++)
		for (u32 b = f.rpo[k % f.nrpo], i = blk_beg(f, b); i < blk_lim(f, b) && copy(b) == (k >= f.nrpo); i++)
			if (is_pt(f, b, i, &after, &gpc) && !(copy(b) && told(gpc)))
				put(f.seq[i], after, gpc, false);
	//(a branch goes there too : who comes by that has none of what is known behind the call . the head of its block has what all have)
	for (u32 k = 0, n = pt.n; k < n; k++)
		for (u32 i = 0; i < f.nseq && pt[k].after; i++)
			if (const u32 id = f.seq[i]; f.n[id].op == OP_a32_gchg && f.aux[id] == pt[k].gpc)
				put(id, false, pt[k].gpc, false);
	//(every other block of the guest's)
	for (u32 k = 0; k < f.nrpo; k++)
		for (u32 i = blk_beg(f, f.rpo[k]); i < blk_lim(f, f.rpo[k]) && !copy(f.rpo[k]); i++)
			if (const u32 id = f.seq[i]; f.n[id].op == OP_a32_gchg && f.gidx[id] < f.ng && f.g[f.gidx[id]].gpc == f.aux[id] && !aot_inlined(f.gidx[id]))
				put(id, false, f.aux[id], true);
}
