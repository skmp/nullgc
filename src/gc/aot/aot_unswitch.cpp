//a test that comes out the same every time around a loop is made once in front of it , each way it can come out has a copy of the loop
//w/o it (M , behind P_share : what the test is of is in front of the loop by then) . inner loops w/o calls , UW_WAYS copies , UW_ROWS
//rows more . in a copy a block that only one other leads to is part of that one .
//nobody comes back into a copy (BF_COPY) : it knows how the tests came out , who left one goes on in the loop as it was . so one way is
//that loop (the one w/ most in it) , but where nobody may come in at all : behind a test for ram , in a variant
#include "aot_share.h"
#include "gc/jit/passes.h"
#include <algorithm>
using std::min;

aot_unswitch_stats uw_n;
#define UW_WAYS 5
#define UW_ROWS 400
#define UW_LOOPS 32//of a function
#define UW_RAN 0xFF

//a way the tests can come out
struct uw_way
{
	u8 to[NIR_MAXB];//by block : the way out its test takes (UW_RAN : not decided)
	u8 on[NIR_MAXB];//somebody gets there
	u32 n;
	bool old;//the loop as it was
};
static uw_way W[UW_WAYS];
//the tests in front : block b's , then the next one or a way
struct uw_test
{
	u16 b;
	s16 next[2];//~way
};
static uw_test T[UW_WAYS];
static u32 nt, nw;
static opnd nm[UW_WAYS][NIR_MAXN];//what a node of the loop is in a copy
static u16 at[UW_WAYS][NIR_MAXB];//the block a block of the loop is in there
static u16 ofs[NIR_MAXB], cnt[NIR_MAXB], opred[NIR_MAXPRED];//the preds before
static u16 last[NIR_MAXB];//a block now : the one before whose way out it has
static u8 of[NIR_MAXB];//.. , its way + 1
static u32 h_nb;//the blocks there were
static u16 phi[NIR_MAXN];//a copy's phi : the one it is of , 0 none

static bool inv(const nfn& f, opnd o, u32 h, u32 depth)
{
	if (okind(o) != K_VAL || sh_out(f, o, h))
		return true;
	const irn& n = f.n[val_id(o)];
	bool ok = (kOps[n.op].fl & OF_PURE) && depth < 4;
	for (u32 k = 0; k < kOps[n.op].na && ok; k++)
		ok = inv(f, n.a[k], h, depth + 1);
	return ok;
}
static bool alike(const nfn& f, opnd a, opnd b, u32 h, u32 depth)
{
	u32 v, w;
	if (a == b || (sh_k(f, a, &v) && sh_k(f, b, &w) && v == w))
		return true;
	if (okind(a) != K_VAL || okind(b) != K_VAL || val_res(a) != val_res(b) || depth > 4 || sh_out(f, a, h) || sh_out(f, b, h))
		return false;
	const irn &x = f.n[val_id(a)], &y = f.n[val_id(b)];
	bool ok = x.op == y.op && x.ty == y.ty && f.aux[val_id(a)] == f.aux[val_id(b)];
	for (u32 k = 0; k < kOps[x.op].na && ok; k++)
		ok = alike(f, x.a[k], y.a[k], h, depth + 1);
	return ok;
}
static const irn& term(const nfn& f, u32 b)
{
	return f.n[sh_term(f, b)];
}
//who gets where in w , its rows
static void walk(const nfn& f, uw_way& w, u32 h)
{
	static u16 st[NIR_MAXB];
	memset(w.on, 0, f.nb);
	w.n = 0;
	w.on[h] = 1;
	st[0] = (u16)h;
	for (u32 n = 1; n;)
	{
		const u32 b = st[--n];
		w.n += f.b[b].seq_len;
		for (u32 s = 0; s < 2; s++)
			if (const u32 t = f.b[b].succ[s]; t != NIR_NOBLK && sh_in(t, h) && (w.to[b] == UW_RAN || w.to[b] == s) && !w.on[t])
			{
				w.on[t] = 1;
				st[n++] = (u16)t;
			}
	}
}
//the next test of w to make in front , NIR_NOBLK : none
static u32 next_of(const nfn& f, const uw_way& w, u32 h)
{
	for (u32 r = f.rpoi[h]; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		if (sh_in(b, h) && w.on[b] && w.to[b] == UW_RAN && term(f, b).op == OP_cbr && inv(f, term(f, b).a[0], h, 0))
			return b;
	}
	return NIR_NOBLK;
}
//how the tests of loop h can come out . in : somebody may come into it . false : it stays as it is
static bool plan(const nfn& f, u32 h, bool in)
{
	if (sh.pre[h] == SH_NOL || sh.call[h] || f.b[sh.pre[h]].succ[1] != NIR_NOBLK)
		return false;
	u32 n = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] == NIR_NOBLK || !sh_in(b, h))
			continue;
		n += f.b[b].seq_len;
		if (sh.lh[b] != h || (f.b[b].fl & BF_COPY) || f.b[b].succ[0] == f.b[b].succ[1])
			return false;
	}
	if (n > UW_ROWS)
		return false;
	memset(W[0].to, UW_RAN, f.nb);
	walk(f, W[0], h);
	nw = 1;
	nt = 0;
	s16* up[UW_WAYS] = {};//where a way is named
	u32 sum = n;
	for (u32 k = 0, done = 0; done < nw && nw < UW_WAYS; k = (k + 1) % nw)
	{
		const u32 b = next_of(f, W[k], h);
		done = b == NIR_NOBLK ? done + 1 : 0;
		if (b == NIR_NOBLK)
			continue;
		if (sum > n + UW_ROWS)
			break;
		uw_way &x = W[k], &y = W[nw];
		y = x;
		for (u32 c = 0; c < f.nb; c++)
			if (sh_in(c, h) && x.to[c] == UW_RAN && term(f, c).op == OP_cbr && alike(f, term(f, b).a[0], term(f, c).a[0], h, 0))
			{
				x.to[c] = 0;
				y.to[c] = 1;
			}
		sum -= x.n;
		walk(f, x, h);
		walk(f, y, h);
		sum += x.n + y.n;
		uw_test& t = T[nt];
		t.b = (u16)b;
		t.next[0] = (s16)~k;
		t.next[1] = (s16)~nw;
		if (up[k])
			*up[k] = (s16)nt;
		up[k] = &t.next[0];
		up[nw] = &t.next[1];
		nt++;
		nw++;
	}
	if (nw < 2)
		return false;
	u32 o = 0;
	for (u32 k = 0; k < nw; k++)
	{
		W[k].old = false;
		o = W[k].n > W[o].n ? k : o;
	}
	W[o].old = in;
	return true;
}
//what is wanted behind the loop has a phi where the loop is left . false : one can't have it
static bool close(nfn& f, u32 h)
{
	struct ex
	{
		opnd v, phi;
		u16 b;
	};
	static ex X[64];
	u32 n = 0;
	bool ok = true;
	const auto at_exit = [&](opnd v, u32 b) {
		u32 e = NIR_NOBLK;
		for (u32 r = 0; r < f.nrpo && e == NIR_NOBLK; r++)
		{
			const u32 x = f.rpo[r];
			if (sh_in(x, h) || !cfg_dom(f, x, b))
				continue;
			bool all = f.b[x].npred != 0;
			for (u32 k = 0; k < f.b[x].npred; k++)
				all &= f.rpoi[f.pred[f.b[x].pred_ofs + k]] == NIR_NOBLK || sh_in(f.pred[f.b[x].pred_ofs + k], h);
			e = all ? x : (u32)NIR_NOBLK;
		}
		for (u32 k = 0; k < n; k++)
			if (X[k].v == v && X[k].b == e)
				return X[k].phi;
		if (e == NIR_NOBLK || n == sizeof(X) / sizeof(X[0]))
		{
			ok = false;
			return v;
		}
		static opnd l[NIR_MAXPRED];
		for (u32 k = 0; k < f.b[e].npred; k++)
			l[k] = v;
		const u32 t = val_res(v) ? res_ty(f.n[val_id(v)], 1) : f.n[val_id(v)].ty;
		const u16 p = nir_node(f, OP_phi, (u8)t, mk_pool(nir_list(f, l, f.b[e].npred)), 0, 0, 0, NIR_NOGI);
		X[n++] = { v, mk_val(p, 0), (u16)e };
		return mk_val(p, 0);
	};
	const auto use = [&](opnd& o, u32 b) {
		if (okind(o) == K_VAL && !f.oflow && ok && sh_in(sh.blk[val_id(o)], h) && !sh_in(b, h))
			o = at_exit(o, b);
	};
	//(looked at first : nothing changes for a loop that can't)
	for (u32 pass = 0; pass < 2 && ok; pass++)
		for (u32 r = 0; r < f.nrpo; r++)
			for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				const u32 id = f.seq[i];
				irn& x = f.n[id];
				const auto see = [&](opnd& o, u32 w) {
					opnd q = o;
					use(q, w);
					if (pass)
						o = q;
				};
				if (x.op == OP_phi)
				{
					const u32 l = pool_idx(x.a[0]);
					for (u32 k = 0; k < f.b[b].npred; k++)
					{
						opnd o = list_at(f, l, k);
						see(o, f.pred[f.b[b].pred_ofs + k]);
						f.pool[l + 1 + k] = o;
					}
					continue;
				}
				for (u32 k = 0; k < kOps[x.op].na; k++)
					see(x.a[k], b);
				nir_lists(f, id, [&](opnd& o) { see(o, b); });
			}
	if (!ok || f.oflow)
		return false;
	for (u32 k = 0; k < n; k++)
		sh_ins(f.seq[blk_beg(f, X[k].b)], val_id(X[k].phi));
	sh_apply(f);
	return true;
}
//o of the loop in way w
static opnd in_way(u32 w, opnd o)//(a phi that went is another value of the loop , or one from outside)
{
	while (okind(o) == K_VAL && nm[w][val_id(o)])
	{
		const opnd x = nm[w][val_id(o)];
		if (okind(x) != K_VAL || !val_res(o))
			o = x;
		else
			o = mk_val(val_id(x), val_res(o));
	}
	return o;
}
static opnd test_of(nfn& f, opnd o, u32 h)
{
	u32 v;
	if (sh_k(f, o, &v))
		return sh_kop(f, v);
	if (okind(o) != K_VAL || sh_out(f, o, h))
		return o;
	const irn n = f.n[val_id(o)];
	opnd a[3] = { 0, 0, 0 };
	for (u32 k = 0; k < kOps[n.op].na; k++)
		a[k] = test_of(f, n.a[k], h);
	return mk_val(nb_add(f, n.op, n.ty, a[0], a[1], a[2], f.aux[val_id(o)], NIR_NOGI), val_res(o));
}
//the ways out of the loop in blocks [b0 , b1) have a block each : what only somebody behind it wants is made there
static void ways_out(nfn& f, u32 h, u32 b0, u32 b1)
{
	for (u32 b = b0; b < b1 && !f.oflow; b++)
	{
		const u16 i = nb_tail(f, (u16)b);
		if ((b0 ? of[b] == 0 : !sh_in(b, h)) || f.n[i].op != OP_cbr)
			continue;
		for (u32 k = 1; k < 3; k++)
			if (const u32 t = blk_id(f.n[i].a[k]); t < h_nb && !sh_in(t, h) && !f.oflow)
			{
				const u16 c = nir_blk(f, 0);
				f.b[c].fl = f.b[b].fl & BF_COPY;
				last[c] = last[b];
				of[c] = of[b];
				nb_at(f, c);
				nb_add(f, OP_br, T_NONE, mk_blk(t), 0, 0, 0, NIR_NOGI);
				f.n[i].a[k] = mk_blk(c);
			}
	}
}
static void copy(nfn& f, u32 h, u32 w)
{
	const uw_way& x = W[w];
	memset(nm[w], 0, sizeof(nm[w]));
	static u8 np[NIR_MAXB];
	memset(np, 0, f.nb);
	const u32 r0 = f.rpoi[h], nn = f.nn;
	const auto goes = [&](u32 b, u32 s) { return f.b[b].succ[s] != NIR_NOBLK && (x.to[b] == UW_RAN || x.to[b] == s); };
	for (u32 r = r0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], s = 0; s < 2 && sh_in(b, h) && x.on[b]; s++)
			if (goes(b, s) && sh_in(f.b[b].succ[s], h))
				np[f.b[b].succ[s]] = (u8)min(np[f.b[b].succ[s]] + 1, 2);
	static u16 into[NIR_MAXB];//goes on in this one
	for (u32 r = r0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		if (!sh_in(b, h) || !x.on[b])
			continue;
		into[b] = NIR_NOBLK;
		const bool two = goes(b, 0) && goes(b, 1);
		const u32 t = f.b[b].succ[goes(b, 0) ? 0 : 1];
		if (!two && t != h && sh_in(t, h) && np[t] == 1 && f.rpoi[t] > r)
		{
			bool look = false;
			for (u32 i = blk_beg(f, t); i < blk_lim(f, t); i++)
				look |= f.n[f.seq[i]].op == OP_gblk;
			into[b] = look ? (u16)NIR_NOBLK : (u16)t;
		}
	}
	//its blocks
	for (u32 r = r0; r < f.nrpo; r++)
		if (const u32 b = f.rpo[r]; sh_in(b, h) && x.on[b])
			at[w][b] = NIR_NOBLK;
	for (u32 r = r0; r < f.nrpo && !f.oflow; r++)
	{
		const u32 b = f.rpo[r];
		if (!sh_in(b, h) || !x.on[b])
			continue;
		if (at[w][b] == NIR_NOBLK)
		{
			const irb o = f.b[b];
			const u16 c = nir_blk(f, o.gpc);
			irb& q = f.b[c];
			q.g0 = o.g0;
			q.ng = o.ng;
			q.tpc = o.tpc;
			q.fpc = o.fpc;
			q.depth = o.depth;
			q.ann = o.ann;
			q.fl = (bfl_t)(o.fl | BF_COPY);
			at[w][b] = c;
			of[c] = (u8)(w + 1);
		}
		last[at[w][b]] = (u16)b;
		if (into[b] != NIR_NOBLK)
			at[w][into[b]] = at[w][b];
	}
	//.. their rows
	for (u32 r = r0; r < f.nrpo && !f.oflow; r++)
	{
		const u32 b = f.rpo[r];
		if (!sh_in(b, h) || !x.on[b])
			continue;
		nb_at(f, at[w][b]);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			const u32 id = f.seq[i];
			const irn n = f.n[id];
			if (n.op == OP_phi && b != h && np[b] == 1)
			{
				for (u32 k = 0; k < cnt[b]; k++)
				{
					const u32 p = opred[ofs[b] + k];
					if (sh_in(p, h) && x.on[p] && goes(p, f.b[p].succ[0] == b ? 0 : 1))
						nm[w][id] = list_at(f, pool_idx(n.a[0]), k);
				}
				continue;
			}
			if (i + 1 == blk_lim(f, b) && n.op == OP_cbr && x.to[b] != UW_RAN)
			{
				if (into[b] == NIR_NOBLK)
					nb_add(f, OP_br, T_NONE, mk_blk(f.b[b].succ[x.to[b]]), 0, 0, 0, NIR_NOGI);
				continue;
			}
			if (i + 1 == blk_lim(f, b) && into[b] != NIR_NOBLK)
				continue;
			const u32 c = nir_node(f, n.op, n.ty, n.a[0], n.a[1], n.a[2], f.aux[id], f.gidx[id]);
			if (f.oflow)
				return;
			f.n[c].fl = n.fl;
			if (const u32 l = f.vmap[id]; l != NIR_NOSMAP)
			{
				const u32 m = list_len(f, l);
				const u16 to = nir_list(f, 0, 0);
				for (u32 k = 0; k < m; k++)
					nir_pool(f, f.pool[l + 1 + k]);
				if (f.oflow)
					return;
				f.pool[to] = m;
				f.vmap[c] = to;
			}
			phi[c] = n.op == OP_phi ? (u16)id : (u16)0;
			nm[w][id] = mk_val(c, 0);
			nb_keep(f, (u16)c);
		}
	}
	for (u32 c = nn; c < f.nn && !f.oflow; c++)
	{
		irn& n = f.n[c];
		if (n.op == OP_phi)
			continue;
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (okind(n.a[k]) == K_VAL)
				n.a[k] = in_way(w, n.a[k]);
			else if (okind(n.a[k]) == K_BLK && sh_in(blk_id(n.a[k]), h))
				n.a[k] = mk_blk(at[w][blk_id(n.a[k])]);
		nir_lists(f, c, [&](opnd& o) { o = in_way(w, o); });
	}
}
static bool split(nfn& f, u32 h, bool in)
{
	if (!plan(f, h, in))
		return false;
	//(room for the copies , the phis behind them and the lists of both)
	u32 rows = 0, lists = 0, bl = 0;
	for (u32 k = 0; k < nw; k++)
		rows += W[k].n;
	for (u32 b = 0; b < f.nb; b++)
	{
		const bool in = f.rpoi[b] != NIR_NOBLK && sh_in(b, h);
		bl += in;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 l = in ? f.vmap[f.seq[i]] : NIR_NOSMAP;
			lists += l != NIR_NOSMAP ? nw * (list_len(f, l) + 1) : 0;
			lists += f.n[f.seq[i]].op == OP_phi ? (in ? nw : 1) * (f.b[b].npred + nw + 1) : 0;
		}
	}
	if (f.nn + rows + 1024 > f.maxn || f.nseq + rows + 1024 > f.maxseq || f.npool + lists + 64 * (f.npred + 1) > f.maxpool || f.nb + 3 * nw * bl + 8 > f.maxb || f.npred + 4 * nw * bl + 16 > f.maxpred)
		return false;
	if (!close(f, h))
		return false;
	sh_look(f);
	const u32 pre = sh.pre[h], nb = h_nb = f.nb;
	memcpy(opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < nb; b++)
	{
		ofs[b] = f.b[b].pred_ofs;
		cnt[b] = f.b[b].npred;
		last[b] = (u16)b;
	}
	memset(of, 0, sizeof(of));
	memset(phi, 0, sizeof(phi));
	bool keep = false;
	for (u32 k = 0; k < nw; k++)
		keep |= W[k].old;
	nb_begin(f);
	for (u32 b = 0; b < nb; b++)
	{
		nb_at(f, (u16)b);
		if (!keep && sh_in(b, h))
		{
			nb_add(f, OP_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
			continue;
		}
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) - (b == pre); i++)
			nb_keep(f, f.seq[i]);
	}
	//(succ is asked for still)
	for (u32 b = 0; b < nb && !keep; b++)
		if (sh_in(b, h))
			nir_term_succ(term(f, b), f.b[b].succ);
	for (u32 k = 0; k < nw && !f.oflow; k++)
		if (!W[k].old)
		{
			copy(f, h, k);
			uw_n.copies++;
		}
	const u32 nc = f.nb;
	if (keep)
		ways_out(f, h, 0, nb);
	ways_out(f, h, nb, nc);
	u16 tb[UW_WAYS];
	for (u32 k = 0; k < nt && !f.oflow; k++)
	{
		tb[k] = k ? nir_blk(f, 0) : (u16)pre;
		last[tb[k]] = (u16)pre;
	}
	for (u32 k = 0; k < nt && !f.oflow; k++)
	{
		nb_at(f, tb[k]);
		const auto to = [&](s16 x) { return mk_blk(x >= 0 ? tb[x] : W[~x].old ? (u16)h
			                                                                  : at[~x][h]); };
		const opnd c = test_of(f, term(f, T[k].b).a[0], h);
		nb_add(f, OP_cbr, T_NONE, c, to(T[k].next[0]), to(T[k].next[1]), 0, NIR_NOGI);
	}
	nb_end(f);
	if (f.oflow)
		return true;
	for (u32 b = 0; b < f.nb; b++)
		if (f.b[b].seq_len)
		{
			f.b[b].succ[0] = f.b[b].succ[1] = NIR_NOBLK;
			nir_term_succ(term(f, b), f.b[b].succ);
		}
	uw_n.loops++;
	uw_n.tests += nt;
	//the phis' operands by who comes now
	cfg_build(f);
	static opnd v[NIR_MAXPRED];
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		bool as = b < nb && f.b[b].npred == cnt[b];
		for (u32 k = 0; k < f.b[b].npred && as; k++)
			as = f.pred[f.b[b].pred_ofs + k] == opred[ofs[b] + k];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			const u32 id = f.seq[i], o = of[b] ? phi[id] : id, t = of[b] ? sh.blk[o] : b, l = pool_idx(f.n[o].a[0]);
			for (u32 j = 0; j < f.b[b].npred; j++)
			{
				const u32 p = f.pred[f.b[b].pred_ofs + j];
				v[j] = 0;
				for (u32 q = 0; q < cnt[t]; q++)
					if (opred[ofs[t] + q] == last[p])
						v[j] = of[p] ? in_way(of[p] - 1u, list_at(f, l, q)) : list_at(f, l, q);
			}
			f.n[id].a[1] = as ? f.n[id].a[0] : mk_pool(nir_list(f, v, f.b[b].npred));
		}
	}
	for (u32 i = 0; i < f.nseq && !f.oflow; i++)
		if (irn& n = f.n[f.seq[i]]; n.op == OP_phi)
		{
			n.a[0] = n.a[1];
			n.a[1] = 0;
		}
	return true;
}
//a phi that gets the same on every way is that
static void same_phis(nfn& f)
{
	for (bool any = true; any;)
	{
		any = false;
		for (u32 r = 0; r < f.nrpo; r++)
			for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
			{
				const u32 id = f.seq[i], l = pool_idx(f.n[id].a[0]);
				opnd v = 0;
				bool one = !sh.rep[id];
				for (u32 k = 0; k < f.b[b].npred && one; k++)
				{
					const opnd o = sh_r(list_at(f, l, k));
					one = o == v || !v || o == mk_val(id, 0);
					v = o == mk_val(id, 0) ? v : o;
				}
				if (!one || !v)
					continue;
				sh.rep[id] = v;
				sh.chg = any = true;
			}
	}
}
static void unswitch_run(nfn& f, const jit_profile& p)
{
	if (!aot_cur.p || f.oflow)
		return;
	const bool var = aot_cur.fn >= aot_cur.p->fn.n || aot_cur.p->fn[aot_cur.fn].var;
	static u8 seen[NIR_MAXB];
	memset(seen, 0, sizeof(seen));
	bool any = false;
	sh_look(f);
	for (u32 n = 0; n < UW_LOOPS && !f.oflow; n++)
	{
		bool did = false;
		for (u32 r = 0; r < f.nrpo && !did; r++)
			if (const u32 h = f.rpo[r]; sh.lh[h] == h && !seen[h] && !(f.b[h].fl & BF_COPY))
			{
				seen[h] = 1;
				did = split(f, h, !var && !(f.b[h].fl & (BF_RAM | BF_NOENT)));
			}
		if (!did)
			break;
		any = true;
		if (f.oflow)
			break;
		sh_look(f);
		same_phis(f);
		sh_apply(f);
		sh_look(f);
	}
	if (any && !f.oflow)
		P_dce.run(f, p);
}
const jit_pass P_unswitch = { "unswitch", unswitch_run, P_MIR | P_SSA, 0, P_USES | P_CFG };
