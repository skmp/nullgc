//floats that needn't be all the guest's (M , ssa , value maps : between P_promote and P_sink)
//  P_fp    fctiw(z) makes the integer alone , the word above it has no defined value (AA_FCTIW_LOW , --fp fast and safe)
//          frsqrte x , then y = k * y * (c - q * x * y * y) once or more w/ k c = 1.5 , k q = .5 : that is 1 / sqrt x , what our frsqrte is
//          anyway (--fp fast alone) . k and c are numbers the code loads (AA_ROOT_CONSTS)
//  P_root  x * that , and a root in double , for who rounds it : the root of a single . no divide
//          other than the guest's : x 0 and inf have their roots (the steps make nans of them) , the last bits
//  P_fuse  a single's product that only a sum behind it in its block takes , in one insn (the same value : two roundings)
#include "aot_opt.h"
#include "aot_alloc.h"
#include "gc/mem/gmem.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include <algorithm>

u32 fp_n[4];

#define FP_STEPS 8
#define FP_FACT 6

struct fps
{
	u32 uofs[NIR_MAXN + 1];//who takes it (not maps) , in ulst
	avec<u16> ulst;
	u8 map[NIR_MAXN];//a map has it
	u16 x[NIR_MAXN];//1 / sqrt of node x - 1 (as wide as it is made)
	u8 step[NIR_MAXN];//the steps behind the frsqrte
	u16 was[NIR_MAXN];//.. from this one
	u8 half[NIR_MAXN];//the last step is as good as this one , k times it is read by somebody else
	opnd rep[NIR_MAXN];
	u16 front[NIR_MAXN];//a new node in front of it
};
static fps K;

static void users(nfn& f)
{
	memset(K.uofs, 0, (f.nn + 1) * 4);
	memset(K.map, 0, f.nn);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			if (const opnd o = f.n[id].a[k]; okind(o) == K_VAL)
				K.uofs[val_id(o) + 1]++;
		const bool phi = f.n[id].op == OP_phi;
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL && phi)
				K.uofs[val_id(o) + 1]++;
			else if (okind(o) == K_VAL)
				K.map[val_id(o)] = 1;
		});
	}
	for (u32 i = 0; i < f.nn; i++)
		K.uofs[i + 1] += K.uofs[i];
	while (K.ulst.n < K.uofs[f.nn])
		av_add(K.ulst);
	static u32 at[NIR_MAXN];
	memcpy(at, K.uofs, f.nn * 4);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			if (const opnd o = f.n[id].a[k]; okind(o) == K_VAL)
				K.ulst[at[val_id(o)]++] = (u16)id;
		if (f.n[id].op == OP_phi)
			nir_lists(f, id, [&](opnd& o) {
				if (okind(o) == K_VAL)
					K.ulst[at[val_id(o)]++] = (u16)id;
			});
	}
}
template<typename T>
static bool all_users(u32 id, T fn)
{
	for (u32 i = K.uofs[id]; i < K.uofs[id + 1]; i++)
		if (!fn((u32)K.ulst[i]))
			return false;
	return true;
}
//the node that makes it , before it was widened . NIR_NOBLK : none
static u32 of(const nfn& f, opnd o)
{
	while (okind(o) == K_VAL && f.n[val_id(o)].op == OP_fcvt_sd)
		o = f.n[val_id(o)].a[0];
	return okind(o) == K_VAL && !val_res(o) ? val_id(o) : (u32)NIR_NOBLK;
}
static bool is_mul(const nfn& f, u32 id)
{
	return (f.n[id].op == OP_fs2 && f.aux[id] == 2) || (f.n[id].op == OP_ff2 && (f.aux[id] & 3) == 2);
}

//---- numbers ----
static bool written(const aot_prog& p, u32 a, u32 n)
{
	for (u32 i = 0; i < p.acc.n; i++)
		if (const aot_acc& x = p.acc[i]; (x.fl & AAC_WR) && (x.fl & AAC_AT) && x.cls != AMC_STACK && x.addr < a + n && (x.size ? x.addr + x.size > a : a - x.addr < 128 || x.addr >= a))
			return true;
	return false;
}
//a word the program has from its start
static bool word_at(u32 a, u32* v)
{
	const aot_prog& p = *aot_cur.p;
	const aot_sect* const s = aot_sect_at(p, a);
	if (!s || s->kind != AX_DATA || (a & 3) || a + 4 > s->addr + s->size || written(p, a, 4))
		return false;
	*v = g_fetch32(a);
	return true;
}
static bool num(const nfn& f, u32 id, double* d)
{
	const irn& n = f.n[id];
	u32 h, l;
	if (n.op == OP_const && n.ty == T_F64 && okind(n.a[0]) == K_POOL)
	{
		memcpy(d, &f.pool[pool_idx(n.a[0])], 8);
		return true;
	}
	if (n.op == OP_const && n.ty == T_F32 && !n.a[0])
	{
		float s;
		memcpy(&s, &f.aux[id], 4);
		*d = s;
		return true;
	}
	if ((n.op != OP_fmld && n.op != OP_fmldd) || !aot_cur.p || !(aot_cur.p->cfg->assume & AA_ROOT_CONSTS))
		return false;
	u32 a;
	if (okind(n.a[0]) == K_VAL && f.n[val_id(n.a[0])].op == OP_const && !f.n[val_id(n.a[0])].a[0])
		a = f.aux[val_id(n.a[0])];
	else
		return false;
	if (!word_at(a, &l))
		return false;
	if (n.op == OP_fmld)
	{
		float s;
		memcpy(&s, &l, 4);
		*d = s;
		return true;
	}
	//(a is the second word's)
	if (!word_at(a - 4, &h))
		return false;
	const u64 v = (u64)h << 32 | l;
	memcpy(d, &v, 8);
	return true;
}

//---- steps ----
struct fac
{
	double k;//the numbers in it
	u32 v[FP_FACT], n;
	u32 in[2 * FP_FACT], ni;//the products in it
};
static bool factors(const nfn& f, opnd o, fac* r, u32 stop)
{
	const u32 id = of(f, o);
	double d;
	if (id == NIR_NOBLK)
		return false;
	if (num(f, id, &d))
	{
		r->k *= d;
		return true;
	}
	if (is_mul(f, id) && id != stop && !K.x[id] && r->ni < 2 * FP_FACT)
	{
		r->in[r->ni++] = id;
		return factors(f, f.n[id].a[0], r, stop) && factors(f, f.n[id].a[1], r, stop);
	}
	if (r->n == FP_FACT)
		return false;
	r->v[r->n++] = id;
	return true;
}
//c - a product : its factors
static bool rest(const nfn& f, u32 id, double* c, fac* r, u32 stop)
{
	const irn& n = f.n[id];
	r->k = 1;
	r->n = r->ni = 0;
	u32 m;
	if ((n.op == OP_ff3 || n.op == OP_fs3) && (f.aux[id] & 3) == 3)
		return (m = of(f, n.a[2])) != NIR_NOBLK && num(f, m, c) && factors(f, n.a[0], r, stop) && factors(f, n.a[1], r, stop);
	if ((n.op == OP_ff2 || n.op == OP_fs2) && (f.aux[id] & 3) == 1)
		return (m = of(f, n.a[0])) != NIR_NOBLK && num(f, m, c) && (m = of(f, n.a[1])) != NIR_NOBLK && is_mul(f, m) && factors(f, n.a[1], r, stop);
	return false;
}
//whoever takes it rounds what he makes of it
static bool rounded(const nfn& f, u32 id, u32 deep)
{
	return deep < 6 && all_users(id, [&](u32 u) {
		const u32 op = f.n[u].op;
		return op == OP_fcvt_ds || ((op == OP_ff2 || op == OP_ff3) && (f.aux[u] < 4 || (!K.map[u] && rounded(f, u, deep + 1)))); });
}
//id = y * k * (c - q * x * y * y) , k c = 1.5 and k q = .5
static bool step(const nfn& f, u32 id)
{
	fac o = { 1, {}, 0, {}, 0 }, r;
	double c;
	if (!is_mul(f, id) || !factors(f, mk_val(id, 0), &o, NIR_NOBLK) || o.n != 2)
		return false;
	for (u32 k = 0; k < 2; k++)
	{
		const u32 y = o.v[k], e = o.v[k ^ 1];
		if (!K.x[y] || K.step[y] >= FP_STEPS || !rest(f, e, &c, &r, K.x[y] - 1u) || r.n != 3 || o.k * c != 1.5 || o.k * r.k != .5)
			continue;
		u32 ny = 0, nx = 0;
		for (u32 j = 0; j < 3; j++)
		{
			ny += r.v[j] == y;
			nx += r.v[j] == K.x[y] - 1u;
		}
		if (ny != 2 || nx != 1)
			continue;
		//(nobody else wants what it is made of : it would be made besides)
		const auto inner = [&](u32 v) {
			if (v == id || v == e)
				return true;
			for (u32 j = 0; j < o.ni; j++)
				if (o.in[j] == v)
					return true;
			for (u32 j = 0; j < r.ni; j++)
				if (r.in[j] == v)
					return true;
			return false;
		};
		const auto mine = [&](u32 v) {
			return !K.map[v] && all_users(v, [&](u32 u) { return inner(u) || (f.n[u].op == OP_fcvt_sd && !K.map[u] && all_users(u, inner)); });
		};
		bool ok = mine(e), all = mine(y);
		for (u32 j = 0; j < o.ni; j++)
			all = all && (o.in[j] == id || mine(o.in[j]));
		for (u32 j = 0; j < r.ni; j++)
			ok = ok && mine(r.in[j]);
		if (!ok)
			continue;
		if (!all)
		{
			//(a register somebody may look at later has k * y : y stays , a single's root if that is all it is for)
			if (!mine(y) || K.map[id] || f.n[id].ty != f.n[y].ty || !rounded(f, id, 0))
				continue;
			K.rep[id] = mk_val(y, 0);
			K.half[y] = 1;
			return false;
		}
		K.x[id] = K.x[y];
		K.step[id] = (u8)(K.step[y] + 1);
		K.was[id] = (u16)y;
		return true;
	}
	return false;
}
static u32 fresh(nfn& f, u32 op, u32 ty, opnd a, u32 aux, u32 gi)
{
	const u16 id = nir_node(f, (u16)op, (u8)ty, a, 0, 0, aux, (u16)gi);
	K.rep[id] = 0;
	K.front[id] = NIR_NOBLK;
	K.x[id] = 0;
	return id;
}
//node id is op aux of x now , a single (one : of a single , for who rounds it) or a double
static void becomes(nfn& f, u32 id, u32 x, bool one, u32 ops, u32 auxs, u32 opd, u32 auxd)
{
	const bool s = f.n[x].ty == T_F32;
	irn* n = &f.n[id];
	if (n->ty == T_F32)
	{
		*n = irn{ (u16)ops, T_F32, n->fl, { mk_val(x, 0), 0, 0 } };
		f.aux[id] = auxs;
		return;
	}
	if (one)
	{
		//(what it is rounded by is the insn that has this value)
		u32 r = NIR_NOBLK;
		all_users(id, [&](u32 u) {
			r = r == NIR_NOBLK && f.n[u].op == OP_fcvt_ds ? u : r;
			return true;
		});
		const u32 m = fresh(f, ops, T_F32, mk_val(x, 0), auxs, f.gidx[r == NIR_NOBLK ? id : r]);
		f.n[id].op = OP_fcvt_sd;
		f.n[id].a[0] = mk_val(m, 0);
		f.n[id].a[1] = f.n[id].a[2] = 0;
		f.aux[id] = 0;
		f.gidx[id] = NIR_NOGI;
		K.front[id] = (u16)m;
		if (r != NIR_NOBLK)
			K.rep[r] = mk_val(m, 0);
		return;
	}
	const u32 w = s ? fresh(f, OP_fcvt_sd, T_F64, mk_val(x, 0), 0, NIR_NOGI) : x;
	f.n[id].op = (u16)opd;
	f.n[id].a[0] = mk_val(w, 0);
	f.n[id].a[1] = f.n[id].a[2] = 0;
	f.aux[id] = auxd;
	K.front[id] = s ? (u16)w : (u16)NIR_NOBLK;
}
static void place(nfn& f)
{
	const auto to = [&](opnd& o) {
		if (okind(o) == K_VAL && K.rep[val_id(o)])
			o = K.rep[val_id(o)];
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		for (u32 k = 0; k < kOps[f.n[f.seq[i]].op].na; k++)
			to(f.n[f.seq[i]].a[k]);
		nir_lists(f, f.seq[i], to);
	}
	//(a new node in front of one isn't in the sequence yet : a root of a root)
	for (u32 id = 0; id < f.nn; id++)
		if (const u32 n = K.front[id]; n != NIR_NOBLK && !K.rep[id])
			for (u32 k = 0; k < kOps[f.n[n].op].na; k++)
				to(f.n[n].a[k]);
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b), e = blk_lim(f, b); i < e; i++)
			if (const u32 id = f.seq[i]; !K.rep[id])
			{
				if (K.front[id] != NIR_NOBLK)
					nb_keep(f, K.front[id]);
				nb_keep(f, (u16)id);
			}
	}
	nb_end(f);
	f.props &= ~(u32)P_USES;
}
static void begin(nfn& f)
{
	cfg_build(f);
	users(f);
	memset(K.rep, 0, f.nn * sizeof(opnd));
	memset(K.front, 0xFF, f.nn * 2);
	memset(K.x, 0, f.nn * 2);
	memset(K.step, 0, f.nn);
	memset(K.half, 0, f.nn);
}
static bool may_num()
{
	return jit_fp_fast && aot_cur.p;
}
static bool may_root()
{
	return jit_fp_fast && jit_fp_loose && aot_cur.p && !(aot_cur.nopass & ANP_ROOT);
}
//frsqrte's own
static void known(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	if ((n.op == OP_fs1 && f.aux[id] == 4) || (n.op == OP_ff1 && f.aux[id] == 2))
		if (const u32 x = of(f, n.a[0]); x != NIR_NOBLK)
			K.x[id] = (u16)(x + 1);
}
static void fp_run(nfn& f, const jit_profile&)
{
	if (jit_fp_fast && aot_cur.p && !(aot_cur.nopass & ANP_FCTIW) && (aot_cur.p->cfg->assume & AA_FCTIW_LOW))
		for (u32 i = 0; i < f.nseq; i++)
			if (const u32 id = f.seq[i]; f.n[id].op == OP_fsctiw || f.n[id].op == OP_ffctiw)
			{
				f.aux[id] |= 2;
				aot_cur.assumed |= AA_FCTIW_LOW;
				fp_n[0]++;
			}
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
		any = (f.n[f.seq[i]].op == OP_fs1 && f.aux[f.seq[i]] == 4) || (f.n[f.seq[i]].op == OP_ff1 && f.aux[f.seq[i]] == 2);
	if (!any || !may_root())
		return;
	begin(f);
	if (f.oflow)
		return;
	static u8 on[NIR_MAXN];//another step goes on from it
	memset(on, 0, f.nn);
	const u32 nn = f.nn;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 i = blk_beg(f, f.rpo[r]); i < blk_lim(f, f.rpo[r]); i++)
		{
			known(f, f.seq[i]);
			if (step(f, f.seq[i]))
				on[K.was[f.seq[i]]] = 1;
		}
	any = false;
	for (u32 id = 0; id < nn; id++)
		if (K.rep[id])
		{
			aot_cur.assumed |= AA_ROOT_CONSTS;
			fp_n[1]++;
			any = true;
		}
	for (u32 id = 0; id < nn && !f.oflow; id++)
	{
		if (!K.x[id] || !K.step[id] || on[id])
			continue;
		//(a double of a single's root : one step isn't much more than that takes)
		const u32 x = K.x[id] - 1u;
		const bool s = f.n[x].ty == T_F32 && !K.map[id] && (K.half[id] || rounded(f, id, 0));
		if (f.n[id].ty == T_F32 ? f.n[x].ty != T_F32 : !s && K.step[id] < 2)
			continue;
		becomes(f, id, x, s, OP_fs1, 4, OP_ff1, 2);
		aot_cur.assumed |= AA_ROOT_CONSTS;
		fp_n[1]++;
		any = true;
	}
	if (any && !f.oflow)
		place(f);
}
const jit_pass P_fp = { "fp", fp_run, P_MIR | P_SSA, 0, P_USES };

//---- a single == a number ---- lfs , fcmp , beq in a loop that asks for its elements early (aot_ahead.cpp) : by the word , in the core .
//the single has no other use , the number is no 0 (there are two) and no nan , it has one word then . where the load misses it is
//worse (the core waits , the vfp's queue doesn't) : only behind those pld
u32 cmpk_n;
static bool eq_only(const nfn& f, u32 id)
{
	return !K.map[id] && all_users(id, [&](u32 u) { return f.n[u].op == OP_crbit && imm_val(f.n[u].a[1]) == 2; });
}
static bool one_use(u32 id, u32 by)
{
	return !K.map[id] && all_users(id, [&](u32 u) { return u == by; });
}
static u32 single(const nfn& f, opnd o)
{
	const u32 id = okind(o) == K_VAL ? val_id(o) : (u32)NIR_NOBLK;
	return id != NIR_NOBLK && f.n[id].op == OP_fcvt_sd && okind(f.n[id].a[0]) == K_VAL ? val_id(f.n[id].a[0]) : id;
}
static void cmpk_run(nfn& f, const jit_profile&)
{
	static aot_loops lp;
	static u8 on[NIR_MAXB];//a loop's head : asked early in it
	memset(on, 0, sizeof(on));
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
		any = f.n[f.seq[i]].op == OP_ahead;
	if (!any || !may_num())
		return;
	begin(f);
	if (f.oflow)
		return;
	aot_loops_of(f, lp);
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op == OP_ahead && lp.in[b] != NIR_NOBLK)
				on[lp.in[b]] = 1;
	any = false;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b), e = blk_lim(f, b); i < e; i++)
		{
			const u32 id = f.seq[i];
			const u16 op = f.n[id].op;
			if ((op == OP_ffcmp || op == OP_fscmp) && lp.in[b] != NIR_NOBLK && on[lp.in[b]] && eq_only(f, id))
				for (u32 k = 0; k < 2; k++)
				{
					const opnd o = f.n[id].a[k];
					const u32 x = single(f, o), c = single(f, f.n[id].a[k ^ 1]);
					double d;
					if (x == NIR_NOBLK || c == NIR_NOBLK || f.n[x].op != OP_fmld || !num(f, c, &d) || !(d == d) || (double)(float)d != d || !d || num(f, x, &d))
						continue;
					if (!one_use(val_id(o), id) || (x != val_id(o) && !one_use(x, val_id(o))))
						continue;
					num(f, c, &d);
					const float s = (float)d;
					u32 w;
					memcpy(&w, &s, 4);
					f.n[x].op = OP_ld32;
					f.n[x].ty = T_I32;
					if (x != val_id(o))
					{
						f.n[val_id(o)].op = OP_const;
						f.n[val_id(o)].a[0] = 0;
						f.aux[val_id(o)] = 0;
					}
					const opnd n = mk_val(nb_add(f, OP_const, T_I32, 0, 0, 0, w, NIR_NOGI), 0);
					f.n[id] = irn{ OP_cmp4u, T_CR4, f.n[id].fl, { mk_val(x, 0), n, mk_imm(0) } };
					f.aux[id] = 0;
					aot_cur.assumed |= AA_ROOT_CONSTS;
					cmpk_n++;
					any = true;
					break;
				}
			nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
	f.props &= ~(u32)P_USES;
}
const jit_pass P_cmpk = { "cmpk", cmpk_run, P_MIR | P_SSA, 0, P_USES };
static void root_run(nfn& f, const jit_profile&)
{
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
		any = (f.n[f.seq[i]].op == OP_fs1 && f.aux[f.seq[i]] == 4) || (f.n[f.seq[i]].op == OP_ff1 && f.aux[f.seq[i]] == 2) || f.n[f.seq[i]].op == OP_fsqrt;
	if (!any || !may_root())
		return;
	begin(f);
	if (f.oflow)
		return;
	any = false;
	const u32 nn = f.nn;
	static u8 live[NIR_MAXN];
	memset(live, 0, nn);
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 i = blk_beg(f, f.rpo[r]); i < blk_lim(f, f.rpo[r]); i++)
		{
			live[f.seq[i]] = 1;
			known(f, f.seq[i]);
		}
	for (u32 id = 0; id < nn && !f.oflow; id++)
	{
		if (!live[id])
			continue;
		if (f.n[id].op == OP_fsqrt)
		{
			const u32 x = of(f, f.n[id].a[0]);
			if (x == NIR_NOBLK || f.n[x].ty != T_F32 || K.map[id] || !rounded(f, id, 0))
				continue;
			becomes(f, id, x, true, OP_fs1, 5, OP_fsqrt, 0);
			fp_n[2]++;
			any = true;
			continue;
		}
		//(all it is for is x times it)
		if (!K.x[id] || K.map[id] || K.uofs[id] == K.uofs[id + 1])
			continue;
		const u32 x = K.x[id] - 1u;
		const auto prod = [&](u32 u) {
			return is_mul(f, u) && ((of(f, f.n[u].a[0]) == x && of(f, f.n[u].a[1]) == id) || (of(f, f.n[u].a[1]) == x && of(f, f.n[u].a[0]) == id)) && (f.n[u].ty != T_F32 || f.n[x].ty == T_F32);
		};
		if (x == id || !all_users(id, [&](u32 u) { return prod(u) || (f.n[u].op == OP_fcvt_sd && !K.map[u] && all_users(u, prod)); }))
			continue;
		const auto one = [&](u32 u) {
			if (f.n[u].op == OP_fcvt_sd)
				return true;
			//(as it was made : of a single's frsqrte alone a double is no better than that)
			becomes(f, u, x, f.n[x].ty == T_F32 && !K.map[u] && rounded(f, u, 0), OP_fs1, 5, OP_fsqrt, 0);
			fp_n[2]++;
			return any = true;
		};
		for (u32 i = K.uofs[id]; i < K.uofs[id + 1]; i++)
		{
			const u32 u = K.ulst[i];
			if (f.n[u].op == OP_fcvt_sd && f.n[u].a[0] == mk_val(id, 0))
				all_users(u, one);
			else if (is_mul(f, u))
				one(u);
		}
	}
	if (any && !f.oflow)
		place(f);
}
const jit_pass P_root = { "root", root_run, P_MIR | P_SSA, 0, P_USES };

//---- a * b + c ----
//the a9's vfp , from its manual : cycles until somebody can have the result . the sum of a vmla is asked for that much later ; an
//insn that is none finds the adder taken behind one
#define LAT_MUL 5
#define LAT_ADD 4
#define LAT_MLA 8
#define LAT_HAZ 4
#define FU_BACK 12//nodes looked at before the product
#define FU_ON 24//.. behind the sum
static u8 lat(const nfn& f, u32 id, bool* fp, bool* mla)
{
	const u32 x = f.aux[id];
	*fp = true;
	*mla = false;
	switch (f.n[id].op)
	{
	case OP_fs3:
	case OP_ff3:
	case OP_fp3:
	case OP_fp3x:
		*mla = f.n[id].op != OP_ff3 || (x & 4);
		return LAT_MLA;
	case OP_fs2:
		return x == 2 ? LAT_MUL : x == 3 ? 15
		                                 : LAT_ADD;
	case OP_ff2:
		return (x & 3) == 2 ? 6 : (x & 3) == 3 ? 25
		                                       : LAT_ADD;
	case OP_fp2:
	case OP_fp2x:
		return LAT_MUL;
	case OP_fcvt_sd:
	case OP_fcvt_ds:
	case OP_fsctiw:
	case OP_ffctiw:
		return LAT_ADD;
	case OP_fs1:
		return x == 4 ? 32 : x == 5   ? 17
		                     : x == 3 ? 15
		                              : 1;
	}
	*fp = false;
	return (kOps[f.n[id].op].fl & OF_MEMR) ? 3 : 1;
}
//when all from seq[i0] to i1 is done , one insn a cycle in this order . fused : id takes mul's operands , mul isn't there
static u32 takes(const nfn& f, u32 i0, u32 i1, u32 mul, u32 id, u32 c)
{
	static u32 at[NIR_MAXN], tag[NIR_MAXN], now;
	now++;
	u32 t = 0, free = 0, end = 0;
	for (u32 i = i0; i < i1; i++)
	{
		const u32 v = f.seq[i];
		bool fp, mla;
		u32 l = lat(f, v, &fp, &mla);
		if (f.n[v].op == OP_const || (v == mul && c != NIR_NOBLK))
			continue;
		u32 s = t;
		const auto need = [&](opnd o, u32 less) {
			if (okind(o) == K_VAL && tag[val_id(o)] == now)
				s = std::max(s, at[val_id(o)] > less ? at[val_id(o)] - less : 0u);
		};
		if (v == id && c != NIR_NOBLK)
		{
			mla = true;
			l = LAT_MLA;
			need(f.n[mul].a[0], 0);
			need(f.n[mul].a[1], 0);
			need(mk_val(c, 0), LAT_MLA - LAT_ADD);
		}
		else
			for (u32 k = 0; k < kOps[f.n[v].op].na; k++)
				need(f.n[v].a[k], mla && k == 2 ? LAT_MLA - LAT_ADD : 0);
		if (fp && !mla)
			s = std::max(s, free);
		free = mla ? s + LAT_HAZ + 1 : free;
		tag[v] = now;
		at[v] = s + l;
		end = std::max(end, s + l);
		t = s + 1;
	}
	return end;
}
static void fuse_run(nfn& f, const jit_profile&)
{
	if (!jit_fp_fast || !jit_fp_loose)
		return;
	users(f);
	static u16 pos[NIR_MAXN];
	for (u32 b = 0; b < f.nb; b++)
	{
		const u32 b0 = blk_beg(f, b), e = blk_lim(f, b);
		for (u32 i = b0; i < e; i++)
			pos[f.seq[i]] = (u16)(i - b0);
		for (u32 i = b0; i < e; i++)
		{
			const u32 id = f.seq[i], x = f.aux[id];
			irn& d = f.n[id];
			if (d.op != OP_fs2 || x > 1)
				continue;
			for (u32 k = 0; k < 2; k++)
			{
				const opnd m = d.a[k], c = d.a[k ^ 1];
				if (okind(m) != K_VAL || okind(c) != K_VAL || m == c)
					continue;
				const u32 v = val_id(m), w = val_id(c), at = pos[v];
				//(the sum is made where c is : c's last one)
				if (f.n[v].op != OP_fs2 || f.aux[v] != 2 || b0 + at >= i || f.seq[b0 + at] != v || K.map[v] || K.uofs[v + 1] - K.uofs[v] != 1)
					continue;
				if (f.n[w].op == OP_const || f.n[w].op == OP_fplane || K.map[w] || K.uofs[w + 1] - K.uofs[w] != 1)
					continue;
				const u32 i0 = b0 + (at > FU_BACK ? at - FU_BACK : 0), i1 = std::min(e, i + FU_ON);
				if (takes(f, i0, i1, v, id, w) > takes(f, i0, i1, v, id, NIR_NOBLK))
					continue;
				d.op = OP_fs3;
				d.a[0] = f.n[v].a[0];
				d.a[1] = f.n[v].a[1];
				d.a[2] = c;
				f.aux[id] = !x ? 0 : k ? 3
				                       : 1;
				//(nobody has it now)
				K.uofs[v] = K.uofs[v + 1];
				fp_n[3]++;
				break;
			}
		}
	}
}
const jit_pass P_fuse = { "fuse", fuse_run, P_MIR | P_SSA, 0, P_USES };
