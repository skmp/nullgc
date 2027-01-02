//P_dse (M , ssa , profile.pins : the regions) : stores of guest slots nothing reads , over the region's blocks
//  cr      a field a compare makes isn't stored while the operands are still in their slots : an event head gets "slot =
//          the compare of these slots" in its state map (SMK_CMP , rt_c_time does it once the rest is stored) , a reader
//          in another block compares again (a branch is on the host's flags , no field is made) , what reads the whole
//          context (an exit , the interpreter , a call) has the store right before it . so has an operand's last slot being
//          written , and an edge to where other ways come w/ another value (a block of its own if it has to be)
//  the rest gprs , lr , ctr , cr , ca ov so and w/ --fp fast the fpr lanes : a store the next one comes after on every way
//          goes . events : the flags only where the guest reads them later (d15) , the others w/ --jit-irq-regs drop : the
//          handler saves and restores something stale that way , nothing else does . what is read later is always there , the
//          guest goes on from the context . NGC_JIT_STRICTFLAGS (gdead_strict) : everything at every head
//ram accesses read no guest slot (their slow paths get values) : nothing is stored for them
#include "passes.h"
#include "ssa.h"
#include "hreg.h"

bool jit_irq_regs = false;
dse_stats dse_st;

#define DS_VB OS_VB
#if NGC_AOT
#define DS_NLZ 4096
#define DS_CLEAN 0xFFFF
typedef u16 ds_ix;
#else
#define DS_NLZ 64
#define DS_CLEAN 0xFF
typedef u8 ds_ix;//1 + lz
#endif
struct ds_lz
{
	u16 st, v;//the st_slot , the compare
	u8 s;//cr field
	bool ok;
};
static ds_lz lz[DS_NLZ];
static u32 nlz;
static ds_ix lzof[NIR_MAXN];//st_slot -> 1 + lz
#if NGC_AOT
static u16 lzv[NIR_MAXN];//a compare -> 1 + the first lz it is in
#endif
static opnd sin[DS_VB][S_GUEST_END];//slots at the heads
static ds_ix hd[DS_VB][8];//what holds each field at the heads : 0 not reached , 1 + lz , DS_CLEAN the context
static u16 nblk[NIR_MAXN];
static u8 lva[NIR_MAXSEQ];//fields live after a node
struct ds_set
{
	u64 m[2];
};
static ds_set lin[DS_VB];
static u16 lzg[NIR_MAXG];//gi -> pool list (state map entries) , NIR_NOSMAP
static ds_set lzq[NIR_MAXG];//the slots they read
static u32 nedge;

u16 dse_lazy(u32 gi)
{
	return gi < NIR_MAXG ? lzg[gi] : (u16)NIR_NOSMAP;
}

static void ds_add(ds_set& x, u32 s)
{
	x.m[s >> 6] |= 1ull << (s & 63);
}
static bool ds_has(const ds_set& x, u32 s)
{
	return (x.m[s >> 6] >> (s & 63)) & 1;
}
static bool gpwr(u32 op)
{
	return op == OP_gp_w8 || op == OP_gp_w16 || op == OP_gp_w32;
}
//reads (or may write) the whole context
static bool ds_hard(u32 op)
{
	return op != OP_gblk && !gpwr(op) && (kOps[op].fl & (OF_EXIT | OF_SYNC | OF_TRAP | OF_SLOTW | OF_CALL)) != 0;
}
#if NGC_AOT
//what a call of known effects e (or a ret) needs in the context : what the callee reads , and , should it not come back the
//normal way (an event in it) , what the guest reads after it but for what the rest of the callee writes first
static ds_set ds_call(const nfn& f, u32 id, const ir_eff* e)
{
	ds_set x = { { e->in.m[0], e->in.m[1] } };
	const u32 gi = f.gidx[id];
	if (!(kOps[f.n[id].op].fl & OF_TERM))
		for (u32 k = 0; k < 2; k++)
			x.m[k] |= (gi < NIR_MAXG ? gd_after(gi)[k] : ~0ull) & ~e->def.m[k];
	//(and r1 , the saves in the host's frames are found by it)
	ds_add(x, S_GPR + 1);
	return x;
}
#endif
static ds_set ds_event(const nfn& f, u32 id)
{
	ds_set x = { { ~0ull, ~0ull } };
	u32 gi = f.gidx[id];
	if (gdead_strict || gi >= NIR_MAXG)
		return x;
	const u64* g = gd_live(gi);
	x.m[0] = g[0] | (jit_irq_regs ? ~0ull : 0);
	x.m[1] = g[1];
	if (jit_irq_regs)
		x.m[1] |= ~(((1ull << (S_SO + 1 - S_CR)) - 1) << (S_CR - 64));
	x.m[0] |= lzq[gi].m[0];
	x.m[1] |= lzq[gi].m[1];
#if NGC_AOT
	//(as in ds_call)
	if (f.props & P_FN)
		ds_add(x, S_GPR + 1);
#endif
	return x;
}
static void ds_live(const nfn& f, u32 id, ds_set& l)
{
	const irn& n = f.n[id];
	if (n.op == OP_st_slot || n.op == OP_ld_slot)
	{
		u32 s = slot_of(n.a[0]);
		if (s >= S_GUEST_END)
			return;
		if (n.op == OP_ld_slot)
		{
			ds_add(l, s);
			if (n.ty == T_V2F64)
				ds_add(l, s + 32);
		}
		else if (n.ty != T_V2F64)
			l.m[s >> 6] &= ~(1ull << (s & 63));
		return;
	}
	//(a phi homed in a slot is a load of it)
	if (n.op == OP_phi)
	{
		u32 s = f.aux[id] & ~SSA_PHI_HOME;
		if ((f.aux[id] & SSA_PHI_HOME) && s < S_GUEST_END)
			ds_add(l, s);
		return;
	}
	if (n.op == OP_gblk)
	{
		ds_set e = ds_event(f, id);
		l.m[0] |= e.m[0];
		l.m[1] |= e.m[1];
	}
#if NGC_AOT
	//what it reads , and what is read after it (it may leave a slot of out that isn't in def as it was)
	else if (const ir_eff* e = nir_known_eff(f, id))
	{
		const ds_set c = ds_call(f, id, e);
		for (u32 k = 0; k < 2; k++)
			l.m[k] = (l.m[k] & ~e->def.m[k]) | c.m[k];
	}
#endif
	else if (ds_hard(n.op))
		l.m[0] = l.m[1] = ~0ull;
}
static void ds_out(const nfn& f, u32 b, ds_set& l)
{
	l.m[0] = l.m[1] = 0;
	for (u32 s = 0; s < 2; s++)
		if (f.b[b].succ[s] != NIR_NOBLK)
			for (u32 k = 0; k < 2; k++)
				l.m[k] |= lin[f.b[b].succ[s]].m[k];
}
static void ds_flow(const nfn& f)
{
	memset(lin, 0, sizeof(lin[0]) * f.nb);
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			u32 b = f.rpo[r];
			ds_set l;
			ds_out(f, b, l);
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				lva[i] = (u8)(l.m[1] >> (S_CR - 64));
				ds_live(f, f.seq[i], l);
			}
			if (l.m[0] != lin[b].m[0] || l.m[1] != lin[b].m[1])
			{
				lin[b] = l;
				chg = true;
			}
		}
	}
}

//---- compares that are made where they are read ----
static bool is_k(const nfn& f, opnd o, u32* v)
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
//a slot that holds v , one that is read later anyway first
static u32 in_slot(const nfn& f, const opnd* c, opnd v, const u64* g)
{
	if (okind(v) != K_VAL)
		return S_GUEST_END;
	u32 ty = res_ty(f.n[val_id(v)], val_res(v)), r = S_GUEST_END;
	v = mk_val(val_id(v), val_res(v));
	for (u32 q = 0; q < S_GUEST_END; q++)
		if (c[q] == v && slot_inf(q).ty == ty && (q < S_PS0 || (q >= S_CA && q <= S_CTR)))
		{
			if (!g || ((g[q >> 6] >> (q & 63)) & 1))
				return q;
			r = r == S_GUEST_END ? q : r;
		}
	return r;
}
//compare v's operands are where they can be had
struct ds_ops
{
	u32 a, b, so;//slots , S_GUEST_END + the constant
	u32 kb, kso;
};
static bool held(const nfn& f, const opnd* c, u32 v, ds_ops* o, const u64* g = 0)
{
	const irn& d = f.n[v];
	ds_ops x;
	memset(&x, 0, sizeof(x));
	x.a = in_slot(f, c, d.a[0], g);
	x.b = is_k(f, d.a[1], &x.kb) ? (u32)S_GUEST_END : in_slot(f, c, d.a[1], g);
	x.so = is_k(f, d.a[2], &x.kso) ? (u32)S_GUEST_END : in_slot(f, c, d.a[2], g);
	u32 k;
	if (o)
		*o = x;
	return x.a != S_GUEST_END && (x.b != S_GUEST_END || is_k(f, d.a[1], &k)) && (x.so != S_GUEST_END || is_k(f, d.a[2], &k));
}
static u16 clone(nfn& f, u32 v)
{
	const irn d = f.n[v];
	return nb_add(f, d.op, d.ty, d.a[0], d.a[1], d.a[2], f.aux[v], NIR_NOGI);
}
static void make(nfn& f, const ds_lz& x)
{
	u16 v = clone(f, x.v);
	nb_add(f, OP_st_slot, T_CR4, mk_slot(S_CR + x.s), mk_val(v, 0), 0, 0, NIR_NOGI);
	dse_st.made++;
}
static bool phi_home(const nfn& f, u32 t, u32 s)
{
	for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && f.n[f.seq[i]].op == OP_phi; i++)
		if (f.aux[f.seq[i]] == (SSA_PHI_HOME | s))
			return true;
	return false;
}
enum
{
	W_FLOW,//the heads
	W_CHECK,//what can't be had where it is read
	W_EMIT
};
//block b from its head . false : W_FLOW a head changed , W_CHECK a compare has to stay
static bool walk(nfn& f, u32 b, u32 mode)
{
	static opnd c[S_GUEST_END];
	ds_ix st[8];
	bool same = true;
	memcpy(c, sin[b], sizeof(c));
	memcpy(st, hd[b], sizeof(st));
#define LAZY(s) (st[s] && st[s] != DS_CLEAN && lz[st[s] - 1].ok)
	auto need = [&](u32 s) {
		ds_lz& x = lz[st[s] - 1];
		if (mode == W_CHECK && !held(f, c, x.v, 0))
		{
			x.ok = false;
			same = false;
		}
		if (mode == W_EMIT)
			make(f, x);
		st[s] = DS_CLEAN;
	};
	const u32 e = blk_lim(f, b);
	for (u32 i = blk_beg(f, b); i < e; i++)
	{
		u16 id = f.seq[i];
		irn& n = f.n[id];
		const ds_ix was = lzof[id];
		const bool mine = was && lz[was - 1].ok;
		if (n.op == OP_phi)
		{
			if (mode == W_EMIT)
				nb_keep(f, id);
			continue;
		}
#if NGC_AOT
		//(a field nobody wants any more : never made)
		if (const ir_eff* e = nir_known_eff(f, id))
		{
			const ds_set q = ds_call(f, id, e);
			for (u32 s = 0; s < 8; s++)
				if (LAZY(s) && !ds_has(q, S_CR + s) && !((lva[i] >> s) & 1))
					st[s] = DS_CLEAN;
		}
#endif
		if (ds_hard(n.op))
			for (u32 s = 0; s < 8; s++)
				if (LAZY(s))
					need(s);
		if (n.op == OP_ld_slot && slot_of(n.a[0]) - S_CR < 8 && LAZY(slot_of(n.a[0]) - S_CR))
			need(slot_of(n.a[0]) - S_CR);
		if (n.op == OP_gblk)
		{
			const ds_set ev = ds_event(f, id);
			u64 ent[16];
			u32 ne = 0, gi = f.gidx[id];
			for (u32 s = 0; s < 8; s++)
			{
				if (!LAZY(s) || !ds_has(ev, S_CR + s))
					continue;
				ds_lz& x = lz[st[s] - 1];
				ds_ops o;
				if (gi >= NIR_MAXG || !held(f, c, x.v, &o, ev.m))
				{
					if (mode == W_CHECK)
						x.ok = same = false;
					continue;
				}
				if (mode != W_EMIT)
					continue;
				const bool kb = o.b == S_GUEST_END;
				ent[ne++] = sm_ent(S_CR + s, SMK_CMP, sm_cmp(o.a, f.n[x.v].op == OP_cmp4u, kb, o.so == S_GUEST_END ? o.kso & 1 : 2));
				ent[ne++] = sm_ent(kb ? o.kb : o.b, SMK_HOME, 0);
				ds_add(lzq[gi], o.a);
				if (!kb)
					ds_add(lzq[gi], o.b);
				if (o.so != S_GUEST_END)
					ds_add(lzq[gi], o.so);
				dse_st.lazy++;
			}
			if (ne)
			{
				lzg[gi] = (u16)nir_pool(f, ne);
				for (u32 k = 0; k < ne; k++)
					nir_pool(f, ent[k]);
			}
		}
		//readers of a compare made in another block
		if (!mine)
			for (u32 j = 0; j < kOps[n.op].na; j++)
			{
				if ((kOps[n.op].ak[j] & ~AK_OPT) != AK_VAL || okind(n.a[j]) != K_VAL || val_id(n.a[j]) >= NIR_MAXN || nblk[val_id(n.a[j])] == b)
					continue;
				u32 v = val_id(n.a[j]), any = 0, k0 = 0;
#if NGC_AOT
				k0 = lzv[v] ? lzv[v] - 1u : nlz;
#endif
				for (u32 k = k0; k < nlz; k++)
					if (lz[k].ok && lz[k].v == v)
					{
						any = 1;
						if (mode == W_CHECK && !held(f, c, v, 0))
							lz[k].ok = same = false;
					}
				if (any && mode == W_EMIT)
				{
					n.a[j] = mk_val(clone(f, v), 0);
					dse_st.again++;
				}
			}
		if (n.op == OP_st_slot && slot_of(n.a[0]) < S_GUEST_END)
		{
			u32 q = slot_of(n.a[0]);
			bool h[8];
			for (u32 s = 0; s < 8; s++)
				h[s] = LAZY(s) && q != S_CR + s && held(f, c, lz[st[s] - 1].v, 0);
			opnd old = c[q];
			nir_slot_step(f, id, c);
			for (u32 s = 0; s < 8; s++)
				if (h[s] && !held(f, c, lz[st[s] - 1].v, 0))
				{
					//its operand goes : here , or never
					opnd now = c[q];
					c[q] = old;
					if ((lva[i] >> s) & 1)
						need(s);
					else
						st[s] = DS_CLEAN;
					c[q] = now;
				}
			if (q - S_CR < 8)
				st[q - S_CR] = mine ? was : (ds_ix)DS_CLEAN;
		}
		else
			nir_slot_step(f, id, c);
		if (i + 1 == e)
		{
			//the ways out
			const u32 s0 = f.b[b].succ[0], s1 = f.b[b].succ[1];
			const bool two = s0 != NIR_NOBLK && s1 != NIR_NOBLK;
			for (u32 k = 0; k < 2; k++)
			{
				u32 t = f.b[b].succ[k];
				if (t == NIR_NOBLK || (k && t == s0))
					continue;
				u32 mk = 0;
				for (u32 s = 0; s < 8; s++)
				{
					if (!ds_has(lin[t], S_CR + s))
						continue;
					ds_ix v = LAZY(s) && !phi_home(f, t, S_CR + s) ? st[s] : (ds_ix)DS_CLEAN;
					if (mode == W_FLOW)
					{
						ds_ix m = !hd[t][s] || hd[t][s] == v ? v : (ds_ix)DS_CLEAN;
						if (m != hd[t][s])
						{
							hd[t][s] = m;
							same = false;
						}
					}
					else if (LAZY(s) && hd[t][s] != st[s])
						mk |= 1u << s;
				}
				if (!mk)
					continue;
				if (mode == W_CHECK)
				{
					nedge += two;
					for (u32 s = 0; s < 8; s++)
						if ((mk >> s) & 1)
							if (!held(f, c, lz[st[s] - 1].v, 0) || (two && s0 == s1))
								lz[st[s] - 1].ok = same = false;
					continue;
				}
				u16 x = (u16)b;
				if (two)
				{
					x = nir_blk(f, 0);
					if (f.oflow)
						return true;
					f.b[x].fl = 0;
					for (u32 j = 0; j < 3; j++)
						if (okind(n.a[j]) == K_BLK && blk_id(n.a[j]) == t)
							n.a[j] = mk_blk(x);
					nb_at(f, x);
				}
				for (u32 s = 0; s < 8; s++)
					if ((mk >> s) & 1)
						make(f, lz[st[s] - 1]);
				if (two)
				{
					nb_add(f, OP_br, T_NONE, mk_blk(t), 0, 0, 0, NIR_NOGI);
					nb_at(f, (u16)b);
				}
			}
		}
		if (mode == W_EMIT && !mine)
			nb_keep(f, id);
	}
#undef LAZY
	return same;
}

static void ds_cr(nfn& f)
{
	nlz = 0;
	memset(lzof, 0, f.nn * sizeof(lzof[0]));
#if NGC_AOT
	memset(lzv, 0, f.nn * sizeof(lzv[0]));
#endif
	const u32 mlz = nir_big(f) ? DS_NLZ : 64;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && nlz < mlz; i++)
		{
			const irn& n = f.n[f.seq[i]];
			u32 s = n.op == OP_st_slot ? slot_of(n.a[0]) - S_CR : 8, k;
			if (s >= 8 || okind(n.a[1]) != K_VAL)
				continue;
			const irn& d = f.n[val_id(n.a[1])];
			if ((d.op != OP_cmp4s && d.op != OP_cmp4u) || is_k(f, d.a[0], &k))
				continue;
			lz[nlz] = { f.seq[i], (u16)val_id(n.a[1]), (u8)s, true };
			lzof[f.seq[i]] = (ds_ix)++nlz;
#if NGC_AOT
			if (!lzv[val_id(n.a[1])])
				lzv[val_id(n.a[1])] = (u16)nlz;
#endif
		}
	if (!nlz)
		return;
	nir_node_blocks(f, nblk);
	nir_slots(f, sin);
	ds_flow(f);
	//a phi that isn't the slot itself keeps the value
	for (u32 i = 0; i < f.nseq; i++)
	{
		u32 id = f.seq[i];
		const irn& n = f.n[id];
		if (n.op != OP_phi || okind(n.a[0]) != K_POOL || ((f.aux[id] & SSA_PHI_HOME) && (f.aux[id] & ~SSA_PHI_HOME) < S_GUEST_END))
			continue;
		for (u32 l = pool_idx(n.a[0]), j = 0; j < list_len(f, l); j++)
			for (u32 k = 0; k < nlz; k++)
				if (okind(list_at(f, l, j)) == K_VAL && val_id(list_at(f, l, j)) == lz[k].v)
					lz[k].ok = false;
	}
	for (bool ok = false; !ok;)
	{
		memset(hd, 0, sizeof(hd[0]) * f.nb);
		memset(hd[f.rpo[0]], 0xFF, sizeof(hd[0]));
		for (bool same = false; !same;)
		{
			same = true;
			for (u32 r = 0; r < f.nrpo; r++)
				same &= walk(f, f.rpo[r], W_FLOW);
		}
		ok = true;
		nedge = 0;
		for (u32 r = 0; r < f.nrpo; r++)
			ok &= walk(f, f.rpo[r], W_CHECK);
	}
	u32 any = 0;
	for (u32 k = 0; k < nlz; k++)
		any += lz[k].ok;
	if (!any || f.nb + nedge > os_vb(f) - 8)
		return;
	dse_st.cmp += any;
	//(the lists of the phis are in pred order)
	static u16 opred[NIR_MAXPRED], from[NIR_MAXB], onp[NIR_MAXB];
	static u32 oofs[NIR_MAXB];
	const u32 nb = f.nb;
	if (f.npred > NIR_MAXPRED)
		return;
	memcpy(opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < nb; b++)
	{
		oofs[b] = f.b[b].pred_ofs;
		onp[b] = (u16)f.b[b].npred;
	}
	nb_begin(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		u32 n0 = f.nb;
		if (f.rpoi[b] != NIR_NOBLK)
			walk(f, b, W_EMIT);
		else
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				nb_keep(f, f.seq[i]);
		for (; n0 < f.nb; n0++)
			from[n0] = (u16)b;
	}
	nb_end(f);
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			irn& n = f.n[f.seq[i]];
			static opnd nv[NIR_MAXPRED];
			u32 np = f.b[b].npred;
			if (okind(n.a[0]) != K_POOL || np != onp[b])
				continue;
			u32 l = pool_idx(n.a[0]);
			bool chg = false;
			for (u32 j = 0; j < np; j++)
			{
				u32 p = f.pred[f.b[b].pred_ofs + j];
				p = p >= nb ? from[p] : p;
				nv[j] = 0;
				for (u32 q = 0; q < np; q++)
					if (opred[oofs[b] + q] == p)
						nv[j] = list_at(f, l, q);
				chg |= nv[j] != list_at(f, l, j);
			}
			if (chg)
				n.a[0] = mk_pool(nir_list(f, nv, np));
		}
}

static bool can_kill(u32 s, u32 ty)
{
	if (ty == T_V2F64)
		return false;
	return s < S_PS0 || (s < S_CR && jit_fp_fast) || (s >= S_CR && s <= S_CTR);
}
static void dse_run(nfn& f, const jit_profile& p)
{
	for (u32 i = 0; i < NIR_MAXG; i++)
		lzg[i] = NIR_NOSMAP;
	memset(lzq, 0, sizeof(lzq));
#if NGC_AOT
	f.lzg = lzg;
#endif
	cfg_build(f);
	if (!p.pins || !(f.props & P_SSA) || f.oflow || f.nb > os_vb(f) - 8)
		return;
	ds_cr(f);
	if (f.oflow)
		return;
	ds_flow(f);
	static u8 kill[NIR_MAXN];
	memset(kill, 0, f.nn);
	bool any = false;
	for (u32 r = 0; r < f.nrpo; r++)
	{
		u32 b = f.rpo[r];
		ds_set l;
		ds_out(f, b, l);
		for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
		{
			const irn& n = f.n[f.seq[i]];
			u32 s = n.op == OP_st_slot ? slot_of(n.a[0]) : (u32)S_GUEST_END;
			if (s < S_GUEST_END && can_kill(s, n.ty) && !ds_has(l, s))
			{
				kill[f.seq[i]] = 1;
				any = true;
				s >= S_CR&& s <= S_SO ? dse_st.flags++ : dse_st.regs++;
			}
			ds_live(f, f.seq[i], l);
		}
	}
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!kill[f.seq[i]])
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}
const jit_pass P_dse = { "dse", dse_run, P_MIR | P_SSA, 0, P_USES | P_CFG };
