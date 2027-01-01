//a way in as code (docs/dynarec/AOT-FILE.md 5.2 , 5.3) : its tests , the frames , what is alive in the hot code made of the context ,
//a branch there . r11 , r10 , lr and the word at sp are the dispatcher's , everything else is anything
#include "aot_nat.h"
#include <algorithm>
#include <stdarg.h>
#include "gc/gekko/gisa.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32_regs.h"
#include "gc/mem/gmem.h"
#include "gc/gc_context.h"

bool an_nojoin, an_noram;
static struct
{
	cbuf* c;
	const an_exp* x;
	u32 base;//has where the word bias off r1 is , NOR none
	s32 bias;
	u32 dt;//a d register nobody wants , 0-15
	u32 gt;//a gpr for what goes on to there
	bool bad;
} W;
#define NOR 0xFFu
static void addk(cbuf& c, u32 rd, u32 rn, u32 k)
{
	//(what the shifter takes , the shorter way)
	const auto parts = [](u32 v) {
		u32 n = 0;
		for (; v; n++)
			v &= ~(0xFFu << (__builtin_ctz(v) & ~1));
		return n;
	};
	const bool sub = parts(0 - k) < parts(k);
	u32 v = sub ? 0 - k : k;
	if (!v && rd != rn)
		a_mov(c, rd, a_reg(rn));
	for (; v; rn = rd)
	{
		const u32 m = v & 0xFFu << (__builtin_ctz(v) & ~1);
		a_dp_i(c, sub ? AD_SUB : AD_ADD, 0, rd, rn, m);
		v &= ~m;
	}
}
static void hptr(cbuf& c, u32 rd, u32 rn)
{
	a_bic(c, rd, rn, a_imm(0x80000000));
	a_sub(c, rd, A32_BASE, a_reg(rd));
}
static void slot_i(u32 rd, u32 s)
{
	const slot_info q = slot_inf(s);
	const s32 o = a32_cofs(q.ofs);
	W.bad |= !(q.ty < T_I32 ? a_ldrb(*W.c, rd, A32_BASE, o) : a_ldr(*W.c, rd, A32_BASE, o));
}
//the guest's word k from address a on : rb , *o where it is
static void eval(u32 e, u32 rd);
static u32 mem(const an_exp& e, u32 rd, u32 room, s32* o)
{
	u32 rb = W.base;
	//(memory lies backwards)
	*o = W.bias - (s32)e.k;
	if (*o > (s32)room || *o < -(s32)room)
	{
		addk(*W.c, rd, rb, (u32)*o);
		rb = rd;
		*o = 0;
	}
	return rb;
}
static void eval_d(u32 e, u32 dd);
static bool dbl(const an_exp& e)
{
	return e.op == ANX_F64 || ((e.op == ANX_SLOT || e.op == ANX_MEM) && slot_inf(e.s).ty == T_F64);
}
//a word into gpr rd , by ip where one isn't enough
static void eval(u32 i, u32 rd)
{
	cbuf& c = *W.c;
	const an_exp& e = W.x[i];
	if (W.bad |= dbl(e); W.bad)
		return;
	switch (e.op)
	{
	case ANX_SLOT:
		slot_i(rd, e.s);
		return;
	case ANX_K:
		a_movk(c, rd, e.k);
		return;
	case ANX_GP:
		a_ldr(c, rd, A32_BASE, a32_cofs(CTX_OFS(gp_fill)));
		a_rsb(c, rd, rd, a_reg(A32_BASE));
		addk(c, rd, rd, e.k);
		return;
	case ANX_MEM: {
		s32 o;
		const u32 rb = mem(e, rd, 4095, &o);
		a_ldr(c, rd, rb, o);
		return;
	}
	case ANX_ADD:
		eval(e.a, rd);
		addk(c, rd, rd, e.k);
		return;
	case ANX_HP:
		eval(e.a, rd);
		hptr(c, rd, rd);
		return;
	case ANX_KEY:
		eval(e.a, rd);
		addk(c, A32_IP, rd, e.k);
		hptr(c, A32_IP, A32_IP);
		a_add(c, rd, rd, a_reg(A32_IP));
		return;
	case ANX_FIELD://(OP_a32_crpack)
		eval(e.a, rd);
		a_add(c, rd, rd, a_reg(rd, AS_LSL, 9));
		a_add(c, rd, rd, a_reg(rd, AS_LSL, 18));
		a_shift(c, rd, rd, AS_LSR, 24);
		return;
	case ANX_F32:
		eval_d(e.a, W.dt);
		a_vcvt_sd(c, 2 * W.dt, W.dt);
		a_vmov_rs(c, rd, 2 * W.dt);
		return;
	case ANX_HALF:
		eval_d(e.a, W.dt);
		a_vmov_rd(c, rd, W.dt, e.k);
		return;
	}
	eval(e.a, rd);
	const u32 op = e.s2, w = e.k;
	if (op == gisa::GOP_extsbx)
		return a_sxtb(c, rd, rd);
	if (op == gisa::GOP_extshx)
		return a_sxth(c, rd, rd);
	if (op == gisa::GOP_cntlzwx)
		return a_clz(c, rd, rd);
	if (op == gisa::GOP_rlwinmx)
	{
		const u32 n = w >> 11 & 31, mb = 0xFFFFFFFFu >> (w >> 6 & 31), me = 0xFFFFFFFFu << (31 - (w >> 1 & 31)), m = (w >> 6 & 31) <= (w >> 1 & 31) ? mb & me : mb | me;
		if (n)
			a_shift(c, rd, rd, AS_ROR, 32 - n);
		if (m != ~0u)
		{
			a_movk(c, A32_IP, m);
			a_and(c, rd, rd, a_reg(A32_IP));
		}
		return;
	}
	eval(e.b, A32_IP);
	switch (op)
	{
	case gisa::GOP_andx:
		a_and(c, rd, rd, a_reg(A32_IP));
		return;
	case gisa::GOP_orx:
		a_orr(c, rd, rd, a_reg(A32_IP));
		return;
	case gisa::GOP_xorx:
		a_eor(c, rd, rd, a_reg(A32_IP));
		return;
	case gisa::GOP_addx:
		a_add(c, rd, rd, a_reg(A32_IP));
		return;
	case gisa::GOP_subfx://(b - a)
		a_rsb(c, rd, rd, a_reg(A32_IP));
		return;
	case gisa::GOP_mullwx:
		a_mul(c, rd, rd, A32_IP);
		return;
	//(six bits of the count , as the host's)
	case gisa::GOP_slwx:
	case gisa::GOP_srwx:
	case gisa::GOP_srawx:
		a_and(c, A32_IP, A32_IP, a_imm(63));
		a_shiftr(c, rd, rd, op == gisa::GOP_slwx ? AS_LSL : op == gisa::GOP_srwx ? AS_LSR
		                                                                         : AS_ASR,
		         A32_IP);
		return;
	}
	W.bad = true;
}
static void eval_d(u32 i, u32 dd)
{
	cbuf& c = *W.c;
	const an_exp& e = W.x[i];
	switch (e.op)
	{
	case ANX_SLOT:
		W.bad |= !dbl(e) || !a_vldr(c, dd, A32_BASE, a32_cofs(slot_inf(e.s).ofs));
		return;
	case ANX_K:
		a_movk(c, A32_IP, e.k);
		a_vmov_dr(c, dd, 0, A32_IP);
		a_movk(c, A32_IP, e.k2);
		a_vmov_dr(c, dd, 1, A32_IP);
		return;
	case ANX_MEM: {
		s32 o;
		const u32 rb = mem(e, W.gt, 1008, &o);
		//(ps1 is there as a float)
		if (e.s >= S_PS1)
		{
			a_vldr_s(c, 2 * W.dt, rb, o);
			a_vcvt_ds(c, dd, 2 * W.dt);
		}
		else
			a_vldr(c, dd, rb, o - 4);
		return;
	}
	case ANX_F64:
		eval(e.a, W.gt);
		a_vmov_sr(c, 2 * W.dt, W.gt);
		a_vcvt_ds(c, dd, 2 * W.dt);
		return;
	}
	W.bad = true;
}
//x in ram , or on to `no`
static void in_ram(cbuf& c, u32 r, u32 no)
{
	a_cmp(c, r, a_imm(RAM_SIZE));
	a_b(c, c.at + no, AC_HS);
}
//what is written when all is read : the context , ip
static bool late(const an_to& t)
{
	return t.k == ANO_C || (t.k == ANO_G && t.n == A32_IP);
}
bool an_way(an_mod& m, u32 k, u32 no)
{
	an_res& r = m.res[k];
	const an_fn& f = m.fn[r.fn];
	cbuf& c = m.c;
	const an_to* const to = m.to.p + r.o0;
	W = { &c, m.x.p + r.x0, NOR, 0, 0, false };
	{
		u32 u = 0;
		for (u32 i = 0; i < r.no; i++)
			u |= to[i].k == ANO_D && to[i].n < 16 ? 1u << to[i].n : to[i].k == ANO_S ? 1u << (to[i].n >> 1)
			                                                                         : 0u;
		//(all are somebody's)
		if (u == 0xFFFF)
			return false;
		W.dt = (u32)__builtin_ctz(~u);
	}
	for (u32 i = r.t0; i < r.t0 + r.nt; i++)
	{
		r.ram |= m.tst[i].ram;
		r.test |= !m.tst[i].ram || !an_noram;
	}
	//---- the stack ---- all of it is off r1
	s32 lo = 0x7FFFFFFF, hi = -0x7FFFFFFF;
	u32 at = 0;
	for (u32 i = 0; i < r.nx; i++)
		if (const an_exp& e = W.x[i]; e.op == ANX_MEM)
		{
			at = e.a;
			lo = std::min(lo, (s32)e.k);
			hi = std::max(hi, (s32)e.k);
		}
	const bool stk = lo <= hi;
	if (stk)
	{
		W.bias = lo >= -AN_STK && hi <= AN_STK ? 0 : lo;
		W.bad = hi - W.bias > AN_STK;
		eval(at, 0);
		addk(c, 0, 0, (u32)W.bias);
		a_bl(c, c.at + m.stub[ANT_STK]);
		W.base = 0;
	}
	//---- the tests ----
	for (u32 i = r.t0; i < r.t0 + r.nt; i++)
	{
		const an_tst& t = m.tst[i];
		if (t.ram && an_noram)
			continue;
		if (t.ram)
		{
			eval(t.e, A_R1);
			in_ram(c, A_R1, no);
			continue;
		}
		const bool d = dbl(W.x[t.e]);
		for (u32 h = 0; h < (d ? 2u : 1u); h++)
		{
			const s32 a = a32_cofs(slot_inf(W.x[t.e].s).ofs), b = a32_cofs(slot_inf(W.x[t.e2].s).ofs);
			a_ldr(c, A_R1, A32_BASE, a + 4 * (s32)h);
			a_ldr(c, A32_IP, A32_BASE, b + 4 * (s32)h);
			a_cmp(c, A_R1, a_reg(A32_IP));
			a_b(c, c.at + no, AC_NE);
		}
	}
	//---- where the function goes back to , the frames ----
	if (r.ret != ANX_NONE)
	{
		eval(r.ret, A_R1);
		a_str(c, A_R1, A_SP, 0);
	}
	if (f.back)
	{
		//(its results are in registers : back by its thunk , as if entered there)
		const u32 v = f.back;
		a_push(c, 1u << A32_BASE | 1u << A_LR);
		av_add(m.relo) = an_reloc{ c.len, AFR_MOV, 0 };
		a_movw(c, A_LR, v & 0xFFFF);
		a_movt(c, A_LR, v >> 16);
	}
	if (r.fr)
	{
		if (f.fr.g)
			a_push(c, f.fr.g);
		if (f.fr.nd)
			a_vpush(c, f.fr.d0, f.fr.nd);
		if (f.fr.slots)
			addk(c, A_SP, A_SP, 0 - 8u * f.fr.slots);
	}
	//---- what is alive ---- into the frame and what the context gets last first : every register is free then
	u32 g = 0, nc = 0;
	for (u32 i = 0; i < r.no; i++)
	{
		g |= to[i].k == ANO_G ? 1u << to[i].n : 0u;
		nc += late(to[i]);
	}
	const u32 no_g = g | 1u << A32_IP | 1u << A32_BASE | 1u << A32_DC | 1u << A_SP | (r.fr && (f.fr.g >> A_LR & 1) ? 0u : 1u << A_LR) | 0xFFFF8000u;
	W.bad |= (g & (1u << A32_BASE | 1u << A32_DC)) != 0;
	//(a register that gets something keeps it no longer than that : another one , or it is the last)
	if (stk && (g & 1) && ~no_g)
	{
		W.base = (u32)(31 - __builtin_clz(~no_g));
		a_mov(c, W.base, a_reg(0));
	}
	W.gt = W.base == 0;
	if (nc)
		addk(c, A_SP, A_SP, 0 - 8 * nc);
	const auto word = [&](u32 e, u32 ofs) {
		eval(e, W.gt);
		W.bad |= !a_str(c, W.gt, A_SP, (s32)ofs);
	};
	const auto pair = [&](u32 e, u32 ofs) {
		eval_d(e, W.dt);
		W.bad |= !a_vstr(c, W.dt, A_SP, (s32)ofs);
	};
	for (u32 i = 0, k = 0; i < r.no; i++)
	{
		const an_to& t = to[i];
		const u32 o = late(t) ? 8 * k : 8 * nc + f.spl + 8 * t.n;
		k += late(t);
		if (t.k == ANO_FD || (t.k == ANO_C && slot_inf(t.n).ty == T_F64))
			pair(t.e, o);
		else if (t.k == ANO_F || late(t))
			word(t.e, o);
	}
	for (u32 i = 0; i < r.no; i++)
		if (to[i].k == ANO_D)
			eval_d(to[i].e, to[i].n);
		else if (to[i].k == ANO_S)
		{
			eval(to[i].e, W.gt);
			a_vmov_sr(c, to[i].n, W.gt);
		}
	for (u32 i = r.no; i-- > 0;)
		if (to[i].k == ANO_G && !late(to[i]))
			eval(to[i].e, to[i].n);
	addk(c, A32_DC, A32_DC, 0 - (u32)r.clk);
	u32 ip = NOR;
	for (u32 i = 0, k = 0; i < r.no; i++)
	{
		if (!late(to[i]))
			continue;
		if (to[i].k == ANO_G)
		{
			ip = 8 * k++;
			continue;
		}
		const slot_info q = slot_inf(to[i].n);
		const s32 o = a32_cofs(q.ofs);
		for (u32 h = 0; h < (q.ty == T_F64 ? 2u : 1u); h++)
		{
			a_ldr(c, A32_IP, A_SP, (s32)(8 * k + 4 * h));
			W.bad |= !(q.ty < T_I32 ? a_strb(c, A32_IP, A32_BASE, o) : a_str(c, A32_IP, A32_BASE, o + 4 * (s32)h));
		}
		k++;
	}
	if (ip != NOR)
		a_ldr(c, A32_IP, A_SP, (s32)ip);
	if (nc)
		addk(c, A_SP, A_SP, 8 * nc);
	a_b(c, c.at + r.at);
	return !W.bad && !c.oflow;
}

//---- the text ---- r4=r3 s2=f32(f3.0) [2]=hp(r5)+0x8 r6=ld(r1+0x14:r31) lr'=ld(r1+0x24:r0) ; ram(r3+0x4) r3==r5
struct tb
{
	char* p;
	u32 cap, n;
};
static void out(tb& b, const char* fmt, ...) NGC_PRINTF(2, 3);
static void out(tb& b, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	const int k = vsnprintf(b.n < b.cap ? b.p + b.n : 0, b.n < b.cap ? b.cap - b.n : 0, fmt, a);
	va_end(a);
	b.n += k > 0 ? (u32)k : 0;
}
static void exp_str(tb& b, const an_exp* x, u32 i)
{
	const an_exp& e = x[i];
	char t[16];
	static const char* const fn[] = { "", "", "", "ld", "", "hp", "key", "f32", "f64", "field", "half" };
	switch (e.op)
	{
	case ANX_SLOT:
		out(b, "%s", slot_name(e.s, t));
		return;
	case ANX_K:
		e.k2 ? out(b, "0x%X%08X", e.k2, e.k) : out(b, "0x%X", e.k);
		return;
	case ANX_GP:
		out(b, "gp+0x%X", e.k);
		return;
	case ANX_ADD:
		exp_str(b, x, e.a);
		out(b, "+0x%X", e.k);
		return;
	case ANX_OP:
		out(b, "%s(", gisa::desc(e.s2).name);
		exp_str(b, x, e.a);
		out(b, ",");
		e.s2 == gisa::GOP_rlwinmx || e.s2 == gisa::GOP_extsbx || e.s2 == gisa::GOP_extshx || e.s2 == gisa::GOP_cntlzwx ? out(b, "0x%08X", e.k) : exp_str(b, x, e.b);
		out(b, ")");
		return;
	}
	out(b, "%s(", fn[e.op]);
	exp_str(b, x, e.a);
	if (e.op == ANX_MEM)
		out(b, "+0x%X:%s", e.k, slot_name(e.s, t));
	else if (e.k)
		out(b, ",0x%X", e.k);
	out(b, ")");
}
const char* an_way_str(const an_exp* x, const an_to* o, u32 no, const an_tst* t, u32 nt, u16 ret, char* p, u32 cap)
{
	tb b = { p, cap, 0 };
	char s[16];
	p[0] = 0;
	for (u32 i = 0; i < no; i++)
	{
		const an_to& q = o[i];
		out(b, "%s", i ? " " : "");
		q.k == ANO_C ? out(b, "ctx.%s", slot_name(q.n, s)) : q.k >= ANO_F ? out(b, q.k == ANO_F ? "[%u]" : "[%u]d", q.n)
		                                                                  : out(b, "%c%u", "rsd"[q.k], q.n);
		out(b, "=");
		exp_str(b, x, q.e);
	}
	if (ret != ANX_NONE)
	{
		out(b, " lr'=");
		exp_str(b, x, ret);
	}
	for (u32 i = 0; i < nt; i++)
	{
		out(b, "%s", i ? " " : " ; ");
		out(b, "%s", t[i].ram ? "ram(" : "");
		exp_str(b, x, t[i].e);
		out(b, "%s", t[i].ram ? ")" : "==");
		if (!t[i].ram)
			exp_str(b, x, t[i].e2);
	}
	return p;
}
