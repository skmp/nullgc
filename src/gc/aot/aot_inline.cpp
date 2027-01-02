//what was a call of C and is a few insns (docs/dynarec/AOT-FILE.md 3) : divides , the time
#include "aot_opt.h"
#include "aot_nat.h"
#include "gc/gc_context.h"
#include "gc/gekko/timer.h"

static bool sel_div(sctx& S, u32 id, const irn& n)
{
	if (!(S.f->props & P_FN))
		return false;
	const u32 as = aot_cur.p ? aot_cur.p->cfg->assume & AA_DIV_DEFINED : 0u;
	aot_cur.assumed |= as;
	const opnd b = s_reg(S, n.a[1], T_I32), a = s_reg(S, n.a[0], T_I32);
	s_def(S, id, 0, vo(s_add(S, n.op == OP_divs ? OP_a32_divs : OP_a32_divu, T_I32, a, b, 0, as != 0)));
	return true;
}
bool a32_time_ctx;
static bool sel_time(sctx& S, u32 id, const irn& n)
{
	if (!(S.f->props & P_FN) || !a32_time_ctx)
		return false;
	s_def(S, id, 0, vo(s_add(S, OP_a32_rdtime, T_I32, 0, 0, 0, kval(S, n.a[0], T_I8))));
	return true;
}
void a32_sel_inline_reg(sel_reg_fn* reg)
{
	reg(OP_divs, sel_div);
	reg(OP_divu, sel_div);
	reg(OP_rdtime, sel_time);
}
static void e_div(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	const u32 a = hreg_of(f, f.n[id].a[0]), b = hreg_of(f, f.n[id].a[1]), d = dreg(f, id);
	const bool sg = f.n[id].op == OP_a32_divs, all = !f.aux[id];
	//(x / 0 as the interpreter has it . d may be one of the two)
	if (all && !sg)
		a_cmp(c, b, a_imm(0));
	a_vmov_sr(c, 12, a);
	a_vmov_sr(c, 14, b);
	a_vcvt_di(c, 6, 12, sg);
	a_vcvt_di(c, 7, 14, sg);
	a_vdiv(c, 6, 6, 7);
	a_vcvt_id(c, 12, 6, sg, true);
	const u32 q = all && sg && (d == a || d == b) ? (u32)A32_IP : d;
	a_vmov_rs(c, q, 12);
	if (!all)
		return;
	if (!sg)
	{
		a_mov(c, d, a_imm(0), AC_EQ);
		return;
	}
	a_cmp(c, b, a_imm(0));
	a_dp(c, AD_MOV, 0, q, 0, a_reg(a, AS_ASR, 31), AC_EQ);
	a_dp(c, AD_CMN, 1, 0, b, a_imm(1));
	a_cmp(c, a, a_imm(0x80000000u), AC_EQ);
	a_dp(c, AD_MVN, 0, q, 0, a_imm(0), AC_EQ);
	if (q != d)
		a_mov(c, d, a_reg(q));
}
static void e_time(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	const u32 d = dreg(f, id), k = f.aux[id];
	verify(d != A32_IP);
	if (!E.nat)
	{
		e_fail(E, "nobody has said the time", id);
		return;
	}
	const s32 rem = an_rem(E, id);
	an_clocked(E, id, rem, true);
	//cycles since the tick the context says
	a_ldr(c, d, A32_BASE, CTX_OFS(AN_TCYC));
	a_sub(c, d, d, a_reg(A32_DC));
	for (u32 i = 0, r = (u32)(rem < 0 ? -rem : rem); i < 32; i += 8)
		if (r >> i & 0xFF)
			rem < 0 ? a_add(c, d, d, a_imm(r & 0xFFu << i)) : a_sub(c, d, d, a_imm(r & 0xFFu << i));
	//.. ticks * 8
	static_assert(TB_DIV == 12, "the constant");
	a_movk(c, A32_IP, 0xAAAAAAABu);
	a_umull(c, A32_IP, d, d, A32_IP);
	if (k == 2)
	{
		a_ldr(c, A32_IP, A32_BASE, CTX_OFS(AN_TDEC));
		a_sub(c, d, A32_IP, a_reg(d, AS_LSR, 3));
		return;
	}
	a_ldr(c, A32_IP, A32_BASE, CTX_OFS(AN_TTB));
	if (!k)
	{
		a_add(c, d, A32_IP, a_reg(d, AS_LSR, 3));
		return;
	}
	a_dp(c, AD_CMN, 1, 0, A32_IP, a_reg(d, AS_LSR, 3));
	a_ldr(c, d, A32_BASE, CTX_OFS(AN_TTB) + 4);
	a_dp(c, AD_ADC, 0, d, d, a_imm(0));
}
bool a32_emit_inline(ectx& E, u32 id)
{
	switch (E.f->n[id].op)
	{
	case OP_a32_divs:
	case OP_a32_divu:
		e_div(E, id);
		return true;
	case OP_a32_rdtime:
		e_time(E, id);
		return true;
	}
	return false;
}
