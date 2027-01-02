//ra : NRA v2 (ra.h , design sec. 12) . owner : ra module
//the owner's hex-emu NewRegisterAllocator , reshaped : per block , backward , the first sighting of a value is its last
//use , a def frees its register . out of registers : Belady for a backward walk (the occupant whose previous reference
//is furthest back) , the victim is reloaded right before its nearest forward use and that use chain is retargeted to
//the reload (O(uses) , not ReplaceAllUsesWithRange) . reloads are a remat clone , a refill from the context home or a
//fill of the slot the value is stored to once , at its def . fixed / tied registers , clobbers and calls come from the
//rows (hreg.h) , units / banks / classes from the description , so a new host is a table
#include "ra.h"

ra_stats ra_st;

#define RA_NV (NIR_MAXN * 2)//values : node * 2 + result
#if NGC_AOT
typedef u32 ra_ix;
#else
typedef u16 ra_ix;//a value , node * 3 + operand , a node , a position
#endif
#define RA_NO ((ra_ix)~0)
#define RA_NOSLOT 0xFF
#define RA_MAXSLOT 255

struct rstate
{
	nfn* f;
	const hdesc* d;
	u32 b;//block
	u32 pos;//fpos of the node being allocated
	//per value : the pre-pass keeps the fpos of the last reference in head , the walk the use chain (node * 3 + operand)
	ra_ix head[RA_NV];
	ra_ix hst[RA_NV];//first h_stctx of the value in the block (spill to home) , RA_NO none
	u8 slot[RA_NV];//spill slot , RA_NOSLOT never stored
	//per operand : pre-pass the fpos of the previous reference of its value , walk the chain link
	ra_ix lnk[NIR_MAXN * 3];
	//per node
	ra_ix prv[NIR_MAXN], nxt[NIR_MAXN];//the block as a list
	ra_ix fpos[NIR_MAXN];//position before ra (inserted : their anchor's)
	ra_ix ccnt[NIR_MAXN];//calls before it in the block
	ra_ix nwr[NIR_MAXN];//h_ldctx / h_stctx : fpos of the next node that may write the slot (RA_NO none)
	ra_ix blk[NIR_MAXN];
	ra_ix bh[NIR_MAXB], bt[NIR_MAXB];
	//units
	ra_ix occ[HB_MAX][64];
	u16 far[HB_MAX][64];//fpos of the occupant's previous reference
	u64 used[HB_MAX];
	//spill slots : held (stored value whose def isn't reached yet) , lowest def of the past owners in the block
	u8 held[RA_MAXSLOT];
	ra_ix low[RA_MAXSLOT];
	ra_ix wnext[S_SYN_END];
};
static_assert(sizeof(rstate) <= NIR_SCRATCH, "ra state fits the scratch");

static INLINE u32 b_ctz(u64 m)
{
#if defined(__GNUC__)
	return (u32)__builtin_ctzll(m);
#else
	u32 i = 0;
	while (!(m & 1))
	{
		m >>= 1;
		i++;
	}
	return i;
#endif
}
static INLINE u32 b_cnt(u64 m)
{
	u32 n = 0;
	while (m)
	{
		m &= m - 1;
		n++;
	}
	return n;
}
static INLINE u32 vx_of(opnd o)
{
	return val_id(o) * 2 + val_res(o);
}
static INLINE opnd vx_op(u32 vx)
{
	return mk_val(vx >> 1, vx & 1);
}
static INLINE u32 v_ty(const nfn& f, u32 vx)
{
	return res_ty(f.n[vx >> 1], vx & 1);
}
static INLINE u8& v_reg(nfn& f, u32 vx)
{
	return f.hreg[vx >> 1][vx & 1];
}

//---- the block list ----
static void l_link(rstate& S, u32 at, u32 id)
{
	S.fpos[id] = S.fpos[at];
	S.ccnt[id] = S.ccnt[at];
	S.blk[id] = (ra_ix)S.b;
	S.nwr[id] = RA_NO;
	for (u32 i = 0; i < 3; i++)
		S.lnk[id * 3 + i] = RA_NO;
}
static void l_before(rstate& S, u32 at, u32 id)
{
	l_link(S, at, id);
	S.prv[id] = S.prv[at];
	S.nxt[id] = (ra_ix)at;
	if (S.prv[at] != RA_NO)
		S.nxt[S.prv[at]] = (ra_ix)id;
	else
		S.bh[S.b] = (ra_ix)id;
	S.prv[at] = (ra_ix)id;
}
static void l_after(rstate& S, u32 at, u32 id)
{
	l_link(S, at, id);
	S.nxt[id] = S.nxt[at];
	S.prv[id] = (ra_ix)at;
	if (S.nxt[at] != RA_NO)
		S.prv[S.nxt[at]] = (ra_ix)id;
	else
		S.bt[S.b] = (ra_ix)id;
	S.nxt[at] = (ra_ix)id;
}
static u16 r_node(rstate& S, u16 op, u32 ty, opnd a0, opnd a1, u32 aux, u32 gi)
{
	u16 id = nir_node(*S.f, op, (u8)ty, a0, a1, 0, aux, (u16)gi);
	if (S.f->oflow)
		return id;
	S.f->n[id].fl |= NF_RA;
	for (u32 r = 0; r < 2; r++)
	{
		S.head[id * 2 + r] = S.hst[id * 2 + r] = RA_NO;
		S.slot[id * 2 + r] = RA_NOSLOT;
	}
	return id;
}

//---- units ----
static void r_take(rstate& S, u32 vx, u32 h)
{
	const hdesc& d = *S.d;
	u32 b = hr_bank(d, h);
	u64 m = hr_units(d, h);
	S.used[b] |= m;
	while (m)
	{
		S.occ[b][b_ctz(m)] = (ra_ix)vx;
		m &= m - 1;
	}
}
static void r_free(rstate& S, u32 h)
{
	const hdesc& d = *S.d;
	S.used[hr_bank(d, h)] &= ~hr_units(d, h);
}
static void r_far(rstate& S, u32 h, u32 fp)
{
	const hdesc& d = *S.d;
	u32 b = hr_bank(d, h);
	u64 m = hr_units(d, h);
	while (m)
	{
		S.far[b][b_ctz(m)] = (u16)fp;
		m &= m - 1;
	}
}
static void lk_add(const hdesc& d, u64* lk, u32 h)
{
	lk[hr_bank(d, h)] |= hr_units(d, h);
}

//---- reload kinds ----
static bool v_remat(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	if (!is_hop(n.op) || !(hopi(n.op).hf & HF_REMAT))
		return false;
	for (u32 i = 0; i < 3; i++)
		if (okind(n.a[i]) == K_VAL)
			return false;
	return true;
}
//the slot vx can be refilled from before node at (RA_NO : none) : the slot it was loaded from , unchanged since , or
//the slot it was stored to before the walk's position , unchanged since
static u32 v_home(rstate& S, u32 vx, u32 at)
{
	const nfn& f = *S.f;
	u32 id = vx >> 1;
	const irn& n = f.n[id];
	if (n.op == OP_h_ldctx && !(n.fl & NF_RA) && S.fpos[at] <= S.nwr[id])
		return slot_of(n.a[0]);
	u32 st = S.hst[vx];
	if (st == RA_NO || S.fpos[st] >= S.pos || S.fpos[at] > S.nwr[st])
		return RA_NO;
	//(h_stctx's type is its value's , the refill reads back the bits it wrote)
	return slot_of(f.n[st].a[0]);
}
//rows that may write guest state in the context besides h_stctx : calls (helpers , the interpreter) and target rows
//w/ side effects (x64 setm / stb write cr bytes) ; not the synthetic names (the frame)
bool ra_gwrite(u32 op)
{
	u32 fl = kOps[op].fl;
	if (fl & OF_CALL)
		return true;
	return (fl & OF_SIDE) && !(hopi(op).hf & HF_MEM) && op != OP_h_gblk && op != OP_h_gchg && op != OP_h_spill && op != OP_h_stctx && op != OP_h_pinwr;
}

//rows w/o side effects that can go when their value has no use left
static bool v_drop(const nfn& f, u32 id)
{
	return v_remat(f, id) || f.n[id].op == OP_h_ldctx;
}

//retarget the uses chained on vx (all after the walk) to node r
static void chain_to(rstate& S, u32 vx, u32 r)
{
	nfn& f = *S.f;
	u32 k = S.head[vx];
	while (k != RA_NO)
	{
		opnd& o = f.n[k / 3].a[k % 3];
		o = mk_val(r, 0) | (o & (OV_KILL | OV_WEAK));
		k = S.lnk[k];
	}
	S.head[r * 2] = S.head[vx];
	S.head[vx] = RA_NO;
}

static u32 s_alloc(rstate& S, u32 vx, u32 at)
{
	if (S.slot[vx] != RA_NOSLOT)
		return S.slot[vx];
	nfn& f = *S.f;
	u32 n = S.d->nspill < RA_MAXSLOT ? S.d->nspill : RA_MAXSLOT;
	for (u32 k = 0; k < n; k++)
		if (k >= f.nspill || (!S.held[k] && S.fpos[at] < S.low[k]))
		{
			if (k >= f.nspill)
				S.low[k] = RA_NO;
			S.held[k] = 1;
			S.slot[vx] = (u8)k;
			if (k + 1 > f.nspill)
				f.nspill = (u16)(k + 1);
			return k;
		}
	nir_fail(f, "ra: out of spill slots");
	return 0;
}

//vx gives up its register here (walking back) : reloaded before its nearest forward use , that chain moves there
static void ev(rstate& S, u32 vx)
{
	nfn& f = *S.f;
	u32 h = v_reg(f, vx);
	r_free(S, h);
	v_reg(f, vx) = HR_NONE;
	u32 k = S.head[vx];
	verify(k != RA_NO);
	u32 at = k / 3, id = vx >> 1;
	u32 ty = v_ty(f, vx);
	u32 hs = v_home(S, vx, at);
	u16 r;
	if (v_remat(f, id))
	{
		const irn n = f.n[id];
		r = r_node(S, n.op, n.ty, n.a[0], n.a[1], f.aux[id], f.gidx[at]);
		ra_st.remats++;
	}
	else if (hs != RA_NO)
	{
		r = r_node(S, OP_h_ldctx, ty, mk_slot(hs), 0, vx_op(vx), f.gidx[at]);
		ra_st.homes++;
	}
	else
	{
		if (ty == T_V2F64)
		{
			nir_fail(f, "ra: a 16 byte value to spill");
			return;
		}
		u32 sl = s_alloc(S, vx, at);
		if (f.fail)
			return;
		r = r_node(S, OP_h_fill, ty, mk_imm((s32)sl), 0, vx_op(vx), f.gidx[at]);
		ra_st.fills++;
	}
	if (f.oflow)
		return;
	l_before(S, at, r);
	f.hreg[r][0] = (u8)h;
	chain_to(S, vx, r);
}

//Belady w/ a cost bias : the occupant whose previous reference is furthest back , cheap reloads (remat , home) and
//values already stored first
static s32 v_cost(rstate& S, u32 vx, u32 b, u32 u)
{
	s32 s = (s32)S.far[b][u] * 4;
	u32 at = S.head[vx] / 3;
	if (v_remat(*S.f, vx >> 1) || v_home(S, vx, at) != RA_NO)
		s -= 12;
	else if (S.slot[vx] != RA_NOSLOT)
		s -= 6;
	return s;
}

//a register of class c not in av : free ones first (hint , then callee saved for values that live across a call ,
//caller saved for the rest) , else the cheapest victim's (evicted) . HR_NONE if every one is in av
static u32 pick(rstate& S, u32 c, const u64* av, u32 hint, bool cross)
{
	const hdesc& d = *S.d;
	const hclass& C = d.cls[c];
	const u32 nr = C.few ? C.few : C.nregs;
	u32 b = C.bank;
	u64 al = d.bank[b].alloc, ce = d.bank[b].callee;
	u64 busy = S.used[b] | av[b];
	if (hint != HR_NONE && hr_cls(hint) == c)
	{
		u64 m = hr_units(d, hint);
		if (!(m & ~al) && !(m & busy) && (!cross || !(m & ~ce)))
			return hint;
	}
	u32 best = HR_NONE, bq = 9;
	u64 low = nr * C.units >= d.bank[b].nunits ? d.bank[b].low : 0;
	for (u32 k = 0; k < nr; k++)
	{
		u32 h = mk_hr(c, k);
		u64 m = hr_units(d, h);
		if ((m & ~al) || (m & busy))
			continue;
		u32 q = (((m & ce) != 0) == cross ? 0 : 2) + ((m & low) != 0);
		if (q < bq)
		{
			bq = q;
			best = h;
		}
	}
	if (best != HR_NONE)
		return best;
	s32 bs = 0x7FFFFFFF;
	for (u32 k = 0; k < nr; k++)
	{
		u32 h = mk_hr(c, k);
		u64 m = hr_units(d, h);
		if ((m & ~al) || (m & av[b]))
			continue;
		s32 s = -0x7FFFFFFF;
		u64 o = m & S.used[b];
		while (o)
		{
			u32 u = b_ctz(o);
			s32 x = v_cost(S, S.occ[b][u], b, u);
			if (x > s)
				s = x;
			o &= o - 1;
		}
		if (s < bs)
		{
			bs = s;
			best = h;
		}
	}
	if (best == HR_NONE)
		return HR_NONE;
	u64 m = hr_units(d, best);
	while ((m & S.used[b]) && !S.f->fail && !S.f->oflow)
		ev(S, S.occ[b][b_ctz(m & S.used[b])]);
	return best;
}

//evicts every occupant of the units m of bank b but the values of node id , unlocks them
static void ev_units(rstate& S, u32 b, u64 m, u32 id, u64* lk)
{
	nfn& f = *S.f;
	m &= S.used[b];
	while (m && !f.fail && !f.oflow)
	{
		u32 u = b_ctz(m);
		u32 w = S.occ[b][u];
		if ((w >> 1) == id)
			m &= ~(1ull << u);
		else
		{
			u64 wm = hr_units(*S.d, v_reg(f, w));
			lk[b] &= ~wm;
			ev(S, w);
			m &= ~wm & S.used[b];
		}
	}
}

//is a pin's register R (pins.h) read or written from def's result on up to node id ? a tied operand of the pin's next value
//that ends at id can't be in it then : P_pins saw it go on , what follows is loaded from its slot since
static bool pin_used(const rstate& S, u32 def, u32 id, u32 R)
{
	const nfn& f = *S.f;
	for (u32 x = S.prv[id]; x != RA_NO; x = S.prv[x])
	{
		const irn& n = f.n[x];
		//(def's own tied operand is moved there before it reads the others)
		const hcon& r0 = hopi(n.op).r[0];
		for (u32 k = 0; k < 3; k++)
			if ((x != def || (r0.k == HK_TIED && r0.reg != k)) && okind(n.a[k]) == K_VAL && (f.n[val_id(n.a[k])].fl & (val_res(n.a[k]) ? NF_PIN1 : NF_PIN0)) && f.hreg[val_id(n.a[k])][val_res(n.a[k])] == R)
				return true;
		if (x == def)
			break;
		//(a caller saved one is gone after a call . no tied row has a class of those pins today)
		if ((hopi(n.op).hf & HF_CALL) && (hr_units(*S.d, R) & ~S.d->bank[hr_bank(*S.d, R)].callee))
			return true;
		if ((n.op == OP_h_pinrd || n.op == OP_h_pinwr) && f.aux[x] == R)
			return true;
		if (f.smap[x] != NIR_NOSMAP)
			for (u32 j = 0; j < f.pool[f.smap[x]] && sm_kind(f.pool[f.smap[x] + 1 + j]) != SMK_CMP; j++)
				if ((sm_loc(f.pool[f.smap[x] + 1 + j]) & 0xFF) == R)
					return true;
	}
	return false;
}

//the register hint of a value first seen (its last use) at node id
static u32 v_hint(rstate& S, u32 id, u32 vx)
{
	const nfn& f = *S.f;
	if (f.n[id].op == OP_h_copy && f.hreg[id][0] != HR_NONE)
		return f.hreg[id][0];
	const hcon& r = hopi(f.n[vx >> 1].op).r[vx & 1];
	if (r.k == HK_FIX)
		return mk_hr(r.cls, r.reg);
	return HR_NONE;
}
//a call between vx's def and node id
static bool v_cross(rstate& S, u32 id, u32 vx)
{
	u32 dn = vx >> 1;
	u32 dc = (hopi(S.f->n[dn].op).hf & HF_CALL) ? 1 : 0;
	return S.ccnt[id] > S.ccnt[dn] + dc;
}

//the slot the value of operand o is next stored to after node id (RA_NO none) , for state maps
static u32 sm_home(rstate& S, u32 id, opnd o)
{
	const nfn& f = *S.f;
	u32 vx = vx_of(o);
	if ((f.n[vx >> 1].fl & NF_RA) && okind(f.aux[vx >> 1]) == K_VAL)
		vx = vx_of(f.aux[vx >> 1]);
	for (u32 k = S.nxt[id]; k != RA_NO; k = S.nxt[k])
	{
		const irn& n = f.n[k];
		if (n.op == OP_h_stctx && okind(n.a[1]) == K_VAL)
		{
			u32 w = vx_of(n.a[1]);
			if (w == vx || ((f.n[w >> 1].fl & NF_RA) && f.aux[w >> 1] == vx_op(vx)))
				return slot_of(n.a[0]);
		}
	}
	return RA_NO;
}

//---- one node , walking back ----
static void ra_node(rstate& S, u32 id)
{
	nfn& f = *S.f;
	const hdesc& d = *S.d;
	irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	const hop_info& h = hopi(n.op);
	S.pos = S.fpos[id];
	u64 lk[HB_MAX] = { 0, 0, 0, 0 }, clob[HB_MAX] = { 0, 0, 0, 0 }, ru[HB_MAX] = { 0, 0, 0, 0 };
	for (u32 b = 0; b < d.nbank; b++)
		clob[b] = hop_clob(d, n.op, b);
	//operands live after the node (already have a register) are locked
	u32 nweak = 0;
	for (u32 i = 0; i < o.na; i++)
	{
		opnd a = n.a[i];
		if (okind(a) == K_HREG && (hr_units(d, opay(a) & 0xFF) & d.bank[hr_bank(d, opay(a) & 0xFF)].alloc))
		{
			nir_fail(f, "ra: %s names an allocatable register", op_name(n.op));
			return;
		}
		if (okind(a) != K_VAL)
			continue;
		u32 vx = vx_of(a);
		if (h.a[i].k == HK_NONE || hd_cls(d, v_ty(f, vx)) == HC_NONE)
		{
			nir_fail(f, "ra: %s operand %u is a value w/o a register", op_name(n.op), i);
			return;
		}
		if (h.a[i].k == HK_FIX && h.a[i].cls != hd_cls(d, v_ty(f, vx)))
		{
			nir_fail(f, "ra: %s operand %u in a fixed register of another class", op_name(n.op), i);
			return;
		}
		if (a & OV_WEAK)
			nweak++;
		if (v_reg(f, vx) != HR_NONE)
			lk_add(d, lk, v_reg(f, vx));
	}
	//results : the register their uses got , or a fixed / free one , copied after the def when the row wants another
	bool drop = false;
	u32 cpd = 0;//results copied after the def
	for (u32 r = 0; r < o.nr; r++)
	{
		u32 vx = id * 2 + r;
		u32 c = hd_cls(d, v_ty(f, vx));
		if (c == HC_NONE)
			continue;
		u32 R = v_reg(f, vx), F = HR_NONE;
		u64 no[HB_MAX] = { clob[0], clob[1], clob[2], clob[3] };
		if (h.r[r].k == HK_FIX)
		{
			F = mk_hr(h.r[r].cls, h.r[r].reg);
			if (h.r[r].cls != c)
			{
				nir_fail(f, "ra: %s result %u in a fixed register of another class", op_name(n.op), r);
				return;
			}
		}
		else if (h.r[r].k == HK_TIED)
			for (u32 j = 0; j < o.na; j++)
				if (j != h.r[r].reg && h.a[j].k == HK_FIX && okind(n.a[j]) == K_VAL)
					lk_add(d, no, mk_hr(h.a[j].cls, h.a[j].reg));
		if (R != HR_NONE && (F != HR_NONE ? R != F : (hr_units(d, R) & no[hr_bank(d, R)]) != 0))
		{
			u16 cp = r_node(S, OP_h_copy, v_ty(f, vx), vx_op(vx) | OV_KILL, 0, vx_op(vx), f.gidx[id]);
			if (f.oflow)
				return;
			l_after(S, id, cp);
			f.hreg[cp][0] = (u8)R;
			chain_to(S, vx, cp);
			r_free(S, R);
			v_reg(f, vx) = HR_NONE;
			R = HR_NONE;
			cpd |= 1u << r;
			ra_st.copies++;
		}
		if (R == HR_NONE)
		{
			if (o.nr == 1 && !cpd && S.slot[vx] == RA_NOSLOT && v_drop(f, id))
			{
				drop = true;
				continue;
			}
			if (F != HR_NONE)
				R = F;
			else
			{
				u64 av[HB_MAX];
				for (u32 b = 0; b < HB_MAX; b++)
					av[b] = lk[b] | no[b] | ru[b];
				R = pick(S, c, av, HR_NONE, false);
				if (R == HR_NONE)
				{
					nir_fail(f, "ra: no %s register for %s", d.cls[c].name, op_name(n.op));
					return;
				}
			}
			v_reg(f, vx) = (u8)R;
		}
		lk_add(d, ru, R);
	}
	if (f.fail || f.oflow)
		return;
	//what the node writes : results and clobbers . values living through it there move out
	for (u32 b = 0; b < d.nbank; b++)
		ev_units(S, b, ru[b] | clob[b], id, lk);
	if (f.fail || f.oflow)
		return;
	//the def : its register is free from here back , the store of a value reloaded from a slot right after it
	for (u32 r = 0; r < o.nr; r++)
	{
		u32 vx = id * 2 + r;
		u32 R = v_reg(f, vx);
		if (R == HR_NONE)
			continue;
		u32 b = hr_bank(d, R);
		if (S.used[b] & hr_units(d, R))
			r_free(S, R);
		if (S.slot[vx] != RA_NOSLOT)
		{
			u32 sl = S.slot[vx];
			//the last use unless uses (or a copy after the def) follow
			bool last = S.head[vx] == RA_NO && !(cpd & (1u << r));
			u16 sp = r_node(S, OP_h_spill, v_ty(f, vx), mk_imm((s32)sl), vx_op(vx) | (last ? OV_KILL : 0), 0, f.gidx[id]);
			if (f.oflow)
				return;
			l_after(S, id, sp);
			S.held[sl] = 0;
			if (S.fpos[id] < S.low[sl])
				S.low[sl] = S.fpos[id];
			ra_st.spills++;
		}
	}
	if (drop)
	{
		n.fl |= NF_DEAD;
		ra_st.drops++;
		//a load : the node that follows it , for the validator (its refills read the slot as it was here)
		if (n.op == OP_h_ldctx)
		{
			u32 x = S.nxt[id];
			while (x != RA_NO && (f.n[x].fl & NF_DEAD))
				x = S.nxt[x];
			f.aux[id] = x != RA_NO ? mk_val(x, 0) : 0;
		}
		return;
	}
	//operands : fixed and tied ones claim their register , then fixed , tied , the rest . a value already in another
	//register is copied into it right before the node (the copy is allocated next)
	u32 want[3] = { HR_NONE, HR_NONE, HR_NONE };
	for (u32 i = 0; i < o.na; i++)
		if (okind(n.a[i]) == K_VAL && h.a[i].k == HK_FIX)
			want[i] = mk_hr(h.a[i].cls, h.a[i].reg);
	for (u32 r = 0; r < o.nr; r++)
		if (h.r[r].k == HK_TIED && okind(n.a[h.r[r].reg]) == K_VAL && f.hreg[id][r] != HR_NONE)
		{
			u32 k = h.r[r].reg;
			if (want[k] != HR_NONE && want[k] != f.hreg[id][r])
			{
				nir_fail(f, "ra: %s operand %u is tied and fixed", op_name(n.op), k);
				return;
			}
			want[k] = f.hreg[id][r];
		}
	u64 cl[HB_MAX] = { 0, 0, 0, 0 };
	for (u32 i = 0; i < o.na; i++)
		if (want[i] != HR_NONE)
		{
			u32 b = hr_bank(d, want[i]);
			u64 m = hr_units(d, want[i]);
			cl[b] |= m;
			u64 x = m & S.used[b];
			while (x && !f.fail && !f.oflow)
			{
				u32 w = S.occ[b][b_ctz(x)];
				if (w == vx_of(n.a[i]))
					x &= x - 1;
				else
				{
					u64 wm = hr_units(d, v_reg(f, w));
					lk[b] &= ~wm;
					ev(S, w);
					x = m & S.used[b];
				}
			}
		}
	if (f.fail || f.oflow)
		return;
	u32 fresh[3], nfresh = 0;
	bool iscp[3] = { false, false, false };
	for (u32 pass = 0; pass < 3; pass++)
		for (u32 i = 0; i < o.na; i++)
		{
			opnd a = n.a[i];
			if (okind(a) != K_VAL)
				continue;
			u32 cat = 2;//fixed , tied , the rest
			if (h.a[i].k == HK_FIX)
				cat = 0;
			else if (want[i] != HR_NONE)
				cat = 1;
			if (cat != pass)
				continue;
			u32 vx = vx_of(a);
			u32 R = v_reg(f, vx);
			//a value that lives across a call before the node but has to be in a caller saved register here : it goes
			//through a copy right before the node (allocated next , callee saved if one is free)
			bool via = false;
			u32 wb = want[i] != HR_NONE ? hr_bank(d, want[i]) : 0;
			if (R == HR_NONE && want[i] != HR_NONE && (hr_units(d, want[i]) & ~d.bank[wb].callee) && (d.bank[wb].callee & ~S.used[wb] & ~lk[wb] & ~cl[wb]) && v_cross(S, id, vx))
			{
				via = true;
				for (u32 j = 0; j < o.na; j++)
					if (j != i && okind(n.a[j]) == K_VAL && vx_of(n.a[j]) == vx)
						via = false;
			}
			if (R == HR_NONE && cat == 1 && !(hr_units(d, want[i]) & d.bank[wb].alloc) && pin_used(S, vx >> 1, id, want[i]))
				via = true;
			if (via || (R != HR_NONE && want[i] != HR_NONE && R != want[i]))
			{
				u16 cp = r_node(S, OP_h_copy, v_ty(f, vx), a & ~(OV_KILL | OV_WEAK), 0, vx_op(vx), f.gidx[id]);
				if (f.oflow)
					return;
				l_before(S, id, cp);
				S.lnk[cp * 3] = S.lnk[id * 3 + i];
				S.head[cp * 2] = RA_NO;
				f.hreg[cp][0] = (u8)want[i];
				r_take(S, cp * 2, want[i]);
				lk_add(d, lk, want[i]);
				n.a[i] = mk_val(cp, 0) | (a & OV_WEAK);
				iscp[i] = true;
				fresh[nfresh++] = cp * 2;
				ra_st.copies++;
			}
			else if (R != HR_NONE)
				lk_add(d, lk, R);
			else
			{
				if (want[i] != HR_NONE)
					R = want[i];
				else
				{
					//HF_SCR rows write their clobbers before they read the operands
					u64 av[HB_MAX];
					for (u32 b = 0; b < HB_MAX; b++)
						av[b] = lk[b] | cl[b] | ((h.hf & HF_SCR) ? clob[b] : 0) | ((h.hf & HF_ECLOB) ? hop_clob(d, n.op, b) : 0);
					u32 c = hd_cls(d, v_ty(f, vx));
					R = pick(S, c, av, v_hint(S, id, vx), v_cross(S, id, vx));
					if (R == HR_NONE)
					{
						nir_fail(f, "ra: out of %s registers at %s", d.cls[c].name, op_name(n.op));
						return;
					}
					if (f.fail || f.oflow)
						return;
				}
				v_reg(f, vx) = (u8)R;
				r_take(S, vx, R);
				lk_add(d, lk, R);
				if (nfresh < 3)
					fresh[nfresh++] = vx;
			}
		}
	//kills (the values first seen here) , the use chains , Belady's previous reference
	//(a pin's value has its register all along : no use after the node chained yet)
	bool nouse[3] = { false, false, false };
	for (u32 i = 0; i < o.na; i++)
		nouse[i] = okind(n.a[i]) == K_VAL && S.head[vx_of(n.a[i])] == RA_NO;
	for (u32 i = 0; i < o.na; i++)
	{
		opnd a = n.a[i];
		if (okind(a) != K_VAL)
			continue;
		u32 vx = vx_of(a);
		bool kill = nouse[i];
		for (u32 j = 0; j < nfresh; j++)
			kill |= fresh[j] == vx;
		n.a[i] = kill ? a | OV_KILL : a & ~OV_KILL;
		u32 k = id * 3 + i;
		u32 pr = iscp[i] ? S.pos : S.lnk[k];
		S.lnk[k] = S.head[vx];
		S.head[vx] = (ra_ix)k;
		r_far(S, v_reg(f, vx), pr);
	}
	//a site's state map : where each weak value is , by the slot it is stored to next
	if (nweak)
	{
		u32 hs[3], nh = 0;
		for (u32 i = 0; i < o.na; i++)
			if (okind(n.a[i]) == K_VAL && (n.a[i] & OV_WEAK))
			{
				u32 s = sm_home(S, id, n.a[i]);
				if (s == RA_NO)
				{
					nir_fail(f, "ra: a weak value of %s w/o a home", op_name(n.op));
					return;
				}
				hs[nh++] = i | (s << 2);
			}
		u16 p = nir_pool(f, nh);
		for (u32 k = 0; k < nh; k++)
			nir_pool(f, sm_ent(hs[k] >> 2, SMK_REG, v_reg(f, vx_of(n.a[hs[k] & 3]))));
		f.smap[id] = p;
	}
	for (u32 b = 0; b < d.nbank; b++)
	{
		u32 pc = b_cnt(S.used[b]);
		if (pc > ra_st.maxpress[b])
			ra_st.maxpress[b] = pc;
	}
}

#if NGC_AOT
//a whole function's pins are live in parts of it only : in a block that has nothing to do with one ra gets its register too .
//live in / out from the pinrd / pinwr / state maps (bits : pins)
static u64 pl_in[NIR_MAXB], pl_busy[NIR_MAXB];
static void pin_blocks(const nfn& f, const hdesc& d)
{
	static u64 use[NIR_MAXB], def[NIR_MAXB];
	u8 ix[S_GUEST_END];
	memset(ix, 0xFF, sizeof(ix));
	static u8 sx[S_SYN_END - S_SYN0];
	memset(sx, 0xFF, sizeof(sx));
#define PX(s) ((s) < S_GUEST_END ? ix[s] : sx[(s)-S_SYN0])
	u64 cs = 0;
	for (u32 p = 0; p < f.npin; p++)
	{
		PX(f.pin[p].slot) = (u8)p;
		if (f.pin[p].tw)
			PX(f.pin[p].slot + 32) = (u8)p;
		if (hr_units(d, f.pin[p].hr) & ~d.bank[hr_bank(d, f.pin[p].hr)].callee)
			cs |= 1ull << p;
	}
	for (u32 b = 0; b < f.nb; b++)
	{
		u64 u = 0, w = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op == OP_h_pinrd)
				u |= (1ull << PX(slot_of(n.a[0]))) & ~w;
			if (f.smap[id] != NIR_NOSMAP)
				for (u32 j = 0, l = f.smap[id]; j < f.pool[l]; j++)
				{
					const u64 e = f.pool[l + 1 + j];
					if (sm_kind(e) == SMK_CMP)
						j++;
					else if (PX(sm_slot(e)) != 0xFF)
						u |= (1ull << PX(sm_slot(e))) & ~w;
				}
			if (hopi(n.op).hf & HF_CALL)
				w |= cs;
			if (n.op == OP_h_pinwr)
				w |= 1ull << PX(slot_of(n.a[0]));
		}
		use[b] = u;
		def[b] = w;
		pl_in[b] = u;
		pl_busy[b] = u | (w & ~cs);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op == OP_h_pinwr)
				pl_busy[b] |= 1ull << PX(slot_of(f.n[f.seq[i]].a[0]));
	}
#undef PX
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			u64 o = 0;
			for (u32 s = 0; s < 2; s++)
				if (f.b[b].succ[s] != NIR_NOBLK)
					o |= pl_in[f.b[b].succ[s]];
			pl_busy[b] |= o | pl_in[b];
			o = use[b] | (o & ~def[b]);
			if (o & ~pl_in[b])
			{
				pl_in[b] |= o;
				pl_busy[b] |= o;
				chg = true;
			}
		}
	}
}
#endif

//---- a block ----
static void ra_blk(rstate& S, u32 b)
{
	nfn& f = *S.f;
	S.b = b;
	u32 len = f.b[b].seq_len;
	const u16* sq = f.seq + f.b[b].seq_beg;
	S.bh[b] = S.bt[b] = RA_NO;
	for (u32 i = 0; i < len; i++)
	{
		u32 id = sq[i];
		S.prv[id] = i ? sq[i - 1] : RA_NO;
		S.nxt[id] = i + 1 < len ? sq[i + 1] : RA_NO;
		S.fpos[id] = (ra_ix)i;
		S.blk[id] = (ra_ix)b;
		S.nwr[id] = RA_NO;
		S.head[id * 2] = S.head[id * 2 + 1] = RA_NO;
		S.hst[id * 2] = S.hst[id * 2 + 1] = RA_NO;
		S.slot[id * 2] = S.slot[id * 2 + 1] = RA_NOSLOT;
	}
	if (len)
	{
		S.bh[b] = sq[0];
		S.bt[b] = sq[len - 1];
	}
	//forward : calls before each node , previous references , first home stores ; no value crosses a block
	u32 calls = 0;
	for (u32 i = 0; i < len; i++)
	{
		u32 id = sq[i];
		const irn& n = f.n[id];
		S.ccnt[id] = (ra_ix)calls;
		if (!is_hop(n.op))
		{
			nir_fail(f, "ra: %s isn't an H row", op_name(n.op));
			return;
		}
		if (hopi(n.op).hf & HF_CALL)
			calls++;
		for (u32 k = 0; k < 3; k++)
		{
			S.lnk[id * 3 + k] = RA_NO;
			if (okind(n.a[k]) != K_VAL)
				continue;
			u32 vx = vx_of(n.a[k]);
			u32 dn = vx >> 1;
			//(blk / fpos of nodes outside the block are stale : the def must be at its fpos in this block)
			if (dn >= f.nn || S.blk[dn] != b || S.fpos[dn] >= i || sq[S.fpos[dn]] != dn)
			{
				nir_fail(f, "ra: %%%u crosses a block (out of ssa didn't run)", dn);
				return;
			}
			S.lnk[id * 3 + k] = S.head[vx];
			S.head[vx] = (ra_ix)i;
		}
		if (n.op == OP_h_stctx && okind(n.a[1]) == K_VAL && S.hst[vx_of(n.a[1])] == RA_NO)
			S.hst[vx_of(n.a[1])] = (ra_ix)id;
		for (u32 r = 0; r < kOps[n.op].nr; r++)
			S.head[id * 2 + r] = (ra_ix)i;
	}
	//backward : the next write of each loaded / stored slot . calls (helpers , the interpreter) may write guest
	//state , not the synthetic names (the frame) ; other slot writing rows any slot
	for (u32 i = 0; i < len; i++)
		if (f.n[sq[i]].op == OP_h_ldctx || f.n[sq[i]].op == OP_h_stctx)
			S.wnext[slot_of(f.n[sq[i]].a[0])] = RA_NO;
	ra_ix wall = RA_NO, wcall = RA_NO;
	for (u32 i = len; i-- > 0;)
	{
		u32 id = sq[i];
		const irn& n = f.n[id];
		if (n.op == OP_h_ldctx || n.op == OP_h_stctx)
		{
			u32 s = slot_of(n.a[0]);
			ra_ix w = s < S_SYN0 && wcall < wall ? wcall : wall;
			S.nwr[id] = S.wnext[s] < w ? S.wnext[s] : w;
		}
		if (n.op == OP_h_stctx)
			S.wnext[slot_of(n.a[0])] = (ra_ix)i;
#if NGC_AOT
		//(a call w/ a record : the slots it may change)
		else if ((n.op == OP_h_call || n.op == OP_h_call_ind) && !(f.eff[opay(n.a[n.op == OP_h_call_ind]) & 0xFFFF].fl & EF_UNK))
		{
			for (u32 s = 0; s < S_GUEST_END; s++)
				if (ss_has(f.eff[opay(n.a[n.op == OP_h_call_ind]) & 0xFFFF].out, s))
					S.wnext[s] = (ra_ix)i;
		}
#endif
		else if (kOps[n.op].fl & OF_SLOTW)
			wall = (ra_ix)i;
		else if (ra_gwrite(n.op))
			wcall = (ra_ix)i;
	}
	for (u32 i = 0; i < len; i++)
		S.head[sq[i] * 2] = S.head[sq[i] * 2 + 1] = RA_NO;
	for (u32 k = 0; k < HB_MAX; k++)
		S.used[k] = 0;
	//slots past f.nspill are fresh (s_alloc)
	for (u32 k = 0; k < f.nspill; k++)
	{
		S.held[k] = 0;
		S.low[k] = RA_NO;
	}
	//backward : the allocation (nodes inserted before the current one are allocated next)
	u32 cur = S.bt[b];
	while (cur != RA_NO && !f.fail && !f.oflow)
	{
		ra_node(S, cur);
		cur = S.prv[cur];
		ra_st.nodes++;
	}
	ra_st.blocks++;
}

bool ra_run(nfn& f, const hdesc& d)
{
	rstate& S = *(rstate*)nir_scratch(f);
	S.f = &f;
	S.d = &d;
	if (f.props & P_VEC)
	{
		ra_st.fails++;
		nir_fail(f, "ra: a vertex kernel , xk_back.cpp has its registers");
		return false;
	}
	if (!f.hd)
		f.hd = &d;
	ra_st.regions++;
	for (u32 i = 0; i < f.nseq; i++)
	{
		u32 id = f.seq[i];
		//(a pin's register stays , pins.h)
		if (!(f.n[id].fl & NF_PIN0))
			f.hreg[id][0] = HR_NONE;
		if (!(f.n[id].fl & NF_PIN1))
			f.hreg[id][1] = HR_NONE;
		for (u32 k = 0; k < 3; k++)
			if (okind(f.n[id].a[k]) == K_VAL)
				f.n[id].a[k] &= ~OV_KILL;
	}
	f.nspill = 0;
#if NGC_AOT
	static hdesc db;
	if (nir_big(f) && f.npin)
	{
		db = d;
		S.d = &db;
		pin_blocks(f, d);
		for (u32 b = 0; b < f.nb && !f.fail && !f.oflow; b++)
		{
			for (u32 k = 0; k < d.nbank; k++)
				db.bank[k].alloc = d.bank[k].alloc;
			for (u32 p = 0; p < f.npin; p++)
				db.bank[hr_bank(d, f.pin[p].hr)].alloc |= hr_units(d, f.pin[p].hr);
			for (u32 p = 0; p < f.npin; p++)
				if ((pl_busy[b] >> p) & 1)
					db.bank[hr_bank(d, f.pin[p].hr)].alloc &= ~hr_units(d, f.pin[p].hr);
			ra_blk(S, b);
		}
	}
	else
#endif
		for (u32 b = 0; b < f.nb && !f.fail && !f.oflow; b++)
			ra_blk(S, b);
	if (f.fail || f.oflow)
	{
		ra_st.fails++;
		if (!f.fail)
			nir_fail(f, "ra: arena full");
		return false;
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 id = S.bh[b]; id != RA_NO; id = S.nxt[id])
			if (!(f.n[id].fl & NF_DEAD))
				nb_keep(f, (u16)id);
	}
	nb_end(f);
	if (f.oflow)
	{
		ra_st.fails++;
		nir_fail(f, "ra: arena full");
		return false;
	}
	f.props |= P_RA;
	return true;
}

static void ra_pass(nfn& f, const jit_profile& p)
{
	if (!f.hd)
	{
		nir_fail(f, "no register description");
		return;
	}
	ra_run(f, *f.hd);
}
const jit_pass P_ra = { "ra", ra_pass, P_HIR, P_RA, 0 };
