//floats that aren't all the guest's (gc/aot/aot_fp.cpp) : fctiw(z)'s integer alone , roots by frsqrte and its steps , products and sums
//of singles in one insn . small functions by hand , over the whole range and the edges , against the interpreter (the exact tier) and
//the c library : by the ir's rules , on arm by their code . what may be another than the exact tier's and how far is said where it is
//asked for
#include "unit.h"
#if NGC_AOT
#include "jit_fuzz.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/rt.h"
#include "gc/jit/a32_emit.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_conv.h"
#include <math.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)
#define DAB(po, d, a, b, xo) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define AC(po, d, a, c, b, xo) (DAB(po, d, a, b, xo) | (u32)(c) << 6)
#define BLR 0x4E800020u
#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u
#define P_NUM 0x80200000u//the program's numbers
#define P_IN 0x80300000u
#define P_OUT 0x80310000u
#define P_STACK 0x80340000u
//numbers
#define N_HALF 0
#define N_THREE 8
#define N_SHALF 16
#define N_STHREE 20
#define N_BAD 24
#define N_15 32
#define N_SIZE 40

static nir_arena *ar, *ar2;
static irx* X;
static char err[512], fin[1 << 20];
static u32 used_;

static u32 ubits(f32 v)
{
	u32 u;
	memcpy(&u, &v, 4);
	return u;
}
static f32 sbits(u32 u)
{
	f32 v;
	memcpy(&v, &u, 4);
	return v;
}
static u64 dbits(f64 v)
{
	u64 u;
	memcpy(&u, &v, 8);
	return u;
}
static void w64(u32 a, u64 v)
{
	g_w32(a & 0x01FFFFFF, (u32)(v >> 32));
	g_w32((a + 4) & 0x01FFFFFF, (u32)v);
}
static u32 r32(u32 a)
{
	return g_r32(a & 0x01FFFFFF);
}
static f64 r64(u32 a)
{
	const u64 u = (u64)r32(a) << 32 | r32(a + 4);
	f64 v;
	memcpy(&v, &u, 8);
	return v;
}

//---- a leaf at P_CODE : r3 in , r4 out , r5 the numbers ----
struct prog_s
{
	aot_config c;
	aot_prog p;
	nfn f;
	bool ok;
};
static prog_s G;
#if NGC_JIT_HOST && NGC_JIT_A32
static void ret_out(nfn& f)
{
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			if (f.n[id].op != OP_ret)
			{
				nb_keep(f, (u16)id);
				continue;
			}
			const u16 lr = nb_add(f, OP_ld_slot, T_I32, mk_slot(S_LR), 0, 0, 0, f.gidx[id]);
			nb_add(f, OP_exit_ind, T_NONE, mk_val(lr, 0), mk_imm(EK_RET), 0, 0, f.gidx[id]);
		}
	}
	nb_end(f);
	cfg_build(f);
}
//(passes whose rows only the aot's own code has , an_add)
static u64 nat_;
static bool native(nfn& f)
{
	static rt_bld b;
	rt_flush();
	hint_clear();
	f.mtag = gc_ctx()->mtag;
	if (!rt_begin(b, f, 0))
		return false;
	b.rgn = 1;
	if (!a32_emit(f, b))
	{
		printf("  emit : %s\n", nir_fail_msg(f));
		rt_abort(b);
		return false;
	}
	return rt_end(b);
}
#endif
static void shut()
{
	aot_prog_free(G.p);
	aot_config_free(G.c);
}
//made , its code's rows in fin . what runs : its ir , on arm the code
static bool make(const u32* code, u32 n, const char* lines)
{
	for (u32 i = 0; i < n; i++)
		g_w32((P_CODE & 0x01FFFFFF) + 4 * i, code[i]);
	w64(P_NUM + N_HALF, dbits(.5));
	w64(P_NUM + N_THREE, dbits(3));
	g_w32((P_NUM + N_SHALF) & 0x01FFFFFF, ubits(.5f));
	g_w32((P_NUM + N_STHREE) & 0x01FFFFFF, ubits(3));
	w64(P_NUM + N_BAD, dbits(2.9));
	w64(P_NUM + N_15, dbits(1.5));
	aot_config_init(G.c);
	CHECK(aot_config_parse(G.c, lines, err, sizeof(err)));
	aot_prog_init(G.p, &G.c);
	G.p.gqr_boot = 1;
	for (u32 i = 0; i < 2; i++)
	{
		aot_sect& s = av_add(G.p.sect);
		s.addr = i ? P_NUM : P_CODE;
		s.size = i ? N_SIZE : 4 * n;
		s.kind = i ? AX_DATA : AX_TEXT;
	}
	G.p.entry = P_CODE;
	G.p.mtag = gc_ctx()->mtag & ~MT_QID;
	G.p.want = ss_none();
	ss_word(&G.p.want, "r1-r2", 5);
	ss_word(&G.p.want, "r13-r31", 7);
	ss_word(&G.p.want, "f14-f31", 7);
	aot_find(G.p);
	aot_graph(G.p);
	aot_prove(G.p);
	memset(fp_n, 0, sizeof(fp_n));
	G.f.ar = ar;
	const u32 i = aot_fn_at(G.p, P_CODE);
	//(the whole way , the finished code looked at)
	bool ok = aot_ir(G.f, G.p, i, 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(G.f, err, sizeof(err), aot_cur.nopass);
	used_ = aot_cur.assumed;
	if (ok)
	{
		static u8 buf[1 << 16];
		an_mod m;
		nir_print(G.f, fin, sizeof(fin));
		an_init(m, buf, sizeof(buf), 0);
		ok = an_add(m, G.f, 0);
		an_free(m);
		if (!ok)
			snprintf(err, sizeof(err), "%s", nir_fail_msg(G.f));
	}
	ok = ok && aot_ir(G.f, G.p, i, 0, AIR_AFTER, err, sizeof(err));
#if NGC_JIT_HOST && NGC_JIT_A32
	if (ok)
		ret_out(G.f);
	ok = ok && aot_ir_final(G.f, err, sizeof(err), aot_cur.nopass | ANP_FRAME | ANP_CONV | ANP_FCONV | ANP_HSAVES | ANP_CHARGE | nat_) && native(G.f);
#else
	const bool ft = !(aot_cur.nopass & ANP_FTEMP);
	const jit_pass* const po[] = { &P_conv, &P_promote, &P_dce, &P_fp, &P_dce, ft ? &P_ftemp : &P_dce, &P_dce, &P_root, &P_dce, &P_sink, &P_dce, &P_fuse, &P_dce };
	const jit_profile pr = { "aot_fp", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, po, (u8)((aot_cur.nopass & ANP_FUSE) ? 11 : 13), true, true };
	ok = ok && pm_run(G.f, pr, err, sizeof(err));
#endif
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	G.ok = ok;
	return ok;
}
#define MAKE(code, lines) make(code, sizeof(code) / 4, lines)
static void start()
{
	gc_context* c = gc_ctx();
	c->gpr[3] = P_IN;
	c->gpr[4] = P_OUT;
	c->gpr[1] = P_STACK;
	slot_st(S_LR, P_STOP);
	c->pc = c->npc = P_CODE;
	c->scyc = 1000;
	c->snext = 1ull << 60;
}
static void run(bool exact)
{
	start();
	if (exact || !G.ok)
	{
		while (gc_ctx()->pc != P_STOP)
			irint_interp_blk();
		return;
	}
#if NGC_JIT_HOST && NGC_JIT_A32
	u32 ek;
	const u32 r = rt_run(&ek);
	CHECK(gc_ctx()->pc == P_STOP || r != RT_MISS);
#else
	CHECK(irint_run(*X, G.f) == EK_RET);
#endif
	gc_ctx()->npc = gc_ctx()->pc;
}
static bool has(const char* s)
{
	return strstr(fin, s) != 0;
}

//---- fctiw ----
static const f64 kEdge[] = { 0., -0., .25, -.25, .5, -.5, .75, 1, -1, 1.5, -1.5, 2.5, -2.5, 3.5, 8388607.5, -8388607.5, 16777216., 2147483520., 2147483646.5, 2147483647., 2147483647.5, 2147483648., 4294967296., -2147483520., -2147483647.5, -2147483648., -2147483649., -4294967296., 1e30, -1e30, 1e300, -1e300, INFINITY, -INFINITY, 1e-40, -1e-40, 1e-310 };
#define NEDGE (sizeof(kEdge) / sizeof(kEdge[0]))
//n at once , so that some are in registers that have no halves . the integers alone : the word above them may be anything
static void t_fctiw()
{
	static const u32 kn = 20;
	for (u32 v = 0; v < 8; v++)
	{
		const bool dbl = v & 1, z = v & 2, off = v & 4;
		u32 code[3 * 20 + 1], n = 0;
		for (u32 i = 0; i < kn; i++)
			code[n++] = DI(dbl ? 50 : 48, i, 3, 8 * i);
		for (u32 i = 0; i < kn; i++)
			code[n++] = DAB(63, i, 0, i, z ? 15 : 14);
		for (u32 i = 0; i < kn; i++)
			code[n++] = DI(54, i, 4, 8 * i);
		code[n++] = BLR;
		if (!make(code, n, off ? "nopass fctiw\n" : ""))
			return shut();
		const char* const row = dbl ? "a32_ffctiw" : "a32_fsctiw";
		CHECK(has(row) && fp_n[0] == (off ? 0 : 2 * kn) && !(used_ & AA_FCTIW_LOW) == off);
		for (u32 k = 0; k < 4000; k++)
		{
			f64 in[kn];
			for (u32 i = 0; i < kn; i++)
			{
				const u32 r = fz_rnd(), e = k * kn + i;
				if (e < NEDGE)
					in[i] = dbl ? kEdge[e] : (f32)kEdge[e];
				else if (r % 4 == 0)
					in[i] = sbits(fz_rnd());
				else
					in[i] = ldexp((f64)(s32)fz_rnd(), -(s32)(r % 40)), in[i] = dbl ? in[i] : (f32)in[i];
				if (dbl)
					w64(P_IN + 8 * i, dbits(in[i]));
				else
					g_w32((P_IN + 8 * i) & 0x01FFFFFF, ubits((f32)in[i]));
			}
			u32 a[kn];
			run(true);
			for (u32 i = 0; i < kn; i++)
				a[i] = r32(P_OUT + 8 * i + 4);
			run(false);
			for (u32 i = 0; i < kn; i++)
			{
				//(a nan is 0 in both quicker tiers , 80000000 by the console)
				const u32 want = in[i] != in[i] ? 0 : a[i], is = r32(P_OUT + 8 * i + 4);
				if (want != is)
				{
					CHECK(!"another integer");
					printf("  way %u : %.17g is %08X , not %08X\n", v, in[i], is, want);
					return shut();
				}
			}
		}
		shut();
	}
}

//---- roots ----
#define LFS(d, a, i) DI(48, d, a, i)
#define LFD(d, a, i) DI(50, d, a, i)
#define STFS(d, a, i) DI(52, d, a, i)
#define STFD(d, a, i) DI(54, d, a, i)
#define NUMS DI(15, 5, 0, P_NUM >> 16)//lis r5
#define FRSQRTE(d, b) DAB(63, d, 0, b, 26)
//f4 = a step from f4 : by f3 .5 , f2 3 , x f1
#define STEP AC(63, 5, 4, 4, 0, 25), AC(63, 6, 3, 4, 0, 25), AC(63, 5, 1, 5, 0, 25), DAB(63, 5, 2, 5, 20), AC(63, 4, 6, 5, 0, 25)
static u32 ulps(f32 a, f32 b)
{
	const u32 x = ubits(a), y = ubits(b);
	return a != a && b != b ? 0 : a != a || b != b || (x ^ y) >> 31 ? 0xFFFFFFFF
	                              : x > y                           ? x - y
	                                                                : y - x;
}
static const f32 kRoot[] = { 1, 2, 3, 4, .25f, 1.17549435e-38f, 3.40282347e38f, 1e-38f, 1e-44f, 1.4e-45f, 1e38f, 6.1e37f, .99999994f, 1.0000001f };
//x in the whole range of the singles : everything from the smallest denormal to the largest
static f32 any_x(u32 k)
{
	return k < sizeof(kRoot) / sizeof(kRoot[0]) ? kRoot[k] : sbits(fz_rnd() % 0x7F800000);
}
//out[0] = sqrt x , out[4] the 1 / sqrt x (has : it stores that) . us : ulps from the nearest at most , ue : from the exact tier's
static void over(bool root, bool rcp, u32 us, u32 ur, u32 ue, const char* what)
{
	u32 ms = 0, mr = 0, me = 0;
	for (u32 k = 0; k < 40000; k++)
	{
		const f32 x = any_x(k);
		g_w32(P_IN & 0x01FFFFFF, ubits(x));
		run(false);
		const f32 s = sbits(r32(P_OUT)), r = sbits(r32(P_OUT + 4));
		ms = std::max(ms, root ? ulps(s, (f32)sqrt((f64)x)) : 0u);
		mr = std::max(mr, rcp ? ulps(r, (f32)(1 / sqrt((f64)x))) : 0u);
		if (k < 10000 && x > 1e-36f && x < 1e36f)
		{
			run(true);
			me = std::max(me, std::max(root ? ulps(s, sbits(r32(P_OUT))) : 0u, rcp ? ulps(r, sbits(r32(P_OUT + 4))) : 0u));
		}
	}
	CHECK(ms <= us && mr <= ur && me <= ue);
	printf("  aot_fp : %s : ulps from the nearest root %u , 1 / root %u , from the exact tier's %u\n", what, ms, mr, me);
}
static void edges(f32 zero, f32 inf)
{
	const f32 in[] = { 0, -0.f, INFINITY, -INFINITY, -1, -1e-44f, NAN }, out[] = { zero, zero, inf, NAN, NAN, NAN, NAN };
	for (u32 i = 0; i < 7; i++)
	{
		g_w32(P_IN & 0x01FFFFFF, ubits(in[i]));
		run(false);
		const f32 s = sbits(r32(P_OUT));
		CHECK((s == out[i] || (s != s && out[i] != out[i])) || printf("  %g gives %g\n", in[i], s) < 0);
	}
}
static void t_root()
{
	//sqrtf as compilers have it inline
	static const u32 sq[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1), STEP, STEP, STEP, AC(63, 1, 1, 4, 0, 25), DAB(63, 1, 0, 1, 12), STFS(1, 4, 0), BLR };
	if (MAKE(sq, ""))
	{
		CHECK(fp_n[1] && fp_n[2] && has("a32_fsrc") && has("aux=0x5") && !has("a32_ff2") && !has("a32_fd3") && (used_ & AA_ROOT_CONSTS));
		over(true, false, 0, 0, 1, "sqrtf");
		//(the steps make nans of 0 and inf , the code around them keeps those away)
		edges(0, INFINITY);
	}
	shut();
	//.. and 1 / sqrt x is wanted besides
	static const u32 both[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1), STEP, STEP, AC(59, 1, 1, 4, 0, 25), DAB(63, 4, 0, 4, 12), STFS(1, 4, 0), STFS(4, 4, 4), BLR };
	if (MAKE(both, ""))
	{
		CHECK(fp_n[1] && has("a32_fsrc") && !has("a32_ff2"));
		over(true, true, 2, 1, 2, "sqrtf and 1 / it");
	}
	shut();
	//k * y of the last step is read later : a single's too , the root is right
	static const u32 kept[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1), STEP, STEP, STEP, AC(63, 1, 1, 4, 0, 25), DAB(63, 1, 0, 1, 12), STFS(1, 4, 0), DAB(63, 6, 6, 6, 21), DAB(63, 6, 0, 6, 12), STFS(6, 4, 4), STFD(6, 4, 8), BLR };
	if (MAKE(kept, ""))
	{
		CHECK(fp_n[1] && has("a32_fsrc") && !has("a32_ff1") && !has("a32_fd3"));
		over(true, true, 2, 1, 2, "sqrtf , a step's half kept");
	}
	shut();
	//one step in singles , times .5 first , c - x * (y * y) in one insn : a vector made one long
	static const u32 one[] = { NUMS, LFS(1, 3, 0), LFS(3, 5, N_SHALF), LFS(2, 5, N_STHREE), FRSQRTE(4, 1), AC(59, 5, 4, 4, 0, 25), AC(59, 6, 4, 3, 0, 25), AC(59, 5, 5, 1, 2, 30), AC(59, 4, 5, 6, 0, 25), STFS(4, 4, 4), BLR };
	if (MAKE(one, ""))
	{
		CHECK(fp_n[1] && has("a32_fsrc") && !has("a32_fs2") && !has("a32_fs3"));
		over(false, true, 0, 1, 4, "1 / sqrtf , a step");
	}
	shut();
	//1.5 - .5 * x * y * y
	static const u32 half[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_15), FRSQRTE(4, 1), AC(63, 7, 1, 3, 0, 25), AC(63, 5, 4, 4, 0, 25), AC(63, 5, 7, 5, 2, 30), AC(63, 4, 4, 5, 0, 25), AC(59, 1, 1, 4, 0, 25), STFS(1, 4, 0), BLR };
	if (MAKE(half, ""))
	{
		CHECK(fp_n[1] && fp_n[2] && !has("a32_ff2"));
		over(true, false, 0, 0, 2, "sqrtf , 1.5 - ..");
	}
	shut();
	//a double's : who reads it has all of a double
	static const u32 dbl[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1), STEP, STEP, STEP, STEP, AC(63, 1, 1, 4, 0, 25), STFD(1, 4, 0), STFD(4, 4, 8), BLR };
	if (MAKE(dbl, ""))
	{
		CHECK(fp_n[1] && has("a32_ff1") && !has("a32_fsrc"));
		for (u32 k = 0; k < 20000; k++)
		{
			const f64 x = any_x(k), s = sqrt(x);
			g_w32(P_IN & 0x01FFFFFF, ubits((f32)x));
			run(false);
			CHECK(fabs(r64(P_OUT) - s) <= s * 4e-16 && fabs(r64(P_OUT + 8) * s - 1) <= 4e-16);
			if (fails)
				break;
		}
	}
	shut();
	//a root of a root : what the second is of is a node the first one made
#define FRSP(d, b) DAB(63, d, 0, b, 12)
#define ROOT STEP, STEP, STEP, AC(63, 1, 1, 4, 0, 25), FRSP(1, 1)
#define RCP STEP, STEP, STEP, FRSP(1, 4)
#define OF_X NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1)
	static const u32 ss[] = { OF_X, ROOT, FRSQRTE(4, 1), ROOT, STFS(1, 4, 0), BLR }, rr[] = { OF_X, RCP, FRSQRTE(4, 1), RCP, STFS(1, 4, 0), BLR }, sr[] = { OF_X, RCP, FRSQRTE(4, 1), ROOT, STFS(1, 4, 0), BLR };
	static const struct
	{
		const u32* code;
		u32 n, times;
		const char* what;
	} two[] = { { ss, sizeof(ss) / 4, 2, "sqrtf of sqrtf" }, { rr, sizeof(rr) / 4, 0, "1 / sqrtf of 1 / sqrtf" }, { sr, sizeof(sr) / 4, 1, "sqrtf of 1 / sqrtf" } };
	for (const auto& t : two)
	{
		if (make(t.code, t.n, ""))
		{
			//(made twice)
			CHECK(fp_n[1] == 4 && fp_n[2] == 2 * t.times && has("a32_fsrc") && !has("a32_ff2"));
			u32 most = 0;
			for (u32 k = 0; k < 10000; k++)
			{
				const f32 x = any_x(k);
				if (x < 1e-36f || x > 1e36f)
					continue;
				g_w32(P_IN & 0x01FFFFFF, ubits(x));
				run(false);
				const f32 y = sbits(r32(P_OUT));
				run(true);
				most = std::max(most, ulps(y, sbits(r32(P_OUT))));
			}
			printf("  aot_fp : %s : %u roots , %u times x , ulps from the exact tier's %u\n", t.what, fp_n[1], fp_n[2], most);
			CHECK(most <= 2);
		}
		shut();
	}
	//what isn't one , or isn't to be : another number , one somebody writes , a step's own value read , the words it goes by
	static const u32 bad[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_BAD), FRSQRTE(4, 1), STEP, STEP, AC(63, 1, 1, 4, 0, 25), DAB(63, 1, 0, 1, 12), STFS(1, 4, 0), BLR };
	static const u32 wr[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1), STEP, STEP, AC(63, 1, 1, 4, 0, 25), DAB(63, 1, 0, 1, 12), STFS(1, 4, 0), STFD(1, 5, N_THREE), BLR };
	static const u32 mid[] = { NUMS, LFS(1, 3, 0), LFD(3, 5, N_HALF), LFD(2, 5, N_THREE), FRSQRTE(4, 1), STEP, STFD(5, 4, 8), STEP, AC(63, 1, 1, 4, 0, 25), DAB(63, 1, 0, 1, 12), STFS(1, 4, 0), BLR };
	CHECK(!MAKE(bad, "") || (!fp_n[1] && has("a32_ff2")));
	shut();
	CHECK(!MAKE(wr, "") || (!fp_n[1] && has("a32_ff2")));
	shut();
	CHECK(!MAKE(mid, "") || (!fp_n[1] && has("a32_ff2")));
	shut();
	CHECK(!MAKE(sq, "nopass root\n") || (!fp_n[1] && !fp_n[2] && has("a32_ff2")));
	shut();
	CHECK(!MAKE(sq, "noassume root_consts\n") || (!fp_n[1] && has("a32_ff2") && !(used_ & AA_ROOT_CONSTS)));
	shut();
	for (u32 t : { (u32)FP_SAFE, (u32)FP_EXACT })
	{
		jit_fp_set(t);
		CHECK(!MAKE(sq, "") || (!fp_n[1] && !fp_n[2] && !(used_ & AA_ROOT_CONSTS)));
		shut();
	}
	jit_fp_set(FP_FAST);
}

//---- a * b + c ---- bit for bit what two insns give (a nan is a nan)
static void t_fuse()
{
	//(chains : the sum is the next one's addend)
	static const u32 code[] = {
		LFS(1, 3, 0), LFS(2, 3, 4), LFS(3, 3, 8), LFS(4, 3, 12), LFS(5, 3, 16), LFS(6, 3, 20),
		AC(59, 7, 1, 2, 0, 25), DAB(59, 7, 7, 3, 21),//p + c
		AC(59, 8, 4, 5, 0, 25), DAB(59, 7, 7, 8, 20),//c - p
		AC(59, 9, 1, 5, 0, 25), DAB(59, 8, 9, 6, 20),//p - c
		AC(59, 9, 2, 4, 0, 25), DAB(59, 7, 7, 9, 21),
		STFS(7, 4, 0), STFS(8, 4, 4), BLR
	};
	for (u32 v = 0; v < 3; v++)
	{
		jit_fp_set(v == 2 ? FP_SAFE : FP_FAST);
		if (!MAKE(code, v == 1 ? "nopass fuse\n" : ""))
			return shut();
		CHECK(v ? !fp_n[3] && !has("a32_fs3") : fp_n[3] && has("a32_fs3"));
		if (!v)
			printf("  aot_fp : %u of 4 products in their sums\n", fp_n[3] / 2);
		for (u32 k = 0; k < 20000; k++)
		{
			f32 x[6];
			bool sm = false;
			for (u32 i = 0; i < 6; i++)
			{
				x[i] = k < 200 ? kRoot[fz_rnd() % 7] : k & 1 ? ldexpf((f32)(s32)fz_rnd(), (s32)(fz_rnd() % 60) - 60)
				                                             : sbits(fz_rnd());
				g_w32((P_IN + 4 * i) & 0x01FFFFFF, ubits(x[i]));
			}
			const volatile f32 p = x[0] * x[1], a = p + x[2], q = x[3] * x[4], b = a - q, r = x[1] * x[3], c = b + r, s = x[0] * x[4], d = s - x[5];
			for (const f32 y : { (f32)p, (f32)a, (f32)q, (f32)b, (f32)r, (f32)c, (f32)s, (f32)d })
				sm |= fabsf(y) < 1.2e-38f;
			run(false);
			const bool ok = !ulps(c, sbits(r32(P_OUT))) && !ulps(d, sbits(r32(P_OUT + 4)));
			CHECK(ok || sm);
			if (!ok && !sm)
				break;
		}
		shut();
	}
	jit_fp_set(FP_FAST);
}

//---- a half of a pair nobody reads ---- (aot_lanes.cpp)
static void t_lanes()
{
#define PSQ(po, d, a, w, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (w) << 15 | (i))
	//a row times a vector , one lane of it kept : rows as a matrix' , a second one through the other half
	static const u32 code[] = {
		PSQ(56, 1, 3, 0, 0), PSQ(56, 2, 3, 0, 8), PSQ(56, 3, 3, 1, 16), PSQ(56, 4, 3, 1, 20),
		DAB(4, 13, 1, 2, 560),//ps_merge01
		AC(4, 7, 13, 2, 0, 25),//ps_mul
		AC(4, 7, 4, 3, 7, 14),//ps_madds0
		AC(4, 8, 7, 2, 7, 10),//ps_sum0
		AC(4, 9, 8, 3, 0, 12),//ps_muls0
		PSQ(60, 9, 4, 1, 0),
		AC(4, 10, 7, 2, 1, 11),//ps_sum1
		DAB(4, 11, 10, 4, 528),//ps_merge00
		DAB(4, 12, 10, 10, 624),//ps_merge11
		PSQ(60, 12, 4, 1, 4), PSQ(60, 11, 4, 1, 8), BLR
	};
#if NGC_JIT_HOST && NGC_JIT_A32
	nat_ = ANP_UNIT | ANP_HIGH;
#endif
	const u32 h2 = gc_ctx()->spr_hid2;
	gc_ctx()->spr_hid2 |= 0xA0000000;//pse , lsqe
	gc_ctx()->spr_gqr[0] = 0;
	mtag_gqr_changed();
	mtag_update();
	for (u32 v = 0; v < 4; v++)
	{
		ln_n = 0;
		ln_plant = v >= 2 ? v - 1 : 0;
		const bool ok = MAKE(code, v == 1 ? "gqr 0 = 0\nnopass lanes\n" : "gqr 0 = 0\n");
		ln_plant = 0;
		if (!ok)
		{
			shut();
			break;
		}
		CHECK(v == 1 ? !ln_n : ln_n != 0);
		u32 bad = 0;
		for (u32 k = 0; k < 2000; k++)
		{
			for (u32 i = 0; i < 6; i++)
				g_w32((P_IN + 4 * i) & 0x01FFFFFF, ubits((f32)((s32)(fz_rnd() & 0xFFF) - 0x800) / 8));
			u32 x[3];
			run(true);
			for (u32 i = 0; i < 3; i++)
				x[i] = r32(P_OUT + 4 * i);
			run(false);
			for (u32 i = 0; i < 3; i++)
				bad += r32(P_OUT + 4 * i) != x[i];
		}
		if (v >= 2)
			printf("  aot_fp : lanes , planted %u : %u of 6000 words wrong\n", v - 1, bad);
		CHECK(v < 2 ? !bad : bad != 0);
		shut();
	}
	gc_ctx()->spr_hid2 = h2;
	mtag_update();
#if NGC_JIT_HOST && NGC_JIT_A32
	nat_ = 0;
#endif
}

//---- a float that becomes an integer in the own frame ----
#define STWU(d, a, i) DI(37, d, a, i)
#define LWZ(d, a, i) DI(32, d, a, i)
#define STW(d, a, i) DI(36, d, a, i)
#define ADDI(d, a, i) DI(14, d, a, i)
#define FCTIWZ(d, b) DAB(63, d, 0, b, 15)
#define CMPWI(a, i) DI(11, 0, a, i)
#define BEQ(n) (0x41820000u | 4 * (n))
//gone : the store isn't there . else nobody but the check says so if it is left out anyway
static void temp(const u32* code, u32 n, const char* lines, bool gone, const char* what)
{
	ft_n = 0;
	if (make(code, n, lines))
	{
		CHECK((ft_n != 0) == gone && has("a32_hst64") == !gone);
		CHECK(!gone || (has("a32_fsci") && !has("a32_fword") && (used_ & AA_STACK_PRIVATE) && (used_ & AA_FCTIW_LOW)));
		if ((ft_n != 0) != gone || has("a32_hst64") == gone)
			printf("  %s : %u gone\n%s\n", what, ft_n, fin);
		for (u32 k = 0; k < 400; k++)
		{
			const f32 x = k < NEDGE ? (f32)kEdge[k] : (f32)ldexp((f64)(s32)fz_rnd(), -(s32)(k % 40));
			g_w32(P_IN & 0x01FFFFFF, ubits(x));
			g_w32((P_IN + 4) & 0x01FFFFFF, ubits(x / 3));
			u32 a[2];
			run(true);
			for (u32 i = 0; i < 2; i++)
				a[i] = r32(P_OUT + 4 * i);
			run(false);
			CHECK(r32(P_OUT) == a[0] && r32(P_OUT + 4) == a[1]);
		}
		char e[256];
		aot_ir(G.f, G.p, aot_fn_at(G.p, P_CODE), 0, AIR_AFTER, err, sizeof(err));
		CHECK(aot_ftemp_valid(G.f, e, sizeof(e)));
		for (u32 g = 0; g < G.f.ng; g++)
			if (G.f.g[g].gop == gisa::GOP_stfd)
				G.f.g[g].gfl |= GF_GONE;
		//(w/o the pass it may go all the same)
		CHECK(aot_ftemp_valid(G.f, e, sizeof(e)) == (gone || strstr(lines, "nopass")));
		//.. nor by the finished rows , where the loads have other names
		const bool fin = aot_ir_final(G.f, e, sizeof(e), G.p.cfg->nopass);
		CHECK(fin == (gone || strstr(lines, "nopass")) && (fin || strstr(e, "ftemp: ")));
	}
	shut();
}
#define TEMP(code, lines, gone) temp(code, sizeof(code) / 4, lines, gone, #code)
static void t_ftemp()
{
	static const u32 one[] = { STWU(1, 1, -32), LFS(1, 3, 0), FCTIWZ(0, 1), STFD(0, 1, 8), LWZ(6, 1, 12), STW(6, 4, 0), ADDI(1, 1, 32), BLR };
	static const u32 two[] = { STWU(1, 1, -32), LFS(1, 3, 0), LFS(2, 3, 4), FCTIWZ(0, 1), FCTIWZ(3, 2), STFD(0, 1, 8), LWZ(6, 1, 12), STFD(3, 1, 8), LWZ(7, 1, 12), STW(6, 4, 0), STW(7, 4, 4), ADDI(1, 1, 32), BLR };
	//(somebody else's in the same place , both words read)
	static const u32 over[] = { STWU(1, 1, -32), LFS(1, 3, 0), FCTIWZ(0, 1), STFD(0, 1, 8), LWZ(6, 1, 12), STW(6, 4, 0), STW(6, 1, 8), STW(6, 1, 12), LWZ(7, 1, 8), LWZ(8, 1, 12), STW(7, 4, 0), STW(8, 4, 4), ADDI(1, 1, 32), BLR };
	static const u32 high[] = { STWU(1, 1, -32), LFS(1, 3, 0), FCTIWZ(0, 1), STFD(0, 1, 8), LWZ(6, 1, 12), LWZ(7, 1, 8), STW(6, 4, 0), DAB(31, 7, 7, 7, 316), STW(7, 4, 4), ADDI(1, 1, 32), BLR };
	static const u32 later[] = { STWU(1, 1, -32), LFS(1, 3, 0), FCTIWZ(0, 1), STFD(0, 1, 8), LWZ(6, 1, 12), STW(6, 4, 0), CMPWI(6, 0), BEQ(2), ADDI(6, 6, 1), LWZ(7, 1, 12), STW(7, 4, 4), ADDI(1, 1, 32), BLR };
	static const u32 out[] = { STWU(1, 1, -32), LFS(1, 3, 0), FCTIWZ(0, 1), STFD(0, 1, 8), LWZ(6, 1, 12), STW(6, 4, 0), ADDI(7, 1, 8), STW(7, 4, 4), ADDI(1, 1, 32), BLR };
	//(a store that may be to anywhere in between : the load stays , as a row of the finished code)
	static const u32 store[] = { STWU(1, 1, -32), LFS(1, 3, 0), FCTIWZ(0, 1), STFD(0, 1, 8), STW(4, 4, 4), LWZ(6, 1, 12), STW(6, 4, 0), ADDI(1, 1, 32), BLR };
	TEMP(store, "", false);
	TEMP(one, "", true);
	TEMP(two, "", true);
	TEMP(over, "", true);
	TEMP(high, "", false);
	TEMP(later, "", false);
	TEMP(out, "", false);
	TEMP(one, "nopass ftemp\n", false);
	TEMP(one, "noassume stack_private\n", false);
}

//---- what pairs are made of ----
#define PS(d, a, c, b, xo) AC(4, d, a, c, b, xo)
#define MERGE(d, a, b, k) DAB(4, d, a, b, 528 + 32 * (k))
#define PSQ_ST(s, a, i) DI(60, s, a, i)
//singles by loads , a constant and a sum go into pairs : all by neon , no value is moved , on whichever side it goes in
static void t_unit()
{
	static const u32 code[] = { NUMS, LFS(1, 3, 0), LFS(2, 3, 4), LFS(3, 3, 8), LFS(9, 5, N_SHALF), DAB(59, 4, 1, 2, 21), MERGE(5, 1, 2, 0), MERGE(6, 3, 9, 0), MERGE(7, 5, 6, 3), MERGE(8, 6, 5, 1), PS(5, 5, 4, 6, 14), PS(7, 7, 4, 8, 14), DAB(4, 10, 5, 7, 21), PSQ_ST(5, 4, 0), PSQ_ST(7, 4, 8), PSQ_ST(10, 4, 16), BLR };
	gc_ctx()->spr_gqr[0] = 0;
	gc_ctx()->spr_hid2 |= 0xA0000000;//(psq , ps)
	mtag_gqr_changed();
	mtag_update();
	for (u32 off = 0; off < 2; off++)
	{
		if (MAKE(code, off ? "nopass unit high\n" : ""))
		{
			CHECK(off || (!has("a32_fppk") && !has("a32_fs2") && !has("h_copy") && !has("=p0 ")));
			for (u32 k = 0; k < 400; k++)
			{
				for (u32 i = 0; i < 3; i++)
					g_w32((P_IN + 4 * i) & 0x01FFFFFF, ubits((f32)(s32)(fz_rnd() % 2001) - 1000));
				u32 a[6];
				run(true);
				for (u32 i = 0; i < 6; i++)
					a[i] = r32(P_OUT + 4 * i);
				run(false);
				for (u32 i = 0; i < 6; i++)
					CHECK(sbits(r32(P_OUT + 4 * i)) == sbits(a[i]));
			}
		}
		shut();
	}
}

static int t_aot_fp()
{
	fails = 0;
	const bool fast0 = jit_fp_fast, loose0 = jit_fp_loose, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	gc_reset(P_CODE);
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->fpscr = 0;
	mtag_update();
	jit_fp_set(FP_FAST);
	jit_debug_env();
	jit_debug.validate = true;
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	X = irx_new();
#if NGC_JIT_HOST && NGC_JIT_A32
	const bool mine = !rt_ready() && rt_init();
	CHECK(rt_ready() && rt_fm_on);
#else
	jit_board = true;
	rt_fm_on = 1;
#endif
	for (u32 t : { (u32)FP_FAST, (u32)FP_SAFE })
	{
		jit_fp_set(t);
		t_fctiw();
		t_ftemp();
	}
	jit_fp_set(FP_FAST);
	t_root();
	t_fuse();
	t_lanes();
	t_unit();
#if NGC_JIT_HOST && NGC_JIT_A32
	rt_flush();
	if (mine)
		rt_term();
#endif
	hint_clear();
	irx_free(X);
	nir_arena_free(ar);
	nir_arena_free(ar2);
	jit_fp_fast = fast0;
	jit_fp_loose = loose0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	gc_reset(P_CODE);
	return fails;
}
UNIT_TEST(aot_fp, t_aot_fp);
#endif
