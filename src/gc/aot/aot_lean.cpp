//lean copies (docs/dynarec/AOT.md , passes 1) : a function some callers want everything of (nobody knows who calls it , a call through
//a pointer comes next , ..) has to give all it changes , the callers that read little pay for it . they get a copy that gives what they
//read . no assumption : who isn't known goes to the full one (the generic one : the standard entry , the ways back in) , and so does a
//call whose caller has to give everything itself . so the full one calls full ones , the copy's calls are among those that read little :
//it goes on down , round by round
#include "aot.h"
#include "aot_flow.h"
#include "aot_hle.h"
#include <algorithm>

#define LEAN_ROUNDS 24
#define LEAN_SAVE 6//what the calls save at least , each
#define LEAN_SHARE 4//.. in all , of its insns

struct lcall
{
	u32 to, site;//the one it is a copy of
	u32 w, c;
	sset s;//read after it
};
static avec<lcall> L;
static avec<u32> LN, OF;//fn -> its lean copy , a lean copy -> what of (AOT_NONE)

//what giving m takes : a store there , a load or a move for it where it is read . an fpr is two lanes and often a convert
static u32 cost(const sset& m)
{
	sset o = m;
	u32 n = 0;
	for (u32 i = 0; i < 32; i++)
	{
		n += 2 * ss_has(m, S_PS0 + i) + ss_has(m, S_PS1 + i);
		ss_del(o, S_PS0 + i);
		ss_del(o, S_PS1 + i);
	}
	return n + (u32)__builtin_popcountll(o.m[0]) + (u32)__builtin_popcountll(o.m[1]);
}
static sset both(const sset& a, const sset& b)
{
	return { { a.m[0] & b.m[0], a.m[1] & b.m[1] } };
}
struct lat
{
	aot_prog* p;
	u32 fn;
};
static void at(void* u, u32 b, const sset& s)
{
	const lat& x = *(const lat*)u;
	const aot_prog& p = *x.p;
	const u32 si = p.blk[p.fn[x.fn].b0 + b].site;
	const aot_site& t = p.site[si];
	if (t.nt != 1 || !t.all || (t.kind != LE_CALL && t.kind != LE_TAIL) || aot_hle_all(p, t))
		return;
	const u32 to = p.tgt[t.t0];
	if ((p.fn[to].fl & (AFN_CTXSW | AFN_BIG | AFN_BAD | AFN_HELPER | AFN_NORET)) || !p.fn[to].fa.ok || p.fn[to].pc == p.entry)
		return;
	av_add(L) = { OF[to] != AOT_NONE ? OF[to] : to, si, aot_loop_w(b), cost(both(s, p.fn[to].fa.chg)), s };
}
//the ways to part the calls [a , e) : the ones that read the least together , up to the one w/ the most to gain
static u32 part(const aot_prog& p, u32 a, u32 e)
{
	const aot_fn& f = p.fn[L[a].to];
	const u32 all = cost(both(f.sum.live_out, f.fa.chg));
	std::sort(L.p + a, L.p + e, [](const lcall& x, const lcall& y) { return x.c != y.c ? x.c < y.c : x.site < y.site; });
	sset u = ss_none();
	u64 w = 0, best = 0;
	u32 n = 0;
	for (u32 k = a; k < e; k++)
	{
		ss_or(u, L[k].s);
		w += L[k].w;
		const u32 c = cost(both(u, f.fa.chg)), g = all > c ? all - c : 0;
		if (g >= LEAN_SAVE && w * g > best)
		{
			best = w * g;
			n = k + 1 - a;
		}
	}
	return best * LEAN_SHARE >= f.ni ? n : 0;
}
//aot_prog.var again , the lean ones behind the others of their function
static void list(aot_prog& p)
{
	avec<aot_variant> v = { 0, 0, 0 };
	avec<u32> by = { 0, 0, 0 };
	for (u32 i = 0; i < p.fn.n; i++)
		if (OF[i] != AOT_NONE)
			av_add(by) = i;
	std::sort(by.p, by.p + by.n, [&](u32 a, u32 b) { return p.fn[a].base != p.fn[b].base ? p.fn[a].base < p.fn[b].base : a < b; });
	for (u32 i = 0, k = 0; i < p.nbase; i++)
	{
		const u32 v0 = p.fn[i].v0, nv = p.fn[i].nv;
		p.fn[i].v0 = v.n;
		for (u32 q = 0; q < nv; q++)
			av_add(v) = p.var[v0 + q];
		for (; k < by.n && p.fn[by[k]].base == i; k++)
		{
			aot_variant& x = av_add(v);
			x = p.var[v0 + p.fn[OF[by[k]]].var];
			x.at = by[k];
			x.lean = true;
			x.chk = false;
			x.uses = x.w = 0;
			p.fn[by[k]].var = v.n - 1 - p.fn[i].v0;
		}
		p.fn[i].nv = v.n - p.fn[i].v0;
	}
	for (u32 k = 0; k < L.n; k++)
		if (const u32 t = p.tgt[p.site[L[k].site].t0]; OF[t] != AOT_NONE)
		{
			aot_variant& x = v[p.fn[p.fn[t].base].v0 + p.fn[t].var];
			x.uses++;
			x.w += L[k].w;
		}
	av_free(p.var);
	p.var = v;
	av_free(by);
}

bool aot_lean(aot_prog& p)
{
	const u32 as = AA_CODE_COMPLETE | AA_CODE_CONSTANT | AA_CONTEXT_PRIVATE | AA_OS_TRANSPARENT | AA_LR_PAIRED;
	if (!p.nbase || (p.cfg->assume & as) != as || !aot_on(*p.cfg, ANP_LEAN) || !aot_on(*p.cfg, ANP_SUMS))
		return false;
	LN.n = OF.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
		av_add(LN) = av_add(OF) = AOT_NONE;
	const u32 n = p.fn.n;
	for (u32 r = 0; r < LEAN_ROUNDS; r++)
	{
		L.n = 0;
		for (u32 i = 0; i < p.fn.n; i++)
		{
			if (!p.fn[i].nb || (p.fn[i].fl & (AFN_BIG | AFN_BAD)))
				continue;
			lat x = { &p, i };
			aot_depths(p, i);
			aot_after(p, i, at, &x);
		}
		std::sort(L.p, L.p + L.n, [](const lcall& x, const lcall& y) { return x.to != y.to ? x.to < y.to : x.site < y.site; });
		bool ch = false;
		for (u32 a = 0, e; a < L.n; a = e)
		{
			const u32 to = L[a].to;
			for (e = a; e < L.n && L[e].to == to; e++)
				;
			u32 m = 0;
			if (LN[to] == AOT_NONE)
			{
				m = r + 1 < LEAN_ROUNDS ? part(p, a, e) : 0;
				if (!m)
					continue;
				const u32 c = aot_copy_fn(p, to, 0);
				p.fn[c].base = p.fn[to].base;
				p.fn[c].fl = (p.fn[c].fl | AFN_CALLERS) & ~(u32)AFN_TAKEN;
				LN[to] = c;
				av_add(LN) = AOT_NONE;
				av_add(OF) = to;
			}
			//(those that read no more than the others there)
			for (u32 k = a; k < e; k++)
			{
				sset s = L[k].s;
				ss_andn(s, p.fn[LN[to]].sum.live_out);
				const u32 t = (m ? k < a + m : !ss_any(s)) ? LN[to] : to;
				u32& g = p.tgt[p.site[L[k].site].t0];
				ch |= g != t;
				g = t;
			}
		}
		if (!ch)
			break;
		aot_graph(p);
		aot_live_down(p);
	}
	if (p.fn.n == n)
		return false;
	list(p);
	return true;
}
