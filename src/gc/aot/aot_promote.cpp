//P_promote (M , ssa) : guest slots are values . the lifter , cse and dse leave the context right at every block's end ; here
//  a load      of a slot whose value is known goes
//  a store     goes , the value is dirty : in the value map of every site it reaches where the guest may go on (nir.h VMK_*)
//  is made     where somebody reads the context : a call , for what the callee reads or changes , a ret , for what the callers
//              want , whatever nothing is known of . there , or before the loops around it that don't change the slot
//  phis        where ways meet w/ two values of a slot somebody wants later . a way that has it in the context only : a load at
//              its end , or a store at the others' , what runs less often
//  compares    dse's (made at the exit only) are entries of two values , so is any whose so is the slot's
//a slot is clean (the context has it) or dirty at each point , w/ a value or (clean only) without
#include "aot_opt.h"
#include "aot_alloc.h"
#include "aot_hsave.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include "gc/jit/pins.h"
#include "gc/jit/hreg.h"
#include <time.h>
#include <algorithm>

//slots before this one and xer's byte count are values , the rest (fpscr , modes) stay loads
#define PR_N S_FPSCR
#define PR_MAXPHI 30000
#define PR_MAXH 4096//lists looked up

aot_alloc_stats alloc_st;

u64 aot_now()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

struct pr_phi
{
	u16 id, b, s;
};
enum : u8
{
	PC_TAIL = 1 << 0,//its caller's caller is where it goes back to
	PC_TOLD = 1 << 1//its lr is the map's only
};
struct pr_st
{
	sset lin[NIR_MAXB], def[NIR_MAXB], clob[NIR_MAXB], rd[NIR_MAXB];//live into a block ; in it , of a loop's head : in the loop
	sset din[NIR_MAXB], dout[NIR_MAXB];//dirty
	sset lst[NIR_MAXB];//a loop's head : stored before it
	sset use[NIR_MAXB];//loaded later , before it is written
	sset want[NIR_MAXB];//lin , but for who only reads it by a phi at the block's head
	u32 w[NIR_MAXB];
	u16 term[NIR_MAXB], from[NIR_MAXB];
	u16 opred[NIR_MAXPRED], onp[NIR_MAXB];
	u32 oofs[NIR_MAXB];
	aot_loops lp;
	u16 ci[NIR_MAXN];//a call's place in after , put , fl
	sset after[NIR_MAXG];//wanted when it is back
	sset put[NIR_MAXG];//passed in registers (cv_put) , not in the context
	u8 fl[NIR_MAXG];//PC_*
	bool told;//its own lr is its caller's map's only
	u32 ph0[NIR_MAXB];//its first new phi
	opnd rep[NIR_MAXN][2];
	u16 maps[PR_MAXH];
};
static pr_st P;
static opnd vout[NIR_MAXB][PR_N];
static opnd cv[PR_N];
static sset cd;
static pr_phi ph[PR_MAXPHI];
static u32 nph;

static sset ss_and(const sset& a, const sset& b)
{
	return sset{ { a.m[0] & b.m[0], a.m[1] & b.m[1] } };
}
static sset ss_mine()
{
	return sset{ { ~0ull, (1ull << (PR_N - 64)) - 1 } };
}
template<typename T>
static void ss_each(const sset& x, T fn)
{
	for (u32 k = 0; k < 2; k++)
		for (u64 m = x.m[k]; m; m &= m - 1)
			fn(64 * k + (u32)__builtin_ctzll(m));
}

//---- loops ----
void aot_loops_of(const nfn& f, aot_loops& l)
{
	static u16 wl[NIR_MAXB];
	memset(l.in, 0xFF, f.nb * sizeof(u16));
	memset(l.up, 0xFF, f.nb * sizeof(u16));
	//the inner heads first . a loop found before is walked over from its head
	for (u32 r = f.nrpo; r-- > 0;)
	{
		const u32 h = f.rpo[r];
		u32 n = 0;
		auto add = [&](u32 b) {
			//the outermost loop b is in so far
			u32 x = b;
			if (l.in[b] != NIR_NOBLK)
				for (x = l.in[b]; l.up[x] != NIR_NOBLK;)
					x = l.up[x];
			if (x == h)
				return;
			if (l.in[b] == NIR_NOBLK)
				l.in[b] = (u16)h;
			else
				l.up[x] = (u16)h;
			wl[n++] = (u16)x;
		};
		for (u32 k = 0; k < f.b[h].npred; k++)
		{
			const u32 p = f.pred[f.b[h].pred_ofs + k];
			if (f.rpoi[p] == NIR_NOBLK || !cfg_dom(f, h, p))
				continue;
			l.in[h] = (u16)h;
			add(p);
		}
		while (n)
		{
			const u32 b = wl[--n];
			for (u32 k = 0; k < f.b[b].npred; k++)
				if (f.rpoi[f.pred[f.b[b].pred_ofs + k]] != NIR_NOBLK && cfg_dom(f, h, f.pred[f.b[b].pred_ofs + k]))
					add(f.pred[f.b[b].pred_ofs + k]);
		}
	}
}
bool aot_in_loop(const aot_loops& l, u32 b, u32 h)
{
	for (u32 x = l.in[b]; x != NIR_NOBLK; x = l.up[x])
		if (x == h)
			return true;
	return false;
}

//---- what an op wants of the context ----
struct pr_op
{
	sset st;//has to be there (stored)
	sset map;//told in the map
	sset clob;//somebody else's after it
	bool site;
};
//what the guest may read if it goes on at an event's head
static sset ev_live(u32 gi)
{
	sset x = ss_all();
	if (gdead_strict || gi >= NIR_MAXG)
		return x;
	const u64* g = gd_live(gi);
	x.m[0] = g[0] | (jit_irq_regs ? ~0ull : 0);
	x.m[1] &= g[1] | (jit_irq_regs ? ~(((1ull << (S_SO + 1 - S_CR)) - 1) << (S_CR - 64)) : 0);
	return x;
}
//.. behind a test at the head of pc
static sset miss_live(const nfn& f, u32 pc)
{
	sset x = ss_none();
	bool any = false;
	for (u32 g = 0; g < f.ng; g++)
		if (f.g[g].gpc == pc)
		{
			ss_or(x, ev_live(g));
			any = true;
		}
	return any ? x : ss_all();
}
//what the interpreter reads , writes for word w (more than the gprs and fprs : anything)
static sset interp_set(u32 w, bool def)
{
	const u32 g = gisa::decode(w);
	sset r = ss_all();
	if (g >= gisa::GOP_INVALID)
		return r;
	const gisa::defuse d = gisa::ud(g, w);
	r.m[0] = def ? d.def.gprs | (u64)d.def.fps0 << 32 : d.use.gprs | (u64)d.use.fps0 << 32;
	r.m[1] = (r.m[1] & ~0xFFFFFFFFull) | (def ? d.def.fps1 : d.use.fps1);
	return r;
}
//the fields an event's map makes by compares of slots (P_dse) , NIR_NOSMAP none
static u32 lazy_of(const nfn& f, u32 id)
{
	const u32 gi = f.gidx[id];
	return f.n[id].op == OP_gblk && f.lzg && gi < NIR_MAXG ? f.lzg[gi] : (u32)NIR_NOSMAP;
}
//where it may leave , in a call too : the frames' saves , its own and those above , are found by r1
static bool saves_r1()
{
	return aot_cur.p && !(aot_cur.nopass & ANP_HSAVES);
}
static pr_op op_set(const nfn& f, u32 id)
{
	pr_op r = { ss_none(), ss_none(), ss_none(), false };
	const irn& n = f.n[id];
	const u32 fl = kOps[n.op].fl;
	switch (n.op)
	{
	case OP_gblk:
		r.map = ev_live(f.gidx[id]);
		r.site = true;
		//(those slots are read there too , by nobody else maybe)
		if (const u32 z = lazy_of(f, id); z != NIR_NOSMAP)
			for (u32 j = 0; j < f.pool[z]; j += 2)
			{
				const u32 c = sm_loc(f.pool[z + 1 + j]);
				ss_add(r.map, c & 0xFF);
				if (!(c >> 9 & 1))
					ss_add(r.map, sm_slot(f.pool[z + 2 + j]));
				if (c >> 10 & 2)
					ss_add(r.map, S_SO);
			}
		return r;
	case OP_exit:
		r.map = imm_val(n.a[0]) == EK_PRECOND ? miss_live(f, f.aux[id]) : ss_all();
		r.site = true;
		return r;
	case OP_exit_npc:
	case OP_exit_ind:
	case OP_chk_npc:
	case OP_al4:
		r.map = ss_all();
		r.site = true;
		return r;
	case OP_gchg:
	case OP_gp_w8:
	case OP_gp_w16:
	case OP_gp_w32:
	case OP_st_slot:
	case OP_ld_slot:
		return r;
	case OP_interp:
		r.st = ss_all();
		r.clob = interp_set(f.aux[id], true);
		//(there is no word of an lr nobody is given : what the insn doesn't look at is told only)
		if (P.told && !gd_reads_all(f.mtag, gisa::decode(f.aux[id]), f.aux[id]))
		{
			r.st = interp_set(f.aux[id], false);
			//(what it writes it may write in part)
			ss_or(r.st, r.clob);
			ss_andn(r.map = ss_all(), r.st);
			r.site = true;
		}
		return r;
	//(their cold way is the interpreter , fpscr is no value here . fpxc's cr field is stored behind it)
	case OP_fpx2:
	case OP_fpx2r:
	case OP_fpx2s:
	case OP_fpx2n:
	case OP_fpx1:
	case OP_fpx1n:
	case OP_fpx1i:
	case OP_fpxc:
		r.st = interp_set(f.aux[id], false);
		r.clob = interp_set(f.aux[id], true);
		r.st.m[1] &= 0xFFFFFFFF;
		r.clob.m[1] &= 0xFFFFFFFF;
		if (n.op == OP_fpxc)
			ss_add(r.clob, S_CR + (f.aux[id] >> 23 & 7));
		return r;
	}
	if (const ir_eff* e = nir_known_eff(f, id))
	{
		const sset& ps = P.put[P.ci[id]];
		sset want = e->in;
		if (!(fl & OF_TERM))
		{
			sset a = ss_all();
			const u32 gi = f.gidx[id];
			if (gi < NIR_MAXG)
				a = ss_and(a, sset{ { gd_after(gi)[0], gd_after(gi)[1] } });
			//(a tail call : the ret behind it says what)
			ss_or(a, P.after[P.ci[id]]);
			ss_andn(a, e->def);
			//(passed in a register : still the caller's if nobody in there writes it)
			ss_andn(a, ss_and(ps, e->chg));
			sset in = e->in;
			ss_andn(in, ps);
			want = in;
			ss_or(want, a);
			if (saves_r1() && !ss_has(ps, S_GPR + 1))
				ss_add(want, S_GPR + 1);
			r.map = want;
			r.st = ss_and(e->chg, want);
			r.clob = e->out;
			ss_or(r.st, in);
			r.site = true;
			if (P.fl[P.ci[id]] & PC_TAIL)
			{
				//(nothing is done behind it . an lr neither of the two is given : who called knows it)
				r.st = want;
				if (P.told && (P.fl[P.ci[id]] & PC_TOLD))
					ss_del(r.st, S_LR);
			}
			else if (P.fl[P.ci[id]] & PC_TOLD)
			{
				ss_add(r.map, S_LR);
				ss_del(r.st, S_LR);
				//(it may have saved it)
				if (!ss_has(e->out, S_LR))
					ss_del(r.clob, S_LR);
			}
			ss_andn(r.map, r.st);
			return r;
		}
		ss_or(r.st, e->in);
		ss_andn(r.st, ps);
		return r;
	}
	//(C that looks at no register , mmio and icbi : the lifter has nothing right for it either)
	if (fl & (OF_EXIT | OF_SYNC | OF_TRAP | OF_SLOTR | OF_SLOTW))
		r.st = ss_all();
	if (n.op == OP_call || n.op == OP_call_ind || (fl & OF_SLOTW))
		r.clob = ss_all();
	return r;
}
static pr_op op_of(const nfn& f, u32 id)
{
	pr_op r = op_set(f, id);
	if (!r.site || nir_known_eff(f, id))
		return r;
	if (saves_r1())
		ss_add(r.map, S_GPR + 1);
	if (!aot_cur.hs)
		return r;
	//(so is the lr it was entered with , as long as it has it : who comes back in goes back there , an_run)
	if (const u32 k = aot_cur.p ? aot_hs_find(*aot_cur.p, aot_cur.fn, S_LR) : AOT_NONE; k != AOT_NONE)
		if (const aot_hpt* x = aot_hs_site(f, id, f.n[id].op == OP_exit ? f.aux[id] : AOT_NONE); x && !(x->own >> k & 1))
			ss_add(r.map, S_LR);
	return r;
}
//(what is needed of slot s in the context or as its value later , backward)
static void live_op(const nfn& f, u32 id, sset& l)
{
	const irn& n = f.n[id];
	if (n.op == OP_st_slot || n.op == OP_ld_slot)
	{
		n.op == OP_st_slot ? ss_del(l, slot_of(n.a[0])) : ss_add(l, slot_of(n.a[0]));
		return;
	}
	if (const ir_eff* e = nir_known_eff(f, id))
	{
		P.after[P.ci[id]] = l;
		ss_andn(l, e->def);
	}
	const pr_op o = op_of(f, id);
	ss_or(l, o.st);
	ss_or(l, o.map);
}
static void flow(nfn& f)
{
	const u32 nb = f.nb;
	for (u32 b = 0; b < nb; b++)
		P.lin[b] = P.want[b] = P.def[b] = P.clob[b] = P.rd[b] = P.lst[b] = ss_none();
	u32 nc = 0;
	sset put = ss_none();
	u8 fl = 0;
	for (u32 i = 0; i < f.nseq && nc < NIR_MAXG; i++)
	{
		const u32 id = f.seq[i], op = f.n[id].op, gi = f.gidx[id];
		if (op == OP_cv_put)
		{
			if (cv_fl(f.aux[id]) & CVF_TOLD)
				fl = PC_TOLD;
			else if (!(cv_fl(f.aux[id]) & CVF_BOTH))
				ss_add(put, slot_of(f.n[id].a[0]));
		}
		if (!(kOps[op].fl & (OF_CALL | OF_TERM)))
			continue;
		if (nir_known_eff(f, id))
		{
			u32 j = i + 1;
			while (j < f.nseq && (kOps[f.n[f.seq[j]].op].fl & (OF_CALL | OF_TERM)) == 0)
				j++;
			if (op == OP_call && gi < f.ng && !(f.g[gi].word & 1) && j < f.nseq && f.n[f.seq[j]].op == OP_ret)
				fl |= PC_TAIL;
			P.put[nc] = put;
			P.fl[nc] = fl;
			P.ci[id] = (u16)nc++;
		}
		put = ss_none();
		fl = 0;
	}
	if (nc >= NIR_MAXG)
		return nir_fail(f, "too many calls");
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r];
			sset l = ss_none();
			for (u32 k = 0; k < 2; k++)
				if (f.b[b].succ[k] != NIR_NOBLK)
					ss_or(l, P.lin[f.b[b].succ[k]]);
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
				live_op(f, f.seq[i], l);
			P.want[b] = l;
			//(a phi that is a slot is a load of it on the ways here)
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
				if (const u32 h = f.aux[f.seq[i]] & ~SSA_PHI_HOME; (f.aux[f.seq[i]] & SSA_PHI_HOME) && h < S_GUEST_END)
					ss_add(l, h);
			chg |= !ss_eq(l, P.lin[b]);
			P.lin[b] = l;
		}
	}
	for (u32 b = 0; b < nb; b++)
		P.use[b] = ss_none();
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r];
			sset l = ss_none();
			for (u32 k = 0; k < 2; k++)
				if (f.b[b].succ[k] != NIR_NOBLK)
					ss_or(l, P.use[f.b[b].succ[k]]);
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				const irn& n = f.n[f.seq[i]];
				if (n.op == OP_st_slot)
					ss_del(l, slot_of(n.a[0]));
				else if (n.op == OP_ld_slot)
					ss_add(l, slot_of(n.a[0]));
				else
					ss_andn(l, op_of(f, f.seq[i]).clob);
			}
			chg |= !ss_eq(l, P.use[b]);
			P.use[b] = l;
		}
	}
	//a loop's : what is done in it or in one inside
	static sset d[NIR_MAXB][3];
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		sset* x = d[b];
		x[0] = x[1] = x[2] = ss_none();
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const irn& n = f.n[f.seq[i]];
			const u32 h = f.aux[f.seq[i]] & ~SSA_PHI_HOME;
			if (n.op == OP_st_slot)
				ss_add(x[0], slot_of(n.a[0]));
			else if (n.op == OP_phi && (f.aux[f.seq[i]] & SSA_PHI_HOME) && h < S_GUEST_END)
				ss_add(x[0], h);
			else
			{
				const pr_op o = op_of(f, f.seq[i]);
				ss_or(x[1], o.clob);
				ss_or(x[2], o.st);
			}
		}
		for (u32 h = P.lp.in[b]; h != NIR_NOBLK; h = P.lp.up[h])
		{
			ss_or(P.def[h], x[0]);
			ss_or(P.clob[h], x[1]);
			ss_or(P.rd[h], x[2]);
		}
	}
	//dirty at the ends , as if every value was known (the heads of loops ask before the ways back are made)
	const sset mine = ss_mine();
	for (u32 b = 0; b < nb; b++)
	{
		P.din[b] = P.dout[b] = ss_none();
		if (P.lp.in[b] != b)
			continue;
		P.lst[b] = P.rd[b];
		ss_andn(P.lst[b], P.def[b]);
		ss_or(P.lst[b], P.clob[b]);
		P.lst[b] = ss_and(P.lst[b], mine);
	}
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			sset x = ss_none();
			for (u32 k = 0; k < f.b[b].npred; k++)
				ss_or(x, P.dout[f.pred[f.b[b].pred_ofs + k]]);
			ss_andn(x, P.lst[b]);
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				const irn& n = f.n[f.seq[i]];
				if (n.op == OP_st_slot)
				{
					ss_add(x, slot_of(n.a[0]));
					continue;
				}
				const pr_op o = op_of(f, f.seq[i]);
				ss_andn(x, o.st);
				ss_andn(x, o.clob);
			}
			x = ss_and(x, mine);
			chg |= !ss_eq(x, P.dout[b]);
			P.dout[b] = x;
		}
	}
}

//---- values ----
static opnd plain(opnd o)
{
	return o_bare(o);
}
static opnd rep(const nfn& f, opnd o)
{
	while (okind(o) == K_VAL && P.rep[val_id(o)][val_res(o)])
		o = P.rep[val_id(o)][val_res(o)];
	return o;
}
static bool is_const(const nfn& f, opnd o, u32* v)
{
	if (okind(o) == K_VAL && f.n[val_id(o)].op == OP_const && !f.n[val_id(o)].a[0])
		*v = f.aux[val_id(o)];
	else if (okind(o) == K_IMM)
		*v = (u32)imm_val(o);
	else
		return false;
	return true;
}
static bool same(const nfn& f, opnd a, opnd b)
{
	u32 x, y;
	return a == b || (a && b && is_const(f, a, &x) && is_const(f, b, &y) && x == y);
}
static void put(nfn& f, u32 s, u16 gi)
{
	nb_add(f, OP_st_slot, slot_inf(s).ty, mk_slot(s), cv[s], 0, 0, gi);
	ss_del(cd, s);
}
static opnd have(nfn& f, u32 s)
{
	if (!cv[s])
		cv[s] = mk_val(nb_add(f, OP_ld_slot, slot_inf(s).ty, mk_slot(s), 0, 0, 0, NIR_NOGI), 0);
	return cv[s];
}

//---- maps ----
static u64 ent[2 * S_GUEST_END + 64];
static u32 nent;
static void add(u32 s, u32 k, opnd v, opnd b = 0)
{
	ent[nent++] = vm_ent(s, k, v);
	if (vm_words(k) == 2)
		ent[nent++] = b;
}
//the lr of the entry : where it returns to , the frames know
static bool is_lrin(const nfn& f, opnd v)
{
	return okind(v) == K_VAL && f.n[val_id(v)].op == OP_ld_slot && f.aux[val_id(v)] == AOT_LRIN;
}
//(so : it is at the way out what it is here)
static void add_val(const nfn& f, u32 s, bool so)
{
	const opnd v = cv[s];
	const irn* d = okind(v) == K_VAL ? &f.n[val_id(v)] : 0;
	u32 c;
	if (d && so && s >= S_CR && s < S_CR + 8 && (d->op == OP_cmp4s || d->op == OP_cmp4u) && okind(d->a[0]) == K_VAL && !is_const(f, d->a[0], &c) && same(f, plain(d->a[2]), cv[S_SO]))
		return add(s, d->op == OP_cmp4s ? VMK_CMPS : VMK_CMPU, plain(d->a[0]), plain(d->a[1]));
	if (d && d->op == OP_fcvt_sd && okind(d->a[0]) == K_VAL)
		return add(s, VMK_F32, plain(d->a[0]));
	if (d && d->op == OP_hpval)
		return add(s, VMK_HPTR, plain(d->a[1]), plain(d->a[0]));
	if (is_lrin(f, v))
		return add(s, VMK_RET, 0);
	add(s, VMK_VAL, v);
}
//the list (one there already if it is the same)
static u16 list_of(nfn& f)
{
	u64 h = nent;
	for (u32 i = 0; i < nent; i++)
		h = (h ^ ent[i]) * 0x9E3779B97F4A7C15ull, h ^= h >> 29;
	u16& at = P.maps[h % PR_MAXH];
	if (at != NIR_NOSMAP && f.pool[at] == nent && !memcmp(&f.pool[at + 1], ent, nent * sizeof(u64)))
		return at;
	if (f.npool + nent + 1 > f.maxpool)
	{
		f.oflow = 1;
		return NIR_NOSMAP;
	}
	at = nir_pool(f, nent);
	for (u32 i = 0; i < nent; i++)
		nir_pool(f, ent[i]);
	return at;
}
static void site(nfn& f, u32 id, const sset& map, bool so)
{
	nent = 0;
	//(another pass's : the pipe's position)
	if (const u32 l = f.vmap[id]; l != NIR_NOSMAP)
		for (u32 j = 0; j < list_len(f, l); j++)
		{
			u64 e = f.pool[l + 1 + j];
			const u32 k = vm_kind(e), s = vm_slot(e);
			const opnd v = rep(f, (opnd)e), b = vm_words(k) == 2 ? rep(f, (opnd)f.pool[l + 1 + ++j]) : 0;
			add(s, k, v, b);
		}
	sset m = ss_and(map, cd);
	//(an so nobody reads any more isn't told : the slot has an old one)
	so &= !ss_has(cd, S_SO) || ss_has(map, S_SO);
	const u32 z = lazy_of(f, id);
	for (u32 j = 0; z != NIR_NOSMAP && j < f.pool[z]; j += 2)
	{
		const u64 e = f.pool[z + 1 + j], b = f.pool[z + 2 + j];
		const u32 s = sm_slot(e), c = sm_loc(e), w = c >> 10 & 3;
		const opnd x = have(f, c & 0xFF), y = (c >> 9) & 1 ? imm_fits((s32)sm_slot(b)) ? mk_imm((s32)sm_slot(b)) : mk_pool(nir_pool(f, sm_slot(b))) : have(f, sm_slot(b));
		u32 k;
		//(nobody reads what was there before)
		ss_del(m, s);
		ss_del(cd, s);
		cv[s] = 0;
		if (!is_const(f, x, &k) && (w == 2 || (so && is_const(f, cv[S_SO], &k) && k == w)))
			add(s, (c >> 8) & 1 ? VMK_CMPU : VMK_CMPS, x, y);
		else
			//(an so the slot hasn't : the field itself)
			add(s, VMK_VAL, mk_val(nb_add(f, (c >> 8) & 1 ? OP_cmp4u : OP_cmp4s, T_CR4, x, y, w == 2 ? have(f, S_SO) : mk_imm((s32)w), 0, NIR_NOGI), 0));
	}
	ss_each(m, [&](u32 s) { add_val(f, s, so); });
	f.vmap[id] = nent ? list_of(f) : (u16)NIR_NOSMAP;
}

//---- the blocks ----
static u32 edge_w(u32 p, u32 b, const nfn& f)
{
	return f.b[p].succ[1] == NIR_NOBLK || f.b[b].npred == 1 ? P.w[p] : P.w[p] / 2;
}
static void phi_at(nfn& f, u32 b, u32 s)
{
	if (nph >= PR_MAXPHI)
	{
		f.oflow = 1;
		return;
	}
	const u16 id = nb_add(f, OP_phi, slot_inf(s).ty, 0, 0, 0, SSA_PHI_HOME | s, NIR_NOGI);
	ph[nph++] = { id, (u16)b, (u16)s };
	cv[s] = mk_val(id, 0);
}
//what the slots hold at b's head
static void head(nfn& f, u32 b, u32 r)
{
	const irb& x = f.b[b];
	const u16* pr = f.pred + x.pred_ofs;
	bool lp = P.lp.in[b] == b;
	cd = ss_none();
	if (!r || !x.npred)
	{
		memset(cv, 0, sizeof(cv));
		return;
	}
	bool back = false;
	for (u32 k = 0; k < x.npred; k++)
	{
		back |= f.rpoi[pr[k]] >= r;
		lp &= f.rpoi[pr[k]] < r || cfg_dom(f, b, pr[k]);
	}
	if (x.npred == 1 && !back)
	{
		memcpy(cv, vout[pr[0]], sizeof(cv));
		cd = P.dout[pr[0]];
		return;
	}
	sset homed = ss_none(), again = ss_none();
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
	{
		const u32 h = f.aux[f.seq[i]] & ~SSA_PHI_HOME;
		if ((f.aux[f.seq[i]] & SSA_PHI_HOME) && h < PR_N)
		{
			cv[h] = mk_val(f.seq[i], 0);
			ss_add(homed, h);
		}
	}
	for (u32 s = 0; s < PR_N; s++)
	{
		const bool live = ss_has(P.lin[b], s), hm = ss_has(homed, s);
		bool d = false, eq = true, any = false, two = false;
		opnd v = 0;
		u64 wl = 0, ws = 0, wc = 0;//what the loads , the stores cost , the ways where the context has it
		for (u32 k = 0; k < x.npred; k++)
		{
			const u32 p = pr[k];
			if (f.rpoi[p] >= r)
			{
				d |= ss_has(P.dout[p], s);
				continue;
			}
			const opnd o = vout[p][s];
			eq &= !any || same(f, o, v);
			two |= any && o != v;
			v = o;
			any = true;
			if (!o)
				wl += edge_w(p, b, f);
			if (ss_has(P.dout[p], s))
			{
				d = true;
				ws += edge_w(p, b, f);
			}
			else
				wc += edge_w(p, b, f);
		}
		if (hm)
		{
			//(nobody wants it : the context hasn't got it all the same)
			if (d && !(ss_has(P.want[b], s) && (ss_has(P.lst[b], s) || (!back && wc > ws))))
				ss_add(cd, s);
			continue;
		}
		cv[s] = 0;
		if (!live)
			continue;
		if (back && (!lp || ss_has(P.clob[b], s)))
			continue;
		if (back && ss_has(P.def[b], s))
		{
			phi_at(f, b, s);
			if (d && !ss_has(P.lst[b], s))
				ss_add(cd, s);
			continue;
		}
		if (eq)
		{
			cv[s] = v;
			if (two)
				ss_add(again, s);
			if (d && v && !ss_has(P.lst[b], s))
				ss_add(cd, s);
			continue;
		}
		//(only the context's readers and maps want it : a register or a spill slot for that is no use , where a way has none)
		if (!d || ss_has(P.lst[b], s) || wl >= ws || (wl && !ss_has(P.use[b], s)))
			continue;
		phi_at(f, b, s);
		//(few ways to store it on : then it has a place already)
		if (wc <= ws)
			ss_add(cd, s);
	}
	//(a constant each way has its own node of : none of them is on all ways)
	ss_each(again, [&](u32 s) {
		u32 k = 0;
		if (is_const(f, cv[s], &k))
			cv[s] = mk_val(nb_add(f, OP_const, slot_inf(s).ty, 0, 0, 0, k, NIR_NOGI), 0);
	});
}
static void block(nfn& f, u32 b, u32 r)
{
	nb_at(f, (u16)b);
	u32 i = blk_beg(f, b);
	const u32 e = blk_lim(f, b);
	for (; i < e && f.n[f.seq[i]].op == OP_phi; i++)
		nb_keep(f, f.seq[i]);
	head(f, b, r);
	P.din[b] = cd;
	for (; i < e && !f.oflow; i++)
	{
		const u16 id = f.seq[i];
		irn& n = f.n[id];
		const op_info& o = kOps[n.op];
		for (u32 k = 0; k < o.na; k++)
			if ((o.ak[k] & ~AK_OPT) == AK_VAL && okind(n.a[k]) == K_VAL)
				n.a[k] = rep(f, plain(n.a[k]));
		//(looked at up to here , its values are in nobody's way)
		if (n.op == OP_rmk)
			continue;
		const u32 s = o.ak[0] == AK_SLOT ? slot_of(n.a[0]) : (u32)PR_N;
		if (n.op == OP_ld_slot && s < PR_N)
		{
			if (cv[s])
			{
				P.rep[id][0] = cv[s];
				continue;
			}
			cv[s] = mk_val(id, 0);
		}
		else if (n.op == OP_cv_get && (cv_fl(f.aux[id]) & CVF_BOTH) && s < PR_N)
			cv[s] = mk_val(id, 0);
		else if (n.op == OP_st_slot && s < PR_N)
		{
			opnd v = n.a[1];
			if (okind(v) == K_POOL)
				v = mk_val(nb_add(f, OP_const, n.ty, n.ty == T_F64 ? v : 0, 0, 0, n.ty == T_F64 ? 0 : (u32)f.pool[pool_idx(v)], f.gidx[id]), 0);
			if (same(f, v, cv[s]))
				continue;
			cv[s] = v;
			ss_add(cd, s);
			continue;
		}
		else if (n.op == OP_fcvt_ds && okind(n.a[0]) == K_VAL && f.n[val_id(n.a[0])].op == OP_fcvt_sd)
		{
			P.rep[id][0] = rep(f, f.n[val_id(n.a[0])].a[0]);
			continue;
		}
		else
		{
			const pr_op q = op_of(f, id);
			const sset st = ss_and(q.st, cd);
			ss_each(st, [&](u32 t) { put(f, t, f.gidx[id]); });
			if (q.site || f.vmap[id] != NIR_NOSMAP)
			{
				const ir_eff* const e = nir_known_eff(f, id);
				site(f, id, q.map, !ss_has(q.clob, S_SO) && !(e && ss_has(e->chg, S_SO)));
			}
			ss_andn(cd, q.clob);
			ss_each(ss_and(q.clob, ss_mine()), [&](u32 t) { cv[t] = 0; });
		}
		if (i + 1 == e)
			P.term[b] = id;
		else
			nb_keep(f, id);
	}
	memcpy(vout[b], cv, sizeof(cv));
	P.dout[b] = cd;
}
//the way from t's k-th to t : stores of what t takes as clean , the phis' operands , loads of those only the context has
static void edge(nfn& f, u32 t, u32 k)
{
	const u32 p = f.pred[f.b[t].pred_ofs + k];
	sset st = ss_and(P.dout[p], P.want[t]);
	ss_andn(st, P.din[t]);
	bool any = ss_any(st);
	for (u32 j = P.ph0[t]; j < nph && ph[j].b == t; j++)
	{
		const opnd v = vout[p][ph[j].s];
		any |= !v;
		f.pool[pool_idx(f.n[ph[j].id].a[0]) + 1 + k] = v;
	}
	if (!any)
		return;
	irn& tm = f.n[P.term[p]];
	u32 at = p;
	if (f.b[p].succ[1] != NIR_NOBLK && f.b[p].succ[0] != f.b[p].succ[1] && f.b[t].npred > 1)
	{
		at = nir_blk(f, 0);
		if (f.oflow)
			return;
		f.b[at].fl = f.b[t].fl & BF_EXIT;
		P.from[at] = (u16)p;
		for (u32 j = 0; j < 3; j++)
			if (okind(tm.a[j]) == K_BLK && blk_id(tm.a[j]) == t)
				tm.a[j] = mk_blk(at);
	}
	nb_at(f, (u16)at);
	ss_each(st, [&](u32 s) { nb_add(f, OP_st_slot, slot_inf(s).ty, mk_slot(s), vout[p][s], 0, 0, NIR_NOGI); });
	for (u32 j = P.ph0[t]; j < nph && ph[j].b == t; j++)
		if (!vout[p][ph[j].s])
		{
			const u32 s = ph[j].s;
			f.pool[pool_idx(f.n[ph[j].id].a[0]) + 1 + k] = mk_val(nb_add(f, OP_ld_slot, slot_inf(s).ty, mk_slot(s), 0, 0, 0, NIR_NOGI), 0);
		}
	if (at != p)
		nb_add(f, OP_br, T_NONE, mk_blk(t), 0, 0, 0, NIR_NOGI);
}

//phis one value goes round in : they are that (a save's and restore's , loops in one another) . not a constant , a map's compare has none
static void one_value(nfn& f)
{
	static opnd v[NIR_MAXN];//0 : nothing seen , itself : more than one
	memset(v, 0, f.nn * sizeof(v[0]));
	const auto is = [&](opnd o) { return okind(o) == K_VAL && f.n[val_id(o)].op == OP_phi; };
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
			for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
			{
				const u32 id = f.seq[i], l = pool_idx(f.n[id].a[0]);
				const opnd me = mk_val(id, 0);
				opnd x = v[id];
				for (u32 k = 0; k < list_len(f, l) && x != me; k++)
				{
					opnd o = plain(list_at(f, l, k));
					o = is(o) ? v[val_id(o)] : o;
					x = !x || !o || x == o ? (x ? x : o) : me;
				}
				chg |= x != v[id];
				v[id] = x;
			}
	}
	const auto to = [&](opnd& o) {
		if (is(o) && okind(v[val_id(o)]) == K_VAL && f.n[val_id(v[val_id(o)])].op != OP_const && v[val_id(o)] != plain(o))
			o = v[val_id(o)];
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			to(n.a[k]);
		nir_lists(f, f.seq[i], to);
		//(as add_val has it)
		for (u32 l = f.vmap[f.seq[i]], k = 0; l != NIR_NOSMAP && k < list_len(f, l); k += vm_words(vm_kind(f.pool[l + 1 + k])))
			if (const u64 e = f.pool[l + 1 + k]; vm_kind(e) == VMK_VAL && is_lrin(f, (opnd)e))
				f.pool[l + 1 + k] = vm_ent(vm_slot(e), VMK_RET, 0);
	}
}

//an lr that is told only has no word to store : who has it in the context isn't read by anybody (aot_hsave.cpp : told_ok)
static void told_st(nfn& f)
{
	const auto is = [&](u32 id) { return f.n[id].op == OP_st_slot && is_lrin(f, plain(f.n[id].a[1])); };
	if (std::none_of(f.seq, f.seq + f.nseq, is))
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!is(f.seq[i]))
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
	cfg_build(f);
}

static void promote_run(nfn& f, const jit_profile& p)
{
	const u64 t0 = aot_now();
	cfg_build(f);
	if (f.oflow)
		return;
	for (u32 i = 0; i < f.nseq; i++)
		if ((f.n[f.seq[i]].op == OP_ld_slot || f.n[f.seq[i]].op == OP_st_slot) && f.n[f.seq[i]].ty == T_V2F64)
			return nir_fail(f, "a slot of two lanes");
	const u32 nb = f.nb;
	aot_loops_of(f, P.lp);
	pins_weights(f, P.w);
	P.told = false;
	for (u32 k = 0; k < f.fr.cv.ni; k++)
		P.told |= (f.fr.cv.in[k].fl & CVF_TOLD) != 0;
	flow(f);
	if (f.fail)
		return;
	memset(P.rep, 0, sizeof(P.rep));
	memset(P.maps, 0xFF, sizeof(P.maps));
	memcpy(P.opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < nb; b++)
	{
		P.oofs[b] = f.b[b].pred_ofs;
		P.onp[b] = f.b[b].npred;
		P.from[b] = (u16)b;
	}
	nph = 0;
	nb_begin(f);
	for (u32 b = 0; b < nb; b++)
		if (f.rpoi[b] == NIR_NOBLK)
		{
			//nothing leads here
			nb_at(f, (u16)b);
			nb_add(f, OP_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
		}
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
	{
		P.ph0[f.rpo[r]] = nph;
		block(f, f.rpo[r], r);
	}
	for (u32 j = 0; j < nph && !f.oflow; j++)
	{
		static const opnd none[NIR_MAXPRED] = { 0 };
		f.n[ph[j].id].a[0] = mk_pool(nir_list(f, none, f.b[ph[j].b].npred));
	}
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
		for (u32 t = f.rpo[r], k = 0; k < f.b[t].npred && !f.oflow; k++)
			if (f.rpoi[f.pred[f.b[t].pred_ofs + k]] != NIR_NOBLK)
				edge(f, t, k);
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
	{
		nb_at(f, f.rpo[r]);
		nb_keep(f, P.term[f.rpo[r]]);
	}
	nb_end(f);
	if (f.oflow)
		return;
	for (u32 b = 0; b < nb; b++)
		if (f.rpoi[b] == NIR_NOBLK)
		{
			f.b[b].succ[0] = (u16)b;
			f.b[b].succ[1] = NIR_NOBLK;
		}
	//the phis' operands in the new order of the ways
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			static opnd nv[NIR_MAXPRED];
			irn& n = f.n[f.seq[i]];
			const u32 l = pool_idx(n.a[0]), np = f.b[b].npred;
			for (u32 j = 0; j < np; j++)
			{
				const u32 q = P.from[f.pred[f.b[b].pred_ofs + j]];
				nv[j] = 0;
				for (u32 k = 0; k < P.onp[b]; k++)
					if (P.opred[P.oofs[b] + k] == q)
						nv[j] = rep(f, plain(list_at(f, l, k)));
			}
			n.a[0] = mk_pool(nir_list(f, nv, np));
		}
	if (!f.oflow)
		one_value(f);
	if (P.told && !f.oflow)
		told_st(f);
	alloc_st.us_promote += aot_now() - t0;
}
const jit_pass P_promote = { "promote", promote_run, P_MIR | P_SSA, 0, P_USES };
