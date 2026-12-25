//P_cse (M , ssa , the A32 pipelines) : what a block computes or loads twice . a block at a time , forward
//  pure ops : the same row , operands and aux as a node before it in the block -> that one's value . not constants and
//    sums w/ a constant (an insn at most , address arithmetic the access rows take in)
//  loads (regions , --fp fast) : of bytes loaded or stored before at the same root + constant w/ nothing in between that may have
//    written them : the value there , moved between the register files where the types differ (stfd , lwz : the int casts)
//    . only accesses the fastmem rows do (ram : an insn that ever hit mmio is hinted) in guest blocks that ran on their own
//    before (GF_RAN) , or off the stack and small data pointers and constant ram addresses .
//    a store off another root may be to anything unless the region looked on entry (--jit-alias-guard , cs_plan) (a gather pipe one too , it was the pipe before , not always) . calls ,
//    interp , whatever may leave or trap forget everything
//the uses in other blocks see the first node too (it dominates them , it is in the same block)
#include "passes.h"
#include "jit_hint.h"
#include "rt.h"
#include "gc/mem/mem.h"

#define CS_MEM 48
#define CS_WIN 96//nodes back a pure op is looked for
struct cs_mem
{
	opnd root;
	u32 k;
	u16 ld;//the load op it answers as it is (OP_*)
	u8 n;//bytes from k on , 0 free
	u8 rt;//cs_plan's root , 0xFF none
	u32 pm;//cs_plan : the pairs it takes to be apart
	opnd v;
};
struct cs_st
{
	opnd rp[NIR_MAXN][2];
	u16 pure[NIR_MAXN];
	cs_mem m[CS_MEM];
	u32 nm;
};
static_assert(sizeof(cs_st) <= NIR_SCRATCH, "cse state fits the scratch");
cse_stats cse_st;
bool jit_alias_guard = false;

static opnd cs_rep(const cs_st& C, opnd o)
{
	while (okind(o) == K_VAL && C.rp[val_id(o)][val_res(o)])
		o = C.rp[val_id(o)][val_res(o)];
	return o;
}
static bool cs_k(const nfn& f, opnd o, u32* v)
{
	if (okind(o) == K_IMM)
		*v = (u32)imm_val(o);
	else if (okind(o) == K_POOL)
		*v = (u32)f.pool[pool_idx(o)];
	else if (okind(o) == K_VAL && f.n[val_id(o)].op == OP_const)
		*v = f.n[val_id(o)].a[0] ? (u32)f.pool[pool_idx(f.n[val_id(o)].a[0])] : f.aux[val_id(o)];
	else
		return false;
	return true;
}
static bool cs_eq(const nfn& f, opnd a, opnd b)
{
	if (a == b)
		return true;
	if (okind(a) == K_POOL && okind(b) == K_POOL)
		return f.pool[pool_idx(a)] == f.pool[pool_idx(b)];
	if (okind(a) != K_VAL || okind(b) != K_VAL)
		return false;
	const irn& x = f.n[val_id(a)];
	const irn& y = f.n[val_id(b)];
	return x.op == OP_const && y.op == OP_const && x.ty == y.ty && !x.a[0] && !y.a[0] && f.aux[val_id(a)] == f.aux[val_id(b)];
}
static opnd cs_root(const nfn& f, opnd o, u32* k)
{
	*k = 0;
	u32 v;
	while (okind(o) == K_VAL && !val_res(o))
	{
		const irn& n = f.n[val_id(o)];
		if (n.op == OP_add && cs_k(f, n.a[1], &v))
			o = n.a[0];
		else if (n.op == OP_add && cs_k(f, n.a[0], &v))
			o = n.a[1];
		else
			break;
		*k += v;
	}
	if (cs_k(f, o, &v))
	{
		//(one segment : the cached and the uncached view are the same ram)
		*k = (*k + v) & 0x3FFFFFFF;
		return 0;
	}
	return o;
}
//a ram access : its bytes , at ea + d
static bool cs_acc(u32 op, u32* n, s32* d, bool* st)
{
	*d = 0;
	*st = false;
	switch (op)
	{
	case OP_st8:
		*st = true;
		//fall through
	case OP_ld8:
		*n = 1;
		return true;
	case OP_st16:
		*st = true;
		//fall through
	case OP_ld16:
	case OP_ld16s:
		*n = 2;
		return true;
	case OP_st32:
	case OP_fmst:
		*st = true;
		//fall through
	case OP_ld32:
	case OP_fmld:
		*n = 4;
		return true;
	case OP_fmstp:
	case OP_fmstd:
		*st = true;
		//fall through
	case OP_fmldp:
	case OP_fmldd:
		*n = 8;
		*d = -4;
		return true;
	}
	return false;
}
//the load op a store's value is the answer of
static u32 cs_ld_of(u32 op)
{
	switch (op)
	{
	case OP_st32:
		return OP_ld32;
	case OP_fmst:
		return OP_fmld;
	case OP_fmstp:
		return OP_fmldp;
	case OP_fmstd:
		return OP_fmldd;
	}
	return 0;
}
//what r1 , r2 , r13 point at , or a constant , is ram
static bool cs_ram(const nfn& f, opnd r, u32 k)
{
	if (!r)
		return mem_ram_pa(k | 0x80000000, 4) != 0xFFFFFFFF;
	if (okind(r) != K_VAL || f.n[val_id(r)].op != OP_ld_slot)
		return false;
	u32 s = slot_of(f.n[val_id(r)].a[0]);
	return s == S_GPR + 1 || s == S_GPR + 2 || s == S_GPR + 13;
}
//exact fp ops depend on fpscr , it changes in between
static bool cs_fp(const irn& n)
{
	const op_info& o = kOps[n.op];
	bool f = n.ty == T_F32 || n.ty == T_F64 || n.ty == T_V2F32;
	for (u32 k = 0; k < o.na; k++)
		f |= o.at[k] == T_F32 || o.at[k] == T_F64 || o.at[k] == T_V2F32;
	return f;
}
static bool cs_barrier(u32 op)
{
	return (kOps[op].fl & (OF_CALL | OF_SYNC | OF_EXIT | OF_TRAP | OF_TERM)) != 0 && op != OP_gp_w8 && op != OP_gp_w16 && op != OP_gp_w32;
}
//m's value as load op gives it , 0 : not that way
static opnd cs_conv(nfn& f, const cs_mem& m, u32 op, u32 k, u16 gi)
{
	u32 o = k - m.k;
	if (m.ld == op && !o)
		return m.v;
	if (m.ld == OP_ld32 && op == OP_fmld)
		return mk_val(nb_add(f, OP_fsldq, T_F32, m.v, 0, 0, 0, gi), 0);
	if (m.ld == OP_fmld && op == OP_ld32)
		return mk_val(nb_add(f, OP_fsbits, T_I32, m.v, 0, 0, 0, gi), 0);
	if (m.ld == OP_fmldd && op == OP_ld32 && !(o & 3) && okind(m.v) == K_VAL)
		return mk_val(nb_add(f, o ? OP_f64lo : OP_f64hi, T_I32, m.v, 0, 0, 0, gi), 0);
	return 0;
}

//---- ranges that are apart (--jit-alias-guard) ----
//roots : what the preheader loads (the region's live ins , the same all through it) and constants near each other . a dry run
//counts the loads that would go if two of them were , the best pairs get a guard at the preheader's end
#define CS_ROOTS 12
#define CS_PAIRS 16
#define CS_GUARDS 4
#define CS_GAIN 4//loads a guard (5 insns or so) has to save
#define CS_KREACH 2048
struct cs_rt
{
	opnd root;//0 : constants around base
	u32 base;
	s32 lo, hi;//bytes [lo , hi) off root / base
};
struct cs_pair
{
	u8 a, b;
	bool on;
	u32 gain;
};
struct cs_al
{
	cs_rt r[CS_ROOTS];
	cs_pair p[CS_PAIRS];
	u32 nr, np, ng;
};
static cs_al al;

//add : the plan's , its bytes count . else only for bytes the plan saw : a pointer that comes back from a stack slot as the
//live in it is (the store's value stands for the load) has offsets the guard doesn't look at
static u8 al_root(const nfn& f, opnd r, u32 k, u32 n, bool add)
{
	for (u32 i = 0; i < al.nr; i++)
	{
		cs_rt& x = al.r[i];
		if (x.root != r || (!r && k - x.base + CS_KREACH > 2 * CS_KREACH))
			continue;
		s32 d = (s32)(k - x.base);
		if (add)
		{
			x.lo = d < x.lo ? d : x.lo;
			x.hi = d + (s32)n > x.hi ? d + (s32)n : x.hi;
		}
		else if (d < x.lo || d + (s32)n > x.hi)
			return 0xFF;
		return (u8)i;
	}
	if (!add || al.nr == CS_ROOTS)
		return 0xFF;
	if (r)
	{
		bool in = false;
		for (u32 i = blk_beg(f, 0); i < blk_lim(f, 0) && !in; i++)
			in = f.seq[i] == val_id(r);
		if (!in || f.n[val_id(r)].op != OP_ld_slot)
			return 0xFF;
	}
	cs_rt& x = al.r[al.nr];
	x.root = r;
	x.base = r ? 0 : k;
	x.lo = (s32)(k - x.base);
	x.hi = x.lo + (s32)n;
	return (u8)al.nr++;
}
static u32 al_pair(u32 a, u32 b, bool add)
{
	if (a == 0xFF || b == 0xFF || a == b)
		return CS_PAIRS;
	for (u32 i = 0; i < al.np; i++)
		if ((al.p[i].a == a && al.p[i].b == b) || (al.p[i].a == b && al.p[i].b == a))
			return i;
	if (!add || al.np == CS_PAIRS)
		return CS_PAIRS;
	al.p[al.np] = { (u8)a, (u8)b, false, 0 };
	return al.np++;
}
static bool al_apart(u32 a, u32 b)
{
	u32 i = al_pair(a, b, false);
	return i < CS_PAIRS && al.p[i].on;
}
static void cs_plan(nfn& f, cs_st& C)
{
	memset(&al, 0, sizeof(al));
	const irn& t = f.n[f.seq[blk_lim(f, 0) - 1]];
	if (!jit_alias_guard || f.nb < 2 || (f.b[0].fl & BF_GHEAD) || hint_has(f.pc0, HINT_ALIAS))
		return;
	//(a cbr there : ctrack's guards)
	if (t.op != OP_br && t.op != OP_cbr)
		return;
	for (u32 b = 1; b < f.nb; b++)
	{
		C.nm = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const irn& n = f.n[f.seq[i]];
			u32 k, bytes;
			s32 d;
			bool st;
			if (!cs_acc(n.op, &bytes, &d, &st))
			{
				if (n.op != OP_gblk && (cs_barrier(n.op) || (kOps[n.op].fl & OF_MEMW)) && n.op != OP_gp_w8 && n.op != OP_gp_w16 && n.op != OP_gp_w32)
					C.nm = 0;
				continue;
			}
			opnd r = cs_root(f, n.a[0], &k);
			k += (u32)d;
			u8 rt = al_root(f, r, k, bytes, true);
			if (!st)
			{
				bool hit = false;
				for (u32 q = 0; q < C.nm && !hit; q++)
					if (C.m[q].root == r && k - C.m[q].k < C.m[q].n && k - C.m[q].k + bytes <= C.m[q].n)
					{
						hit = true;
						for (u32 p = 0; p < al.np; p++)
							al.p[p].gain += (C.m[q].pm >> p) & 1;
					}
				if (hit)
					continue;
			}
			else
			{
				u32 w = 0;
				for (u32 q = 0; q < C.nm; q++)
				{
					cs_mem& m = C.m[q];
					if (m.root == r)
					{
						if (k - m.k < m.n || m.k - k < bytes)
							continue;
					}
					else
					{
						u32 p = al_pair(m.rt, rt, true);
						if (p == CS_PAIRS)
							continue;
						m.pm |= 1u << p;
					}
					C.m[w++] = m;
				}
				C.nm = w;
			}
			if (C.nm == CS_MEM)
				memmove(C.m, C.m + 1, --C.nm * sizeof(C.m[0]));
			C.m[C.nm++] = { r, k, 0, (u8)bytes, rt, 0, 0 };
		}
	}
	C.nm = 0;
	while (al.ng < CS_GUARDS)
	{
		u32 best = CS_PAIRS;
		for (u32 p = 0; p < al.np; p++)
		{
			const cs_rt &a = al.r[al.p[p].a], &b = al.r[al.p[p].b];
			if (!al.p[p].on && al.p[p].gain >= CS_GAIN && a.hi - a.lo <= 0x10000 && b.hi - b.lo <= 0x10000 && (best == CS_PAIRS || al.p[p].gain > al.p[best].gain))
				best = p;
		}
		if (best == CS_PAIRS)
			break;
		al.p[best].on = true;
		al.ng++;
	}
}
static opnd al_k(nfn& f, u32 v)
{
	return mk_val(nb_add(f, OP_const, T_I32, 0, 0, 0, v, NIR_NOGI), 0);
}
//at the preheader's end : a , b apart <=> (a.hi - 1 - b.lo) mod 1 gb (the segments are the same ram) >= both lengths - 1
static void cs_guards(nfn& f, u16 term)
{
	opnd bad = 0;
	for (u32 p = 0; p < al.np; p++)
	{
		if (!al.p[p].on)
			continue;
		const cs_rt *a = &al.r[al.p[p].a], *b = &al.r[al.p[p].b];
		if (!a->root)
		{
			const cs_rt* x = a;
			a = b;
			b = x;
		}
		opnd x = a->root;
		if (b->root)
			x = mk_val(nb_add(f, OP_sub, T_I32, x, b->root, 0, 0, NIR_NOGI), 0);
		x = mk_val(nb_add(f, OP_add, T_I32, x, al_k(f, (u32)(a->hi - 1 - b->lo) + a->base - b->base), 0, 0, NIR_NOGI), 0);
		x = mk_val(nb_add(f, OP_and, T_I32, x, al_k(f, 0x3FFFFFFF), 0, 0, NIR_NOGI), 0);
		opnd c = mk_val(nb_add(f, OP_cmp4u, T_CR4, x, al_k(f, (u32)(a->hi - a->lo + b->hi - b->lo - 1)), mk_imm(0), 0, NIR_NOGI), 0);
		c = mk_val(nb_add(f, OP_crbit, T_I1, c, mk_imm(0), 0, 0, NIR_NOGI), 0);
		bad = bad ? mk_val(nb_add(f, OP_select, T_I1, bad, mk_imm(1), c, 0, NIR_NOGI), 0) : c;
		cse_st.guards++;
	}
	irn& t = f.n[term];
	if (t.op == OP_cbr)
	{
		t.a[0] = mk_val(nb_add(f, OP_select, T_I1, bad, mk_imm(0), t.a[0], 0, NIR_NOGI), 0);
		nb_keep(f, term);
		return;
	}
	opnd to = t.a[0];
	u16 cur = nb_cur(f), x = nir_blk(f, 0);
	if (f.oflow)
		return;
	f.b[x].fl = BF_EXIT;
	nb_add(f, OP_cbr, T_NONE, bad, mk_blk(x), to, 0, NIR_NOGI);
	nb_at(f, x);
	nb_add(f, OP_exit, T_NONE, mk_imm(EK_PRECOND), 0, 0, f.pc0, NIR_NOGI);
	nb_at(f, cur);
}
bool cse_guard_failed(u32 pc)
{
	if (hint_has(pc, HINT_ALIAS))
		return false;
	hint_bump(pc, HINT_ALIAS);
	return true;
}

static void cse_run(nfn& f, const jit_profile& p)
{
	if (!(f.props & P_SSA))
		return;
	cs_st& C = *(cs_st*)nir_scratch(f);
	memset(C.rp, 0, sizeof(C.rp));
	bool any = false, mem = p.pins && jit_fp_fast && rt_fm_on;
	al.np = al.ng = al.nr = 0;
	if (mem)
	{
		nir_count_uses(f);
		cs_plan(f, C);
	}
	u32 nb = f.nb;
	nb_begin(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		u32 np = 0;
		C.nm = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			u16 id = f.seq[i];
			irn& n = f.n[id];
			const op_info& o = kOps[n.op];
			if (n.op == OP_phi)
			{
				nb_keep(f, id);
				continue;
			}
			if (!b && al.ng && i == blk_lim(f, 0) - 1)
			{
				cs_guards(f, id);
				continue;
			}
			for (u32 j = 0; j < 3; j++)
				if ((o.ak[j] & ~AK_OPT) == AK_VAL)
					n.a[j] = cs_rep(C, n.a[j]);
			//a single only moved (lfs , stfs) : loaded as a word
			if (mem && n.op == OP_fsbits && okind(n.a[0]) == K_VAL && val_id(n.a[0]) < f.nn && f.n[val_id(n.a[0])].op == OP_fmld && f.nuses[val_id(n.a[0])] == 1)
			{
				irn& x = f.n[val_id(n.a[0])];
				x.op = OP_ld32;
				x.ty = T_I32;
				C.rp[id][0] = n.a[0];
				for (u32 q = 0; q < C.nm; q++)
					if (C.m[q].v == n.a[0])
						C.m[q].ld = OP_ld32;
				cse_st.mem++;
				any = true;
				continue;
			}
			u32 v, bytes;
			s32 d;
			bool st;
			if ((o.fl & OF_PURE) && n.op != OP_const && (jit_fp_fast || !cs_fp(n)) && !(n.op == OP_add && (cs_k(f, n.a[1], &v) || cs_k(f, n.a[0], &v))))
			{
				u32 hit = NIR_NOBLK;
				for (u32 q = np; q-- > 0 && np - q <= CS_WIN && hit == NIR_NOBLK;)
				{
					const irn& x = f.n[C.pure[q]];
					if (x.op != n.op || x.ty != n.ty || f.aux[C.pure[q]] != f.aux[id])
						continue;
					if (cs_eq(f, x.a[0], n.a[0]) && cs_eq(f, x.a[1], n.a[1]) && cs_eq(f, x.a[2], n.a[2]))
						hit = C.pure[q];
					else if ((o.fl & OF_COMM) && cs_eq(f, x.a[0], n.a[1]) && cs_eq(f, x.a[1], n.a[0]) && !n.a[2])
						hit = C.pure[q];
				}
				if (hit != NIR_NOBLK)
				{
					C.rp[id][0] = mk_val(hit, 0);
					C.rp[id][1] = mk_val(hit, 1);
					cse_st.pure++;
					any = true;
					continue;
				}
				C.pure[np++] = id;
			}
			else if (mem && cs_acc(n.op, &bytes, &d, &st))
			{
				u32 k, gi = f.gidx[id], pc = gi < f.ng ? f.g[gi].gpc : 0;
				opnd r = cs_root(f, n.a[0], &k);
				k += (u32)d;
				u8 rt = al.ng ? al_root(f, r, k, bytes, false) : 0xFF;
				bool ok = gi < f.ng && !hint_has(pc, HINT_SLOWMEM) && (((f.g[gi].gfl & GF_RAN) && !hint_lost()) || cs_ram(f, r, k));
				if (!st && ok)
				{
					opnd x = 0;
					for (u32 q = 0; q < C.nm && !x; q++)
						if (C.m[q].root == r && k - C.m[q].k < C.m[q].n && k - C.m[q].k + bytes <= C.m[q].n)
						{
							x = cs_conv(f, C.m[q], n.op, k, (u16)gi);
							if (x && okind(C.m[q].v) == K_VAL)
								f.nuses[val_id(C.m[q].v)]++;
						}
					if (x)
					{
						C.rp[id][0] = x;
						cse_st.mem++;
						any = true;
						continue;
					}
				}
				if (st)
				{
					u32 w = 0;
					for (u32 q = 0; q < C.nm; q++)
						if (C.m[q].root == r ? k - C.m[q].k >= C.m[q].n && C.m[q].k - k >= bytes : al.ng && al_apart(C.m[q].rt, rt))
							C.m[w++] = C.m[q];
					C.nm = w;
				}
				u32 lop = st ? cs_ld_of(n.op) : n.op;
				if (ok && lop && (st || res_ty(n, 0) != T_NONE))
				{
					if (C.nm == CS_MEM)
						memmove(C.m, C.m + 1, --C.nm * sizeof(C.m[0]));
					cs_mem& m = C.m[C.nm++];
					m.root = r;
					m.k = k;
					m.n = (u8)bytes;
					m.rt = rt;
					m.ld = (u16)lop;
					m.v = st ? n.a[1] : mk_val(id, 0);
				}
			}
			//(an event at a joined block's head leaves for good)
			else if (n.op != OP_gblk && (cs_barrier(n.op) || (o.fl & OF_MEMW)))
			{
				if (n.op != OP_gp_w8 && n.op != OP_gp_w16 && n.op != OP_gp_w32)
					C.nm = 0;
			}
			nb_keep(f, id);
		}
	}
	nb_end(f);
	if (!any || f.oflow)
		return;
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		const op_info& o = kOps[n.op];
		for (u32 j = 0; j < o.na; j++)
			if ((o.ak[j] & ~AK_OPT) == AK_LIST && okind(n.a[j]) == K_POOL)
				for (u32 l = pool_idx(n.a[j]), q = 0; q < list_len(f, l); q++)
					f.pool[l + 1 + q] = cs_rep(C, list_at(f, l, q));
			else if ((o.ak[j] & ~AK_OPT) == AK_VAL)
				n.a[j] = cs_rep(C, n.a[j]);
	}
}
const jit_pass P_cse = { "cse", cse_run, P_MIR, 0, P_USES | P_CFG };
