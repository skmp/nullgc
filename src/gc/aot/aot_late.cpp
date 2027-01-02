//f32s in the context (aot_late.h) : P_late , its rows , what has to hold
#include "aot_opt.h"
#include "aot_conv.h"
#include "aot_alloc.h"
#include "aot_late.h"
#include "aot_nat.h"
#include "gc/gc_context.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/passes.h"
#include "gc/gekko/gisa.h"
using namespace gisa;

aot_late_stats lt_n;
//those that may be f32s
static u32 lt_all()
{
	return ((1u << LT_N) - 1) & ~(aot_cur.p ? aot_cur.p->f64s : 0u);
}
//a register that more functions write as a double , one lane , than as a single costs all of those a look , and what one leaves the
//next one makes f64s after all . (a result in a register : its other lane is alone too)
void aot_late_regs(aot_prog& p)
{
	u32 st[LT_N] = {}, lk[LT_N] = {};
	for (u32 i = 0; i < aot_nbase(p); i++)
	{
		const aot_fn& f = p.fn[i];
		u32 one = 0, dbl = 0, reg = 0;
		for (u32 b = 0; b < f.nb; b++)
			for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
			{
				//(63 but frsp , lfd)
				const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j), o = w >> 26;
				(o == 63 ? (w >> 1 & 0x3FF) == 12 : o != 50 && o != 51 && o != 31) ? one |= ud(decode(w), w).def.fps0 : dbl |= ud(decode(w), w).def.fps0;
			}
		const nir_conv* const c = aot_conv_of(p, i);
		for (u32 k = 0; c && k < c->no; k++)
			reg |= c->out[k].slot - S_PS0 < LT_N ? 1u << (c->out[k].slot - S_PS0) : 0u;
		for (u32 r = 0; r < LT_N; r++)
		{
			st[r] += (one & ~reg) >> r & 1;
			lk[r] += ((one & reg) | dbl) >> r & 1;
		}
	}
	p.f64s = 0;
	for (u32 r = 0; r < LT_N; r++)
		p.f64s |= 5 * st[r] < 7 * lk[r] ? 1u << r : 0u;
}

bool aot_late_on(u64 nopass)
{
	return jit_fp_fast && !(nopass & (ANP_FCONV | ANP_CONV | ANP_FRAME | ANP_ALLOC));
}
static INLINE bool lt_slot(u32 s)
{
	return s - S_PS0 < LT_N || s - S_PS1 < LT_N;
}

//---- the stores ----
//those x has both lanes of
static u32 regs_of(const sset& x)
{
	u32 m = 0;
	for (u32 r = 0; r < LT_N; r++)
		m |= ss_has(x, S_PS0 + r) && ss_has(x, S_PS1 + r) ? 1u << r : 0u;
	return m;
}
static bool is_call(u32 op)
{
	const u32 was = h_was(op);
	return op == OP_call || op == OP_call_ind || was == OP_h_call || was == OP_h_call_ind;
}
//---- fN may be f32s ---- a bit each , at the function's entry all of them
//behind call id . (who writes one lane only has seen to it that they are f64s)
static u32 late_call(const nfn& f, u32 id, u32 m)
{
	const ir_eff* e = nir_known_eff(f, id);
	return e ? m | (regs_of(e->chg) & lt_all()) : lt_all();
}
struct lt_at
{
	u16 st[LT_N][2];
	u32 any;
};
static lt_at L;
//a mark for each register of m , k their kind : a word for four in line
static void marks(nfn& f, u32 m, u32 k, u16 gi)
{
	if (!m)
		return;
	const u16 c = nb_add(f, OP_const, T_I32, 0, 0, 0, k * 0x01010101u, gi);
	for (u32 r = 0; r < LT_N; r++)
		if (m >> r & 1)
		{
			const u32 n = !(r & 3) && (m >> r & 15) == 15 ? 4 : 1;
			nb_add(f, OP_lt_mark, T_NONE, mk_slot(S_PS0 + r), mk_val(c, 0), 0, n | k << 4, gi);
			r += n - 1;
		}
}
//what lane value v is as 32 bits : its type , 0 not one
static u32 half(const nfn& f, opnd v, opnd* x)
{
	const irn* d = okind(v) == K_VAL ? &f.n[val_id(v)] : 0;
	if (!d || (d->op != OP_fcvt_sd && d->op != OP_fflds) || okind(d->a[0]) != K_VAL)
		return 0;
	*x = o_bare(d->a[0]);
	return d->op == OP_fcvt_sd ? T_F32 : T_I32;
}
//seq[i] of block b wants them there . before a return that nobody behind it reads slot s of , or that has it in a register :
//what is there may be anything , the other lane's again needs no look at what was . if it is said to write both : who called it looks
//for f32s there by that (late_call)
static bool alone(const nfn& f, u32 b, u32 i, u32 s)
{
	if (!aot_cur.p || !ss_has(aot_cur.p->fn[aot_cur.fn].sum.chg, s))
		return false;
	//(the stores go ahead of a tail call that doesn't know the slot , P_frame's : it may know this lane)
	for (u32 k = i; k-- > blk_beg(f, b);)
		if (const u32 id = f.seq[k], g = f.gidx[id]; is_call(f.n[id].op))
		{
			const bool tail = g < f.ng && !(f.g[g].word & 1);
			const ir_eff* const x = tail ? nir_known_eff(f, id) : 0;
			if (tail && (!x || ss_has(x->in, s) || ss_has(x->out, s) || ss_has(x->chg, s)))
				return false;
			break;
		}
	bool put = false;
	for (u32 k = blk_beg(f, b), n = 0; n < 4; k = blk_beg(f, b), n++)
	{
		for (; k < blk_lim(f, b); k++)
		{
			const u32 id = f.seq[k];
			const irn& x = f.n[id];
			if (x.op == OP_ret)
			{
				const ir_eff* const y = nir_known_eff(f, id);
				return y && (put || !ss_has(y->in, s));
			}
			if (x.op == OP_cv_put)
				put |= slot_of(x.a[0]) == s && !cv_fl(f.aux[id]);
			else if (is_call(x.op))
				put = false;
			if (n || k >= i)
			{
				if (x.op == OP_ld_slot && slot_of(x.a[0]) == s)
					return false;
				//(who is left at an access or a look at the time finds what is there read by nobody just the same)
				if (x.op != OP_ld_slot && x.op != OP_st_slot && x.op != OP_gblk && (kOps[x.op].fl & (OF_SYNC | OF_CALL | OF_EXIT | OF_TRAP | OF_SLOTR | OF_SLOTW)))
					return false;
			}
		}
		//(nobody else on the way there)
		if (f.b[b].succ[0] == NIR_NOBLK || f.b[b].succ[1] != NIR_NOBLK)
			return false;
		b = f.b[b].succ[0];
	}
	return false;
}
//the stores that were held back . (nobody asks who reads them : what likely is read goes in registers)
static void flush(nfn& f, u32 b, u32 i)
{
	if (!L.any)
		return;
	struct
	{
		opnd x, y;
		u32 ty, only;
	} w[LT_N];
	for (u32 r = 0; r < LT_N; r++)
	{
		const u16* const s = L.st[r];
		const u16 gi = s[0] != NIR_NOBLK ? f.gidx[s[0]] : s[1] != NIR_NOBLK ? f.gidx[s[1]]
		                                                                    : (u16)NIR_NOGI;
		opnd x = 0, y = 0;
		u32 bits, ty = 0;
		const u32 has = (s[0] != NIR_NOBLK) | (s[1] != NIR_NOBLK) << 1, k1 = has >> 1, may = lt_all() >> r & 1;
		const bool two = has == 3 || (has && may && alone(f, b, i, k1 ? S_PS0 + r : S_PS1 + r));
		if (two)
		{
			const opnd v1 = o_bare(f.n[s[k1]].a[1]), v0 = has == 3 ? o_bare(f.n[s[0]].a[1]) : v1;
			ty = may ? half(f, v0, &x) : 0u;
			if (ty && half(f, v1, &y) != ty)
				ty = 0;
			//(the same one twice : one)
			if (ty && x == y)
				y = 0;
			else if (ty == T_F32 && okind(x) == K_VAL && okind(y) == K_VAL)
			{
				const irn &p0 = f.n[val_id(x)], &p1 = f.n[val_id(y)];
				if (p0.op == OP_fplane && p1.op == OP_fplane && p0.a[0] == p1.a[0] && !f.aux[val_id(x)] && f.aux[val_id(y)] == 1)
				{
					x = p0.a[0];
					y = 0;
					ty = T_V2F32;
				}
			}
			else if (may && !ty && v0 == v1 && okind(v0) == K_VAL && aot_k_single(f, f.n[val_id(v0)], &bits))
			{
				x = mk_val(nb_add(f, OP_const, T_I32, 0, 0, 0, bits, gi), 0);
				ty = T_I32;
			}
		}
		w[r] = { x, y, ty, two && has != 3 ? 1 + k1 : 0 };
		//(the lane it is for first : the checkers know what is stored by the first place it has)
		for (u32 i1 = 0; i1 < 2 && !ty; i1++)
			if (const u32 k = i1 ^ (has == 2); s[k] != NIR_NOBLK)
				nb_keep(f, s[k]);
			else if (two)
				nb_add(f, OP_st_slot, T_F64, mk_slot(S_PS0 + r + 32 * k), o_bare(f.n[s[!k]].a[1]), 0, 0, gi);
	}
	//(the marks right behind them)
	u32 one = 0, pair = 0;
	for (u32 r = 0; r < LT_N; r++)
		if (w[r].ty)
		{
			nb_add(f, OP_lt_st, (u8)w[r].ty, mk_slot(S_PS0 + r), w[r].x, w[r].y, w[r].only, f.gidx[L.st[r][L.st[r][0] == NIR_NOBLK]]);
			(w[r].ty == T_V2F32 || w[r].y ? pair : one) |= 1u << r;
		}
	marks(f, pair, LT_PAIR, NIR_NOGI);
	marks(f, one, LT_ONE, NIR_NOGI);
	lt_n.st += (u32)__builtin_popcount(pair | one);
	lt_n.both += (u32)__builtin_popcount(one);
	memset(L.st, 0xFF, sizeof(L.st));
	L.any = 0;
}
static void stores(nfn& f)
{
	memset(L.st, 0xFF, sizeof(L.st));
	L.any = 0;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		const u32 e = blk_lim(f, b);
		for (u32 i = blk_beg(f, b); i < e && !f.oflow; i++)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op == OP_st_slot && lt_slot(slot_of(n.a[0])))
			{
				const u32 s = slot_of(n.a[0]) - S_PS0;
				if (L.st[s & 31][s >> 5] != NIR_NOBLK)
					flush(f, b, i);
				L.st[s & 31][s >> 5] = (u16)id;
				L.any = 1;
				continue;
			}
			//(nobody looks at the context in between)
			if (n.op != OP_st_slot && !(kOps[n.op].fl & (OF_PURE | OF_PHI)))
				flush(f, b, i);
			nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
}

//---- the looks ----
//fN's two stores as f64s , one behind the other
static bool whole(const nfn& f, u32 i, u32 e)
{
	return i + 1 < e && f.n[f.seq[i]].op == OP_st_slot && f.n[f.seq[i + 1]].op == OP_st_slot && slot_of(f.n[f.seq[i]].a[0]) - S_PS0 < LT_N && slot_of(f.n[f.seq[i + 1]].a[0]) == slot_of(f.n[f.seq[i]].a[0]) + 32;
}
//those that may be f32s behind node seq[i] , before it : m . w/ go the rows it needs go in front of it
static u32 step(nfn& f, u32 i, u32 e, u32 m, bool go)
{
	const u32 id = f.seq[i];
	const irn& n = f.n[id];
	if (is_call(n.op))
		return late_call(f, id, m);
	if (n.op == OP_lt_st)
		return m | 1u << (slot_of(n.a[0]) - S_PS0);
	if ((n.op != OP_ld_slot && n.op != OP_st_slot) || !lt_slot(slot_of(n.a[0])))
		return m;
	const u32 r = (slot_of(n.a[0]) - S_PS0) & 31;
	if (!(m >> r & 1))
		return m;
	if (!whole(f, i, e))
	{
		if (go)
		{
			nb_add(f, OP_lt_look, T_NONE, mk_slot(S_PS0 + r), 0, 0, 0, f.gidx[id]);
			lt_n.look++;
		}
		return m & ~(1u << r);
	}
	//(all of a run at once)
	u32 z = 0;
	for (; whole(f, i, e); i += 2)
		z |= m & 1u << (slot_of(f.n[f.seq[i]].a[0]) - S_PS0);
	if (go)
	{
		marks(f, z, LT_F64, f.gidx[id]);
		lt_n.clr += (u32)__builtin_popcount(z);
	}
	return m & ~z;
}
static void looks(nfn& f)
{
	static u32 out[NIR_MAXB];
	memset(out, 0, f.nb * 4);
	const auto in = [&](u32 b) {
		u32 m = b == f.rpo[0] ? lt_all() : 0;
		for (u32 k = 0; k < f.b[b].npred; k++)
			m |= out[f.pred[f.b[b].pred_ofs + k]];
		return m;
	};
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 k = 0; k < f.nrpo; k++)
		{
			const u32 b = f.rpo[k];
			u32 m = in(b);
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				m = step(f, i, blk_lim(f, b), m, false);
			ch |= m != out[b];
			out[b] = m;
		}
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		u32 m = in(b);
		for (u32 i = blk_beg(f, b), e = blk_lim(f, b); i < e; i++)
		{
			m = f.rpoi[b] == NIR_NOBLK ? m : step(f, i, e, m, true);
			nb_keep(f, f.seq[i]);
		}
	}
	nb_end(f);
}
static void late_run(nfn& f, const jit_profile&)
{
	cfg_build(f);
	if (f.oflow)
		return;
	stores(f);
	cfg_build(f);
	if (f.oflow)
		return;
	looks(f);
	f.props |= P_LATE;
}
const jit_pass P_late = { "late", late_run, P_MIR | P_SSA, 0, P_USES };

//from seq[i] on the function returns before it has to do w/ any of them : it may be a tail call
static bool done(const nfn& f, u32 i, u32 e)
{
	for (; i < e && h_was(f.n[f.seq[i]].op) != OP_h_ret; i++)
		if (const irn& n = f.n[f.seq[i]]; kOps[n.op].na && okind(n.a[0]) == K_SLOT && lt_slot(slot_of(n.a[0])))
			return false;
	return i < e;
}
static void late_old_run(nfn& f, const jit_profile&)
{
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		if (!b)
			nb_add(f, OP_a32_ltall, T_NONE, 0, 0, 0, 0, NIR_NOGI);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			nb_keep(f, f.seq[i]);
			if (is_call(f.n[f.seq[i]].op) && late_call(f, f.seq[i], 0) && !done(f, i + 1, blk_lim(f, b)))
				nb_add(f, OP_a32_ltall, T_NONE, 0, 0, 0, 0, f.gidx[f.seq[i]]);
		}
	}
	nb_end(f);
	f.props |= P_LATE;
}
const jit_pass P_late_old = { "late_old", late_old_run, P_HIR | P_RA, 0, P_USES };

//row id neither leaves nor goes to C : between the store of a single and its mark there is nothing else (C makes doubles by the marks)
bool aot_quiet(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op, fl = kOps[op].fl;
	if (f.vmap[id] != NIR_NOSMAP || (fl & (OF_TERM | OF_CALL | OF_SYNC | OF_EXIT | OF_TRAP)))
		return false;
	if (!(fl & (OF_SIDE | OF_TIME)) || (hopi(op).hf & HF_RA))
		return true;
	switch (op)
	{
	case OP_gchg:
	case OP_h_gchg:
	case OP_a32_gchg:
	case OP_st_slot:
	case OP_h_stctx:
	case OP_h_pinwr:
	case OP_h_cvput:
	case OP_h_cvget:
	case OP_lt_st:
	case OP_lt_mark:
	case OP_lt_look:
	case OP_a32_ltst:
	case OP_a32_ltmk:
	case OP_a32_ltlk:
	case OP_a32_hld64:
	case OP_a32_hst64:
	case OP_a32_gps8:
	case OP_a32_gps16:
	case OP_a32_gps32:
	case OP_a32_gpcp:
	case OP_a32_gpcpw:
	case OP_a32_gpcps:
	case OP_ahead:
	case OP_pld:
	case OP_a32_ahead:
	case OP_a32_pld:
	case OP_nt_open:
	case OP_nt_put:
	case OP_nt_end:
	case OP_a32_ntopen:
	case OP_a32_ntput:
	case OP_a32_ntend:
		return true;
	}
	return (op >= OP_a32_hld8 && op <= OP_a32_hld32) || (op >= OP_a32_hst8 && op <= OP_a32_hst32);
}
//---- what has to hold ---- a load or a store of an f64 only where fN surely is one ; the marks behind the stores , of the same kind ,
//nothing between them that leaves or goes to C , a look only at another one
bool aot_late_valid(const nfn& f, char* err, u32 errcap)
{
	if (!(f.props & P_LATE))
	{
		for (u32 i = 0; i < f.nseq; i++)
			if (const u32 op = f.n[f.seq[i]].op; (op >= OP_lt_st && op <= OP_lt_all) || (op >= OP_a32_ltst && op <= OP_a32_ltall))
			{
				snprintf(err, errcap, "%%%u %s: nobody in here knows of it", f.seq[i], op_name(op));
				return false;
			}
		return true;
	}
	static u32 in[NIR_MAXB];
	static u16 wl[NIR_MAXB];
	static u8 on[NIR_MAXB];
	memset(in, 0xFF, f.nb * 4);
	memset(on, 0, f.nb);
	u32 n = 0;
	in[0] = lt_all();
	wl[n++] = 0;
	const auto bad = [&](u32 id, const char* s) {
		snprintf(err, errcap, "%%%u %s: %s", id, op_name(f.n[id].op), s);
		return false;
	};
	while (n)
	{
		const u32 b = wl[--n];
		on[b] = 0;
		u32 m = in[b], pair = 0, one = 0, gap[2] = { 0, 0 };//.. : stored , not said yet ; said to be f64s , not stored
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& x = f.n[id];
			const bool sl = kOps[x.op].na && okind(x.a[0]) == K_SLOT;
			const u32 s = sl ? slot_of(x.a[0]) : 0u, r = sl ? 1u << ((s - S_PS0) & 31) : 0u;
			switch (x.op)
			{
			case OP_ld_slot:
			case OP_h_ldctx:
			case OP_st_slot:
			case OP_h_stctx:
				if (lt_slot(s) && ((m | pair | one) & r))
					return bad(id, "it may be an f32 there");
				if (lt_slot(s) && (x.op == OP_ld_slot || x.op == OP_h_ldctx) && ((gap[0] | gap[1]) & r))
					return bad(id, "nothing there yet");
				gap[s >= S_PS1] &= lt_slot(s) ? ~r : ~0u;
				continue;
			case OP_lt_st:
			case OP_a32_ltst:
				if (!(r & lt_all()) || s - S_PS0 >= LT_N || (x.ty != T_F32 && x.ty != T_I32 && (x.ty != T_V2F32 || x.a[2])) || ((pair | one) & r))
					return bad(id, "not a pair for the context");
				(x.ty == T_V2F32 || x.a[2] ? pair : one) |= r;
				continue;
			case OP_lt_mark:
			case OP_a32_ltmk: {
				const u32 c = f.aux[id] & 15, k = f.aux[id] >> 4, a = r * ((1u << c) - 1);
				const irn* d = okind(x.a[1]) == K_VAL ? &f.n[val_id(x.a[1])] : 0;
				if (s - S_PS0 >= LT_N || (c != 1 && (c != 4 || (s & 3))) || k > LT_ONE || (a & ~lt_all()))
					return bad(id, "marks nothing");
				if (d && (d->op == OP_const || d->op == OP_h_const) && f.aux[val_id(x.a[1])] != k * 0x01010101u)
					return bad(id, "another mark");
				if (k ? (a & ~(k == LT_PAIR ? pair : one)) != 0 : (a & (pair | one)) != 0)
					return bad(id, "not what was stored");
				for (u32 q = 0; q < 2; q++)
					gap[q] = k ? gap[q] & ~a : gap[q] | (m & a);
				m = k ? m | a : m & ~a;
				pair &= ~a;
				one &= ~a;
				continue;
			}
			case OP_lt_look:
			case OP_a32_ltlk:
				if (s - S_PS0 >= LT_N)
					return bad(id, "nothing to look at");
				m &= ~r;
				break;
			case OP_lt_all:
			case OP_a32_ltall:
				m = 0;
				break;
			}
			if (is_call(x.op))
				m = late_call(f, id, m);
			const u32 wait = pair | one | gap[0] | gap[1];
			if (wait && (!aot_quiet(f, id) || ((x.op == OP_lt_look || x.op == OP_a32_ltlk) && (wait & r))))
				return bad(id, "a float before it is another thing than its mark says");
		}
		for (u32 k = 0; k < 2; k++)
			if (const u32 t = f.b[b].succ[k]; t != NIR_NOBLK)
			{
				const u32 y = in[t] == ~0u ? m : in[t] | m;
				if (y == in[t])
					continue;
				in[t] = y;
				if (!on[t])
				{
					on[t] = 1;
					wl[n++] = (u16)t;
				}
			}
	}
	return true;
}

//---- select ----
static bool sel_st(sctx& S, u32 id, const irn& n)
{
	const opnd x = s_reg(S, n.a[1], n.ty), y = n.a[2] ? s_reg(S, n.a[2], n.ty) : 0;
	s_add(S, OP_a32_ltst, n.ty, n.a[0], x, y, S.f->aux[id]);
	return true;
}
static bool sel_mark(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_a32_ltmk, T_NONE, n.a[0], s_reg(S, n.a[1], T_I32), 0, S.f->aux[id]);
	return true;
}
static bool sel_look(sctx& S, u32 id, const irn& n)
{
	s_add(S, n.op == OP_lt_all ? OP_a32_ltall : OP_a32_ltlk, T_NONE, n.a[0], 0, 0, 0);
	return true;
}
void a32_sel_late_reg(sel_reg_fn* reg)
{
	reg(OP_lt_st, sel_st);
	reg(OP_lt_mark, sel_mark);
	reg(OP_lt_look, sel_look);
	reg(OP_lt_all, sel_look);
}

//---- emit ----
//fN's bytes : the f32s where ps1 is , as a pair is in a register (ps1 , ps0) ; a single one is ps0's
static s32 at_of(u32 r)
{
	return a32_cofs(slot_inf(S_PS1 + r).ofs);
}
static s32 mark_of(u32 r)
{
	return a32_cofs(CTX_OFS(AN_LATE)) + (s32)r;
}
//(lr is what it was)
static void stub(ectx& E, u32 k)
{
	a_str_pre(*E.c, A_LR, A_SP, -8);
	an_stub(E, k);
	a_ldr_post(*E.c, A_LR, A_SP, 8);
}
bool a32_emit_late(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op < OP_a32_ltst || n.op > OP_a32_ltall)
		return false;
	if (n.op == OP_a32_ltall)
	{
		stub(E, ANT_LATE);
		return true;
	}
	const u32 r = slot_of(n.a[0]) - S_PS0;
	if (n.op == OP_a32_ltst)
	{
		for (u32 k = 1; k < 3 && n.a[k]; k++)
		{
			const u32 h = hreg_of(f, n.a[k]), cl = hcls_of(f, n.a[k]);
			const s32 o = at_of(r) + (n.ty != T_V2F32 && k == 1 ? 4 : 0);
			if (!(cl == A32C_G ? a_str(c, h, A32_BASE, o) : cl == A32C_S ? a_vstr_s(c, h, A32_BASE, o)
			                                                             : a_vstr(c, h, A32_BASE, o)))
				e_fail(E, "a slot out of reach", id);
		}
		return true;
	}
	if (n.op == OP_a32_ltmk)
	{
		const u32 h = hreg_of(f, n.a[1]);
		(f.aux[id] & 15) == 4 ? a_str(c, h, A32_BASE, mark_of(r)) : a_strb(c, h, A32_BASE, mark_of(r));
		return true;
	}
	const u32 ci = e_cold(E, ECK_LATE, id);
	if (ci >= ECOLD_MAX)
		return true;
	a_ldrb(c, A32_IP, A32_BASE, mark_of(r));
	a_cmp(c, A32_IP, a_imm(0));
	e_cold_br(E, ci, AC_NE);
	E.cold[ci].back = c.len;
	return true;
}
//(seldom : what does it is there once)
void a32_emit_late_tail(ectx& E, u32 i)
{
	const u32 id = E.cold[i].id;
	stub(E, ANT_LOOK + slot_of(E.f->n[id].a[0]) - S_PS0);
	e_chk(E, a_b(*E.c, E.c->at + E.cold[i].back), "a cold tail out of reach", id);
}
//ps0 goes past the two , ps1 over them
void an_look(cbuf& c, u32 r)
{
	const s32 o = at_of(r);
	a_cmp(c, A32_IP, a_imm(LT_ONE));
	a_vldr_s(c, 14, A32_BASE, o + 4);
	a_vcvt_ds(c, 7, 14);
	a_vstr(c, 7, A32_BASE, a32_cofs(slot_inf(S_PS0 + r).ofs));
	a_vldr_s(c, 14, A32_BASE, o, AC_NE);
	a_vcvt_ds(c, 7, 14, AC_NE);
	a_mov(c, A32_IP, a_imm(0));
	a_vstr(c, 7, A32_BASE, o);
	a_strb(c, A32_IP, A32_BASE, mark_of(r));
	a_bx(c, A_LR);
}
