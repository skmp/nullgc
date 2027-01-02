//what native code calls C by (docs/dynarec/AOT-FILE.md 3) : the functions themselves , the sites' code , the stubs
#include "aot_run.h"
#include "aot_file.h"
#include "gc/gc_context.h"
#include <unistd.h>
#include "gc/jit/nir.h"
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/exceptions.h"
#include "gc/gekko/gekko_int.h"
#include "gc/gekko/mtag.h"
#include "gc/mem/gmem.h"
#include "aot_regs.h"
#include "gc/mem/gpipe.h"
#undef pc
#undef npc
#undef msr
#undef gpr
#undef fpr
#undef fpscr
#undef cr
#undef spr

//---- memory ----
#define HM_CYC 4096//the clock isn't looked at meanwhile , the events of a longer one would be late
//newlib's memcpy and memset , the plain c ones (words when both are aligned , four at a time) as gcc makes them : their insns
static u32 cpy_cyc(u32 d, u32 s, u32 n)
{
	u32 c = 6;
	if (n > 15)
	{
		c += 3;
		if (!((d | s) & 3))
		{
			c += 1 + 13 * (n >> 4) + 2 + 7 * (n >> 2 & 3) + 1;
			n &= 3;
		}
	}
	return n ? c + 7 * n + 1 : c;
}
static u32 set_cyc(u32 d, u32 n)
{
	u32 c = 6;
	if (n > 3)
	{
		c += 2;
		if (!(d & 3))
		{
			c += 8 + (n > 15 ? 8 * (n >> 4) + 1 : 0) + 2 + 5 * (n >> 2 & 3) + 1;
			n &= 3;
		}
	}
	return n ? c + 5 * n + 1 : c;
}
u32 aot_hcpy(u32 d, u32 s, u32 n)
{
	const u32 cyc = n > HM_CYC ? ~0u : cpy_cyc(d, s, n);
	if (cyc > HM_CYC)
		return 0;
	if (n)
	{
		const u32 pd = mem_fast_pa(d, n), ps = mem_fast_pa(s, n);
		if (pd == 0xFFFFFFFF || ps == 0xFFFFFFFF || (pd < ps + n && ps < pd + n))
			return 0;
		memcpy(gptr(pd, n), gptr(ps, n), n);
	}
	return cyc;
}
u32 aot_hset(u32 d, u32 v, u32 n)
{
	const u32 cyc = n > HM_CYC ? ~0u : set_cyc(d, n);
	if (cyc > HM_CYC)
		return 0;
	if (n)
	{
		const u32 pd = mem_fast_pa(d, n);
		if (pd == 0xFFFFFFFF)
			return 0;
		memset(gptr(pd, n), (u8)v, n);
	}
	return cyc;
}

//---- f32s in the context ----
void an_late()
{
	u8* const k = (u8*)&gc_ctx()->AN_LATE;
	u32 w[4];
	memcpy(w, k, 16);
	//(mostly there is none)
	if (!(w[0] | w[1] | w[2] | (w[3] & 0xFFFF)))
		return;
	for (u32 r = 0; r < LT_N; r++)
	{
		if (!k[r])
			continue;
		f32 x[2];
		memcpy(x, mem_base + slot_inf(S_PS1 + r).ofs, 8);
		const f64 a = x[1], b = x[k[r] == LT_ONE];
		memcpy(mem_base + slot_inf(S_PS0 + r).ofs, &a, 8);
		memcpy(mem_base + slot_inf(S_PS1 + r).ofs, &b, 8);
		k[r] = 0;
		an_st.late++;
	}
}

//---- as they are called ---- (aot_cfn.def)
//T : the context's clock and pc are this insn's
static INLINE void t_in(u32 pc, s32 left)
{
	gc_context* c = gc_ctx();
	c->scyc = aot_dcref - (u64)(s64)left;
	c->pc = pc;
	c->npc = pc + 4;
	c->exc_taken = 0;
}
//on at the next one
static INLINE u64 t_on(u32 v)
{
	return v | (u64)(u32)aot_clk_out(0) << 32;
}
//.. unless it was an exception , left the mode (mt : the one before it) or went somewhere else : its own cycle is over then
static u64 t_out(u32 v, u32 pc, u32 mt)
{
	gc_context* c = gc_ctx();
	if (!c->exc_taken && !((c->mtag ^ mt) & ~MT_QID) && c->npc == pc + 4)
		return t_on(v);
	c->exc_taken = 0;
	c->scyc++;
	return v | (u64)AN_LEFT << 32;
}
//(from OP_M_FIRST on)
static constexpr u32 kFl[] = {
#define OP(n, l, s, f, e) f,
#include "gc/jit/nir_ops.inc"
#undef OP
};
static_assert(sizeof(kFl) / sizeof(kFl[0]) == OP_COUNT - OP_M_FIRST, "a word a row");
template<ev_fn* ev, u32 op, u32 n, u32 x>
static INLINE u64 t_ev(u32 a, u32 b, u32 pc, s32 left)
{
	const u32 mt = gc_ctx()->mtag;
	const u64 q[3] = { n > 0 ? a : 0, n > 1 ? b : 0, 0 };
	u64 r[2] = { 0, 0 };
	t_in(pc, left);
	ev(r, q, !x ? 0 : n ? b
	                    : a);
	if (kFl[op - OP_M_FIRST] & OF_SYNC)
		return t_out((u32)r[0], pc, mt);
	//(nobody looks)
	verify(!gc_ctx()->exc_taken);
	return t_on((u32)r[0]);
}
static u64 aotc_stwcx(u32 ea, u32 v, u32 pc, s32 left)
{
	const u32 mt = gc_ctx()->mtag;
	const u64 q[3] = { ea, v, 0 };
	u64 r[2] = { 0, 0 };
	t_in(pc, left);
	ev_stwcx(r, q, g_fetch32(pc));
	return t_out((u32)r[0], pc, mt);
}
//what a run has put in the pipe goes first
static u64 aotc_al4g(u32 ea, u32 w, u32 pc, s32 left)
{
	const u32 mt = gc_ctx()->mtag;
	const u64 q[3] = { ea, 0, 0 };
	t_in(pc, left);
	gp_burst();
	ev_al4(0, q, w);
	return t_out(0, pc, mt);
}
static __attribute__((noinline)) u64 t_int(u32 w, opcode_handlerFP* h, u32 pc, s32 left)
{
	const u32 mt = gc_ctx()->mtag;
	t_in(pc, left);
	h(w);
	return t_out(0, pc, mt);
}
//---- where the config said an access goes ---- (aot.h ACK_*)
void (*aot_wrong_fn)(const char* t);
//the line is wrong , and so is what was made of it
[[noreturn]] static void acc_wrong(u32 ea, const char* said, u32 reg)
{
	char a[24], b[24];
	const bool ram = mem_ram_pa(ea, 1) != 0xFFFFFFFF;
	char t[200];
	snprintf(t, sizeof(t), "aot: %08X went to %s , the config says : access %08X %s%s%s . it is wrong\n", gc_ctx()->pc, ram ? (ea >> 29 == 6 ? "uncached ram" : "ram") : aot_reg_name(ea, a, sizeof(a)), gc_ctx()->pc, said, reg ? " " : "", reg ? aot_reg_name(reg, b, sizeof(b)) : "");
	if (aot_wrong_fn)
		aot_wrong_fn(t);
	printf("%s", t);
	fflush(stdout);
	_exit(3);
}
void aot_said_ram(u32 ea, u32 said)
{
	if (said != AFL_MOVED)
		acc_wrong(ea, "ram (or fastmem for its function)", 0);
	//(nobody said it : float_ram , ptr_ram)
	char a[24], t[256];
	const u32 pc = gc_ctx()->pc;
	snprintf(t, sizeof(t), "aot: %08X went to %s , its code makes it at another place or once for two , that is for ram . the config needs : access %08X mixed\n", pc, mem_ram_pa(ea, 1) != 0xFFFFFFFF ? "uncached ram" : aot_reg_name(ea, a, sizeof(a)), pc);
	if (aot_wrong_fn)
		aot_wrong_fn(t);
	printf("%s", t);
	fflush(stdout);
	_exit(3);
}
void ev_accis(u64* r, const u64* a, u32 aux)
{
	if ((u32)a[0] != aux)
		acc_wrong((u32)a[0], "mmio", aux);
}
//0xC8 .. 0xCF , w/ or w/o the segment
static INLINE u32 hw(u64 ea)
{
	if (((u32)ea >> 27 & 7) != 1)
		acc_wrong((u32)ea, "mmio", 0);
	return (u32)ea;
}
#define ACC_IO(w, sx)                                       \
	void ev_iowr##w(u64* r, const u64* a, u32 aux)      \
	{                                                   \
		mem_slow_w##w(hw(a[0]), (u##w)a[1]);        \
	}                                                   \
	void ev_iord##w(u64* r, const u64* a, u32 aux)      \
	{                                                   \
		r[0] = mem_slow_r##w(hw(a[0]));             \
	}
ACC_IO(8, )
ACC_IO(16, )
ACC_IO(32, )
#undef ACC_IO
void ev_iord16s(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)(s32)(s16)mem_slow_r16(hw(a[0]));
}
static u64 aotc_accis(u32 ea, u32 reg, u32 pc, s32 left)
{
	const u64 q[1] = { ea };
	t_in(pc, left);
	ev_accis(0, q, reg);
	return t_on(0);
}
#define ACC_C(o)                                                    \
	static u64 aotc_##o(u32 ea, u32 v, u32 pc, s32 left)        \
	{                                                           \
		const u64 q[2] = { ea, v };                         \
		u64 r[1] = { 0 };                                   \
		t_in(pc, left);                                     \
		ev_##o(r, q, 0);                                    \
		return t_on((u32)r[0]);                             \
	}
ACC_C(iord8)
ACC_C(iord16)
ACC_C(iord16s)
ACC_C(iord32)
ACC_C(iowr8)
ACC_C(iowr16)
ACC_C(iowr32)
#undef ACC_C
#define AN_EF_P(o, n, x)                                          \
	static u32 aotc_##o(u32 a, u32 b)                         \
	{                                                         \
		const u64 q[3] = { n > 0 ? a : 0, n > 1 ? b : 0, 0 }; \
		u64 r[2] = { 0, 0 };                              \
		ev_##o(r, q, !x ? 0 : n ? b                       \
		                        : a);                     \
		return (u32)r[0];                                 \
	}
#define AN_EF_X AN_EF_P
#define AN_EF_T(o, n, x)                                                   \
	static u64 aotc_##o(u32 a, u32 b, u32 pc, s32 left)                \
	{                                                                  \
		return t_ev<ev_##o, OP_##o, n, x>(a, b, pc, left);         \
	}
#define AN_CFN(n, c)
#define AN_CEV(o, c, n, x) AN_EF_##c(o, n, x)
#define AN_CFP(o, c)
#define AN_CINT(o)                                                         \
	static u64 aotc_int_##o(u32 w, u32, u32 pc, s32 left)              \
	{                                                                  \
		return t_int(w, cpu_op_table[gisa::GOP_##o], pc, left);    \
	}
#include "aot_cfn.def"
#undef AN_CFN
static u64 aotc_int_none(u32 w, u32, u32 pc, s32 left)
{
	return t_int(w, cpu_op_table[gisa::GOP_INVALID], pc, left);
}

#if NGC_AOT
#include "aot_nat.h"
#endif
//---- by name ----
const an_cfn an_cfns[ACF_COUNT] = {
#define AN_CFN(n, c) { #n, (void (*)())n, ACC_##c },
#include "aot_cfn.def"
#undef AN_CFN
};
const an_cfn* an_cfn_find(const char* name)
{
	for (u32 i = 0; i < ACF_COUNT; i++)
		if (strcmp(an_cfns[i].name, name) == 0)
			return &an_cfns[i];
	return 0;
}

#if NGC_AOT
#include "gc/jit/a32_emit.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/rt.h"

//---- the sites ----
void an_call_c(cbuf& c, avec<an_reloc>& r, u32 cf)
{
	av_add(r) = an_reloc{ c.len, AFR_CALL, cf };
	cb_u32(c, ANB_CALL | cf);
}
//r3 the cycles left , r2 the pc
static void t_args(cbuf& c, u32 gpc, s32 rem)
{
	const u32 k = (u32)(rem < 0 ? -rem : rem), op = rem < 0 ? AD_SUB : AD_ADD;
	if (a32_modimm(k) >= 0)
		a_dp_i(c, op, 0, A_R3, A32_DC, k);
	else
	{
		a_movk(c, A_R3, k);
		a_dp(c, op, 0, A_R3, A32_DC, a_reg(A_R3));
	}
	a_movk(c, A_R2, gpc);
}
//r1 : the cycles left behind it
static void t_back(cbuf& c, s32 rem)
{
	const u32 k = (u32)(rem < 0 ? -rem : rem), op = rem < 0 ? AD_ADD : AD_SUB;
	if (a32_modimm(k) >= 0)
		a_dp_i(c, op, 0, A32_DC, A_R1, k);
	else
	{
		a_movk(c, A32_IP, k);
		a_dp(c, op, 0, A32_DC, A_R1, a_reg(A32_IP));
	}
}
static u32 gpc_of(const nfn& f, u32 id)
{
	const u32 gi = f.gidx[id];
	return gi < f.ng ? f.g[gi].gpc : 0;
}
void an_ccall(ectx& E, u32 id, u32 cf)
{
	cbuf& c = *E.c;
	const s32 rem = an_rem(E, id);
	const bool t = an_cfns[cf].cls == ACC_T;
	if (t)
	{
		an_clocked(E, id, rem, true);
		t_args(c, gpc_of(*E.f, id), rem);
	}
	an_call_c(c, an_cur->relo, cf);
	if (!t)
		return;
	if (nir_leaves(*E.f, id))
	{
		a_cmp(c, A_R1, a_imm(AN_LEFT));
		an_to_c(E, id, ANS_INTERP, gpc_of(*E.f, id), rem, 0, false);
		cb_put32(c, c.len - 4, (cb_get32(c, c.len - 4) & 0x0FFFFFFF) | (u32)AC_EQ << 28);
	}
	t_back(c, rem);
}
//M op's function : aotc_ , ev_
static u32 cf_of(ectx& E, u32 id, const char* pre, u32 op)
{
	char b[96];
	snprintf(b, sizeof(b), "%s%s", pre, op_name(op));
	if (const an_cfn* k = an_cfn_find(b))
		return (u32)(k - an_cfns);
	snprintf(b, sizeof(b), "no C function for %s", op_name(op));
	e_fail(E, b, id);
	return 0;
}
void an_c_site(ectx& E, u32 id, u32 kind, u32 r, u32 pc_k, u32 d0, u32 d1)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	switch (kind)
	{
	case 1: {
		const u32 g = gisa::decode(d0), fd = g == gisa::GOP_mtmsr ? rt_a32_msr(c, d0, gpc_of(f, id)) : 0;
		u32 on = 0;
		if (fd)
		{
			an_stub(E, ANT_EE, 10);
			a_movk(c, A_R2, gpc_of(f, id) + 4, AC_EQ);
			a_str(c, A_R2, A32_BASE, a32_cofs(CTX_OFS(npc)), AC_EQ);
			on = a_b_fwd(c, AC_EQ);
		}
		//(what C would read there)
		if (jit_fp_fast && an_sees(OP_h_interp, d0))
			an_stub(E, ANT_LATE, 10);
		a_movk(c, A_R0, d0);
		an_ccall(E, id, ACF_aotc_int_twi + g);
		if (fd)
		{
			a_bind(c, on);
			a_bind(c, fd);
		}
		return;
	}
	case 2:
		an_leave(E, id, ANS_EXIT, pc_k);
		return;
	case 3:
		an_leave(E, id, ANS_NPC, 0);
		return;
	case 4:
		an_leave(E, id, ANS_IND, r);
		return;
	case 5: {
		const u32 op = d0 & 0xFFFF;
		if (op == OP_hcpy || op == OP_hset)
		{
			an_ccall(E, id, op == OP_hcpy ? ACF_aot_hcpy : ACF_aot_hset);
			return;
		}
		//(stwcx's word : it looks itself)
		if (d1 && op != OP_stwcx)
			a_movk(c, A32_ARG0 + kOps[op].na, d1);
		an_ccall(E, id, cf_of(E, id, "aotc_", op));
		return;
	}
	case 8://(the insn's own site looks where it went)
		return;
	}
	e_fail(E, "no native site", id);
}
//---- out of a cold tail , every register is kept ----
static void keep(ectx& E)
{
	a_str_pre(*E.c, A_LR, A_SP, -8);
	an_stub(E, ANT_KEEP);
}
static void kept(ectx& E)
{
	an_stub(E, ANT_KEPT);
}
//where a register's value is meanwhile , -1 : in it
static s32 kp_at(u32 h)
{
	const u32 r = hr_reg(h);
	switch (hr_cls(h))
	{
	case A32C_G:
		return r < 4 ? KP_G + 4 * (s32)r : r == A32_IP ? KP_G + 16
		                                   : r == A_LR ? KP_LR
		                                               : -1;
	case A32C_S:
		return r < 16 ? KP_D + 4 * (s32)r : -1;
	}
	return r < 8 ? KP_D + 8 * (s32)r : r >= 16 ? KP_D + 8 * (s32)(r - 8)
	                                           : -1;
}
//[sp , #at] <- h , or h's value <- it . r0 is lost
static void kp_move(ectx& E, u32 id, u32 h, s32 at, bool res)
{
	cbuf& c = *E.c;
	const u32 cl = hr_cls(h), r = hr_reg(h);
	const s32 q = kp_at(h);
	if (cl != A32C_G && cl != A32C_S && cl != A32C_D && cl != A32C_P)
		e_fail(E, "a register C can't be given", id);
	const bool two = cl == A32C_D || cl == A32C_P;
	if (q >= 0)
		for (s32 k = 0; k < (two ? 8 : 4); k += 4)
		{
			a_ldr(c, A_R0, A_SP, (res ? at : q) + k);
			a_str(c, A_R0, A_SP, (res ? q : at) + k);
		}
	else if (cl == A32C_G)
		res ? a_ldr(c, r, A_SP, at) : a_str(c, r, A_SP, at);
	else if (cl == A32C_S)
		res ? a_vldr_s(c, r, A_SP, at) : a_vstr_s(c, r, A_SP, at);
	else
		res ? a_vldr(c, r, A_SP, at) : a_vstr(c, r, A_SP, at);
	if (!two && !res)
	{
		a_mov(c, A_R0, a_imm(0));
		a_str(c, A_R0, A_SP, at + 4);
	}
}
void an_c_fp(ectx& E, u32 id, u32 op, u32 aux, const u8* ha, const u8* hr)
{
	cbuf& c = *E.c;
	const u32 cf = cf_of(E, id, "ev_", op);
	keep(E);
	for (u32 k = 0; k < kOps[op].na; k++)
		if (ha[k] != HR_NONE)
			kp_move(E, id, ha[k], KP_A + 8 * (s32)k, false);
	a_add(c, A_R0, A_SP, a_imm(KP_R));
	a_add(c, A_R1, A_SP, a_imm(KP_A));
	a_movk(c, A_R2, aux);
	an_call_c(c, an_cur->relo, cf);
	for (u32 k = 0; k < kOps[op].nr; k++)
		if (hr[k] != HR_NONE)
			kp_move(E, id, hr[k], KP_R + 8 * (s32)k, true);
	kept(E);
	a_ldr_post(c, A_LR, A_SP, 8);
}
void an_c_note(ectx& E, u32 id, u32 pos, u32 passes, u32 pass, u32 rest)
{
	cbuf& c = *E.c;
	keep(E);
	for (u32 k = 0; k < 2; k++)
	{
		const u32 r = k ? passes : pos;
		if (const s32 q = kp_at(mk_hr(A32C_G, r)); q >= 0)
			a_ldr(c, k, A_SP, q);
		else
			a_mov(c, k, a_reg(r));
	}
	a_movk(c, A_R2, pass);
	a_movk(c, A_R3, rest);
	an_call_c(c, an_cur->relo, ACF_an_note);
	kept(E);
	a_ldr_post(c, A_LR, A_SP, 8);
}
//T function cf(gpr a , gpr b or constant k)
static void kp_t(ectx& E, u32 id, u32 cf, u32 a, u32 b, u32 k)
{
	cbuf& c = *E.c;
	const s32 rem = an_rem(E, id);
	an_clocked(E, id, rem, true);
	for (u32 i = 0; i < 2; i++)
	{
		const u32 r = i ? b : a;
		if (r == HR_NONE)
			a_movk(c, i, k);
		else if (const s32 q = kp_at(mk_hr(A32C_G, r)); q >= 0)
			a_ldr(c, i, A_SP, q);
		else
			a_mov(c, i, a_reg(r));
	}
	t_args(c, gpc_of(*E.f, id), rem);
	an_call_c(c, an_cur->relo, cf);
}
void an_c_acc(ectx& E, u32 id, u32 op, u32 ea, u32 v, u32 aux, u32 r)
{
	keep(E);
	kp_t(E, id, cf_of(E, id, "aotc_", op), ea, v, aux);
	t_back(*E.c, an_rem(E, id));
	if (r != HR_NONE)
	{
		if (const s32 q = kp_at(mk_hr(A32C_G, r)); q >= 0)
			a_str(*E.c, A_R0, A_SP, q);
		else
			a_mov(*E.c, r, a_reg(A_R0));
	}
	kept(E);
	a_ldr_post(*E.c, A_LR, A_SP, 8);
}
void an_c_gst(ectx& E, u32 id, u32 op, u32 ea, u32 v)
{
	an_c_acc(E, id, op, ea, v, 0, HR_NONE);
}
void an_c_al4(ectx& E, u32 id, u32 ea, u32 aux, u32 go)
{
	cbuf& c = *E.c;
	keep(E);
	if (go)
	{
		a_ldr(c, A_R0, A32_BASE, CTX_OFS(gp_fill));
		a_add(c, A_R0, A_R0, a_imm(go));
		a_str(c, A_R0, A32_BASE, CTX_OFS(gp_fill));
	}
	kp_t(E, id, go ? ACF_aotc_al4g : ACF_aotc_al4, ea, HR_NONE, aux);
	kept(E);
	//(it isn't aligned : it always leaves)
	an_to_c(E, id, ANS_INTERP, gpc_of(*E.f, id), an_rem(E, id), 0, false).fr |= 2;
}
void an_c_gp(ectx& E, u32 id, bool miss)
{
	//(its writes would have to go one by one , nothing here can)
	if (miss)
		e_fail(E, "a run of writes that may not be to the pipe", id);
	an_to_c(E, id, ANS_GPB, gpc_of(*E.f, id), an_rem(E, id), 12, true);
	a_ldr_post(*E.c, A_LR, A_SP, 8);
}

//---- the stubs ----
//their offsets are the emulator's on the board , whoever builds the file
#define GXO(f) offsetof(gx_shared, f)
static_assert(offsetof(gc_context, pi) == 5440 && offsetof(gc_context, gx) == 7424, "the context's parts are where they are on arm");
static_assert(offsetof(pi_state, intsr) == 0 && offsetof(pi_state, intmr) == 4 && offsetof(pi_state, fifo_wptr) == 16, "pi_state is as on arm");
static_assert(GXO(cr) == 152 && GXO(quiet) == 20 && GXO(dist) == 72 && GXO(wptr) == 0 && GXO(hiwm) == 144 && GXO(end) == 132 && GXO(xrd) == 68 && GXO(size) == 136, "gx_shared is as on arm");
#undef GXO
//---- the slice's end ----
#define W_SUBS_DC 0xE25AA000u//subs r10 , r10 , #0
#define W_PUSH_LR 0xE52DE008u//str lr , [sp , #-8]!
u32 an_charged(const u8* p)
{
	const auto word = [](const u8* q) {
		u32 w;
		memcpy(&w, q, 4);
		return w;
	};
	u32 w = word(p - 8);
	//(a cold tail : bl ; ldr lr ; b back , and the subs is 2 insns in front of there)
	if (w == W_PUSH_LR)
		w = word(p + 4 + ((s32)(word(p + 4) << 8) >> 6));
	if (w >> 12 != W_SUBS_DC >> 12)
		return 0;
	const u32 v = w & 0xFF, s = w >> 7 & 30;
	return s ? v >> s | v << (32 - s) : v;
}
//all looks at the time come here , w/ r10 used up . only the core registers it needs are saved at first , into the frame an_c gets . if
//the slice alone is over and nobody wants the cpu loop for anything it books the next one , as an_c , sched_run_due and aot_clk_out would ,
//and goes on : r10 is all that is another one then . the rest of the registers and C only if there is something to do .
//what there may be , and where it is seen :
//  an event , a sched_break (an interrupt raised by the cpu thread itself , the decrementer , msr[ee]) : snext isn't the slice's end , or
//  sfree is there (own_slices has the sound , --max-cycles , --time-rec audio , --gx-wait) . an event before the next slice's end : up to it
//  an interrupt of another thread or device , while the guest takes any : intsr & intmr , AN_QUIET ; a stop , code written to : AN_WANT
//  bursts in the ring nobody has been told of : gp_lim is the ring's . they are told of here , the gx thread has its work as early as by C .
//  gp_fill may be old (the code can have it in a register) , then it's some of them : what is before it is written . none by gp_fill : C ,
//  that knows the register , and leaves the ring
//the loads aren't ordered : each flag is looked at as late as C would , and who sees one goes there . the barriers are C's
static void slice_end(an_mod& m, u32 sz, u32* all)
{
	cbuf& c = m.c;
	const auto ctx = [](u32 ofs) { return a32_cofs((s32)ofs); };
	const u32 sch = (u32)ctx(CTX_OFS(scyc)), b0 = sch & ~0xFFu, o = sch & 0xFF;
	static_assert(offsetof(gc_context, snext) == offsetof(gc_context, scyc) + 8, "the times are in a row");
	m.stub[ANT_TIME] = c.len;
	a_sub(c, A_SP, A_SP, a_imm(sz));
	a_stm(c, A_SP, AM_IA, false, 0x3FF);
	//r1 : what the site has charged (an_charged)
	a_ldr(c, A_R0, A_LR, -8);
	a_mrs(c, A_R9);
	a_movk(c, A_R1, W_PUSH_LR);
	a_cmp(c, A_R0, a_reg(A_R1));
	a_ldr(c, A_R2, A_LR, 4, AC_EQ);
	a_sbfx(c, A_R2, A_R2, 0, 24, AC_EQ);
	a_add(c, A_R2, A_LR, a_reg(A_R2, AS_LSL, 2), AC_EQ);
	a_ldr(c, A_R0, A_R2, 4, AC_EQ);
	a_movk(c, A_R3, W_SUBS_DC >> 12);
	a_and(c, A_R1, A_R0, a_imm(0xFF));
	a_ubfx(c, A_R2, A_R0, 8, 4);
	a_mov(c, A_R2, a_reg(A_R2, AS_LSL, 1));
	a_cmp(c, A_R3, a_reg(A_R0, AS_LSR, 12));
	a_mov(c, A_R1, a_regr(A_R1, AS_ROR, A_R2));
	a_mov(c, A_R1, a_imm(0), AC_NE);
	//r0 : r10 before that . (there was time , less than it charged)
	a_dp(c, AD_ADD, 1, A_R0, A32_DC, a_reg(A_R1));
	const u32 on = a_b_fwd(c, AC_GT);
	u32 no[10], nno = 0;
	a_ldr(c, A_R2, A32_BASE, ctx(CTX_OFS(msr)));
	a_ldr(c, A_R3, A32_BASE, ctx(CTX_OFS(AN_WANT)));
	a_ldr(c, A_R4, A32_BASE, ctx(CTX_OFS(gp_lim)));
	a_cmp(c, A_R3, a_imm(0));
	no[nno++] = a_b_fwd(c, AC_NE);
	a_cmp(c, A_R4, a_imm(GP_BURST));
	const u32 pipe = a_b_fwd(c, AC_NE), piped = c.len;
	a_tst(c, A_R2, a_imm(MSR_EE));
	const u32 off = a_b_fwd(c, AC_EQ);
	a_ldr(c, A_R2, A32_BASE, ctx(CTX_OFS(AN_QUIET)));
	a_cmp(c, A_R2, a_imm(1));
	no[nno++] = a_b_fwd(c, AC_NE);
	a_movk(c, A_R4, (u32)ctx(CTX_OFS(pi)));
	a_add(c, A_R4, A_R4, a_reg(A32_BASE));
	a_ldr(c, A_R2, A_R4, (s32)offsetof(pi_state, intsr));
	a_ldr(c, A_R3, A_R4, (s32)offsetof(pi_state, intmr));
	a_tst(c, A_R2, a_reg(A_R3));
	no[nno++] = a_b_fwd(c, AC_NE);
	a_bind(c, off);
	a_add(c, A_R8, A32_BASE, a_imm(b0));
	a_ldrd(c, A_R2, A_R8, (s32)o + 8);
	a_ldr(c, A_R4, A32_BASE, ctx(CTX_OFS(AN_SSLICE)));
	a_ldr(c, A_R5, A32_BASE, ctx(CTX_OFS(AN_SSLICE)) + 4);
	a_cmp(c, A_R2, a_reg(A_R4));
	a_cmp(c, A_R3, a_reg(A_R5), AC_EQ);
	no[nno++] = a_b_fwd(c, AC_NE);
	//(aot_dcref is snext : it was in reach) r6 r7 : now , r2 r3 : the next slice's end
	a_dp(c, AD_SUB, 1, A_R6, A_R2, a_reg(A_R0));
	a_dp(c, AD_SBC, 0, A_R7, A_R3, a_reg(A_R0, AS_ASR, 31));
	a_ldr(c, A_R4, A32_BASE, ctx(CTX_OFS(AN_SFREE)));
	a_ldr(c, A_R5, A32_BASE, ctx(CTX_OFS(AN_SFREE)) + 4);
	a_dp(c, AD_ADD, 1, A_R2, A_R6, a_imm(CPU_SLICE_RELAXED));
	a_dp(c, AD_ADC, 0, A_R3, A_R7, a_imm(0));
	a_cmp(c, A_R4, a_reg(A_R2));
	a_dp(c, AD_SBC, 1, A_R4, A_R5, a_reg(A_R3));
	const u32 ev = a_b_fwd(c, AC_LO);
	//r0 : from the last end to the next one , r1 : r10 then
	a_rsb(c, A_R0, A_R0, a_imm(CPU_SLICE_RELAXED));
	a_rsb(c, A_R1, A_R1, a_imm(CPU_SLICE_RELAXED));
	const u32 len = c.len;
	//(the words for the time base are for 2^31 cycles and what is in reach)
	a_ldr(c, A_R4, A32_BASE, ctx(CTX_OFS(AN_TCYC)));
	a_dp(c, AD_ADD, 1, A_R4, A_R4, a_reg(A_R0));
	no[nno++] = a_b_fwd(c, AC_MI);
	a_ldr(c, A_R5, A32_BASE, ctx(CTX_OFS(AN_SLICES)));
	a_str(c, A_R4, A32_BASE, ctx(CTX_OFS(AN_TCYC)));
	a_strd(c, A_R6, A_R8, (s32)o);
	a_add(c, A_R5, A_R5, a_imm(1));
	a_str(c, A_R2, A32_BASE, ctx(CTX_OFS(AN_SSLICE)));
	a_str(c, A_R3, A32_BASE, ctx(CTX_OFS(AN_SSLICE)) + 4);
	a_ldrd(c, A_R2, A_R8, (s32)o + 8);
	a_str(c, A_R5, A32_BASE, ctx(CTX_OFS(AN_SLICES)));
	a_dp(c, AD_ADD, 1, A_R2, A_R2, a_reg(A_R0));
	a_dp(c, AD_ADC, 0, A_R3, A_R3, a_imm(0));
	a_strd(c, A_R2, A_R8, (s32)o + 8);
	a_str(c, A_R2, A32_BASE, ctx(CTX_OFS(AN_DCREF)));
	a_str(c, A_R3, A32_BASE, ctx(CTX_OFS(AN_DCREF) + 4));
	a_mov(c, A32_DC, a_reg(A_R1));
	a_bind(c, on);
	a_msr(c, A_R9);
	a_ldm(c, A_SP, AM_IA, false, 0x3FF);
	a_add(c, A_SP, A_SP, a_imm(sz));
	a_bx(c, A_LR);
	//an event before the slice's end , later than now : up to there , r4 cycles
	a_bind(c, ev);
	a_ldr(c, A_R5, A32_BASE, ctx(CTX_OFS(AN_SEVENT)));
	a_ldr(c, A_R4, A32_BASE, ctx(CTX_OFS(AN_SFREE)));
	a_cmp(c, A_R5, a_imm(0));
	no[nno++] = a_b_fwd(c, AC_EQ);
	a_ldr(c, A_R5, A32_BASE, ctx(CTX_OFS(AN_SFREE)) + 4);
	a_dp(c, AD_SUB, 1, A_R4, A_R4, a_reg(A_R6));
	a_dp(c, AD_SBC, 0, A_R5, A_R5, a_reg(A_R7));
	//(less than a slice , so r5 is 0 , or negative : it's due)
	a_dp(c, AD_ORR, 1, A_R5, A_R5, a_reg(A_R4));
	no[nno++] = a_b_fwd(c, AC_MI);
	no[nno++] = a_b_fwd(c, AC_EQ);
	a_sub(c, A_R0, A_R4, a_reg(A_R0));
	a_sub(c, A_R1, A_R4, a_reg(A_R1));
	a_b(c, c.at + len);
	//the ring's full bursts
	a_bind(c, pipe);
	no[nno++] = a_b_fwd(c, AC_CC);
	a_push(c, 1u << A32_IP | 1u << A_LR);
	a_ldr(c, A32_IP, A32_BASE, ctx(CTX_OFS(gp_fill)));
	a_ldr(c, A_R3, A32_BASE, ctx(CTX_OFS(gp_wptr)));
	a_movk(c, A_R4, GP_RING);
	a_sub(c, A_R3, A32_IP, a_reg(A_R3));
	a_sub(c, A_R3, A_R3, a_reg(A_R4));
	a_cmp(c, A_R3, a_imm(GP_BURST));
	const u32 none = a_b_fwd(c, AC_LT);
	u32 sl[8];
	const u32 nsl = rt_a32_gpb(c, ctx(CTX_OFS(AN_GCODE)), sl, true);
	a_pop(c, 0xFF | 1u << A_LR);
	a_pop(c, 1u << A32_IP | 1u << A_LR);
	a_b(c, c.at + piped);
	for (u32 k = 0; k < nsl; k++)
		a_bind(c, sl[k]);
	a_pop(c, 0xFF | 1u << A_LR);
	a_bind(c, none);
	a_pop(c, 1u << A32_IP | 1u << A_LR);
	verify(nno <= sizeof(no) / sizeof(no[0]));
	for (u32 k = 0; k < nno; k++)
		a_bind(c, no[k]);
	a_add(c, A_R0, A_SP, a_imm(4 * A32_DC));
	a_stm(c, A_R0, AM_IA, false, 0x1C00);
	a_str(c, A_LR, A_SP, 4 * A_LR);
	a_str(c, A_R9, A_SP, 64);
	*all = a_b_fwd(c);
}
//those that call C , first in the image
void an_cstubs(an_mod& m)
{
	cbuf& c = m.c;
	const u32 sz = sizeof(an_regs);
	static_assert(sizeof(an_regs) % 8 == 0 && offsetof(an_regs, d) == 72, "the stub's offsets");
	const u32 saved = AN_SAVED;
	u32 all;
	slice_end(m, sz, &all);
	//every register to the stack , an_c(them) : 0 they come back (as it left them) , else the dispatcher's sp
	m.stub[ANT_C] = c.len;
	a_sub(c, A_SP, A_SP, a_imm(sz));
	a_stm(c, A_SP, AM_IA, false, 0x1FFF);
	a_str(c, A_LR, A_SP, 4 * A_LR);
	a_mrs(c, A_R0);
	a_str(c, A_R0, A_SP, 64);
	a_bind(c, all);
	a_add(c, A_R0, A_SP, a_imm(72));
	a_vstm(c, A_R0, AM_IA, true, 0, 16);
	a_vstm(c, A_R0, AM_IA, false, 16, 16);
	a_mov(c, A_R0, a_reg(A_SP));
	an_call_c(c, m.relo, ACF_an_c);
	a_cmp(c, A_R0, a_imm(0));
	const u32 go = a_b_fwd(c, AC_NE);
	a_ldr(c, A_R0, A_SP, 64);
	a_msr(c, A_R0);
	a_add(c, A_R0, A_SP, a_imm(72));
	a_vldm(c, A_R0, AM_IA, true, 0, 16);
	a_vldm(c, A_R0, AM_IA, false, 16, 16);
	a_ldr(c, A_LR, A_SP, 4 * A_LR);
	a_ldm(c, A_SP, AM_IA, false, 0x1FFF);
	a_add(c, A_SP, A_SP, a_imm(sz));
	a_bx(c, A_LR);
	a_bind(c, go);
	a_mov(c, A_SP, a_reg(A_R0));
	a_vpop(c, 8, 8);
	a_pop(c, saved | 1u << A_PC);
	//as the jit's (rt.s_gpb)
	m.stub[ANT_GPB] = c.len;
	{
		u32 sl[8];
		a_push(c, 1u << A32_IP | 1u << A_LR);
		a_mrs(c, A_LR);
		a_push(c, 1u << A_R3 | 1u << A_LR);
		a_ldr(c, A32_IP, A32_BASE, a32_cofs(CTX_OFS(gp_fill)));
		const u32 n = rt_a32_gpb(c, a32_cofs(CTX_OFS(AN_GCODE)), sl);
		a_pop(c, 0xFF | 1u << A_LR);
		a_pop(c, 1u << A_R3 | 1u << A_LR);
		a_msr(c, A_LR);
		a_pop(c, 1u << A32_IP | 1u << A_PC);
		for (u32 k = 0; k < n; k++)
			a_bind(c, sl[k]);
		a_pop(c, 0xFF | 1u << A_LR);
		a_pop(c, 1u << A_R3 | 1u << A_LR);
		a_msr(c, A_LR);
		a_pop(c, 1u << A32_IP | 1u << A_LR);
		a_b(c, c.at + m.stub[ANT_C]);
	}
	//what C may change , below sp (KP_*) , and back
	m.stub[ANT_KEEP] = c.len;
	a_sub(c, A_SP, A_SP, a_imm(KP_LR));
	a_str(c, A32_IP, A_SP, KP_G + 16);
	a_add(c, A32_IP, A_SP, a_imm(KP_G));
	a_stm(c, A32_IP, AM_IA, false, 15);
	a_mrs(c, A32_IP);
	a_str(c, A32_IP, A_SP, KP_G + 20);
	a_add(c, A32_IP, A_SP, a_imm(KP_D));
	a_vstm(c, A32_IP, AM_IA, true, 0, 8);
	a_vstm(c, A32_IP, AM_IA, false, 16, 16);
	a_bx(c, A_LR);
	m.stub[ANT_KEPT] = c.len;
	a_ldr(c, A32_IP, A_SP, KP_G + 20);
	a_msr(c, A32_IP);
	a_add(c, A32_IP, A_SP, a_imm(KP_D));
	a_vldm(c, A32_IP, AM_IA, true, 0, 8);
	a_vldm(c, A32_IP, AM_IA, false, 16, 16);
	a_add(c, A32_IP, A_SP, a_imm(KP_G));
	a_ldm(c, A32_IP, AM_IA, false, 15);
	a_ldr(c, A32_IP, A_SP, KP_G + 16);
	a_add(c, A_SP, A_SP, a_imm(KP_LR));
	a_bx(c, A_LR);
	//msr_write's w/ ee on (gekko/exceptions.cpp) , the interrupts looked for as ext_irq_check does
	m.stub[ANT_EE] = c.len;
	{
		u32 no[5];
		a_eor(c, A_R2, A_R0, a_reg(A_R1));
		a_bic(c, A_R3, A_R2, a_imm(0x8000));
		a_and(c, A_R2, A_R0, a_imm(0x4000));
		a_dp(c, AD_ORR, 1, A_R3, A_R3, a_reg(A_R2));
		no[0] = a_b_fwd(c, AC_NE);
		a_ldr(c, A_R2, A32_BASE, a32_cofs(CTX_OFS(exc_pending)));
		a_tst(c, A_R2, a_imm(EXC_PEND_DEC));
		no[1] = a_b_fwd(c, AC_NE);
		a_ldr(c, A_R2, A32_BASE, a32_cofs(CTX_OFS(AN_QUIET)));
		a_cmp(c, A_R2, a_imm(1));
		no[2] = a_b_fwd(c, AC_NE);
		//(past ldr's reach . intsr has more than the mask lets through , intmr hasn't)
		a_movk(c, A_R3, (u32)a32_cofs(CTX_OFS(pi)));
		a_add(c, A_R3, A_R3, a_reg(A32_BASE));
		a_ldr(c, A_R2, A_R3, (s32)offsetof(pi_state, intsr));
		a_ldr(c, A_R3, A_R3, (s32)offsetof(pi_state, intmr));
		a_tst(c, A_R2, a_reg(A_R3));
		no[3] = a_b_fwd(c, AC_NE);
		//bursts in the ring nobody has been told of (gpipe.h)
		a_ldr(c, A_R2, A32_BASE, a32_cofs(CTX_OFS(gp_lim)));
		a_cmp(c, A_R2, a_imm(GP_BURST));
		const u32 buf = a_b_fwd(c, AC_LS);
		a_ldr(c, A_R2, A32_BASE, a32_cofs(CTX_OFS(gp_fill)));
		a_ldr(c, A_R3, A32_BASE, a32_cofs(CTX_OFS(gp_wptr)));
		a_sub(c, A_R2, A_R2, a_reg(A_R3));
		a_movk(c, A_R3, GP_RING);
		a_sub(c, A_R2, A_R2, a_reg(A_R3));
		a_cmp(c, A_R2, a_imm(GP_BURST));
		a_movs(c, A_R2, a_imm(1), AC_HS);
		no[4] = a_b_fwd(c, AC_HS);
		a_bind(c, buf);
		a_str(c, A_R0, A32_BASE, a32_cofs(CTX_OFS(msr)));
		a_cmp(c, A_R0, a_reg(A_R0));
		for (u32 k = 0; k < 5; k++)
			a_bind(c, no[k]);
		a_bx(c, A_LR);
	}
	//a stack in ram as a rule (all of what a way in may read) , in the locked cache a copy
	m.stub[ANT_STK] = c.len;
	a_eor(c, A_R1, A_R0, a_imm(0x80000000));
	a_sub(c, A_R1, A_R1, a_imm(AN_STK));
	a_cmp(c, A_R1, a_imm(RAM_SIZE - (1u << 18)));
	const u32 ram = a_b_fwd(c, AC_LO);
	a_push(c, 1u << A32_DC | 1u << A_LR);
	an_call_c(c, m.relo, ACF_an_stk);
	a_pop(c, 1u << A32_DC | 1u << A32_IP);
	const u32 out = a_b_fwd(c);
	a_bind(c, ram);
	a_bic(c, A_R0, A_R0, a_imm(0x80000000));
	a_sub(c, A_R0, A32_BASE, a_reg(A_R0));
	a_mov(c, A32_IP, a_reg(A_LR));
	a_bind(c, out);
	//(the place is known when it's linked)
	m.stkb = c.len;
	a_movw(c, A_LR, 0);
	a_movt(c, A_LR, 0);
	a_bx(c, A32_IP);
	//the bytes of f0-f13 (aot_late.h) are 0 as a rule
	m.stub[ANT_LATE] = c.len;
	{
		const s32 k = a32_cofs(CTX_OFS(AN_LATE));
		a_push(c, 0x101F);
		a_mrs(c, A_R4);
		a_add(c, A32_IP, A32_BASE, a_imm((u32)k & ~0xFFu));
		if (k & 0xFF)
			a_add(c, A32_IP, A32_IP, a_imm((u32)k & 0xFF));
		a_ldm(c, A32_IP, AM_IA, false, 15);
		a_dp(c, AD_ORR, 0, A_R0, A_R0, a_reg(A_R1));
		a_dp(c, AD_ORR, 0, A_R0, A_R0, a_reg(A_R2));
		a_dp(c, AD_ORR, 1, A_R0, A_R0, a_reg(A_R3));
		const u32 none = a_b_fwd(c, AC_EQ);
		a_vpush(c, 7, 1);
		//r0 : the register , r1 its mark's place , r2 its bytes' , ip the mark
		a_mov(c, A_R0, a_imm(0));
		const u32 lp = c.len;
		a_add(c, A_R1, A32_BASE, a_reg(A_R0));
		a_ldrb(c, A32_IP, A_R1, k);
		a_cmp(c, A32_IP, a_imm(0));
		const u32 next = a_b_fwd(c, AC_EQ);
		a_add(c, A_R2, A32_BASE, a_reg(A_R0, AS_LSL, 4));
		a_cmp(c, A32_IP, a_imm(LT_ONE));
		const s32 o0 = a32_cofs(slot_inf(S_PS0).ofs), o1 = a32_cofs(slot_inf(S_PS1).ofs);
		a_vldr_s(c, 14, A_R2, o1 + 4);
		a_vcvt_ds(c, 7, 14);
		a_vstr(c, 7, A_R2, o0);
		a_vldr_s(c, 14, A_R2, o1, AC_NE);
		a_vcvt_ds(c, 7, 14, AC_NE);
		a_vstr(c, 7, A_R2, o1);
		a_mov(c, A32_IP, a_imm(0));
		a_strb(c, A32_IP, A_R1, k);
		a_bind(c, next);
		a_add(c, A_R0, A_R0, a_imm(1));
		a_cmp(c, A_R0, a_imm(LT_N));
		a_b(c, c.at + lp, AC_NE);
		a_vpop(c, 7, 1);
		a_bind(c, none);
		a_msr(c, A_R4);
		a_pop(c, 0x101F);
		a_bx(c, A_LR);
	}
	//an access that wasn't ram (the handler sends it here) : every register below what the function has on the stack ,
	//aot_c_fault(them) : where to go on , a word on top of them
	m.fault = c.len;
	a_sub(c, A_SP, A_SP, a_imm(8));
	a_sub(c, A_SP, A_SP, a_imm(sz));
	a_stm(c, A_SP, AM_IA, false, 0x1FFF);
	a_str(c, A_LR, A_SP, 4 * A_LR);
	a_mrs(c, A_R0);
	a_vmrs(c, A_R1);
	a_strd(c, A_R0, A_SP, 64);
	a_add(c, A_R0, A_SP, a_imm(72));
	a_vstm(c, A_R0, AM_IA, true, 0, 16);
	a_vstm(c, A_R0, AM_IA, false, 16, 16);
	a_mov(c, A_R0, a_reg(A_SP));
	an_call_c(c, m.relo, ACF_aot_c_fault);
	a_str(c, A_R0, A_SP, (s32)sz);
	a_ldrd(c, A_R0, A_SP, 64);
	a_msr(c, A_R0);
	a_vmsr(c, A_R1);
	a_add(c, A_R0, A_SP, a_imm(72));
	a_vldm(c, A_R0, AM_IA, true, 0, 16);
	a_vldm(c, A_R0, AM_IA, false, 16, 16);
	a_ldr(c, A_LR, A_SP, 4 * A_LR);
	a_ldm(c, A_SP, AM_IA, false, 0x1FFF);
	a_add(c, A_SP, A_SP, a_imm(sz));
	a_ldr_post(c, A_PC, A_SP, 8);
}
#endif
