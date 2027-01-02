//finished A32 code against its rows (aot_a32_valid.h , docs/dynarec/AOT.md) . two states : the rows' (what aot_a32_rows.cpp says) and
//the machine's (aot_a32_exec.cpp) . at a block's head every place has a name both sides know it by , a row changes them on both ,
//behind it they have to be the same again . a place no row has put anything in is junk : who reads one is wrong whatever the code
//does there . blocks are gone through until nothing new is junk at a head
#include "aot_a32_chk.h"
#include "aot_run.h"
#include "gc/gc_context.h"
#include "gc/jit/a32.h"
#include "gc/jit/rt.h"
#include <algorithm>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define X_WAYS 24//questions a row's code may ask on one way
#define JW ((XL_CTX + 63) / 64)
av_stat av_st;
av_taps av_tap;

struct put
{
	u8 slot, hr, fl;
	u32 v;
};
struct seen//what a way through a row has left
{
	avec<u32> v;//place , value
	u32 pc;
	bool on;
};
static struct
{
	const nfn* f;
	const av_code* c;
	xstate R;
	xmach M;
	char* err;
	u32 cap;
	bool bad;
	u32 b, id;
	//the row
	u32 mr, mm;
	u8 way[X_WAYS], nway, iway;
	bool left, clob, hev;
	xevent ev;
	u32 res[2];
	u32 some;//the place of a result that may be anything , + 1
	bool fl;
	xflags flv;
	u32 fuse, fuse_v, fuse_l;//a shift the next row does itself , the register it is said to be in : what it shifts may be in there
	put cv[CV_IN + CV_OUT];//in registers for the next call , or the return
	u32 ncv;
	u32 call;//C's or a callee's run
	s32 bias;//cycles charged and not run , besides the block's own
	bool framed;
	//the function
	u32 frame;//bytes
	bool prol;
	avec<u32> rel, site, relo, flt;//by word
	bool deep;//between ANT_KEEP and ANT_KEPT : the registers are on the stack
	u32 dsp, dfl[4];//.. sp in front of it , the flags
	struct
	{
		bool on;
		u32 gpc, pos, go;
		u8 ord[4];
	} xf;//the record its access has to have
	avec<u8> isb;
} K;
static u64 jin[NIR_MAXB][JW];
static u8 st[NIR_MAXB], todo[NIR_MAXB], bfr[NIR_MAXB];//somebody comes ; to be done (2 : again) ; framed
static s32 bbias[NIR_MAXB];
static u16 ent_[NIR_MAXN][2];//by node : an entry + 1 , behind it
static seen W[64];

bool x_bad(const char* fmt, ...)
{
	if (K.bad)
		return false;
	K.bad = true;
	char t[1200];
	va_list a;
	va_start(a, fmt);
	vsnprintf(t, sizeof(t), fmt, a);
	va_end(a);
	if (!K.f)
		snprintf(K.err, K.cap, "code: a way in (+%X): %s", K.M.pc - K.c->at, t);
	else if (K.id < K.f->nn)
		snprintf(K.err, K.cap, "code: b%u %%%u %s (+%X): %s", K.b, K.id, op_name(K.f->n[K.id].op), K.M.pc - K.c->at, t);
	else
		snprintf(K.err, K.cap, "code: b%u: %s", K.b, t);
	return false;
}
static const char* loc_name(u32 l, char* t)
{
	if (l < 16)
		sprintf(t, "r%u", l);
	else if (l < XL_N)
		sprintf(t, "s%u", l - XL_S);
	else if (l < XL_MEM)
		sprintf(t, "flag %c", "nzcv"[l - XL_N]);
	else if (l == XL_MEM)
		sprintf(t, "memory");
	else if (l < XL_STK)
		sprintf(t, "the context");
	else if (l < XL_CTX)
		sprintf(t, "[sp%+d]", 4 * ((s32)l - XL_STK - XL_SP0));
	else
		sprintf(t, "[ctx+%X]", 4 * (l - XL_CTX));
	return t;
}

//---- places ----
//nothing is in there : on the machine's side what nobody else has
static void to_junk(u32 l)
{
	xs_set(K.R, l, X_junk);
	xs_set(K.M.s, l, xany());
}
static void both(u32 l, u32 x)
{
	xs_set(K.R, l, x);
	xs_set(K.M.s, l, x);
}
//the places of a register
static u32 locs(u32 h, u32* l)
{
	const u32 r = hr_reg(h);
	switch (hr_cls(h))
	{
	case A32C_G:
		*l = r;
		return 1;
	case A32C_S:
		*l = XL_S + r;
		return 1;
	case A32C_Q:
		*l = XL_S + 4 * r;
		return 4;
	}
	*l = XL_S + 2 * r;
	return 2;
}
u32 x_get(u32 l)
{
	const u32 x = xs_get(K.R, l);
	if (x == X_junk)
	{
		char t[32];
		x_bad("%s is read , nobody has put anything there", loc_name(l, t));
	}
	return x;
}
void x_put(u32 l, u32 v)
{
	xs_set(K.R, l, v);
}
u32 x_reg(u32 h)
{
	u32 l;
	const u32 n = locs(h, &l);
	return n == 1 ? x_get(l) : xpr(x_get(l), x_get(l + 1));
}
void x_clean(u32 h)
{
	u32 l;
	for (u32 n = locs(h, &l); n-- > 0;)
		both(l + n, xany());
}
u32 x_load(u32 at, u32 n)
{
	const u32 v = xs_load(K.R, at, n);
	if (v == X_junk)
		x_bad("a place in the frame is read , nobody has put anything there");
	return v;
}
void x_store(u32 at, u32 v, u32 n)
{
	xs_store(K.R, at, v, n);
}
void x_store_if(u32 cond, u32 at, u32 v, u32 n)
{
	xstate& s = K.R;
	const u32 mk = xs_mark(s);
	xs_store(s, at, v, n);
	for (u32 k = mk, e = xs_mark(s); k < e; k += 2)
	{
		const u32 l = s.log[k], is = xs_get(s, l), was = s.log[k + 1] ? s.log[k + 1] : xs_none(s, l);
		xs_set(s, l, xsel(cond, is, was));
	}
}
void x_pld(u32 at)
{
	xs_set(K.R, XL_PLD, xmk(X_ST, 0, xs_get(K.R, XL_PLD), at));
}
u32 x_ctx(s32 ofs)
{
	return xadd(X_base, xk((u32)ofs));
}
static u32 frame_at(u32 o)
{
	if (!K.framed || o + 8 > 8u * K.f->fr.slots)
		x_bad("a place that isn't in the frame");
	return xadd(X_sp, xk(o));
}
u32 x_spill(u32 k)
{
	return frame_at(K.c->lay->spl + 8 * k);
}
u32 x_name(u32 s)
{
	return frame_at(K.c->lay->syn + 8 * K.c->lay->nm[s - S_SYN0]);
}
u32 x_pflag(u32 k)
{
	frame_at((K.c->lay->pfl + 4 * k) & ~7u);
	return xadd(X_sp, xk(K.c->lay->pfl + 4 * k));
}
u32 x_opnd(const nfn& f, u32 id, u32 k)
{
	const opnd o = f.n[id].a[k];
	switch (okind(o))
	{
	case K_IMM:
		return xk((u32)imm_val(o));
	case K_POOL:
		return xk((u32)f.pool[pool_idx(o)]);
	case K_HREG:
		return x_reg(opay(o));
	case K_VAL:
		if (K.fuse == val_id(o) + 1)
			return K.fuse_v;
		if (const u32 h = f.hreg[val_id(o)][val_res(o)]; h != HR_NONE)
			return x_reg(h);
	}
	x_bad("operand %u is nowhere", k);
	return X_junk;
}
void x_res(u32 r, u32 v)
{
	K.res[r] = v;
}
void x_flags(const xflags& v)
{
	K.fl = true;
	K.flv = v;
}
xflags x_asked()
{
	return xflags{ { xs_get(K.R, XL_N), xs_get(K.R, XL_N + 1), xs_get(K.R, XL_N + 2), xs_get(K.R, XL_N + 3) } };
}
xflags x_sub(u32 a, u32 b)
{
	const u32 r = xsub(a, b), n = xnot(b);
	return xflags{ { xn(r), xz(r), xcy(a, n, xk(1)), xov(a, n, xk(1)) } };
}
s32 x_rem(const nfn& f, u32 id)
{
	return (s32)jit_rem_at(f, id) + K.bias;
}
void x_flt(u32 gpc, u32 pos, u32 go, const u8* ord)
{
	K.xf = { true, gpc, pos, go, { 0, 0, 0, 0 } };
	if (ord)
		memcpy(K.xf.ord, ord, 4);
}
void x_clob(const nfn& f, u32 id)
{
	if (K.clob)
		return;
	K.clob = true;
	const u32 op = f.n[id].op;
	for (u32 r = 0; r < 16; r++)
		if (hop_clob(kA32, op, 0) >> r & 1)
			xs_set(K.R, r, X_junk);
	for (u32 r = 0; r < 64; r++)
		if (hop_clob(kA32, op, 1) >> r & 1)
			xs_set(K.R, XL_S + r, X_junk);
	if ((hopi(op).hf & HF_WF) || op == OP_a32_call)
		for (u32 k = 0; k < 4; k++)
			xs_set(K.R, XL_N + k, X_junk);
}

//---- the two sides ----
static bool own(u32 l)//a result of the row's
{
	for (u32 r = 0; r < 2; r++)
		if (const u32 h = K.f->hreg[K.id][r]; h != HR_NONE)
		{
			u32 a;
			const u32 n = locs(h, &a);
			if (l - a < n)
				return true;
		}
	return false;
}
//every place one of them has written since the row began . mid : C looks now , what the row leaves nothing in may be anything
static bool same(bool mid)
{
	xstate &R = K.R, &M = K.M.s;
	u32 k;
	const u32 op = K.f->n[K.id].op, sp = xs_get(R, A_SP);
	if (!mid && sp != xs_get(M, A_SP))
		return x_bad("sp isn't where it was");
	//(below it there is nothing)
	xroot(sp, &k);
	const u32 low = XL_STK + XL_SP0 + (u32)((s32)k / 4);
	for (u32 q = 0; q < 2; q++)
	{
		xstate& x = q ? R : M;
		for (u32 i = q ? K.mr : K.mm, e = x.log.n; i < e; i += 2)
		{
			const u32 l = x.log[i], r = xs_get(R, l), m = xs_get(M, l);
			if (l == XL_FCMP || (K.deep && l < XL_MEM))
				continue;
			if (l >= XL_STK && l < low)
			{
				if (!mid)
					xs_set(M, l, xany());
				continue;
			}
			if (r == m)
				continue;
			if (r == X_junk && !mid && l + 1 == K.some)
			{
				//(what the code has left there)
				xs_set(R, l, m);
				continue;
			}
			if (r == X_junk)
			{
				if (!mid && (!K.fuse || l != K.fuse_l))
					xs_set(M, l, xany());
				continue;
			}
			if (mid && (own(l) || l == A_SP || l == A_LR || (l < 16 && (hop_clob(kA32, op, 0) >> l & 1)) || (l >= XL_S && l < XL_N && (hop_clob(kA32, op, 1) >> (l - XL_S) & 1)) || (l >= XL_N && l < XL_MEM && (hopi(op).hf & HF_WF))))
				continue;
			char n[32], a[500], b[500];
			if (l == XL_EPO)
				return x_bad("C has run , or hasn't");
			x_text(m, a, sizeof(a));
			x_text(r, b, sizeof(b));
			return x_bad("%s is %s , not %s", loc_name(l, n), a, b);
		}
	}
	return true;
}
static bool equal(u32 l, const char* what)
{
	const u32 r = xs_get(K.R, l), m = xs_get(K.M.s, l);
	char n[32], a[500], b[500];
	if (r == X_junk)
		return x_bad("%s: nobody has put anything in %s", what, loc_name(l, n));
	x_text(m, a, sizeof(a));
	x_text(r, b, sizeof(b));
	return r == m || x_bad("%s: %s is %s , not %s", what, loc_name(l, n), a, b);
}
static bool equal_h(u32 h, const char* what)
{
	u32 l;
	for (u32 n = locs(h, &l); n-- > 0;)
		if (!equal(l + n, what))
			return false;
	return true;
}

//---- ways ----
static bool run(xevent* e, u32 stop)
{
	if (K.bad)
		return false;
	xm_run(K.M, stop, e);
	return !K.bad;
}
bool x_way(u32 cond)
{
	if (K.bad)
		return false;
	if (cond == X_junk)
		return x_bad("it asks what nobody has said");
	xevent e;
	if (!run(&e, X_STOP))
		return false;
	if ((e.k != XE_BCC && e.k != XE_BL) || !e.cond)
		return x_bad("no question at +%X", e.at - K.c->at);
	const bool inv = e.cond == xeor(cond, xk(1));
	if (e.cond != cond && !inv)
	{
		char a[500], b[500];
		x_text(e.cond, a, sizeof(a));
		x_text(cond, b, sizeof(b));
		return x_bad("+%X: it asks %s , not %s", e.at - K.c->at, a, b);
	}
	bool on;
	if (u32 v; x_is_k(cond, &v))
		on = v & 1;
	else
	{
		if (K.iway >= X_WAYS)
			return x_bad("too many questions");
		if (K.iway == K.nway)
			K.way[K.nway++] = 0;
		on = K.way[K.iway++];
	}
	if (on == inv)
		return on;
	if (e.k == XE_BCC)
		K.M.pc = e.to;
	else
	{
		K.ev = e;
		K.hev = true;
	}
	return on;
}
bool x_if(const xflags& f, u32 cc)
{
	return x_way(x_cc(f.v, cc));
}

//---- C ----
//memory , the context and the clock are what it has left
static u32 ran()
{
	const u32 id = xk(++K.call);
	xs_called(K.R, id);
	xs_called(K.M.s, id);
	both(A_R10, xmk(X_AFTER, 0, id, A_R10));
	return id;
}
static const an_site* site_at(u32 at)
{
	const u32 i = K.site[(at - K.c->at) / 4];
	if (!i)
		x_bad("+%X: nothing says what C does there", at - K.c->at);
	return i ? &K.c->site[i - 1] : 0;
}
static bool map_is(const an_site& s, bool extra)
{
	const nfn& f = *K.f;
	static u64 w[2 * (S_GUEST_END + CV_IN) + 64];
	u32 n = 0, i = blk_beg(f, K.b);
	const u32 m = f.smap[K.id];
	const auto add = [&](u64 e) {
		if (n < sizeof(w) / sizeof(w[0]))
			w[n++] = e;
	};
	if (m != NIR_NOSMAP && h_was(f.n[K.id].op) != OP_h_ret)
		for (u32 k = 0; k < f.pool[m]; k++)
			add(f.pool[m + 1 + k]);
	//a call's results , behind it ; arguments the context hasn't got
	if (extra)
	{
		while (f.seq[i] != K.id)
			i++;
		for (i++; i < blk_lim(f, K.b) && (f.n[f.seq[i]].op == OP_h_cvget || f.n[f.seq[i]].op == OP_a32_prol); i++)
			if (const u32 q = f.seq[i]; f.n[q].op == OP_h_cvget && !(cv_fl(f.aux[q]) & CVF_BOTH))
				add(sm_ent(slot_of(f.n[q].a[0]), SMK_REG, cv_hr(f.aux[q])));
		for (u32 k = 0; k < f.fr.cv.ni && f.n[K.id].op == OP_a32_stk; k++)
			if (const cv_pl& p = f.fr.cv.in[k]; p.fl & CVF_KNOWN)
			{
				add(sm_ent(p.slot, SMK_K, HR_NONE));
				add(p.k);
			}
	}
	const u64* l = s.sm == AOT_NONE ? 0 : K.c->sm + s.sm;
	if ((l ? (u32)l[0] : 0) != n || (n && memcmp(l + 1, w, 8 * n)))
		return x_bad("C's map isn't the row's");
	//where it says values are they are
	const auto spill = [&](u32 k, u32 words) {
		const u32 at = XL_STK + XL_SP0 + (K.c->lay->spl + 8 * k) / 4;
		return equal(at, "C's map") && (words == 1 || equal(at + 1, "C's map"));
	};
	const auto in = [&](u32 h, u32 words) { return sm_sp(h) ? spill(sm_spn(h), words) : equal_h(h, "C's map"); };
	for (u32 k = 0; k < n; k += sm_words(sm_kind(w[k])))
	{
		const u32 q = sm_kind(w[k]), h = sm_loc(w[k]) & 0xFF, x = sm_loc(w[k]) >> 8;
		const u32 sl = sm_slot(w[k]) >= S_MEM ? sm_slot(w[k]) - S_MEM : sm_slot(w[k]);
		const u32 z = sl < S_GUEST_END && slot_inf(sl).ty == T_F64 ? 2 : 1;
		bool ok = true;
		switch (q)
		{
		case SMK_REG:
		case SMK_WORD:
		case SMK_ADD:
			ok = in(h, z);
			break;
		case SMK_SPILL:
			ok = spill(sm_loc(w[k]), z);//(its slot itself : a register byte has no name for the ones from SM_NSPILL on)
			break;
		case SMK_F32:
			ok = in(h, 1) && (!x || equal(XL_STK + XL_SP0 + (K.c->lay->pfl + 4 * (x - 1)) / 4, "C's map"));
			break;
		case SMK_HPTR:
		case SMK_CMPS:
		case SMK_CMPU:
			//(a constant : the entry's word)
			ok = (h == HR_NONE || in(h, 1)) && (x == HR_NONE || in(x, 1));
			break;
		}
		if (!ok)
			return false;
	}
	return true;
}
//lr is on the stack in front of a call (*k) , and is what it was
static bool pushed(const nfn& f, u32 id, bool* k)
{
	const u32 sp = xs_get(K.R, A_SP), low = xadd(sp, xk((u32)-8)), msp = xs_get(K.M.s, A_SP), lr = xs_get(K.R, A_LR);
	*k = msp == low && msp != sp;
	if (!*k && msp != sp)
		return x_bad("sp isn't where C takes it to be");
	return !*k || lr == X_junk || own(A_LR) || (hop_clob(kA32, f.n[id].op, 0) >> A_LR & 1) || xs_load(K.M.s, msp, 4) == lr || x_bad("the lr on the stack isn't the one there was");
}
static bool stub_ev(u32 stub, xevent* e)
{
	*e = K.ev;
	if (!K.hev && !run(e, X_STOP))
		return false;
	K.hev = false;
	return !K.bad && e->k == XE_BL && e->rel->kind == ANR_STUB && e->rel->to == stub ? true : x_bad("+%X: it doesn't call stub %u there", e->at - K.c->at, stub);
}
//what a function of C's leaves nothing in
static void c_clob()
{
	xstate& M = K.M.s;
	for (u32 r = 0; r < 16; r++)
		if (0x500Fu >> r & 1)
			xs_set(M, r, xany());
	for (u32 r = 0; r < 64; r++)
		if (r < 16 || r >= 32)
			xs_set(M, XL_S + r, xany());
	for (u32 k = 0; k < 4; k++)
		xs_set(M, XL_N + k, xany());
}
void x_stub(const nfn& f, u32 id, u32 stub, const xsite* s, u32 how)
{
	xevent e;
	bool kept;
	xstate& M = K.M.s;
	if (!stub_ev(stub, &e) || !pushed(f, id, &kept))
		return;
	//(an_c takes the one on the stack)
	if (kept)
		xs_set(M, A_LR, xs_load(M, xs_get(M, A_SP), 4));
	//(the context has the clock by then)
	if (s && s->kind == ANS_INTERP)
		xs_set(M, A_R10, xs_get(K.R, A_R10));
	if (!same(true))
		return;
	if (s)
	{
		const an_site* q = site_at(e.at + 4);
		if (!q)
			return;
		const bool clk = s->kind == ANS_TIME || s->kind == ANS_BACK;
		const char* no = 0;
		if (q->kind != s->kind)
			no = "kind";
		else if (q->gpc != s->gpc)
			no = "guest address";
		else if (q->rem != s->rem + (clk ? 0 : K.bias))
			no = "cycles";
		else if ((q->fr & 7) != ((K.framed && f.n[id].op != OP_a32_stk ? 1 : 0) | (kept ? 2 : 0)))
			no = "frame";
		else if (s->kind == ANS_TIME && q->n != s->n)
			no = "charge";
		else if (s->kind == ANS_IND && q->ha != s->ha)
			no = "register";
		if (no)
			return (void)x_bad("+%X: C is told another %s", e.at - K.c->at, no);
		//(where the clock is looked at it is right)
		if (clk && K.bias)
			return (void)x_bad("the time is looked at , %d cycles off", K.bias);
		if (!map_is(*q, s->extra) || (s->kind == ANS_IND && !equal_h(s->ha, "C's operand")))
			return;
	}
	if (how == XC_LEFT)
	{
		K.left = true;
		return;
	}
	if (how == XC_CTX)
	{
		//(f0 .. f13 and what says how they are)
		const u32 q = xk(++K.call), mk = XL_CTX + (u32)offsetof(gc_context, AN_LATE) / 4;
		for (u32 r = 0; r < LT_N; r++)
			if (stub == ANT_LATE || stub == ANT_LOOK + r)
				for (u32 k = 0; k < 4; k++)
				{
					const u32 l = XL_CTX + (u32)(slot_inf((k & 2 ? S_PS1 : S_PS0) + r).ofs - GC_CTX_OFS) / 4 + (k & 1);
					both(l, xmk(X_AFTER, 0, q, l));
				}
		for (u32 k = 0; k < 4; k++)
			if (stub == ANT_LATE || k == (stub - ANT_LOOK) / 4)
				both(mk + k, xmk(X_AFTER, 0, q, mk + k));
		if (stub != ANT_LATE)
			for (u32 k = 0; k < 4; k++)
				xs_set(M, XL_N + k, xany());
		if (stub != ANT_LATE)
			for (const u32 l : { (u32)A_R12, XL_S + 14u, XL_S + 15u })
				xs_set(M, l, xany());
	}
	else
		ran();
	//(bl has written it)
	xs_set(M, A_LR, xany());
	if (!kept)
		xs_set(K.R, A_LR, X_junk);
}
u32 x_ee(const nfn& f, u32 id)
{
	xevent e;
	bool kept;
	xstate& M = K.M.s;
	const u32 at = x_ctx(a32_cofs(CTX_OFS(msr))), was = xs_load(M, at, 4);
	if (!stub_ev(ANT_EE, &e) || !pushed(f, id, &kept) || !same(true))
		return X_junk;
	if (xs_get(M, 1) != was)
		x_bad("r1 isn't the msr");
	const u32 is = xmk(X_AFTER, 0, xk(++K.call), XL_N + 1);
	xs_store(M, at, xsel(is, xs_get(M, 0), was), 4);
	for (const u32 l : { 2u, 3u, (u32)A_LR, XL_N + 0u, XL_N + 2u, XL_N + 3u })
		xs_set(M, l, xany());
	xs_set(M, XL_N + 1, is);
	if (!kept)
		xs_set(K.R, A_LR, X_junk);
	return is;
}
//KP_* : below what it finds
void x_keep(const nfn& f, u32 id)
{
	xevent e;
	bool kept;
	xstate& M = K.M.s;
	if (!stub_ev(ANT_KEEP, &e) || !pushed(f, id, &kept) || !same(true))
		return;
	if (e.cond)
		return (void)x_bad("the registers are only kept some of the time");
	if (!kept)
		return (void)x_bad("C may change every register , the lr isn't on the stack");
	K.deep = true;
	K.dsp = xs_get(M, A_SP);
	const u32 sp = xadd(K.dsp, xk((u32)-KP_LR));
	xs_set(M, A_SP, sp);
	for (u32 r = 0; r < 5; r++)
		xs_store(M, xadd(sp, xk(KP_G + 4 * r)), xs_get(M, r < 4 ? r : (u32)A32_IP), 4);
	xs_store(M, xadd(sp, xk(KP_G + 20)), xany(), 4);
	for (u32 k = 0; k < 4; k++)
		K.dfl[k] = xs_get(M, XL_N + k);
	for (u32 r = 0; r < 48; r++)
		xs_store(M, xadd(sp, xk(KP_D + 4 * r)), xs_get(M, XL_S + (r < 16 ? r : r + 16)), 4);
	xs_set(M, A32_IP, xany());
	xs_set(M, A_LR, xany());
}
void x_kept()
{
	xevent e;
	xstate& M = K.M.s;
	if (!stub_ev(ANT_KEPT, &e))
		return;
	if (e.cond)
		return (void)x_bad("the registers only come back some of the time");
	const u32 sp = xs_get(M, A_SP);
	if (!K.deep || xadd(sp, xk(KP_LR)) != K.dsp)
		return (void)x_bad("the registers aren't where they were kept");
	for (u32 r = 0; r < 5; r++)
		xs_set(M, r < 4 ? r : (u32)A32_IP, xs_load(M, xadd(sp, xk(KP_G + 4 * r)), 4));
	for (u32 r = 0; r < 48; r++)
		xs_set(M, XL_S + (r < 16 ? r : r + 16), xs_load(M, xadd(sp, xk(KP_D + 4 * r)), 4));
	for (u32 k = 0; k < 4; k++)
		xs_set(M, XL_N + k, K.dfl[k]);
	xs_set(M, A_SP, K.dsp);
	xs_set(M, A_LR, xany());
	K.deep = false;
}
void x_c(const nfn& f, u32 id, const xcall& c, u32* v)
{
	xevent e;
	xstate& M = K.M.s;
	if (K.hev || !run(&e, X_STOP))
		return (void)x_bad("no call of C");
	if (K.bad || e.k != XE_C || e.to != c.cf)
		return (void)x_bad("+%X: it doesn't call %s there", e.at - K.c->at, an_cfns[c.cf].name);
	bool kept = false;
	if (!K.deep && !pushed(f, id, &kept))
		return;
	if (kept)
		return (void)x_bad("lr is on the stack");
	const u32 sp = xs_get(M, A_SP), dc = xs_get(M, A_R10);
	const bool t = an_cfns[c.cf].cls == ACC_T;
	for (u32 k = 0; k < c.n; k++)
		if (c.a[k] && xs_get(M, k) != c.a[k])
			return (void)x_bad("%s: argument %u isn't in its register", an_cfns[c.cf].name, k);
	if (t && xs_get(M, 2) != xk(f.gidx[id] < f.ng ? f.g[f.gidx[id]].gpc : 0))
		return (void)x_bad("%s: r2 isn't its pc", an_cfns[c.cf].name);
	if (t && xs_get(M, 3) != xadd(xs_get(K.R, A_R10), xk((u32)x_rem(f, id))))
		return (void)x_bad("%s: r3 isn't what is left there", an_cfns[c.cf].name);
	if (c.fp)
	{
		if (!K.deep || xs_get(M, 0) != xadd(sp, xk(KP_R)) || xs_get(M, 1) != xadd(sp, xk(KP_A)))
			return (void)x_bad("%s: its operands and results are somewhere else", an_cfns[c.cf].name);
		for (u32 k = 0; k < c.nv; k++)
			if (const u32 at = xadd(sp, xk(KP_A + 8 * k)); c.v[k] && (xs_load(M, at, 4) != (c.two[k] ? xlo(c.v[k]) : c.v[k]) || xs_load(M, xadd(at, xk(4)), 4) != (c.two[k] ? xhi(c.v[k]) : xk(0))))
				return (void)x_bad("%s: operand %u isn't there", an_cfns[c.cf].name, k);
	}
	if (!same(true))
		return;
	const u32 q = ran();
	c_clob();
	const u32 r = xs_get(K.R, A_R10);
	//the clock : r1 , or it hasn't moved
	if (!t)
		both(A_R10, dc);
	else
	{
		xs_set(M, 1, xadd(r, xk((u32)x_rem(f, id))));
		xs_set(M, A_R10, dc);
	}
	const u32 r0 = xmk(X_AFTER, 0, q, 0);
	if (c.fp)
		for (u32 k = 0; k < 4; k++)
		{
			v[k] = xmk(X_AFTER, 0, q, 1 + k);
			xs_store(M, xadd(sp, xk(KP_R + 4 * k)), v[k], 4);
		}
	else
	{
		xs_set(M, 0, r0);
		if (v)
		{
			v[0] = r0;
			v[1] = xs_get(M, 1);
		}
	}
	if (!K.deep)
		xs_set(K.R, A_LR, X_junk);
}

//---- calls ----
static bool conv_is(const an_rel& r, bool lk)
{
	const nfn& f = *K.f;
	const nir_conv& c = K.c->cv[r.cv];
	bool ok = c.ni == K.ncv;
	for (u32 k = 0; k < K.ncv && ok; k++)
	{
		const put& p = K.cv[k];
		ok = c.in[k].slot == p.slot && c.in[k].hr == p.hr && c.in[k].fl == p.fl;
		if (u32 v; ok && (p.fl & CVF_KNOWN))
			ok = x_is_k(p.v, &v) && v == c.in[k].k;
		//(it still has it)
		else if (ok && p.hr != HR_NONE)
			ok = x_reg(p.hr) == p.v && equal_h(p.hr, "an argument");
	}
	u32 n = 0, i = blk_beg(f, K.b);
	while (f.seq[i] != K.id)
		i++;
	for (i++; lk && ok && i < blk_lim(f, K.b) && f.n[f.seq[i]].op == OP_h_cvget; i++, n++)
	{
		const u32 q = f.seq[i];
		ok = n < c.no && c.out[n].slot == slot_of(f.n[q].a[0]) && c.out[n].hr == cv_hr(f.aux[q]) && c.out[n].fl == cv_fl(f.aux[q]);
	}
	if (!lk)
	{
		n = f.fr.cv.no;
		ok = ok && !memcmp(c.out, f.fr.cv.out, n * sizeof(c.out[0]));
	}
	return (ok && n == c.no) || x_bad("the callee isn't told where everything is");
}
static bool goes(const xevent& e, bool dir)
{
	const nfn& f = *K.f;
	const irn& n = f.n[K.id];
	if (!dir)
		return (e.rel->kind == ANR_STUB && e.rel->to == ANT_CALLI) || x_bad("it isn't the call by a register");
	return (e.rel->kind == ANR_BODY && e.rel->to == f.aux[K.id] && e.rel->var == f.eff[opay(n.a[0]) & 0xFFFF].var) || x_bad("another function is called");
}
static void call()
{
	const nfn& f = *K.f;
	const irn& n = f.n[K.id];
	const bool dir = n.op == OP_a32_call;
	const u32 to = dir ? 0 : x_opnd(f, K.id, 0);
	xevent e;
	if (!run(&e, X_STOP))
		return;
	if (e.k != XE_BL || e.cond)
		return (void)x_bad("+%X: no call there", e.at - K.c->at);
	if (!goes(e, dir) || (dir && !conv_is(*e.rel, true)))
		return;
	if (!dir && xs_get(K.M.s, A_R12) != to)
		return (void)x_bad("r12 isn't where it goes");
	if (K.bias)
		return (void)x_bad("a call , %d cycles off", K.bias);
	if (!same(true))
		return;
	const an_site* s = site_at(e.at + 4);
	const u32 gi = f.gidx[K.id], pc = gi < f.ng ? f.g[gi].gpc + 4 : 0;
	if (!s)
		return;
	if (s->kind != ANS_CALL || s->gpc != pc || s->rem != (s32)jit_rem_after(f, K.id) || s->fr != (K.framed ? 1 : 0))
		return (void)x_bad("the call's record isn't its");
	if (!map_is(*s, false))
		return;
	//what it leaves : its results , the flags of its last charge , where it goes back to in r12
	x_clob(f, K.id);
	const u32 q = ran();
	for (u32 r = 0; r < 16; r++)
		if (hop_clob(kA32, n.op, 0) >> r & 1)
			xs_set(K.M.s, r, xany());
	xs_set(K.M.s, A_R12, xmk(X_AFTER, 0, q, A_R12));
	xflags fl;
	for (u32 k = 0; k < 4; k++)
		xs_set(K.M.s, XL_N + k, fl.v[k] = xmk(X_AFTER, 0, q, XL_N + k));
	u32 i = blk_beg(f, K.b);
	while (f.seq[i] != K.id)
		i++;
	for (i++; i < blk_lim(f, K.b) && f.n[f.seq[i]].op == OP_h_cvget; i++)
	{
		u32 l = 0;
		const u32 h = cv_hr(f.aux[f.seq[i]]);
		for (u32 k = h == HR_NONE ? 0 : locs(h, &l); k-- > 0;)
			both(l + k, xmk(X_AFTER, 0, q, l + k));
	}
	K.ncv = 0;
	if (f.eff[opay(n.a[h_effk(n.op)]) & 0xFFFF].fl & EF_NORET)
		return;
	u32 c = x_cc(fl.v, 13);
	if (f.fr.chk)
	{
		//time , or it goes on somewhere else
		const u32 dc = xmk(X_AFTER, 0, q, A_R10);
		c = xeor(xz(xeor(xmk(X_AFTER, 0, q, A_R12), xsel(x_cc(x_sub(dc, xk(1)).v, 11), xk(0), xk(pc)))), xk(1));
	}
	//(the flags are what it was asked by)
	if (x_way(c))
		x_look(f, K.id, f.fr.chk ? ANS_BACK : ANS_TIME, pc);
}
//r4-r9 lr s16-s31 : whoever calls wants them back , the frame's own place for those it uses . nobody calls a side block or a way in :
//the dispatcher keeps C's , only the lr is his
static bool kept(u32 l)
{
	if (!K.f || K.f->fr.side)
		return l == A_LR;
	return (l < 16 && (0x43F0u >> l & 1)) || (l >= XL_S + 16 && l < XL_S + 32);
}
static u32 saved_at(u32 l)//0 : it isn't
{
	const nir_frame& x = K.f->fr;
	const u32 d = XL_STK + XL_SP0 + 2 * x.slots, g = d + 2 * x.nd;
	if (!K.prol)
		return 0;
	if (l >= XL_S)
		return l - XL_S - 2u * x.d0 < 2u * x.nd ? d + l - XL_S - 2 * x.d0 : 0;
	return x.g >> l & 1 ? g + (u32)__builtin_popcount(x.g & ((1u << l) - 1)) : 0;
}
static u32 saved(u32 l)
{
	return l == A32_BASE ? X_base : xmk(X_SAVED, 0, l);
}
static void ret()
{
	const nfn& f = *K.f;
	const irn& n = f.n[K.id];
	const bool tail = n.op != OP_a32_fret, dir = n.op == OP_a32_tail;
	const u32 to = !dir && okind(n.a[0]) == K_VAL ? x_opnd(f, K.id, 0) : 0;
	if (K.bias)
		return (void)x_bad("it goes back , %d cycles off", K.bias);
	if (!tail && f.aux[K.id])
		return x_leave(f, K.id, f.hreg[val_id(n.a[0])][val_res(n.a[0])]);
	xevent e;
	if (!run(&e, X_STOP))
		return;
	if (tail ? e.k != XE_B : e.k != XE_JUMP)
		return (void)x_bad("+%X: that isn't the way out", e.at - K.c->at);
	if (tail && !goes(e, dir))
		return;
	xstate& M = K.M.s;
	if ((tail ? xs_get(M, A_LR) : e.x) != saved(A_LR))
		return (void)x_bad("it doesn't go back to its caller");
	if (xs_get(M, A_SP) != xadd(X_sp, xk(K.frame)))
		return (void)x_bad("sp isn't where the caller had it");
	if (to && xs_get(M, A_R12) != to)
		return (void)x_bad("r12 isn't where the guest goes");
	//its results
	sset w = ss_none();
	if (!tail || !dir)
	{
		bool ok = K.ncv == (tail ? 0u : f.fr.cv.no);
		for (u32 k = 0; k < K.ncv && ok; k++)
		{
			const cv_pl& p = f.fr.cv.out[k];
			ok = p.slot == K.cv[k].slot && p.hr == K.cv[k].hr && p.fl == K.cv[k].fl;
			if (p.hr != HR_NONE)
				ok = ok && x_reg(p.hr) == K.cv[k].v && equal_h(p.hr, "a result");
		}
		if (!ok)
			return (void)x_bad("a result isn't where the caller looks");
	}
	else if (!conv_is(*e.rel, false))
		return;
	for (u32 k = 0; k < f.fr.cv.no; k++)
		if (u32 l; f.fr.cv.out[k].hr != HR_NONE)
			for (u32 q = locs(f.fr.cv.out[k].hr, &l); q-- > 0;)
				w.m[(l + q) >> 6] |= 1ull << ((l + q) & 63);
	for (u32 l = 0; l < XL_N; l++)
		if ((kept(l) && (l != A_LR || tail) && !(w.m[l >> 6] >> (l & 63) & 1)) || l == A32_BASE)
			if (xs_get(M, l) != saved(l))
			{
				char t[32];
				return (void)x_bad("%s isn't the caller's again", loc_name(l, t));
			}
	//the clock , its flags , memory , the context
	for (u32 k = 0; k < 4 && !tail; k++)
		if (k != 2 && !equal(XL_N + k, "the last charge's flags"))
			return;
	if (!equal(A_R10, "the clock") || !equal(XL_MEM, "the way out"))
		return;
	for (u32 i = K.mm; i < M.log.n; i += 2)
		if (M.log[i] >= XL_CTX && !equal(M.log[i], "the way out"))
			return;
}

//a side block's end : it goes to a way in , all is as the dispatcher leaves it for one
bool x_side(const nfn& f, u32 id, u32 kind, u32 pc, u32 reg)
{
	xevent e;
	if (!run(&e, X_STOP))
		return true;
	if (e.k != XE_B)
	{
		K.ev = e;
		K.hev = true;
		return false;
	}
	K.left = true;
	xstate& M = K.M.s;
	const u32 m = f.smap[id];
	if (!f.fr.side || !K.framed)
		x_bad("it isn't a side block , nobody is at a way in like that");
	else if (e.rel->kind != (kind == ANS_EXIT ? ANR_ENT : ANR_STUB))
		x_bad("it goes on by the wrong way");
	else if (kind != ANS_EXIT && e.rel->to != ANT_GO)
		x_bad("it goes to stub %u", e.rel->to);
	else if (kind != ANS_EXIT && xs_get(M, A_R12) != xand(kind == ANS_IND ? x_reg(reg) : x_load(x_ctx(a32_cofs(CTX_OFS(npc))), 4), xk(~3u)))
		x_bad("r12 isn't where the guest goes");
	else if (kind == ANS_EXIT && e.rel->to != pc)
		x_bad("it goes on at %08X , not at %08X", e.rel->to, pc);
	else if (K.bias || jit_rem_after(f, id))
		x_bad("it goes on , %d cycles off", K.bias + (s32)jit_rem_after(f, id));
	else if (m != NIR_NOSMAP && f.pool[m])
		x_bad("it goes on , the context isn't whole");
	else if (xs_get(M, A_SP) != xadd(X_sp, xk(K.frame)))
		x_bad("sp isn't where the dispatcher had it");
	else if (xs_get(M, A_LR) != saved(A_LR) || xs_get(M, A32_BASE) != X_base)
		x_bad("lr or r11 isn't the dispatcher's again");
	else if (equal(A_R10, "the clock") && equal(XL_MEM, "the way on"))
		for (u32 i = K.mm; i < M.log.n; i += 2)
			if (M.log[i] >= XL_CTX && !equal(M.log[i], "the way on"))
				break;
	return true;
}

//---- a row ----
static void prologue()
{
	const nir_frame& x = K.f->fr;
	if (K.framed)
		return (void)x_bad("a frame twice");
	for (u32 l = 0; l < XL_N; l++)
		if (const u32 at = saved_at(l))
			xs_set(K.R, at, xs_get(K.R, l));
	for (u32 k = 0; k < 2u * x.slots; k++)
		xs_set(K.R, XL_STK + XL_SP0 + k, X_junk);
	xs_set(K.R, A_SP, X_sp);
	K.framed = true;
}
static bool quiet(const nfn& f, u32 id)//no code : nobody reads it
{
	const irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	return o.nr && !(o.fl & (OF_SIDE | OF_CALL | OF_TERM)) && !(hopi(n.op).hf & HF_WF) && f.hreg[id][0] == HR_NONE && f.hreg[id][1] == HR_NONE;
}
static void rule(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	switch (n.op)
	{
	case OP_a32_prol:
		return prologue();
	case OP_a32_call:
	case OP_a32_calli:
		return call();
	case OP_h_cvput: {
		put& p = K.cv[K.ncv < CV_IN + CV_OUT - 1 ? K.ncv++ : 0];
		p = { (u8)slot_of(n.a[0]), (u8)cv_hr(f.aux[id]), (u8)cv_fl(f.aux[id]), 0 };
		p.v = n.a[1] ? x_opnd(f, id, 1) : 0;
		if (p.hr != HR_NONE && x_reg(p.hr) != p.v)
			x_bad("it isn't in the register it is told to be in");
		return;
	}
	case OP_h_cvget:
		return;
	}
	if (!quiet(f, id) && !x_row(f, id))
		x_bad("no rule for this row (aot_a32_rows.cpp)");
}
//the results , what the row leaves nothing in
static void settle(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	x_clob(f, id);
	const u32 nr = quiet(f, id) || n.op == OP_h_cvget || n.op == OP_h_phi || n.op == OP_a32_fclean ? 0 : kOps[n.op].nr;
	for (u32 r = 0; r < nr; r++)
	{
		const u32 h = f.hreg[id][r];
		u32 l;
		if (h == HR_NONE)
			continue;
		if (!K.res[r] || K.res[r] == X_junk)
			return (void)x_bad("result %u is nothing", r);
		if (n.fl & NF_FUSED)
		{
			K.fuse = id + 1;
			K.fuse_v = K.res[r];
			K.fuse_l = hr_reg(h);
			xs_set(K.R, K.fuse_l, X_junk);
			continue;
		}
		const u32 v = K.res[r];
		if (locs(h, &l) == 1)
			xs_set(K.R, l, v);
		else
		{
			xs_set(K.R, l, xlo(v));
			xs_set(K.R, l + 1, xhi(v));
			K.some = xhi(v) == X_junk ? l + 2 : 0;
		}
	}
	const bool wf = (hopi(n.op).hf & HF_WF) != 0;
	if (K.fl && wf)
		for (u32 k = 0; k < 4; k++)
			xs_set(K.R, XL_N + k, K.flv.v[k]);
	else if (K.fl)
		x_bad("it sets flags nobody knows of");
}
static void save_way(seen& w)
{
	w.v.n = 0;
	w.pc = K.M.pc;
	w.on = !K.left;
	for (u32 i = K.mr; i < K.R.log.n && w.on; i += 2)
	{
		av_add(w.v) = K.R.log[i];
		av_add(w.v) = xs_get(K.R, K.R.log[i]);
	}
}
//what several ways have left : the same , or something both sides call by one name from here on
static void join(u32 nw)
{
	static avec<u32> ls;
	ls.n = 0;
	u32 on = 0, first = 0;
	for (u32 i = 0; i < nw; i++)
	{
		if (!W[i].on)
			continue;
		first = on++ ? first : i;
		for (u32 k = 0; k < W[i].v.n; k += 2)
			av_add(ls) = W[i].v[k];
	}
	if (!on)
	{
		K.left = true;
		return;
	}
	K.left = false;
	K.M.pc = W[first].pc;
	std::sort(ls.p, ls.p + ls.n);
	ls.n = (u32)(std::unique(ls.p, ls.p + ls.n) - ls.p);
	static avec<u32> val;
	val.n = 0;
	bool epo = false;
	for (u32 i = 0; i < ls.n; i++)
	{
		u32 v = 0;
		for (u32 k = 0; k < nw && v != ~0u; k++)
		{
			if (!W[k].on)
				continue;
			u32 x = xs_get(K.R, ls[i]);
			for (u32 q = 0; q < W[k].v.n; q += 2)
				x = W[k].v[q] == ls[i] ? W[k].v[q + 1] : x;
			if (x == X_junk || v == X_junk)
				v = X_junk;
			else
				v = !v || v == x ? x : ~0u;
		}
		//(another way may have nothing there)
		for (u32 k = 0; k < nw && v == ~0u; k++)
			for (u32 q = 0; q < W[k].v.n && W[k].on; q += 2)
				if (W[k].v[q] == ls[i] && W[k].v[q + 1] == X_junk)
					v = X_junk;
		epo |= ls[i] == XL_EPO && v == ~0u;
		av_add(val) = v;
	}
	if (epo)
	{
		//(C ran on one of them : nothing is known of the context any more)
		const u32 id = xk(++K.call);
		for (u32 q = 0; q < 2; q++)
		{
			xstate& s = q ? K.R : K.M.s;
			for (u32 i = 0, n = s.log.n; i < n; i += 2)
				if (s.log[i] >= XL_CTX && s.v[s.log[i]])
					xs_set(s, s.log[i], 0);
			xs_set(s, XL_EPO, id);
		}
	}
	for (u32 i = 0; i < ls.n; i++)
	{
		if (epo && (ls[i] >= XL_CTX || ls[i] == XL_EPO))
			continue;
		if (val[i] == X_junk)
			to_junk(ls[i]);
		else
			both(ls[i], val[i] == ~0u ? xany() : val[i]);
	}
}
//the access of guest memory that may fault has its record , nothing else has one
static void recorded(const nfn& f, u32 id)
{
	if (K.bad || !K.xf.on)
	{
		if (K.M.fltn)
			x_bad("a record of an access nobody knows of");
		return;
	}
	if (!K.M.flt0 || K.M.fltn != 1)
		return (void)x_bad("the access has no record , it can't be done again");
	const an_flt& x = K.c->flt[K.M.flt0 - 1];
	const u32 pos = K.xf.pos == HR_NONE ? 0xFFu : K.xf.pos;
	const u32 said = an_said(f, id);
	if (x.said != said)
		x_bad("the access' record : it has to be ram %u , not %u", x.said, said);
	if (x.gpc != K.xf.gpc || x.rem != x_rem(f, id) || x.pos != pos || x.go != K.xf.go || memcmp(x.ord, K.xf.ord, 4))
		x_bad("the access' record : %08X , %d cycles , pipe r%u + %u , not %08X , %d , r%u + %u", x.gpc, x.rem, x.pos, x.go, K.xf.gpc, x_rem(f, id), pos, K.xf.go);
}
static void row(u32 id)
{
	const nfn& f = *K.f;
	const u32 pc = K.M.pc, fuse = K.fuse, fuse_v = K.fuse_v, ncv = K.ncv;
	const bool fr = K.framed;
	K.id = id;
	K.mr = xs_mark(K.R);
	K.mm = xs_mark(K.M.s);
	K.nway = 0;
	av_st.rows++;
	const auto end = [&]() {
		if (!fuse || K.fuse != fuse)
			return;
		K.fuse = 0;
		if (xs_get(K.R, K.fuse_l) == X_junk)
			to_junk(K.fuse_l);
	};
	for (u32 w = 0;; w++)
	{
		K.iway = 0;
		K.left = K.clob = K.hev = K.fl = K.deep = K.xf.on = false;
		K.some = 0;
		K.M.nmem = K.M.flt0 = K.M.fltn = 0;
		K.res[0] = K.res[1] = 0;
		rule(f, id);
		if (!K.bad && !K.left)
		{
			settle(f, id);
			xevent e;
			if (!run(&e, K.c->rend[id]))
				return;
			if (e.k != XE_AT || e.at != K.c->rend[id])
				return (void)x_bad("+%X: its code does something more", e.at - K.c->at);
			same(false);
			recorded(f, id);
		}
		if (K.bad)
			return;
		//(the usual : one way)
		if (!K.nway)
			return end();
		if (w >= sizeof(W) / sizeof(W[0]))
			return (void)x_bad("too many ways");
		av_st.ways++;
		save_way(W[w]);
		xs_back(K.R, K.mr);
		xs_back(K.M.s, K.mm);
		K.M.pc = pc;
		K.framed = fr;
		while (K.nway && K.way[K.nway - 1])
			K.nway--;
		if (!K.nway)
		{
			K.fuse = fuse;
			K.ncv = f.n[id].op == OP_a32_call || f.n[id].op == OP_a32_calli ? 0 : ncv;
			join(w + 1);
			return end();
		}
		K.way[K.nway - 1] = 1;
		K.fuse = fuse;
		K.fuse_v = fuse_v;
		K.ncv = ncv;
	}
}

//---- blocks ----
static void flow(u32 t)
{
	const u32 b = K.b;
	if (K.bad)
		return;
	const bool is = st[t];
	if (is && (bfr[t] != K.framed || bbias[t] != K.bias))
		return (void)x_bad(bfr[t] != K.framed ? "b%u: a frame , or none" : "b%u: the clock is off by something else", t);
	bfr[t] = K.framed;
	bbias[t] = K.bias;
	bool more = !is;
	st[t] = 1;
	//(places this block has said nothing of : as they were at its head)
	u64 j[JW];
	memcpy(j, jin[b], sizeof(j));
	for (u32 i = 0; i < K.R.log.n; i += 2)
		if (const u32 l = K.R.log[i]; l < XL_CTX && l != XL_FCMP)
		{
			const u64 m = 1ull << (l & 63);
			j[l >> 6] = xs_get(K.R, l) == X_junk ? j[l >> 6] | m : j[l >> 6] & ~m;
		}
	for (u32 k = 0; k < JW; k++)
	{
		more |= (j[k] & ~jin[t][k]) != 0;
		jin[t][k] |= j[k];
	}
	if (more)
		todo[t] = is ? 2 : 1;
}
static bool at_block(u32 t)
{
	xevent e;
	if (!run(&e, K.c->boff[t]))
		return false;
	if (e.k != XE_AT || e.at != K.c->boff[t])
		return x_bad("+%X: that isn't the way to b%u", e.at - K.c->at, t);
	//(nothing else on the way)
	return same(false);
}
static void branch(u32 t, u32 e, u32 cond)
{
	xevent v;
	if (cond == X_junk)
		return (void)x_bad("it asks what nobody has said");
	if (!run(&v, X_STOP))
		return;
	const bool inv = v.cond != cond;
	if (v.k != XE_BCC || (inv && v.cond != xeor(cond, xk(1))))
	{
		char a[500], b[500];
		x_text(v.cond, a, sizeof(a));
		x_text(cond, b, sizeof(b));
		return (void)x_bad("it goes on %s , not on %s", a, b);
	}
	if (v.to != K.c->boff[inv ? e : t])
		return (void)x_bad("it goes to +%X , b%u is at +%X", v.to - K.c->at, inv ? e : t, K.c->boff[inv ? e : t] - K.c->at);
	at_block(inv ? t : e);
}
static void table(u32 id)
{
	const nfn& f = *K.f;
	const u32 v = x_opnd(f, id, 0);
	xevent e;
	if (!run(&e, X_STOP))
		return;
	const an_rel* r = 0;
	for (u32 i = 0; i < K.c->nr && !r; i++)
		if (K.c->rel[i].kind == ANR_TABLE && e.k == XE_JUMP && e.x == xld(xs_get(K.R, XL_MEM), xadd(xmk(X_AFTER, 1, K.c->rel[i].to), v), 4))
			r = &K.c->rel[i];
	if (!r)
		return (void)x_bad("+%X: it doesn't go by a table", e.at - K.c->at);
	//a case's word is where its block is
	const an_tab& t = K.c->tab[r->to];
	static avec<u8> on;
	on.n = 0;
	for (u32 k = 0; k < t.n; k++)
		av_add(on);
	for (u32 b = K.b, n = 0; b != NIR_NOBLK && n <= f.nb; b = f.b[b].succ[1], n++)
	{
		const u32 k = (f.b[b].tpc - t.lo) / 4;
		if ((f.b[b].tpc & 3) || k >= t.n || (!on[k] && K.c->tw[t.w0 + k] != K.c->boff[f.b[b].succ[0]]))
			return (void)x_bad("the table's word for %08X isn't b%u", f.b[b].tpc, f.b[b].succ[0]);
		on[k] = 1;
		flow(f.b[b].succ[0]);
	}
	for (u32 k = 0; k < t.n; k++)
		if (!on[k] && K.c->tw[t.w0 + k])
			return (void)x_bad("the table has a word for %08X", t.lo + 4 * k);
}
static void entry(u32 id, bool after)
{
	const u32 i = ent_[id][after];
	if (!i || K.bad)
		return;
	const av_code::entry& p = K.c->ent[i - 1];
	//(constants in front of it , a branch over them)
	ad_insn j;
	if (K.M.pc != p.at && !after && ad_decode(xm_word(K.M, K.M.pc), &j) && j.op == AI_B && j.cc == 14 && !K.rel[(K.M.pc - K.c->at) / 4] && K.M.pc + j.imm == p.at)
		K.M.pc = p.at;
	if (K.M.pc != p.at)
		x_bad("an entry at +%X , that isn't %s it", p.at - K.c->at, after ? "behind" : "before");
	if (K.fuse)
		x_bad("an entry between a shift and the row that does it");
}
//.. how it begins
static void head(u32 b)
{
	x_begin();
	xs_block(K.R);
	xs_block(K.M.s);
	K.framed = bfr[b];
	K.bias = bbias[b];
	K.fuse = 0;
	K.ncv = 0;
	both(A32_BASE, X_base);
	both(A_SP, K.framed ? X_sp : xadd(X_sp, xk(K.frame)));
	//what the function has to give back is where it was , or where its frame has it
	for (u32 l = 0; l < XL_N; l++)
	{
		const u32 at = saved_at(l);
		if (K.framed && at)
			both(at, saved(l));
		else if (kept(l))
			both(l, saved(l));
	}
	for (u32 k = 0; k < JW; k++)
		for (u64 m = jin[b][k]; m; m &= m - 1)
			to_junk(64 * k + (u32)__builtin_ctzll(m));
	for (u32 k = 0; k < 4; k++)
		to_junk(XL_N + k);
	xs_set(K.M.s, XL_FCMP, xany());
	K.M.pc = K.c->boff[b];
}
//.. nobody has touched what isn't his
static void tail()
{
	char t[32];
	for (u32 l = 0; l < XL_N && !K.bad; l++)
	{
		const u32 at = saved_at(l);
		if (K.framed && at && xs_get(K.R, at) != saved(l))
			x_bad("%s's place in the frame has something else", loc_name(l, t));
		else if ((!K.framed || !at) && (kept(l) || l == A32_BASE) && xs_get(K.R, l) != saved(l))
			x_bad("%s is the caller's , it isn't saved", loc_name(l, t));
	}
	if (xs_get(K.R, A_SP) != (K.framed ? X_sp : xadd(X_sp, xk(K.frame))))
		x_bad("sp is somewhere else");
}
static void block(u32 b)
{
	const nfn& f = *K.f;
	K.b = b;
	K.id = f.nn;
	head(b);
	av_st.blocks++;
	const u32 e = blk_lim(f, b);
	for (u32 i = blk_beg(f, b); i < e && !K.bad; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		K.id = id;
		entry(id, false);
		if (K.bad)
			return;
		if (kOps[n.op].fl & OF_TERM)
		{
			K.mr = xs_mark(K.R);
			K.mm = xs_mark(K.M.s);
			K.iway = K.nway = 0;
			K.left = K.clob = K.hev = K.fl = K.deep = false;
			K.some = 0;
			switch (n.op)
			{
			case OP_h_br:
				tail();
				if (at_block(blk_id(n.a[0])))
					flow(blk_id(n.a[0]));
				return;
			case OP_a32_bcc:
				tail();
				branch(blk_id(n.a[1]), blk_id(n.a[2]), xs_cc(K.R, (u32)imm_val(n.a[0])));
				flow(blk_id(n.a[1]));
				flow(blk_id(n.a[2]));
				return;
			case OP_a32_sw:
				tail();
				table(id);
				return;
			case OP_a32_fret:
			case OP_a32_tail:
			case OP_a32_taili:
				ret();
				return;
			}
			if (!x_row(f, id))
				x_bad("no rule for this row (aot_a32_rows.cpp)");
			else if (!K.left)
				x_bad("it doesn't leave");
			return;
		}
		row(id);
		if (K.bad || K.left)
			return;
		if (n.op == OP_a32_gblk && K.bias)
			return (void)x_bad("a head that looks at the time , %d cycles off", K.bias);
		if (n.op == OP_a32_gblk || n.op == OP_a32_gchg || n.op == OP_a32_fchg)
			K.bias += imm_val(n.a[0]) - (n.op != OP_a32_fchg ? (s32)jit_blen(f, f.gidx[id]) : 0);
		entry(id, true);
	}
	if (!K.bad)
		x_bad("it has no end");
}
//how the function finds everything : arguments , nothing else
static void first()
{
	const nfn& f = *K.f;
	memset(jin[0], 0, sizeof(jin[0]));
	const auto set = [](u32 l, bool on) {
		const u64 m = 1ull << (l & 63);
		jin[0][l >> 6] = on ? jin[0][l >> 6] | m : jin[0][l >> 6] & ~m;
	};
	for (u32 l = 0; l < XL_N; l++)
		set(l, !kept(l) && l != A_R10 && l != A32_BASE && l != A_SP);
	for (u32 k = 0; k < f.fr.cv.ni; k++)
		if (u32 l; f.fr.cv.in[k].hr != HR_NONE)
			for (u32 n = locs(f.fr.cv.in[k].hr, &l); n-- > 0;)
				set(l + n, false);
}
template<typename T>
static void size(avec<T>& v, u32 n)
{
	while (v.n < n)
		av_add(v);
	memset((void*)v.p, 0, n * sizeof(T));
}
bool av_check(const nfn& f, const av_code& c, char* err, u32 errcap)
{
	const av_clock clock;
	K.f = &f;
	K.c = &c;
	K.err = err;
	K.cap = errcap;
	K.bad = false;
	K.id = f.nn;
	K.b = 0;
	K.call = 0;
	const nir_frame& x = f.fr;
	K.prol = false;
	for (u32 i = 0; i < f.nseq; i++)
		K.prol |= f.n[f.seq[i]].op == OP_a32_prol;
	K.frame = K.prol ? 8u * x.slots + 8u * x.nd + 4u * (u32)__builtin_popcount(x.g) : 0;
	xs_init(K.R, "row");
	xs_init(K.M.s, "code");
	x_begin();
	const u32 nw = c.len / 4 + 1;
	size(K.rel, nw);
	size(K.site, nw);
	size(K.isb, nw);
	size(K.relo, nw);
	size(K.flt, nw);
	memset(st, 0, f.nb);
	memset(todo, 0, f.nb);
	for (u32 b = 0; b < f.nb; b++)
		memset(jin[b], 0, sizeof(jin[b]));
	memset(ent_, 0, f.nn * sizeof(ent_[0]));
	K.M.c = &c;
	K.M.rel = K.rel.p;
	K.M.isb = K.isb.p;
	K.M.relo = K.relo.p;
	K.M.flt = K.flt.p;
	K.M.pc = c.at;
	if (K.frame > 4 * (XL_STKN - XL_SP0))
		return x_bad("a frame bigger than the checker's");
	const auto in = [&](u32 at) { return !(at & 3) && at - c.at <= c.len; };
	for (u32 i = 0; i < c.nr; i++)
		if (in(c.rel[i].at))
			K.rel[(c.rel[i].at - c.at) / 4] = i + 1;
	for (u32 i = 0; i < c.ns; i++)
		if (in(c.site[i].at))
			K.site[(c.site[i].at - c.at) / 4] = i + 1;
	for (u32 i = 0; i < c.nrelo; i++)
		if (in(c.relo[i].at))
			K.relo[(c.relo[i].at - c.at) / 4] = i + 1;
	for (u32 i = 0; i < c.nflt; i++)
		if (in(c.flt[i].at))
			K.flt[(c.flt[i].at - c.at) / 4] = i + 1;
	for (u32 b = 0; b < f.nb; b++)
		if (f.rpoi[b] != NIR_NOBLK && f.n[f.seq[blk_beg(f, b)]].op != OP_a32_swc)
		{
			if (!in(c.boff[b]))
				return x_bad("b%u isn't in the code", b);
			K.isb[(c.boff[b] - c.at) / 4] = 1;
		}
	for (u32 i = 0; i < c.ne; i++)
		ent_[c.ent[i].id][c.ent[i].after] = (u16)(i + 1);
	if (c.boff[0] != c.at)
		return x_bad("it doesn't begin w/ b0");
	first();
	st[0] = 1;
	bfr[0] = 0;
	bbias[0] = 0;
	todo[0] = 1;
	for (bool any = true; any && !K.bad;)
	{
		any = false;
		for (u32 k = 0; k < f.nrpo && !K.bad; k++)
		{
			const u32 b = f.rpo[k];
			if (!todo[b])
				continue;
			any = true;
			av_st.again += todo[b] == 2;
			todo[b] = 0;
			block(b);
		}
	}
	av_st.fns++;
	const bool ok = !K.bad;
	if (ok && av_tap.code)
		av_tap.code(f, c);
	return ok;
}

//---- a way in ----
//what it has changed so far : its own (r0-r9 r12 , floats , flags , the stack below sp + room) or what w has
static void changed(const xway* w, u32 sp, u32 room)
{
	xstate& s = K.M.s;
	char t[32];
	u32 k;
	if (xs_get(s, A_SP) != sp)
		return (void)x_bad("sp isn't where it was");
	xroot(sp, &k);
	const u32 top = XL_STK + XL_SP0 + (u32)((s32)(k + room) / 4);
	for (u32 i = K.mm, e = s.log.n; i < e && !K.bad; i += 2)
	{
		const u32 l = s.log[i], is = xs_get(s, l), was = xs_get(K.R, l);
		bool ok = is == was || l == A_SP || (l < 16 && (0x13FFu >> l & 1)) || (l >= XL_S && l < XL_MEM) || l == XL_FCMP || (l >= XL_STK && l < top);
		for (u32 q = 0; w && q < w->at.n && !ok; q++)
			//(or it is kept somewhere)
			ok = w->at[q] == l || (kept(l) && w->v[q] == was);
		if (!ok)
			x_bad("%s is changed , nobody asked for it", loc_name(l, t));
	}
}
//ANT_STK : where the guest's address r0 is . as if memory went on there backwards , AN_STK bytes both ways
static bool stack(const xevent& e, const xway& w, u32 lr)
{
	xstate& s = K.M.s;
	u32 k;
	if (e.k != XE_BL || e.cond || e.rel->kind != ANR_STUB || e.rel->to != ANT_STK)
		return false;
	if (xroot(xs_get(s, 0), &k) != w.root || !w.root)
		return x_bad("r0 isn't the guest's stack"), true;
	if (w.lo - (s64)(s32)k < -AN_STK || w.hi - (s64)(s32)k > AN_STK + 4)
		return x_bad("the guest's stack from %d to %d , seen from %d", w.lo, w.hi, (s32)k), true;
	for (u32 l = 0; l < XL_MEM; l++)
		if (l < 16 ? 0x100Eu >> l & 1 : l < XL_S + 16 || l >= XL_S + 32)
			xs_set(s, l, xany());
	xs_set(s, 0, xadd(w.host, xk(0 - k)));
	xs_set(s, A_LR, xk(lr));
	return true;
}
bool av_way(const av_code& c, u32 out, u32 to, u32 frame, u32 lr, void (*want)(void* u, xstate& s, xway& w), void* u, char* err, u32 errcap)
{
	static xway w;
	static avec<u8> did;
	K.f = 0;
	K.c = &c;
	K.err = err;
	K.cap = errcap;
	K.bad = false;
	size(K.rel, c.len / 4 + 1);
	size(K.isb, c.len / 4 + 1);
	for (u32 i = 0; i < c.nr; i++)
		K.rel[(c.rel[i].at - c.at) / 4] = i + 1;
	xs_init(K.R, "want");
	xs_init(K.M.s, "code");
	x_begin();
	xs_block(K.R);
	xs_block(K.M.s);
	K.M.c = &c;
	K.M.rel = K.rel.p;
	K.M.isb = K.isb.p;
	K.M.relo = K.M.flt = 0;
	K.M.pc = c.at;
	const u32 sp = xadd(X_sp, xk(frame));
	both(A_SP, sp);
	both(A32_BASE, X_base);
	for (u32 l = 0; l < XL_N; l++)
		if (kept(l))
			both(l, xk(lr));
	K.mm = xs_mark(K.M.s);
	w.at.n = w.v.n = w.no.n = 0;
	w.root = w.host = 0;
	w.lo = w.hi = 0;
	want(u, K.R, w);
	size(did, w.no.n + 1);
	for (xevent e; run(&e, to) && e.k != XE_AT;)
	{
		u32 k = 0;
		if (stack(e, w, lr))
			continue;
		while (k < w.no.n && (did[k] || w.no[k] != e.cond))
			k++;
		if (e.k != XE_BCC || e.to != out)
			return x_bad("it goes somewhere else");
		if (k == w.no.n)
		{
			char a[500];
			x_text(e.cond, a, sizeof(a));
			return x_bad("it goes away on %s", a);
		}
		did[k] = 1;
		changed(0, sp, 0);
	}
	if (K.bad)
		return false;
	for (u32 k = 0; k < w.no.n; k++)
		if (!did[k])
		{
			char a[500];
			x_text(w.no[k], a, sizeof(a));
			return x_bad("it never asks for %s", a);
		}
	for (u32 k = 0; k < w.at.n; k++)
		if (const u32 is = xs_get(K.M.s, w.at[k]); is != w.v[k])
		{
			char t[32], a[500], b[500];
			x_text(is, a, sizeof(a));
			x_text(w.v[k], b, sizeof(b));
			return x_bad("%s is %s , not %s", loc_name(w.at[k], t), a, b);
		}
	changed(&w, X_sp, frame);
	return !K.bad;
}

//---- the way on ----
//the dispatcher's conditions (aot_run , an_go) , each asked once : no float is left as an f32 (or they are made f64s) , the mode is the
//one it was entered in , the address is code of this image with a way in , there is time . then what it does : the lr the guest has is
//where it goes back to by an_mod.back
static u32 quad(u32 ofs, u32 k)
{
	return x_load(x_ctx(a32_cofs(ofs) + 4 * (s32)k), 4);
}
static bool on(const an_mod& m, u32 from, bool back)
{
	xs_init(K.R, "want");
	xs_init(K.M.s, "code");
	x_begin();
	xs_block(K.R);
	xs_block(K.M.s);
	K.M.pc = from;
	both(A_SP, X_sp);
	both(A32_BASE, X_base);
	K.mm = xs_mark(K.M.s);
	xstate &R = K.R, &M = K.M.s;
	const u32 sp0 = XL_STK + XL_SP0, lr = XL_CTX + (u32)(slot_inf(S_LR).ofs - GC_CTX_OFS) / 4, out = m.goj + 4;
	const u32 pc = back && !m.chk ? xs_get(R, sp0) : xs_get(R, A_R12), dc = xs_get(R, A_R10), who = xk(m.back + (back ? AN_BACK_RET : AN_BACK_GO));
	const u32 glr = back ? pc : xs_get(R, lr), ofs = xsub(pc, quad(CTX_OFS(AN_GO), 1)), to = xs_load(R, xadd(quad(CTX_OFS(AN_GO), 3), ofs), 4);
	u32 late = xk(0), no[4];
	for (u32 k = 0; k < 4; k++)
		late = xor_(late, quad(CTX_OFS(AN_LATE), k));
	const auto cond = [](u32 a, u32 b, u32 cc) {
		const xflags q = x_sub(a, b);
		return x_cc(q.v, cc);
	};
	late = cond(late, xk(0), AC_NE);
	no[0] = cond(x_load(x_ctx(a32_cofs(CTX_OFS(mtag))), 2), quad(CTX_OFS(AN_GO), 0), AC_NE);
	no[1] = cond(ofs, quad(CTX_OFS(AN_GO), 2), AC_HS);
	no[2] = cond(dc, xk(0), AC_LE);
	no[3] = cond(to, xk(0), AC_EQ);
	u32 did = 0;
	const auto same = [&](u32 l, u32 v, const char* what) {
		if (xs_get(M, l) == v)
			return true;
		char a[500], b[500];
		x_text(xs_get(M, l), a, sizeof(a));
		x_text(v, b, sizeof(b));
		return x_bad("+%X: %s is %s , not %s", K.M.pc, what, a, b);
	};
	const auto common = [&]() {
		for (u32 i = K.mm; i < M.log.n && !K.bad; i += 2)
			if (const u32 l = M.log[i]; l >= XL_MEM && l != XL_FCMP && l != sp0 && l != lr && xs_get(M, l) != xs_get(R, l))
				x_bad("+%X: something in memory is changed", K.M.pc);
		return same(A_SP, X_sp, "sp") && same(A32_BASE, X_base, "r11") && same(A_R10, dc, "the clock") && same(A_R12, pc, "r12") && same(lr, glr, "the guest's lr") && !K.bad;
	};
	for (xevent e; run(&e, X_STOP);)
	{
		if (e.k == XE_BL)
		{
			if (e.rel->to != ANT_LATE || e.cond != late || (did & 1))
				return x_bad("+%X: that isn't the call for floats left as f32s", e.at);
			did |= 1;
			//(it changes them alone , and lr)
			xs_set(M, A_LR, xany());
			continue;
		}
		if (e.k == XE_BCC && e.to == out)
		{
			u32 k = 0;
			while (k < 4 && ((did >> (k + 1) & 1) || no[k] != e.cond))
				k++;
			if (k == 4)
				return x_bad("+%X: it leaves on something else", e.at);
			//(what is loaded off the table is behind the test of its range)
			if (k == 3 && !(did & 4))
				return x_bad("+%X: the table is read out of its range", e.at);
			did |= 2u << k;
			if (!common() || !same(sp0, xs_get(R, sp0), "the stack"))
				return false;
			const u32 pc0 = K.M.pc, mk = xs_mark(M);
			K.M.pc = out;
			if (!run(&e, X_STOP) || e.k != XE_B || e.rel->to != ANT_C || !same(A_LR, who, "lr"))
				return x_bad("+%X: that isn't the way to the dispatcher", out);
			xs_back(M, mk);
			K.M.pc = pc0;
			continue;
		}
		if (e.k != XE_JUMP || e.at != m.goj)
			return x_bad("+%X: it goes somewhere else", e.at);
		if (did != 31)
			return x_bad("it never asks for something (%X)", did);
		if (e.x != to)
			return x_bad("it doesn't go where the table says");
		return common() && same(A_LR, xk(m.back), "lr") && same(sp0, xand(glr, xk(~3u)), "where it goes back to");
	}
	return !K.bad;
}
bool av_on(const an_mod& m, const u8* p, char* err, u32 errcap)
{
	av_code c;
	avec<an_rel> rel = { 0, 0, 0 };
	memset((void*)&c, 0, sizeof(c));
	c.p = p;
	c.at = m.back;
	c.len = m.goj + 12 - m.back;
	K.f = 0;
	K.c = &c;
	K.err = err;
	K.cap = errcap;
	K.bad = false;
	size(K.rel, c.len / 4 + 1);
	size(K.isb, c.len / 4 + 1);
	for (u32 e = m.back; e < m.back + c.len; e += 4)
	{
		ad_insn i;
		u32 w;
		memcpy(&w, p + e, 4);
		if (!ad_decode(w, &i))
			return x_bad("+%X: %08X , nobody knows it", e, w);
		for (u32 q = 0; q < ANT_COUNT && (i.op == AI_B || i.op == AI_BL); q++)
			if (q != ANT_GO && e + i.imm == m.stub[q])
			{
				av_add(rel) = an_rel{ e, ANR_STUB, q, 0, 0 };
				K.rel[(e - m.back) / 4] = rel.n;
			}
	}
	c.rel = rel.p;
	c.nr = rel.n;
	K.M.c = &c;
	K.M.rel = K.rel.p;
	K.M.isb = K.isb.p;
	K.M.relo = K.M.flt = 0;
	K.M.adr = true;
	const bool ok = on(m, m.back, true) && on(m, m.stub[ANT_GO], false);
	K.M.adr = false;
	av_free(rel);
	return ok;
}
