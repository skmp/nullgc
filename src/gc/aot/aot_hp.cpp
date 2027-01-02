//host pointers over blocks and loops (P_share's second half , docs/dynarec/AOT-STAGES.md stage 5) , M . a32_mem has one for the
//accesses off one value in a block ; here :
//  loops    off a value that changes by the same step every time around : the pointer steps along (hpadd) . 64 kb at most and an
//           access every time around : up , past the top of the window comes the guard first (gmem.h) , a fault that has the
//           address . down , past the start of ram comes the context : AA_PTR_DOWN . further , or w/o an access : AA_PTR_SEGMENT
//  blocks   the pointer an access made , for the blocks it dominates
//an access keeps its row , its ea is hpea of the pointer (+ a distance) : a32_mem takes the pointer from it , whatever else
//reads it gets the address back . --fp fast , as a32_mem's
#include "aot_share.h"
#include "gc/jit/ssa.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32_enc.h"
#include "gc/mem/gmem.h"

#define HP_MAXA 8192
#define HP_STEP 0x10000//the guard
#define HP_FAR 4095//what the rows reach : words and bytes , halfwords , s and d registers (a32_opt_mem.cpp)
#define HP_HALF 257
#define HP_FLT 1016
#define HP_PTR 2//insns of a pointer (bic sub)

struct hp_acc
{
	opnd root;
	s32 k;
	u16 id, b;
	u8 cl;//0 words and bytes , 1 halfwords , 2 floats
	u8 ptr;//insns of a pointer of its own : one more for a byte or halfword
	bool done;
};
static hp_acc ac[HP_MAXA];
static u32 na;

//the pointer lies at lo , all of the group's others above it
struct hp_rng
{
	s32 lo, hi[3];
	s32 f;//a float's place , they are words apart from the pointer
	bool flt;
};
static bool join(hp_rng& r, const hp_acc& a, bool first)
{
	hp_rng t = r;
	if (first)
	{
		t.lo = a.k;
		t.hi[0] = t.hi[1] = t.hi[2] = -0x7FFFFFFF;
		t.flt = false;
	}
	t.lo = a.k < t.lo ? a.k : t.lo;
	t.hi[a.cl] = a.k > t.hi[a.cl] ? a.k : t.hi[a.cl];
	if (a.cl == 2)
	{
		t.f = t.flt ? t.f : a.k;
		t.flt = true;
		if ((a.k - t.f) & 3)
			return false;
	}
	if ((s64)t.hi[0] - t.lo > HP_FAR || (s64)t.hi[1] - t.lo > HP_HALF || (s64)t.hi[2] - t.lo > HP_FLT || (t.flt && ((t.lo - t.f) & 3)))
		return false;
	r = t;
	return true;
}
static opnd ptr(nfn& f, opnd ea, u32 at)
{
	return mk_val(sh_node(f, OP_hptr, T_PTR, ea, 0, 0, at), 0);
}
//access a goes through h
static void through(nfn& f, hp_acc& a, opnd h, s32 lo)
{
	const opnd e = mk_val(sh_node(f, OP_hpea, T_I32, h, 0, 0, a.id), 0);
	f.n[a.id].a[0] = sh_sum(f, e, (u32)(a.k - lo), a.id);
	a.done = true;
}
//root (sh_ind) as it is at h's head
static opnd at_head(nfn& f, opnd o, u32 h, u32 at)
{
	const irn n = f.n[val_id(o)];
	u32 k, s;
	if (n.op == OP_phi)
		return o;
	const u32 i = sh_out(f, n.a[1], h) && sh_ind(f, sh_root(f, n.a[0], &k), h, &s) ? 0 : 1;
	const opnd r = sh_root(f, n.a[i], &k);
	return mk_val(sh_node(f, OP_add, T_I32, sh_r(n.a[i ^ 1]), sh_sum(f, at_head(f, r, h, at), k, at), 0, at), 0);
}

static u32 via[NIR_MAXN], via_st;//== via_st : the access's address isn't asked for , it gets the pointer
//a loop's guest register that is only counted along (its accesses go through the pointer that steps w/ it) : out of the pointer
//where somebody asks . phi v , p the pointer , first and p0 as they come in
static bool alone(const nfn& f, u32 h, opnd v)
{
	const u32 a = f.aux[val_id(v)], s = a & ~SSA_PHI_HOME;
	if (f.n[val_id(v)].op != OP_phi || !(a & SSA_PHI_HOME) || s >= S_GPR + 32 || sh.w[sh.back[h]] < 4 * sh.w[sh.pre[h]])
		return false;
	//(what is made of it too , behind it)
	u32 k;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && sh_in(b, h); i++)
		{
			const irn& n = f.n[f.seq[i]];
			if (sh.rep[f.seq[i]] || n.op == OP_st_slot || n.op == OP_rmk || mk_val(f.seq[i], 0) == v)
				continue;
			for (u32 q = 0; n.op == OP_phi && q < list_len(f, pool_idx(n.a[0])); q++)
				if (sh_root(f, list_at(f, pool_idx(n.a[0]), q), &k) == v)
					return false;
			for (u32 q = 0; q < kOps[n.op].na && n.op != OP_phi; q++)
				if ((q || via[f.seq[i]] != via_st) && okind(n.a[q]) == K_VAL && sh_root(f, n.a[q], &k) == v && sh_root(f, mk_val(f.seq[i], 0), &k) != v)
					return false;
		}
	return true;
}
static void along(nfn& f, u32 h, opnd v, opnd p, opnd first, opnd p0)
{
	const u32 s = f.aux[val_id(v)] & ~SSA_PHI_HOME;
	u32 at = blk_beg(f, h);
	while (f.n[f.seq[at]].op == OP_phi)
		at++;
	const opnd key = mk_val(sh_node(f, OP_hpkey, T_I32, first, p0, 0, sh_term(f, sh.pre[h])), 0);
	//(in front of what went there before it , that is made of v)
	at = f.seq[at];
	const u16 was = sh.ins[at];
	sh.ins[at] = 0;
	const opnd x = mk_val(sh_node(f, OP_hpval, T_I32, key, p, 0, at), 0);
	const u32 st = sh_node(f, OP_st_slot, T_I32, mk_slot(s), x, 0, at);
	sh.nxt[st] = was;
	sh.rep[val_id(v)] = x;
	sh.chg = true;
	sh_n.hkey++;
}

//times around that loop h says itself : a phi from a constant , by a constant , compared w/ one . 0 : it doesn't
u32 sh_times(nfn& f, u32 h)
{
	u32 most = 0;
	for (u32 i = blk_beg(f, h); f.n[f.seq[i]].op == OP_phi; i++)
	{
		const opnd v = mk_val(f.seq[i], 0);
		u32 step, k, c0, c1;
		if (!sh_ind(f, v, h, &step) || !sh_k(f, sh_first(f, v, h), &c0))
			continue;
		for (u32 r = 0; r < f.nrpo; r++)
			for (u32 b = f.rpo[r], j = blk_beg(f, b); sh_in(b, h) && j < blk_lim(f, b); j++)
				if (const irn& n = f.n[f.seq[j]]; (n.op == OP_cmp4s || n.op == OP_cmp4u || n.op == OP_cmpeq) && okind(n.a[0]) == K_VAL && sh_root(f, n.a[0], &k) == v && sh_k(f, n.a[1], &c1))
					if (const s32 t = (s32)(c1 - c0 - k) / (s32)step + 1; t > 0)
					{
						if (t < 8)
							return (u32)t;
						most = most && most < (u32)t ? most : (u32)t;
					}
	}
	return most;
}
//(what sh.w takes)
u32 sh_trips(nfn& f, u32 h)
{
	const u32 n = sh_times(f, h);
	return n && n < 8 ? n : 8;
}
static void steps(nfn& f, u32 h)
{
	opnd al[4][4];
	u32 nal = 0;
	static u32 seen[NIR_MAXB], st;
	const u32 as = aot_cur.p->cfg->assume;
	const u32 tr = sh_trips(f, h);
	for (u32 i = 0; i < na && !f.oflow; i++)
	{
		u32 step;
		if (ac[i].done || !sh_in(ac[i].b, h) || !sh_ind(f, ac[i].root, h, &step))
			continue;
		bool dup = false;
		for (u32 j = 0; j < i && !dup; j++)
			dup = !ac[j].done && ac[j].root == ac[i].root && sh_in(ac[j].b, h);
		if (dup)
			continue;
		//what saves : a pointer in every block that has one
		static u16 in[HP_MAXA];
		u32 n = 0;
		u64 win = 0;
		bool each = false;
		hp_rng r;
		st++;
		for (u32 j = i; j < na; j++)
		{
			const hp_acc& a = ac[j];
			if (a.done || a.root != ac[i].root || !sh_in(a.b, h) || !join(r, a, !n))
				continue;
			in[n++] = (u16)j;
			via[a.id] = via_st + 1;
			each |= cfg_dom(f, a.b, sh.back[h]);
			win += seen[a.b] != st ? a.ptr * (u64)sh.w[a.b] : 0;
			seen[a.b] = st;
		}
		//what it takes , 0 : nothing
		const bool down = step >> 31;
		const u32 need = !each || (down ? 0 - step : step) > HP_STEP ? (u32)AA_PTR_SEGMENT : !down              ? 0u
		                                                                                     : as & AA_PTR_DOWN ? (u32)AA_PTR_DOWN
		                                                                                                        : (u32)AA_PTR_SEGMENT;
		//(the pointer's step and register , or in the place of the guest's)
		const u64 pre = (HP_PTR + 1) * (u64)sh.w[sh.pre[h]];
		via_st++;
		const bool ok = win > sh.w[sh.back[h]] + sh.w[h] + pre || (win * tr > (pre + 2 * (u64)sh.w[sh.pre[h]]) * 8 && alone(f, h, ac[i].root));
		via_st++;
		if (!ok || (need & ~as))
		{
			sh_n.seg += ok;
			continue;
		}
		aot_cur.assumed |= need;
		const opnd root = ac[i].root;
		const u32 at = sh_term(f, sh.pre[h]), hd = sh_body(f, h);
		u32 p;
		const opnd first = sh_first(f, root, h), p0 = ptr(f, sh_sum(f, first, (u32)r.lo, at), at);
		const opnd q = sh_phi(f, T_PTR, p0, h, &p);
		//(statements : an argument list's order is the compiler's)
		const u32 te = sh_term(f, sh.back[h]);
		const opnd by = sh_kop(f, step);
		sh_phi_back(f, p, h, mk_val(sh_node(f, OP_hpadd, T_PTR, q, by, 0, te), 0));
		sh_node(f, OP_rmk, T_PTR, q, ptr(f, sh_sum(f, at_head(f, root, h, hd), (u32)r.lo, hd), hd), 0, hd);
		for (u32 j = 0; j < n && !f.oflow; j++)
			through(f, ac[in[j]], q, r.lo);
		sh_n.hstep++;
		sh_n.hdown += down;
		if (nal < 4 && (!nal || al[nal - 1][0] != root))
		{
			const opnd x[4] = { root, q, first, p0 };
			memcpy(al[nal++], x, sizeof(x));
		}
	}
	for (u32 i = 0; i < nal && !f.oflow; i++)
		if (!sh.rep[val_id(al[i][0])] && alone(f, h, al[i][0]))
			along(f, h, al[i][0], al[i][1], al[i][2], al[i][3]);
}

//values other blocks want for something else than an address of an access
static u8 oth[NIR_MAXN];
static void others(const nfn& f)
{
	static u16 us[NIR_MAXN], ea[NIR_MAXN];
	memset(us, 0, f.nn * sizeof(us[0]));
	memset(ea, 0, f.nn * sizeof(ea[0]));
	memset(oth, 0, f.nn);
	auto each = [&](auto fn) {
		for (u32 b = 0; b < f.nb; b++)
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				const irn& n = f.n[f.seq[i]];
				for (u32 k = 0; k < 3; k++)
					if (okind(n.a[k]) == K_VAL)
						fn(f.seq[i], b, k, val_id(n.a[k]));
				for (u32 j = 0; n.op == OP_phi && j < list_len(f, pool_idx(n.a[0])); j++)
					if (okind(list_at(f, pool_idx(n.a[0]), j)) == K_VAL)
						fn(f.seq[i], (u32)NIR_NOBLK, 0u, val_id(list_at(f, pool_idx(n.a[0]), j)));
			}
	};
	each([&](u32 id, u32 b, u32 k, u32 v) {
		u32 by;
		bool st;
		us[v]++;
		ea[v] += !k && sh_acc(f.n[id].op, &by, &st);
	});
	each([&](u32 id, u32 b, u32 k, u32 v) {
		u32 by, c;
		bool st;
		const bool at = (!k && sh_acc(f.n[id].op, &by, &st)) || (f.n[id].op == OP_add && k < 2 && us[id] == ea[id] && sh_k(f, f.n[id].a[k ^ 1], &c));
		oth[v] |= b != sh.blk[v] && !at;
	});
}

//the runs of calls on the ways from block a to b (not a's own before it)
static u8 calls[NIR_MAXB];
static u32 vis[NIR_MAXB], vst;
static u64 over(const nfn& f, u32 a, u32 b)
{
	static u16 q[NIR_MAXB];
	u32 n = 0;
	u64 c = 0;
	if (vis[b] != vst)
		q[n++] = (u16)b;
	vis[b] = vst;
	while (n)
	{
		const u32 x = q[--n];
		c += calls[x] ? sh.w[x] : 0;
		for (u32 i = 0; i < f.b[x].npred && x != a; i++)
		{
			const u32 p = f.pred[f.b[x].pred_ofs + i];
			if (vis[p] == vst || f.rpoi[p] == NIR_NOBLK)
				continue;
			vis[p] = vst;
			q[n++] = (u16)p;
		}
	}
	return c;
}
static void blocks(nfn& f)
{
	static u32 seen[NIR_MAXB], st;
	others(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		calls[b] = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			calls[b] |= f.n[f.seq[i]].op == OP_call || f.n[f.seq[i]].op == OP_call_ind || f.n[f.seq[i]].op == OP_interp;
	}
	for (u32 i = 0; i < na && !f.oflow; i++)
	{
		if (ac[i].done)
			continue;
		//(in the rpo : the first one)
		static u16 in[HP_MAXA];
		u32 n = 0;
		//(it goes over in the place of its root , or besides)
		const bool two = oth[val_id(ac[i].root)];
		u64 win = 0, cost = two ? 2 * (u64)sh.w[ac[i].b] : 0;
		hp_rng r;
		st++;
		vst++;
		seen[ac[i].b] = st;
		for (u32 j = i; j < na; j++)
		{
			const hp_acc& a = ac[j];
			if (a.done || a.root != ac[i].root || !cfg_dom(f, ac[i].b, a.b) || !join(r, a, !n))
				continue;
			in[n++] = (u16)j;
			if (seen[a.b] == st)
				continue;
			seen[a.b] = st;
			win += a.ptr * (u64)sh.w[a.b];
			cost += two ? over(f, ac[i].b, a.b) : 0;
		}
		if (win <= cost)
			continue;
		const opnd h = ptr(f, sh_sum(f, ac[i].root, (u32)r.lo, ac[i].id), ac[i].id);
		for (u32 j = 0; j < n && !f.oflow; j++)
			through(f, ac[in[j]], h, r.lo);
		sh_n.hblk++;
	}
}

void hp_values(nfn& f)
{
	na = 0;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && na < HP_MAXA; i++)
		{
			const u32 id = f.seq[i], gi = f.gidx[id];
			u32 by, k;
			bool st;
			if (!sh_acc(f.n[id].op, &by, &st) || gi >= f.ng || hint_has(f.g[gi].gpc, HINT_SLOWMEM))
				continue;
			const u32 c = sh_cls(f, id);
			const opnd root = sh_root(f, f.n[id].a[0], &k);
			if (c == AMC_MMIO || c == AMC_GPIPE || !root)
				continue;
			const u32 t = f.n[id].ty;
			const bool fl = t == T_F32 || t == T_F64 || t == T_V2F32 || f.n[id].op == OP_fmst || by == 8;
			const u8 cl = fl ? 2 : by == 2;
			ac[na++] = { root, (s32)k, (u16)id, (u16)b, cl, (u8)(HP_PTR + (!fl && by < 4)), false };
		}
	//inner loops first
	for (u32 r = f.nrpo; r-- > 0 && !f.oflow;)
		if (sh.lh[f.rpo[r]] == f.rpo[r] && sh.pre[f.rpo[r]] != SH_NOL && sh.back[f.rpo[r]] != SH_NOL)
			steps(f, f.rpo[r]);
	blocks(f);
}

//---- rows ----
//the window's 2 gb , ram's segment at 0 : 0x8 is there , 0xC / 0xE in the high half (rt_fault.cpp hp_ea)
void ev_hptr(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)a[0] & 0x7FFFFFFF;
}
//(out of the window it is no address any more , as there)
void ev_hpadd(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)(a[0] + a[1]);
}
void ev_hpea(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)a[0] | ((u32)a[0] & 0x40000000) << 1;
}
void ev_hpkey(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)(a[0] - a[1]);
}
void ev_hpval(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)(a[0] + a[1]);
}
static bool sel_hptr(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_a32_hptr, T_PTR, s_reg(S, n.a[0], T_I32), 0, 0, 0)));
	return true;
}
//(r11 less the address in the window : it falls)
static bool sel_hpadd(sctx& S, u32 id, const irn& n)
{
	const u32 k = kval(S, n.a[1], T_I32);
	const opnd b = a32_imm_ok(OP_a32_sub, k) ? n.a[1] : s_const(S, k, T_I32);
	s_def(S, id, 0, vo(s_add(S, OP_a32_sub, T_PTR, s_reg(S, n.a[0], T_PTR), b, 0, 0)));
	return true;
}
static bool sel_hpea(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_a32_hpea, T_I32, s_reg(S, n.a[0], T_PTR), 0, 0, 0)));
	return true;
}
//(the pointer falls)
static bool sel_hpkey(sctx& S, u32 id, const irn& n)
{
	const opnd v = s_reg(S, n.a[0], T_I32), p = s_reg(S, n.a[1], T_PTR);
	s_def(S, id, 0, vo(s_add(S, n.op == OP_hpkey ? OP_a32_add : OP_a32_sub, T_I32, v, p, 0, 0)));
	return true;
}
void a32_sel_hp_reg(sel_reg_fn* reg)
{
	reg(OP_hpkey, sel_hpkey);
	reg(OP_hpval, sel_hpkey);
	reg(OP_hptr, sel_hptr);
	reg(OP_hpadd, sel_hpadd);
	reg(OP_hpea, sel_hpea);
	a32_sel_ahead_reg(reg);
}
bool a32_emit_share(ectx& E, u32 id)
{
	nfn& f = *E.f;
	if (f.n[id].op != OP_a32_hpea)
		return a32_emit_ahead(E, id);
	const u32 r = dreg(f, id);
	a_sub(*E.c, r, A32_BASE, a_reg(hreg_of(f, f.n[id].a[0])));
	//(the window's top bit into the ones above it)
	a_sbfx(*E.c, r, r, 0, E.tmode || gmem_ea_mask() == 0x80000000 ? 31 : 30);
	return true;
}
void a32_emit_share_tail(ectx& E, u32 i)
{
	e_fail(E, "no tail", E.cold[i].id);
}
