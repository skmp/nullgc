//nir core : the op table , arena , builder , cfg
#include "nir.h"
#include "gc/gx/xf/xk_poll.h"
#include <stdarg.h>

//---- op rows ----
//the signature strings are parsed at compile time (gcc 7 : no lambdas , no continue)
struct sigp
{
	u8 na, nr, bad;
	u8 ak[3], at[3], rt[2];
};
static constexpr bool c_eq(const char* s, u32 n, const char* w)
{
	u32 i = 0;
	while (i < n && w[i] && s[i] == w[i])
		i++;
	return i == n && w[i] == 0;
}
static constexpr u8 c_ty(const char* s, u32 n)
{
	return c_eq(s, n, "i1") ? T_I1 : c_eq(s, n, "i8")                        ? T_I8
	                                 : c_eq(s, n, "i16")                     ? T_I16
	                                   : c_eq(s, n, "i32")                   ? T_I32
	                                     : c_eq(s, n, "i64")                 ? T_I64
	                                       : c_eq(s, n, "f32")               ? T_F32
	                                         : c_eq(s, n, "f64")             ? T_F64
	                                           : c_eq(s, n, "v2f64")         ? T_V2F64
	                                             : c_eq(s, n, "v2f32")       ? T_V2F32
	                                               : c_eq(s, n, "cr4")       ? T_CR4
	                                                 : c_eq(s, n, "ptr")     ? T_PTR
	                                                   : c_eq(s, n, "*")     ? T_ANY
	                                                     : c_eq(s, n, "unk") ? T_UNK
	                                                                         : 0xFF;
}
static constexpr sigp sig_parse(const char* s)
{
	sigp p = { 0, 0, 0, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0 } };
	bool res = false;
	u32 i = 0;
	while (s[i])
	{
		if (s[i] == ' ')
			i++;
		else if (s[i] == '>')
		{
			if (res)
				p.bad = 1;
			res = true;
			i++;
		}
		else
		{
			u32 j = i;
			while (s[j] && s[j] != ' ')
				j++;
			const char* t = s + i;
			u32 n = j - i;
			u8 opt = 0;
			if (n > 1 && t[n - 1] == '?')
			{
				opt = AK_OPT;
				n--;
			}
			u8 ak = AK_VAL;
			u8 ty = T_NONE;
			if (c_eq(t, n, "slot"))
			{
				ak = AK_SLOT;
				ty = T_ANY;
			}
			else if (c_eq(t, n, "blk"))
				ak = AK_BLK;
			else if (c_eq(t, n, "ext"))
				ak = AK_EXT;
			else if (c_eq(t, n, "eff"))
				ak = AK_EFF;
			else if (c_eq(t, n, "list"))
			{
				ak = AK_LIST;
				ty = T_ANY;
			}
			else if (t[0] == '#')
			{
				ak = AK_IMM;
				ty = c_ty(t + 1, n - 1);
			}
			else
				ty = c_ty(t, n);
			if (ty == 0xFF)
				p.bad = 1;
			else if (!res)
			{
				if (p.na >= 3)
					p.bad = 1;
				else
				{
					p.ak[p.na] = ak | opt;
					p.at[p.na] = ty;
					p.na++;
				}
			}
			else if (p.nr >= 2 || ak != AK_VAL || opt)
				p.bad = 1;
			else
				p.rt[p.nr++] = ty;
			i = j;
		}
	}
	if (!res)
		p.bad = 1;
	return p;
}
static constexpr op_info op_row(const char* name, u8 lvl, const char* sig, u32 fl, ev_fn* e)
{
	sigp p = sig_parse(sig);
	return op_info{ name, lvl, p.na, p.nr, p.bad, { p.ak[0], p.ak[1], p.ak[2] }, { p.at[0], p.at[1], p.at[2] }, { p.rt[0], p.rt[1] }, fl, e };
}
//ev_none -> 0
template<ev_fn* e>
struct evp
{
	static constexpr ev_fn* p = e;
};
template<>
struct evp<ev_none>
{
	static constexpr ev_fn* p = nullptr;
};

constexpr op_info kOps[OP_COUNT] = {
#define X(n, m, p, f, mm, v) op_row("g_" #n, L_G, ">", OF_SIDE, nullptr),
#include "gc/gekko/gisa_ops.def"
#undef X
	op_row("g_invalid", L_G, ">", OF_SIDE, nullptr),
#define OP(n, l, s, f, e) op_row(#n, l, s, f, evp<e>::p),
#include "nir_ops.inc"
#undef OP
};
static constexpr bool rows_ok()
{
	bool ok = true;
	for (u32 i = 0; i < OP_COUNT; i++)
	{
		const op_info& o = kOps[i];
		if (o.bad || (o.lvl == L_G) != (i < OP_M_FIRST))
			ok = false;
		//terminators have no results , pure ops have one
		if ((o.fl & OF_TERM) && o.nr)
			ok = false;
		if ((o.fl & OF_PURE) && (!o.nr || (o.fl & (OF_SIDE | OF_TERM | OF_EXIT))))
			ok = false;
		//the H rows are the last ones (hreg.h OP_H_FIRST) , unk only in their arguments
		if (i >= OP_M_FIRST && (o.lvl == L_H) != (i >= OP_H_FIRST))
			ok = false;
		if (o.rt[0] == T_UNK || o.rt[1] == T_UNK || (o.lvl != L_H && (o.at[0] == T_UNK || o.at[1] == T_UNK || o.at[2] == T_UNK)))
			ok = false;
	}
	return ok;
}
static_assert(rows_ok(), "an op row's signature doesn't parse , or its flags contradict it (nir_ops.inc)");
static_assert(OP_COUNT < 0x10000, "op ids are u16");

const char* op_name(u32 op)
{
	return op < OP_COUNT ? kOps[op].name : "?";
}

u32 op_find(const char* name, u32 len)
{
	for (u32 i = 0; i < OP_COUNT; i++)
	{
		const char* n = kOps[i].name;
		if (strlen(n) == len && memcmp(n, name, len) == 0)
			return i;
	}
	return OP_COUNT;
}

u32 res_ty(const irn& n, u32 r)
{
	const op_info& o = kOps[n.op];
	if (r >= o.nr)
		return T_NONE;
	if (r == 0)
		return n.ty;
	return o.rt[1] == T_ANY ? n.ty : o.rt[1];
}

//---- core evals ----
void ev_const(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] | aux;
}
void ev_copy(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0];
}
void ev_select(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] ? a[1] : a[2];
}
void ev_add(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] + a[1];
}
void ev_cmpeq(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] == a[1];
}
//cr4 : lt 8 gt 4 eq 2 so 1 , k 0 lt .. 3 so
void ev_crbit(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] >> (3 - (a[1] & 3))) & 1;
}
void ev_crins(u64* r, const u64* a, u32 aux)
{
	u32 sh = 3 - (a[2] & 3);
	r[0] = (a[0] & ~(1ull << sh)) | ((a[1] & 1) << sh);
}

//---- arena ----
struct nir_arena
{
	irn n[NIR_MAXN];
	u32 aux[NIR_MAXN];
	u16 gidx[NIR_MAXN];
	u16 nuses[NIR_MAXN];
	u64 dead[NIR_MAXN];
	u16 seq[2][NIR_MAXSEQ];
	irb b[NIR_MAXB];
	u16 pred[NIR_MAXPRED];
	u64 pool[NIR_MAXPOOL];
	ginsn g[NIR_MAXG];
	u16 rpo[NIR_MAXB], idom[NIR_MAXB], rpoi[NIR_MAXB];
	u8 hreg[NIR_MAXN][2];
	u16 smap[NIR_MAXN];
#if NGC_AOT
	u16 vmap[NIR_MAXN];
#endif
	char failmsg[256];
	//builder : per block chains , next node
	u16 head[NIR_MAXB], tail[NIR_MAXB];
	u16 nxt[NIR_MAXN];
	u16 cur;
	u8 active;
	u8 which;//seq buffer in use
#if NGC_AOT
	ir_eff eff[NIR_MAXEFF];
#endif
	alignas(16) u8 scratch[NIR_SCRATCH];
};

nir_arena* nir_arena_new()
{
	nir_arena* a = (nir_arena*)malloc(sizeof(nir_arena));
	verify(a != 0);
	memset(a, 0, sizeof(nir_arena));
	return a;
}

void nir_arena_free(nir_arena* a)
{
	free(a);
}

void nfn_init(nfn& f, nir_arena* a)
{
	memset(&f, 0, sizeof(f));
	f.ar = a;
	f.n = a->n;
	f.aux = a->aux;
	f.gidx = a->gidx;
	f.nuses = a->nuses;
	f.dead = a->dead;
	f.maxn = NIR_MAXN;
	a->which = 0;
	f.seq = a->seq[0];
	f.maxseq = NIR_MAXSEQ;
	f.b = a->b;
	f.maxb = NIR_MAXB;
	f.pred = a->pred;
	f.maxpred = NIR_MAXPRED;
	f.pool = a->pool;
	f.maxpool = NIR_MAXPOOL;
	f.g = a->g;
	f.maxg = NIR_MAXG;
	f.rpo = a->rpo;
	f.idom = a->idom;
	f.rpoi = a->rpoi;
	f.hreg = a->hreg;
	f.smap = a->smap;
#if NGC_AOT
	f.vmap = a->vmap;
	f.eff = a->eff;
	f.maxeff = NIR_MAXEFF;
#endif
	a->failmsg[0] = 0;
	a->active = 0;
	a->cur = NIR_NOBLK;
}

#if NGC_AOT
void nir_limits_jit(nfn& f)
{
	f.maxn = f.maxseq = NIR_JIT_MAXN;
	f.maxb = NIR_JIT_MAXB;
	f.maxpred = NIR_JIT_MAXPRED;
	f.maxpool = NIR_JIT_MAXPOOL;
	f.maxg = NIR_JIT_MAXG;
}
#endif

void* nir_scratch(nfn& f)
{
	return f.ar->scratch;
}

void nir_fail(nfn& f, const char* fmt, ...)
{
	if (f.fail)
		return;
	f.fail = 1;
	if (!f.ar)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(f.ar->failmsg, sizeof(f.ar->failmsg), fmt, ap);
	va_end(ap);
}

const char* nir_fail_msg(const nfn& f)
{
	return f.ar && f.fail ? f.ar->failmsg : "";
}

//---- builder ----
u16 nir_blk(nfn& f, u32 gpc)
{
	if (f.nb >= f.maxb)
	{
		f.oflow = 1;
		return f.nb ? f.nb - 1 : 0;
	}
	u16 b = f.nb++;
	irb& x = f.b[b];
	memset(&x, 0, sizeof(x));
	x.succ[0] = x.succ[1] = NIR_NOBLK;
	x.gpc = gpc;
	if (f.ar)
		f.ar->head[b] = f.ar->tail[b] = NIR_NOBLK;
	f.props &= ~P_CFG;
	return b;
}

void nb_begin(nfn& f)
{
	verify(f.ar && !f.ar->active);
	nir_arena* a = f.ar;
	for (u32 b = 0; b < f.nb; b++)
		a->head[b] = a->tail[b] = NIR_NOBLK;
	a->active = 1;
	a->cur = f.nb ? 0 : NIR_NOBLK;
}

bool nb_active(const nfn& f)
{
	return f.ar && f.ar->active;
}

void nb_at(nfn& f, u16 b)
{
	verify(b < f.nb);
	f.ar->cur = b;
}

u16 nb_tail(const nfn& f, u16 b)
{
	return f.ar->tail[b];
}

u16 nb_cur(const nfn& f)
{
	return f.ar->cur;
}

static void term_succ(nfn& f, u32 b, u32 id)
{
	const irn& n = f.n[id];
	if (!(kOps[n.op].fl & OF_TERM))
		return;
	irb& x = f.b[b];
	x.succ[0] = x.succ[1] = NIR_NOBLK;
	nir_term_succ(n, x.succ);
}

void nir_term_succ(const irn& n, u16* succ)
{
	u32 k = 0;
	for (u32 i = 0; i < 3 && k < 2; i++)
		if (okind(n.a[i]) == K_BLK)
			succ[k++] = (u16)blk_id(n.a[i]);
}

static void chain_add(nfn& f, u32 b, u32 id)
{
	nir_arena* a = f.ar;
	a->nxt[id] = NIR_NOBLK;
	if (a->tail[b] == NIR_NOBLK)
		a->head[b] = id;
	else
		a->nxt[a->tail[b]] = id;
	a->tail[b] = id;
	term_succ(f, b, id);
}

void nb_keep(nfn& f, u16 id)
{
	verify(f.ar->active && f.ar->cur != NIR_NOBLK);
	chain_add(f, f.ar->cur, id);
}

u16 nir_node(nfn& f, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux, u16 gi)
{
	if (f.nn >= f.maxn)
	{
		f.oflow = 1;
		return 0;
	}
	u16 id = f.nn++;
	irn& n = f.n[id];
	n.op = op;
	n.ty = ty;
	n.fl = 0;
	n.a[0] = a0;
	n.a[1] = a1;
	n.a[2] = a2;
	f.aux[id] = aux;
	f.gidx[id] = gi;
	f.nuses[id] = 0;
	f.dead[id] = 0;
	if (f.hreg)
	{
		f.hreg[id][0] = f.hreg[id][1] = 0xFF;
		f.smap[id] = NIR_NOSMAP;
	}
#if NGC_AOT
	if (f.vmap)
		f.vmap[id] = NIR_NOSMAP;
#endif
	return id;
}

u16 nb_add(nfn& f, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux, u16 gi)
{
	u16 id = nir_node(f, op, ty, a0, a1, a2, aux, gi);
	if (!f.oflow)
		nb_keep(f, id);
	return id;
}

u16 nb_add_head(nfn& f, u16 b, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux, u16 gi)
{
	verify(f.ar->active && b < f.nb);
	u16 id = nir_node(f, op, ty, a0, a1, a2, aux, gi);
	if (f.oflow)
		return id;
	nir_arena* a = f.ar;
	a->nxt[id] = a->head[b];
	a->head[b] = id;
	if (a->tail[b] == NIR_NOBLK)
		a->tail[b] = id;
	return id;
}

void nb_end(nfn& f)
{
	nir_arena* a = f.ar;
	verify(a->active);
	a->active = 0;
	u16* out = a->seq[a->which ^ 1];
	u32 k = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		f.b[b].seq_beg = k;
		for (u32 id = a->head[b]; id != NIR_NOBLK; id = a->nxt[id])
		{
			if (k >= f.maxseq)
			{
				f.oflow = 1;
				break;
			}
			if (!(k & 31))
				xk_poll();
			out[k++] = id;
		}
		f.b[b].seq_len = k - f.b[b].seq_beg;
	}
	a->which ^= 1;
	f.seq = out;
	f.nseq = k;
	f.props &= ~(P_CFG | P_USES);
}

u16 nir_pool(nfn& f, u64 v)
{
	if (f.npool >= f.maxpool)
	{
		f.oflow = 1;
		return 0;
	}
	f.pool[f.npool] = v;
	return f.npool++;
}

u16 nir_list(nfn& f, const opnd* v, u32 n)
{
	if (f.npool + n + 1 > f.maxpool)
	{
		f.oflow = 1;
		return 0;
	}
	u16 i = f.npool;
	f.pool[f.npool++] = n;
	for (u32 k = 0; k < n; k++)
		f.pool[f.npool++] = v[k];
	return i;
}

void nir_succ_from_terms(nfn& f)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		irb& x = f.b[b];
		x.succ[0] = x.succ[1] = NIR_NOBLK;
		if (x.seq_len)
			term_succ(f, b, f.seq[x.seq_beg + x.seq_len - 1]);
	}
	f.props &= ~P_CFG;
}

//---- cfg ----
//cooper , harvey , kennedy : "a simple , fast dominance algorithm"
static u32 dom_meet(const nfn& f, u32 a, u32 b)
{
	while (a != b)
	{
		while (f.rpoi[a] > f.rpoi[b])
			a = f.idom[a];
		while (f.rpoi[b] > f.rpoi[a])
			b = f.idom[b];
	}
	return a;
}

void cfg_build(nfn& f)
{
	//preds , in block order of the edges (phi operand order)
	u32 k = 0;
	u16 cnt[NIR_MAXB];
	memset(cnt, 0, f.nb * sizeof(cnt[0]));
	//(cbr w/ both edges to b : one pred entry)
	for (u32 p = 0; p < f.nb; p++)
		for (u32 s = 0; s < 2; s++)
			if (f.b[p].succ[s] < f.nb && !(s && f.b[p].succ[0] == f.b[p].succ[1]))
				cnt[f.b[p].succ[s]]++;
	for (u32 b = 0; b < f.nb; b++)
	{
		if (k + cnt[b] > f.maxpred)
		{
			f.oflow = 1;
			cnt[b] = 0;
		}
		f.b[b].pred_ofs = k;
		f.b[b].npred = 0;
		k += cnt[b];
	}
	for (u32 p = 0; p < f.nb; p++)
		for (u32 s = 0; s < 2; s++)
			if (f.b[p].succ[s] < f.nb && !(s && f.b[p].succ[0] == f.b[p].succ[1]))
			{
				irb& x = f.b[f.b[p].succ[s]];
				if (x.npred < cnt[f.b[p].succ[s]])
					f.pred[x.pred_ofs + x.npred++] = (u16)p;
			}
	f.npred = k;
	//rpo , iterative dfs from block 0
	for (u32 b = 0; b < f.nb; b++)
	{
		f.rpoi[b] = NIR_NOBLK;
		f.idom[b] = NIR_NOBLK;
	}
	f.nrpo = 0;
	if (!f.nb)
	{
		f.props |= P_CFG;
		return;
	}
	u16 stk[NIR_MAXB];
	u8 ns[NIR_MAXB];
	u8 seen[NIR_MAXB];
	u16 post[NIR_MAXB];
	u32 np = 0, sp = 0;
	memset(seen, 0, f.nb);
	stk[sp] = 0;
	ns[sp++] = 0;
	seen[0] = 1;
	while (sp)
	{
		u32 b = stk[sp - 1];
		if (ns[sp - 1] < 2)
		{
			u32 s = f.b[b].succ[ns[sp - 1]++];
			if (s != NIR_NOBLK && s < f.nb && !seen[s])
			{
				seen[s] = 1;
				stk[sp] = s;
				ns[sp++] = 0;
			}
		}
		else
		{
			post[np++] = b;
			sp--;
		}
	}
	for (u32 i = 0; i < np; i++)
	{
		f.rpo[i] = post[np - 1 - i];
		f.rpoi[f.rpo[i]] = i;
	}
	f.nrpo = np;
	//idom
	f.idom[0] = 0;
	bool chg = true;
	while (chg)
	{
		chg = false;
		for (u32 i = 1; i < np; i++)
		{
			u32 b = f.rpo[i];
			u32 nd = NIR_NOBLK;
			for (u32 p = 0; p < f.b[b].npred; p++)
			{
				u32 q = f.pred[f.b[b].pred_ofs + p];
				if (f.idom[q] == NIR_NOBLK)
					continue;
				nd = nd == NIR_NOBLK ? q : dom_meet(f, q, nd);
			}
			if (nd != f.idom[b])
			{
				f.idom[b] = nd;
				chg = true;
			}
		}
	}
	f.props |= P_CFG;
}

bool cfg_dom(const nfn& f, u32 a, u32 b)
{
	if (f.rpoi[a] == NIR_NOBLK || f.rpoi[b] == NIR_NOBLK)
		return false;
	//(a dominator comes first in the rpo)
	while (f.rpoi[b] > f.rpoi[a])
		b = f.idom[b];
	return b == a;
}

static void use1(nfn& f, opnd o)
{
	if (okind(o) == K_VAL && val_id(o) < f.nn)
		f.nuses[val_id(o)]++;
}

void nir_count_uses(nfn& f)
{
	for (u32 i = 0; i < f.nn; i++)
		f.nuses[i] = 0;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		const op_info& o = kOps[n.op];
		for (u32 k = 0; k < o.na; k++)
		{
			if ((o.ak[k] & ~AK_OPT) == AK_LIST && okind(n.a[k]) == K_POOL)
			{
				u32 l = pool_idx(n.a[k]);
				for (u32 j = 0; j < list_len(f, l); j++)
					use1(f, list_at(f, l, j));
			}
			else
				use1(f, n.a[k]);
		}
#if NGC_AOT
		const u32 l = f.vmap[f.seq[i]];
		for (u32 j = 0; l != NIR_NOSMAP && j < list_len(f, l); j++)
			use1(f, list_at(f, l, j));
#endif
	}
	f.props |= P_USES;
}

void nir_node_blocks(const nfn& f, u16* out)
{
	for (u32 i = 0; i < f.nn; i++)
		out[i] = NIR_NOBLK;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			out[f.seq[i]] = b;
}
