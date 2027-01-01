//functions we do ourselves (docs/dynarec/AOT-STAGES.md stage 6) : the table , the rows , the calls of them
#include "aot_opt.h"
#include "aot_hle.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/mtag.h"
#include "gc/host/video_out.h"

//---- the ops ----
void ev_fsqrt(u64* r, const u64* a, u32 aux)
{
	f64 x;
	memcpy(&x, a, 8);
	//(the host's nan has another sign)
	if (x < 0)
	{
		r[0] = 0x7FF8000000000000ull;
		return;
	}
	x = __builtin_sqrt(x);
	memcpy(r, &x, 8);
}
void ev_gcyc(u64* r, const u64* a, u32 aux)
{
	gc_ctx()->scyc += (u32)a[0];
}
void ev_hcpy(u64* r, const u64* a, u32 aux)
{
	r[0] = aot_hcpy((u32)a[0], (u32)a[1], (u32)a[2]);
}
void ev_hset(u64* r, const u64* a, u32 aux)
{
	r[0] = aot_hset((u32)a[0], (u32)a[1], (u32)a[2]);
}

//---- the table ----
static opnd l_sqrt(lctx& L)
{
	l_wr(L, S_PS0 + 1, l_emit(L, OP_fsqrt, T_F64, l_rd(L, S_PS0 + 1)));
	return 0;
}
static opnd l_mem(lctx& L, u16 op)
{
	const opnd d = l_rd(L, s_gpr(3)), s = l_rd(L, s_gpr(4));
	return l_emit(L, op, T_I32, d, s, l_rd(L, s_gpr(5)));
}
static opnd l_memcpy(lctx& L)
{
	return l_mem(L, OP_hcpy);
}
static opnd l_memset(lctx& L)
{
	return l_mem(L, OP_hset);
}
static const aot_hle kHle[] = {
	//(ieee's root , a bit at a time in integer code : its cycles depend a little on the bits , one number for all)
	{ "sqrt", AH_FP, "f1.0", "f1.0", 1054, l_sqrt },
	{ "memcpy", AH_OWN, "", "", 0, l_memcpy },
	{ "memset", AH_OWN, "", "", 0, l_memset },
};
const aot_hle* aot_hle_no(u32 i)
{
	return i < sizeof(kHle) / sizeof(kHle[0]) ? &kHle[i] : 0;
}
void aot_hle_set(const char* w, sset* s)
{
	*s = ss_none();
	if (*w)
		ss_word(s, w, (u32)strlen(w));
}
const aot_hle* aot_hle_at(const aot_prog& p, const aot_site& s)
{
	return s.hle == AHS_ON ? aot_hle_no(aot_config_fn(*p.cfg, p.fn[p.tgt[s.t0]].pc)->hle - 1u) : 0;
}

//---- where ----
static bool is_code(const aot_cfn& k)
{
	u32 c = 0;
	for (u32 i = 0; i < k.hlen; i++)
	{
		const u8 b = (u8)(g_fetch32(k.pc + (i & ~3u)) >> (24 - 8 * (i & 3)));
		c = vo_crc32(c, &b, 1);
	}
	if (k.hlen && c != k.hcrc)
		printf("aot: config : %08X isn't the %s the line is for : its code's crc is %08X\n", k.pc, aot_hle_no(k.hle - 1u)->name, c);
	return !k.hlen || c == k.hcrc;
}
void aot_hle_mark(aot_prog& p)
{
	p.hno.n = 0;
	bool any = false;
	for (u32 i = 0; i < p.site.n; i++)
		p.site[i].hle = AHS_NONE;
	for (u32 i = 0; i < p.cfg->fn.n; i++)
	{
		aot_cfn& k = p.cfg->fn[i];
		if (k.hle && !is_code(k))
		{
			k.hle = 0;
			p.cfg_bad = true;
		}
		any |= k.hle != 0;
	}
	if (!any || !aot_on(*p.cfg, ANP_HLE))
		return;
	for (u32 i = 0; i < p.site.n; i++)
	{
		aot_site& s = p.site[i];
		if ((s.kind != LE_CALL && s.kind != LE_TAIL) || !s.all || s.nt != 1)
			continue;
		const aot_fn& t = p.fn[p.tgt[s.t0]];
		const aot_cfn* k = aot_config_fn(*p.cfg, t.pc);
		if (!k || !k->hle || (k->fl & (ACF_CTXSW | ACF_NORET)) || (t.fl & AFN_NORET))
			continue;
		if ((aot_hle_no(k->hle - 1u)->fl & AH_FP) && (!jit_fp_fast || !(p.mtag & MT_FPX0)))
			continue;
		s.hle = AHS_ON;
	}
}
bool aot_hle_lift(void* u, lctx& L, u16* own)
{
	const aot_prog& p = *((const aot_env*)u)->p;
	const aot_fn& f = p.fn[((const aot_env*)u)->fn];
	const aot_site* s = 0;
	for (u32 i = 0; i < f.ns && !s; i++)
		if (p.site[f.s0 + i].pc == L.gpc)
			s = &p.site[f.s0 + i];
	const aot_hle* h = s ? aot_hle_at(p, *s) : 0;
	if (!h)
		return false;
	const u32 n = aot_config_fn(*p.cfg, p.fn[p.tgt[s->t0]].pc)->hcyc;
	opnd c = h->lift(L);
	if (h->fl & AH_OWN)
	{
		const u16 did = l_newblk(L, 0);
		*own = l_newblk(L, 0);
		l_cbr(L, l_emit(L, OP_cmpeq, T_I1, c, mk_imm(0)), *own, did);
		l_at(L, did);
	}
	if (n || !c)
		c = l_k32(L, n ? n : h->cycles);
	l_emit(L, OP_gcyc, T_NONE, c);
	return true;
}

//---- A32 ----
static bool sel_fsqrt(sctx& S, u32 id, const irn& n)
{
	s_def(S, id, 0, vo(s_add(S, OP_a32_fsqrt, T_F64, s_reg(S, n.a[0], T_F64), 0, 0, 0)));
	return true;
}
static bool sel_gcyc(sctx& S, u32 id, const irn& n)
{
	const bool k = isk(S, n.a[0]);
	s_add(S, OP_a32_gcyc, T_NONE, k ? 0 : s_reg(S, n.a[0], T_I32), 0, 0, k ? kval(S, n.a[0], T_I32) : 0);
	return true;
}
void a32_sel_hle_reg(sel_reg_fn* reg)
{
	reg(OP_fsqrt, sel_fsqrt);
	reg(OP_gcyc, sel_gcyc);
}
bool a32_emit_hle(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	switch (n.op)
	{
	case OP_a32_fsqrt:
		a_vsqrt(c, dreg(f, id), hreg_of(f, n.a[0]));
		return true;
	case OP_a32_gcyc:
		if (n.a[0])
			a_sub(c, A32_DC, A32_DC, a_reg(hreg_of(f, n.a[0])));
		//(up to 65535 , 8 bits at a time)
		if (!n.a[0] && f.aux[id] & 0xFF00)
			a_sub(c, A32_DC, A32_DC, a_imm(f.aux[id] & 0xFF00));
		if (!n.a[0] && f.aux[id] & 0xFF)
			a_sub(c, A32_DC, A32_DC, a_imm(f.aux[id] & 0xFF));
		return true;
	}
	return false;
}
void a32_emit_hle_tail(ectx& E, u32 i)
{
	e_fail(E, "no tail", E.cold[i].id);
}
