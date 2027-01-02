//P_sink (M , ssa , value maps : behind P_promote) : what the slots' values leave to do
//  equal phis   two slots w/ one value on every way (the lanes of a single loaded into both) are one phi
//  singles      a phi of f64s that are all f32s widened is an f32 , widened where somebody wants the f64 : maps don't . so are a
//               single's op of such ones and a compare of two : the lifter only knows it of what the block has loaded
//  places       a pure value nobody wants in its block goes down to where it runs least : a loop's compare for a cr field , a
//               float widened , whose uses are behind the loop . on the way out of the loop when a phi there takes it
//               a double's product that only a sum behind it in its block takes is that one's (fast alone)
//no value is made on a way it wasn't made on before
#include "aot_opt.h"
#include "aot_alloc.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include "gc/jit/pins.h"

#define NP_MAX 4096//phis looked at in a block

struct snk
{
	u16 blk[NIR_MAXN];
	u32 w[NIR_MAXB];
	aot_loops lp;
	opnd rep[NIR_MAXN];//0 : itself
	u8 f32[NIR_MAXN];//a phi , an op that is a single
	u8 wants[NIR_MAXN];//somebody takes all of the f64
	u16 wide[NIR_MAXN], twin[NIR_MAXN];//it widened , a constant as a single
	u16 opred[NIR_MAXPRED], oofs[NIR_MAXB], onp[NIR_MAXB], from[NIR_MAXB];
	u16 to[NIR_MAXN];//the block it goes to
	u8 kept[NIR_MAXN];
	u16 nuse[NIR_MAXN];
};
static snk K;
u32 ca_n;

static opnd rep(opnd o)
{
	while (okind(o) == K_VAL && K.rep[val_id(o)])
		o = K.rep[val_id(o)];
	return o;
}
static INLINE bool phi_of(const nfn& f, u32 id)
{
	return f.n[id].op == OP_phi;
}
static void blocks(nfn& f)
{
	memset(K.blk, 0xFF, f.nn * sizeof(u16));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			K.blk[f.seq[i]] = (u16)b;
}

//---- equal phis ----
struct pp
{
	u16 a, b;
};
static pp as[NP_MAX];
static u32 nas;
static bool eq_val(const nfn& f, opnd x, opnd y, u32 deep);
//as if they were : every way brings the same then
static bool eq_phi(const nfn& f, u32 a, u32 b, u32 deep)
{
	for (u32 i = 0; i < nas; i++)
		if (as[i].a == a && as[i].b == b)
			return true;
	if (K.blk[a] != K.blk[b] || f.n[a].ty != f.n[b].ty || nas == NP_MAX || deep > 200)
		return false;
	const u32 la = pool_idx(f.n[a].a[0]), lb = pool_idx(f.n[b].a[0]);
	as[nas++] = pp{ (u16)a, (u16)b };
	for (u32 k = 0; k < list_len(f, la); k++)
		if (!eq_val(f, list_at(f, la, k), list_at(f, lb, k), deep + 1))
			return false;
	return true;
}
static bool eq_val(const nfn& f, opnd x, opnd y, u32 deep)
{
	x = o_bare(rep(x));
	y = o_bare(rep(y));
	if (x == y)
		return true;
	if (okind(x) != K_VAL || okind(y) != K_VAL)
		return false;
	const irn &a = f.n[val_id(x)], &b = f.n[val_id(y)];
	if (a.op == OP_phi && b.op == OP_phi)
		return eq_phi(f, val_id(x), val_id(y), deep);
	return a.op == b.op && a.ty == b.ty && (a.op == OP_const || a.op == OP_fcvt_sd) && f.aux[val_id(x)] == f.aux[val_id(y)] && ((!a.a[0] && !b.a[0]) || (a.a[0] && b.a[0] && okind(a.a[0]) == okind(b.a[0]) && (okind(a.a[0]) == K_POOL ? f.pool[pool_idx(a.a[0])] == f.pool[pool_idx(b.a[0])] : eq_val(f, a.a[0], b.a[0], deep + 1))));
}
static void equal(nfn& f)
{
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && phi_of(f, f.seq[i]); i++)
			for (u32 j = blk_beg(f, b); j < i && !K.rep[f.seq[i]]; j++)
			{
				if (K.rep[f.seq[j]] || f.n[f.seq[i]].ty != f.n[f.seq[j]].ty)
					continue;
				nas = 0;
				if (!eq_phi(f, f.seq[j], f.seq[i], 0))
					continue;
				for (u32 k = 0; k < nas; k++)
					if (rep(mk_val(as[k].a, 0)) != rep(mk_val(as[k].b, 0)))
						K.rep[val_id(rep(mk_val(as[k].b, 0)))] = rep(mk_val(as[k].a, 0));
			}
}

//---- singles ----
static u16 made(nfn& f, u32 op, u32 ty, opnd a, u32 aux)
{
	const u16 id = nir_node(f, (u16)op, (u8)ty, a, 0, 0, aux, NIR_NOGI);
	K.rep[id] = 0;
	K.f32[id] = 0;
	return id;
}
//a constant the f32 has all of
bool aot_k_single(const nfn& f, const irn& n, u32* bits)
{
	if (n.op != OP_const || n.ty != T_F64 || okind(n.a[0]) != K_POOL)
		return false;
	double d;
	const u64 v = f.pool[pool_idx(n.a[0])];
	memcpy(&d, &v, 8);
	const float s = (float)d;
	const double q = s;
	memcpy(bits, &s, 4);
	return !memcmp(&q, &d, 8) && (*bits & 0x7F800000) != 0x7F800000 && ((*bits & 0x7F800000) || !(*bits & 0x7FFFFFFF));
}
//what an f32 has all of
static bool single(const nfn& f, opnd o)
{
	u32 c;
	o = rep(o);
	return okind(o) == K_VAL && (K.f32[val_id(o)] || f.n[val_id(o)].op == OP_fcvt_sd || aot_k_single(f, f.n[val_id(o)], &c));
}
static bool singles_of(const nfn& f, const irn& n)
{
	for (u32 k = 0; k < kOps[n.op].na; k++)
		if (!single(f, n.a[k]))
			return false;
	return true;
}
//(a double's : if all it is for is to be rounded . of two singles that is the f32's op , not of a product and a sum , but fmadds is
//made so everywhere)
static bool may_op(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op;
	return (op == OP_ff2 || op == OP_ff3) && (f.aux[id] < 4 || (!K.wants[id] && (op == OP_ff2 || (f.gidx[id] < f.ng && f.g[f.gidx[id]].word >> 26 == 59))));
}
//.. as that f32
static opnd narrow(nfn& f, opnd o)
{
	const u32 v = val_id(rep(o));
	u32 c = 0;
	if (K.f32[v])
		return mk_val(v, 0);
	if (f.n[v].op == OP_fcvt_sd)
		return f.n[v].a[0];
	aot_k_single(f, f.n[v], &c);
	if (K.twin[v] == NIR_NOBLK)
		K.twin[v] = made(f, OP_const, T_F32, 0, c);
	return mk_val(K.twin[v], 0);
}
static void singles(nfn& f)
{
	memset(K.wants, 0, f.nn);
	const auto wants = [&](opnd o) {
		if (okind(o) == K_VAL)
			K.wants[val_id(rep(o))] = 1;
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		for (u32 k = 0; k < kOps[f.n[id].op].na && f.n[id].op != OP_fcvt_ds; k++)
			wants(f.n[id].a[k]);
		nir_lists(f, id, [&](opnd& o) { wants(o); });
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		K.f32[id] = ((f.n[id].op == OP_phi && f.n[id].ty == T_F64) || may_op(f, id)) && !K.rep[id] && f.rpoi[K.blk[id]] != NIR_NOBLK;
	}
	//(the ways' widened singles , against the places that want an f64)
	for (bool chg = true; chg;)
	{
		chg = false;
		static s64 won[NIR_MAXN];
		for (u32 i = 0; i < f.nseq; i++)
			won[f.seq[i]] = 0;
		for (u32 i = 0; i < f.nseq; i++)
		{
			const u32 id = f.seq[i], b = K.blk[id];
			const irn& n = f.n[id];
			if (f.rpoi[b] == NIR_NOBLK)
				continue;
			if (n.op != OP_phi)
			{
				if (K.f32[id] && !singles_of(f, n))
					K.f32[id] = 0, chg = true;
				//(it needn't be rounded any more)
				won[id] += K.f32[id] ? K.w[b] : 0;
				for (u32 k = 0; k < kOps[n.op].na && !K.f32[id] && n.op != OP_fcvt_ds && !(n.op == OP_ffcmp && singles_of(f, n)); k++)
					if (const opnd o = rep(n.a[k]); okind(o) == K_VAL && K.f32[val_id(o)])
						won[val_id(o)] -= K.w[b];
				continue;
			}
			for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
			{
				const opnd o = rep(list_at(f, l, k));
				const irn* d = okind(o) == K_VAL ? &f.n[val_id(o)] : 0;
				if (K.f32[id])
				{
					if (!single(f, o))
						K.f32[id] = 0, chg = true;
					else if (d->op == OP_fcvt_sd)
						won[id] += K.w[K.blk[val_id(o)]];
				}
				else if (d && K.f32[val_id(o)])
					won[val_id(o)] -= K.w[f.pred[f.b[b].pred_ofs + k]];
			}
		}
		for (u32 i = 0; i < f.nseq && !chg; i++)
			if (const u32 id = f.seq[i]; K.f32[id] && won[id] < 0)
				K.f32[id] = 0, chg = true;
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		irn& n = f.n[id];
		if (!K.f32[id] && !(n.op == OP_ffcmp && !K.rep[id] && singles_of(f, n)))
			continue;
		if (n.op == OP_phi)
			for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
			{
				const opnd o = narrow(f, list_at(f, l, k));
				f.pool[l + 1 + k] = o;
			}
		else
		{
			for (u32 k = 0, e = kOps[n.op].na; k < e; k++)
			{
				const opnd o = narrow(f, n.a[k]);
				f.n[id].a[k] = o;
			}
			f.aux[id] &= 3;
			f.n[id].op = n.op == OP_ffcmp ? OP_fscmp : n.op == OP_ff2 ? OP_fs2
			                                                          : OP_fs3;
		}
		if (K.f32[id])
			f.n[id].ty = T_F32;
	}
}
//the operands as they are now , o of node id : a single for who wants an f64 is widened
static opnd want(nfn& f, u32 id, opnd o)
{
	const opnd r = rep(o);
	if (okind(r) != K_VAL || !K.f32[val_id(r)])
		return r;
	const u32 v = val_id(r);
	//(one of f64 it was cut down to a single : that)
	if (((f.n[id].op == OP_phi || K.f32[id]) && f.n[id].ty == T_F32) || f.n[id].op == OP_fscmp || (f.n[val_id(o)].ty == T_F32 && !K.f32[val_id(o)]))
		return r;
	if (K.wide[v] == NIR_NOBLK)
		K.wide[v] = made(f, OP_fcvt_sd, T_F64, mk_val(v, 0), 0);
	return mk_val(K.wide[v], 0);
}
static void tidy(nfn& f)
{
	const u32 n0 = f.nn;
	memset(K.rep, 0, n0 * sizeof(opnd));
	memset(K.wide, 0xFF, n0 * 2);
	memset(K.twin, 0xFF, n0 * 2);
	memset(K.f32, 0, n0);
	blocks(f);
	equal(f);
	singles(f);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		irn& n = f.n[id];
		if (K.rep[id])
			continue;
		if (n.op == OP_fcvt_ds)
			if (const opnd o = rep(n.a[0]); okind(o) == K_VAL && K.f32[val_id(o)])
			{
				K.rep[id] = o;
				continue;
			}
		for (u32 k = 0; k < kOps[n.op].na && n.op != OP_phi; k++)
			if (okind(n.a[k]) == K_VAL)
				n.a[k] = want(f, id, n.a[k]);
	}
	//(the narrowed ones' uses may come before them)
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		irn& n = f.n[id];
		if (K.rep[id])
			continue;
		for (u32 k = 0; k < kOps[n.op].na && n.op != OP_phi; k++)
			if (okind(n.a[k]) == K_VAL)
				n.a[k] = rep(n.a[k]);
		if (n.op == OP_phi)
			for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
				if (okind(list_at(f, l, k)) == K_VAL)
					f.pool[l + 1 + k] = want(f, id, list_at(f, l, k));
		if (const u32 l = f.vmap[id]; l != NIR_NOSMAP)
			for (u32 k = 0; k < list_len(f, l); k++)
			{
				const u64 e = f.pool[l + 1 + k];
				const u32 kd = vm_kind(e);
				const opnd o = okind((opnd)e) == K_VAL ? rep((opnd)e) : (opnd)e;
				const bool s = kd == VMK_VAL && okind(o) == K_VAL && K.f32[val_id(o)];
				f.pool[l + 1 + k] = vm_ent(vm_slot(e), s ? (u32)VMK_F32 : kd, o);
				if (vm_words(kd) == 2)
				{
					k++;
					if (const opnd q = (opnd)f.pool[l + 1 + k]; okind(q) == K_VAL)
						f.pool[l + 1 + k] = rep(q);
				}
			}
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		const u32 e = blk_lim(f, b);
		u32 i = blk_beg(f, b);
		for (; i < e && phi_of(f, f.seq[i]); i++)
			if (!K.rep[f.seq[i]])
				nb_keep(f, f.seq[i]);
		for (u32 j = blk_beg(f, b); j < i; j++)
			if (K.wide[f.seq[j]] != NIR_NOBLK && !K.rep[f.seq[j]])
				nb_keep(f, K.wide[f.seq[j]]);
		for (; i < e; i++)
		{
			const u32 id = f.seq[i];
			if (K.rep[id])
				continue;
			nb_keep(f, (u16)id);
			for (const u16 x : { K.twin[id], K.wide[id] })
				if (x != NIR_NOBLK)
					nb_keep(f, x);
		}
	}
	nb_end(f);
}

//---- places ----
static bool may_move(const nfn& f, const irn& n)
{
	if (!(kOps[n.op].fl & OF_PURE) || (kOps[n.op].fl & (OF_PHI | OF_TERM | OF_MEMR | OF_SLOTR)) || n.op == OP_const)
		return false;
	u32 own = 0;
	for (u32 k = 0; k < kOps[n.op].na; k++)
	{
		if (okind(n.a[k]) == K_SLOT)
			return false;
		//(one life longer for one shorter)
		own += okind(n.a[k]) == K_VAL && f.n[val_id(n.a[k])].op != OP_const && K.nuse[val_id(n.a[k])] == 1;
	}
	return own <= 1;
}
//fn(value's node , block it is wanted in , a phi's : the way k into t , else ~0)
template<typename T>
static void uses(nfn& f, T fn)
{
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], b = K.blk[id];
		const irn& n = f.n[id];
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		if (n.op == OP_phi)
		{
			for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
				if (okind(list_at(f, l, k)) == K_VAL && f.rpoi[f.pred[f.b[b].pred_ofs + k]] != NIR_NOBLK)
					fn(val_id(list_at(f, l, k)), (u32)f.pred[f.b[b].pred_ofs + k], b, k);
			continue;
		}
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (okind(n.a[k]) == K_VAL)
				fn(val_id(n.a[k]), b, ~0u, 0u);
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL)
				fn(val_id(o), b, ~0u, 0u);
		});
	}
}
static bool crit(const nfn& f, u32 p, u32 t)
{
	return f.b[p].succ[1] != NIR_NOBLK && f.b[p].succ[0] != f.b[p].succ[1] && f.b[t].npred > 1;
}
//ways out of a loop a phi behind takes a value of the loop on that nobody else wants : a block of their own
static bool split(nfn& f)
{
	static u32 only[NIR_MAXN];//the way (as f.pred) + 1 , ~0 : other uses
	memset(only, 0, f.nn * 4);
	uses(f, [&](u32 v, u32 b, u32 t, u32 k) {
		const u32 e = t == ~0u ? ~0u : f.b[t].pred_ofs + k + 1;
		only[v] = !only[v] || only[v] == e ? e : ~0u;
	});
	static u8 want[NIR_MAXPRED];
	memset(want, 0, f.npred);
	bool any = false;
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 id = f.seq[i]; only[id] && only[id] != ~0u && may_move(f, f.n[id]))
			want[only[id] - 1] = 1;
	const u32 nb = f.nb;
	memcpy(K.opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < nb; b++)
	{
		K.oofs[b] = f.b[b].pred_ofs;
		K.onp[b] = f.b[b].npred;
		K.from[b] = (u16)b;
	}
	nb_begin(f);
	for (u32 b = 0; b < nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			nb_keep(f, f.seq[i]);
	}
	for (u32 t = 0; t < nb && !f.oflow; t++)
		for (u32 k = 0; k < K.onp[t] && !f.oflow; k++)
		{
			const u32 p = K.opred[K.oofs[t] + k], h = f.rpoi[p] != NIR_NOBLK ? K.lp.in[p] : (u32)NIR_NOBLK;
			if (!want[K.oofs[t] + k] || h == NIR_NOBLK || aot_in_loop(K.lp, t, h) || !crit(f, p, t))
				continue;
			irn& tm = f.n[f.seq[blk_lim(f, p) - 1]];
			const u32 at = nir_blk(f, 0);
			if (f.oflow)
				break;
			f.b[at].fl = f.b[t].fl & BF_EXIT;
			K.from[at] = (u16)p;
			for (u32 j = 0; j < 3; j++)
				if (okind(tm.a[j]) == K_BLK && blk_id(tm.a[j]) == t)
					tm.a[j] = mk_blk(at);
			nb_at(f, (u16)at);
			nb_add(f, OP_br, T_NONE, mk_blk(t), 0, 0, 0, NIR_NOGI);
			any = true;
		}
	nb_end(f);
	if (f.oflow)
		return false;
	nir_succ_from_terms(f);
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow && any; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && phi_of(f, f.seq[i]); i++)
		{
			static opnd nv[NIR_MAXPRED];
			irn& n = f.n[f.seq[i]];
			const u32 l = pool_idx(n.a[0]), np = f.b[b].npred;
			for (u32 j = 0; j < np; j++)
				for (u32 k = 0; k < K.onp[b]; k++)
					if (K.opred[K.oofs[b] + k] == K.from[f.pred[f.b[b].pred_ofs + j]])
						nv[j] = list_at(f, l, k);
			n.a[0] = mk_pool(nir_list(f, nv, np));
		}
	return any;
}
//x + c's carry that is only wanted behind the loop : made again there of the sum , ((x + c) - c) + c . the loop's add leaves it alone
//then (who sinks takes the two down)
static bool carries(nfn& f)
{
	static u8 in[NIR_MAXN], out[NIR_MAXN];//.1 wanted in its loop , behind it
	static u16 to[NIR_MAXN], sub[NIR_MAXN];
	memset(in, 0, f.nn);
	memset(out, 0, f.nn);
	blocks(f);
	//fn(operand , the block it is wanted in)
	const auto all = [&](auto fn) {
		for (u32 i = 0; i < f.nseq; i++)
		{
			const u32 id = f.seq[i], b = K.blk[id];
			const bool phi = f.n[id].op == OP_phi;
			if (f.rpoi[b] == NIR_NOBLK)
				continue;
			for (u32 k = 0; k < kOps[f.n[id].op].na && !phi; k++)
				fn(f.n[id].a[k], b);
			u32 k = 0;
			nir_lists(f, id, [&](opnd& o) {
				fn(o, phi ? (u32)f.pred[f.b[b].pred_ofs + k] : b);
				k++;
			});
		}
	};
	all([&](opnd& o, u32 b) {
		if (okind(o) != K_VAL || val_res(o) != 1 || f.n[val_id(o)].op != OP_addc)
			return;
		const u32 v = val_id(o), h = K.lp.in[K.blk[v]];
		(h == NIR_NOBLK || f.rpoi[b] == NIR_NOBLK || aot_in_loop(K.lp, b, h) ? in : out)[v] = 1;
	});
	memset(to, 0xFF, f.nn * sizeof(u16));
	bool any = false;
	for (u32 i = 0, n = f.nn; i < n; i++)
	{
		const opnd c = f.n[i].a[1];
		if (!out[i] || in[i] || okind(c) != K_IMM || !imm_val(c) || !imm_fits(-(s64)imm_val(c)))
			continue;
		const u16 t = nir_node(f, OP_add, T_I32, mk_val(i, 0), mk_imm(-imm_val(c)), 0, 0, NIR_NOGI);
		sub[i] = t;
		to[i] = nir_node(f, OP_addc, T_I32, mk_val(t, 0), c, 0, 0, f.gidx[i]);
		if (f.oflow)
			return false;
		to[t] = to[to[i]] = NIR_NOBLK;
		any = true;
		ca_n++;
	}
	if (!any)
		return false;
	all([&](opnd& o, u32) {
		if (okind(o) == K_VAL && val_res(o) == 1 && f.n[val_id(o)].op == OP_addc && to[val_id(o)] != NIR_NOBLK)
			o = (o & (OV_KILL | OV_WEAK)) | mk_val(to[val_id(o)], 1);
	});
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			nb_keep(f, (u16)id);
			if (to[id] != NIR_NOBLK)
			{
				nb_keep(f, sub[id]);
				nb_keep(f, to[id]);
			}
		}
	}
	nb_end(f);
	return !f.oflow;
}
//all id is made of is there at the end of x , or can be
static bool can_go(const nfn& f, u32 id, u32 x, u32 deep)
{
	for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
		if (const opnd o = f.n[id].a[k]; okind(o) == K_VAL && f.n[val_id(o)].op != OP_const && !cfg_dom(f, K.blk[val_id(o)], x))
			if (deep > 8 || K.nuse[val_id(o)] != 1 || !may_move(f, f.n[val_id(o)]) || !can_go(f, val_id(o), x, deep + 1))
				return false;
	return true;
}
static void put(nfn& f, u32 id, u32 b)
{
	if (K.kept[id])
		return;
	K.kept[id] = 1;
	auto first = [&](opnd o) {
		if (okind(o) == K_VAL && K.to[val_id(o)] == b)
			put(f, val_id(o), b);
	};
	for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
		first(f.n[id].a[k]);
	if (f.n[id].op != OP_phi)
		nir_lists(f, id, [&](opnd& o) { first(o); });
	nb_keep(f, (u16)id);
}
//a * b , then + c or - c or c - it , is one insn that rounds twice : the same but for which nan it is (jit_fp_loose , a32_fd3)
static void fuse(nfn& f)
{
	memset(K.nuse, 0, f.nn * sizeof(u16));
	blocks(f);
	uses(f, [&](u32 v, u32, u32, u32) { K.nuse[v] += K.nuse[v] < 0xFFFF; });
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], x = f.aux[id];
		irn& d = f.n[id];
		if (d.op != OP_ff2 || (x != 4 && x != 5))
			continue;
		for (u32 k = 0; k < 2; k++)
		{
			const u32 v = okind(d.a[k]) == K_VAL ? val_id(d.a[k]) : id;
			if (f.n[v].op != OP_ff2 || f.aux[v] != 6 || K.nuse[v] != 1 || K.blk[v] != K.blk[id])
				continue;
			const opnd c = d.a[k ^ 1];
			d.op = OP_ff3;
			d.a[0] = f.n[v].a[0];
			d.a[1] = f.n[v].a[1];
			d.a[2] = c;
			f.aux[id] = 4 | (x == 4 ? 0 : k ? 3
			                                : 1);
			break;
		}
	}
}
static void sink_run(nfn& f, const jit_profile& p)
{
	const u64 t0 = aot_now();
	cfg_build(f);
	if (f.oflow)
		return;
	pins_weights(f, K.w);
	tidy(f);
	if (f.oflow)
		return;
	cfg_build(f);
	aot_loops_of(f, K.lp);
	if (!(aot_cur.nopass & ANP_CARRY) && carries(f))
		cfg_build(f);
	if (f.oflow)
		return;
	auto count = [&] {
		blocks(f);
		memset(K.nuse, 0, f.nn * sizeof(u16));
		uses(f, [&](u32 v, u32, u32, u32) { K.nuse[v] += K.nuse[v] < 0xFFFF; });
	};
	count();
	if (split(f))
		count();
	if (f.oflow)
		return;
	pins_weights(f, K.w);
	//backward : who wants a value has its place by then . com : the block all its uses are behind
	static u16 com[NIR_MAXN];
	memset(com, 0xFF, f.nn * sizeof(u16));
	memset(K.to, 0xFF, f.nn * sizeof(u16));
	memset(K.kept, 0, f.nn);
	auto see = [&](opnd o, u32 b) {
		if (okind(o) != K_VAL)
			return;
		u16& c = com[val_id(o)];
		u32 x = b;
		while (c != NIR_NOBLK && c != x)
		{
			if (f.rpoi[c] > f.rpoi[x])
				c = f.idom[c];
			else
				x = f.idom[x];
		}
		c = (u16)x;
	};
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && phi_of(f, f.seq[i]); i++)
			for (u32 l = pool_idx(f.n[f.seq[i]].a[0]), k = 0; k < list_len(f, l); k++)
				if (const u32 q = f.pred[f.b[b].pred_ofs + k]; f.rpoi[q] != NIR_NOBLK)
					see(list_at(f, l, k), q);
	//(only maps want it : up , out of the loops its operands are from before)
	static u8 real[NIR_MAXN];
	memset(real, 0, f.nn);
	auto wants = [&](opnd o) { real[okind(o) == K_VAL ? val_id(o) : 0] |= okind(o) == K_VAL; };
	for (u32 i = 0; i < f.nseq; i++)
		if (const irn& n = f.n[f.seq[i]]; n.op == OP_phi)
			for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
				wants(list_at(f, l, k));
	bool any = false;
	for (u32 r = f.nrpo; r-- > 0;)
		for (u32 b = f.rpo[r], i = blk_lim(f, b); i-- > blk_beg(f, b) && !phi_of(f, f.seq[i]);)
		{
			const u32 id = f.seq[i];
			u32 at = b, up = b;
			//(not one that goes up w/ who wants it : its place is above b)
			if (com[id] != NIR_NOBLK && com[id] != b && cfg_dom(f, b, com[id]) && may_move(f, f.n[id]))
				for (u32 x = com[id]; x != b; x = f.idom[x])
					if (K.w[x] < K.w[at])
						at = x;
			for (u32 x = f.idom[b]; r && at == b && !real[id] && may_move(f, f.n[id]); x = f.idom[x])
			{
				if (!can_go(f, id, x, 0))
					break;
				up = K.w[x] < K.w[up] ? x : up;
				if (!f.rpoi[x])
					break;
			}
			at = at == b ? up : at;
			//(what goes up takes its operands along)
			if (com[id] != NIR_NOBLK && !cfg_dom(f, b, com[id]))
				at = com[id];
			if (at != b)
			{
				K.to[id] = (u16)at;
				any = true;
			}
			for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			{
				see(f.n[id].a[k], at);
				if (at == b || cfg_dom(f, b, at))
					wants(f.n[id].a[k]);
			}
			nir_lists(f, id, [&](opnd& o) { see(o, at); });
		}
	if (any)
	{
		static u16 down[NIR_MAXN];//those that go , by block
		static u32 ofs[NIR_MAXB + 1];
		memset(ofs, 0, (f.nb + 1) * 4);
		for (u32 i = 0; i < f.nseq; i++)
			if (K.to[f.seq[i]] != NIR_NOBLK)
				ofs[K.to[f.seq[i]] + 1]++;
		for (u32 b = 0; b < f.nb; b++)
			ofs[b + 1] += ofs[b];
		static u32 n[NIR_MAXB];
		memcpy(n, ofs, f.nb * 4);
		for (u32 r = 0; r < f.nrpo; r++)
			for (u32 i = blk_beg(f, f.rpo[r]); i < blk_lim(f, f.rpo[r]); i++)
				if (const u32 t = K.to[f.seq[i]]; t != NIR_NOBLK)
					down[n[t]++] = f.seq[i];
		nb_begin(f);
		for (u32 b = 0; b < f.nb && !f.oflow; b++)
		{
			nb_at(f, (u16)b);
			for (u32 i = blk_beg(f, b), e = blk_lim(f, b); i < e; i++)
			{
				const u32 id = f.seq[i];
				if (i + 1 == e)
					for (u32 k = ofs[b]; k < ofs[b + 1]; k++)
						put(f, down[k], b);
				if (K.to[id] == NIR_NOBLK)
					put(f, id, b);
			}
		}
		nb_end(f);
	}
	if (jit_fp_loose && !f.oflow)
		fuse(f);
	alloc_st.us_promote += aot_now() - t0;
}
const jit_pass P_sink = { "sink", sink_run, P_MIR | P_SSA, 0, P_USES };
