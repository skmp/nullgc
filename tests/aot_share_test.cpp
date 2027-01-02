//values , loads and host pointers over a whole function (gc/aot/aot_share.cpp , aot_hp.cpp) : small loops by hand , as ir against
//the interpreter , what was shared counted ; the rows as text . random programs : aot_fuzz , aot_a32
#include "unit.h"
#if NGC_AOT
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/cpu_ops.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_a32_valid.h"
#include "gc/aot/aot_a32_dec.h"
#include "jit_fuzz.h"
#include "gc/jit/rt.h"
#include <vector>
#if NGC_JIT_A32
#include "gc/aot/aot_run.h"
#include <sys/mman.h>
#endif

void dspif_mail_set(u32 mail);
extern u32 rmk_bad;
static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)
#define DAB(po, d, a, b, xo) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define LI(d, i) DI(14, d, 0, i)
#define BC(bo, bi, by) (16u << 26 | (bo) << 21 | (bi) << 16 | ((4 * (by)) & 0xFFFC))
#define BLR 0x4E800020u
#define NOP 0x60000000u
#define T_CODE 0x80004000u
#define T_STOP 0x80003F00u
#define T_DATA 0x80100000u

static nir_arena *ar, *ar2;
static char err[512], txt[1 << 20], txt2[1 << 20];
struct reg_v
{
	u32 r, v;
};
static bool floats_;//the data are small singles
static void (*more_)();//.. , what else is there
static bool nums_;//the data are the program's from its start
static void start(const reg_v* in, u32 n)
{
	gc_context* c = gc_ctx();
	for (u32 r = 0; r < 32; r++)
		c->gpr[r] = 0x100 + r;
	for (u32 i = 0; i < n; i++)
		c->gpr[in[i].r] = in[i].v;
	for (u32 k = 0; k < 8; k++)
		slot_st(S_CR + k, 0);
	for (u32 i = 0; i < 64; i++)
	{
		const f32 v = (f32)(s32)(3 * i) - 40;
		u32 x;
		memcpy(&x, &v, 4);
		g_w32((T_DATA & 0x01FFFFFF) + 4 * i, floats_ ? x : 0x11110000 + 3 * i);
	}
	for (u32 i = 0; i < 64; i++)
		g_w32(4 * i, floats_ ? 0x3F800000 + (i << 20) : 0x7700 + i);
	if (more_)
		more_();
	slot_st(S_LR, T_STOP);
	for (u32 r : { S_CA, S_OV, S_SO, S_CTR })
		slot_st(r, 0);
	c->pc = c->npc = T_CODE;
	c->scyc = 1000;
	c->snext = 1ull << 60;
}
struct end_s
{
	u32 g[32], cr[8], m[64];
	u64 cyc;
};
static void take(end_s& e)
{
	gc_context* c = gc_ctx();
	memcpy(e.g, c->gpr, sizeof(e.g));
	for (u32 k = 0; k < 8; k++)
		e.cr[k] = (u32)slot_ld(S_CR + k);
	for (u32 i = 0; i < 64; i++)
		e.m[i] = g_r32((T_DATA & 0x01FFFFFF) + 4 * i);
	e.cyc = c->scyc;
}
static bool by_interp()
{
	for (u32 n = 0; gc_ctx()->pc != T_STOP; n++)
	{
		if (n == 100000)
			return false;
		irint_interp_blk();
	}
	return true;
}
//a callee : by the interpreter until it is back
static u32 callee(u32 to, u32)
{
	const u32 lr = (u32)slot_ld(S_LR);
	gc_ctx()->pc = gc_ctx()->npc = to;
	while (gc_ctx()->pc != lr)
		irint_interp_blk();
	return EK_RET;
}
static u32 left;//how the last one ended (EK_*)
static u32 head_ent, head_tst;//places it can be entered again at its third insn , .. that ask first whether a pointer is in ram
static bool prove_;//w/ the analyser's facts (memory classes)
static u32 off_, used_;//assumptions turned off , relied on
static char fin[1 << 20];
static bool (*spoil_)(nfn& f);//a fault planted in the finished rows : they have to be refused
//the code as ir and by the interpreter : the same registers , cr , memory and time
static bool same(const u32* code, u32 n, const reg_v* in, u32 nin, u32 assume, u64 nopass)
{
	for (u32 i = 0; i < n; i++)
		g_w32((T_CODE & 0x01FFFFFF) + 4 * i, code[i]);
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	c.assume = (c.assume | assume) & ~off_;
	c.nopass |= nopass;
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = T_CODE;
	s.size = 4 * n;
	s.kind = AX_TEXT;
	if (nums_)
	{
		aot_sect& d = av_add(p.sect);
		d.addr = T_DATA;
		d.size = 16;
		d.kind = AX_DATA;
	}
	p.entry = T_CODE;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_find(p);
	aot_graph(p);
	if (prove_)
		aot_prove(p);
	else
	{
		aot_sums(p);
		aot_vars_none(p);
	}
	//(the leaf : what it does is known)
	for (u32 i = 0; i < p.fn.n; i++)
	{
		p.fn[i].fa.ins = false;//(who reads what is by these numbers , not the analyser's)
		if (i == aot_fn_at(p, T_CODE))
			continue;
		aot_sum& e = p.fn[i].sum;
		e.ok = true;
		e.in = e.out = ss_none();
		for (u32 r : { s_gpr(4), s_gpr(6), (u32)S_LR })
			ss_add(e.in, r);
		ss_add(e.out, s_gpr(11));
		e.chg = e.out;
		e.mrd = e.mwr = 1u << AMC_PTR;
	}
	memset(&sh_n, 0, sizeof(sh_n));
	memset(&uw_n, 0, sizeof(uw_n));
	memset(&pr_n, 0, sizeof(pr_n));
	memset(ah_n, 0, sizeof(ah_n));
	rmk_bad = 0;
	nfn f;
	f.ar = ar;
	bool ok = aot_ir(f, p, aot_fn_at(p, T_CODE), 0, AIR_AFTER, err, sizeof(err));
	if (!ok)
		printf("  %s\n", err);
	if (ok)
	{
		//the text and back
		nir_print(f, txt, sizeof(txt));
		nfn g;
		nfn_init(g, ar2);
		CHECK(nir_parse(g, txt, err, sizeof(err)));
		nir_print(g, txt2, sizeof(txt2));
		CHECK(!strcmp(txt, txt2));
		end_s a, b;
		start(in, nin);
		CHECK(by_interp());
		take(a);
		start(in, nin);
		irx* X = irx_new();
		irint_call = callee;
		left = irint_run(*X, f);
		irx_free(X);
		irint_call = 0;
		if (left == EK_RET)
			gc_ctx()->pc = T_STOP;
		CHECK(by_interp());
		take(b);
		ok = !memcmp(a.g, b.g, sizeof(a.g)) && !memcmp(a.cr, b.cr, sizeof(a.cr)) && !memcmp(a.m, b.m, sizeof(a.m)) && a.cyc == b.cyc;
		CHECK(aot_ir_final(f, err, sizeof(err), nopass) || !printf("  %s\n", err));
		used_ = aot_cur.assumed;
		nir_print(f, fin, sizeof(fin));
		static u8 buf[1 << 16];
		an_mod m;
		an_init(m, buf, sizeof(buf), 0);
		const bool sp = spoil_ && spoil_(f);
		CHECK(!spoil_ || sp);
		const bool made = an_add(m, f, 0);
		CHECK(made == !sp || !printf("  %s\n", nir_fail_msg(f)));
		head_ent = head_tst = 0;
		for (u32 i = 0; i < m.res.n; i++)
			if (m.res[i].gpc == T_CODE + 8)
				head_ent++, head_tst += m.res[i].nt != 0;
		an_free(m);
	}
	aot_prog_free(p);
	aot_config_free(c);
	return ok;
}
#define SAME(code, in, assume, nopass) same(code, sizeof(code) / 4, in, sizeof(in) / sizeof(in[0]), assume, nopass)

//a pointer from 0x80000010 down past 0x80000000
static void t_down()
{
	static const u32 code[] = {
		LI(5, 9),
		DI(32, 6, 3, 0),//1 : lwz r6 , 0(r3)
		DAB(31, 7, 7, 6, 266),
		DI(11, 0, 6, 0x7702),//cmpwi r6
		BC(12, 2, 2),//beq
		DI(32, 8, 3, 4),//lwz r8 , 4(r3)
		DAB(31, 9, 9, 8, 266),//6
		DI(32, 10, 3, 0),
		DI(14, 3, 3, -4),
		DI(13, 5, 5, -1),//addic.
		BC(4, 2, -9),
		BLR
	};
	static const reg_v in[] = { { 3, 0x80000010 } };
	off_ = AA_PTR_DOWN;
	CHECK(SAME(code, in, 0, 0) && sh_n.hstep == 0 && sh_n.seg && rmk_bad == 0 && !(used_ & (AA_PTR_DOWN | AA_PTR_SEGMENT)));
	//(what the assumptions are about : the pointer isn't the address any more)
	SAME(code, in, AA_PTR_SEGMENT, 0);
	CHECK(sh_n.hstep && rmk_bad && (used_ & (AA_PTR_DOWN | AA_PTR_SEGMENT)) == AA_PTR_SEGMENT);
	off_ = 0;
	SAME(code, in, 0, 0);
	CHECK(sh_n.hdown && rmk_bad && (used_ & (AA_PTR_DOWN | AA_PTR_SEGMENT)) == AA_PTR_DOWN);
	//as far as the start of ram
	static const reg_v in0[] = { { 3, 0x80000020 } };
	CHECK(SAME(code, in0, 0, 0) && sh_n.hdown && rmk_bad == 0);
	//up : no assumption needed , the first access out of the window faults
	u32 up[sizeof(code) / 4];
	memcpy(up, code, sizeof(up));
	up[8] = DI(14, 3, 3, 4);
	static const reg_v in2[] = { { 3, T_DATA } };
	CHECK(SAME(up, in2, 0, 0) && sh_n.hstep && !sh_n.hdown && rmk_bad == 0 && !(used_ & AA_PTR_DOWN));
	CHECK(strstr(txt, " = hptr ") && strstr(txt, " = hpadd ") && strstr(txt, " = hpea ") && strstr(txt, " = rmk "));
	CHECK(SAME(up, in2, 0, ANP_HPTRS) && !sh_n.hstep && !strstr(txt, "hptr"));
}
#if NGC_JIT_A32
static u32 look_, leave_;//how often it looked at the time , the look it is left at (0 : every other)
static bool looked()
{
	gc_ctx()->snext = gc_ctx()->scyc;
	return leave_ ? ++look_ == leave_ : !(++look_ & 1);
}
//.. as A32 code , after same() : straight on , left at every other look at the time and entered again right there , left at one of them and a
//block of the interpreter's in between . 0 : all of them end as the interpreter does . mid : times it was entered in the middle
static u32 native(const u32* code, u32 n, const reg_v* in, u32 nin, u32 assume, u32* mid)
{
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	c.assume = (c.assume | assume) & ~off_;
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = T_CODE;
	s.size = 4 * n;
	s.kind = AX_TEXT;
	p.entry = T_CODE;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
	const u32 room = 1 << 18;
	void* const mp = mmap(0, room, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(mp != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)mp, room, (u64)(uintptr_t)mp);
	nfn f;
	f.ar = ar;
	u32 bad = 0;
	if (!aot_ir(f, p, aot_fn_at(p, T_CODE), 0, AIR_AFTER, err, sizeof(err)) || !aot_ir_final(f, err, sizeof(err), 0) || !an_add(m, f, 0) || !an_sides(m, p, AIR_AFTER, AOT_NONE, err, sizeof(err)) || !an_link(m, T_CODE, n))
	{
		printf("  native : %s %s\n", err, m.why);
		bad = 1;
	}
	__builtin___clear_cache((char*)mp, (char*)mp + m.c.len);
	end_s a, b;
	start(in, nin);
	bad |= !by_interp();
	take(a);
	bool (*const t0)() = an_time;
	an_time = looked;
	u32 looks = 0;
	for (u32 way = 0; way < 2 + looks && !bad; way++)
	{
		start(in, nin);
		look_ = 0;
		leave_ = way > 1 ? way - 1 : way ? 0
		                                 : ~0u;
		gc_ctx()->snext = gc_ctx()->scyc;
		for (u32 q = 0; gc_ctx()->pc != T_STOP && !bad; q++)
		{
			const u32 was = gc_ctx()->pc, l = look_;
			const bool ran = an_run(m);
			*mid += ran && was != T_CODE;
			bad = q == 10000;
			if (gc_ctx()->pc != T_STOP && (way > 1 || !ran || (gc_ctx()->pc == was && look_ == l)))
				irint_interp_blk();
		}
		looks = way ? looks : look_;
		take(b);
		bad |= memcmp(a.g, b.g, sizeof(a.g)) || memcmp(a.cr, b.cr, sizeof(a.cr)) || memcmp(a.m, b.m, sizeof(a.m)) || a.cyc != b.cyc;
		if (bad)
		{
			printf("  native : way %u of %u : not the interpreter's end , cycle %llu , %llu\n", way, 2 + looks, (unsigned long long)b.cyc, (unsigned long long)a.cyc);
			for (u32 i = 0; i < 32; i++)
				if (a.g[i] != b.g[i])
					printf("  r%u %08X , %08X\n", i, b.g[i], a.g[i]);
			for (u32 i = 0; i < 64; i++)
				if (a.m[i] != b.m[i])
					printf("  %08X : %08X , %08X\n", T_DATA + 4 * i, b.m[i], a.m[i]);
		}
	}
	an_time = t0;
	an_free(m);
	munmap(mp, room);
	aot_prog_free(p);
	aot_config_free(c);
	return bad;
}
#endif
//every size , each step : off a pointer that goes down , a load , a store and one more that isn't made every time ; the step in
//front of the accesses (lbzu) or behind them
static void t_steps()
{
	static const struct
	{
		u32 ld, st, by;
		bool fl;
	} k[] = { { 34, 38, 1, false }, { 40, 44, 2, false }, { 32, 36, 4, false }, { 48, 52, 4, true }, { 50, 54, 8, true }, { 56, 60, 8, true } };
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	prove_ = true;
	u32 mid = 0, n = 0;
	static const s32 by[] = { -1, -2, -4, -8, -0x100, -0x1004, -0x8000, -0xFFFC, -0x10000, -0x10004, -0x20000 };
	for (u32 i = 0; i < sizeof(k) / sizeof(k[0]); i++)
		for (const s32 s : by)
			for (u32 way = 0; way < 6; way++)
			{
				//(the code is at 0x4000)
				if ((k[i].fl && (s & 3)) || (way == 5 && s == -0x1004))
					continue;
				//way 1 : the step first , 2 : no access on one way , 3 : off , 4 : ptr_segment instead , 5 : up to the start of ram
				const bool pre = way == 1, any = way == 2;
				const u32 d = k[i].fl ? 1 : 8, lo = (u32)s & 0xFFFF, hi = ((u32)s - (u32)(s32)(s16)lo) >> 16;
				const u32 add[2] = { hi ? DI(15, 3, 3, hi) : NOP, lo ? DI(14, 3, 3, lo) : NOP };
				const u32 code[] = {
					LI(5, 6),
					NOP,
					pre ? add[0] : NOP,//2
					pre ? add[1] : NOP,
					DI(11, 0, 5, 3),//cmpwi r5 , 3
					any ? BC(12, 2, 5) : NOP,//beq 10
					DI(k[i].ld, d, 3, 0),//6
					k[i].fl ? DI(k[i].st, d, 4, 0) : DAB(31, 9, 9, d, 266),
					DI(k[i].ld, d + 1, 3, 8),
					DI(k[i].st, d + 1, 3, 16),
					BC(12, 2, 2),//10 : beq
					k[i].fl ? DI(k[i].st, d, 4, 8) : DI(k[i].st, d, 3, 0),
					pre ? NOP : add[0],//12
					pre ? NOP : add[1],
					DI(13, 5, 5, -1),
					BC(4, 2, -13),//2
					k[i].fl ? DAB(4, d, 0, 0, 72) : NOP,//ps_mr : nobody wants them
					k[i].fl ? DAB(4, d + 1, 0, 0, 72) : NOP,
					BLR
				};
				const u32 last = (u32)(-s * (5 + pre));
				const reg_v in[] = { { 3, (way == 5 ? 0x80000000 : T_DATA) + last }, { 4, T_DATA + 0xC0 } };
				const u32 far = -s > 0x10000, a = far || any ? (u32)AA_PTR_SEGMENT : (u32)AA_PTR_DOWN;
				const bool step = way == 4 || (way != 3 && a == AA_PTR_DOWN);
				floats_ = k[i].fl;
				off_ = way >= 3 && way < 5 ? AA_PTR_DOWN : 0;
				n++;
				const bool ok = SAME(code, in, way == 4 ? (u32)AA_PTR_SEGMENT : 0u, 0) && left == EK_RET;
				const u32 u = used_ & (AA_PTR_DOWN | AA_PTR_SEGMENT);
				if (!ok || (sh_n.hdown != 0) != step || sh_n.hstep != sh_n.hdown || rmk_bad || u != (!step ? 0u : way == 4 ? (u32)AA_PTR_SEGMENT
				                                                                                                           : (u32)AA_PTR_DOWN))
				{
					fails++;
					printf("FAIL t_steps : row %u by %d way %u : %s , %u stepped , %u down , rmk %u , assumed %X\n", i, s, way, ok ? "the same" : "not the same", sh_n.hstep, sh_n.hdown, rmk_bad, u);
				}
#if NGC_JIT_A32
				//(the others' code is the same , or steps no pointer)
				if ((way < 2 || way == 5) && native(code, sizeof(code) / 4, in, 2, way == 4 ? (u32)AA_PTR_SEGMENT : 0u, &mid))
				{
					fails++;
					printf("FAIL t_steps : row %u by %d way %u : as A32 code\n", i, s, way);
				}
#endif
			}
	printf("  aot_share : %u loops that go down , as code entered %u times in the middle\n", n, mid);
#if NGC_JIT_A32
	CHECK(mid);
#endif
	rt_fm_on = fm;
	prove_ = floats_ = false;
	off_ = 0;
}
//down to ram's first word , r3 wanted behind the loop : the last pass is the interpreter's , who comes in again there has a key and the
//pointer in front of the step , the two on either side of the segment's end
static void t_low()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	prove_ = true;
#if NGC_JIT_A32
	u32 mid = 0;
#endif
	static const u32 seg[] = { 0x80000000, 0, 0x80100000 };
	for (const u32 at : seg)
		for (u32 k = 0; k < 4; k++)
			for (u32 no = 0; no < 2; no++)
			{
				const s32 lo = k == 3 ? -8 : -4;
				const u32 code[] = {
					LI(7, 0),
					LI(5, 6),
					DI(32, 6, 3, -4),//2 : lwz r6 , -4(r3)
					DAB(31, 7, 7, 6, 266),
					DI(32, 8, 3, k == 1 ? -8 : 0),
					DAB(31, 7, 7, 8, 266),
					k == 2 ? DI(32, 8, 3, -4) : k == 3 ? DI(32, 8, 3, -8)
					                                   : NOP,
					DI(14, 3, 3, -4),
					DI(13, 5, 5, -1),
					BC(4, 2, -7),
					BLR
				};
				const reg_v in[] = { { 3, at + 20 - (u32)(k == 1 ? -8 : lo) } };
				off_ = no ? AA_PTR_DOWN : 0;
				if (!SAME(code, in, 0, 0) || (sh_n.hdown != 0) == (no != 0))
				{
					fails++;
					printf("FAIL t_low : %08X row %u no %u : %u down\n", at, k, no, sh_n.hdown);
				}
#if NGC_JIT_A32
				if (native(code, sizeof(code) / 4, in, 1, 0, &mid))
				{
					fails++;
					printf("FAIL t_low : %08X row %u no %u : as A32 code\n", at, k, no);
				}
#endif
			}
	off_ = 0;
	prove_ = false;
	rt_fm_on = fm;
}
//0(r3) twice in a loop , st between them , st2 behind the second (seen the next time around)
static bool twice(u32 st, u32 st2, u32 r4, u32 assume, u64 nopass)
{
	const u32 code[] = {
		LI(5, 4),
		DI(11, 12, 6, 0x105),//cmpwi cr3 , r6 , 0x105 : wanted at the end
		DI(32, 8, 3, 0),//2 : lwz r8 , 0(r3)
		DAB(31, 9, 9, 8, 266),
		DI(11, 0, 5, 2),
		BC(12, 2, 2),//beq
		st,
		DI(32, 10, 3, 0),//7
		DAB(31, 11, 11, 10, 266),
		DI(11, 0, 5, 3),
		BC(12, 2, 3),
		DI(32, 12, 3, 0),//11
		DAB(31, 11, 11, 12, 266),
		DI(32, 10, 3, 0),//13
		DAB(31, 11, 11, 10, 266),
		st2,
		DI(14, 7, 7, 0x35),
		DI(13, 5, 5, -1),
		BC(4, 2, -16),
		BLR
	};
	const reg_v in[] = { { 3, T_DATA }, { 4, r4 }, { 6, 0x105 } };
	return SAME(code, in, assume, nopass);
}
#define STW(r, a, o) DI(36, r, a, o)
static void t_loads()
{
	CHECK(twice(NOP, NOP, T_DATA, 0, 0) && sh_n.load == 3 && sh_n.chk && left == EK_RET);
	CHECK(twice(NOP, NOP, T_DATA, 0, ANP_SHARE) && !sh_n.load && !sh_n.chk);
	CHECK(twice(NOP, NOP, T_DATA, AA_PTR_RAM, 0) && sh_n.load && !sh_n.chk);
	//a store through another pointer to the same word , on one of the ways : the load behind it loads
	CHECK(twice(STW(7, 4, 0), NOP, T_DATA, 0, 0) && sh_n.load == 2);
	//through the same one , at it and next to it
	CHECK(twice(STW(7, 3, 0), NOP, T_DATA, 0, 0) && sh_n.load == 2);
	CHECK(twice(DI(44, 7, 3, 2), NOP, T_DATA, 0, 0) && sh_n.load == 2);
	CHECK(twice(STW(7, 3, 4), NOP, T_DATA, 0, 0) && sh_n.load == 3);
	//behind the last one : the first of the next time around loads again
	CHECK(twice(NOP, STW(7, 4, 0), T_DATA, 0, 0));
	CHECK(twice(NOP, STW(7, 3, 0), T_DATA, 0, 0));
	//the address is another one then
	CHECK(twice(NOP, DI(14, 3, 3, 4), T_DATA, 0, 0) && sh_n.load);
}
#define LFS(f, a, o) DI(48, f, a, o)
#define STFS(f, a, o) DI(52, f, a, o)
#define FMULS(d, a, c) (DAB(59, d, a, 0, 25) | (c) << 6)
#define FMADDS(d, a, c, b) (DAB(59, d, a, b, 29) | (c) << 6)
//four singles by one , w/ what is between the loads and the stores done one after the other : to r4
static bool scaled(u32 r4, u32 assume, u64 nopass)
{
	static const u32 code[] = {
		LFS(0, 3, 0x40),
		LFS(1, 3, 0), FMULS(1, 1, 0), STFS(1, 4, 0),
		LFS(2, 3, 4), FMULS(2, 0, 2), STFS(2, 4, 4),
		LFS(3, 3, 8), FMULS(3, 3, 0), STFS(3, 4, 8),
		LFS(4, 3, 12), FMULS(4, 0, 4), STFS(4, 4, 12),
		//(nobody wants them)
		DAB(4, 1, 0, 0, 72), DAB(4, 2, 0, 0, 72), DAB(4, 3, 0, 0, 72), DAB(4, 4, 0, 0, 72),//ps_mr
		BLR
	};
	const reg_v in[] = { { 3, T_DATA }, { 4, r4 } };
	return SAME(code, in, assume, nopass);
}
//singles by twos (gc/aot/aot_pairs.cpp)
static void t_pairs()
{
	floats_ = true;
	CHECK(scaled(T_DATA + 0x80, 0, 0) && pr_n.load == 2 && pr_n.op == 2 && pr_n.store == 2 && left == EK_RET && (used_ & AA_FLOAT_RAM));
	CHECK(scaled(T_DATA + 0x10, 0, 0) && left == EK_RET);
	CHECK(scaled(T_DATA - 0x10, 0, 0) && left == EK_RET);
	CHECK(scaled(T_DATA + 0x80, 0, ANP_PAIRS) && !pr_n.load && !pr_n.store && !(used_ & AA_FLOAT_RAM));
	//one over the other : not as pairs , whatever the distance
	for (s32 k = -4; k <= 12; k += 4)
		CHECK(scaled(T_DATA + k, 0, 0) && pr_n.store == 2 && left == EK_PRECOND);
	//(over what is loaded before any of the stores : as it is)
	for (const s32 k : { -12, -8, 0x40 })
		CHECK(scaled(T_DATA + k, 0, 0) && pr_n.store == 2 && left == EK_RET);
	//(nobody says it is ram)
	off_ = AA_FLOAT_RAM;
	CHECK(scaled(T_DATA + 0x80, 0, 0) && !pr_n.load && !pr_n.store);
	off_ = 0;
	//from the upper one down , a - b of the one and the other way round , each lane its own factors and sum , the same word twice
	static const u32 mix[] = {
		LFS(1, 3, 4), LFS(2, 3, 0), LFS(3, 3, 12), LFS(4, 3, 8),//(2 1) (4 3)
		LFS(5, 3, 20), LFS(6, 3, 16),//(6 5)
		DAB(59, 7, 2, 4, 20), DAB(59, 8, 1, 3, 20),//fsubs
		FMADDS(9, 6, 2, 4), FMADDS(10, 1, 5, 3),
		LFS(11, 3, 0),
		DAB(59, 12, 3, 1, 20), DAB(59, 13, 4, 11, 20),
		STFS(8, 3, 0x84), STFS(7, 3, 0x80),
		STFS(9, 3, 0x88), STFS(10, 3, 0x8C),
		STFS(12, 3, 0x94), STFS(13, 3, 0x90),
		//(what goes on by itself has its lane)
		STFS(1, 3, 0xA0), STFS(4, 3, 0xB0),
		BLR
	};
	static const reg_v in[] = { { 3, T_DATA } };
	CHECK(SAME(mix, in, 0, 0) && pr_n.load == 3 && pr_n.op == 3 && pr_n.store == 3 && pr_n.again == 1 && left == EK_RET && !sh_n.chk);
	CHECK(SAME(mix, in, 0, ANP_PAIRS) && !pr_n.load);
	//two stores right behind each other , the upper word first : a device would see the other order
	static const u32 down[] = { LFS(0, 3, 0x40), LFS(1, 3, 0), LFS(2, 3, 4), FMULS(3, 1, 0), FMULS(4, 2, 0), STFS(4, 4, 4), STFS(3, 4, 0), DAB(4, 3, 0, 0, 72), DAB(4, 4, 0, 0, 72), BLR };
	static const reg_v to[] = { { 3, T_DATA }, { 4, T_DATA + 0x80 } };
	CHECK(SAME(down, to, 0, 0) && pr_n.store == 1 && strstr(txt, "gi 6 @80004018 D0640000 +6 fl=0xA ;"));
	//a store in between to a word that is loaded behind it : no pair of the two
	static const u32 over[] = {
		LFS(1, 3, 0), FMULS(1, 1, 1), STFS(1, 3, 4),
		LFS(2, 3, 4), FMULS(2, 2, 2), STFS(2, 3, 8),
		LFS(3, 3, 8), FMULS(3, 3, 3), STFS(3, 3, 12),
		BLR
	};
	CHECK(SAME(over, in, 0, 0) && !pr_n.load && !pr_n.store);
	//copied : the ways in have to know the second load is of what was there before the first one's store , behind the loop too . by the
	//test in front , and off one pointer that goes on
	static const u32 copy[] = {
		LI(5, 4),
		LFS(0, 3, 8), STFS(0, 4, 8), LFS(0, 3, 12), STFS(0, 4, 12),//1
		LFS(0, 3, 0), STFS(0, 4, 0), LFS(0, 3, 4), STFS(0, 4, 4),
		LFS(0, 3, 24), STFS(0, 4, 24), LFS(0, 3, 28), STFS(0, 4, 28),
		LFS(0, 3, 16), STFS(0, 4, 16), LFS(0, 3, 20), STFS(0, 4, 20),
		DI(14, 3, 3, 32), DI(14, 4, 4, 32),
		DI(13, 5, 5, -1),
		BC(4, 2, -19),
		BLR
	};
	static const reg_v two[] = { { 3, T_DATA }, { 4, T_DATA + 0x100 } };
	CHECK(SAME(copy, two, 0, 0) && pr_n.load && pr_n.store && left == EK_RET);
	static const u32 on[] = {
		LI(5, 3),
		LFS(0, 3, 8), STFS(0, 3, 16), LFS(0, 3, 12), STFS(0, 3, 20),//1
		LFS(0, 3, 32), DI(14, 3, 3, 24), STFS(0, 3, 16), LFS(0, 3, 12), STFS(0, 3, 20),
		DI(14, 3, 3, 24),
		DI(13, 5, 5, -1),
		BC(4, 2, -11),
		BLR
	};
	CHECK(SAME(on, in, 0, 0) && pr_n.load && pr_n.store && left == EK_RET);
	//nothing by twos , one word twice : loaded once , not w/ a store in between that may be to it , nor if one is only moved
	static const u32 again[] = { LFS(1, 3, 0), FMULS(2, 1, 1), LFS(3, 3, 0), FMULS(4, 3, 2), STFS(4, 4, 0x20), BLR };
	static const u32 st[] = { LFS(1, 3, 0), FMULS(2, 1, 1), STFS(2, 4, 0), LFS(3, 3, 0), FMULS(4, 3, 2), STFS(4, 4, 0x20), BLR };
	static const u32 word[] = { LFS(1, 3, 0), FMULS(2, 1, 1), LFS(3, 3, 0), STFS(3, 4, 0), STFS(2, 4, 0x20), BLR };
	static const reg_v one[] = { { 3, T_DATA }, { 4, T_DATA } };
	CHECK(SAME(again, one, 0, 0) && pr_n.again == 1 && (used_ & AA_FLOAT_RAM) && left == EK_RET);
	CHECK(SAME(again, one, 0, ANP_AGAIN) && !pr_n.again && left == EK_RET);
	CHECK(SAME(st, one, 0, 0) && !pr_n.again && left == EK_RET);
	CHECK(SAME(word, one, 0, 0) && !pr_n.again && left == EK_RET);
	floats_ = false;
}
//seventy loops that each want a test in front : there is room for 64 in a function , the others' floats stay one by one
static void t_many()
{
	static u32 code[70 * 16 + 2];
	u32 n = 0;
	code[n++] = LFS(0, 3, 0x40);
	for (u32 k = 0; k < 70; k++)
	{
		code[n++] = LI(5, 2);
		for (u32 i = 0; i < 4; i++)
		{
			code[n++] = LFS(1 + i, 3, 4 * i);
			code[n++] = FMULS(1 + i, 1 + i, 0);
			code[n++] = STFS(1 + i, 4, 4 * i);
		}
		code[n++] = DI(13, 5, 5, -1);
		code[n++] = BC(4, 2, -13);
	}
	code[n++] = BLR;
	static const reg_v in[] = { { 3, T_DATA }, { 4, T_DATA + 0x80 } };
	floats_ = true;
	CHECK(same(code, n, in, 2, 0, 0) && left == EK_RET && sh_n.chk == 64 && pr_n.store == 128);
	floats_ = false;
}
//a sum that goes round a loop as a single , its ops and compares too (gc/aot/aot_sink.cpp)
static void t_singles()
{
	static const u32 code[] = {
		LI(5, 4),
		LFS(1, 3, 0x40), LFS(2, 3, 0x38), LFS(3, 3, 0x3C),
		LFS(4, 3, 0x7C),
		FMADDS(1, 1, 2, 3),//5
		DAB(59, 6, 1, 3, 20),//fsubs
		DAB(63, 0, 6, 4, 0),//fcmpu f6 , f4
		BC(4, 1, 2),//ble
		DI(14, 7, 7, 1),
		DI(13, 5, 5, -1),
		BC(4, 2, -6),
		STFS(1, 3, 0x80), STFS(6, 3, 0x84),
		LFS(1, 3, 0), LFS(6, 3, 0),
		BLR
	};
	static const reg_v in[] = { { 3, T_DATA } };
	floats_ = true;
	CHECK(SAME(code, in, 0, 0) && left == EK_RET && strstr(fin, "a32_fs3") && !strstr(fin, "a32_ff3") && !strstr(fin, "a32_ff2") && !strstr(fin, "a32_ffcvd"));
	CHECK(SAME(code, in, 0, ANP_SINK) && strstr(fin, "a32_ff3"));
	//a double's product that is rounded behind it
	static const u32 round[] = {
		LI(5, 4),
		LFS(1, 3, 0x40), LFS(2, 3, 0x38),
		DAB(63, 1, 1, 0, 25) | 2 << 6,//3 fmul
		DAB(63, 1, 0, 1, 12),//frsp
		DI(13, 5, 5, -1),
		BC(4, 2, -3),
		BLR
	};
	CHECK(SAME(round, in, 0, 0) && left == EK_RET && strstr(fin, "a32_fs2") && !strstr(fin, "a32_ff2"));
	//a double's product that only a sum takes , a factor negated : one insn each in fast , never in safe
	static const u32 sums[] = {
		LFS(1, 3, 0x40), LFS(2, 3, 0x38), LFS(3, 3, 0x3C),
		DAB(63, 5, 1, 0, 25) | 2 << 6, DAB(63, 5, 5, 3, 21),//fmul , fadd
		DAB(63, 6, 1, 0, 25) | 3 << 6, DAB(63, 6, 6, 2, 20),//.. , p - c
		DAB(63, 7, 2, 0, 25) | 3 << 6, DAB(63, 7, 1, 7, 20),//.. , c - p
		DAB(63, 8, 0, 1, 40), DAB(63, 8, 8, 3, 29) | 2 << 6,//fneg , fmadd
		DI(54, 5, 3, 0x80), DI(54, 6, 3, 0x88), DI(54, 7, 3, 0x90), DI(54, 8, 3, 0x98),
		BLR
	};
	const bool loose0 = jit_fp_loose;
	jit_fp_loose = true;
	CHECK(SAME(sums, in, 0, 0) && left == EK_RET && strstr(fin, "a32_fd3") && !strstr(fin, "a32_ff2") && !strstr(fin, "a32_ff3") && !strstr(fin, "a32_fneg"));
	jit_fp_loose = false;
	CHECK(SAME(sums, in, 0, 0) && left == EK_RET && !strstr(fin, "a32_fd3") && strstr(fin, "a32_ff2") && strstr(fin, "a32_ff3"));
	jit_fp_loose = loose0;
	floats_ = false;
}
//loads that stay : the first of a loop's every time around (what an event's handler wrote) , behind a call , what may be no ram
static void t_stay()
{
	const u32 loop[] = {
		LI(5, 3),
		DI(32, 8, 3, 0),
		DI(32, 9, 3, 0),//2
		DAB(31, 10, 10, 9, 266),
		DI(13, 5, 5, -1),
		BC(4, 2, -3),
		BLR
	};
	const u32 call[] = {
		DAB(31, 30, 8, 0, 339),//mflr r30
		DI(32, 8, 3, 0),
		18u << 26 | 4 * 5 | 1,//bl 7
		DI(32, 9, 3, 0),
		DAB(31, 10, 10, 9, 266),
		DAB(31, 30, 8, 0, 467),//mtlr r30
		BLR,
		STW(6, 4, 0),//7
		BLR
	};
	const u32 two[] = {
		DI(32, 8, 3, 0),
		DI(11, 0, 8, 1),
		BC(12, 2, 2),
		LI(8, 1),
		DI(32, 9, 3, 0),
		BLR
	};
	const reg_v in[] = { { 3, T_DATA }, { 4, T_DATA } };
	CHECK(SAME(loop, in, AA_PTR_RAM, 0) && !sh_n.load);
	CHECK(SAME(call, in, AA_PTR_RAM, 0) && !sh_n.load && !strstr(txt, "call <*>"));
	CHECK(SAME(two, in, 0, 0) && !sh_n.load && !sh_n.chk);
	CHECK(SAME(two, in, AA_PTR_RAM, 0) && sh_n.load == 1);
}
//not to the test , ram all the same : the interpreter goes on from the head , cr3 is from before the loop
static void t_miss()
{
	const u32 code[] = {
		LI(5, 4),
		DI(11, 12, 6, 0x105),//cmpwi cr3 , r6 , 0x105
		DI(32, 8, 3, 0),//2
		DI(11, 0, 5, 2),
		BC(12, 14, 2),//beq cr3
		DAB(31, 9, 9, 8, 266),
		DI(32, 10, 3, 0),//6
		DAB(31, 11, 11, 10, 266),
		BC(12, 2, 2),
		DAB(31, 11, 11, 10, 266),
		DI(32, 7, 3, 0),//10
		DAB(31, 9, 9, 7, 266),
		DI(13, 5, 5, -1),
		BC(4, 2, -11),
		DAB(31, 12, 0, 0, 19),//mfcr r12
		BLR
	};
	for (u32 k = 0; k < 2; k++)
	{
		const reg_v in[] = { { 3, k ? T_DATA | 0x40000000 : T_DATA }, { 6, 0x105 } };
		CHECK(SAME(code, in, 0, 0) && sh_n.chk && left == (k ? (u32)EK_PRECOND : (u32)EK_RET));
	}
}
//the test in front of a loop : for a pointer that is the same or steps , not w/o an access each time around , not past 64 kb ; nobody comes into the loop past it
static void t_front()
{
	u32 code[] = {
		LI(5, 4),
		LI(6, 0),
		DI(11, 0, 5, 99),//2 : cmpwi r5 , 99
		BC(12, 2, 7),//beq 10 (never)
		NOP,
		DI(32, 8, 3, 0),//5
		DAB(31, 9, 9, 8, 266),
		DI(11, 0, 9, 1),
		BC(12, 2, 2),//beq 10
		DI(32, 10, 3, 0),
		DAB(31, 11, 11, 10, 266),//10
		NOP,
		DI(13, 5, 5, -1),
		BC(4, 2, -11),
		BLR
	};
	const reg_v in[] = { { 3, T_DATA } }, far[] = { { 3, T_DATA | 0x40000000 } };
	//the same all the time , but not used each time : if (p) , it may be 0
	CHECK(SAME(code, in, 0, 0) && !sh_n.load && !sh_n.chk);
	code[3] = NOP;
	CHECK(SAME(code, in, 0, 0) && sh_n.load == 1 && sh_n.chk == 1 && sh_n.front == 1);
	CHECK(SAME(code, far, 0, 0) && left == EK_PRECOND);
	code[3] = BC(12, 2, 7);
	//steps , the accesses aren't there each time (and a test each time isn't worth it)
	code[11] = DI(14, 3, 3, 4);
	CHECK(SAME(code, in, 0, 0) && !sh_n.load && !sh_n.chk);
	//.. are
	code[3] = NOP;
	CHECK(SAME(code, in, 0, 0) && sh_n.load == 1 && sh_n.chk == 1 && sh_n.front == 1);
	CHECK(SAME(code, far, 0, 0) && left == EK_PRECOND);
	//by 64 kb : the last one , by 128
	code[11] = DI(15, 3, 3, 1);
	CHECK(SAME(code, in, 0, 0) && sh_n.load == 1 && sh_n.front == 1);
	code[11] = DI(15, 3, 3, 2);
	CHECK(SAME(code, in, 0, 0) && !sh_n.load && !sh_n.chk);
	//a base and what steps : their sum is made in front
	code[11] = DI(14, 6, 6, 4);
	code[4] = DAB(31, 4, 3, 6, 266);
	code[5] = DI(32, 8, 4, 0);
	code[9] = DI(32, 10, 4, 0);
	CHECK(SAME(code, in, 0, 0) && sh_n.load == 1 && sh_n.chk == 1 && sh_n.front == 1);
	CHECK(SAME(code, far, 0, 0) && left == EK_PRECOND);
	CHECK(SAME(code, in, 0, ANP_INDEXED) && !sh_n.front);
	//(all of it is in slots at the head)
	const u32 ctr[] = {
		LI(5, 4),
		DAB(31, 5, 9, 0, 467),//mtctr r5
		DI(32, 8, 3, 0),//2
		DAB(31, 9, 9, 8, 266),
		DI(32, 10, 3, 0),
		DAB(31, 11, 11, 10, 266),
		DI(14, 3, 3, 4),
		BC(16, 0, -5),//bdnz 2
		BLR
	};
	//(proved : it returns to the lr it was called w/ , w/o that nobody comes in here)
	prove_ = true;
	CHECK(SAME(ctr, in, AA_PTR_RAM, ANP_HPTRS) && sh_n.load == 1 && !sh_n.chk && head_ent && !head_tst);
	CHECK(SAME(ctr, in, 0, ANP_HPTRS) && sh_n.load == 1 && sh_n.front == 1 && head_tst && head_tst == head_ent);
	prove_ = false;
}
//i * 44 + b stepped , a product and a division (by 0) that are the same every time , one of them on a way never taken
static void t_values()
{
	const u32 code[] = {
		LI(5, 5),
		DI(7, 6, 5, 44),//1 : mulli r6 , r5 , 44
		DAB(31, 6, 6, 3, 266),
		DI(32, 8, 6, 0),
		DAB(31, 9, 9, 8, 266),
		DAB(31, 10, 4, 7, 235),//mullw r10 , r4 , r7
		DAB(31, 9, 9, 10, 266),
		DI(11, 0, 5, 99),
		BC(4, 2, 3),//bne
		DAB(31, 11, 4, 12, 459),//divwu r11 , r4 , r12
		DAB(31, 9, 9, 11, 266),
		DI(13, 5, 5, -1),//11
		BC(4, 2, -11),
		BLR
	};
	const reg_v in[] = { { 3, T_DATA }, { 12, 0 } };
	CHECK(SAME(code, in, 0, 0) && sh_n.step && sh_n.out && rmk_bad == 0);
	CHECK(SAME(code, in, 0, ANP_SHARE) && !sh_n.step && !sh_n.out);
}

//tests of what the loop doesn't change : one in front of it , a copy of the loop for each way it comes out , what they leave behind
//them . the loop itself has the tests still : who comes back in goes on there
static void t_unswitch()
{
	u32 code[] = {
		LI(5, 5),
		DI(11, 12, 4, 0x20),//cmpwi cr3 , r4 , 0x20
		DAB(31, 9, 9, 5, 266),//2
		BC(12, 14, 3),//beq cr3 , 6
		DI(14, 10, 9, 3),
		BC(12, 12, 3),//blt cr3 , 8
		DAB(31, 11, 11, 9, 266),//6
		DI(14, 10, 10, 1),
		BC(4, 14, 2),//8 : bne cr3 , 10
		DAB(31, 7, 7, 10, 266),
		DI(13, 5, 5, -1),//10
		BC(4, 2, -9),
		DAB(31, 12, 9, 10, 266),
		BLR
	};
	prove_ = true;
	for (u32 r4 : { 0x1Fu, 0x20u, 0x21u })
	{
		const reg_v in[] = { { 4, r4 } };
		CHECK(SAME(code, in, 0, 0) && uw_n.loops == 1 && uw_n.tests == 2 && uw_n.copies == 2 && head_ent == 1);
		CHECK(SAME(code, in, 0, ANP_UNSWITCH) && !uw_n.loops && head_ent == 1);
	}
	prove_ = false;
	//the loop does change it
	const reg_v in[] = { { 4, 0x20 } };
	code[9] = DI(11, 12, 5, 3);
	CHECK(SAME(code, in, 0, 0) && !uw_n.loops);
	//a load twice each time , a test for ram in front : nobody comes in , all of them are copies
	const u32 mem[] = {
		LI(5, 4),
		DI(11, 12, 4, 0x20),
		DI(32, 8, 3, 0),//2
		DAB(31, 9, 9, 8, 266),
		BC(12, 14, 2),
		DAB(31, 11, 11, 9, 266),
		DI(32, 8, 3, 0),
		DAB(31, 9, 9, 8, 266),
		DI(13, 5, 5, -1),
		BC(4, 2, -7),
		BLR
	};
	const reg_v m[] = { { 3, T_DATA }, { 4, 0x20 } }, far[] = { { 3, T_DATA | 0x40000000 }, { 4, 0x20 } };
	CHECK(SAME(mem, m, 0, 0) && sh_n.front == 1 && uw_n.loops == 1 && uw_n.copies == 2 && !head_ent && left == EK_RET);
	CHECK(SAME(mem, far, 0, 0) && left == EK_PRECOND);
}

//the own frame : an array in it , a local whose address gets out
static void t_frame()
{
	//a[0] = r6 ; r8 = a[0] ; a[r5] = r7 ; r9 = a[0]
	const u32 arr[] = {
		DI(37, 1, 1, -32),
		DI(14, 4, 1, 16),
		STW(6, 1, 16),
		DI(32, 8, 1, 16),
		DAB(31, 7, 4, 5, 151),//stwx r7 , r4 , r5
		DI(32, 9, 1, 16),
		LI(4, 0),
		DI(14, 1, 1, 32),
		BLR
	};
	//*r3 = &x ; x = r6 ; p = *r3 ; r8 = x ; *p = r7 ; r9 = x
	const u32 out[] = {
		DI(37, 1, 1, -32),
		DI(14, 4, 1, 16),
		STW(4, 3, 0),
		STW(6, 1, 16),
		DI(32, 5, 3, 0),
		DI(32, 8, 1, 16),
		STW(7, 5, 0),
		DI(32, 9, 1, 16),
		DI(14, 1, 1, 32),
		BLR
	};
	//the same w/o the store by it , in a loop : who has the address may be an interrupt
	const u32 poll[] = {
		DI(37, 1, 1, -32),
		DI(14, 4, 1, 16),
		STW(4, 3, 0),
		STW(6, 1, 16),
		LI(10, 5),
		DI(32, 8, 1, 16),
		DAB(31, 9, 9, 8, 266),
		DI(32, 8, 1, 16),//7
		DAB(31, 9, 9, 8, 266),
		DI(13, 10, 10, -1),
		BC(4, 2, -3),
		DI(14, 1, 1, 32),
		BLR
	};
	const reg_v in[] = { { 1, 0x80110000 }, { 3, T_DATA }, { 5, 0 }, { 6, 0x1111 }, { 7, 0x2222 } };
	prove_ = true;
	CHECK(SAME(arr, in, 0, 0) && gc_ctx()->gpr[9] == 0x2222);
	CHECK(SAME(out, in, 0, 0) && gc_ctx()->gpr[9] == 0x2222);
	CHECK(SAME(poll, in, 0, 0) && !sh_n.load);
	//nobody has it : the load goes , but not w/o the assumption
	u32 own[sizeof(poll) / 4];
	memcpy(own, poll, sizeof(own));
	own[2] = NOP;
	own[1] = NOP;
	CHECK(SAME(own, in, 0, 0) && sh_n.load == 1 && (used_ & AA_STACK_PRIVATE));
	off_ = AA_STACK_PRIVATE;
	CHECK(SAME(own, in, 0, 0) && !sh_n.load && !(used_ & AA_STACK_PRIVATE));
	CHECK(SAME(out, in, 0, 0) && !(used_ & AA_STACK_PRIVATE));
	off_ = 0;
	prove_ = false;
}
//words from who knows where into the pipe : read once each , all at once if one of them is wanted besides at most , no load over another
static void t_copies()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	for (u32 k = 0; k < 4; k++)
	{
		//(so many live on from the second on , the first the pipe can go on with . 3 : another load in between)
		u32 c[15];
		c[0] = DI(15, 4, 0, 0xCC01);
		for (u32 i = 0; i < 6; i++)
		{
			const u32 r = i && i <= k % 3 ? 8 + i : 12;
			c[1 + 2 * i] = DI(32, r, 3, 4 * i);
			c[2 + 2 * i] = DI(36, r, 4, -0x8000);
		}
		//(behind the third word)
		memmove(c + 8, c + 7, 6 * 4);
		c[7] = k == 3 ? DI(32, 5, 3, 0x20) : NOP;
		c[14] = BLR;
		const reg_v in[] = { { 3, T_DATA } };
		CHECK(SAME(c, in, 0, 0));
		u32 n = 0;
		for (const char* p = fin; (p = strstr(p, "a32_hld32")); p++)
			n++;
		const bool cp = strstr(fin, "a32_gpcp") != 0;
		CHECK(cp == (k < 2) && n == (cp ? 2u : k == 2 ? 6u
		                                              : 7u));
		CHECK((strstr(fin, "a32_gpcpw") != 0) == (k == 1));
	}
	//nine : one (it opens the pipe) and eight . the third is another value (over it) , the fifth is wanted besides ; at an address that is known : a load for that
	for (u32 k = 0; k < 4; k++)
	{
		u32 c[22];
		c[0] = k == 3 ? DI(15, 3, 0, 0x8010) : NOP;
		c[1] = DI(15, 4, 0, 0xCC01);
		for (u32 i = 0; i < 9; i++)
		{
			const u32 r = k > 1 && i == 4 ? 9 : 12;
			c[2 + 2 * i] = DI(32, r, 3, 8 + 4 * i);
			c[3 + 2 * i] = DI(36, k && i == 2 ? 6 : r, 4, -0x8000);
		}
		c[20] = LI(12, 0);
		c[21] = BLR;
		const reg_v in[] = { { 3, T_DATA }, { 6, 0x1111 } };
		memset(cb_n, 0, sizeof(cb_n));
		prove_ = k == 3;
		CHECK(SAME(c, in, 0, 0) && cb_n[0] == 8 && cb_n[3] == (k != 0));
		u32 n = 0;
		for (const char* p = fin; (p = strstr(p, "a32_hld32")); p++)
			n++;
		CHECK(n == (k == 3 ? 2u : 1u) && (strstr(fin, "a32_gpcpw") != 0) == (k == 2));
	}
	prove_ = false;
	//.. two of the eight by an fpr , the caller has them as doubles
	{
		u32 c[21];
		c[0] = DI(15, 4, 0, 0xCC01);
		for (u32 i = 0; i < 9; i++)
		{
			const bool fl = i == 3 || i == 6;
			c[1 + 2 * i] = DI(fl ? 48 : 32, fl ? i : 12, 3, 8 + 4 * i);
			c[2 + 2 * i] = DI(fl ? 52 : 36, fl ? i : 12, 4, -0x8000);
		}
		c[19] = LI(12, 0);
		c[20] = BLR;
		const reg_v in[] = { { 3, T_DATA } };
		const bool fast = jit_fp_fast;
		jit_fp_fast = false;
		CHECK(SAME(c, in, 0, 0) && !strstr(fin, "a32_gpcps"));
		jit_fp_fast = true;
		memset(cb_n, 0, sizeof(cb_n));
		CHECK(SAME(c, in, 0, 0) && cb_n[0] == 8 && strstr(fin, "a32_gpcps"));
		jit_fp_fast = fast;
	}
	rt_fm_on = fm;
}
//integers : bits known over blocks , ca in the host's flags , a pointer for one access
static void t_ints()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
#if NGC_JIT_A32
	u32 mid = 0;
#endif
	const auto had = [](const char* s) { return strstr(fin, s) != 0; };
	//a half (k 1 : a word , 2 : a half w/ its sign) , & 0xFFFF behind a branch
	for (u32 k = 0; k < 3; k++)
		for (u32 r4 = 0; r4 < 2; r4++)
		{
			const u32 l = k == 2 ? 42 : k ? 32
			                              : 40;
			const u32 c[] = { DI(l, 5, 3, 6), DI(11, 0, 4, 0), BC(4, 2, 3), LI(5, 0), BLR, DI(28, 5, 5, 0xFFFF), DI(14, 5, 5, 1), LI(0, 0), BLR };
			const reg_v in[] = { { 3, T_DATA + (k == 1 ? 2 : 0) }, { 4, r4 } };
			kb_n = 0;
			CHECK(SAME(c, in, 0, 0) && kb_n == (k == 0));
			kb_n = 0;
			CHECK(SAME(c, in, 0, ANP_KNOWN) && !kb_n);
#if NGC_JIT_A32
			CHECK(!native(c, sizeof(c) / 4, in, 2, 0, &mid));
#endif
		}
	//r5 r6 - r7 r8 , + r9 r10 , + ca ; k 1 : a compare somebody wants in between
	static const u32 v[] = { 0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF };
	for (u32 k = 0; k < 2; k++)
		for (u32 i = 0; i < 625; i++)
		{
			const u32 c[] = { DAB(31, 11, 8, 6, 8), k ? DI(11, 4, 6, 1) : NOP, DAB(31, 12, 7, 5, 136), DAB(31, 11, 11, 10, 10), DAB(31, 12, 12, 9, 138), DAB(31, 3, 12, 0, 202), BLR };
			const reg_v in[] = { { 5, v[i % 5] }, { 6, v[i / 5 % 5] }, { 7, v[i / 25 % 5] }, { 8, v[i / 125] }, { 9, v[i % 3 + 1] }, { 10, v[i % 4 + 1] } };
			if (i % 7 && i > 30)
				continue;
			cb_n[4] = 0;
			CHECK(SAME(c, in, 0, 0) && cb_n[4] >= 2);
#if NGC_JIT_A32
			CHECK(!native(c, sizeof(c) / 4, in, 6, 0, &mid));
#endif
			cb_n[4] = 0;
			CHECK(SAME(c, in, 0, ANP_CARRY) && !cb_n[4]);
		}
	//what the two rest on , planted : a mask that is needed , gone ; another carry than ca
	{
		const u32 c[] = { DI(42, 6, 3, 6), DI(28, 6, 5, 0xFFFF), LI(0, 0), BLR };
		const reg_v in[] = { { 3, T_DATA } };
		spoil_ = [](nfn& f) {
			for (u32 i = 0; i < f.nseq; i++)
				if (const u32 id = f.seq[i]; f.n[id].op == OP_a32_ubfx && f.aux[id] == 0x1000)
				{
					f.aux[id] = 0x1F00;
					return true;
				}
			return false;
		};
		SAME(c, in, 0, 0);
		const u32 d[] = { DAB(31, 11, 8, 6, 8), DAB(31, 12, 7, 5, 136), BLR };
		spoil_ = [](nfn& f) {
			for (u32 i = 0; i < f.nseq; i++)
				if (const u32 id = f.seq[i]; f.n[id].op == OP_a32_cmp && f.n[id].a[1] == mk_imm(1))
				{
					f.n[id].a[1] = mk_imm(0);
					return true;
				}
			return false;
		};
		SAME(d, in, 0, ANP_CARRY);
		//(the rule : another sum's C)
		spoil_ = [](nfn& f) {
			for (u32 i = 0; i < f.nseq; i++)
				if (const u32 id = f.seq[i]; f.n[id].op == OP_a32_sbcs)
				{
					f.n[id].op = OP_a32_adcs;
					return true;
				}
			return false;
		};
		SAME(d, in, 0, 0);
		spoil_ = 0;
	}
	//addic r5 , three times around , its ca wanted behind the loop (k 1 : and in it)
	for (const s32 by : { -1, 1, 7, -0x8000 })
		for (const u32 r5 : { 0u, 1u, 2u, 3u, 4u, 0xFFFFFFFCu, 0xFFFFFFFDu, 0xFFFFFFFEu, 0xFFFFFFF0u, 0x10000u, 0x18000u, 0x80000000u })
			for (u32 k = 0; k < 2; k++)
			{
				const u32 c[] = { LI(0, 3), DAB(31, 0, 9, 0, 467), DI(12, 5, 5, by & 0xFFFF), k ? DAB(31, 6, 6, 7, 138) : DI(14, 6, 6, 5), BC(16, 0, -2), DAB(31, 4, 6, 5, 138), LI(0, 0), BLR };
				const reg_v in[] = { { 5, r5 }, { 6, 0x1234 }, { 7, 0xFFFF0000 } };
				ca_n = 0;
				CHECK(SAME(c, in, 0, 0) && ca_n == !k);
#if NGC_JIT_A32
				CHECK(!native(c, sizeof(c) / 4, in, 3, 0, &mid));
#endif
				ca_n = 0;
				CHECK(SAME(c, in, 0, ANP_CARRY) && !ca_n);
				//(planted : of another sum)
				if (k || r5 != 3)
					continue;
				spoil_ = [](nfn& f) {
					for (u32 i = 0; i < f.nseq; i++)
						if (const u32 id = f.seq[i]; f.n[id].op == OP_a32_setcc && (u32)imm_val(f.n[id].a[0]) == AC_CS)
						{
							f.n[id].a[0] = mk_imm(AC_CC);
							return true;
						}
					return false;
				};
				SAME(c, in, 0, ANP_FOLD);
				spoil_ = 0;
			}
	//srwi. r5 , r4 , 4 ; beq
	for (const u32 r4 : { 0u, 15u, 16u, 0xF0000000u })
	{
		const u32 c[] = { DAB(21, 4, 5, 28, 0) | 4 << 6 | 31 << 1 | 1, BC(12, 2, 2), DI(14, 5, 5, 3), BLR };
		const reg_v in[] = { { 4, r4 } };
		CHECK(SAME(c, in, 0, 0) && had("a32_lsrs"));
#if NGC_JIT_A32
		CHECK(!native(c, sizeof(c) / 4, in, 1, 0, &mid));
#endif
		CHECK(SAME(c, in, 0, ANP_CARRY) && !had("a32_lsrs"));
	}
	//a float by itself ; words : the sum stays in its segment , goes into the next , around 0
	for (const u32 r3 : { T_DATA, 0xC0000020u, 0x7FFFFFF8u, 0xBFFFFFF8u, 0xFFFFFFF8u })
		for (u32 k = 0; k < 3; k++)
		{
			const u32 c[] = { k == 2 ? DI(36, 4, 3, 0x10) : NOP, k ? DI(32, 5, 3, 0x10) : DI(48, 1, 3, 0), k ? DI(32, 6, 3, 0x24) : DI(52, 1, 7, 0), DI(14, 3, 3, 1), BLR };
			const reg_v in[] = { { 3, k ? r3 : r3 + 0x10 }, { 7, T_DATA + 0x30 } };
			CHECK(SAME(c, in, 0, 0) && had("a32_hptr"));
#if NGC_JIT_A32
			CHECK(!native(c, sizeof(c) / 4, in, 2, 0, &mid));
#endif
			CHECK(SAME(c, in, 0, ANP_NEAR) && had("a32_hptr") == (k != 0));
		}
	rt_fm_on = fm;
}
#if NGC_JIT_A32
//r3 = r3->next ; r4 = r3->regs , 0(r4) read three times a round , a test at the head : one of them is the dsp's mail , a read of it
//changes it . by the code and the interpreter in turns
static void t_device()
{
	const u32 code[] = {
		LI(5, 4),
		DAB(31, 5, 9, 0, 467),//mtctr r5
		DI(32, 8, 4, 0),//2
		DAB(31, 9, 9, 8, 266),
		DI(32, 10, 4, 0),
		DAB(31, 11, 11, 10, 266),
		DI(32, 12, 4, 0),
		DAB(31, 7, 7, 12, 266),
		DI(32, 3, 3, 12),
		DI(32, 4, 3, 8),
		BC(16, 0, -8),
		BLR
	};
	const u32 n = sizeof(code) / 4;
	for (u32 i = 0; i < n; i++)
		g_w32((T_CODE & 0x01FFFFFF) + 4 * i, code[i]);
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = T_CODE;
	s.size = 4 * n;
	s.kind = AX_TEXT;
	p.entry = T_CODE;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
	memset(&sh_n, 0, sizeof(sh_n));
	nfn f;
	f.ar = ar;
	void* const mp = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(mp != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)mp, 1 << 16, (u64)(uintptr_t)mp);
	const bool ok = aot_ir(f, p, aot_fn_at(p, T_CODE), 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0) && an_add(m, f, 0) && an_link(m, T_CODE, n);
	CHECK(ok && sh_n.chk && !sh_n.front && sh_n.load);
	__builtin___clear_cache((char*)mp, (char*)mp + m.c.len);
	//(in front of the test , not behind it)
	u32 no = 0;
	for (u32 b = 0; b < f.nb; b++)
		no += (f.b[b].fl & BF_NOENT) != 0;
	CHECK(no);
	bool ent = false;
	for (u32 i = 0; i < m.res.n; i++)
		ent |= m.res[i].gpc == T_CODE + 8;
	CHECK(ent);
	for (u32 dev = 0; dev < 2; dev++)
	{
		u32 r[2][3], in = 0;
		for (u32 k = 0; k < 2 && ok; k++)
		{
			//(ram first , so that the code is in the loop . who comes in and finds a device goes out again where it was , the
			//interpreter does that round)
			const reg_v st[] = { { 3, T_DATA }, { 4, T_DATA + 0x80 } };
			start(st, 2);
			for (u32 i = 0; i < 6; i++)
			{
				g_w32((T_DATA & 0x01FFFFFF) + 16 * i + 12, T_DATA + 16 * (i + 1));
				g_w32((T_DATA & 0x01FFFFFF) + 16 * i + 8, dev && i == 1 ? 0xCC005004 : dev && i == 2 ? 0xCC00500C
				                                                                                     : T_DATA + 0x80);
			}
			dspif_mail_set(0x12345678);
			for (u32 q = 0; gc_ctx()->pc != T_STOP && q < 1000; q++)
			{
				const u32 was = gc_ctx()->pc;
				if (!k && an_run(m))
				{
					in++;
					if (gc_ctx()->pc != was)
						continue;
				}
				irint_interp_blk();
			}
			CHECK(gc_ctx()->pc == T_STOP);
			r[k][0] = gc_ctx()->gpr[9];
			r[k][1] = gc_ctx()->gpr[11];
			r[k][2] = gc_ctx()->gpr[7];
		}
		CHECK(!memcmp(r[0], r[1], sizeof(r[0])) && (r[0][0] + 2 != r[0][1]) == dev && in == (dev ? 4u : 1u));
		if (memcmp(r[0], r[1], sizeof(r[0])))
			printf("  device : reads %08X %08X %08X , the interpreter's %08X %08X %08X\n", r[0][0], r[0][1], r[0][2], r[1][0], r[1][1], r[1][2]);
	}
	an_free(m);
	munmap(mp, 1 << 16);
	aot_prog_free(p);
	aot_config_free(c);
}
#endif
//random ints : carries , masks , loads of bytes and halves , ways around a few , loops . NGC_INTS_N=<n> programs from NGC_INTS_BASE=<n> on
static u32 rn(u32 n)
{
	return fz_rnd() % n;
}
#define RLW(po, s, a, sh, mb, me, rc) ((u32)(po) << 26 | (s) << 21 | (a) << 16 | (sh) << 11 | (mb) << 6 | (me) << 1 | (rc))
static u32 int_insn(u32 w)
{
	const u32 d = 4 + rn(7), a = 4 + rn(7), b = 4 + rn(7), rc = rn(3) == 0;
	static const s32 im[] = { 1, -1, 0, 2, 7, -8, 0x7FFF, -0x8000 };
	const u32 i = (u32)im[rn(8)];
	if (w == 0)//carry heavy
		switch (rn(12))
		{
		case 0:
		case 1:
			return DAB(31, d, a, b, 10) | rc;
		case 2:
		case 3:
			return DAB(31, d, a, b, 138) | rc;
		case 4:
			return DAB(31, d, a, b, 8) | rc;
		case 5:
			return DAB(31, d, a, b, 136) | rc;
		case 6:
			return DI(12, d, a, i);
		case 7:
			return DI(13, d, a, i);
		case 8:
			return DI(8, d, a, i);
		case 9:
			return DAB(31, d, a, 0, rn(2) ? 202 : 234) | rc;
		case 10:
			return DAB(31, d, a, 0, rn(2) ? 200 : 232) | rc;
		case 11:
			return DAB(31, d, a, rn(32), 824) | rc;
		}
	if (w == 1)//masks
		switch (rn(13))
		{
		case 0:
			return DI(28, d, a, rn(2) ? 0xFF : rn(2) ? 0xFFFF
			                                         : fz_rnd());
		case 1:
			return RLW(21, d, a, 0, rn(2) ? 24 : 16, 31, rc);
		case 2:
			return RLW(21, d, a, rn(32), rn(32), rn(32), rc);
		case 3: {
			const u32 n = 1 + rn(31);
			return RLW(21, d, a, 32 - n, n, 31, rc);
		}
		case 4:
			return RLW(20, d, a, rn(32), rn(32), rn(32), rc);
		case 5:
			return DI(34, d, 3, rn(64));
		case 6:
			return DI(40, d, 3, 2 * rn(32));
		case 7:
			return DI(42, d, 3, 2 * rn(32));
		case 8:
			return DAB(31, d, a, 0, rn(2) ? 922 : 954) | rc;
		case 9:
			return DAB(31, d, a, 0, 26) | rc;
		case 10:
			return DAB(31, d, a, b, rn(2) ? 444 : 316) | rc;
		case 11:
			return DAB(31, d, a, b, rn(2) ? 28 : 60) | rc;
		case 12:
			return DI(24, d, a, rn(2) ? 0xFF : fz_rnd());
		}
	switch (rn(11))
	{
	case 0:
		return DI(32, d, 3, 4 * rn(64));
	case 1:
		return DI(36, d, 3, 4 * rn(64));
	case 2:
		return DI(38, d, 3, rn(256));
	case 3:
		return DI(44, d, 3, 2 * rn(128));
	case 4:
		return DI(11, rn(3) << 2, a, rn(2) ? 0 : i);
	case 5:
		return DI(10, rn(3) << 2, a, rn(3));
	case 6:
		return DI(14, d, a, i);
	case 7:
		return DAB(31, d, a, b, 266) | rc;
	case 8:
		return DAB(31, d, a, b, 40) | rc;
	case 9:
		return DAB(31, d, a, b, 235) | rc;
	case 10:
		return DAB(31, d, a, 0, 104) | rc;
	}
	return NOP;
}
static void t_ints_rnd()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	const u32 N = getenv("NGC_INTS_N") ? (u32)atoi(getenv("NGC_INTS_N")) : 300, base = getenv("NGC_INTS_BASE") ? (u32)atoi(getenv("NGC_INTS_BASE")) : 1;
	u32 bad = 0, kb = 0, cb = 0, ca = 0, nb_ = 0;
	static const u32 v[] = { 0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFF, 0xFFFF, 0xFFFFFFFE, 0x10000 };
	for (u32 k = 0; k < N && bad < 6; k++)
	{
		fz_seed((base + k) * 2654435761u | 1);
		u32 c[80], n = 0;
		const u32 mix = rn(4);
		const auto some = [&](u32 m) {
			for (u32 i = 0; i < m; i++)
			{
				if (rn(8) == 0)
				{
					//a few over : bc on cr
					const u32 by = 2 + rn(3);
					c[n++] = BC(rn(2) ? 12 : 4, rn(3) * 4 + rn(3), by);
					for (u32 q = 1; q < by; q++)
						c[n++] = int_insn(rn(3));
					i += by;
					continue;
				}
				const u32 r = rn(10);
				c[n++] = int_insn(mix == 0 ? (r < 7 ? 0 : 2) : mix == 1 ? (r < 7 ? 1 : 2)
				                                                        : rn(3));
			}
		};
		some(rn(6));
		const u32 loops = rn(3);
		for (u32 l = 0; l < loops; l++)
		{
			c[n++] = LI(0, 1 + rn(4));
			c[n++] = DAB(31, 0, 9, 0, 467);
			const u32 t = n;
			some(1 + rn(9));
			c[n] = BC(16, 0, (s32)t - (s32)n);
			n++;
			some(rn(5));
		}
		c[n++] = DAB(31, 11, 9, 0, 202);//addze r11 , r9
		c[n++] = LI(0, 0);
		c[n++] = BLR;
		reg_v in[8] = { { 3, T_DATA } };
		for (u32 i = 0; i < 7; i++)
			in[i + 1] = { 4 + i, rn(3) ? v[rn(9)] : fz_rnd() };
		kb_n = 0;
		cb_n[4] = 0;
		ca_n = 0;
		const int f0 = fails;
		bool ok = same(c, n, in, 8, 0, 0) && fails == f0;
		kb += kb_n;
		cb += cb_n[4];
		ca += ca_n;
		nb_++;
#if NGC_JIT_A32
		u32 mid = 0;
		ok = ok && !native(c, n, in, 8, 0, &mid);
#endif
		if (!ok)
		{
			bad++;
			printf("  aot_share : random program %u bad ; w/o known carry near : ", base + k);
			printf("%s\n", same(c, n, in, 8, 0, ANP_KNOWN | ANP_CARRY | ANP_NEAR) ? "right" : "bad");
			for (u32 i = 0; i < n; i++)
				printf("%08X ", c[i]);
			printf("\n");
		}
	}
	printf("  aot_share : random ints : %u programs , %u bad ; masks %u carries %u behind loops %u\n", nb_, bad, kb, cb, ca);
	CHECK(!bad && (getenv("NGC_INTS_N") || (kb && cb && ca)));
	rt_fm_on = fm;
}
//a mask of what has those bits 0 anyway , one after the other and the two in one : the checker has one name for them (right code was
//refused , rlwimi of a cntlzw in a loop)
static void t_masks()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	static const u32 c[] = { 0x7CA70034, LI(0, 3), DAB(31, 0, 9, 0, 467), 0x7D252850, NOP, NOP, 0x910300FC, NOP, 0x7C884A78, 0x50EAC522, 0x5149C0D3, 0x4200FFE8, LI(0, 0), BLR };
	for (u32 k = 0; k < 9; k++)
	{
		const reg_v in[] = { { 3, T_DATA - 192 + 4 * (k & 3) }, { 4, 0x12345678 * k }, { 5, k < 2 ? k : ~0u >> 3 * k }, { 8, 77 }, { 10, 0x9ABCDEF1 * k } };
		CHECK(SAME(c, in, 0, 0));
		CHECK(SAME(c, in, 0, ANP_KNOWN | ANP_CARRY | ANP_NEAR));
#if NGC_JIT_A32
		u32 mid = 0;
		CHECK(!native(c, sizeof(c) / 4, in, 5, 0, &mid));
#endif
	}
	rt_fm_on = fm;
}
//---- asked for early ---- (aot_ahead.cpp)
//each bit of the words of those rows : another one is refused
static u32 ah_bits, ah_by;
static void ah_spoil(const nfn& f, const av_code& c)
{
	const av_taps was = av_tap;
	av_tap = { 0, 0, 0 };
	std::vector<u8> p(c.p + c.at, c.p + c.at + c.len);
	av_code x = c;
	x.p = p.data() - c.at;
	char e[512];
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b), at = c.boff[b]; i < blk_lim(f, b) && f.rpoi[b] != NIR_NOBLK; i++)
		{
			const u32 id = f.seq[i], to = c.rend[id];
			if (f.n[id].op == OP_a32_ahead || f.n[id].op == OP_a32_pld)
				for (u32 a = at; a < to; a += 4)
					for (u32 k = 0; k < 32; k++)
					{
						//(flags nobody asks for ; where a distance of 0 goes)
						u32 w;
						memcpy(&w, &p[a - c.at], 4);
						ad_insn i;
						const bool is = ad_decode(w, &i);
						if (is && ((k == 20 && (i.op == AI_DP || i.op == AI_MLA)) || ((k == 21 || k == 23 || k == 24) && (i.op == AI_LDR || i.op == AI_PLD) && !i.imm)))
							continue;
						p[a - c.at + k / 8] ^= 1 << (k & 7);
						ah_bits++;
						if (av_check(f, x, e, sizeof(e)) && ah_by++ < 8)
							printf("  ahead : +%X , bit %u of %02X%02X%02X%02X : nobody minds\n", a - c.at, k, p[a - c.at + 3], p[a - c.at + 2], p[a - c.at + 1], p[a - c.at]);
						p[a - c.at + k / 8] ^= 1 << (k & 7);
					}
			at = to;
		}
	av_tap = was;
}
static u32 rows_of(const char* op)
{
	u32 n = 0;
	for (const char* p = fin; (p = strstr(p, op)); p++)
		n++;
	return n;
}
#define T_LIST (T_DATA + 0x80)
#define MULLI(d, a, i) DI(7, d, a, i)
#define SLWI(d, s, n) (21u << 26 | (s) << 21 | (d) << 16 | (n) << 11 | (31 - (n)) << 1)
#define BDNZ(by) BC(16, 0, by)
static u32 lsize_;//of the list's numbers
static f32 num_;
static void a_list()
{
	for (u32 i = 0; i < 16; i++)
		if (const u32 a = (T_LIST & 0x01FFFFFF) + i * lsize_, v = (i * 5) & 7; lsize_ == 4)
			g_w32(a, v);
		else
			for (u32 k = 0; k < lsize_; k++)
				g_w8(a + k, k + 1 == lsize_ ? (u8)v : 0);
	u32 x;
	memcpy(&x, &num_, 4);
	g_w32(T_DATA & 0x01FFFFFF, x);
}
static void t_ahead()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	more_ = a_list;
	prove_ = true;
	av_tap = { 0, ah_spoil, 0 };
	ah_bits = ah_by = 0;
	//base + list[i] * k : loads , numbers , sizes
	static const struct
	{
		u32 ld, by;
	} ls[] = { { 42, 2 }, { 40, 2 }, { 34, 1 }, { 32, 4 } };
	static const u32 ks[] = { 16, 32, 36, 40, 44, 56, 76, 120, 1000, 4095 };
	static const reg_v in[] = { { 3, 12 }, { 4, T_LIST }, { 5, T_DATA + 0x10 } };
	u32 n = 0;
	for (const auto& l : ls)
		for (const u32 k : ks)
			for (u32 way = 0; way < 4; way++)
			{
				lsize_ = l.by;
				const u32 far = k < 36 ? k - 4 : 32;
				const u32 code[] = {
					DAB(31, 3, 9, 0, 467),//mtctr r3
					way == 2 ? DAB(31, 3, 9, 0, 467) : NOP,
					DI(l.ld, 6, 4, 0),//2
					k & (k - 1) ? MULLI(6, 6, k) : SLWI(6, 6, (u32)__builtin_ctz(k)),
					DAB(31, 7, 5, 6, 266),
					DI(32, 8, 7, 0),
					way == 1 ? NOP : DI(32, 9, 7, far),
					DAB(31, 10, 10, 8, 266),
					DI(14, 4, 4, l.by),
					way == 3 ? DI(44, 3, 5, 0x60) : NOP,//sth , elsewhere
					BDNZ(-8),
					BLR
				};
				const bool ok = SAME(code, in, 0, 0) && left == EK_RET;
				const u32 want = k >= 32, lines = rows_of("a32_ahead");
				n++;
				if (!ok || ah_n[0] != want || lines != want || ah_n[1])
				{
					fails++;
					printf("FAIL t_ahead : load %u by %u way %u : %s , %u asked for , %u rows , %u steps\n", l.ld, k, way, ok ? "the same" : "not the same", ah_n[0], lines, ah_n[1]);
				}
			}
	lsize_ = 2;
	const auto mk = [](u32 k, u32 ctr, std::vector<u32>& c) {
		c = { LI(3, ctr), DAB(31, 3, 9, 0, 467), DI(42, 6, 4, 0), MULLI(6, 6, k), DAB(31, 7, 5, 6, 266), DI(32, 8, 7, 0), DAB(31, 10, 10, 8, 266), DI(14, 4, 4, 2), BDNZ(-6), BLR };
	};
	std::vector<u32> c;
	//a table's address is the base
	const u32 tab[] = { LI(3, 12), DAB(31, 3, 9, 0, 467), DI(15, 5, 0, T_DATA >> 16), DI(14, 5, 5, 0x10), DI(42, 6, 4, 0), MULLI(6, 6, 40), DAB(31, 7, 5, 6, 266), DI(32, 8, 7, 0), DI(32, 9, 7, 36), DAB(31, 10, 10, 8, 266), DI(14, 4, 4, 2), BDNZ(-7), BLR };
	CHECK(SAME(tab, in, 0, 0) && ah_n[0] == 1 && rows_of("a32_ahead") == 1);
	//bytes far from the pointer : as far as a load reaches , there and 3 on ; not one more (the row has 13 bits for it)
	for (const s32 d : { 4091, 4092, 4093, 4094, 4095, -4090, -4096 })
	{
		lsize_ = 1;
		const u32 code[] = { DAB(31, 3, 9, 0, 467), NOP, DI(34, 11, 4, 0), DI(34, 6, 4, d), MULLI(6, 6, 40), DAB(31, 7, 5, 6, 266), DI(32, 8, 7, 0), DAB(31, 10, 10, 8, 266), DAB(31, 10, 10, 11, 266), DI(14, 4, 4, 1), BDNZ(-8), BLR };
		const reg_v at[] = { { 3, 12 }, { 4, T_LIST - d }, { 5, T_DATA + 0x10 } };
		const u32 want = d <= 4092;
		const bool ok = SAME(code, at, 0, 0);
		if (!ok || ah_n[0] != want)
			printf("  a byte at %d : %s , %u asked for\n", d, ok ? "the same" : "not the same", ah_n[0]);
		CHECK(ok && ah_n[0] == want);
	}
	lsize_ = 2;
	//its number loaded again behind a store : one element
	const u32 dbl[] = { DAB(31, 3, 9, 0, 467), NOP, DI(42, 6, 4, 0), MULLI(6, 6, 40), DAB(31, 7, 5, 6, 266), DI(32, 8, 7, 0), DI(44, 3, 5, 0x60), DI(42, 6, 4, 0), MULLI(6, 6, 40), DAB(31, 7, 5, 6, 266), DI(32, 9, 7, 36), DAB(31, 10, 10, 8, 266), DI(14, 4, 4, 2), BDNZ(-11), BLR };
	CHECK(SAME(dbl, in, 0, 0) && ah_n[0] == 1);
	//says itself that it is short
	mk(40, 7, c);
	CHECK(same(c.data(), (u32)c.size(), in, 3, 0, 0) && !ah_n[0]);
	mk(40, 12, c);
	CHECK(same(c.data(), (u32)c.size(), in, 3, 0, 0) && ah_n[0] == 1 && strstr(txt, " = ahead "));
	CHECK(same(c.data(), (u32)c.size(), in, 3, 0, ANP_AHEAD) && !ah_n[0] && !strstr(txt, "ahead"));

	//steps : a load by 32 or more , up and down ; a store alone , less
	static const struct
	{
		s32 by;
		u32 op, rows;
	} st[] = { { 32, 32, 1 }, { 76, 32, 1 }, { -64, 32, 1 }, { 28, 32, 0 }, { 32, 36, 0 }, { 1500, 32, 1 }, { 2400, 32, 0 } };
	static const reg_v on[] = { { 3, 9 }, { 4, T_DATA + 0x8000 } };
	for (const auto& s : st)
	{
		const u32 code[] = {
			DAB(31, 3, 9, 0, 467),
			NOP,
			DI(s.op, 8, 4, 0),//2
			DI(s.op, 9, 4, 4),
			DAB(31, 10, 10, 8, 266),
			DI(14, 4, 4, s.by),
			BDNZ(-4),
			BLR
		};
		CHECK(SAME(code, on, 0, 0) && ah_n[1] == s.rows && rows_of("a32_pld") == s.rows && !ah_n[0]);
		if (ah_n[1] != s.rows)
			printf("  step %d : %u\n", s.by, ah_n[1]);
		CHECK(SAME(code, on, 0, ANP_STRIDES) && !ah_n[1]);
	}
	//two words far apart , nothing of what is between ; all of 76 bytes
	u32 two[] = { DAB(31, 3, 9, 0, 467), DI(32, 8, 4, 0), DI(32, 9, 4, 200), DAB(31, 10, 10, 8, 266), DI(14, 4, 4, 808), BDNZ(-4), BLR };
	CHECK(SAME(two, on, 0, 0) && ah_n[1] == 1 && rows_of("a32_pld") == 2);
	std::vector<u32> row = { DAB(31, 3, 9, 0, 467) };
	for (u32 i = 0; i < 19; i++)
		row.push_back(DI(32, 8, 4, 4 * i));
	for (const u32 x : { DI(14, 4, 4, 76), BDNZ(-20), BLR })
		row.push_back(x);
	CHECK(same(row.data(), (u32)row.size(), on, 2, 0, 0) && ah_n[1] == 1 && rows_of("a32_pld") == 3);
	//all of 64 bytes , of 32 : the next step asks for the last line ; a double's two words , by 808 w/ another that is too far : one line
	row.erase(row.begin() + 17, row.begin() + 20);
	row[17] = DI(14, 4, 4, 64);
	row[18] = BDNZ(-17);
	CHECK(same(row.data(), (u32)row.size(), on, 2, 0, 0) && ah_n[1] == 1 && rows_of("a32_pld") == 2);
	row[17] = DI(14, 4, 4, 32);
	CHECK(same(row.data(), (u32)row.size(), on, 2, 0, 0) && ah_n[1] == 1 && rows_of("a32_pld") == 1);
	u32 dw[] = { DAB(31, 3, 9, 0, 467), DI(50, 1, 4, 0), DI(50, 2, 4, 808), DI(14, 4, 4, 1616), BDNZ(-3), BLR };
	CHECK(SAME(dw, on, 0, 0) && ah_n[1] == 1 && rows_of("a32_pld") == 1);
	//a loop around it : a word further on each time (a matrix by its columns) , a line further on , the same place ; the walk says how long
	//it is or doesn't
	static const struct
	{
		u32 out, n, rows;
	} ag[] = { { 4, 20, 0 }, { 4, 0, 0 }, { (u32)-8, 20, 0 }, { 32, 20, 1 }, { 404, 0, 1 }, { 0, 20, 0 }, { 0, 0, 1 }, { 4, 600, 1 }, { 0, 600, 1 } };
	for (const auto& a : ag)
	{
		const u32 code[] = {
			LI(6, 3),
			DI(14, 7, 4, 0),//1
			a.n ? LI(8, a.n) : DI(14, 8, 3, 0),
			DI(32, 9, 7, 0),//3
			DAB(31, 10, 10, 9, 266),
			DI(14, 7, 7, 76),
			DI(13, 8, 8, -1),//addic.
			BC(4, 2, -4),
			a.out ? DI(14, 4, 4, a.out) : NOP,
			DI(13, 6, 6, -1),
			BC(4, 2, -9),
			BLR
		};
		CHECK(SAME(code, on, 0, 0) && ah_n[1] == a.rows && rows_of("a32_pld") == a.rows);
		if (ah_n[1] != a.rows)
			printf("  by %d , %u times : %u\n", (s32)a.out, a.n, ah_n[1]);
	}
	CHECK(ah_bits > 5000 && !ah_by);
	printf("  aot_share : %u loops by a list , %u bits of their code and the steps' changed , %u not seen\n", n, ah_bits, ah_by);

	//a single == a number
	floats_ = nums_ = true;
	static const struct
	{
		f32 v;
		u32 bc, k, n;
		u64 no;
	} cs[] = { { 2, BC(4, 2, 2), 40, 1, 0 }, { 2, BC(12, 2, 2), 40, 1, 0 }, { -11, BC(4, 2, 2), 36, 1, 0 }, { 0.1f, BC(4, 2, 2), 36, 1, 0 }, { 0, BC(4, 2, 2), 40, 0, 0 }, { -0.f, BC(4, 2, 2), 40, 0, 0 }, { __builtin_nanf(""), BC(4, 2, 2), 40, 0, 0 }, { 2, BC(4, 0, 2), 40, 0, 0 }, { 2, BC(4, 2, 2), 16, 0, 0 }, { 2, BC(4, 2, 2), 40, 0, ANP_CMPK }, { 2, BC(4, 2, 2), 40, 0, ANP_AHEAD } };
	for (const auto& x : cs)
	{
		num_ = x.v;
		const u32 code[] = {
			DAB(31, 3, 9, 0, 467),
			DI(15, 12, 0, T_DATA >> 16),//lis
			DI(48, 1, 12, T_DATA & 0xFFFF),//lfs f1
			DI(42, 6, 4, 0),//3
			MULLI(6, 6, x.k),
			DAB(31, 7, 5, 6, 266),
			DI(48, 0, 7, 0),
			DI(32, 9, 7, 4),
			63u << 26 | 0u << 16 | 1u << 11,//fcmpu cr0 , f0 , f1
			x.bc,
			DAB(31, 10, 10, 9, 266),
			DI(14, 4, 4, 2),
			BDNZ(-9),
			DI(48, 0, 12, T_DATA & 0xFFFF),
			DI(11, 0, 3, 0),
			BLR
		};
		start(in, 3);
		cmpk_n = 0;
		CHECK(SAME(code, in, AA_ROOT_CONSTS, x.no) && cmpk_n == x.n && ((used_ & AA_ROOT_CONSTS) != 0) == (x.n != 0));
		if (cmpk_n != x.n)
			printf("  == %g by %u : %u\n", x.v, x.k, cmpk_n);
		off_ = AA_ROOT_CONSTS;
		cmpk_n = 0;
		CHECK(SAME(code, in, AA_ROOT_CONSTS, x.no) && !cmpk_n);
		off_ = 0;
	}
	av_tap = { 0, 0, 0 };
	more_ = 0;
	floats_ = nums_ = prove_ = false;
	rt_fm_on = fm;
}
static int t_aot_share()
{
	fails = 0;
	gc_context keep = *gc_ctx();
	const bool fast = jit_fp_fast, val = jit_debug.validate, board = jit_board;
	const u8 fm = rt_fm_on;
	jit_fp_fast = jit_debug.validate = jit_board = true;
	rt_fm_on = 0;//(--cpu jit has it : P_cse shares loads then , P_share finds them gone)
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->fpscr = 0;//(traps on , from who ran before : floats are the interpreter's then)
	gc_ctx()->spr_gqr[0] = 0;//(p.gqr_boot)
	mtag_gqr_changed();
	mtag_update();
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	t_masks();
	t_ints_rnd();
	t_down();
	t_steps();
	t_low();
	t_loads();
	t_pairs();
	t_many();
	t_singles();
	t_stay();
	t_miss();
	t_front();
	t_values();
	t_unswitch();
	t_frame();
	t_copies();
	t_ints();
	t_ahead();
#if NGC_JIT_A32
	t_device();
#endif
	nir_arena_free(ar);
	nir_arena_free(ar2);
	jit_fp_fast = fast;
	jit_debug.validate = val;
	jit_board = board;
	rt_fm_on = fm;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
	return fails;
}
UNIT_TEST(aot_share, t_aot_share);
#endif
