//the gather pipe over loops (docs/dynarec/AOT-STAGES.md stage 3) : every proven pipe write (gp_w*) goes to a position held in a
//value , over as many blocks as nothing on the way needs gp_fill
//  where it is open : between two writes , a way from the one and a way to the other w/o a barrier (what may run C and isn't
//    known to need nothing of the pipe : calls , interp , mmio , exits ..) . accesses of memory are none : they may turn out to be
//    mmio , so they have the position in their value map (S_GP) . neither is an event head when the allocator is there , it has
//    it in its map too ; w/o one the position is closed at each head
//  how far : the bytes since the last look at gp_lim are known at each place , at most GP_RUN_MAX . the bytes since the position
//    moved too (pend , the offset of the next write) : where ways meet w/ others , each moves it by what it has more . a loop's
//    head has none of both : one look at the end of an iteration
//  a slow access in between leaves the position valid (gpipe.h gp_hold_in) , the next look finds out . so does C at an event
//  head the position is held over , if the code goes on
#include "aot_opt.h"
#include "aot_nat.h"
#include "gc/gc_context.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/gmem.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include "gc/jit/rt.h"
#include "gc/jit/jit_hint.h"

u32 gp_far;

//---- the rows' evals ---- (irint : the position is gp_fill itself)
static void gp_put(const u64* a, u32 n)
{
	gc_context* c = gc_ctx();
	const u32 f = (u32)a[0] + (u32)a[2], v = (u32)a[1];
	const u16 h = (u16)v;
	const u8 b = (u8)v;
	memcpy(gp_ptr(c, f, n), n == 4 ? (const void*)&v : n == 2 ? (const void*)&h
	                                                          : (const void*)&b,
	       n);
	gp_far += c->gp_lim && f + n > c->gp_lim + GP_OVER;
}
void ev_gp_put8(u64* r, const u64* a, u32 aux)
{
	gp_put(a, 1);
}
void ev_gp_put16(u64* r, const u64* a, u32 aux)
{
	gp_put(a, 2);
}
void ev_gp_put32(u64* r, const u64* a, u32 aux)
{
	gp_put(a, 4);
}
void ev_gp_open(u64* r, const u64* a, u32 aux)
{
	r[0] = gc_ctx()->gp_fill;
	gp_far += gc_ctx()->gp_fill >= gc_ctx()->gp_lim;
}
void ev_gp_adv(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)a[0] + (u32)a[1];
}
void ev_gp_chk(u64* r, const u64* a, u32 aux)
{
	gc_context* c = gc_ctx();
	c->gp_fill = (u32)a[0] + (u32)a[1];
	if (c->gp_fill >= c->gp_lim)
		gp_burst();
	r[0] = c->gp_fill;
}
void ev_gp_done(u64* r, const u64* a, u32 aux)
{
	gc_ctx()->gp_fill = (u32)a[0];
}
void ev_gp_close(u64* r, const u64* a, u32 aux)
{
	u64 q[2];
	ev_gp_chk(q, a, aux);
}

//---- what an op is to it ----
enum
{
	GK_NONE,
	GK_PUT,
	GK_ACC,//memory , maybe mmio
	GK_HEAD,//an event head
	GK_BAR
};
static u32 put_n(u32 op)
{
	return op == OP_gp_w8 || op == OP_gp_put8 || op == OP_a32_gps8 ? 1 : op == OP_gp_w16 || op == OP_gp_put16 || op == OP_a32_gps16   ? 2
	                                                                     : op == OP_gp_w32 || op == OP_gp_put32 || op == OP_a32_gps32 ? 4
	                                                                                                                                  : 0;
}
u32 aot_acc_n(u32 op)
{
	switch (op)
	{
	case OP_ld8:
	case OP_st8:
		return 1;
	case OP_ld16:
	case OP_ld16s:
	case OP_st16:
		return 2;
	case OP_ld32:
	case OP_st32:
	case OP_fmld:
	case OP_fmst:
		return 4;
	case OP_fmldp:
	case OP_fmstp:
	case OP_fmldd:
	case OP_fmstd:
		return 8;
	}
	return 0;
}
#define GP_SEEN (OF_CALL | OF_TIME | OF_SYNC | OF_EXIT | OF_TRAP | OF_MEMR | OF_MEMW)
static u32 gk_of(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op;
	if (op == OP_gblk)
		return GK_HEAD;
	if (op == OP_gchg || op == OP_gcyc)
		return GK_NONE;
	if (op == OP_gp_w8 || op == OP_gp_w16 || op == OP_gp_w32)
		return GK_PUT;
	if (aot_acc_n(op) && a32_fm_ok(f, f.gidx[id]) && !(f.gidx[id] < f.ng && hint_has(f.g[f.gidx[id]].gpc, HINT_GP)))
		return GK_ACC;
	return (kOps[op].fl & GP_SEEN) ? GK_BAR : GK_NONE;
}

//---- P_pipe ----
#define PP_MAXE (2 * NIR_MAXB)
struct pp_at
{
	u8 pend, since;//bytes since the position moved , since the last look
	bool open, acc;//acc : an access or a head since the last look (it may have been a slow one , time may have been up)
};
struct pp_edge
{
	u16 x;//the block made for it , NIR_NOBLK none
	u16 v;//the position it brings
};
struct pp_st
{
	bool held;//over event heads
	u8 k[NIR_MAXN];//GK_*
	u8 first[NIR_MAXB], last[NIR_MAXB];//the first / last write or barrier of a block , GK_NONE none
	bool fi[NIR_MAXB], bo[NIR_MAXB];//a write ahead of its head , behind its end , w/ no barrier between
	pp_at in[NIR_MAXB], out[NIR_MAXB];
	u16 head[NIR_MAXB];//the position there , a phi or the one way's
	pp_edge e[PP_MAXE];
	u16 gi[NIR_MAXB];//a block's last insn
	u16 rep[NIR_MAXN];//a phi of one position : that one
	u8 live[NIR_MAXB];//a loop's : one w/ a write in it
	u16 wl[NIR_MAXB];
	u16 op_ofs[NIR_MAXB], op[NIR_MAXPRED];//the preds as they were
};
static_assert(sizeof(pp_st) <= NIR_SCRATCH, "the pipe's state fits the scratch");

static bool ahead(const pp_st& S, const nfn& f, u32 b)
{
	bool r = false;
	for (u32 k = 0; k < 2; k++)
		r |= f.b[b].succ[k] != NIR_NOBLK && S.fi[f.b[b].succ[k]];
	return r;
}
static bool behind(const pp_st& S, const nfn& f, u32 b)
{
	bool r = false;
	for (u32 k = 0; k < f.b[b].npred; k++)
		r |= f.rpoi[f.pred[f.b[b].pred_ofs + k]] != NIR_NOBLK && S.bo[f.pred[f.b[b].pred_ofs + k]];
	return r;
}
static bool is_loop(const nfn& f, u32 b)
{
	for (u32 k = 0; k < f.b[b].npred; k++)
	{
		const u32 p = f.pred[f.b[b].pred_ofs + k];
		if (f.rpoi[p] != NIR_NOBLK && f.rpoi[p] >= f.rpoi[b])
			return true;
	}
	return false;
}
//a loop w/o a write isn't gone through w/ the position held
static bool loop_puts(pp_st& S, const nfn& f, u32 h)
{
	memset(S.live, 0, f.nb);
	u32 n = 0;
	bool r = false;
	S.live[h] = 1;
	S.wl[n++] = (u16)h;
	for (u32 i = 0; i < n && !r; i++)
	{
		const irb& x = f.b[S.wl[i]];
		r = S.first[S.wl[i]] == GK_PUT || S.last[S.wl[i]] == GK_PUT;
		for (u32 k = 0; k < x.npred; k++)
		{
			const u32 p = f.pred[x.pred_ofs + k];
			if (f.rpoi[p] == NIR_NOBLK || S.live[p] || (i == 0 && f.rpoi[p] < f.rpoi[h]))
				continue;
			S.live[p] = 1;
			S.wl[n++] = (u16)p;
		}
	}
	return r;
}
static void summary(pp_st& S, const nfn& f, u32 b)
{
	S.first[b] = S.last[b] = GK_NONE;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
	{
		const u32 k = S.k[f.seq[i]];
		if (k != GK_PUT && k != GK_BAR)
			continue;
		S.last[b] = (u8)k;
		if (!S.first[b])
			S.first[b] = (u8)k;
	}
}
static void where(pp_st& S, const nfn& f)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			S.k[id] = (u8)gk_of(f, id);
			if (S.k[id] == GK_HEAD && !S.held)
				S.k[id] = GK_BAR;
		}
		summary(S, f, b);
		S.fi[b] = S.bo[b] = false;
	}
	if (S.held)
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			if (!is_loop(f, b) || loop_puts(S, f, b))
				continue;
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				if (S.k[f.seq[i]] == GK_HEAD)
					S.k[f.seq[i]] = GK_BAR;
			summary(S, f, b);
		}
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r], c = f.rpo[f.nrpo - 1 - r];
			const bool o = S.last[b] ? S.last[b] == GK_PUT : behind(S, f, b), i = S.first[c] ? S.first[c] == GK_PUT : ahead(S, f, c);
			chg |= o != S.bo[b] || i != S.fi[c];
			S.bo[b] = o;
			S.fi[c] = i;
		}
	}
}
//writes are ahead of place i of block b
static bool ahead_at(const pp_st& S, const nfn& f, u32 b, u32 i)
{
	for (; i < blk_lim(f, b); i++)
		if (S.k[f.seq[i]] == GK_PUT || S.k[f.seq[i]] == GK_BAR)
			return S.k[f.seq[i]] == GK_PUT;
	return ahead(S, f, b);
}

static u32 edge_of(const nfn& f, u32 p, u32 b)
{
	return 2 * p + (f.b[p].succ[0] != b);
}
struct pp_cur
{
	pp_at s;
	u16 v;//the position
	u16 gi;
};
static void look(nfn& f, pp_cur& c)
{
	c.v = nb_add(f, OP_gp_chk, T_I32, mk_val(c.v, 0), mk_imm(c.s.pend), 0, 0, c.gi);
	c.s = { 0, 0, true, false };
}
static void open(nfn& f, pp_cur& c)
{
	c.v = nb_add(f, OP_gp_open, T_I32, 0, 0, 0, 0, c.gi);
	c.s = { 0, 0, true, false };
}
static void close(nfn& f, pp_cur& c)
{
	if (c.s.since || c.s.acc)
		nb_add(f, OP_gp_close, T_NONE, mk_val(c.v, 0), mk_imm(c.s.pend), 0, 0, c.gi);
	else
		nb_add(f, OP_gp_done, T_NONE, mk_val(c.v, 0), 0, 0, 0, c.gi);
	c.s = { 0, 0, false, false };
}
//from what a block ends w/ to what the next one's head has
static bool differ(const pp_at& a, const pp_at& b)
{
	return a.open != b.open || (a.open && (a.pend != b.pend || (a.since && !b.since)));
}
static void turn(nfn& f, pp_cur& c, const pp_at& to)
{
	if (c.s.open && !to.open)
		close(f, c);
	else if (!c.s.open && to.open)
		open(f, c);
	else if (to.open && c.s.since && !to.since)
		look(f, c);
	else if (to.open && c.s.pend != to.pend)
	{
		c.v = nb_add(f, OP_gp_adv, T_I32, mk_val(c.v, 0), mk_imm(c.s.pend - to.pend), 0, 0, c.gi);
		c.s.pend = to.pend;
	}
}
static u16 gp_map(nfn& f, u32 id, const pp_cur& c)
{
	const u32 l = f.vmap[id], n = l == NIR_NOSMAP ? 0 : list_len(f, l);
	const u16 m = nir_pool(f, n + 1 + (c.s.pend != 0));
	for (u32 j = 0; j < n; j++)
		nir_pool(f, f.pool[l + 1 + j]);
	nir_pool(f, vm_ent(S_GP, c.s.pend ? VMK_ADD : VMK_VAL, mk_val(c.v, 0)));
	if (c.s.pend)
		nir_pool(f, mk_imm(c.s.pend));
	return m;
}

//the states over the blocks , nothing made
static void states(pp_st& S, const nfn& f)
{
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		const irb& x = f.b[b];
		pp_at a = { 0, 0, S.fi[b] && behind(S, f, b), false };
		if (a.open && is_loop(f, b))
			a.acc = true;
		else if (a.open)
		{
			a.pend = 0xFF;
			for (u32 k = 0; k < x.npred; k++)
			{
				const u32 p = f.pred[x.pred_ofs + k];
				if (f.rpoi[p] != NIR_NOBLK && S.out[p].pend < a.pend)
					a.pend = S.out[p].pend;
			}
			for (u32 k = 0; k < x.npred; k++)
			{
				const u32 p = f.pred[x.pred_ofs + k];
				if (f.rpoi[p] == NIR_NOBLK)
					continue;
				a.acc |= S.out[p].acc;
				if (S.out[p].since > a.since)
					a.since = S.out[p].since;
			}
		}
		S.in[b] = a;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			if ((S.k[id] == GK_ACC || S.k[id] == GK_HEAD) && a.open)
				a.acc = true;
			if (S.k[id] != GK_PUT)
				continue;
			const u32 n = put_n(f.n[id].op);
			if (!a.open || a.since + n > GP_RUN_MAX)
				a = { 0, 0, true, false };
			a.pend = (u8)(a.pend + n);
			a.since = (u8)(a.since + n);
			if (!ahead_at(S, f, b, i + 1))
				a = { 0, 0, false, false };
		}
		S.out[b] = a;
	}
}

static void pipe_run(nfn& f, const jit_profile&)
{
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
		any = put_n(f.n[f.seq[i]].op) != 0;
	if (!any)
		return;
	pp_st& S = *(pp_st*)nir_scratch(f);
	S.held = !(aot_cur.nopass & ANP_ALLOC);
	cfg_build(f);
	where(S, f);
	states(S, f);
	//a way that needs something done : at the end of the block it leaves , else at the head of the one it goes to , else in a
	//block of its own
	const u32 nb = f.nb;
	memset(S.head, 0, nb * sizeof(S.head[0]));
	for (u32 b = 0; b < nb; b++)
	{
		S.op_ofs[b] = f.b[b].pred_ofs;
		for (u32 k = 0; k < f.b[b].npred; k++)
			S.op[f.b[b].pred_ofs + k] = f.pred[f.b[b].pred_ofs + k];
		for (u32 k = 0; k < 2; k++)
		{
			const u32 t = f.b[b].succ[k];
			S.e[2 * b + k] = { NIR_NOBLK, 0 };
			if (t == NIR_NOBLK || f.rpoi[b] == NIR_NOBLK || edge_of(f, b, t) != 2 * b + k || !differ(S.out[b], S.in[t]))
				continue;
			if (f.b[b].succ[1] != NIR_NOBLK && f.b[b].succ[0] != f.b[b].succ[1] && f.b[t].npred > 1)
				S.e[2 * b + k].x = nir_blk(f, 0);
		}
	}
	u16 sc[2];
	nb_begin(f);
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
	{
		const u32 b = f.rpo[r];
		pp_cur c = { S.in[b], 0, NIR_NOGI };
		u32 i = blk_beg(f, b), e = blk_lim(f, b), p = NIR_NOBLK;
		for (u32 k = 0; k < f.b[b].npred; k++)
		{
			const u32 q = S.op[S.op_ofs[b] + k];
			if (f.rpoi[q] != NIR_NOBLK && f.rpoi[q] < f.rpoi[b])
				p = q;
		}
		if (p != NIR_NOBLK)
			c.gi = S.gi[p];
		nb_at(f, (u16)b);
		for (; i < e && f.n[f.seq[i]].op == OP_phi; i++)
			nb_keep(f, f.seq[i]);
		if (f.b[b].npred > 1 && c.s.open)
			S.head[b] = c.v = nb_add(f, OP_phi, T_I32, 0, 0, 0, SSA_PHI_HOME | S_GP, c.gi);
		else if (f.b[b].npred == 1 && p != NIR_NOBLK)
		{
			const pp_edge& w = S.e[edge_of(f, p, b)];
			c.v = w.v;
			if (f.b[p].succ[1] != NIR_NOBLK && f.b[p].succ[0] != f.b[p].succ[1] && differ(S.out[p], S.in[b]))
			{
				c.s = S.out[p];
				turn(f, c, S.in[b]);
			}
		}
		for (; i < e && !f.oflow; i++)
		{
			const u32 id = f.seq[i], k = S.k[id];
			if (f.gidx[id] != NIR_NOGI)
				c.gi = f.gidx[id];
			if (kOps[f.n[id].op].fl & OF_TERM)
				break;
			if (k == GK_PUT)
			{
				irn& n = f.n[id];
				const u32 m = put_n(n.op);
				if (!c.s.open)
					open(f, c);
				else if (c.s.since + m > GP_RUN_MAX)
					look(f, c);
				n.op = m == 1 ? OP_gp_put8 : m == 2 ? OP_gp_put16
				                                    : OP_gp_put32;
				n.a[1] = n.a[0];
				n.a[0] = mk_val(c.v, 0);
				n.a[2] = mk_imm(c.s.pend);
				f.aux[id] = 0;
				c.s.pend = (u8)(c.s.pend + m);
				c.s.since = (u8)(c.s.since + m);
				nb_keep(f, (u16)id);
				if (!ahead_at(S, f, b, i + 1))
					close(f, c);
				continue;
			}
			if (c.s.open && (k == GK_ACC || k == GK_HEAD))
			{
				f.vmap[id] = gp_map(f, id, c);
				c.s.acc = true;
			}
			nb_keep(f, (u16)id);
		}
		S.gi[b] = c.gi;
		//(the terminator : its ways , then itself)
		sc[0] = f.b[b].succ[0];
		sc[1] = f.b[b].succ[1];
		const u32 id = f.seq[i];
		const bool two = sc[1] != NIR_NOBLK && sc[0] != sc[1];
		if (sc[0] != NIR_NOBLK && !two && differ(c.s, S.in[sc[0]]))
			turn(f, c, S.in[sc[0]]);
		for (u32 k = 0; k < 2; k++)
			if (sc[k] != NIR_NOBLK)
			{
				pp_edge& w = S.e[2 * b + k];
				w.v = c.v;
				if (w.x == NIR_NOBLK)
					continue;
				pp_cur d = c;
				nb_at(f, w.x);
				turn(f, d, S.in[sc[k]]);
				nb_add(f, OP_br, T_NONE, mk_blk(sc[k]), 0, 0, 0, NIR_NOGI);
				w.v = d.v;
				nb_at(f, (u16)b);
				for (u32 q = 0, j = 0; q < 3; q++)
					if (okind(f.n[id].a[q]) == K_BLK && j++ == k)
						f.n[id].a[q] = mk_blk(w.x);
			}
		nb_keep(f, (u16)id);
		//(the ways as they were , for the heads after it)
		f.b[b].succ[0] = sc[0];
		f.b[b].succ[1] = sc[1];
	}
	for (u32 b = 0; b < nb; b++)
		if (f.rpoi[b] == NIR_NOBLK)
		{
			nb_at(f, (u16)b);
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				nb_keep(f, f.seq[i]);
		}
	nb_end(f);
	if (f.oflow)
		return;
	//the phis : a value a pred , in the order the preds have now
	nir_succ_from_terms(f);
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		const irb& x = f.b[b];
		bool moved = false;
		for (u32 k = 0; k < x.npred; k++)
			moved |= f.pred[x.pred_ofs + k] != S.op[S.op_ofs[b] + k];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			irn& n = f.n[f.seq[i]];
			const bool own = f.seq[i] == S.head[b];
			if (!own && !moved)
				continue;
			const u16 l = nir_pool(f, x.npred);
			for (u32 k = 0; k < x.npred; k++)
			{
				u32 q = f.pred[x.pred_ofs + k];
				const u32 from = q < nb ? q : f.pred[f.b[q].pred_ofs];
				if (own)
				{
					const u32 w = f.b[from].succ[0] != (q == from ? b : q);
					nir_pool(f, mk_val(f.rpoi[from] == NIR_NOBLK ? S.head[b] : S.e[2 * from + w].v, 0));
					continue;
				}
				u32 j = 0;
				while (S.op[S.op_ofs[b] + j] != from)
					j++;
				nir_pool(f, list_at(f, pool_idx(n.a[0]), j));
			}
			n.a[0] = mk_pool(l);
		}
	}
	if (f.oflow)
		return;
	//a phi of one position (and itself) is that one
	memset(S.rep, 0xFF, f.nn * sizeof(S.rep[0]));
	auto rep = [&](u32 v) {
		while (S.rep[v] != 0xFFFF)
			v = S.rep[v];
		return v;
	};
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = 0; b < nb; b++)
		{
			const u32 h = S.head[b];
			if (!h || S.rep[h] != 0xFFFF || f.rpoi[b] == NIR_NOBLK)
				continue;
			const u32 l = pool_idx(f.n[h].a[0]);
			u32 one = h;
			bool ok = true;
			for (u32 k = 0; k < list_len(f, l); k++)
			{
				const u32 v = rep(val_id(list_at(f, l, k)));
				ok &= v == h || one == h || v == one;
				if (v != h)
					one = v;
			}
			if (!ok || one == h)
				continue;
			S.rep[h] = (u16)one;
			chg = true;
		}
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			if (S.rep[id] != 0xFFFF)
				continue;
			if (n.op == OP_phi && f.aux[id] == (SSA_PHI_HOME | S_GP))
				for (u32 k = 0, l = pool_idx(n.a[0]); k < list_len(f, l); k++)
					f.pool[l + 1 + k] = mk_val(rep(val_id(list_at(f, l, k))), 0);
			if (n.op >= OP_gp_put8 && n.op <= OP_gp_close)
				n.a[0] = mk_val(rep(val_id(n.a[0])), 0);
			const u32 l = f.vmap[id];
			for (u32 k = 0; l != NIR_NOSMAP && k < list_len(f, l); k++)
				if (vm_slot(f.pool[l + 1 + k]) == S_GP)
				{
					u64& w = f.pool[l + 1 + k];
					w = vm_ent(S_GP, vm_kind(w), mk_val(rep(val_id((opnd)w)), 0));
					k += vm_words(vm_kind(w)) - 1;
				}
			nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
	cfg_build(f);
}
const jit_pass P_pipe = { "pipe", pipe_run, P_MIR | P_SSA, 0, P_USES };

//w/ nopass alloc , a function made for the allocator (behind P_ossa , the position has a name) : closed in front of the heads it
//is held over , open again behind them , as far back as the bytes that weren't counted yet
static opnd gp_of(const nfn& f, u32 id, u32* o)
{
	const u32 l = f.vmap[id];
	for (u32 k = 0; l != NIR_NOSMAP && k < list_len(f, l); k += vm_words(vm_kind(f.pool[l + 1 + k])))
		if (const u64 e = f.pool[l + 1 + k]; vm_slot(e) == S_GP)
		{
			*o = vm_kind(e) == VMK_ADD ? (u32)imm_val((opnd)f.pool[l + 2 + k]) : 0;
			return o_bare((opnd)e);
		}
	return 0;
}
static void pipe_off_run(nfn& f, const jit_profile&)
{
	u32 o;
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
		any = f.n[f.seq[i]].op == OP_gblk && gp_of(f, f.seq[i], &o);
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		opnd was = 0, now = 0;
		for (u32 i = blk_beg(f, b), e = blk_lim(f, b); i < e && !f.oflow; i++)
		{
			const u32 id = f.seq[i];
			for (u32 k = 0; k < kOps[f.n[id].op].na && was; k++)
				if (o_bare(f.n[id].a[k]) == was)
					f.n[id].a[k] = now;
			opnd p = f.n[id].op == OP_gblk || aot_acc_n(f.n[id].op) ? gp_of(f, id, &o) : 0;
			if (p && p == was)
			{
				//(a list may be another site's)
				p = now;
				if (f.n[id].op != OP_gblk)
				{
					f.vmap[id] = nir_pool(f, 1 + (o != 0));
					nir_pool(f, vm_ent(S_GP, o ? VMK_ADD : VMK_VAL, p));
					if (o)
						nir_pool(f, mk_imm((s32)o));
				}
			}
			if (!p || f.n[id].op != OP_gblk)
			{
				nb_keep(f, (u16)id);
				continue;
			}
			//its name , if another block reads it
			opnd s = f.n[val_id(p)].op == OP_ld_slot ? f.n[val_id(p)].a[0] : 0;
			for (u32 j = blk_beg(f, b); j < e && !s; j++)
				if (f.n[f.seq[j]].op == OP_st_slot && slot_of(f.n[f.seq[j]].a[0]) >= S_SYN0 && f.n[f.seq[j]].a[1] == p)
					s = f.n[f.seq[j]].a[0];
			nb_add(f, OP_gp_close, T_NONE, p, mk_imm((s32)o), 0, 0, NIR_NOGI);
			f.vmap[id] = NIR_NOSMAP;
			nb_keep(f, (u16)id);
			was = f.n[val_id(p)].op == OP_ld_slot || !was ? p : was;
			now = mk_val(nb_add(f, OP_gp_open, T_I32, 0, 0, 0, 0, f.gidx[id]), 0);
			if (o)
				now = mk_val(nb_add(f, OP_gp_adv, T_I32, now, mk_imm(-(s32)o), 0, 0, f.gidx[id]), 0);
			if (s)
				nb_add(f, OP_st_slot, T_I32, s, now, 0, 0, f.gidx[id]);
		}
	}
	nb_end(f);
}
const jit_pass P_pipe_off = { "pipe_off", pipe_off_run, P_MIR, 0, P_USES | P_CFG };

//---- the validator ----
struct pv_at
{
	bool seen, open, acc;
	u32 pend, since;
	u16 v;//the position , ssa only
};
static bool is_pos(u32 op)
{
	return op == OP_gp_open || op == OP_gp_adv || op == OP_gp_chk || op == OP_a32_gpos || op == OP_a32_gpadv || op == OP_a32_gpchk;
}
//operand o is the position : in ssa the value itself , after it one that comes from a row that makes one or out of a name
static bool pv_is(const nfn& f, opnd o, const pv_at& a)
{
	if (okind(o) != K_VAL)
		return false;
	u32 id = val_id(o);
	if (f.props & P_SSA)
		return id == a.v;
	while (f.n[id].op == OP_h_copy && okind(f.n[id].a[0]) == K_VAL)
		id = val_id(f.n[id].a[0]);
	const u32 op = f.n[id].op;
	//(which one : aot_alloc_valid's to say)
	if (f.props & P_GRA)
		return true;
	return is_pos(op) || op == OP_h_fill || ((op == OP_ld_slot || op == OP_h_ldctx || op == OP_h_pinrd) && slot_of(f.n[id].a[0]) >= S_SYN0);
}
//an H access , one that may fault : its position (0 : none) and offset (one at a constant address has it too)
static bool h_acc(const nfn& f, u32 id, opnd* p, u32* o)
{
	const irn& n = f.n[id];
	const bool h = n.op >= OP_a32_hld8 && n.op <= OP_a32_hst64;
	if (!h && !(n.op >= OP_a32_fld8 && n.op <= OP_a32_fst32) && !(n.op >= OP_a32_fmld && n.op <= OP_a32_fmst2))
		return false;
	*p = n.a[kOps[n.op].na - 1];
	*o = h ? hma_go(f.pool[f.aux[id]]) : f.aux[id] >> FMA_GO_SHIFT;
	return true;
}
static u32 pv_fl(const nfn& f, u32 id)
{
	const u32 op = h_was(f.n[id].op);
	if (op == OP_gchg || op == OP_h_gchg || op == OP_gcyc || op == OP_a32_gcyc || op == OP_a32_fchg)
		return 0;
	if (op == OP_a32_evcall || op == OP_a32_evcallv)
		return kOps[(u32)(f.pool[f.aux[id]] >> 32)].fl & GP_SEEN;
	if (op >= OP_a32_gst8 && op <= OP_a32_gpw32)
		return OF_CALL;
	if (op == OP_a32_accis)
		return 0;//(its tail is the end)
	if (op >= OP_a32_mld8 && op <= OP_a32_mst32)
		return OF_CALL;
	if (op == OP_a32_gptst || op == OP_a32_gpopen || op == OP_a32_gpclose || op == OP_a32_al4g || op == OP_a32_al4)
		return OF_CALL;
	return kOps[op].fl & GP_SEEN;
}
//two to four pairs , the guest's order has each of them , the word somebody wants is one
static bool cp_ok(const nfn& f, u32 id)
{
	const u32 n = 2 * gpcp_n(f.aux[id]);
	u32 m = 0;
	for (u32 k = 0; k < n && k < 8; k++)
		m |= 1u << gpcp_ord(f.n[id].a[2], k);
	return (n == 4 || n == 6 || n == 8) && m == (1u << n) - 1 && (f.n[id].op == OP_a32_gpcp ? !(f.aux[id] >> 20) : gpcp_w(f.aux[id]) < n && gpcp_w2(f.aux[id]) < n && (f.n[id].op == OP_a32_gpcps || !(f.aux[id] >> 23)));
}
static const char* pv_step(const nfn& f, u32 id, pv_at& a)
{
	const irn& n = f.n[id];
	opnd p = 0;
	u32 o = 0;
	bool acc = ((kOps[n.op].fl & GP_SEEN) && aot_acc_n(n.op)) || n.op == OP_gblk || h_was(n.op) == OP_h_gblk, in = false;
	if (const u32 l = f.vmap ? f.vmap[id] : NIR_NOSMAP; l != NIR_NOSMAP)
		for (u32 k = 0; k < list_len(f, l); k++)
		{
			const u64 e = f.pool[l + 1 + k];
			if (vm_slot(e) == S_GP)
			{
				p = (opnd)e;
				o = vm_kind(e) == VMK_ADD ? (u32)imm_val((opnd)f.pool[l + 2 + k]) : 0;
			}
			k += vm_words(vm_kind(e)) - 1;
		}
	acc |= h_acc(f, id, &p, &o);
	if (const u32 l = (f.props & P_GRA) && f.smap ? f.smap[id] : NIR_NOSMAP; l != NIR_NOSMAP)
		for (u32 k = 0; k < f.pool[l]; k += sm_words(sm_kind(f.pool[l + 1 + k])))
			if (const u64 e = f.pool[l + 1 + k]; sm_slot(e) == S_GP)
			{
				in = true;
				o = sm_kind(e) == SMK_ADD ? (u32)f.pool[l + 2 + k] : 0;
			}
	if (p || in)
	{
		if (!a.open)
			return "a position while none is open";
		//(a load may stand behind writes its guest insn doesn't have yet : it says so , they are written once more then)
		const bool less = !in && ((n.op >= OP_a32_hld8 && n.op <= OP_a32_hld32) || (n.op >= OP_a32_fld8 && n.op <= OP_a32_fld32)) && o <= a.pend && a.pend - o <= a.since;
		if ((p && !pv_is(f, p, a)) || (o != a.pend && !less))
			return "it isn't the position";
		a.acc |= acc;
		return 0;
	}
	const bool cp = n.op >= OP_a32_gpcp && n.op <= OP_a32_gpcps;
	const u32 w = cp ? 8 * gpcp_n(f.aux[id]) : put_n(n.op);
	if (n.op == OP_nt_open || n.op == OP_a32_ntopen)
		return !a.open ? "none is open" : !pv_is(f, n.a[0], a) ? "it isn't the position"
		                                  : a.pend             ? "a gap in the bytes"
		                                                       : 0;
	const bool own = cp || (n.op >= OP_gp_open && n.op <= OP_gp_close) || (n.op >= OP_a32_gpos && n.op <= OP_a32_gpend);
	if (!own)
		return a.open && (acc || pv_fl(f, id)) ? "may look at gp_fill" : 0;
	if (n.op == OP_gp_open || n.op == OP_a32_gpos)
	{
		if (a.open)
			return "one is open";
		a = { true, true, false, 0, 0, (u16)id };
		return 0;
	}
	if (!a.open)
		return "none is open";
	if (!pv_is(f, n.a[cp], a))
		return "it isn't the position";
	a.acc |= cp;
	if (w)
	{
		const u32 o = cp ? gpcp_pos(n.a[2]) : (u32)imm_val(n.a[2]);
		//(over what was written since the last look)
		if (n.op == OP_a32_gps32 && o + w <= a.pend && a.pend - o <= a.since)
			return 0;
		if (o != a.pend)
			return "a gap in the bytes";
		if (cp && !cp_ok(f, id))
			return "a copy that isn't each word once";
		a.pend += w;
		a.since += w;
		return a.since > GP_RUN_MAX ? "too far w/o a look" : 0;
	}
	const bool done = n.op == OP_gp_done || n.op == OP_a32_gpdone;
	const u32 m = done ? 0 : (u32)imm_val(n.a[1]);
	if (n.op == OP_gp_adv || n.op == OP_a32_gpadv)
	{
		//(back : open again behind a head)
		if ((s32)m > (s32)a.pend)
			return "a gap in the bytes";
		a.pend -= m;
		a.v = (u16)id;
		return 0;
	}
	if (m != a.pend)
		return "a gap in the bytes";
	if (done && (a.since || a.acc))
		return "no look after a write or an access";
	a = { true, n.op == OP_gp_chk || n.op == OP_a32_gpchk, false, 0, 0, (u16)id };
	return 0;
}
bool aot_pipe_valid(const nfn& f, char* err, u32 errcap)
{
	static pv_at in[NIR_MAXB];
	static nv_at nt[NIR_MAXB];
	static u16 wl[NIR_MAXB];
	static bool on[NIR_MAXB];
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
	{
		const u32 op = f.n[f.seq[i]].op;
		opnd p = 0;
		u32 o;
		any = nv_row(op) || (op >= OP_gp_open && op <= OP_gp_close) || (op >= OP_a32_gpos && op <= OP_a32_gpend) || (h_acc(f, f.seq[i], &p, &o) && p);
	}
	if (!any)
		return true;
	memset(in, 0, f.nb * sizeof(in[0]));
	memset(nt, 0, f.nb * sizeof(nt[0]));
	memset(on, 0, f.nb);
	u32 n = 0;
	in[0].seen = true;
	wl[n++] = 0;
	while (n)
	{
		const u32 b = wl[--n];
		on[b] = false;
		pv_at a = in[b];
		nv_at q = nt[b];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 was = a.since;
			const char *e = pv_step(f, f.seq[i], a), *t = e ? 0 : nv_step(f, f.seq[i], q, a.since > was ? a.since - was : 0);
			if (e || t)
			{
				snprintf(err, errcap, "%%%u %s: %s : %s", f.seq[i], op_name(f.n[f.seq[i]].op), e ? "the pipe's position" : "a note", e ? e : t);
				return false;
			}
		}
		if (const char* e = nv_out(q))
		{
			snprintf(err, errcap, "b%u: a note : %s", b, e);
			return false;
		}
		for (u32 k = 0; k < 2; k++)
		{
			const u32 t = f.b[b].succ[k];
			if (t == NIR_NOBLK)
				continue;
			pv_at c = a;
			if (!c.open)
				c.v = 0;
			else if (f.props & P_SSA)
			{
				u32 j = 0;
				while (j < f.b[t].npred && f.pred[f.b[t].pred_ofs + j] != b)
					j++;
				for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && (kOps[f.n[f.seq[i]].op].fl & OF_PHI); i++)
				{
					const opnd v = list_at(f, pool_idx(f.n[f.seq[i]].a[0]), j);
					if (okind(v) == K_VAL && val_id(v) == a.v)
						c.v = f.seq[i];
				}
			}
			else
				c.v = 0;
			pv_at& x = in[t];
			if (x.seen && (x.open != c.open || (c.open && (x.pend != c.pend || x.v != c.v))))
			{
				snprintf(err, errcap, "b%u to b%u: the pipe's position : not as on the other ways", b, t);
				return false;
			}
			bool chg = false;
			if (const char* e = nv_meet(nt[t], q, !x.seen, &chg))
			{
				snprintf(err, errcap, "b%u to b%u: a note : %s", b, t, e);
				return false;
			}
			if (x.seen && x.since >= c.since && (x.acc || !c.acc) && !chg)
				continue;
			c.since = x.seen && x.since > c.since ? x.since : c.since;
			c.acc |= x.acc;
			x = c;
			if (!on[t])
			{
				on[t] = true;
				wl[n++] = (u16)t;
			}
		}
	}
	return true;
}

//---- select ----
//(before the access's rows : its position in a register)
opnd a32_sel_gp(sctx& S, u32 id, u32* o)
{
	const nfn& f = *S.f;
	const u32 l = f.vmap[id];
	for (u32 k = 0; l != NIR_NOSMAP && k < list_len(f, l); k++)
	{
		const u64 e = f.pool[l + 1 + k];
		if (vm_slot(e) != S_GP)
		{
			k += vm_words(vm_kind(e)) - 1;
			continue;
		}
		*o = vm_kind(e) == VMK_ADD ? (u32)imm_val((opnd)f.pool[l + 2 + k]) : 0;
		return s_reg(S, (opnd)e, T_I32);
	}
	return 0;
}
//the rows made for it , from node n0 on
void a32_sel_gp_to(sctx& S, u32 n0, opnd p, u32 o)
{
	nfn& f = *S.f;
	opnd q;
	u32 x;
	for (u32 id = n0; id < f.nn; id++)
		if (h_acc(f, id, &q, &x))
		{
			f.n[id].a[kOps[f.n[id].op].na - 1] = p;
			f.aux[id] |= o << FMA_GO_SHIFT;
		}
}
static bool sel_gp(sctx& S, u32 id, const irn& n)
{
	const u16 h = (u16)(n.op - OP_gp_open + OP_a32_gpos);
	const bool put = put_n(n.op) != 0;
	const opnd p = n.op == OP_gp_open ? 0 : s_reg(S, n.a[0], T_I32), v = put ? s_reg(S, n.a[1], T_I32) : n.a[1];
	const u16 r = s_add(S, h, kOps[n.op].nr ? (u8)T_I32 : (u8)T_NONE, p, v, n.a[2], 0);
	if (kOps[n.op].nr)
		s_def(S, id, 0, vo(r));
	return true;
}
void a32_sel_pipe_reg(sel_reg_fn* reg)
{
	static_assert(OP_a32_gpend - OP_a32_gpos == OP_gp_close - OP_gp_open && OP_a32_gpchk - OP_a32_gpos == OP_gp_chk - OP_gp_open, "a row each , in order");
	for (u32 op = OP_gp_open; op <= OP_gp_close; op++)
		reg(op, sel_gp);
}

//---- emit ----
static void e_fill(cbuf& c, u32 q)
{
	a_sub(c, A32_IP, A32_BASE, a_reg(q));
	a_str(c, A32_IP, A32_BASE, CTX_OFS(gp_fill));
}
static void e_pos(cbuf& c, u32 r)
{
	a_ldr(c, r, A32_BASE, CTX_OFS(gp_fill));
	a_sub(c, r, A32_BASE, a_reg(r));
}
//p + k in r , two insns at most (k < 64 kb) , or p itself
static u32 e_addk(cbuf& c, u32 r, u32 p, s32 k)
{
	const auto add = [&](u32 b, u32 v) {
		if (k < 0)
			a_sub(c, r, b, a_imm(v));
		else
			a_add(c, r, b, a_imm(v));
	};
	const u32 u = (u32)(k < 0 ? -k : k);
	if (!u)
		return p;
	const bool one = a32_modimm(u) >= 0;
	add(p, one ? u : u & 0xFF);
	if (!one)
		add(r, u & ~0xFFu);
	return r;
}
bool a32_emit_pipe(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op >= OP_a32_gpcp && n.op <= OP_a32_gpcps)
	{
		//(both go down , the last word is the lowest)
		const u32 k = gpcp_n(f.aux[id]), d = n.op == OP_a32_gpcps ? 0 : 27;
		const s32 o = CTX_OFS(gp_buf) + GP_BUF_SIZE - (s32)(8 * k) - (s32)gpcp_pos(n.a[2]);
		const u32 p = e_addk(c, A32_IP, hreg_of(f, n.a[0]), 4 - (s32)(8 * k) - (s32)(s16)f.aux[id]);
		if (E.nat)
		{
			//(in another order than they lie)
			u8 ord[4] = { 0, 0, 0, 0 };
			bool in = true;
			for (u32 i = 0; i < 2 * k; i++)
			{
				in &= gpcp_ord(n.a[2], i) == i;
				ord[i / 2] |= (u8)(gpcp_ord(n.a[2], i) << (i & 1) * 4);
			}
			e_fault(E, id, FMF_POS | hreg_of(f, n.a[1]) << 8, gpcp_pos(n.a[2]), in ? 0 : ord);
		}
		a_vld1n(c, d, k, p);
		a_vst1n(c, d, k, e_addk(c, A32_IP, hreg_of(f, n.a[1]), o));
		if (const u32 q = 2 * k - 1 - gpcp_w(f.aux[id]); n.op == OP_a32_gpcpw)
			a_vmov_rd(c, dreg(f, id), d + q / 2, q & 1);
		return true;
	}
	if (n.op < OP_a32_gpos || n.op > OP_a32_gpend)
		return false;
	if (n.op == OP_a32_gpos)
	{
		e_pos(c, dreg(f, id));
		return true;
	}
	const u32 p = hreg_of(f, n.a[0]), sz = put_n(n.op);
	if (sz)
	{
		const s32 o = CTX_OFS(gp_buf) + GP_BUF_SIZE - (s32)sz - imm_val(n.a[2]);
		u32 v = hreg_of(f, n.a[1]), b = p;
		s32 k = o;
		if (hcls_of(f, n.a[1]) == A32C_S)
		{
			a_vmov_rs(c, A32_IP, v);
			v = A32_IP;
		}
		if (sz == 2)
		{
			//past strh's reach
			k = o & 0xFF;
			b = A32_IP;
			a_add(c, b, p, a_imm((u32)(o - k)));
		}
		if (!(sz == 4 ? a_str(c, v, b, k) : sz == 2 ? a_strh(c, v, b, k)
		                                            : a_strb(c, v, b, k)))
			e_fail(E, "a byte out of reach", id);
		return true;
	}
	const s32 k = n.op == OP_a32_gpdone ? 0 : imm_val(n.a[1]);
	if (n.op == OP_a32_gpdone)
		e_fill(c, p);
	else if (n.op == OP_a32_gpend)
	{
		const u32 cb = e_cold(E, ECK_PIPE, id);
		if (cb >= ECOLD_MAX)
			return true;
		//(early , unless the position is there itself)
		if (p != A_LR)
			a_ldr(c, A_LR, A32_BASE, CTX_OFS(gp_lim));
		a_sub(c, A32_IP, A32_BASE, a_reg(p));
		if (p == A_LR)
			a_ldr(c, A_LR, A32_BASE, CTX_OFS(gp_lim));
		if (k)
			a_add(c, A32_IP, A32_IP, a_imm((u32)k));
		a_str(c, A32_IP, A32_BASE, CTX_OFS(gp_fill));
		a_cmp(c, A32_IP, a_reg(A_LR));
		e_cold_br(E, cb, AC_CS);
		E.cold[cb].back = c.len;
	}
	else
	{
		const u32 q = dreg(f, id), cb = n.op == OP_a32_gpchk ? e_cold(E, ECK_PIPE, id) : 0;
		if (cb >= ECOLD_MAX)
			return true;
		if (k < 0)
			a_add(c, q, p, a_imm((u32)-k));
		else if (k)
			a_sub(c, q, p, a_imm((u32)k));
		else if (q != p)
			a_mov(c, q, a_reg(p));
		if (n.op == OP_a32_gpadv)
			return true;
		//gp_lim <= gp_fill
		a_ldr(c, A32_IP, A32_BASE, CTX_OFS(gp_lim));
		a_add(c, A32_IP, A32_IP, a_reg(q));
		a_cmp(c, A32_IP, a_reg(A32_BASE));
		e_cold_br(E, cb, AC_LS);
		E.cold[cb].back = c.len;
	}
	return true;
}
void a32_emit_pipe_tail(ectx& E, u32 i)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	const u32 id = E.cold[i].id;
	const bool chk = f.n[id].op == OP_a32_gpchk;
	if (chk)
		e_fill(c, dreg(f, id));
	if (E.nat)
		an_c_gp(E, id, false);
	else if (E.tmode)
		a_udf(c, 0xA5F);
	else
		rt_a32_gpburst(*E.b, OP_gp_w32, 0, f.gidx[id], jit_rem_at(f, id));
	if (chk)
		e_pos(c, dreg(f, id));
	if (!a_b(c, c.at + E.cold[i].back))
		e_fail(E, "a cold tail out of reach", id);
}
