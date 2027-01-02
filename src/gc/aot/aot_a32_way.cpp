//a way in against its recipe (aot_a32_valid.h) : what each value of an_mod.x is , said from what ANX_* mean , not from aot_rcp.cpp's code
#include "aot_a32_chk.h"
#include <algorithm>
#include "gc/gc_context.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/a32.h"
#include "gc/mem/gmem.h"

static struct
{
	const an_mod* m;
	const an_res* r;
	u32 frame, lr;//bytes ; what the function finds in lr
	xstate* s;
	xway* w;
} Y;
static u32 ctx(u32 o, u32 n)
{
	return xs_load(*Y.s, xadd(X_base, xk((u32)a32_cofs(o))), n);
}
static u32 slot(u32 s)
{
	const slot_info q = slot_inf(s);
	return q.ty == T_F64 ? xpr(ctx(q.ofs, 4), ctx(q.ofs + 4, 4)) : ctx(q.ofs, q.ty < T_I32 ? 1 : 4);
}
static u32 host(u32 a)//guest memory lies backwards below r11
{
	return xsub(X_base, xand(a, xk(0x7FFFFFFF)));
}
//the guest's word at a + k
static u32 stack(u32 a, u32 k)
{
	xway& w = *Y.w;
	u32 o;
	const u32 root = xroot(xadd(a, xk(k)), &o);
	if (w.root && w.root != root)
		return x_bad("two stacks"), X_junk;
	w.lo = w.root ? std::min(w.lo, (s32)o) : (s32)o;
	w.hi = w.root ? std::max(w.hi, (s32)o) : (s32)o;
	w.root = root;
	w.host = xmk(X_AFTER, 2, root);
	return xs_load(*Y.s, xadd(w.host, xk(0 - o)), 4);
}
static u32 value(u32 i);
static u32 insn(const an_exp& e)
{
	const u32 a = value(e.a), w = e.k;
	switch (e.s2)
	{
	case gisa::GOP_extsbx:
		return xbf(a, 0, 8, true);
	case gisa::GOP_extshx:
		return xbf(a, 0, 16, true);
	case gisa::GOP_cntlzwx:
		return xmk(X_CLZ, 0, a);
	case gisa::GOP_rlwinmx: {
		u32 m = 0;
		for (u32 k = w >> 6 & 31;; k = (k + 1) & 31)
		{
			m |= 0x80000000u >> k;
			if (k == (w >> 1 & 31))
				break;
		}
		const u32 n = w >> 11 & 31;
		return xand(n ? xshk(AH_ROR, a, 32 - n) : a, xk(m));
	}
	}
	const u32 b = value(e.b), n = xand(b, xk(63));
	switch (e.s2)
	{
	case gisa::GOP_andx:
		return xand(a, b);
	case gisa::GOP_orx:
		return xor_(a, b);
	case gisa::GOP_xorx:
		return xeor(a, b);
	case gisa::GOP_addx:
		return xadd(a, b);
	case gisa::GOP_subfx:
		return xsub(b, a);
	case gisa::GOP_mullwx:
		return xmk(X_MUL, 0, std::min(a, b), std::max(a, b));
	case gisa::GOP_slwx:
		return xsh(AH_LSL, a, n);
	case gisa::GOP_srwx:
		return xsh(AH_LSR, a, n);
	case gisa::GOP_srawx:
		return xsh(AH_ASR, a, n);
	}
	return x_bad("a value by an insn nobody knows"), X_junk;
}
static u32 value(u32 i)
{
	const an_exp& e = Y.m->x[Y.r->x0 + i];
	switch (e.op)
	{
	case ANX_SLOT:
		return slot(e.s);
	case ANX_K:
		return e.k2 ? xd((u64)e.k2 << 32 | e.k) : xk(e.k);
	case ANX_GP:
		return xadd(xsub(X_base, ctx(CTX_OFS(gp_fill), 4)), xk(e.k));
	case ANX_MEM: {
		const u32 a = value(e.a), x = stack(a, e.k);
		return slot_inf(e.s).ty != T_F64 ? x : e.s >= S_PS1 ? xfp(XF_DS, x)
		                                                    : xpr(stack(a, e.k + 4), x);
	}
	case ANX_ADD:
		return xadd(value(e.a), xk(e.k));
	case ANX_HP:
		return host(value(e.a));
	case ANX_KEY: {
		const u32 a = value(e.a);
		return xadd(a, host(xadd(a, xk(e.k))));
	}
	case ANX_F32:
		return xfp(XF_SD, value(e.a));
	case ANX_F64:
		return xfp(XF_DS, value(e.a));
	case ANX_FIELD: {
		//(bit 0 of each byte , as OP_a32_crpack)
		const u32 a = value(e.a), b = xadd(a, xshk(AH_LSL, a, 9));
		return xshk(AH_LSR, xadd(b, xshk(AH_LSL, b, 18)), 24);
	}
	case ANX_HALF:
		return e.k ? xhi(value(e.a)) : xlo(value(e.a));
	case ANX_OP:
		return insn(e);
	}
	return x_bad("a value nobody knows"), X_junk;
}
static u32 dbl(u32 i)//(a constant : k2 may be 0)
{
	const an_exp& e = Y.m->x[Y.r->x0 + i];
	return e.op == ANX_K ? xd((u64)e.k2 << 32 | e.k) : value(i);
}
static void put(u32 l, u32 v)
{
	for (u32 k = 0; k < Y.w->at.n; k++)
		if (Y.w->at[k] == l)
			return (void)x_bad("one place twice");
	av_add(Y.w->at) = l;
	av_add(Y.w->v) = v;
}
static void put_d(u32 l, u32 v)
{
	put(l, xlo(v));
	put(l + 1, xhi(v));
}
static void want(void*, xstate& s, xway& w)
{
	const an_mod& m = *Y.m;
	const an_res& r = *Y.r;
	const an_fn& f = m.fn[r.fn];
	Y.s = &s;
	Y.w = &w;
	const u32 sp0 = XL_STK + XL_SP0;
	for (u32 i = r.t0; i < r.t0 + r.nt; i++)
	{
		const an_tst& t = m.tst[i];
		const auto no = [&](u32 a, u32 b, u32 cc) {
			const xflags q = x_sub(a, b);
			av_add(w.no) = x_cc(q.v, cc);
		};
		if (t.ram && an_noram)
			continue;
		const u32 a = value(t.e), b = t.ram ? 0 : value(t.e2);
		if (t.ram)
			no(a, xk(RAM_SIZE), 2);
		else if (slot_inf(m.x[r.x0 + t.e].s).ty == T_F64)
			no(xlo(a), xlo(b), 1), no(xhi(a), xhi(b), 1);
		else
			no(a, b, 1);
	}
	//the word the dispatcher left at sp , the frames above it , each w/ what the function gives back
	u32 lr = xs_get(s, A_LR), g = Y.frame / 4;
	if (r.ret != ANX_NONE)
		put(sp0 + g, value(r.ret));
	if (f.back)
	{
		put(sp0 + --g, lr);
		put(sp0 + --g, X_base);
		lr = xk(Y.lr);
	}
	if (r.fr)
	{
		for (u32 k = 16; k-- > 0;)
			if (f.fr.g >> k & 1)
				put(sp0 + --g, k == A_LR ? lr : xs_get(s, k));
		g -= 2 * f.fr.nd;
		for (u32 k = 0; k < 2u * f.fr.nd; k++)
			put(sp0 + g + k, xs_get(s, XL_S + 2 * f.fr.d0 + k));
	}
	if (!r.fr || !(f.fr.g >> A_LR & 1))
		put(A_LR, lr);
	put(A32_DC, xsub(xs_get(s, A32_DC), xk((u32)r.clk)));
	for (u32 i = r.o0; i < r.o0 + r.no; i++)
	{
		const an_to& t = m.to[i];
		const u32 sl = sp0 + (f.spl + 8 * t.n) / 4;
		switch (t.k)
		{
		case ANO_G:
			put(t.n, value(t.e));
			break;
		case ANO_S:
			put(XL_S + t.n, value(t.e));
			break;
		case ANO_D:
			put_d(XL_S + 2 * t.n, dbl(t.e));
			break;
		case ANO_F:
			put(sl, value(t.e));
			break;
		case ANO_FD:
			put_d(sl, dbl(t.e));
			break;
		case ANO_C: {
			const slot_info q = slot_inf(t.n);
			const u32 l = XL_CTX + (q.ofs - GC_CTX_OFS) / 4, b = 8 * (q.ofs & 3);
			if (q.ty == T_F64)
				put_d(l, dbl(t.e));
			else if (q.ty >= T_I32)
				put(l, value(t.e));
			else
			{
				//(bytes of one word)
				u32 k = 0;
				while (k < w.at.n && w.at[k] != l)
					k++;
				if (k == w.at.n)
					put(l, xs_get(s, l));
				w.v[k] = xbfi(w.v[k], value(t.e), b, 8);
			}
			break;
		}
		}
	}
}
bool av_res(const an_mod& m, const u8* p, u64 at, u32 k, u32 from, u32 out, char* err, u32 errcap)
{
	const an_res& r = m.res[k];
	const an_fn& f = m.fn[r.fn];
	//its code ends w/ the branch , what it calls is told by where that is
	avec<an_rel> rel = { 0, 0, 0 };
	u32 e = from;
	bool ok = false;
	for (ad_insn i; !ok && e + 4 <= m.c.len; e += 4)
	{
		u32 w;
		memcpy(&w, p + e, 4);
		if (!ad_decode(w, &i))
			break;
		ok = i.op == AI_B && i.cc == 14;
		if (i.op != AI_BL)
			continue;
		u32 q = 0;
		while (q < ANT_COUNT && e + i.imm != m.stub[q])
			q++;
		av_add(rel) = an_rel{ e, ANR_STUB, q, 0, 0 };
	}
	av_code c;
	memset((void*)&c, 0, sizeof(c));
	c.p = p;
	c.at = from;
	c.len = e - from;
	c.rel = rel.p;
	c.nr = rel.n;
	Y = { &m, &r, (f.back ? 8u : 0u) + (r.fr ? 8u * f.fr.slots + 8u * f.fr.nd + 4u * (u32)__builtin_popcount(f.fr.g) : 0u), (u32)at + f.back, 0, 0 };
	if (!ok)
		snprintf(err, errcap, "it has no end");
	else if (Y.frame > 4 * (XL_STKN - XL_SP0))
	{
		snprintf(err, errcap, "a frame bigger than the checker's");
		ok = false;
	}
	ok = ok && av_way(c, out, r.at, Y.frame, (u32)at + m.back, want, 0, err, errcap);
	av_free(rel);
	return ok;
}
