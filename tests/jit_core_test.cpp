//P2 core : the host level of nir (hreg.h rows , kX64 , the text form w/ registers , h_validate) , x64 select on real
//regions , the pipeline's fail channel , the jit_x64 profile , --cpu jit's fallback and the lockstep harness
#include "unit.h"
#include "jit_fuzz.h"
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/jit/nir.h"
#include "gc/jit/hreg.h"
#include "gc/jit/x64_regs.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/region.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/jit/cpu_jit.h"
#include "gc/jit/cpu_irint.h"
#include "gc/jit/lockstep.h"
#include "gc/jit/lift.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static nir_arena* ar;
static char err[256];
static char buf[16384], buf2[16384];

//---- rows ----
static void t_rows()
{
	CHECK(OP_H_FIRST > OP_M_FIRST && OP_H_FIRST < OP_COUNT);
	for (u32 i = OP_H_FIRST; i < OP_COUNT; i++)
	{
		CHECK(kOps[i].lvl == L_H && is_hop(i));
		CHECK(!hopi(i).bad);
	}
	CHECK(!is_hop(OP_add) && !is_hop(OP_g_addi));
	//generic rows : any target , the x64 rows name kX64
	CHECK(hopi(OP_h_copy).tgt == HT_ANY && (hopi(OP_h_copy).hf & HF_RA));
	CHECK(hopi(OP_h_const).hf & HF_REMAT);
	const hop_info& a = hopi(OP_x64_add);
	CHECK(a.tgt == HT_X64 && a.r[0].k == HK_TIED && a.r[0].reg == 0 && a.a[0].k == HK_REG && (a.hf & HF_WF));
	const hop_info& s = hopi(OP_x64_shl);
	CHECK(s.a[1].k == HK_FIX && s.a[1].cls == X64C_G && s.a[1].reg == X_RCX);
	const hop_info& e = hopi(OP_x64_evcall);
	CHECK(e.r[0].k == HK_FIX && e.r[0].reg == X_RAX && (e.hf & HF_CALL));
	CHECK(e.a[0].reg == X_RDI && e.a[1].reg == X_RSI && e.a[2].reg == X_RDX);
	//a call clobbers the caller saved units (r15 / rsp excluded , the base never moves)
	u64 ck = hop_clob(kX64, OP_x64_evcall, 0);
	CHECK((ck & (1u << X_RBX)) == 0 && (ck & (1u << X_RCX)) != 0 && (ck & (1u << X_R15)) == 0);
	CHECK(hop_clob(kX64, OP_x64_add, 0) == 0);
}

//---- kX64 ----
static void t_desc()
{
	CHECK(kX64.ncls == 2 && kX64.nbank == 2);
	CHECK(hd_cls(kX64, T_I32) == X64C_G && hd_cls(kX64, T_F64) == X64C_X && hd_cls(kX64, T_ANY) == HC_NONE);
	CHECK(!(kX64.bank[0].alloc & (1u << X_RSP)) && !(kX64.bank[0].alloc & (1u << X_R15)));
	CHECK(kX64.bank[0].callee == X64_GCALLEE && !(kX64.bank[1].alloc & (1u << 15)));
	CHECK(hr_reg(kX64.base) == X_R15 && hr_reg(kX64.tmp[1]) == 15);
	char n[16];
	CHECK(strcmp(hr_name(&kX64, mk_hr(X64C_G, X_R12), n), "r12") == 0);
	CHECK(strcmp(hr_name(&kX64, mk_hr(X64C_X, 3), n), "xmm3") == 0);
	CHECK(strcmp(hr_name(0, mk_hr(1, 3), n), "h1.3") == 0);
	CHECK(hr_find(&kX64, "rbx", 3) == mk_hr(X64C_G, X_RBX));
	CHECK(hr_find(&kX64, "h1.3", 4) == mk_hr(1, 3));
	CHECK(hr_find(&kX64, "bogus", 5) == HR_NONE);
	CHECK(hd_find("x64", 3) == &kX64 && hd_find("arm", 3) == 0);
	//kA32 (P4 , tests/jit_a32_test.cpp has the rest) : one per host , by name ; i64 has no class there
	CHECK(hd_find("a32", 3) == &kA32 && kA32.tgt == HT_A32 && kA32.nspill == kX64.nspill);
	CHECK(hd_cls(kA32, T_I32) == A32C_G && hd_cls(kA32, T_I64) == HC_NONE && hd_cls(kA32, T_F64) == A32C_D && hd_cls(kA32, T_F32) == A32C_S);
	CHECK(strcmp(hr_name(&kA32, mk_hr(A32C_G, A_LR), n), "lr") == 0 && hr_find(&kA32, "d16", 3) == mk_hr(A32C_D, 16));
	CHECK(&jit_host() == &kJitX64 || &jit_host() == &kJitA32);
	CHECK(kJitA32.hd == &kA32 && kJitX64.hd == &kX64 && kJitA32.stats && kJitX64.stats);
}

//---- text form + h_validate ----
static bool parse(nfn& f, const char* t)
{
	nfn_init(f, ar);
	if (!nir_parse(f, t, err, sizeof(err)))
	{
		printf("parse: %s\n", err);
		return false;
	}
	cfg_build(f);
	return true;
}

static const char* h_ok =
"rgn @80003100 mtag=0x0000 props=0x182 host=x64 nspill=1\n"
"b0 @80003100 succ=b1,b2\n"
"  %0 = h_gblk aux=0x80003100\n"
"  %1:i32 = h_ldctx r3 hr=rax\n"
"  %2:i32 = h_const aux=0x10 hr=rcx\n"
"  %3:i32 = x64_add %1, %2 hr=rax\n"
"  %4:i32 = h_stctx r4, %3\n"
"  %5:i32 = h_spill #0, %3\n"
"  %6:i32 = x64_shl %3, %2 hr=rax\n"
"  %7:i32 = x64_cmp %6, %3\n"
"  %8 = x64_jcc #4, b1, b2\n"
"b1 @80003110 succ=-,-\n"
"  %9:i32 = h_fill #0 hr=rdx\n"
"  %10:i32 = h_stctx r5, %9\n"
"  %11 = h_exit #0\n"
"b2 @80003120 succ=-,-\n"
"  %12 = h_exit_npc #1\n";

static bool h_bad(const char* from, const char* to, const char* want)
{
	strcpy(buf, h_ok);
	char* p = strstr(buf, from);
	if (!p)
		return false;
	memmove(p + strlen(to), p + strlen(from), strlen(p + strlen(from)) + 1);
	memcpy(p, to, strlen(to));
	nfn f;
	if (!parse(f, buf))
		return strstr(err, want) != 0;
	bool v = nir_validate(f, err, sizeof(err));
	if (v || !strstr(err, want))
		printf("  h_bad '%s' : %s\n", to, v ? "validated" : err);
	return !v && strstr(err, want) != 0;
}

static void t_text()
{
	nfn f;
	CHECK(parse(f, h_ok));
	bool v = nir_validate(f, err, sizeof(err));
	if (!v)
		printf("  h_ok : %s\n", err);
	CHECK(v);
	CHECK(f.hd == &kX64 && f.nspill == 1 && (f.props & P_HIR) && (f.props & P_RA));
	nir_print(f, buf, sizeof(buf));
	CHECK(strcmp(buf, h_ok) == 0);
	if (strcmp(buf, h_ok))
		printf("%s----\n%s", h_ok, buf);
	//@reg operands
	CHECK(parse(f, "rgn @80003100 mtag=0x0000 props=0x82 host=x64\nb0 @80003100 succ=-,-\n  %0:i32 = h_copy @r12\n  %1 = h_exit #0\n"));
	CHECK(f.n[0].a[0] == mk_hreg(mk_hr(X64C_G, X_R12)));
	nir_print(f, buf2, sizeof(buf2));
	CHECK(strstr(buf2, "h_copy @r12") != 0);
	//negatives
	CHECK(h_bad("  %11 = h_exit #0\n", "  %13:i1 = x64_setcc #4 hr=rax\n  %11 = h_exit #0\n", "flags"));
	CHECK(h_bad("%6:i32 = x64_shl %3, %2 hr=rax", "%6:i32 = x64_shl %3, %3 hr=rax", "fixed"));
	CHECK(h_bad("%3:i32 = x64_add %1, %2 hr=rax", "%3:i32 = x64_add %1, %2 hr=rdx", "operand 0's"));
	CHECK(h_bad("%2:i32 = h_const aux=0x10 hr=rcx", "%2:i32 = const aux=0x10", ""));
	CHECK(h_bad("props=0x182", "props=0x102", ""));
	CHECK(h_bad("%9:i32 = h_fill #0 hr=rdx", "%9:i32 = h_fill #0 hr=xmm2", "class"));
}

//---- select on real regions ----
static const u32 prog[] = {
	0x38600005,//li r3 , 5
	0x38630007,//addi r3 , r3 , 7
	0x7C632214,//add r3 , r3 , r4
	0x2C030010,//cmpwi r3 , 16
	0x4182000C,//beq +12
	0x7C632B78,//mr r3 , r3 (or)
	0x48000004,//b +4
	0x38800001,//li r4 , 1
	0x4E800020,//blr
};

static void put_prog()
{
	for (u32 i = 0; i < sizeof(prog) / 4; i++)
		g_w32((FZ_PC & 0x01FFFFFF) + i * 4, prog[i]);
}

static void t_select()
{
	put_prog();
	nfn* f = 0;
	//the x64 target on every host (the code generator is host independent)
	bool ok = jit_lower(kJitX64, FZ_PC, 0, &f, err, sizeof(err));
	//until the ra module lands the pipeline stops there , select ran
	if (!ok)
		CHECK(strncmp(err, "ra:", 3) == 0 || strncmp(err, "x64_sel:", 8) == 0);
	CHECK(f && (f->props & P_HIR));
	CHECK(f->hd == &kX64);
	u32 hn = 0;
	for (u32 b = 0; b < f->nb; b++)
		for (u32 k = blk_beg(*f, b); k < blk_lim(*f, b); k++)
			hn += is_hop(f->n[f->seq[k]].op);
	CHECK(hn > 0);
	//the H region validates (select's output , before ra)
	char e2[256];
	bool v = nir_validate(*f, e2, sizeof(e2));
	if (!v)
	{
		printf("  select output: %s\n", e2);
		nir_print(*f, buf, sizeof(buf));
		printf("%s", buf);
	}
	CHECK(v);
	//text round trip of the H region
	nir_print(*f, buf, sizeof(buf));
	nfn g;
	CHECK(parse(g, buf));
	nir_print(g, buf2, sizeof(buf2));
	CHECK(strcmp(buf, buf2) == 0);
}

//---- the fail channel ----
static void t_fail()
{
	nfn f;
	nfn_init(f, ar);
	CHECK(!f.fail);
	nir_fail(f, "x %u", 7u);
	CHECK(f.fail && strcmp(nir_fail_msg(f), "x 7") == 0);
	nir_fail(f, "y");
	CHECK(strcmp(nir_fail_msg(f), "x 7") == 0);//the first one stays
	nfn_init(f, ar);
	CHECK(!f.fail);
}

//---- fuzz w/ the jit run too (skips until the modules land) ----
static void t_fuzz()
{
	//translated code where there is a runtime (x86-64) , the lowering alone elsewhere (counted as skipped)
	bool mine = !rt_ready() && rt_init();
	fz_cfg c;
	fz_default(c);
	c.iters = 20;
	c.nprof = 1;
	c.jit = true;
	c.verbose = 0;
	u64 r0 = fz_jit_runs, s0 = fz_jit_skips;
	static const u32 ops[] = { gisa::GOP_addi, gisa::GOP_addx, gisa::GOP_subfx, gisa::GOP_andx, gisa::GOP_orx, gisa::GOP_rlwinmx };
	CHECK(fz_seq(ops, sizeof(ops) / 4, 4, c) == 0);
	CHECK(fz_jit_runs + fz_jit_skips > r0 + s0);
	printf("  fuzz : %llu jit runs , %llu skipped\n", (unsigned long long)(fz_jit_runs - r0), (unsigned long long)(fz_jit_skips - s0));
	CHECK(!rt_ready() || (fz_jit_runs > r0 && fz_jit_skips == s0));
	if (mine)
		rt_term();
}

//---- lockstep : a right block passes , a wrong lifter (the irint side of cpu_jit_region) is caught ----
static bool l_bad(lctx& L)
{
	if (L.op & 0xFFFF)
		return false;
	l_wr(L, s_gpr((L.op >> 16) & 31), l_k32(L, 0x1234));
	return true;
}

static void ls_one(u32 r4, bool want_bad)
{
	static const u32 code[] = {
		0x60830000,//ori r3 , r4 , 0
		0x90650000,//stw r3 , 0(r5)
		0x38C60001,//addi r6 , r6 , 1
		0x48000004,//b +4
	};
	for (u32 i = 0; i < 4; i++)
		g_w32((FZ_PC & 0x01FFFFFF) + i * 4, code[i]);
	gc_context* c = gc_ctx();
	c->pc = FZ_PC;
	c->npc = FZ_PC + 4;
	c->gpr[4] = r4;
	c->gpr[5] = 0x80100000;
	c->gpr[6] = 7;
	c->snext = c->scyc + 1000;
	g_w32(0x100000, 0xDEADBEEF);
	ls_reset();
	u32 ek = ls_block(0);
	(void)ek;
	CHECK(ls_st.blocks == 1 && ls_st.checked == 1);
	CHECK(ls_failed() == want_bad);
	CHECK(c->pc == FZ_PC + 16 && c->gpr[6] == 8);
	if (!want_bad)
		CHECK(c->gpr[3] == r4 && g_r32(0x100000) == r4);
}

static void t_lockstep()
{
	CHECK(irint_cache_init());
	//the jit side is translated code where there is a runtime , irint elsewhere
	bool mine = !rt_ready() && rt_init();
	lift_init();
	ls_one(0x11223344, false);
	lift_fn* old = lift_table.f[gisa::GOP_ori];
	lift_table.f[gisa::GOP_ori] = l_bad;
	irint_cache_drop();
	if (rt_ready())
		rt_flush();
	printf("  (a divergence report follows , on purpose)\n");
	ls_one(0x55667788, true);
	lift_table.f[gisa::GOP_ori] = old;
	irint_cache_drop();
	if (rt_ready())
		rt_flush();
	ls_reset();
	if (mine)
		rt_term();
	irint_cache_term();
}

//rgn_idle_len : idle loops (loads , compares , tests , a branch back) and what isn't one
static void t_idle()
{
	static const struct
	{
		u32 n, len;
		u32 w[4];
	} cases[] = {
		{ 3, 3, { 0x80EA0000, 0x70E70001, 0x40A2FFF8 } },//lwz r7,0(r10) ; andi. r7,r7,1 ; bne- -8 (an mmio poll)
		{ 3, 3, { 0x800D0008, 0x2C000000, 0x4182FFF8 } },//lwz r0,8(r13) ; cmpwi r0,0 ; beq -8
		{ 4, 4, { 0x808D0000, 0x80040004, 0x2C000000, 0x4182FFF4 } },//a pointer , then its field
		{ 3, 0, { 0x80630000, 0x2C030000, 0x4082FFF8 } },//lwz r3,0(r3) : r3 read before it's written
		{ 2, 0, { 0x90030000, 0x4BFFFFFC } },//a store
		{ 2, 0, { 0x80030000, 0x4200FFFC } },//bdnz : ctr
		{ 2, 0, { 0x84030004, 0x4BFFFFFC } },//lwzu : an update
		{ 3, 0, { 0x800D0008, 0x2C000000, 0x4182FFF4 } },//the branch goes before the head
	};
	for (const auto& t : cases)
	{
		for (u32 i = 0; i < t.n; i++)
			g_w32((FZ_PC & 0x01FFFFFF) + i * 4, t.w[i]);
		g_w32((FZ_PC & 0x01FFFFFF) + t.n * 4, 0);
		u32 n = rgn_idle_len(FZ_PC);
		if (n != t.len)
			printf("  idle %08X .. : %u insns , want %u\n", t.w[0], n, t.len);
		CHECK(n == t.len);
	}
}

static int t_core()
{
	fails = 0;
	if (!ar)
		ar = nir_arena_new();
	jit_init();
	t_rows();
	t_desc();
	t_fail();
	t_text();
	t_select();
	t_fuzz();
	t_lockstep();
	t_idle();
	return fails;
}
UNIT_TEST(jit_core, t_core);
