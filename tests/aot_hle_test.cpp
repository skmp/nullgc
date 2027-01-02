//functions we do ourselves (gc/aot/aot_hle.h) : the ops against the c library and the guest's own code , the config's lines ,
//which calls are done and which aren't (what the function leaves in a register is read) , the clock . random programs that
//call them : aot_fuzz_test.cpp (the ir) , aot_a32_test.cpp (their code , on arm)
#include "unit.h"
#if NGC_AOT
#include "aot_hle_test.h"
#include "gc/aot/aot_hle.h"
#include "gc/aot/aot_nat.h"
#include "gc/jit/hreg.h"
#include "gc/jit/rt.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/mtag.h"
#include "gc/host/video_out.h"
#include "gc/jit/cpu_irint.h"
#include "gc/jit/irint.h"
#include <cfenv>
#include <math.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- the guest's code ----
#define DAB(po, d, a, b, xo) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define RLW(po, a, s, sh, mb, me) ((u32)(po) << 26 | (s) << 21 | (a) << 16 | (sh) << 11 | (mb) << 6 | (me) << 1)
#define BLR 0x4E800020
static u32 pc_;
static void w(u32 x)
{
	g_w32(pc_ & 0x01FFFFFF, x);
	pc_ += 4;
}
static void rlwinm(u32 a, u32 s, u32 sh, u32 mb, u32 me)
{
	w(RLW(21, a, s, sh, mb, me));
}
static void rlwimi(u32 a, u32 s, u32 sh, u32 mb, u32 me)
{
	w(RLW(20, a, s, sh, mb, me));
}
//a = m ? b : a , c gone
static void sel(u32 a, u32 b, u32 m)
{
	w(DAB(31, b, b, m, 28));
	w(DAB(31, a, a, m, 60));
	w(DAB(31, a, a, b, 444));
}
static u32 bc(u32 x)//a branch to be patched
{
	w(x);
	return pc_ - 4;
}
static void here(u32 at)
{
	g_w32(at & 0x01FFFFFF, g_r32(at & 0x01FFFFFF) | (pc_ - at));
}
static void li(u32 r, u32 v)
{
	w(DI(14, r, 0, v));
}
static void delay(u32 n)//as many insns
{
	li(0, n - 2);
	w(0x7C0903A6);
	w(0x42000000);
}
static void put_end()
{
	w(DI(36, 7, 1, 8));
	w(DI(36, 8, 1, 12));
	w(DI(50, 1, 1, 8));
	w(DI(14, 1, 1, 16));
	w(BLR);
}
#define SUBN 491//insns a subnormal takes until its mantissa is where the others have it
static u32 put_sqrt()
{
	const u32 p0 = pc_;
	w(DI(37, 1, 1, -16));
	w(DI(54, 1, 1, 8));
	w(DI(32, 7, 1, 8));
	w(DI(32, 8, 1, 12));
	rlwinm(5, 7, 12, 21, 31);
	w(DI(11, 0, 7, 0));
	w(DI(11, 1 << 2, 5, 0));
	w(DI(11, 6 << 2, 5, 0x7FF));
	w(DAB(19, 0, 0, 6, 449));
	w(DAB(19, 0, 0, 26, 449));
	const u32 spec = bc(0x41800000);
	//r9 r10 : the mantissa at the top , two bits before the point , r4 : the root's exponent
	rlwinm(3, 7, 0, 12, 31);
	w(DI(25, 3, 3, 0x10));
	delay(SUBN - 13);
	const u32 norm = pc_;
	rlwinm(9, 3, 10, 0, 21);
	rlwimi(9, 8, 10, 22, 31);
	rlwinm(10, 8, 10, 0, 21);
	rlwinm(0, 5, 0, 31, 31);
	w(DI(12, 0, 0, -1));
	rlwinm(11, 9, 1, 0, 30);
	rlwimi(11, 10, 1, 31, 31);
	rlwinm(12, 10, 1, 0, 30);
	sel(9, 11, 0);
	sel(10, 12, 0);
	w(DI(14, 5, 5, 1023));
	rlwinm(4, 5, 31, 1, 31);
	for (u32 r = 5; r < 9; r++)
		li(r, 0);
	li(0, 54);
	w(0x7C0903A6);
	//r5 r6 the rest , r7 r8 the root so far
	const u32 top = pc_;
	rlwinm(5, 5, 2, 0, 29);
	rlwimi(5, 6, 2, 30, 31);
	rlwinm(6, 6, 2, 0, 29);
	rlwimi(6, 9, 2, 30, 31);
	rlwinm(9, 9, 2, 0, 29);
	rlwimi(9, 10, 2, 30, 31);
	rlwinm(10, 10, 2, 0, 29);
	rlwinm(11, 7, 2, 0, 29);
	rlwimi(11, 8, 2, 30, 31);
	rlwinm(12, 8, 2, 0, 29);
	w(DI(24, 12, 12, 1));
	w(DAB(31, 12, 12, 6, 8));//subfc
	w(DAB(31, 11, 11, 5, 136));//subfe
	w(DAB(31, 0, 0, 0, 136));
	w(DAB(31, 0, 0, 0, 124));//-1 : it goes , 0
	sel(5, 11, 0);
	sel(6, 12, 0);
	rlwinm(7, 7, 1, 0, 30);
	rlwimi(7, 8, 1, 31, 31);
	rlwinm(8, 8, 1, 0, 30);
	rlwinm(0, 0, 0, 31, 31);
	w(DAB(31, 8, 8, 0, 444));
	w(0x42000000 | ((top - pc_) & 0xFFFC));
	const u32 loop = (pc_ - top) / 4;
	//the 54th bit rounds
	w(DI(12, 8, 8, 1));
	w(DAB(31, 7, 7, 0, 202));
	rlwinm(8, 8, 31, 1, 31);
	rlwimi(8, 7, 31, 0, 0);
	rlwinm(7, 7, 31, 1, 31);
	rlwinm(7, 7, 0, 12, 31);
	rlwimi(7, 4, 20, 1, 11);
	put_end();
	const u32 all = (pc_ - p0) / 4 + 53 * loop + SUBN - 13 - 3;
	//the others take as long . n : insns so far
	auto done = [&](u32 n) {
		delay(all - n - 5);
		put_end();
	};
	auto nan = [&](u32 n) {
		w(DI(15, 7, 0, 0x7FF8));
		li(8, 0);
		done(n + 2);
	};
	here(spec);
	const u32 big = bc(0x419A0000), zero = bc(0x41860000);
	nan(13);
	here(zero);
	rlwinm(3, 7, 0, 12, 31);
	w(DAB(31, 3, 0, 8, 444));
	w(DI(11, 0, 0, 0));
	const u32 sub = bc(0x40820000);
	done(17);
	here(sub);
	w(DI(11, 0, 7, 0));
	const u32 pos = bc(0x40800000);
	nan(19);
	here(pos);
	li(5, 1);
	li(0, 52);
	w(0x7C0903A6);
	const u32 up = pc_;
	rlwinm(0, 3, 12, 31, 31);
	w(DI(26, 0, 0, 1));
	rlwinm(9, 8, 1, 31, 31);
	w(DAB(31, 9, 9, 0, 28));
	w(DAB(31, 3, 3, 0, 24));
	w(DAB(31, 3, 3, 9, 444));
	w(DAB(31, 8, 8, 0, 24));
	w(DAB(31, 5, 0, 5, 40));
	w(0x42000000 | ((up - pc_) & 0xFFFC));
	w(0x48000000 | ((norm - pc_) & 0x03FFFFFC));
	here(big);
	rlwinm(3, 7, 0, 12, 31);
	w(DAB(31, 3, 3, 8, 444));
	w(DI(11, 0, 3, 0));
	const u32 isnan = bc(0x40820000);
	w(DI(11, 0, 7, 0));
	const u32 inf = bc(0x40800000);
	nan(18);
	here(inf);
	done(18);
	here(isnan);
	w(DI(25, 7, 7, 8));
	done(17);
	return all;
}
static void put_cpy()
{
	w(DAB(31, 3, 10, 3, 444));
	w(DI(10, 0, 5, 15));
	const u32 a = bc(0x40810000);
	w(DAB(31, 4, 0, 3, 444));
	w(DI(28, 0, 0, 3));
	const u32 b = bc(0x40820000);
	w(DAB(31, 3, 8, 3, 444));
	u32 top = pc_;
	for (u32 k = 0; k < 16; k += 8)
	{
		w(DI(32, 6, 4, k));
		w(DI(32, 7, 4, k + 4));
		w(DI(36, 6, 8, k));
		w(DI(36, 7, 8, k + 4));
	}
	w(DI(14, 4, 4, 16));
	w(DI(14, 8, 8, 16));
	w(DI(14, 5, 5, -16));
	w(DI(10, 0, 5, 15));
	w(0x41810000 | ((top - pc_) & 0xFFFC));
	w(DI(10, 0, 5, 3));
	const u32 c = bc(0x40810000);
	top = pc_;
	w(DI(32, 6, 4, 0));
	w(DI(14, 4, 4, 4));
	w(DI(36, 6, 8, 0));
	w(DI(14, 8, 8, 4));
	w(DI(14, 5, 5, -4));
	w(DI(10, 0, 5, 3));
	w(0x41810000 | ((top - pc_) & 0xFFFC));
	here(c);
	w(DAB(31, 8, 10, 8, 444));
	here(a);
	here(b);
	w(DI(11, 0, 5, 0));
	w(DI(14, 5, 5, -1));
	w(0x4D820020);
	top = pc_;
	w(DI(34, 6, 4, 0));
	w(DI(14, 4, 4, 1));
	w(DI(38, 6, 10, 0));
	w(DI(14, 10, 10, 1));
	w(DI(11, 0, 5, 0));
	w(DI(14, 5, 5, -1));
	w(0x40820000 | ((top - pc_) & 0xFFFC));
	w(BLR);
}
static void put_set()
{
	w(DAB(31, 3, 10, 3, 444));
	w(DI(10, 0, 5, 3));
	const u32 a = bc(0x40810000);
	w(DI(28, 3, 0, 3));
	const u32 b = bc(0x40820000);
	w(DAB(31, 3, 8, 3, 444));
	rlwinm(6, 4, 0, 24, 31);
	rlwinm(7, 6, 8, 0, 23);
	w(DAB(31, 6, 6, 7, 444));
	rlwinm(7, 6, 16, 0, 15);
	w(DAB(31, 6, 6, 7, 444));
	w(DI(10, 0, 5, 15));
	const u32 c = bc(0x40810000);
	u32 top = pc_;
	for (u32 k = 0; k < 16; k += 4)
		w(DI(36, 6, 8, k));
	w(DI(14, 8, 8, 16));
	w(DI(14, 5, 5, -16));
	w(DI(10, 0, 5, 15));
	w(0x41810000 | ((top - pc_) & 0xFFFC));
	const u32 d = bc(0x48000000);
	top = pc_;
	w(DI(36, 6, 8, 0));
	w(DI(14, 8, 8, 4));
	w(DI(14, 5, 5, -4));
	here(c);
	here(d);
	w(DI(10, 0, 5, 3));
	w(0x41810000 | ((top - pc_) & 0xFFFC));
	w(DAB(31, 8, 10, 8, 444));
	here(a);
	here(b);
	w(DI(11, 0, 5, 0));
	w(DI(14, 5, 5, -1));
	w(0x4D820020);
	top = pc_;
	w(DI(38, 4, 10, 0));
	w(DI(14, 10, 10, 1));
	w(DI(11, 0, 5, 0));
	w(DI(14, 5, 5, -1));
	w(0x40820000 | ((top - pc_) & 0xFFFC));
	w(BLR);
}
void hle_put(u32 pc, hle_fns& h)
{
	pc_ = h.sqrt = pc;
	h.cyc = put_sqrt();
	h.memcpy = pc_;
	put_cpy();
	h.memset = pc_;
	put_set();
	h.end = pc_;
}
void hle_lines(const hle_fns& h, char* b, u32 cap)
{
	snprintf(b, cap, "fn %08X hle sqrt cycles=%u\nfn %08X hle memcpy\nfn %08X hle memset\n", h.sqrt, h.cyc, h.memcpy, h.memset);
}

//---- by hand ----
#define P_FNS 0x80004000u
#define P_CODE 0x80006000u
#define P_STOP 0x80003F00u
#define P_SP 0x80400000u
#define P_BUF 0x80410000u
static u64 rnd64()
{
	static u64 s = 0x9E3779B97F4A7C15ull;
	s ^= s << 13;
	s ^= s >> 7;
	s ^= s << 17;
	return s;
}
//the guest's code , by the interpreter . insns
static u32 guest(u32 pc)
{
	gc_context* c = gc_ctx();
	c->gpr[1] = P_SP;
	c->spr_lr = P_STOP;
	c->pc = c->npc = pc;
	const u64 t = c->scyc;
	while (c->pc != P_STOP)
		irint_interp_blk();
	return (u32)(c->scyc - t);
}
static u64 root(f64 x)
{
	u64 v;
	x = sqrt(x);
	memcpy(&v, &x, 8);
	return v;
}
static void t_sqrt(const hle_fns& h)
{
	static const u64 sp[] = { 0, 1ull << 63, 0x7FF0000000000000, 0xFFF0000000000000, 0x7FF8000000000000, 0xFFF8000000000001, 0x7FF0000000000001, 0xFFF4000000000000, 0x3FF0000000000000, 0xBFF0000000000000, 0x4000000000000000, 0x4010000000000000, 0x3FEFFFFFFFFFFFFF, 0x3FFFFFFFFFFFFFFF, 0x7FEFFFFFFFFFFFFF, 0x0010000000000000, 0x001FFFFFFFFFFFFF, 1, 0x000FFFFFFFFFFFFF, 0x8000000000000001 };
	const u32 ns = sizeof(sp) / sizeof(sp[0]);
	u32 bad = 0;
	for (u32 i = 0; i < 200000; i++)
	{
		const u64 x = i < ns ? sp[i] : rnd64();
		f64 d;
		memcpy(&d, &x, 8);
		u64 r = 0;
		ev_fsqrt(&r, &x, 0);
		//(a nan : its own , quiet . less than 0 : the ppc's)
		const u64 want = d != d ? x | 1ull << 51 : d < 0 ? 0x7FF8000000000000ull
		                                                 : root(d);
		if (r != want && bad++ < 3)
			printf("  sqrt %llX : %llX , not %llX\n", (unsigned long long)x, (unsigned long long)r, (unsigned long long)want);
		if (i % 100 >= 5 && i >= ns)
			continue;
		//the guest's
		memcpy(&gc_ctx()->fpr[1].ps0, &x, 8);
		const u32 n = guest(h.sqrt);
		u64 g;
		memcpy(&g, &gc_ctx()->fpr[1].ps0, 8);
		CHECK(n == h.cyc && g == want);
	}
	CHECK(!bad);
}
static void t_mem(const hle_fns& h)
{
	static u8 a[0x400], b[0x400];
	gc_context* c = gc_ctx();
	u32 did = 0;
	for (u32 i = 0; i < 4000; i++)
	{
		const bool cpy = i & 1;
		const u32 n = i % 7 ? (u32)rnd64() % 40 : (u32)rnd64() % 300, d = P_BUF + (u32)rnd64() % 0x200, s = P_BUF + (u32)rnd64() % 0x200, v = (u32)rnd64();
		const bool lap = cpy && n && d < s + n && s < d + n;
		for (u32 k = 0; k < sizeof(a); k += 4)
			g_w32((P_BUF & 0x01FFFFFF) + k, (u32)rnd64());
		memcpy(a, gptr(P_BUF & 0x01FFFFFF, sizeof(a)), sizeof(a));
		const u64 x[3] = { d, cpy ? s : v, n };
		u64 r = 0;
		(cpy ? ev_hcpy : ev_hset)(&r, x, 0);
		memcpy(b, gptr(P_BUF & 0x01FFFFFF, sizeof(b)), sizeof(b));
		CHECK((r == 0) == lap);
		if (lap)
		{
			CHECK(!memcmp(a, b, sizeof(a)));
			continue;
		}
		did++;
		memcpy(gptr(P_BUF & 0x01FFFFFF, sizeof(a)), a, sizeof(a));
		for (u32 k = 0; k < 3; k++)
			c->gpr[3 + k] = (u32)x[k];
		CHECK(guest(cpy ? h.memcpy : h.memset) == r && c->gpr[3] == d);
		CHECK(!memcmp(gptr(P_BUF & 0x01FFFFFF, sizeof(b)), b, sizeof(b)));
	}
	CHECK(did > 2000);
	//what isn't done : the pipe , mmio , the locked cache , the efb , the end of ram , too long
	static const u32 no[][3] = { { 0xCC008000, P_BUF, 32 }, { P_BUF, 0xCC003000, 4 }, { 0xE0000000, P_BUF, 32 }, { P_BUF, 0xE0000000, 32 }, { 0xC8000000, P_BUF, 32 }, { 0x81800000 - 16, P_BUF, 32 }, { P_BUF, 0x81800000 - 4, 5 }, { P_BUF, P_BUF + 0x10000, 0x8000 }, { P_BUF, P_BUF + 0x10000, 0xFFFFFFFF }, { P_BUF, 0x7FFFFFFF, 4 } };
	for (u32 i = 0; i < sizeof(no) / sizeof(no[0]); i++)
	{
		const u64 x[3] = { no[i][0], no[i][1], no[i][2] };
		u64 r = 1;
		ev_hcpy(&r, x, 0);
		CHECK(!r);
		if (no[i][0] == P_BUF && no[i][2] < 0x8000)
			continue;
		r = 1;
		ev_hset(&r, x, 0);
		CHECK(!r);
	}
}

static nir_arena* ar;
static char err[512];
struct one
{
	aot_config c;
	aot_prog p;
	bool ok;
};
//the program at P_CODE (its entry) .. pc_ and the functions , w/ these lines
static void open(one& o, const hle_fns& h, const char* lines)
{
	aot_config_init(o.c);
	o.ok = aot_config_parse(o.c, lines, err, sizeof(err));
	CHECK(o.ok);
	aot_prog_init(o.p, &o.c);
	const u32 at[2][2] = { { P_FNS, h.end }, { P_CODE, pc_ } };
	for (u32 i = 0; i < 2; i++)
	{
		aot_sect& s = av_add(o.p.sect);
		s.addr = at[i][0];
		s.size = at[i][1] - at[i][0];
		s.kind = AX_TEXT;
	}
	o.p.entry = P_CODE;
	o.p.mtag = gc_ctx()->mtag & ~MT_QID;
	o.p.want = ss_none();
	ss_word(&o.p.want, "r1-r2", 5);
	ss_word(&o.p.want, "r13-r31", 7);
	aot_find(o.p);
	aot_graph(o.p);
	aot_prove(o.p);
}
static void shut(one& o)
{
	aot_prog_free(o.p);
	aot_config_free(o.c);
}
static u32 sites(const one& o, u8 k)
{
	u32 n = 0;
	for (u32 i = 0; i < o.p.fn[aot_fn_at(o.p, P_CODE)].ns; i++)
		n += o.p.site[o.p.fn[aot_fn_at(o.p, P_CODE)].s0 + i].hle == k;
	return n;
}
//the entry's ir : how many of an op
static u32 ops(const one& o, u32 op, u32 aux = 0)
{
	nfn f;
	f.ar = ar;
	CHECK(aot_ir(f, o.p, aot_fn_at(o.p, P_CODE), 0, AIR_AFTER, err, sizeof(err)));
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == op && (!aux || f.aux[f.seq[i]] == aux);
	return n;
}
static u32 bl(u32 to)
{
	return 0x48000001 | ((to - pc_) & 0x03FFFFFC);
}
//f1 = sqrt(mem) , mem = f1 , after it `more`
static void prog(const hle_fns& h, u32 more)
{
	pc_ = P_CODE;
	w(0x7C0802A6);
	w(DI(37, 1, 1, -16));
	w(DI(36, 0, 1, 20));
	w(DI(15, 31, 0, P_BUF >> 16));
	w(DI(50, 1, 31, 0));
	w(bl(h.sqrt));
	w(DI(54, 1, 31, 8));
	if (more)
	{
		w(more);
		if (more >> 26 == 31 && (more >> 21 & 31) == 5)
			w(DI(36, 5, 31, 20));//(.. and somebody wants what it makes)
	}
	w(DI(32, 0, 1, 20));
	w(DI(14, 1, 1, 16));
	w(0x7C0803A6);
	w(BLR);
}
static void t_sites(const hle_fns& h)
{
	char l[256];
	hle_lines(h, l, sizeof(l));
	one o;
	//nobody reads what it leaves : done , no call
	prog(h, 0);
	open(o, h, l);
	CHECK(sites(o, AHS_ON) == 1 && !sites(o, AHS_NO) && ops(o, OP_fsqrt) == 1 && ops(o, OP_gcyc) == 1 && !ops(o, OP_call));
	const aot_fn& e = o.p.fn[aot_fn_at(o.p, P_CODE)];
	CHECK((e.sum.assumed | aot_ir_assumed(o.p, aot_fn_at(o.p, P_CODE))) & AA_CONFIG);
	CHECK(!(e.fa.mwr & 1u << AMC_UNK) && !ss_has(e.fa.chg, s_gpr(12)));
	//its record : the table's , and it comes back (what is read after it is live before)
	for (u32 i = 0; i < e.ns; i++)
	{
		aot_env v = { &o.p, aot_fn_at(o.p, P_CODE), 0, AIR_AFTER, 0 };
		const aot_site& t = o.p.site[e.s0 + i];
		ir_eff x;
		memset(&x, 0, sizeof(x));
		x.fl = EF_UNK;
		CHECK(t.hle == AHS_ON && aot_eff(&v, t.kind, t.pc, h.sqrt, &x) && !x.fl && ss_has(x.in, S_PS0 + 1) && ss_has(x.def, S_PS0 + 1) && !ss_has(x.out, s_gpr(11)));
	}
	shut(o);
	//what the line's for , w/o the pass , w/o the line
	static const struct
	{
		const char *a, *b;
	} off[] = { { "nopass hle\n", 0 }, { 0, "" } };
	for (u32 i = 0; i < 2; i++)
	{
		char t[320];
		snprintf(t, sizeof(t), "%s%s", off[i].b ? off[i].b : l, off[i].a ? off[i].a : "");
		open(o, h, t);
		CHECK(!sites(o, AHS_ON) && !sites(o, AHS_NO) && !ops(o, OP_fsqrt) && ops(o, OP_call, h.sqrt) == 1);
		shut(o);
	}
	//r11 , cr6 , ca , read after it : the call stays , and is named . f1's other lane it leaves alone , r14 too
	static const struct
	{
		u32 w;
		const char* s;
	} rd[] = { { DI(36, 11, 31, 16), "r11" }, { 0x7C000026 | 5 << 21, "cr6" }, { DAB(31, 5, 5, 0, 202), "ca" }, { DAB(63, 2, 0, 1, 72), 0 }, { DI(36, 14, 31, 16), 0 } };
	for (u32 i = 0; i < sizeof(rd) / sizeof(rd[0]); i++)
	{
		prog(h, rd[i].w);
		open(o, h, l);
		CHECK(sites(o, AHS_ON) == !rd[i].s && sites(o, AHS_NO) == !!rd[i].s && ops(o, OP_fsqrt) == !rd[i].s && ops(o, OP_call) == !!rd[i].s);
		sset s = ss_none();
		if (rd[i].s && o.p.hno.n)
		{
			ss_word(&s, rd[i].s, (u32)strlen(rd[i].s));
			ss_andn(s, o.p.hno[0].s);
		}
		CHECK(!ss_any(s) && o.p.hno.n == !!rd[i].s);
		shut(o);
	}
	//who called reads everything : the line says it doesn't (hle_abi) , a strict one and noassume don't . what the function itself
	//reads stays
	for (u32 i = 0; i < 6; i++)
	{
		prog(h, i & 1 ? DI(36, 11, 31, 16) : 0);
		char t[320];
		snprintf(t, sizeof(t), "%s%s", l, i >> 1 == 1 ? "noassume hle_abi\n" : "");
		if (i >> 1 == 2)
			snprintf(t, sizeof(t), "fn %08X hle sqrt strict\n", h.sqrt);
		open(o, h, t);
		o.p.want = ss_all();
		aot_prove(o.p);
		CHECK(sites(o, AHS_ON) == !i);
		CHECK(!(o.p.fn[aot_fn_at(o.p, P_CODE)].sum.assumed & AA_HLE_ABI) == !!i);
		shut(o);
	}
	//other modes : the function's own code
	prog(h, 0);
	open(o, h, l);
	const bool fast = jit_fp_fast;
	jit_fp_fast = false;
	aot_prove(o.p);
	CHECK(!sites(o, AHS_ON));
	jit_fp_fast = fast;
	o.p.mtag &= ~(u32)MT_FPX0;
	aot_prove(o.p);
	CHECK(!sites(o, AHS_ON));
	o.p.mtag |= MT_FPX0;
	aot_prove(o.p);
	CHECK(sites(o, AHS_ON) == 1);
	shut(o);
	//the crc , right and wrong
	const u32 n = h.memcpy - h.sqrt;
	u32 crc = 0;
	for (u32 i = 0; i < n; i++)
	{
		const u8 b = g_r8((h.sqrt & 0x01FFFFFF) + i);
		crc = vo_crc32(crc, &b, 1);
	}
	for (u32 i = 0; i < 2; i++)
	{
		char t[128];
		snprintf(t, sizeof(t), "fn %08X hle sqrt crc=%X len=%u\n", h.sqrt, crc ^ i, n);
		open(o, h, t);
		CHECK(sites(o, AHS_ON) == !i && o.p.cfg_bad == (i != 0));
		shut(o);
	}
	//lines that are none
	static const char* const bad[] = { "fn 80004000 hle", "fn 80004000 hle sqrtx", "fn 80004000 hle sqrt cycles=0", "fn 80004000 hle sqrt cycles=65536", "fn 80004000 hle sqrt crc=12", "fn 80004000 hle sqrt len=12", "fn 80004000 hle sqrt fast" };
	for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
	{
		aot_config c;
		aot_config_init(c);
		CHECK(!aot_config_parse(c, bad[i], err, sizeof(err)));
		aot_config_free(c);
	}
}

//entered again in a loop behind it : r30 = r11 + 8 is no more , the interpreter's r11 is what the function left
static void t_entry(const hle_fns& h)
{
	char l[256];
	hle_lines(h, l, sizeof(l));
	//(the board's code : no C in a store)
	const bool board = jit_board;
	const u8 fm = rt_fm_on;
	jit_board = true;
	rt_fm_on = 1;
	for (u32 k = 0; k < 2; k++)
	{
		pc_ = P_CODE;
		w(0x7C0802A6);
		w(DI(37, 1, 1, -16));
		w(DI(36, 0, 1, 20));
		w(DI(15, 31, 0, P_BUF >> 16));
		w(DI(14, 30, 11, 8));
		w(DI(14, 29, 0, 4));
		w(DI(50, 1, 31, 0));
		w(k ? 0x60000000 : bl(h.sqrt));
		w(DI(54, 1, 31, 8));
		const u32 head = pc_;
		w(DI(13, 29, 29, -1));//addic.
		w(0x4082FFFC);//bne
		w(DI(36, 30, 31, 16));
		w(DI(32, 0, 1, 20));
		w(DI(14, 1, 1, 16));
		w(0x7C0803A6);
		w(BLR);
		one o;
		open(o, h, l);
		CHECK(sites(o, AHS_ON) == !k);
		nfn f;
		f.ar = ar;
		static u8 buf[1 << 16];
		an_mod m;
		an_init(m, buf, sizeof(buf), 0);
		CHECK(aot_ir(f, o.p, aot_fn_at(o.p, P_CODE), 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0) && an_add(m, f, 0));
		u32 n = 0, r11 = 0, r30 = 0;
		for (u32 i = 0; i < m.res.n; i++)
		{
			const an_res& r = m.res[i];
			if (r.gpc != head)
				continue;
			n++;
			for (u32 j = 0; j < r.nx; j++)
			{
				const an_exp& e = m.x[r.x0 + j];
				r11 += e.op == ANX_SLOT && e.s == s_gpr(11);
				r30 += e.op == ANX_SLOT && e.s == s_gpr(30);
			}
		}
		//(r30 is r11 + 8 , behind the call r11 is something else)
		CHECK(n && (k ? r11 || r30 : r30 && !r11));
		an_free(m);
		shut(o);
	}
	jit_board = board;
	rt_fm_on = fm;
}

static int t_aot_hle()
{
	fails = 0;
	const gc_context keep = *gc_ctx();
	const bool fast = jit_fp_fast;
	jit_fp_fast = true;
	gc_ctx()->fpscr = 0;
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->snext = 1ull << 60;
	fesetround(FE_TONEAREST);//(the last fpscr of who ran before)
	mtag_update();
	ar = nir_arena_new();
	hle_fns h;
	hle_put(P_FNS, h);
	CHECK(irint_cache_init());
	irint_cache_drop();//(other tests' code there)
	t_sqrt(h);
	t_mem(h);
	t_sites(h);
	t_entry(h);
	nir_arena_free(ar);
	jit_fp_fast = fast;
	*gc_ctx() = keep;
	mtag_update();
	return fails;
}
UNIT_TEST(aot_hle, t_aot_hle);
#endif
