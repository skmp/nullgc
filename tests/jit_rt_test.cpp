//rt module : the runtime (src/gc/jit/rt.h) . tcb , block table , dispatcher , exits + linking , stubs , invalidation .
//x86-64 and A32 hosts run code (elsewhere rt_init is false and the tests say so) . the blocks here are hand emitted
//(the site emitters + the host's encoder , a small shim per host) over real guest words , and checked against the
//interpreter's block (irint_interp_blk) from the same state where the result is the guest's . the cases that lower
//guest code (the fuzz , smc , events) need the host's select / emit too (A32 : the sel module) , else they skip
#include "unit.h"
#include "jit_fuzz.h"
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/jit/irint.h"
#include "gc/jit/cpu_jit.h"
#include "gc/jit/x64_enc.h"
#include "gc/jit/a32_enc.h"
#include "gc/sched.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#if NGC_JIT_HOST

static u32 e_d(u32 p, u32 dd, u32 a, s32 imm)
{
	return (p << 26) | (dd << 21) | (a << 16) | ((u32)imm & 0xFFFF);
}
#define ADDI(dd, a, i) e_d(14, dd, a, i)
#define STW(s, a, i) e_d(36, s, a, i)
#define B(disp) ((18u << 26) | ((u32)(disp) & 0x3FFFFFC))
#define SC 0x44000002u

#define PA 0x80003100u
#define PB 0x80003200u
#define PC 0x80003300u
#define PSTOP 0x80003380u//a 'b .' , B's EK_STOPB exit stops before it
#define DATA 0x80010000u

static nir_arena* ar;
static nfn F;
static rt_bld bld;
static cbuf& cb = bld.cb;

static u32 pa(u32 ea)
{
	return ea & 0x01FFFFFF;
}

//---- the host shim : registers , the few insns the cases need , the site emitters (each within its max) , what an
//exit's patch word says ----
#if NGC_JIT_X64
#define H(n) rt_x64_##n
#define H_SITE_MAX RT_SITE_MAX
#define H_PATCH 5//the bytes a link rewrites
#define H_A0 X_RDI//evcall operands , result
#define H_A1 X_RSI
#define H_RES X_RAX
#define H_IND X_R9//exit_ind's register
#define H_KEEP0 X_RBX//two registers a timeout's save area holds (smaps)
#define H_KEEP1 X_R12
static xm cx(int ofs)
{
	return xm_b(X64_BASE, ofs);
}
//add dword [gpr r] , v (what an addi lowers to , near enough)
static void addg(u32 r, s32 v)
{
	x_alu_mi(cb, XA_ADD, 32, cx(CTX_OFS(gpr) + 4 * (int)r), v);
}
static void movi(u32 r, u32 v)
{
	x_mov_ri(cb, 32, r, v);
}
static void st_res(int ofs)
{
	x_st(cb, 32, cx(ofs), H_RES);
}
//the exit at site calls stub_link
static bool at_link(u32 site)
{
	const u8* s = rt.tcb + site;
	s32 d;
	memcpy(&d, s + 1, 4);
	return s[0] == 0xE8 && s + 5 + d == rt.s_link;
}
#else
#define H(n) rt_a32_##n
#define H_SITE_MAX RT_A32_SITE_MAX
#define H_PATCH 4
#define H_A0 A_R0
#define H_A1 A_R1
#define H_RES A_R0
#define H_IND A_R0//a site stores it before it loads r0 w/ the kind
#define H_KEEP0 A_R5
#define H_KEEP1 A_LR//the timeout tail stores it
static void addg(u32 r, s32 v)
{
	a_ldr(cb, A32_IP, A32_BASE, CTX_OFS(gpr) + 4 * (int)r);
	a_add(cb, A32_IP, A32_IP, a_imm((u32)v));
	a_str(cb, A32_IP, A32_BASE, CTX_OFS(gpr) + 4 * (int)r);
}
static void movi(u32 r, u32 v)
{
	a_movk(cb, r, v);
}
static void st_res(int ofs)
{
	a_str(cb, H_RES, A32_BASE, ofs);
}
static bool at_link(u32 site)
{
	const u8* s = rt.tcb + site;
	u32 w;
	memcpy(&w, s, 4);
	return w == (0xEB000000 | ((u32)((rt.s_link - (s + 8)) >> 2) & 0xFFFFFF));
}
#endif
#define SITE(e)                          \
	do                                   \
	{                                    \
		u32 l0_ = cb.len;                \
		e;                               \
		CHECK(cb.len - l0_ <= H_SITE_MAX); \
	} while (0)
static void gblk(u32 gpc, u32 blen, u32 sm = NIR_NOSMAP)
{
	SITE(H(gblk)(bld, gpc, blen, sm));
}
static void ex(u32 kind, u32 gpc, u32 rem)
{
	SITE(H(exit)(bld, kind, gpc, rem));
}
static void ex_npc(u32 kind, u32 rem)
{
	SITE(H(exit_npc)(bld, kind, rem));
}
static void ex_ind(u32 kind, u32 r, u32 rem)
{
	SITE(H(exit_ind)(bld, kind, r, rem));
}
static void evcall(u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	SITE(H(evcall)(bld, op, aux, ty, gi, rem));
}
static void interp(u32 gi, u32 rem)
{
	SITE(H(interp)(bld, gi, rem));
}
//the exit at site jumps to t (linked) / calls stub_link , and the word(s) written went through an icache flush
static bool lnk(u32 site, const jblock* t)
{
	return rt_host_linked(site) == t->code && rt_iflushed(site, site + H_PATCH);
}
static bool unl(u32 site)
{
	return !rt_host_linked(site) && at_link(site) && rt_iflushed(site, site + H_PATCH);
}
static u32 tofs(const u8* p)
{
	return (u32)(p - rt.tcb);
}
//rt_end : the whole block flushed (table , record , body , tails) . NGC_RT_DUMP=1 : its host code (tcb offsets)
static jblock* end()
{
	jblock* j = rt_end(bld);
	if (j)
	{
		CHECK(rt_iflushed(tofs(j->code - j->pre), tofs(j->code + j->len)));
		if (getenv("NGC_RT_DUMP"))
		{
			static char dis[1 << 16];
			printf("---- blk %08X\n%s", j->gpc, jit_dis(j->code - j->pre, j->len + j->pre, (u64)tofs(j->code - j->pre), dis, sizeof(dis)));
		}
	}
	return j;
}

//a region of one guest block : the words at pc (written to ram) , rt_begin . words from ns on at pc2 (two runs)
static bool begin(u32 pc, const u32* w, u32 n, u32 ns = ~0u, u32 pc2 = 0)
{
	nfn_init(F, ar);
	F.pc0 = pc;
	F.mtag = gc_ctx()->mtag;
	for (u32 i = 0; i < n; i++)
	{
		u32 at = i < ns ? pc + 4 * i : pc2 + 4 * (i - ns);
		g_w32(pa(at), w[i]);
		F.g[i].gpc = at;
		F.g[i].word = w[i];
		F.g[i].gop = (u16)gisa::decode(w[i]);
		F.g[i].ofs = (u8)i;
	}
	F.ng = (u16)n;
	return rt_begin(bld, F, 0);
}

//state
static gc_context s0, si;
//the cpu part
#define CPU_PART offsetof(gc_context, cp)
static void save()
{
	memcpy(&s0, gc_ctx(), CPU_PART);
}
static void restore()
{
	memcpy(gc_ctx(), &s0, CPU_PART);
}
static void start(u32 pc, u64 cyc, u64 next)
{
	gc_context* c = gc_ctx();
	c->pc = pc;
	c->npc = pc + 4;
	c->scyc = cyc;
	c->snext = next;
}
//the interpreter's block from the state now (kept in si , the state put back)
static void interp_ref()
{
	gc_context* c = gc_ctx();
	static gc_context t;
	memcpy(&t, c, CPU_PART);
	irint_interp_blk();
	memcpy(&si, c, CPU_PART);
	memcpy(c, &t, CPU_PART);
}
static bool same_as_interp()
{
	gc_context* c = gc_ctx();
	bool ok = memcmp(c->gpr, si.gpr, sizeof(si.gpr)) == 0 && c->pc == si.pc && c->msr == si.msr && c->scyc == si.scyc && c->spr_srr0 == si.spr_srr0 && c->spr_srr1 == si.spr_srr1 && c->spr_lr == si.spr_lr;
	if (!ok)
		printf("  rt vs interp : pc %08X %08X , scyc %llu %llu , r3 %u %u , msr %08X %08X\n", c->pc, si.pc, (unsigned long long)c->scyc, (unsigned long long)si.scyc, c->gpr[3], si.gpr[3], c->msr, si.msr);
	return ok;
}

//A : addi r3,r3,1 ; addi r3,r3,1 ; b B   B : addi r3,r3,1 ; b C   (C : the end , an EK_STOPB exit)
static jblock* mk_a()
{
	const u32 w[] = { ADDI(3, 3, 1), ADDI(3, 3, 1), B(PB - (PA + 8)) };
	if (!begin(PA, w, 3))
		return 0;
	gblk(PA, 3, NIR_NOSMAP);
	addg(3, 1);
	addg(3, 1);
	ex(EK_FIXED, PB, 0);
	return end();
}
static jblock* mk_b(u32 ek)
{
	const u32 w[] = { ADDI(3, 3, 1), B(PSTOP - (PB + 4)) };
	if (!begin(PB, w, 2))
		return 0;
	g_w32(pa(PSTOP), 0x48000000);
	gblk(PB, 2, NIR_NOSMAP);
	addg(3, 1);
	ex(ek, PSTOP, 0);
	return end();
}

static void t_step()
{
	gc_context* c = gc_ctx();
	rt_flush();
	jblock* a = mk_a();
	CHECK(a && rt_lookup(PA, c->mtag) == a && a->gpc == PA && a->ng == 3 && a->nexit == 1);
	CHECK(rt_find_host(a->code + 3) == a && rt_find_host(rt.tcb) == 0);
	start(PA, 1000, 5000);
	c->gpr[3] = 5;
	interp_ref();
	u32 ek = 99;
	CHECK(rt_step(&ek) == RT_DONE && ek == EK_FIXED);
	CHECK(same_as_interp() && c->gpr[3] == 7 && c->pc == PB && c->npc == PB && c->scyc == 1003);
	//the downcount out at the head : nothing ran
	start(PA, 1000, 1000);
	CHECK(rt_step(&ek) == RT_TIME && c->pc == PA && c->scyc == 1000 && c->gpr[3] == 7);
	//past it : the head saw time left , the block runs to its end (sec. 17)
	start(PA, 1000, 1001);
	CHECK(rt_step(&ek) == RT_DONE && c->pc == PB && c->scyc == 1003);
	//a side exit after the first insn refunds the one not run
	const u32 w[] = { ADDI(3, 3, 1), ADDI(3, 3, 1), ADDI(3, 3, 1) };
	CHECK(begin(PC, w, 3));
	gblk(PC, 3, NIR_NOSMAP);
	addg(3, 1);
	ex(EK_COND, PC + 0x40, 2);
	CHECK(end() != 0);
	start(PC, 2000, 9000);
	c->gpr[3] = 0;
	CHECK(rt_step(&ek) == RT_DONE && ek == EK_COND && c->pc == PC + 0x40 && c->scyc == 2001 && c->gpr[3] == 1);
	CHECK(rt_lookup(PC + 4, c->mtag) == 0 && rt_lookup(0xFFF00100, c->mtag) == 0);
	//the same refund through exit_npc / exit_ind (to C w/ the dc the code holds)
	for (u32 k = 0; k < 2; k++)
	{
		CHECK(begin(PC, w, 3));
		gblk(PC, 3);
		addg(3, 1);
		if (k)
		{
			movi(H_IND, PC + 0x80);
			ex_ind(EK_IND, H_IND, 2);
		}
		else
			ex_npc(EK_CSC, 2);
		CHECK(end() != 0);
		start(PC, 2000, 9000);
		c->gpr[3] = 0;
		CHECK(rt_step(&ek) == RT_DONE && ek == (k ? EK_IND : EK_CSC) && c->pc == (k ? PC + 0x80 : PC + 4) && c->npc == c->pc && c->scyc == 2001 && c->gpr[3] == 1);
	}
	//a timeout at a later guest block's head : the registers its smap lists reach their slots (the save area ; A32 :
	//lr through the tail , a d register)
	CHECK(begin(PC, w, 3));
	gblk(PC, 1);
	addg(3, 1);
	movi(H_KEEP0, 0x5678);
	movi(H_KEEP1, 0x1234);
	u32 sm = F.npool, nsm = NGC_JIT_X64 ? 2 : 3;
	CHECK(F.npool + nsm + 1 <= F.maxpool);
	F.pool[F.npool++] = nsm;
#if NGC_JIT_X64
	F.pool[F.npool++] = sm_ent(S_GPR + 7, SMK_REG, mk_hr(X64C_G, H_KEEP0));
	F.pool[F.npool++] = sm_ent(S_GPR + 8, SMK_REG, mk_hr(X64C_G, H_KEEP1));
#else
	movi(A_R6, 0x9ABC);
	a_vmov_drr(cb, 17, A_R5, A_R6);
	F.pool[F.npool++] = sm_ent(S_GPR + 7, SMK_REG, mk_hr(A32C_G, H_KEEP0));
	F.pool[F.npool++] = sm_ent(S_GPR + 8, SMK_REG, mk_hr(A32C_G, H_KEEP1));
	F.pool[F.npool++] = sm_ent(S_PS0 + 2, SMK_REG, mk_hr(A32C_D, 17));
#endif
	gblk(PC + 4, 2, sm);
	addg(3, 1);
	ex(EK_FIXED, PC + 12, 0);
	CHECK(end() != 0);
	start(PC, 3000, 3001);
	c->gpr[3] = c->gpr[7] = c->gpr[8] = 0;
	CHECK(rt_step(&ek) == RT_TIME && c->pc == PC + 4 && c->scyc == 3001 && c->gpr[3] == 1 && c->gpr[7] == 0x5678 && c->gpr[8] == 0x1234);
#if !NGC_JIT_X64
	CHECK(slot_ld(S_PS0 + 2) == 0x00009ABC00005678ull);
#endif
}

//---- the entry check : a changed word in every position of the compare groups (A32 : 4 a group , a short tail
//group , two runs of words) is seen at the entry , nothing of the block runs , it retires ----
static void t_stale()
{
	gc_context* c = gc_ctx();
	u32 w[9];
	for (u32 i = 0; i < 8; i++)
		w[i] = ADDI(3, 3, 1);
	w[8] = B(0x100);
	for (u32 split = 0; split < 2; split++)
		for (u32 i = 0; i < 9; i++)
		{
			rt_flush();
			u32 ns = split ? 5 : 9;
			CHECK(begin(PA, w, 9, ns, PA + 0x80));
			gblk(PA, 9);
			addg(3, 8);
			ex(EK_FIXED, PA + 0x100, 0);
			jblock* j = end();
			CHECK(j != 0);
			if (!j)
				return;
			u32 ek;
			start(PA, 1000, 5000);
			c->gpr[3] = 0;
			CHECK(rt_step(&ek) == RT_DONE && c->gpr[3] == 8 && c->scyc == 1009);
			u32 at = pa(F.g[i].gpc), old = g_r32(at);
			g_w32(at, ADDI(3, 3, 2));
			u64 st = rt_st.stale;
			start(PA, 1000, 5000);
			c->gpr[3] = 0;
			CHECK(rt_step(&ek) == RT_MISS && c->pc == PA && c->scyc == 1000 && c->gpr[3] == 0 && rt_st.stale == st + 1 && j->dead);
			CHECK(rt_lookup(PA, c->mtag) == 0);
			g_w32(at, old);
		}
	rt_flush();
}

static void t_link()
{
	gc_context* c = gc_ctx();
	rt_flush();
	jblock* a = mk_a();
	jblock* b = mk_b(EK_STOPB);
	CHECK(a && b);
	if (!a || !b)
		return;
	//rt_find_host over b's pre area (the stale record , A32 : the check table) , not a's
	CHECK(b->pre && b->code - b->pre >= a->code + a->len);
	CHECK(rt_find_host(b->code - b->pre) == b && rt_find_host(b->code - 1) == b && rt_find_host(b->code) == b);
	CHECK(rt_find_host(a->code - a->pre) == a && rt_find_host(a->code + a->len - 1) == a);
	u32 site = rt.site[a->s0];
	CHECK(unl(site));
	u64 l0 = rt_st.links;
	start(PA, 1000, 5000);
	c->gpr[3] = 0;
	u32 ek;
	CHECK(rt_run(&ek) == RT_EXIT && ek == EK_STOPB && c->pc == PSTOP && c->gpr[3] == 3 && c->scyc == 1005);
	CHECK(rt_st.links == l0 + 1 && lnk(site, b) && b->inl != 0);
	//linked : A jumps to B
	start(PA, 1000, 5000);
	CHECK(rt_run(&ek) == RT_EXIT && c->pc == PSTOP && c->gpr[3] == 6 && rt_st.links == l0 + 1);
	//time out at B's head : the context at B
	start(PA, 1000, 1003);
	CHECK(rt_run(&ek) == RT_TIME && c->pc == PB && c->scyc == 1003 && c->gpr[3] == 8);
	//rt_step runs one block : A's link is undone
	start(PA, 1000, 5000);
	CHECK(rt_step(&ek) == RT_DONE && c->pc == PB && c->gpr[3] == 10 && unl(site) && b->inl == 0);
	start(PA, 1000, 5000);
	rt_run(&ek);
	CHECK(lnk(site, b));
	//new words at B : an inval retires it and unlinks A , the same words don't
	rt_inval(pa(PB), 8);
	CHECK(rt_lookup(PB, c->mtag) == b && lnk(site, b));
	g_w32(pa(PB), ADDI(3, 3, 2));
	rt_inval(pa(PB), 4);
	CHECK(rt_lookup(PB, c->mtag) == 0 && b->dead && unl(site));
	start(PA, 1000, 5000);
	CHECK(rt_run(&ek) == RT_MISS && c->pc == PB && c->scyc == 1003);
	//new words at A w/o an inval (a plain store) : its entry check
	b = mk_b(EK_STOPB);
	g_w32(pa(PA) + 4, ADDI(3, 3, 7));
	u64 st = rt_st.stale;
	start(PA, 1000, 5000);
	c->gpr[3] = 0;
	CHECK(rt_run(&ek) == RT_MISS && c->pc == PA && c->scyc == 1000 && c->gpr[3] == 0 && rt_st.stale == st + 1);
	CHECK(rt_lookup(PA, c->mtag) == 0);
	//--smc flush / none : no entry check , the old code runs on a plain store . flush : the icache flash invalidate
	//retires what changed (and only that) , none : an inval over it (icbi , dma) does , nothing else
	for (u32 k = 0; k < 2; k++)
	{
		jit_smc = k ? SMC_NONE : SMC_FLUSH;
		rt_flush();
		jblock* s = mk_a();
		b = mk_b(EK_STOPB);
		CHECK(s && b);
		if (!s || !b)
			break;
		start(PA, 1000, 5000);
		CHECK(rt_run(&ek) == RT_EXIT);
		u32 was = g_r32(pa(PA) + 4);
		g_w32(pa(PA) + 4, was ^ 1);
		start(PA, 1000, 5000);
		c->gpr[3] = 0;
		CHECK(rt_run(&ek) == RT_EXIT && c->pc == PSTOP && c->gpr[3] == 3);
		rt_icfi();
		CHECK((rt_lookup(PA, c->mtag) == 0) == (k == 0) && rt_lookup(PB, c->mtag) == b);
		if (k)
			rt_inval(pa(PA), 32);
		start(PA, 1000, 5000);
		c->gpr[3] = 0;
		CHECK(rt_run(&ek) == RT_MISS && c->pc == PA && c->gpr[3] == 0);
		g_w32(pa(PA) + 4, was);
	}
	jit_smc = SMC_FULL;
	rt_flush();
	b = mk_b(EK_STOPB);
	//indirect exits look the target up
	const u32 w[] = { ADDI(3, 3, 1), B(PB - (PC + 4)) };
	CHECK(begin(PC, w, 2));
	gblk(PC, 2, NIR_NOSMAP);
	addg(3, 1);
	movi(H_IND, PB);
	ex_ind(EK_IND, H_IND, 0);
	CHECK(end() != 0);
	start(PC, 1000, 5000);
	CHECK(rt_run(&ek) == RT_EXIT && ek == EK_STOPB && c->pc == PSTOP && c->gpr[3] == 2 && c->scyc == 1004);
	start(PC, 1000, 5000);
	CHECK(rt_step(&ek) == RT_DONE && ek == EK_IND && c->pc == PB && c->npc == PB && c->gpr[3] == 3);
	rt_flush();
	CHECK(rt_lookup(PB, c->mtag) == 0 && rt_lookup(PC, c->mtag) == 0);
}

//a probe in place of an eval : what the helper saw
static u64 p_cyc;
static u32 p_pc, p_npc;
static void probe(u64* r, const u64* a, u32 aux)
{
	gc_context* c = gc_ctx();
	p_cyc = c->scyc;
	p_pc = c->pc;
	p_npc = c->npc;
	r[0] = a[0] + a[1] + aux;
}

//a probe that moves the next event to now
static void probe_now(u64* r, const u64* a, u32 aux)
{
	gc_context* c = gc_ctx();
	c->snext = c->scyc;
	r[0] = 0;
}
#if NGC_JIT_A32
static u32 rd32le(const u8* p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24;
}
#endif

static void t_calls()
{
	gc_context* c = gc_ctx();
	rt_flush();
	//addi ; mftb-ish (rdtime , a probe) ; addi ; b : the call sees the cycle of its insn , its pc
	const u32 w[] = { ADDI(3, 3, 1), ADDI(4, 4, 0), ADDI(3, 3, 1), B(0x100) };
	CHECK(begin(PA, w, 4));
	gblk(PA, 4, NIR_NOSMAP);
	addg(3, 1);
	movi(H_A0, 0xFFFFFFFF);
	movi(H_A1, 2);
	u32 ri = rt.nrec;
	rt.generic = 1;
	evcall(OP_rdtime, 5, T_I32, 1, 3);
	rt.generic = 0;
	rt.rec[ri].ev = probe;
	st_res(CTX_OFS(gpr) + 16);
	addg(3, 1);
	ex(EK_FIXED, PA + 12 + 0x100, 0);
	CHECK(end() != 0);
	start(PA, 3000, 9000);
	u32 ek;
	CHECK(rt_step(&ek) == RT_DONE && p_cyc == 3001 && p_pc == PA + 4 && p_npc == PA + 8 && c->scyc == 3004);
	//operands masked to the op's types (rdtime : #i8 , i32 result) : 0xFF + 0 + 5
	CHECK(c->gpr[4] == 0xFF + 5);
#if NGC_JIT_A32
	{
		//C by bl when in reach (the tcb in .text) , else movw / movt ip ; blx ip (NGC_RT_MMAP=1 , thumb C)
		jblock* j = rt_lookup(PA, c->mtag);
		u64 fn = (u64)(uintptr_t)rt_c_evt;
		bool far = (fn & 1) || !a32_reach24((u64)(uintptr_t)j->code, fn), blx = false;
		for (u32 i = 0; i + 4 <= j->len; i += 4)
			blx |= rd32le(j->code + i) == 0xE12FFF3Cu;
		CHECK(blx == far);
		printf("  rt : calls into C by %s\n", far ? "movw / movt ip ; blx ip" : "bl");
	}
#endif

	//a pure call (rt_c_ev) : no time (the probe sees the entry's sched_cyc) , dc untouched
	rt_flush();
	const u32 q[] = { ADDI(3, 3, 1), ADDI(4, 4, 0), B(0x100) };
	CHECK(begin(PA, q, 3));
	gblk(PA, 3);
	movi(H_A0, 40);
	movi(H_A1, 2);
	ri = rt.nrec;
	rt.generic = 1;
	evcall(OP_add, 7, T_I32, 1, 2);
	rt.generic = 0;
	rt.rec[ri].ev = probe;
	st_res(CTX_OFS(gpr) + 16);
	addg(3, 1);
	ex(EK_FIXED, PA + 8 + 0x100, 0);
	CHECK(end() != 0 && rt_call_kind(rt.rec[ri]) == 0);
	start(PA, 3000, 9000);
	c->gpr[3] = 0;
	p_cyc = 0;
	CHECK(rt_step(&ek) == RT_DONE && c->gpr[4] == 49 && p_cyc == 3000 && c->scyc == 3003 && c->gpr[3] == 1);
	//a timed call moving the next event to now : the code goes on w/ C's dc (A32 : r10 reloaded) , the block ends
	//and the next one's head times out
	rt_flush();
	const u32 m[] = { ADDI(3, 3, 1), ADDI(4, 4, 0), B(PB - (PA + 8)) };
	CHECK(begin(PA, m, 3));
	gblk(PA, 3);
	addg(3, 1);
	movi(H_A0, 0);
	movi(H_A1, 0);
	ri = rt.nrec;
	rt.generic = 1;
	evcall(OP_rdtime, 0, T_I32, 1, 2);
	rt.generic = 0;
	rt.rec[ri].ev = probe_now;
	ex(EK_FIXED, PB, 0);
	CHECK(end() != 0 && mk_b(EK_STOPB) != 0);
	start(PA, 3000, 9000);
	c->gpr[3] = 0;
	CHECK(rt_run(&ek) == RT_TIME && c->pc == PB && c->gpr[3] == 1 && c->scyc == 3003);

	//a store into the block's own later word : at a sync site (interp , dcbz) the rest of the guest block runs on the
	//interpreter (as it would) ; a plain store (evcall st32 , not a sync site) leaves the block on its old words
	//till its exit , like irint (the next entry retires it)
	const u32 v[] = { STW(4, 5, 8), ADDI(3, 3, 1), ADDI(3, 3, 1), B(0x100) };
	for (u32 k = 0; k < 3; k++)
	{
		rt_flush();
		u32 ea = k == 1 ? DATA : PA + 8, val = ADDI(3, 3, 5);
		CHECK(begin(PA, v, 4));
		gblk(PA, 4, NIR_NOSMAP);
		if (k < 2)
			interp(0, 4);
		else
		{
			movi(H_A0, ea);
			movi(H_A1, val);
			evcall(OP_st32, 0, T_NONE, 0, 4);
		}
		addg(3, 1);
		addg(3, 1);
		ex(EK_FIXED, PA + 12 + 0x100, 0);
		CHECK(end() != 0);
		start(PA, 4000, 9000);
		c->gpr[3] = 0;
		c->gpr[4] = val;
		c->gpr[5] = ea - 8;
		interp_ref();
		g_w32(pa(PA) + 8, v[2]);
		g_w32(pa(DATA), 0);
		u64 smc = rt_st.smc;
		CHECK(rt_step(&ek) == RT_DONE && ek == EK_FIXED && (k == 2 || same_as_interp()));
		CHECK(c->gpr[3] == (k == 0 ? 6u : 2u) && rt_st.smc == smc + (k == 0) && c->scyc == 4004);
		CHECK((rt_lookup(PA, c->mtag) == 0) == (k == 0));
		CHECK(g_r32(pa(ea)) == val);
	}

	//interp : sc raises , the block leaves at the handler w/ the rest refunded
	rt_flush();
	const u32 s[] = { ADDI(3, 3, 1), SC };
	CHECK(begin(PA, s, 2));
	gblk(PA, 2, NIR_NOSMAP);
	addg(3, 1);
	interp(1, 1);
	ex_npc(EK_CSC, 0);
	CHECK(end() != 0);
	start(PA, 5000, 9000);
	interp_ref();
	CHECK(rt_step(&ek) == RT_DONE && ek == EK_EXC && same_as_interp() && c->scyc == 5002);
	rt_flush();
}

//---- self modifying code , the jit_brls t_smc cases on --cpu jit : the interpreter's results , case (d) included ----
static u32 e_x(u32 dd, u32 a, u32 b, u32 xo)
{
	return (31u << 26) | (dd << 21) | (a << 16) | (b << 11) | (xo << 1);
}
#define ADDIS(dd, a, i) e_d(15, dd, a, i)
#define ORI(a, s, i) e_d(24, s, a, i)
#define BL(disp) (B(disp) | 1)
#define BCLR(bo, bi, lk) ((19u << 26) | ((bo) << 21) | ((bi) << 16) | (16 << 1) | (lk))
#define I_B_SELF 0x48000000u
#define P0 0x80003100u
#define SMC_F 0x80003180u
#define SMC_NEW 0x38630002u

static u32 smc_run(cpu_if* core, const u32* code, u32 n, u32 again)
{
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < n; i++)
		g_w32(pa(P0) + i * 4, code[i]);
	g_w32(pa(SMC_F), ADDI(3, 3, 1));
	g_w32(pa(SMC_F) + 4, BCLR(20, 0, 0));
	g_w32(0x3200, SMC_NEW);
	g_w32(0x3204, I_B_SELF);
	gc_ctx()->gpr[3] = 0;
	gc_set_test_mode(true, 100000);
	cpu->run();
	if (again)
	{
		static const u8 w[4] = { SMC_NEW >> 24, (SMC_NEW >> 16) & 0xFF, (SMC_NEW >> 8) & 0xFF, SMC_NEW & 0xFF };
		if (again == 1)
			g_copy_in(pa(SMC_F), w, 4);
		gc_ctx()->pc = P0;
		cpu->run();
	}
	gc_set_test_mode(false, 0);
	u32 r3 = gc_ctx()->gpr[3];
	cpu = old;
	gc_reset(P0);
	return r3;
}

static void t_smc()
{
	cpu_if* jt = GetJit();
	bool own = cpu != jt;
	if (own && !jt->init())
	{
		CHECK(false);
		return;
	}
#define SMC_ST ADDIS(4, 0, SMC_NEW >> 16), ORI(4, 4, SMC_NEW & 0xFFFF), ADDIS(5, 0, 0x8000), ORI(5, 5, SMC_F & 0xFFFF), STW(4, 5, 0)
	static const u32 plain[] = { BL(0x80), SMC_ST, BL(0x80 - 0x18), I_B_SELF };
	static const u32 synced[] = { BL(0x80), SMC_ST, e_x(0, 0, 5, 54), 0x7C0004AC, e_x(0, 0, 5, 982), 0x4C00012C, BL(0x80 - 0x28), I_B_SELF };
	static const u32 dma[] = { BL(0x80), I_B_SELF };
	static const u32 self[] = { ADDIS(4, 0, SMC_NEW >> 16), ORI(4, 4, SMC_NEW & 0xFFFF), ADDIS(5, 0, 0x8000), ORI(5, 5, 0x3114), STW(4, 5, 0), ADDI(3, 3, 1), I_B_SELF };
	//the same through stfd (a sync store while it was interp , P2) : f1 = { addi r3,r3,2 , b . } over the words at +0x14
	//lis r5,0x8000 ; ori r5,r5,0x3200 ; lfd f1,0(r5) ; stfd f1,-0xEC(r5) ; addi r3,r3,1 ; addi r3,r3,1 ; b .
	static const u32 selff[] = { ADDIS(5, 0, 0x8000), ORI(5, 5, 0x3200), e_d(50, 1, 5, 0), e_d(54, 1, 5, -0xEC), ADDI(3, 3, 1), ADDI(3, 3, 1), I_B_SELF };
	//over the 'b .' the region stops before (test mode) : the new addi runs , then the 'b .' after it
	static const u32 selfb[] = { ADDIS(5, 0, 0x8000), ORI(5, 5, 0x3200), e_d(50, 1, 5, 0), e_d(54, 1, 5, -0xE8), ADDI(3, 3, 1), ADDI(3, 3, 1), I_B_SELF };
#undef SMC_ST
	struct smc_case
	{
		const char* name;
		const u32* code;
		u32 n, again, r3, r3_jit;
	};
	//a plain store over its own later word is the one divergence (as irint : not a sync site , see rt.h)
	static const smc_case cases[] = {
		{ "plain stw", plain, sizeof(plain) / 4, 0, 3, 3 },
		{ "dcbst/icbi/isync", synced, sizeof(synced) / 4, 0, 3, 3 },
		{ "dma", dma, sizeof(dma) / 4, 1, 3, 3 },
		{ "own later word", self, sizeof(self) / 4, 2, 4, 3 },
		//stfd is lifted where the profile has fp (acc 2 , A32 : lift_fp , two st32) : a plain store , the old words run
		//as w/ stw
		{ "own later words , stfd", selff, sizeof(selff) / 4, 2, 6, NGC_JIT_A32 ? 5u : 6u },
		{ "own 'b .' , stfd", selfb, sizeof(selfb) / 4, 2, 8, 8 },
	};
	for (u32 k = 0; k < sizeof(cases) / sizeof(cases[0]); k++)
	{
		const smc_case& s = cases[k];
		u32 ri = smc_run(GetInterpreter(), s.code, s.n, s.again);
		u64 n0 = jit_st.emitted;
		u32 rj = smc_run(jt, s.code, s.n, s.again);
		if (ri != s.r3 || rj != s.r3_jit)
		{
			printf("  smc %s : r3 interp %u jit %u (want %u , %u)\n", s.name, ri, rj, s.r3, s.r3_jit);
			fails++;
		}
		//translated code ran (not the irint fallback alone)
		CHECK(jit_st.emitted > n0);
	}
	if (own)
		jt->term();
}

//---- event boundaries : the jit delivers an event at the same guest time and instruction as the interpreter ----
static u64 ev_now, ev_late, ev_r3;
static void ev_cb(u32, u32 late)
{
	ev_now = sched_now();
	ev_late = late;
	ev_r3 = gc_ctx()->gpr[3];
	gc_stop();
}
//5 addi ; b . w/ an event dt cycles on : a 'b .' after ops (scyc past snext already) is one cycle , the skip to the
//event only when it's due later
static void idle_run(cpu_if* core, u32 dt, u64* r)
{
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < 5; i++)
		g_w32(pa(P0) + i * 4, ADDI(3, 3, 1));
	g_w32(pa(P0) + 20, I_B_SELF);
	gc_ctx()->gpr[3] = 0;
	gc_set_test_mode(false, 0);
	ev_now = ev_late = ev_r3 = ~0ull;
	u64 t = gc_ctx()->scyc;
	sched_add(t + dt, ev_cb, 0);
	*cpu->cpu_running = true;
	cpu->run();
	r[0] = ev_now - t;
	r[1] = ev_late;
	r[2] = ev_r3;
	cpu = old;
	gc_reset(P0);
}
//A : addi r3,r3,1 ; b B    B : add r4,r13,r3 ; b A . A -> B linked w/ r13 0 (a const track guard on r13) , then
//r13 changed and an event due right after A : B's guard fails on a link w/ the event due , B must wait for it
static void guard_run(cpu_if* core, u64* r)
{
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	g_w32(pa(P0), ADDI(3, 3, 1));
	g_w32(pa(P0) + 4, B(4));
	g_w32(pa(P0) + 8, e_x(4, 13, 3, 266));
	g_w32(pa(P0) + 12, B(-12));
	gc_context* c = gc_ctx();
	c->gpr[3] = c->gpr[13] = 0;
	gc_set_test_mode(false, 20000);
	*cpu->cpu_running = true;
	cpu->run();
	c->pc = c->npc = P0;
	c->gpr[13] = 0x1000;
	c->gpr[4] = 0;
	u64 t = c->scyc;
	c->snext = t + 2;
	gc_set_test_mode(false, t + 1);
	*cpu->cpu_running = true;
	cpu->run();
	gc_set_test_mode(false, 0);
	r[0] = c->gpr[3];
	r[1] = c->gpr[4];
	r[2] = c->pc;
	r[3] = c->scyc - t;
	cpu = old;
	gc_reset(P0);
}
static void t_events()
{
	cpu_if* jt = GetJit();
	bool own = cpu != jt;
	if (own && !jt->init())
	{
		CHECK(false);
		return;
	}
	for (u32 dt = 1; dt <= 8; dt++)
	{
		u64 a[3], b[3];
		idle_run(GetInterpreter(), dt, a);
		idle_run(jt, dt, b);
		if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2] || a[0] < (dt < 6 ? 6 : dt))
		{
			printf("  idle dt %u : interp at +%llu late %llu r3 %llu , jit at +%llu late %llu r3 %llu\n", dt, (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)b[0], (unsigned long long)b[1], (unsigned long long)b[2]);
			fails++;
		}
	}
	u64 a[4], b[4];
	guard_run(GetInterpreter(), a);
	u64 g0 = cpu_jit_st.guards;
	guard_run(jt, b);
	if (memcmp(a, b, sizeof(a)))
	{
		printf("  guard : interp r3 %llu r4 %llX pc %llX +%llu , jit r3 %llu r4 %llX pc %llX +%llu\n", (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3], (unsigned long long)b[0], (unsigned long long)b[1], (unsigned long long)b[2], (unsigned long long)b[3]);
		fails++;
	}
	//the guard path ran (else the case tests nothing : const track seeds off , NGC_JIT_NOSEED)
	if (!getenv("NGC_JIT_NOSEED"))
		CHECK(cpu_jit_st.guards > g0);
	if (own)
		jt->term();
}

static void lea_st(const u32* g, u32 ca)
{
	gc_context* c = gc_ctx();
	for (u32 i = 0; i < 6; i++)
		c->gpr[3 + i] = g[i];
	c->xer.ca = ca;
}
static void lea_st_a(u32)
{
	static const u32 g[] = { 0x05063A4F, 0xBFC64492, 0x3C41C112, 0xAAAAAAAA, 0x55555555, 0x0000FFFF };
	lea_st(g, 1);
}
static void lea_st_b(u32)
{
	static const u32 g[] = { 0x7FFFFFFF, 0, 0x35EF9D25, 0x80F29E70, 1, 0xAAAAAAAA };
	lea_st(g, 0);
}

//---- the differential fuzz w/ translated code (jit_fuzz.h c.jit) : every safe op , int / int load-store sequences .
//NGC_RT_FUZZ=k : k times the iterations ----
static void t_fuzz()
{
	const char* e = getenv("NGC_RT_FUZZ");
	u32 k = e && atoi(e) > 0 ? (u32)atoi(e) : 1;
	fz_cfg c;
	fz_default(c);
	c.nprof = 0;
	c.jit = true;
	c.verbose = 0;
	c.iters = 10 * k;
	u64 r0 = fz_jit_runs, s0 = fz_jit_skips;
	u32 bad = fz_ops(0, c);
	static u32 ops[gisa::GOP_COUNT];
	u32 n = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
	{
		const gisa::op_desc& d = gisa::desc(g);
		if (fz_safe(g) && !(d.flags & (gisa::F_FPU | gisa::F_PS | gisa::F_PRIV | gisa::F_SPR | gisa::F_BRANCH | gisa::F_TRAP)))
			ops[n++] = g;
	}
	c.iters = 20 * k;
	for (u32 len = 2; len <= 64; len *= 4)
		bad += fz_seq(ops, n, len, c);
	//a short operand pool : values chain (doubled , then into a fixed register ...)
	for (u32 pool = 3; pool <= 6; pool += 3)
	{
		c.pool = pool;
		for (u32 len = 4; len <= 16; len *= 2)
			bad += fz_seq(ops, n, len, c);
	}
	c.pool = 0;
	//add rD,rA,rA w/ rA's copy fused into a lea (the lea read d before the copy wrote it) , as found
	static const u32 lea_a[] = { 0x7D062630, 0x7CE63214, 0x7D057E70, 0x7CC42114, 0x7CE73E30, 0x7C843815 };
	static const u32 lea_b[] = { 0x7C653E31, 0x7C652815, 0x7CA32614, 0x30E86D11, 0x7C672915 };
	c.iters = 4;
	bad += fz_fixed(lea_a, 6, lea_st_a, c);
	bad += fz_fixed(lea_b, 5, lea_st_b, c);
	printf("  fuzz : %llu jit runs , %llu skipped , %u mismatches\n", (unsigned long long)(fz_jit_runs - r0), (unsigned long long)(fz_jit_skips - s0), bad);
	//a region the back end refuses (validators , select) is a failure here , not lost coverage
	CHECK(bad == 0 && fz_jit_runs > r0 && fz_jit_skips == s0);
	gc_reset(0x80003100);
}

//the host's select / emit lower a block (A32 : once the sel module is in)
//unused and old tcb traps (int3 / udf) , .text and the mmap alike : the stub page's rest , past a block , its alignment
//pad , and after a flush the block itself
static bool trapped(u32 lo, u32 hi)
{
	for (u32 i = lo; i < hi; i++)
		if (NGC_JIT_X64 ? rt.tcb[i] != 0xCC : *(const u32*)(rt.tcb + (i & ~3u)) != 0xE7F000F0)
			return false;
	return true;
}

static void t_trap()
{
	rt_flush();
	CHECK(trapped(rt.stub_end - 4, rt.stub_end) && trapped(rt.stub_end, rt.stub_end + 4096));
	jblock* b = mk_b(EK_STOPB);
	CHECK(b != 0);
	if (!b)
		return;
	u32 lo = (u32)(b->code - b->pre - rt.tcb), hi = (u32)(b->code + b->len - rt.tcb);
	CHECK(lo == rt.stub_end && !trapped(lo, hi) && trapped(hi, rt.used) && trapped(rt.used, rt.used + 4096));
	rt_flush();
	CHECK(trapped(lo, hi) && rt.used == rt.stub_end);
}

static bool sel_ready()
{
	rt_flush();
	g_w32(pa(PA), ADDI(3, 3, 1));
	g_w32(pa(PA) + 4, B(0x100));
	char err[256];
	bool ok = jit_compile(jit_host(), PA, 0, err, sizeof(err)) != 0;
	rt_flush();
	return ok;
}

static int t_rt()
{
	fails = 0;
	bool up = rt_init();
	if (!up)
	{
		printf("  rt : not ready , skipped\n");
		CHECK(!rt_ready());
		return fails;
	}
	ar = nir_arena_new();
	save();
	CHECK(rt_ready());
	const char* tk = rt_st.tcb_mmap ? "an rwx mmap (NGC_RT_MMAP)" : "in .text (rwx)";
	printf("  rt : tcb %s , stubs %u bytes\n", rt_st.rwx_fallback ? "an rwx mmap (the .text remap was refused)" : tk, rt.stub_end);
	const char* fm = getenv("NGC_RT_MMAP");
	CHECK(rt.refs > 1 || rt_st.tcb_mmap == (fm && *fm && *fm != '0') || rt_st.rwx_fallback);
	if (getenv("NGC_RT_DIS"))
	{
		static char dis[1 << 16];
		printf("%s", jit_dis(rt.tcb, rt.stub_end, 0, dis, sizeof(dis)));
	}
	//the stubs went through the icache once (at our rt_init , not --cpu jit's earlier one)
	CHECK(rt.refs > 1 || rt_iflushed(0, rt.stub_end));
	bool sel = sel_ready();
	if (!sel)
		printf("  rt : no %s select / emit yet , the cases that lower guest code (fuzz , smc , events) skipped\n", jit_host().name);
	CHECK(sel || !NGC_JIT_X64);
	restore();
	t_trap();
	restore();
	t_step();
	restore();
	t_link();
	restore();
	t_stale();
	restore();
	t_calls();
	restore();
	if (sel)
		t_fuzz();
	restore();
	printf("  rt : %llu links , %llu unlinks , %llu stale , %llu timeouts , %llu iflush\n", (unsigned long long)rt_st.links, (unsigned long long)rt_st.unlinks, (unsigned long long)rt_st.stale, (unsigned long long)rt_st.timeouts, (unsigned long long)rt_st.iflush);
	nir_arena_free(ar);
	rt_flush();
	rt_term();
	if (sel)
	{
		t_smc();
		t_events();
	}
	return fails;
}

#else

static int t_rt()
{
	fails = 0;
	CHECK(!rt_init() && !rt_ready());
	u32 ek = 0;
	CHECK(rt_step(&ek) == RT_MISS && rt_run(&ek) == RT_MISS);
	printf("  rt : no translated code on this host , skipped\n");
	return fails;
}

#endif
UNIT_TEST(jit_rt, t_rt);
