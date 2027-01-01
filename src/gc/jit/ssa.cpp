//ssa module : Braun et al. on lift (see ssa.h)
#include "ssa.h"
#if NGC_AOT
#include "irint.h"
#endif

#define NS S_GUEST_END//guest slots , braun's variables
#define VENT NIR_MAXB//the region entry , virtual pred of G block 0
#if NGC_AOT
#define MAXPHI 30000
#define MAXPOPS 200000
#define MAXPEND 30000
typedef u32 pop_t;
#else
#define MAXPHI 2048
#define MAXPOPS 6144
#define MAXPEND 2048
typedef u16 pop_t;//index of a phi operand
#endif
#define NOPHI 0xFFFF

ssa_stats ssa_st_last;

struct sphi
{
	u16 id, blk, slot;
	u16 nops;
	pop_t ofs;//operands , ppred/pval [ofs , ofs + nops)
	u16 nx;//the next phi of the block , NOPHI
	u8 inc;//incomplete (its block isn't sealed)
	u8 gone;//trivial , rv is its value
	opnd rv;
};
struct sedge
{
	u16 from, next;
};
//a load the block needs before its terminator (a successor read the context after a helper)
struct spend
{
	u16 blk, id;
	u16 nx;//the block's next , NOPHI
};

struct ssa_st
{
	u8 cok[NIR_MAXB + 1];//cur[b] cleared (lazily , most regions touch a few blocks)
	u64 stale[NIR_MAXB][2];//written , not stored yet
	u8 sealed[NIR_MAXB + 1];
	u8 ended[NIR_MAXB + 1];
	u64 fgot[NIR_MAXB][2];//the slots a helper that ran in it may have written , the context has the values after it
	u16 lastp[NIR_MAXB];//last G block that may branch to it (seals it) , NIR_NOBLK none
	u16 ehead[NIR_MAXB + 1], npred[NIR_MAXB + 1];
	u16 ne;
	u16 ngb;//G blocks
	u16 curg;//G block being lifted
	u16 pend;//block whose terminator is being added
	u16 nph;
	pop_t npo;
	u16 npl;
#if NGC_AOT
	u16 ent[2 * NS];//and the constants the environment knows
#else
	u16 ent[NS];//live in loads
#endif
	u16 nent;
	u16 phh[NIR_MAXB + 1], pht[NIR_MAXB + 1];//the phis of a block , in the order they were made
	u16 plh[NIR_MAXB + 1], plt[NIR_MAXB + 1];//its loads
	//counted (ne , nph , npo , npl) , not cleared
	sedge e[NIR_MAXPRED];
	sphi ph[MAXPHI];
	u16 ppred[MAXPOPS];
	opnd pval[MAXPOPS];
	spend pl[MAXPEND];
	opnd cur[NIR_MAXB + 1][NS];//current value per block and slot (0 : none) , via cur()
	u16 pidx[NIR_MAXN];//phi record of a node , NOPHI
};
static_assert(sizeof(ssa_st) <= NIR_SCRATCH, "ssa state fits the scratch");

static ssa_st& st(lctx& L)
{
	return *(ssa_st*)L.ss;
}

static opnd* cur(ssa_st& s, u32 b)
{
	if (!s.cok[b])
	{
		memset(s.cur[b], 0, sizeof(s.cur[b]));
		s.cok[b] = 1;
	}
	return s.cur[b];
}

static void fail(lctx& L, const char* why)
{
	if (!L.f.oflow)
		printf("ssa: %s at 0x%08X\n", why, L.gpc);
	L.f.oflow = 1;
}

//the value a replaced phi stands for
static opnd res(ssa_st& s, opnd v)
{
	while (okind(v) == K_VAL && !val_res(v))
	{
		u16 p = s.pidx[val_id(v)];
		if (p == NOPHI || !s.ph[p].gone)
			break;
		v = s.ph[p].rv;
	}
	return v;
}

static u32 sty(u32 s)
{
	return slot_inf(s).ty;
}

//---- cfg as it is being built ----
static void add_edge(lctx& L, u32 p, u32 t)
{
	ssa_st& s = st(L);
	if (t >= L.f.nb)
		return fail(L, "branch out of range");
	if (s.sealed[t])
		return fail(L, "branch into a sealed block");
	for (u32 i = s.ehead[t]; i != NIR_NOBLK; i = s.e[i].next)
		if (s.e[i].from == p)
			return;
	if (s.ne >= NIR_MAXPRED)
		return fail(L, "too many edges");
	u16 k = s.ne++;
	s.e[k].from = (u16)p;
	s.e[k].next = NIR_NOBLK;
	//append , pred order = edge order (phi operands are keyed by pred , not position)
	if (s.ehead[t] == NIR_NOBLK)
		s.ehead[t] = k;
	else
	{
		u32 i = s.ehead[t];
		while (s.e[i].next != NIR_NOBLK)
			i = s.e[i].next;
		s.e[i].next = k;
	}
	s.npred[t]++;
}

//the terminator ssa_term announced is in place now : its edges
static void catch_up(lctx& L)
{
	ssa_st& s = st(L);
	if (s.pend == NIR_NOBLK)
		return;
	u32 b = s.pend;
	s.pend = NIR_NOBLK;
	u16 t = nb_tail(L.f, (u16)b);
	if (t == NIR_NOBLK || !(kOps[L.f.n[t].op].fl & OF_TERM))
		return;
	s.ended[b] = 1;
	const irn& n = L.f.n[t];
	if (n.op == OP_br)
		add_edge(L, b, blk_id(n.a[0]));
	else if (n.op == OP_cbr)
	{
		add_edge(L, b, blk_id(n.a[1]));
		add_edge(L, b, blk_id(n.a[2]));
	}
}

//---- reads (Braun's readVariable) ----
static opnd rd_end(lctx& L, u32 b, u32 sl);

static u16 new_phi(lctx& L, u32 b, u32 sl)
{
	ssa_st& s = st(L);
	if (s.nph >= MAXPHI)
	{
		fail(L, "too many phis");
		return NOPHI;
	}
	u16 id = nir_node(L.f, OP_phi, (u8)sty(sl), 0, 0, 0, SSA_PHI_HOME | sl, NIR_NOGI);
	if (L.f.oflow)
		return NOPHI;
	u16 p = s.nph++;
	sphi& x = s.ph[p];
	x.id = id;
	x.blk = (u16)b;
	x.slot = (u16)sl;
	x.nops = 0;
	x.ofs = 0;
	x.inc = 0;
	x.gone = 0;
	x.rv = 0;
	x.nx = NOPHI;
	if (s.phh[b] == NOPHI)
		s.phh[b] = p;
	else
		s.ph[s.pht[b]].nx = p;
	s.pht[b] = p;
	s.pidx[id] = p;
	ssa_st_last.phis++;
	return p;
}

//only itself and one other value -> that value
static void try_trivial(ssa_st& s, u16 p)
{
	sphi& x = s.ph[p];
	if (x.gone || x.inc)
		return;
	opnd self = mk_val(x.id, 0), same = 0;
	for (u32 i = 0; i < x.nops; i++)
	{
		opnd v = res(s, s.pval[x.ofs + i]);
		if (v == self || v == same)
			continue;
		if (same)
			return;
		same = v;
	}
	if (!same)
		return;
	x.gone = 1;
	x.rv = same;
	ssa_st_last.trivial++;
}

static void add_ops(lctx& L, u16 p)
{
	ssa_st& s = st(L);
	u32 b = s.ph[p].blk, sl = s.ph[p].slot;
	u32 n = s.npred[b];
	if (s.npo + n > MAXPOPS)
		return fail(L, "too many phi operands");
	pop_t o = s.npo;
	s.npo += n;
	s.ph[p].ofs = o;
	s.ph[p].nops = (u16)n;
	u32 k = 0;
	for (u32 i = s.ehead[b]; i != NIR_NOBLK && k < n; i = s.e[i].next, k++)
	{
		s.ppred[o + k] = s.e[i].from;
		s.pval[o + k] = 0;
	}
	k = 0;
	for (u32 i = s.ehead[b]; i != NIR_NOBLK && k < n; i = s.e[i].next, k++)
		s.pval[o + k] = rd_end(L, s.e[i].from, sl);
	try_trivial(s, p);
}

#if NGC_AOT
//a slot the environment has the value of (lift_env.known) : an imm , or a const in the preheader . 0 : it hasn't
static opnd known(lctx& L, u32 sl, bool entry)
{
	u64 v;
	if (!(L.f.props & P_FN) || !lift_fenv || !lift_fenv->known || !lift_fenv->known(lift_fenv->u, sl, entry, &v))
		return 0;
	const u32 ty = sty(sl);
	v = ty_mask(ty, v);
	if (ty != T_F64 && imm_fits((s32)(u32)v))
		return mk_imm((s32)(u32)v);
	ssa_st& s = st(L);
	const opnd a = v >> 32 ? mk_pool(nir_pool(L.f, v)) : 0;
	for (u32 i = 0; i < s.nent; i++)
	{
		const irn& n = L.f.n[s.ent[i]];
		if (n.op == OP_const && n.ty == ty && (a ? n.a[0] && L.f.pool[pool_idx(n.a[0])] == v : !n.a[0] && L.f.aux[s.ent[i]] == (u32)v))
			return mk_val(s.ent[i], 0);
	}
	if (s.nent == 2 * NS)
		return 0;
	u16 id = nir_node(L.f, OP_const, (u8)ty, a, 0, 0, a ? 0 : (u32)v, NIR_NOGI);
	s.ent[s.nent++] = id;
	return mk_val(id, 0);
}
#endif

//the context's value of sl at the end of b (after a helper , or no pred)
static opnd ctx_load(lctx& L, u32 b, u32 sl)
{
	ssa_st& s = st(L);
#if NGC_AOT
	if (opnd k = known(L, sl, false))
		return k;
#endif
	u16 id;
	if (b == nb_cur(L.f) && !s.ended[b])
		id = nb_add(L.f, OP_ld_slot, (u8)sty(sl), mk_slot(sl), 0, 0, 0, L.gi);
	else
	{
		if (s.npl >= MAXPEND)
		{
			fail(L, "too many reloads");
			return mk_imm(0);
		}
		id = nir_node(L.f, OP_ld_slot, (u8)sty(sl), mk_slot(sl), 0, 0, 0, NIR_NOGI);
		s.pl[s.npl].blk = (u16)b;
		s.pl[s.npl].id = id;
		s.pl[s.npl].nx = NOPHI;
		if (s.plh[b] == NOPHI)
			s.plh[b] = s.npl;
		else
			s.pl[s.plt[b]].nx = s.npl;
		s.plt[b] = s.npl;
		s.npl++;
		ssa_st_last.reload++;
	}
	return mk_val(id, 0);
}

static opnd rd_entry(lctx& L, u32 b, u32 sl)
{
	ssa_st& s = st(L);
	opnd v;
	if (!s.sealed[b])
	{
		u16 p = new_phi(L, b, sl);
		if (p == NOPHI)
			return mk_imm(0);
		s.ph[p].inc = 1;
		v = mk_val(s.ph[p].id, 0);
	}
	else if (s.npred[b] == 0)
		v = ctx_load(L, b, sl);
	else if (s.npred[b] == 1)
		v = rd_end(L, s.e[s.ehead[b]].from, sl);
	else
	{
		u16 p = new_phi(L, b, sl);
		if (p == NOPHI)
			return mk_imm(0);
		//breaks cycles : a loop reaching back here gets the phi
		cur(s, b)[sl] = mk_val(s.ph[p].id, 0);
		add_ops(L, p);
		v = res(s, mk_val(s.ph[p].id, 0));
	}
	cur(s, b)[sl] = v;
	return v;
}

static opnd rd_end(lctx& L, u32 b, u32 sl)
{
	ssa_st& s = st(L);
	if (L.f.oflow)
		return mk_imm(0);
	if (b == VENT)
	{
#if NGC_AOT
		if (!cur(s, VENT)[sl])
			cur(s, VENT)[sl] = known(L, sl, true);
#endif
		if (!cur(s, VENT)[sl])
		{
			u16 id = nir_node(L.f, OP_ld_slot, (u8)sty(sl), mk_slot(sl), 0, 0, 0, NIR_NOGI);
			s.ent[s.nent++] = id;
			cur(s, VENT)[sl] = mk_val(id, 0);
			ssa_st_last.livein++;
		}
		return cur(s, VENT)[sl];
	}
	opnd v = cur(s, b)[sl];
	if (v)
	{
		v = res(s, v);
		cur(s, b)[sl] = v;
		return v;
	}
	if ((s.fgot[b][sl >> 6] >> (sl & 63)) & 1)
	{
		v = ctx_load(L, b, sl);
		cur(s, b)[sl] = v;
		return v;
	}
	return rd_entry(L, b, sl);
}

static void seal(lctx& L, u32 b)
{
	ssa_st& s = st(L);
	if (s.sealed[b])
		return;
	s.sealed[b] = 1;
	for (u32 p = s.phh[b]; p != NOPHI && !L.f.oflow; p = s.ph[p].nx)
		if (s.ph[p].inc)
		{
			s.ph[p].inc = 0;
			add_ops(L, (u16)p);
		}
}

//G block g is lifted : the G blocks whose last G pred it was , and the blocks its lifters made
static void finish_g(lctx& L, u32 g)
{
	ssa_st& s = st(L);
	if (g == NIR_NOBLK)
		return;
	for (u32 t = 0; t < s.ngb; t++)
		if (s.lastp[t] != NIR_NOBLK && s.lastp[t] <= g)
			seal(L, t);
	for (u32 t = s.ngb; t < L.f.nb; t++)
		seal(L, t);
}

//---- writes ----
static void flush(lctx& L)
{
	ssa_st& s = st(L);
	u32 b = nb_cur(L.f);
	for (u32 w = 0; w < 2; w++)
	{
		u64 m = s.stale[b][w];
		s.stale[b][w] = 0;
		while (m)
		{
			u32 i = 0;
			while (!((m >> i) & 1))
				i++;
			m &= m - 1;
			u32 sl = w * 64 + i;
			nb_add(L.f, OP_st_slot, (u8)sty(sl), mk_slot(sl), res(s, cur(s, b)[sl]), 0, 0, L.gi);
		}
	}
}

void ssa_begin(lctx& L)
{
	ssa_st& s = st(L);
	nfn& f = L.f;
	memset(&s, 0, offsetof(ssa_st, e));
	memset(s.phh, 0xFF, offsetof(ssa_st, e) - offsetof(ssa_st, phh));
	memset(s.pidx, 0xFF, f.maxn * sizeof(s.pidx[0]));
	memset(&ssa_st_last, 0, sizeof(ssa_st_last));
	s.ngb = f.nb;
	s.curg = NIR_NOBLK;
	s.pend = NIR_NOBLK;
	for (u32 b = 0; b <= NIR_MAXB; b++)
		s.ehead[b] = NIR_NOBLK;
	for (u32 b = 0; b < NIR_MAXB; b++)
		s.lastp[b] = NIR_NOBLK;
	if (L.p.slotmode || !f.nb)
		return;
	for (u32 x = 0; x < s.ngb; x++)
		for (u32 k = 0; k < 2; k++)
		{
			u32 t = L.gsucc[x][k];
			if (t < s.ngb && (s.lastp[t] == NIR_NOBLK || s.lastp[t] < x))
				s.lastp[t] = (u16)x;
		}
	s.sealed[VENT] = 1;
	s.ended[VENT] = 1;
	add_edge(L, VENT, 0);
	for (u32 t = 0; t < s.ngb; t++)
		if (s.lastp[t] == NIR_NOBLK)
			seal(L, t);
}

void ssa_enter(lctx& L, u16 b)
{
	ssa_st& s = st(L);
	if (L.p.slotmode)
		return;
	catch_up(L);
	if (b < s.ngb && b != s.curg)
	{
		finish_g(L, s.curg);
		s.curg = b;
	}
}

opnd ssa_rd(lctx& L, u32 sl)
{
	if (L.p.slotmode)
		return mk_slot(sl);
	if (sl >= NS)
		return mk_val(nb_add(L.f, OP_ld_slot, (u8)sty(sl), mk_slot(sl), 0, 0, 0, L.gi), 0);
	catch_up(L);
#if NGC_AOT
	//(what is known at the head , loops and calls before it or not . no more once a helper in the block may have written it)
	const u32 b = nb_cur(L.f);
	u32 v;
	if ((L.f.props & P_FN) && sl < 32 && b == L.gb && !cur(st(L), b)[sl] && !(st(L).fgot[b][0] >> sl & 1) && lift_fenv && lift_fenv->head && lift_fenv->head(lift_fenv->u, b, sl, &v))
		return cur(st(L), b)[sl] = l_k32(L, v);
#endif
	return rd_end(L, nb_cur(L.f), sl);
}

void ssa_wr(lctx& L, u32 sl, opnd v)
{
	if (L.p.slotmode || sl >= NS)
	{
		u32 ty = sty(sl);
		if (ty == T_ANY && okind(v) == K_VAL)
			ty = res_ty(L.f.n[val_id(v)], val_res(v));
		nb_add(L.f, OP_st_slot, (u8)ty, mk_slot(sl), v, 0, 0, L.gi);
		return;
	}
	ssa_st& s = st(L);
	catch_up(L);
	u32 b = nb_cur(L.f);
	cur(s, b)[sl] = v;
	s.stale[b][sl >> 6] |= 1ull << (sl & 63);
}

void ssa_sync(lctx& L)
{
	if (L.p.slotmode)
		return;
	catch_up(L);
	flush(L);
}

void ssa_forget(lctx& L)
{
	if (L.p.slotmode)
		return;
	ssa_st& s = st(L);
	catch_up(L);
	u32 b = nb_cur(L.f);
	s.cok[b] = 0;
	s.stale[b][0] = s.stale[b][1] = 0;
	s.fgot[b][0] = s.fgot[b][1] = ~0ull;
}

#if NGC_AOT
void ssa_forget_set(lctx& L, const sset& out)
{
	if (L.p.slotmode)
		return;
	ssa_st& s = st(L);
	catch_up(L);
	u32 b = nb_cur(L.f);
	opnd* c = cur(s, b);
	for (u32 i = 0; i < NS; i++)
		if (ss_has(out, i))
			c[i] = 0;
	for (u32 k = 0; k < 2; k++)
	{
		s.stale[b][k] &= ~out.m[k];
		s.fgot[b][k] |= out.m[k];
	}
}
#endif

void ssa_term(lctx& L, u32 op)
{
	if (L.p.slotmode)
		return;
	ssa_st& s = st(L);
	catch_up(L);
	flush(L);
	s.pend = nb_cur(L.f);
}

//---- the final layout ----
//phis at their block heads (operands in nfn.pred order) , the reloads before their terminators , the live in loads
//in a new block 0 that branches to the G entry block , replaced phis' uses rewritten
static opnd rw(ssa_st& s, opnd o, const u16* map)
{
	if (okind(o) == K_VAL)
		return res(s, o);
	if (okind(o) == K_BLK)
		return mk_blk(map[blk_id(o)]);
	return o;
}

static void rebuild(lctx& L)
{
	ssa_st& s = st(L);
	nfn& f = L.f;
	nb_end(f);
	bool pre = s.nent != 0 || L.p.pins;
	u16 k = 0;
	static u16 map[NIR_MAXB];
	for (u32 b = 0; b < NIR_MAXB; b++)
		map[b] = (u16)b;
	if (pre)
	{
		k = nir_blk(f, 0);
		if (f.oflow)
		{
			nb_begin(f);
			return;
		}
		irb t = f.b[0];
		f.b[0] = f.b[k];
		f.b[k] = t;
		map[0] = k;
		map[k] = 0;
	}
	//final succs -> preds in cfg_build order (phi operand order)
	static u16 sc[NIR_MAXB][2];
	for (u32 b = 0; b < f.nb; b++)
	{
		sc[b][0] = sc[b][1] = NIR_NOBLK;
		if (pre && b == 0)
		{
			sc[b][0] = k;
			continue;
		}
		const irb& x = f.b[b];
		if (!x.seq_len)
			continue;
		const irn& n = f.n[f.seq[x.seq_beg + x.seq_len - 1]];
		if (n.op == OP_br)
			sc[b][0] = map[blk_id(n.a[0])];
		else if (n.op == OP_cbr)
		{
			sc[b][0] = map[blk_id(n.a[1])];
			sc[b][1] = map[blk_id(n.a[2])];
		}
	}
	nb_begin(f);
	if (pre)
	{
		nb_at(f, 0);
		for (u32 i = 0; i < s.nent; i++)
			nb_keep(f, s.ent[i]);
		nb_add(f, OP_br, T_NONE, mk_blk(k), 0, 0, 0, NIR_NOGI);
	}
	static opnd lv[NIR_MAXPRED];
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		if (pre && b == 0)
			continue;
		u32 ob = map[b];
		nb_at(f, (u16)b);
		//phis
		u32 np = 0;
		static u16 pr[NIR_MAXPRED];
		for (u32 p = 0; p < f.nb; p++)
			if (sc[p][0] == b || (sc[p][1] == b && sc[p][0] != b))
				pr[np++] = (u16)p;
		for (u32 i = s.phh[ob]; i != NOPHI; i = s.ph[i].nx)
		{
			sphi& x = s.ph[i];
			if (x.gone)
				continue;
			for (u32 j = 0; j < np; j++)
			{
				u32 op = (pre && pr[j] == 0) ? (u32)VENT : (u32)map[pr[j]];
				opnd v = 0;
				for (u32 q = 0; q < x.nops; q++)
					if (s.ppred[x.ofs + q] == op)
						v = s.pval[x.ofs + q];
				if (!v)
				{
					fail(L, "phi w/o a value for a pred");
					return;
				}
				lv[j] = res(s, v);
			}
			f.n[x.id].a[0] = mk_pool(nir_list(f, lv, np));
			nb_keep(f, x.id);
		}
		const irb& xb = f.b[b];
		u32 beg = xb.seq_beg, lim = beg + xb.seq_len;
		bool pl_done = false;
		for (u32 i = beg; i < lim; i++)
		{
			u16 id = f.seq[i];
			irn& n = f.n[id];
			const op_info& o = kOps[n.op];
			if ((o.fl & OF_TERM) && !pl_done)
			{
				for (u32 j = s.plh[ob]; j != NOPHI; j = s.pl[j].nx)
					nb_keep(f, s.pl[j].id);
				pl_done = true;
			}
			for (u32 a = 0; a < o.na; a++)
			{
				if ((o.ak[a] & ~AK_OPT) == AK_LIST && okind(n.a[a]) == K_POOL)
				{
					u32 l = pool_idx(n.a[a]);
					for (u32 j = 0; j < list_len(f, l); j++)
						f.pool[l + 1 + j] = rw(s, list_at(f, l, j), map);
				}
				else
					n.a[a] = rw(s, n.a[a], map);
			}
			nb_keep(f, id);
		}
		if (!pl_done)
			for (u32 j = s.plh[ob]; j != NOPHI; j = s.pl[j].nx)
				nb_keep(f, s.pl[j].id);
	}
}

void ssa_end(lctx& L)
{
	if (L.p.slotmode)
		return;
	ssa_st& s = st(L);
	catch_up(L);
	finish_g(L, s.curg);
	for (u32 b = 0; b < L.f.nb && !L.f.oflow; b++)
		seal(L, b);
	if (L.f.oflow)
		return;
	//phis made trivial by later removals
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 p = 0; p < s.nph; p++)
			if (!s.ph[p].gone)
			{
				try_trivial(s, (u16)p);
				chg |= s.ph[p].gone != 0;
			}
	}
	rebuild(L);
	L.ssa_props |= P_SSA;
}

//---- fp ----
void ssa_flush_slot(lctx& L, u32 sl)
{
	if (L.p.slotmode || sl >= NS)
		return;
	ssa_st& s = st(L);
	catch_up(L);
	u32 b = nb_cur(L.f);
	u64 m = 1ull << (sl & 63);
	if (!(s.stale[b][sl >> 6] & m))
		return;
	s.stale[b][sl >> 6] &= ~m;
	nb_add(L.f, OP_st_slot, (u8)sty(sl), mk_slot(sl), res(s, cur(s, b)[sl]), 0, 0, L.gi);
}
