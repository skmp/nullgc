//the program layer of nullGC --analyze (NGC_AOT , docs/dynarec/AOT.md) : functions , blocks , jump tables , calls that never
//return , the config's part in it , and the facts of aot_facts : by hand on small programs , and on random ones against
//the interpreter , insn by insn . every guest program is made here
#include "unit.h"
#if NGC_AOT
#include "jit_fuzz.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/cpu_ops.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot.h"
#include "gc/aot/aot_nat.h"
#include <algorithm>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u//where the outermost function returns to
#define P_DATA 0x80100000u
#define P_SDA 0x80110000u//r13
#define P_BUF 0x80120000u//what pointers point at
#define P_SP 0x80400000u
#define PA(a) ((a)&0x01FFFFFF)

static u32 pc_, dp_;
static void w(u32 x)
{
	g_w32(PA(pc_), x);
	pc_ += 4;
}
static void dw(u32 x)
{
	g_w32(PA(dp_), x);
	dp_ += 4;
}
#define DAB(po, d, a, b, xo) ((po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define LI(d, i) w(DI(14, d, 0, i))
#define ADDI(d, a, i) w(DI(14, d, a, i))
#define LIS(d, i) w(DI(15, d, 0, i))
#define MR(a, s) w(DAB(31, s, a, s, 444))
#define ADD(d, a, b) w(DAB(31, d, a, b, 266))
#define LWZ(d, i, a) w(DI(32, d, a, i))
#define STW(s, i, a) w(DI(36, s, a, i))
#define STWU(s, i, a) w(DI(37, s, a, i))
#define LMW(d, i, a) w(DI(46, d, a, i))
#define STMW(s, i, a) w(DI(47, s, a, i))
#define LFS(d, i, a) w(DI(48, d, a, i))
#define LFD(d, i, a) w(DI(50, d, a, i))
#define STFD(s, i, a) w(DI(54, s, a, i))
#define PSQ_L(d, i, a) w(56u << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFF))
#define PSQ_ST(s, i, a) w(60u << 26 | (s) << 21 | (a) << 16 | ((i)&0xFFF))
#define SLWI(a, s, n) w(DAB(21, s, a, n, 0) | (31 - (n)) << 1)
#define CMPLWI(a, i) w(DI(10, 0, a, i))
#define CMPWI(a, i) w(DI(11, 0, a, i))
#define LWZX(d, a, b) w(DAB(31, d, a, b, 23))
#define MFLR(d) w(0x7C0802A6u | (d) << 21)
#define MTLR(d) w(0x7C0803A6u | (d) << 21)
#define MTCTR(d) w(0x7C0903A6u | (d) << 21)
#define BLR w(0x4E800020)
#define BCTR w(0x4E800420)
#define BCTRL w(0x4E800421)
#define BGT 0x41810000u
#define BGE 0x40800000u
#define BLT 0x41800000u
#define BEQ 0x41820000u
#define BNE 0x40820000u
static void b(u32 to)
{
	w(0x48000000 | ((to - pc_) & 0x3FFFFFC));
}
static void bl(u32 to)
{
	w(0x48000001 | ((to - pc_) & 0x3FFFFFC));
}
static void bc(u32 op, u32 to)
{
	w(op | ((to - pc_) & 0xFFFC));
}
static u32 later()//a branch to be aimed
{
	pc_ += 4;
	return pc_ - 4;
}
static void aim(u32 at, u32 op, u32 to)
{
	const u32 k = pc_;
	pc_ = at;
	if (op >> 26 == 18)
		w(op | ((to - at) & 0x3FFFFFC));
	else
		bc(op, to);
	pc_ = k;
}
static void la(u32 d, u32 a)
{
	LIS(d, (a + 0x8000) >> 16);
	ADDI(d, d, a);
}
//a table's address and the way to its case , r3 in r0 scaled
static void sw_tail(u32 table)
{
	la(4, table);
	LWZX(0, 4, 0);
	MTCTR(0);
	BCTR;
}

struct tprog
{
	aot_config c;
	aot_prog p;
};
static void start()
{
	g_fill(PA(P_CODE), 0, 0x40000);
	g_fill(PA(P_DATA), 0, 0x30000);
	pc_ = P_CODE;
	dp_ = P_DATA;
}
static void prog(tprog& t, u32 entry, const char* cfg = "")
{
	char err[256];
	aot_config_init(t.c);
	bool ok = aot_config_parse(t.c, cfg, err, sizeof(err));
	CHECK(ok);
	aot_prog_init(t.p, &t.c);
	for (u32 k = 0; k < 2; k++)
	{
		if (k && dp_ == P_DATA)
			break;
		aot_sect& s = av_add(t.p.sect);
		s.addr = k ? P_DATA : P_CODE;
		s.size = k ? dp_ - P_DATA : pc_ - P_CODE;
		s.kind = k ? AX_DATA : AX_TEXT;
	}
	t.p.entry = entry;
	t.p.mtag = gc_ctx()->mtag & ~MT_QID;
	aot_find(t.p);
	aot_graph(t.p);
	aot_prove(t.p);
}
static void done(tprog& t)
{
	aot_prog_free(t.p);
	aot_config_free(t.c);
}
static bool is_fn(const tprog& t, u32 pc)
{
	return aot_fn_at(t.p, pc) != AOT_NONE;
}
static const aot_fn& fn(const tprog& t, u32 pc)
{
	static aot_fn none;
	const u32 i = aot_fn_at(t.p, pc);
	CHECK(i != AOT_NONE);
	return i == AOT_NONE ? none : t.p.fn[i];
}
static bool has_blk(const tprog& t, u32 f, u32 pc)
{
	const aot_fn& x = fn(t, f);
	for (u32 i = 0; i < x.nb; i++)
		if (pc >= t.p.blk[x.b0 + i].pc && pc < t.p.blk[x.b0 + i].pc + 4 * t.p.blk[x.b0 + i].ng)
			return true;
	return false;
}
static sset words(const char* s)
{
	sset x = ss_none();
	char b_[256];
	snprintf(b_, sizeof(b_), "%s", s);
	for (char* t = strtok(b_, " "); t; t = strtok(0, " "))
		CHECK(ss_word(&x, t, (u32)strlen(t)));
	return x;
}

//---- jump tables ----
enum
{
	SW_PLAIN,//cmplwi , bgt , slwi
	SW_BIAS,//addi -4 first
	SW_REL,//entries relative to the table
	SW_LR,//bgtlr
	SW_SIGN,//cmpwi twice
	SW_MASK,//rlwinm , no compare
	SW_LOOP,//the table's address made before a loop , kept over a call in r31
	SW_NONE,//no bound anywhere
	SW_COUNT
};
static void t_tables()
{
	for (u32 k = 0; k < SW_COUNT; k++)
	{
		start();
		const u32 tab = P_DATA + 0x40, n = k == SW_MASK ? 4 : 5;
		u32 fix[2] = { 0, 0 }, nf = 0, leaf = 0, top = 0, idx = 3;
		if (k == SW_LOOP)
		{
			leaf = pc_;
			BLR;
		}
		const u32 en = pc_;
		if (k == SW_LOOP)
		{
			MFLR(0);
			STWU(1, -32, 1);
			STW(0, 36, 1);
			STW(31, 28, 1);
			STW(30, 24, 1);
			la(31, tab);
			MR(30, 3);
			top = pc_;
			bl(leaf);
			CMPLWI(30, n - 1);
			fix[nf++] = later();
			SLWI(0, 30, 2);
			LWZX(0, 31, 0);
			MTCTR(0);
			BCTR;
		}
		else
		{
			if (k == SW_BIAS)
			{
				ADDI(5, 3, -4);
				idx = 5;
			}
			if (k == SW_SIGN)
			{
				CMPWI(3, 0);
				fix[nf++] = later();
			}
			if (k != SW_MASK && k != SW_NONE)
			{
				if (k == SW_SIGN)
					CMPWI(idx, n - 1);
				else
					CMPLWI(idx, n - 1);
				if (k == SW_LR)
					w(0x4D810020);//bgtlr
				else
					fix[nf++] = later();
			}
			if (k == SW_MASK)
				w(DAB(21, 3, 0, 2, 0) | 28 << 6 | 29 << 1);
			else
				SLWI(0, idx, 2);
			if (k == SW_REL)
			{
				la(4, tab);
				LWZX(0, 4, 0);
				ADD(0, 0, 4);
				MTCTR(0);
				BCTR;
			}
			else
				sw_tail(tab);
		}
		const u32 jp = pc_ - 4;
		u32 cs[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
		dp_ = tab;
		for (u32 i = 0; i < n; i++)
		{
			cs[i] = pc_;
			LI(3, 100 + i);
			if (k == SW_LOOP)
			{
				ADDI(30, 30, 1);
				b(top);
			}
			else
				BLR;
			dw(cs[i] - (k == SW_REL ? tab : 0));
		}
		dw(0);
		for (u32 i = 0; i < nf; i++)
			aim(fix[i], k == SW_SIGN && !i ? BLT : BGT, pc_);
		const u32 def = pc_;
		LI(3, -1);
		if (k == SW_LOOP)
		{
			LWZ(0, 36, 1);
			LWZ(31, 28, 1);
			LWZ(30, 24, 1);
			ADDI(1, 1, 32);
			MTLR(0);
		}
		BLR;
		//(another function after it)
		const u32 g = pc_;
		MFLR(0);
		BLR;
		tprog t;
		prog(t, en);
		const aot_fn& f = fn(t, en);
		CHECK(t.p.jt.n == 1 && !(f.fl & AFN_JTX));
		bool ok = t.p.jt.n == 1;
		if (ok)
		{
			const aot_jt& j = t.p.jt[0];
			CHECK(j.pc == jp && j.table == tab && j.count == n && j.nt == n && j.all == (k != SW_NONE));
			for (u32 i = 0; i < j.nt; i++)
				CHECK(t.p.blk[f.b0 + t.p.tgt[j.t0 + i]].pc == cs[i]);
		}
		CHECK(has_blk(t, en, k == SW_LR || k == SW_MASK || k == SW_NONE ? cs[0] : def) && !has_blk(t, en, g));
		//(w/o a way to it the default is one of its own)
		CHECK(t.p.fn.n == (k == SW_LOOP || k == SW_LR || k == SW_MASK || k == SW_NONE ? 3u : 2u));
		if (k == SW_LOOP)
			CHECK(ss_eq(f.sum.saves, words("r30-r31 lr")));
		done(t);
	}
}

//---- functions ----
static void t_find()
{
	//halts : for ever ; dies : calls it at its end ; the next function right behind it ; tail calls ; a shared tail ; code left
	//over ; pointers in the data and in code
	start();
	const u32 halts = pc_;
	b(pc_);
	const u32 dies = pc_;
	STWU(1, -16, 1);
	MFLR(0);
	bl(halts);
	const u32 behind = pc_;
	LI(3, 1);
	BLR;
	const u32 cond = pc_;//beq over to behind , w/o a frame
	CMPWI(3, 0);
	bc(BEQ, behind);
	LI(3, 2);
	b(dies);
	const u32 also = pc_;//(both : were it one alone they would be its parts)
	CMPWI(3, 1);
	bc(BEQ, behind);
	b(dies);
	const u32 byptr = pc_;
	LI(3, 3);
	BLR;
	const u32 bycode = pc_;
	LI(3, 4);
	BLR;
	const u32 gap = pc_;
	STWU(1, -16, 1);
	ADDI(1, 1, 16);
	BLR;
	const u32 e = pc_;
	STWU(1, -16, 1);
	MFLR(0);
	STW(0, 20, 1);
	bl(cond);
	bl(also);
	la(3, bycode);
	bl(pc_ + 4);//the pc into lr
	CMPWI(3, 7);
	const u32 x = later();
	const u32 y = later();
	const u32 dead = pc_;
	b(pc_ + 4);
	aim(y, 0x48000000, pc_);
	aim(x, BEQ, pc_);
	LWZ(0, 20, 1);
	ADDI(1, 1, 16);
	MTLR(0);
	BLR;
	dw(12345);
	dw(byptr);
	dw(e + 8);//(into a body : no function)
	tprog t;
	prog(t, e);
	CHECK(t.p.fn.n == 9);
	CHECK(fn(t, e).found == AF_ENTRY && fn(t, cond).found == AF_CALL && fn(t, dies).found == AF_TAIL && fn(t, behind).found == AF_TAIL);
	CHECK(fn(t, byptr).found == AF_PTR && fn(t, bycode).found == AF_PTR && fn(t, gap).found == AF_GAP && fn(t, halts).found == AF_CALL);
	CHECK((fn(t, halts).fl & AFN_NORET) && (fn(t, dies).fl & AFN_NORET) && !(fn(t, cond).fl & AFN_NORET) && !(fn(t, e).fl & AFN_NORET));
	CHECK(!has_blk(t, dies, behind) && fn(t, dies).nb == 1 && (t.p.blk[fn(t, dies).b0].fl & AB_NORET));
	CHECK((fn(t, byptr).fl & AFN_TAKEN) && (fn(t, bycode).fl & AFN_TAKEN) && !(fn(t, gap).fl & (AFN_TAKEN | AFN_CALLERS)));
	CHECK((fn(t, cond).fl & AFN_CALLERS) && (fn(t, behind).fl & AFN_CALLERS) && fn(t, cond).nc == 1 && fn(t, behind).nc == 2);
	CHECK(aot_fn_at(t.p, dead) == AOT_NONE && t.p.left == 1);
	//the bl to the next insn isn't a call
	CHECK(fn(t, e).ns == 2 && fn(t, cond).ns == 2 && t.p.site[fn(t, cond).s0].kind == LE_TAIL && t.p.site[fn(t, cond).s0].cond);
	CHECK((fn(t, e).fl & AFN_LR) != 0);
	//ir of all of them
	nir_arena* ar = nir_arena_new();
	for (u32 i = 0; i < t.p.fn.n; i++)
	{
		nfn f;
		f.ar = ar;
		char err[512];
		bool ok = aot_ir(f, t.p, i, 0, AIR_FINAL, err, sizeof(err));
		CHECK(ok);
		if (!ok)
			printf("  %s\n", err);
	}
	nir_arena_free(ar);
	done(t);

	//the pc into lr , run : on to the next insn , no call
	start();
	MFLR(31);
	bl(pc_ + 4);
	const u32 here = pc_;
	MFLR(3);
	MTLR(31);
	BLR;
	prog(t, P_CODE);
	CHECK(t.p.fn.n == 1 && fn(t, P_CODE).ns == 0 && (fn(t, P_CODE).fl & AFN_LR));
	{
		irx* X = irx_new();
		nir_arena* a2 = nir_arena_new();
		nfn f;
		f.ar = a2;
		char err[512];
		CHECK(aot_ir(f, t.p, 0, 0, AIR_AFTER, err, sizeof(err)));
		slot_st(S_LR, P_STOP);
		CHECK(irint_run(*X, f) == EK_RET && gc_ctx()->pc == P_STOP && slot_ld(s_gpr(3)) == here);
		nir_arena_free(a2);
		irx_free(X);
	}
	done(t);

	//a tail two functions share , w/ the frame up : in both ; a function that goes on into the next one : the same
	start();
	const u32 f1 = pc_;
	STWU(1, -16, 1);
	LI(3, 1);
	const u32 tail = pc_;
	ADDI(1, 1, 16);
	BLR;
	const u32 f2 = pc_;
	STWU(1, -16, 1);
	LI(3, 2);
	b(tail);
	const u32 f3 = pc_;
	LI(4, 1);
	const u32 f4 = pc_;
	LI(5, 1);
	BLR;
	const u32 e2 = pc_;
	MFLR(31);
	bl(f1);
	bl(f2);
	bl(f3);
	bl(f4);
	MTLR(31);
	BLR;
	prog(t, e2);
	CHECK(t.p.fn.n == 5 && has_blk(t, f2, tail) && has_blk(t, f1, tail) && fn(t, f2).ns == 0 && (fn(t, f2).fl & AFN_DUP));
	CHECK(fn(t, f3).ni == 3 && fn(t, f4).ni == 2 && (fn(t, f1).fl & AFN_BAL) && (fn(t, f2).fl & AFN_BAL));
	CHECK(!ss_has(fn(t, e2).fa.pres, s_gpr(31)) && ss_has(fn(t, e2).fa.pres, S_LR) && (fn(t, e2).fl & AFN_LR));
	done(t);

	//an exception table's rows aren't pointers ; a call that comes back w/ nothing behind it is cut
	start();
	u32 q[3];
	for (u32 i = 0; i < 3; i++)
	{
		q[i] = pc_;
		LI(3, i);
		BLR;
	}
	const u32 e3 = pc_;
	for (u32 i = 0; i < 3; i++)
		bl(q[i]);
	for (u32 i = 0; i < 3; i++)
	{
		dw(q[i]);
		dw(8);
		dw(P_DATA + 0x80);
	}
	dp_ = P_DATA + 0x84;
	prog(t, e3);
	CHECK(t.p.fn.n == 4 && (fn(t, e3).fl & AFN_CUT));
	for (u32 i = 0; i < 3; i++)
		CHECK((fn(t, q[i]).fl & (AFN_TAKEN | AFN_CALLERS)) == AFN_CALLERS);
	done(t);
}

//---- the config ----
static void t_config()
{
	char cfg[1024];
	start();
	const u32 a = pc_;
	LI(3, 1);
	BLR;
	const u32 h = pc_;//(comes back , the config says it doesn't)
	LI(3, 1);
	BLR;
	const u32 e = pc_;
	MFLR(31);
	LWZ(12, 0, 3);
	MTCTR(12);
	const u32 s = pc_;
	BCTRL;
	LIS(4, P_DATA >> 16);
	LWZ(4, 8, 4);
	STW(3, 0, 4);
	const u32 st = pc_ - 4;
	MTLR(31);
	bl(h);
	BLR;
	dw(0);
	dw(0);
	dw(P_BUF);
	tprog t;
	snprintf(cfg, sizeof(cfg), "site %08X targets %08X\nfn %08X noreturn\nconst %08X = 0x%X\n", s, a, h, P_DATA + 8, P_BUF);
	prog(t, e, cfg);
	const aot_fn& f = fn(t, e);
	CHECK(!t.p.cfg_bad && f.ns == 2 && t.p.site[f.s0].all && t.p.site[f.s0].nt == 1 && t.p.site[f.s0].assumed == AA_CONFIG);
	CHECK(t.p.fn[t.p.tgt[t.p.site[f.s0].t0]].pc == a && (fn(t, h).fl & AFN_NORET) && (f.fl & AFN_NORET));
	CHECK(aot_mem_class(t.p, aot_fn_at(t.p, e), st) == AMC_GLOBAL && (f.fa.assumed & AA_CONFIG));
	done(t);
	prog(t, e);
	CHECK(!t.p.site[fn(t, e).s0].all && aot_mem_class(t.p, aot_fn_at(t.p, e), st) == AMC_PTR && !(fn(t, e).fl & AFN_NORET));
	CHECK(aot_mem_class(t.p, aot_fn_at(t.p, e), e) == AMC_COUNT);
	done(t);
	//errors name the line and the word ; lines that name nothing are said
	{
		aot_config c;
		char err[256];
		static const char* const bad[][2] = { { "\n\nassume os_transparent magic", "line 3: no such assumption : magic" }, { "fn 80004000 in r3 out r77", "line 1: not a register : r77" }, { "fn zz fastmem", "line 1: not a code address : zz" }, { "const 80301234 = 5\nconst 80301234 = 6", "line 2: it has another value already : 80301234" }, { "site 80004000 target 80004000", "line 1: site : targets .. or abi , not : target" }, { "fn 80004000 variant r3=1 r1=5", "line 1: not r3=value , gqr2=value or cr1.eq=0 / 1 : r1=5" }, { "fn 80004000 variant cr1.eq=2", "line 1: not r3=value , gqr2=value or cr1.eq=0 / 1 : cr1.eq=2" } };
		for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		{
			aot_config_init(c);
			CHECK(!aot_config_parse(c, bad[i][0], err, sizeof(err)) && !strcmp(err, bad[i][1]));
			aot_config_free(c);
		}
	}
	snprintf(cfg, sizeof(cfg), "fn %08X fastmem\n", a + 4);
	prog(t, e, cfg);
	CHECK(t.p.cfg_bad);
	done(t);
	snprintf(cfg, sizeof(cfg), "site %08X abi\n", s + 4);
	prog(t, e, cfg);
	CHECK(t.p.cfg_bad);
	done(t);
	snprintf(cfg, sizeof(cfg), "site %08X abi\n", s);
	prog(t, e, cfg);
	CHECK(!t.p.cfg_bad && t.p.site[fn(t, e).s0].abi);
	done(t);
	//a loop's head , as a profile has it : a name makes a function of it , nonote alone doesn't , it's said . with another line for it it's one
	start();
	const u32 o = pc_;
	LI(3, 8);
	const u32 l = pc_;
	ADDI(3, 3, -1);
	CMPWI(3, 0);
	w(BNE | ((l - pc_) & 0xFFFC));
	BLR;
	prog(t, o);
	CHECK(!t.p.cfg_bad && is_fn(t, o) && !is_fn(t, l));
	const u32 nf = t.p.fn.n, ni = fn(t, o).ni;
	done(t);
	snprintf(cfg, sizeof(cfg), "fn %08X nonote\n", l);
	prog(t, o, cfg);
	CHECK(t.p.cfg_bad && !is_fn(t, l) && t.p.fn.n == nf && fn(t, o).ni == ni);
	done(t);
	snprintf(cfg, sizeof(cfg), "fn %08X nonote\n", o);
	prog(t, o, cfg);
	CHECK(!t.p.cfg_bad && t.p.fn.n == nf && fn(t, o).ni == ni);
	done(t);
	for (u32 k = 0; k < 2; k++)
	{
		snprintf(cfg, sizeof(cfg), k ? "fn %08X name l\nfn %08X nonote\n" : "fn %08X nonote\nfn %08X name l\n", l, l);
		prog(t, o, cfg);
		CHECK(!t.p.cfg_bad && is_fn(t, l));
		done(t);
	}
}

//---- facts ----
static void t_facts()
{
	start();
	//the helpers : r29-r31 off r11 , several entries ; and back , w/ lr
	const u32 sv29 = pc_;
	STW(29, -12, 11);
	const u32 sv30 = pc_;
	STW(30, -8, 11);
	STW(31, -4, 11);
	BLR;
	const u32 rs29 = pc_;
	LWZ(29, -12, 11);
	LWZ(30, -8, 11);
	LWZ(31, -4, 11);
	BLR;
	//saves by helper , f31 whole , cr2-4 , uses them all
	const u32 big = pc_;
	MFLR(0);
	STW(0, 4, 1);
	w(0x7D800026);//mfcr r12
	STWU(1, -64, 1);
	STW(12, 8, 1);
	STFD(31, 48, 1);
	PSQ_ST(31, 56, 1);
	ADDI(11, 1, 48);
	bl(sv29);
	LI(29, 1);
	LI(30, 2);
	LI(31, 3);
	w(DAB(63, 31, 0, 1, 72));//fmr f31 , f1
	w(DAB(4, 31, 1, 1, 528));//ps_merge00
	w(DI(11, 3 << 2, 3, 0));//cmpwi cr3
	STW(29, 0, 13);
	LIS(9, 0xCC01);
	STW(29, -0x8000, 9);
	LIS(9, 0xCC00);
	STW(29, 0x3000, 9);
	STW(30, 0, 3);
	ADDI(11, 1, 48);
	bl(rs29);
	PSQ_L(31, 56, 1);
	LFD(31, 48, 1);
	LWZ(12, 8, 1);
	w(0x7D838120);//mtcrf 0x38 , r12
	ADDI(1, 1, 64);
	LWZ(0, 4, 1);
	MTLR(0);
	BLR;
	//r30 isn't restored ; the address of a local goes to a call ; an array on the stack
	const u32 leak = pc_;
	MFLR(0);
	STWU(1, -48, 1);
	STW(0, 52, 1);
	STMW(30, 40, 1);
	LI(30, 0);
	LI(31, 0);
	ADDI(5, 1, 8);
	w(DAB(31, 3, 5, 3, 151));//stwx r3 , r5 , r3
	ADDI(3, 1, 16);
	bl(big);
	LWZ(31, 44, 1);
	LWZ(0, 52, 1);
	MTLR(0);
	ADDI(1, 1, 48);
	BLR;
	//an aligned frame
	const u32 al = pc_;
	w(0x542B06FE);//clrlwi r11 , r1 , 27
	MR(12, 1);
	w(DI(8, 11, 11, -64));//subfic
	w(DAB(31, 1, 1, 11, 183));//stwux r1 , r1 , r11
	MFLR(0);
	STW(0, 4, 12);
	STW(31, -4, 12);
	LI(31, 5);
	STW(31, 16, 1);
	bl(big);
	LWZ(10, 0, 1);
	LWZ(31, -4, 10);
	LWZ(0, 4, 10);
	MTLR(0);
	MR(1, 10);
	BLR;
	//setjmp , longjmp
	const u32 sj = pc_;
	MFLR(5);
	STW(5, 0, 3);
	STW(1, 4, 3);
	STMW(13, 8, 3);
	LI(3, 0);
	BLR;
	const u32 lj = pc_;
	LWZ(5, 0, 3);
	LWZ(1, 4, 3);
	LMW(13, 8, 3);
	MTLR(5);
	MR(3, 4);
	BLR;
	//two that call each other , r31 kept in both ; the ninth argument
	const u32 ra = pc_, rb = pc_ + 14 * 4;
	for (u32 i = 0; i < 2; i++)
	{
		MFLR(0);
		STWU(1, -16, 1);
		STW(0, 20, 1);
		STW(31, 12, 1);
		MR(31, 3);
		w(DI(13, 3, 3, -1));//addic.
		const u32 x = later();
		bl(i ? ra : rb);
		aim(x, BEQ, pc_);
		LWZ(0, 20, 1);
		LWZ(31, 12, 1);
		ADDI(1, 1, 16);
		MTLR(0);
		BLR;
		w(0x60000000);
	}
	const u32 nine = pc_;
	LWZ(3, 8, 1);
	BLR;
	//f14-f31 out of memory : doubles are a context , singles a matrix
	u32 fl[2];
	for (u32 i = 0; i < 2; i++)
	{
		fl[i] = pc_;
		for (u32 r = 14; r < 32; r++)
			w(DI(i ? 48 : 50, r, 3, 8 * r));
		BLR;
	}
	//r2 / r13 set at the start
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(13, P_SDA >> 16);
	w(DI(24, 13, 13, 0));//ori
	STWU(1, -8, 1);
	const u32 to[] = { big, leak, al, sj, lj, ra, nine, sv30, fl[0], fl[1] };
	for (u32 i = 0; i < 10; i++)
		bl(to[i]);
	b(pc_);
	tprog t;
	prog(t, e);
	CHECK(t.p.sda_ok[1] && t.p.sda[1] == P_SDA && !t.p.sda_ok[0]);
	CHECK((fn(t, sv29).fl & AFN_HELPER) && (fn(t, sv30).fl & AFN_HELPER) && (fn(t, rs29).fl & AFN_HELPER) && !(fn(t, sv29).fl & AFN_CTXSW));
	{
		const aot_fn& f = fn(t, big);
		const u32 i = aot_fn_at(t.p, big);
		CHECK(ss_eq(f.sum.saves, words("r29-r31 f31.0 lr cr2-cr4")) || (printf("  big\n"), false));
		CHECK(ss_has(f.fa.pres, s_gpr(29)) && ss_has(f.fa.pres, S_PS0 + 31) && !ss_has(f.fa.pres, S_PS1 + 31) && (f.fa.ps1 >> 31 & 1));
		CHECK(ss_has(f.fa.pres, S_CR + 3) && !ss_has(f.fa.pres, s_gpr(9)) && ss_has(f.fa.pres, s_gpr(8)) && f.fa.frame == 64);
		CHECK((f.fl & (AFN_BAL | AFN_LR | AFN_ESC | AFN_CTXSW)) == (AFN_BAL | AFN_LR) && (f.fa.assumed & AA_STACK_PRIVATE));
		CHECK(f.sum.mem[AMC_SDA] == 1 && f.sum.mem[AMC_GPIPE] == 1 && f.sum.mem[AMC_MMIO] == 1 && f.sum.mem[AMC_PTR] == 1 && f.sum.mem[AMC_UNK] == 0 && f.sum.mem[AMC_STACK] == 9);
		CHECK(aot_mem_class(t.p, i, big + 4) == AMC_STACK && f.sum.nr == 2);
	}
	{
		const aot_fn& f = fn(t, leak);
		//(r31 is brought back , but its place may be written through the local's address : local_bounds)
		CHECK(!ss_has(f.fa.pres, s_gpr(30)) && !ss_has(f.fa.pres, s_gpr(31)) && ss_has(f.fa.pres, s_gpr(29)) && (f.fl & AFN_ESC) && f.sum.mem[AMC_UNK] == 1);
		CHECK(!ss_has(f.fa.pres, S_PS1 + 31) && ss_has(f.fa.pres, S_PS0 + 31) && ss_has(f.fa.pres, S_PS1 + 30));
	}
	{
		const aot_fn& f = fn(t, al);
		CHECK((f.fl & AFN_BAL) && (f.fl & AFN_LR) && !(f.fl & AFN_CTXSW) && ss_has(f.fa.pres, s_gpr(31)) && f.fa.frame == 64 && f.sum.mem[AMC_STACK] == 7);
	}
	CHECK((fn(t, sj).fl & AFN_CTXSW) && (fn(t, lj).fl & AFN_CTXSW) && !ss_any(fn(t, sj).fa.pres));
	CHECK((fn(t, fl[0]).fl & AFN_CTXSW) && !(fn(t, fl[1]).fl & AFN_CTXSW));
	CHECK(ss_eq(fn(t, sj).fa.chg, ss_all()) && ss_has(fn(t, big).fa.chg, s_gpr(29)) && !ss_has(fn(t, big).fa.chg, s_gpr(28)));
	CHECK((fn(t, ra).fl & AFN_REC) && fn(t, ra).scc == fn(t, rb).scc && ss_has(fn(t, ra).fa.pres, s_gpr(31)) && ss_has(fn(t, rb).fa.pres, s_gpr(14)));
	CHECK((fn(t, nine).fl & AFN_SARGS) && fn(t, nine).sum.mem[AMC_UNK] == 1);
	CHECK(!(fn(t, big).fa.mwr & 1u << AMC_UNK) && (fn(t, leak).fa.mwr & 1u << AMC_GPIPE));
	done(t);
	//w/o stack_private nothing in the frame is safe over a call
	prog(t, e, "noassume stack_private\n");
	CHECK(!ss_has(fn(t, ra).fa.pres, s_gpr(31)) && !ss_has(fn(t, leak).fa.pres, s_gpr(31)));
	done(t);
}

//what a tail call's target reads of a register that was brought back for it is read of the function's caller (its save is a use , the
//restored value isn't the return's : nobody wants it there)
static void t_tail_in()
{
	start();
	//reads r30 and f30 , r31 it writes first
	const u32 to = pc_;
	ADDI(3, 30, 1);
	LI(31, 0);
	STFD(30, 0, 13);
	BLR;
	//saves all three , makes its own , gives them back , goes on there
	const u32 f = pc_;
	STWU(1, -48, 1);
	STW(30, 8, 1);
	STW(31, 12, 1);
	STFD(30, 16, 1);
	LI(30, 5);
	LI(31, 6);
	w(DAB(63, 30, 0, 1, 72));//fmr f30 , f1
	STW(30, 24, 1);
	STFD(30, 32, 1);
	LFD(30, 16, 1);
	LWZ(31, 12, 1);
	LWZ(30, 8, 1);
	ADDI(1, 1, 48);
	b(to);
	//the same , but it comes back itself : nothing of them is read
	const u32 g = pc_;
	STWU(1, -48, 1);
	STW(30, 8, 1);
	LI(30, 5);
	STW(30, 24, 1);
	LWZ(30, 8, 1);
	ADDI(1, 1, 48);
	BLR;
	//its end is another function's too : that one brings r30 back
	const u32 fin = pc_;
	ADDI(3, 3, 1);//(no helper)
	LWZ(30, 8, 1);
	ADDI(1, 1, 48);
	BLR;
	const u32 h = pc_;
	STWU(1, -48, 1);
	STW(30, 8, 1);
	LI(30, 5);
	STW(30, 24, 1);
	b(fin);
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(13, P_SDA >> 16);
	STWU(1, -8, 1);
	bl(f);
	bl(g);
	bl(fin);
	bl(h);
	bl(to);
	b(pc_);
	tprog t;
	prog(t, e);
	const sset in = fn(t, f).sum.in;
	CHECK(fn(t, f).sum.ok && ss_has(in, s_gpr(30)) && ss_has(in, S_PS0 + 30) && ss_has(in, S_PS0 + 1) && !ss_has(in, s_gpr(31)));
	CHECK(fn(t, g).sum.ok && !ss_has(fn(t, g).sum.in, s_gpr(30)));
	//(those saves are needed , r31's isn't)
	const aot_fact& a = fn(t, f).fa;
	u32 n = 0;
	for (u32 i = a.v0; i < a.v0 + a.nv; i++)
	{
		const aot_save& x = t.p.sv[i];
		CHECK(((x.fl & ASV_NEED) != 0) == (x.r != 31) && ((x.fl & ASV_GONE) != 0) == (x.r == 31));
		n++;
	}
	CHECK(n == 6);
	const aot_fact& c = fn(t, h).fa;
	CHECK(c.nv && !(fn(t, h).fl & AFN_BAL));
	for (u32 i = c.v0; i < c.v0 + c.nv; i++)
		CHECK(!(t.p.sv[i].fl & (ASV_PURE | ASV_GONE)));
	done(t);
}

//---- constants , variants ----
//the summary's constant for a slot , of fn[i]
static bool kn(const tprog& t, u32 i, u32 slot, u32 bit, u32* v)
{
	const aot_sum& m = t.p.fn[i].sum;
	for (u32 k = m.k0; k < m.k0 + m.nk; k++)
		if (t.p.known[k].slot == slot && t.p.known[k].bit == bit)
		{
			*v = t.p.known[k].val;
			return true;
		}
	return false;
}
//the function the call at pc goes to , from the generic one of its function
static u32 to_of(const tprog& t, u32 pc)
{
	for (u32 i = 0; i < t.p.bs0; i++)
		if (t.p.site[i].pc == pc)
			return t.p.tgt[t.p.site[i].t0];
	CHECK(!"no site");
	return 0;
}
#define MTGQR(n, s) w(0x7C0003A6u | (s) << 21 | (16 + (n)) << 16 | 28 << 11)
#define CRCLR6 w(0x4CC63182)
#define CRSET6 w(0x4CC63242)
#define PSTQ(s, i, a, q) w(60u << 26 | (s) << 21 | (a) << 16 | (q) << 12 | ((i)&0xFFF))
static u32 e_start()
{
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(13, P_SDA >> 16);
	w(DI(24, 13, 13, 0));
	return e;
}
//stores through r6
static void some(u32 n)
{
	for (u32 i = 0; i < n; i++)
		STW(5, 4 * i, 6);
}
static void t_vars()
{
	u32 v = 0;
	start();
	//all agree on r3 , not on r4 ; a branch on r4 (1 leaves most of it out , 2 nothing : no copy) , a store to the pipe through r3
	const u32 pipe = pc_;
	STW(5, 0, 3);
	CMPWI(4, 1);
	const u32 x = later();
	some(16);
	aim(x, BEQ, pc_);
	BLR;
	//varargs : f1 , f2 are kept if cr1.eq
	const u32 va = pc_;
	STWU(1, -48, 1);
	const u32 y = later();
	STFD(1, 8, 6);
	STFD(2, 16, 6);
	aim(y, 0x40860000u, pc_);//bne cr1
	ADDI(1, 1, 48);
	BLR;
	//gqr3 is what the last mtspr says : one sets it , one stores by it
	const u32 setq = pc_;
	LIS(9, 4);
	w(DI(24, 9, 9, 4));
	MTGQR(3, 9);
	BLR;
	const u32 useq = pc_;
	PSTQ(1, 0, 6, 3);
	BLR;
	//another r3 at each call , all of them leave most of it out (6 , 4 variants)
	const u32 many = pc_;
	CMPWI(3, -1);
	const u32 z = later();
	some(16);
	aim(z, BGT, pc_);
	BLR;
	const u32 e = e_start();
	la(6, P_BUF);
	u32 cs[16], n = 0;
	const u32 calls0 = pc_;
	LIS(3, 0xCC01);
	ADDI(3, 3, -0x8000);
	LI(4, 1);
	cs[n++] = pc_;
	bl(pipe);
	LIS(3, 0xCC01);
	ADDI(3, 3, -0x8000);
	LI(4, 2);
	cs[n++] = pc_;
	bl(pipe);
	LIS(3, 0xCC01);
	ADDI(3, 3, -0x8000);
	LWZ(4, 0, 13);
	cs[n++] = pc_;
	bl(pipe);
	CRCLR6;
	cs[n++] = pc_;
	bl(va);
	bl(setq);
	cs[n++] = pc_;
	bl(useq);
	for (u32 i = 0; i < 6; i++)
	{
		LI(3, i);
		cs[n++] = pc_;
		bl(many);
	}
	STW(3, 4, 13);
	b(pc_);
	(void)calls0;
	tprog t;
	prog(t, e);
	{
		const u32 i = aot_fn_at(t.p, pipe);
		CHECK(kn(t, i, s_gpr(3), 0, &v) && v == 0xCC008000 && !kn(t, i, s_gpr(4), 0, &v));
		CHECK(aot_mem_class(t.p, i, pipe) == AMC_GPIPE);
		const u32 a = to_of(t, cs[0]), c = to_of(t, cs[1]), d = to_of(t, cs[2]);
		CHECK(a >= t.p.nbase && c == i && d == i && t.p.fn[a].base == i && t.p.fn[i].nv == 2);
		CHECK(kn(t, a, s_gpr(4), 0, &v) && v == 1);
		//(the store on the way that is left out : not in what it reads)
		CHECK(!ss_has(t.p.fn[a].sum.in, s_gpr(6)) && ss_has(t.p.fn[i].sum.in, s_gpr(6)));
	}
	{
		const u32 i = aot_fn_at(t.p, va);
		CHECK(kn(t, i, S_CR + 1, 3, &v) && !v);
		CHECK(!ss_has(t.p.fn[i].sum.in, S_PS0 + 1) && !ss_has(t.p.fn[i].sum.in, S_PS0 + 2));
	}
	{
		const u32 i = aot_fn_at(t.p, useq);
		CHECK(kn(t, i, S_GQR + 3, 0, &v) && v == 0x00040004);
	}
	{
		//at most 4 , which are all different , the generic one has every resume point
		const u32 i = aot_fn_at(t.p, many);
		CHECK(t.p.fn[i].nv == 5 && t.p.cfg->variants == 4);
		u32 g = 0;
		for (u32 k = 5; k < n; k++)
			g += to_of(t, cs[k]) == i;
		CHECK(g == 2);
	}
	for (u32 i = 0; i < t.p.fn.n; i++)
		CHECK(!(t.p.fn[i].sum.assumed & ~t.c.assume));
	aot_vars_none(t.p);
	CHECK(t.p.fn.n == aot_nbase(t.p) && to_of(t, cs[0]) == aot_fn_at(t.p, pipe));
	done(t);
	//fewer
	prog(t, e, "variants 1\n");
	CHECK(fn(t, many).nv == 2 && fn(t, pipe).nv == 2);
	done(t);
	//not all callers known : nothing is said about what they pass
	prog(t, e, "noassume code_complete\n");
	CHECK(!kn(t, aot_fn_at(t.p, pipe), s_gpr(3), 0, &v) && !kn(t, aot_fn_at(t.p, va), S_CR + 1, 3, &v) && !kn(t, aot_fn_at(t.p, useq), S_GQR + 3, 0, &v));
	done(t);

	//cr1.eq set by one (nothing goes) , clear by the others ; a gqr with two values , a variant for each ; one whose address is taken
	start();
	const u32 va2 = pc_;
	STWU(1, -48, 1);
	const u32 y2 = later();
	for (u32 i = 1; i < 9; i++)
		STFD(i, 8 * i, 6);
	aim(y2, 0x40860000u, pc_);
	ADDI(1, 1, 48);
	BLR;
	const u32 uq = pc_;
	for (u32 i = 0; i < 4; i++)
		PSTQ(1, 8 * i, 6, 3);
	BLR;
	const u32 e2 = e_start();
	la(6, P_BUF);
	CRSET6;
	cs[0] = pc_;
	bl(va2);
	CRCLR6;
	cs[1] = pc_;
	bl(va2);
	CRCLR6;
	bl(va2);
	LI(9, 4);
	MTGQR(3, 9);
	cs[2] = pc_;
	bl(uq);
	LI(9, 7);
	MTGQR(3, 9);
	cs[3] = pc_;
	bl(uq);
	STW(3, 4, 13);
	b(pc_);
	prog(t, e2);
	{
		const u32 i = aot_fn_at(t.p, va2), q = aot_fn_at(t.p, uq);
		const u32 a = to_of(t, cs[0]), c = to_of(t, cs[1]);
		CHECK(a == i && c != i && !kn(t, i, S_CR + 1, 3, &v) && kn(t, c, S_CR + 1, 3, &v) && !v && ss_has(t.p.fn[i].sum.in, S_PS0 + 1));
		CHECK(!ss_has(t.p.fn[c].sum.in, S_PS0 + 1) && !ss_has(t.p.fn[c].sum.in, S_PS0 + 2) && ss_has(t.p.fn[a].sum.in, S_PS0 + 1));
		const u32 a3 = to_of(t, cs[2]), a4 = to_of(t, cs[3]);
		CHECK(a3 != a4 && t.p.fn[a3].base == q && kn(t, a3, S_GQR + 3, 0, &v) && v == 4 && kn(t, a4, S_GQR + 3, 0, &v) && v == 7);
		CHECK(!kn(t, q, S_GQR + 3, 0, &v));
	}
	done(t);

	//an unknown caller (a pointer in the data) : the constant isn't the function's , a call that has it still gets a variant ;
	//gqr3 only ever gets one value : a check at the entry gives it
	start();
	const u32 uq2 = pc_;
	for (u32 i = 0; i < 4; i++)
		PSTQ(1, 8 * i, 6, 3);
	CMPWI(3, 1);
	const u32 z2 = later();
	STW(5, 0, 6);
	aim(z2, BEQ, pc_);
	BLR;
	const u32 e3 = e_start();
	la(6, P_BUF);
	LI(9, 4);
	MTGQR(3, 9);
	LI(3, 1);
	cs[0] = pc_;
	bl(uq2);
	la(4, P_DATA);
	LWZ(4, 0, 4);
	MTCTR(4);
	BCTRL;
	STW(3, 4, 13);
	b(pc_);
	dw(uq2);
	prog(t, e3);
	{
		const u32 i = aot_fn_at(t.p, uq2);
		CHECK(!kn(t, i, S_GQR + 3, 0, &v) && !kn(t, i, s_gpr(3), 0, &v) && (t.p.fn[i].fl & AFN_TAKEN));
		bool chk = false;
		for (u32 k = 1; k < t.p.fn[i].nv; k++)
			chk |= t.p.var[t.p.fn[i].v0 + k].chk;
		CHECK(chk && to_of(t, cs[0]) != i);
	}
	done(t);

	//an address in ram is no reason for a variant , nor part of one's key ; a line of the config file is
	start();
	const u32 rm = pc_;
	STW(5, 0, 3);
	STW(5, 4, 3);
	CMPWI(4, 1);
	const u32 z3 = later();
	some(16);
	aim(z3, BEQ, pc_);
	BLR;
	const u32 e5 = e_start();
	la(6, P_BUF);
	for (u32 i = 0; i < 4; i++)
	{
		la(3, P_BUF + 0x100 * i);
		if (i < 2)
			LI(4, 1);
		else
			LWZ(4, 0, 13);
		cs[i] = pc_;
		bl(rm);
	}
	STW(3, 4, 13);
	b(pc_);
	prog(t, e5);
	{
		const u32 i = aot_fn_at(t.p, rm), a = to_of(t, cs[0]);
		CHECK(t.p.fn[i].nv == 2 && a != i && to_of(t, cs[1]) == a && to_of(t, cs[2]) == i && to_of(t, cs[3]) == i);
		CHECK(kn(t, a, s_gpr(4), 0, &v) && !kn(t, a, s_gpr(3), 0, &v));
	}
	done(t);
	char l[128];
	snprintf(l, sizeof(l), "fn %08X variant r3=0x%08X cr1.eq=0 gqr3=7\nfn %08X variant r3=0x%08X\n", rm, P_BUF, rm, P_BUF + 0x200);
	prog(t, e5, l);
	{
		const u32 i = aot_fn_at(t.p, rm);
		CHECK(t.p.fn[i].nv == 4 && t.p.var[t.p.fn[i].v0 + 1].nk == 3 && t.p.var[t.p.fn[i].v0 + 1].chk && t.p.var[t.p.fn[i].v0 + 2].chk);
		CHECK(kn(t, to_of(t, cs[2]), s_gpr(3), 0, &v) && v == P_BUF + 0x200 && to_of(t, cs[3]) == i);
		for (u32 k = 1; k < 3; k++)
			CHECK(t.p.fn[t.p.var[t.p.fn[i].v0 + k].at].sum.assumed & AA_CONFIG);
	}
	done(t);

	//r13 is read before it is set (by a call) , or first and set by a function of its own
	for (u32 k = 0; k < 2; k++)
	{
		start();
		const u32 set = pc_;
		LIS(1, P_SP >> 16);
		LIS(13, P_SDA >> 16);
		w(DI(24, 13, 13, 0));
		BLR;
		const u32 get = pc_;
		LWZ(3, 0, 13);
		BLR;
		const u32 e4 = pc_;
		if (k)
			bl(get);
		bl(set);
		bl(get);
		b(pc_);
		prog(t, e4);
		CHECK(t.p.sda_ok[1] == !k);
		done(t);
	}

	//r31 is 5 at entry of all : saved and loaded again , or 5 again , it is kept . a dead way isn't in the ir : no
	//blocks but what runs , no operands of its edge
	start();
	u32 f3[3];
	for (u32 k = 0; k < 3; k++)
	{
		f3[k] = pc_;
		STWU(1, -16, 1);
		STW(31, 12, 1);
		CMPWI(31, 5);
		LI(31, 9);
		LI(4, 1);
		const u32 z3 = later();
		LI(4, 2);
		STW(31, 0, 6);
		STW(5, 0, 6);
		aim(z3, BEQ, pc_);
		STW(4, 4, 6);
		if (!k)
			LWZ(31, 12, 1);
		else
			LI(31, k == 1 ? 5 : 6);
		ADDI(1, 1, 16);
		BLR;
	}
	const u32 e6 = e_start();
	la(6, P_BUF);
	for (u32 k = 0; k < 3; k++)
	{
		LI(31, 5);
		bl(f3[k]);
		STW(31, 8, 6);
	}
	b(pc_);
	prog(t, e6);
	nir_arena* ar = nir_arena_new();
	for (u32 k = 0; k < 3; k++)
	{
		const u32 i = aot_fn_at(t.p, f3[k]);
		CHECK(ss_has(t.p.fn[i].fa.pres, s_gpr(31)) == (k < 2));
		CHECK(ss_has(t.p.fn[i].sum.out, s_gpr(31)) == (k == 2));
		CHECK(!t.p.fn[i].sum.mem[AMC_SDA] && t.p.fn[i].sum.mem[AMC_GLOBAL]);//(r6 is known , not by r13)
		nfn f;
		f.ar = ar;
		char err[256];
		CHECK(aot_ir(f, t.p, i, 0, AIR_AFTER, err, sizeof(err)));
		cfg_build(f);
		u32 st = 0, phi = 0;
		for (u32 n = 0; n < f.nseq; n++)
		{
			st += f.n[f.seq[n]].op == OP_st32;
			phi += f.n[f.seq[n]].op == OP_phi;
		}
		for (u32 b_ = 0; b_ < f.nb; b_++)
			CHECK(f.rpoi[b_] != NIR_NOBLK || blk_lim(f, b_) - blk_beg(f, b_) == 1);
		CHECK(st == 3 && !phi);
	}
	nir_arena_free(ar);
	done(t);
}

//every assumption off (or on) : what it gave is gone , and those left are named
static void t_assume()
{
	pc_ = P_CODE;
	dp_ = P_DATA;
	//r31 and f31 (both lanes) saved around a call through a pointer
	const u32 ind = pc_;
	MFLR(0);
	STWU(1, -48, 1);
	STW(0, 52, 1);
	STW(31, 44, 1);
	STFD(31, 32, 1);
	PSQ_ST(31, 24, 1);
	MR(31, 3);
	w(DAB(63, 31, 0, 1, 72));//fmr f31 , f1
	w(DAB(4, 31, 1, 1, 528));//ps_merge00
	MTCTR(4);
	BCTRL;
	ADD(3, 3, 31);
	PSQ_L(31, 24, 1);
	LFD(31, 32, 1);
	LWZ(31, 44, 1);
	LWZ(0, 52, 1);
	MTLR(0);
	ADDI(1, 1, 48);
	BLR;
	//r31 saved in a frame whose address goes to a call
	const u32 leaf = pc_;
	STW(3, 0, 3);
	LI(0, 0);
	BLR;
	const u32 esc = pc_;
	MFLR(0);
	STWU(1, -32, 1);
	STW(0, 36, 1);
	STW(31, 28, 1);
	MR(31, 3);
	ADDI(3, 1, 8);
	bl(leaf);
	MR(3, 31);
	LWZ(31, 28, 1);
	LWZ(0, 36, 1);
	MTLR(0);
	ADDI(1, 1, 32);
	BLR;
	//r31 saved , nobody up there needs it
	const u32 priv = pc_;
	STWU(1, -16, 1);
	STW(31, 12, 1);
	MR(31, 3);
	LWZ(3, 0, 13);
	ADD(3, 3, 31);
	LWZ(31, 12, 1);
	ADDI(1, 1, 16);
	BLR;
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(13, P_SDA >> 16);
	w(DI(24, 13, 13, 0));
	LI(3, 1);
	la(4, leaf);
	bl(ind);
	bl(esc);
	bl(priv);
	LI(31, 0);
	STW(3, 4, 13);
	b(pc_);
	const u32 r31 = s_gpr(31), f0 = S_PS0 + 31, f1 = S_PS1 + 31;
	struct row
	{
		const char* cfg;
		u8 ind31, ps1, esc31;//preserved
		u8 abi;//ind doesn't read r20
		u8 lr;//esc has a summary
		u8 gone;//priv's save is (the restore may go w/o it)
		u8 sda;
	};
	static const row rows[] = {
		{ "gqr 0 = 0\n", 1, 1, 0, 0, 1, 1, 1 },
		{ "", 1, 0, 0, 0, 1, 1, 1 },//(gqr0 isn't known to be 0)
		{ "gqr 0 = 0\nnoassume ps1_single\n", 1, 0, 0, 0, 1, 1, 1 },
		{ "gqr 0 = 0\nassume local_bounds\n", 1, 1, 1, 0, 1, 1, 1 },
		{ "gqr 0 = 0\nassume indirect_abi\n", 1, 1, 0, 1, 1, 1, 1 },
		{ "gqr 0 = 0\nnoassume sp_paired\n", 0, 0, 0, 0, 1, 1, 1 },
		{ "gqr 0 = 0\nnoassume lr_paired\n", 1, 1, 0, 0, 0, 1, 1 },
		{ "gqr 0 = 0\nnoassume stack_private\n", 0, 0, 0, 0, 1, 0, 1 },
		{ "gqr 0 = 0\nnoassume context_private\n", 1, 1, 0, 0, 1, 0, 1 },
		{ "gqr 0 = 0\nnoassume code_constant\n", 1, 1, 0, 0, 0, 0, 1 },
		{ "gqr 0 = 0\nnoassume code_complete\n", 1, 1, 0, 0, 1, 0, 0 },
		{ "gqr 0 = 0\nnoassume os_transparent\n", 1, 1, 0, 0, 0, 0, 0 },
	};
	for (u32 i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
	{
		const row& r = rows[i];
		tprog t;
		prog(t, e, r.cfg);
		const aot_fn &a = fn(t, ind), &c = fn(t, esc), &d = fn(t, priv);
		row g = { r.cfg, ss_has(a.fa.pres, r31), ss_has(a.fa.pres, f1), ss_has(c.fa.pres, r31), !ss_has(a.sum.in, s_gpr(20)), c.sum.ok, 0, t.p.sda_ok[1] };
		for (u32 k = 0; k < t.p.sv.n; k++)
			g.gone |= t.p.sv[k].pc > priv && t.p.sv[k].pc < e && t.p.sv[k].r == 31 && (t.p.sv[k].fl & (ASV_GONE | ASV_LD)) == ASV_GONE;
		const bool ok = !memcmp((const u8*)&g + sizeof(char*), (const u8*)&r + sizeof(char*), 7);
		CHECK(ok);
		if (!ok)
			printf("  %s  : ind r31 %u ps1 %u , esc r31 %u , abi %u , lr %u , gone %u , sda %u\n", r.cfg, g.ind31, g.ps1, g.esc31, g.abi, g.lr, g.gone, g.sda);
		CHECK(ss_has(a.fa.pres, f0) == (r.ind31 != 0));
		//what was used is said , what is off never
		for (u32 k = 0; k < t.p.fn.n; k++)
			CHECK(!(t.p.fn[k].sum.assumed & ~t.c.assume));
		CHECK(!r.ps1 || (a.fa.assumed & AA_PS1_SINGLE));
		CHECK(!r.esc31 || (c.fa.assumed & AA_LOCAL_BOUNDS));
		CHECK(!r.ind31 || (a.fa.assumed & (AA_SP_PAIRED | AA_STACK_PRIVATE)) == (AA_SP_PAIRED | AA_STACK_PRIVATE) || (r.abi && (a.fa.assumed & AA_INDIRECT_ABI)));
		CHECK(!r.gone || (d.sum.assumed & (AA_CONTEXT_PRIVATE | AA_CODE_COMPLETE | AA_STACK_PRIVATE)) == (AA_CONTEXT_PRIVATE | AA_CODE_COMPLETE | AA_STACK_PRIVATE));
		CHECK(!r.gone || ss_has(d.sum.out, r31));//(not brought back : a call to it leaves anything there)
		done(t);
	}
}

//---- callers and callees nobody knows ----
//f(..) with a frame , what (n insns of it) in the middle
static u32 framed(void (*what)())
{
	const u32 a = pc_;
	MFLR(0);
	STWU(1, -16, 1);
	STW(0, 20, 1);
	what();
	LWZ(0, 20, 1);
	MTLR(0);
	ADDI(1, 1, 16);
	BLR;
	return a;
}
static u32 ed_[16], ed2_[8];
static bool in(const tprog& t, u32 pc, u32 r)
{
	return ss_has(fn(t, pc).sum.in, s_gpr(r));
}
static bool want(const tprog& t, u32 pc, u32 r, u32 var = 0)
{
	const aot_fn& f = fn(t, pc);
	CHECK(var < f.nv);
	return var < f.nv && ss_has(t.p.fn[t.p.var[f.v0 + var].at].sum.live_out, s_gpr(r));
}
static void t_edges()
{
	char cfg[512];
	//- registers that are only kept : a context saved (r14-r31) , by its shape or the config's word . who called reads r9 r20 after it or
	//  goes away for good
	start();
	const u32 sv = pc_;
	STMW(14, 56, 3);
	for (u32 i = 5; i < 13; i++)
		STW(i, 4 * i, 3);
	BLR;
	const u32 bb = pc_;
	BLR;
	const u32 ba = pc_;
	BLR;
	ed_[0] = sv;
	ed_[1] = bb;
	const u32 back = framed([]() {
		bl(ed_[1]);
		bl(ed_[0]);
	});
	const u32 away = pc_;
	bl(ba);
	bl(sv);
	b(pc_);
	//(one that goes on w/ somebody else)
	const u32 ld = pc_;
	LMW(14, 56, 3);
	LWZ(0, 0, 3);
	MTLR(0);
	BLR;
	const u32 bc_ = pc_;
	BLR;
	const u32 gone = pc_;
	bl(bc_);
	bl(sv);
	bl(ld);
	u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(3, P_BUF >> 16);
	CMPLWI(4, 0);
	const u32 x_ = later();
	bl(away);
	aim(x_, BNE, pc_);
	CMPLWI(5, 0);
	const u32 x2_ = later();
	bl(gone);
	aim(x2_, BNE, pc_);
	bl(back);
	LI(20, 0);
	BLR;
	for (u32 i = 0; i < 5; i++)
	{
		//(by its shape the volatile ones are read)
		const bool cf = i == 1, own = i < 2 || i == 4, stop = own && i < 4;
		tprog t;
		const int n_ = snprintf(cfg, sizeof(cfg), "fn %08X in r3 out *\nfn %08X noreturn\n", ld, ld);
		snprintf(cfg + n_, sizeof(cfg) - n_, i == 1 ? "fn %08X carries\n" : i == 2     ? "fn %08X context_switch\n"
		                                                                    : i == 3   ? "noassume context_private\n"
		                                                                      : i == 4 ? "nopass kept\n"
		                                                                               : "",
		         sv);
		prog(t, e, cfg);
		CHECK(!t.p.cfg_bad);
		const aot_fact& a = fn(t, sv).fa;
		CHECK(a.keeps == (cf ? AKE_CFG : own ? AKE_OWN
		                                     : 0));
		CHECK(ss_has(a.in, s_gpr(3)) && ss_has(a.in, s_gpr(20)) == !own && ss_has(a.in, s_gpr(9)) == !cf);
		CHECK(ss_has(a.carry, s_gpr(20)) == own && ss_has(a.carry, s_gpr(9)) == cf && !ss_has(a.carry, s_gpr(3)));
		//(what it changes is anything still : the context has to have it)
		CHECK(ss_eq(a.chg, ss_all()));
		CHECK(in(t, back, 20) == !own && ss_has(fn(t, back).fa.carry, s_gpr(20)) == own);
		//(nobody comes back from there , somebody else may go on : it's read for whoever is kept)
		CHECK(in(t, gone, 20) == !own && ss_has(fn(t, gone).fa.carry, s_gpr(20)) == own);
		CHECK(in(t, away, 20) == !own && ss_has(fn(t, away).fa.carry, s_gpr(20)) == (own && !stop));
		//(so is it for who was called before . not if nobody goes on)
		CHECK(want(t, bb, 20) == !own && want(t, bc_, 20) && want(t, ba, 20) == !stop);
		CHECK(!(fn(t, gone).fl & AFN_HALT) && (fn(t, away).fl & AFN_HALT));
		if (own)
		{
			const aot_fn &f = fn(t, back), &g = fn(t, gone), &h = fn(t, away);
			CHECK(!ss_has(aot_site_carry(t.p, t.p.site[f.s0 + 1]), s_gpr(20)) && ss_has(aot_site_carry(t.p, t.p.site[g.s0 + 1]), s_gpr(20)));
			CHECK(ss_has(aot_site_carry(t.p, t.p.site[h.s0 + 1]), s_gpr(20)) == !stop);
			CHECK((fn(t, sv).fa.assumed & (cf ? AA_CONFIG : AA_CONTEXT_PRIVATE)) != 0);
		}
		done(t);
	}

	//- one function for a pointer and two callers , it calls another : who reads r9 r10 after it , who doesn't
	start();
	const u32 low = pc_;
	for (u32 i = 5; i < 13; i++)
		LI(i, i);
	LI(3, 1);
	BLR;
	ed_[0] = low;
	const u32 mid = framed([]() { bl(ed_[0]); });
	ed_[1] = mid;
	const u32 few = framed([]() {
		for (u32 i = 0; i < 6; i++)
			bl(ed_[1]);
		LI(5, 0);
		for (u32 i = 6; i < 13; i++)
			LI(i, 0);
	});
	const u32 rd = framed([]() {
		LIS(5, P_DATA >> 16);
		LWZ(12, 0, 5);
		MTCTR(12);
		BCTRL;
		STW(9, 8, 1);
		LI(5, 0);
	});
	e = pc_;
	LIS(1, P_SP >> 16);
	bl(few);
	bl(rd);
	b(pc_);
	dw(mid);
	for (u32 i = 0; i < 6; i++)
	{
		tprog t;
		static const char* const c[] = { "", "nopass lean\n", "assume as_observed\n", "assume as_observed\nnopass lean\n", "fn %08X abi\nnopass lean\n", "nopass lean\nassume unknown_abi\n" };
		snprintf(cfg, sizeof(cfg), c[i], mid);
		prog(t, e, cfg);
		CHECK(!t.p.cfg_bad && !(fn(t, mid).fl & AFN_CALLERS) && (fn(t, mid).fl & AFN_TAKEN));
		const bool lean = !i, obs = i == 2 || i == 3, abi = i > 3;
		//(as_observed : r9 is read after the one call there is , r10 nowhere)
		CHECK(want(t, mid, 9) == !abi && want(t, mid, 10) == !(obs || abi) && want(t, mid, 3) && want(t, mid, 20));
		CHECK(want(t, low, 9) == !abi && want(t, low, 10) == !(obs || abi));
		CHECK((fn(t, mid).sum.assumed & AA_OBSERVED) == (obs ? (u32)AA_OBSERVED : 0u));
		CHECK((fn(t, mid).nv == 2) == lean && (fn(t, low).nv == 2) == lean);
		if (lean)
		{
			//the copies : what the direct calls read , down to who is called . the full one calls the full one
			const aot_fn &f = fn(t, mid), &g = fn(t, low);
			const aot_variant &x = t.p.var[f.v0 + 1], &y = t.p.var[g.v0 + 1];
			CHECK(x.lean && y.lean && !x.chk && x.uses == 6 && y.uses == 1);
			CHECK(!want(t, mid, 9, 1) && !want(t, mid, 10, 1) && !want(t, low, 9, 1) && want(t, mid, 20, 1));
			CHECK(t.p.tgt[t.p.site[f.s0].t0] == aot_fn_at(t.p, low) && t.p.tgt[t.p.site[t.p.fn[x.at].s0].t0] == y.at);
			for (u32 k = 0; k < fn(t, few).ns; k++)
				CHECK(t.p.tgt[t.p.site[fn(t, few).s0 + k].t0] == x.at);
			CHECK(!(t.p.fn[x.at].sum.assumed & ~t.c.assume));
		}
		done(t);
	}

	//- a call through a pointer : what the functions somebody may point at read , by the config the abi's arguments
	start();
	const u32 a1 = pc_;
	ADD(3, 7, 3);
	ADD(3, 10, 3);
	LI(9, 1);
	BLR;
	const u32 cl = framed([]() {
		LIS(5, P_DATA >> 16);
		LWZ(12, 0, 5);
		MTCTR(12);
		LI(7, 1);
		LI(8, 1);
		LI(11, 1);
		BCTRL;
		ADD(3, 3, 9);
		ADD(3, 3, 12);
		STW(3, 8, 1);
	});
	e = pc_;
	LIS(1, P_SP >> 16);
	bl(cl);
	b(pc_);
	dw(a1);
	for (u32 i = 0; i < 4; i++)
	{
		tprog t;
		static const char* const c[] = { "", "assume as_observed\n", "site %08X abi\n", "assume as_observed\njunk\n" };
		snprintf(cfg, sizeof(cfg), c[i], cl + 4 * 9);
		prog(t, e, cfg);
		CHECK(!t.p.cfg_bad);
		aot_seff x;
		aot_site_eff(t.p, t.p.site[fn(t, cl).s0], &x);
		CHECK(ss_has(x.in, s_gpr(7)) && ss_has(x.in, s_gpr(3)) && ss_has(x.in, s_gpr(1)) && ss_has(x.in, s_gpr(8)) == !(i & 1) && ss_has(x.in, s_gpr(11)) == !i);
		//(who calls reads what they read)
		CHECK(in(t, cl, 10) && !in(t, cl, 7) && !in(t, cl, 8) && in(t, cl, 6) == !(i & 1));
		CHECK((x.assumed & AA_OBSERVED) == ((i & 1) ? (u32)AA_OBSERVED : 0u));
		//what the standard entry puts junk in
		sset ji, jo;
		aot_junk(t.p, aot_fn_at(t.p, a1), &ji, &jo);
		CHECK(t.c.junk == (i == 3) && ss_any(ji) == (i == 3) && ss_any(jo) == (i == 3));
		//(r9 is read after it , not by it ; r12 it lets through)
		CHECK(!ss_has(ji, s_gpr(12)) && !ss_has(jo, s_gpr(12)));
		CHECK(i != 3 || (ss_has(ji, s_gpr(9)) && !ss_has(jo, s_gpr(9)) && ss_has(ji, s_gpr(8)) && !ss_has(ji, s_gpr(7)) && !ss_has(ji, s_gpr(3)) && !ss_has(ji, s_gpr(2)) && ss_has(jo, s_gpr(8)) && !ss_has(jo, s_gpr(3)) && !ss_has(jo, s_gpr(20))));
		aot_junk(t.p, aot_fn_at(t.p, cl), &ji, &jo);
		CHECK(!ss_any(ji) && !ss_any(jo));
		done(t);
	}
}

//---- what isn't read ---- a function that saves f1-f8 if cr1.eq says so , calls that say it or not ; results nobody wants
static void t_unread()
{
	start();
	const u32 va = pc_;
	STWU(1, -32, 1);
	w(0x40860010);//bne cr1 , +16
	STFD(5, 8, 1);
	LFD(0, 8, 1);
	STFD(0, 16, 13);
	STW(4, 0, 13);
	ADDI(1, 1, 32);
	BLR;
	//(the bit is another one by then)
	const u32 vb = pc_;
	STWU(1, -32, 1);
	CMPWI(3, 0);
	w(0x2C840000);//cmpwi cr1 , r4 , 0
	w(0x40860010);
	STFD(5, 8, 1);
	LFD(0, 8, 1);
	STFD(0, 16, 13);
	ADDI(1, 1, 32);
	BLR;
	//(r9 : of the sum only r3 is wanted . cr6 : a bit that is made of nothing)
	const u32 dead = pc_;
	ADD(3, 3, 4);
	ADD(5, 9, 10);
	w(0x4F18C182);//crclr 24
	BLR;
	//(f2.0 goes into f1.1 , who calls wants f1.0)
	const u32 sum = pc_;
	w(0x10000000 | 1u << 21 | 1u << 16 | 3u << 11 | 2u << 6 | 10u << 1);//ps_sum0 f1 , f1 , f2 , f3
	BLR;
	ed_[0] = va;
	ed_[1] = vb;
	ed_[2] = dead;
	ed_[3] = sum;
	const u32 ca = framed([]() {
		w(0x4CC63182);//crclr 6
		bl(ed_[0]);
	});
	const u32 cb = framed([]() {
		w(0x4CC63242);//creqv 6
		bl(ed_[0]);
	});
	const u32 cc = framed([]() { bl(ed_[0]); });
	const u32 cd = framed([]() {
		w(0x4CC63182);
		bl(ed_[1]);
	});
	//(through a pointer : anybody may be there)
	const u32 ce = framed([]() {
		LWZ(12, 4, 13);
		MTCTR(12);
		w(0x4CC63182);
		BCTRL;
	});
	const u32 cf = framed([]() {
		bl(ed_[2]);
		STW(3, 4, 13);
		bl(ed_[3]);
		STFD(1, 8, 13);
		LI(3, 0);
	});
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(13, P_SDA >> 16);
	for (u32 f : { ca, cb, cc, cd, ce, cf })
		bl(f);
	b(pc_);
	const u32 f5 = S_PS0 + 5;
	for (u32 i = 0; i < 4; i++)
	{
		static const char* const c[] = { "", "nopass varargs\n", "nopass halves\n", "nopass kept varargs halves\n" };
		const bool v = !(i & 1), h = i < 2;
		tprog t;
		const bool fast = jit_fp_fast;
		const u32 fpscr = gc_ctx()->fpscr;
		jit_fp_fast = true;
		gc_ctx()->fpscr = 0;
		mtag_update();
		prog(t, e, c[i]);
		jit_fp_fast = fast;
		gc_ctx()->fpscr = fpscr;
		mtag_update();
		const auto reads = [&](u32 pc, u32 s) { return ss_has(fn(t, pc).sum.in, s); };
		CHECK(reads(va, f5) && ss_has(fn(t, va).fa.va, f5) == v && !ss_has(fn(t, va).fa.va, s_gpr(4)) && !ss_has(fn(t, vb).fa.va, f5));
		CHECK(reads(ca, f5) == !v && reads(cb, f5) && reads(cc, f5) && reads(cd, f5) && reads(ce, f5));
		CHECK(t.p.site[fn(t, ca).s0].nofp == v && !t.p.site[fn(t, cb).s0].nofp && !t.p.site[fn(t, cc).s0].nofp);
		CHECK(reads(dead, s_gpr(4)) && reads(dead, s_gpr(9)) == !h && reads(dead, S_CR + 6) == !h);
		CHECK(reads(sum, S_PS0 + 1) && reads(sum, S_PS1 + 3) && reads(sum, S_PS1 + 2) == !h);
		done(t);
	}
}
//one whose lr may have been written in its frame by a pointer : w/o lr_paired it goes back to anybody , who calls it has r9 read by them .
//not r10 , it is written
static void t_stray()
{
	start();
	const u32 stray = framed([]() {
		ADDI(3, 1, 8);
		STW(3, 0, 13);
		LWZ(12, 4, 13);
		LI(10, 1);
		STW(10, 0, 12);
	});
	ed_[0] = stray;
	const u32 c = framed([]() {
		bl(ed_[0]);
		LI(3, 0);
	});
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(13, P_SDA >> 16);
	bl(c);
	b(pc_);
	for (u32 i = 0; i < 2; i++)
	{
		tprog t;
		prog(t, e, i ? "noassume lr_paired\n" : "");
		CHECK(!(fn(t, stray).fl & AFN_LR) && (fn(t, c).fl & AFN_LR) && fn(t, c).sum.ok);
		CHECK(ss_has(fn(t, c).sum.in, s_gpr(9)) == (i == 1) && !ss_has(fn(t, c).sum.in, s_gpr(10)));
		done(t);
	}
}

//---- sibling_private ---- a call's scratch registers , who reads them : a later call , or the one it comes back to
static void t_sibling()
{
	const auto leaf = []() {
		const u32 a = pc_;
		LFD(5, 0, 4);
		LFD(1, 0, 4);
		LI(3, 3);
		LI(5, 5);
		LI(7, 7);
		BLR;
		return a;
	};
	start();
	const u32 a0 = leaf(), a1 = leaf(), a2 = leaf(), a3 = leaf();
	const u32 none = pc_;
	BLR;
	//(r5 on one way only)
	const u32 some = pc_;
	CMPLWI(3, 0);
	const u32 x_ = later();
	LI(5, 1);
	aim(x_, BEQ, pc_);
	BLR;
	const u32 rd = pc_;
	STW(6, 16, 4);
	STFD(1, 0, 4);
	CMPLWI(3, 0);
	const u32 y_ = later();
	STW(5, 0, 4);
	STFD(5, 8, 4);
	aim(y_, BEQ, pc_);
	BLR;
	const u32 fns[] = { a0, a1, a2, a3, none, some, rd };
	for (u32 i = 0; i < 7; i++)
		ed_[i] = fns[i];
	//r7 : its own
	const u32 p0 = framed([]() {
		LI(6, 1);
		bl(ed_[0]);
		STW(7, 8, 1);
		bl(ed_[6]);
	});
	//its own over a call that leaves r5 alone
	const u32 p1 = framed([]() {
		bl(ed_[1]);
		bl(ed_[4]);
		STW(5, 8, 1);
	});
	//by a function in between : a call reads r5 , who called reads r7
	const u32 p2 = framed([]() { bl(ed_[2]); });
	//entered w/ r5 , it may be gone
	const u32 p3 = framed([]() {
		bl(ed_[5]);
		bl(ed_[6]);
	});
	//a jump to the function that reads it
	const u32 p4 = pc_;
	MFLR(11);
	bl(a3);
	MTLR(11);
	b(rd);
	const u32 more[] = { p0, p1, p2, p3, p4 };
	for (u32 i = 0; i < 5; i++)
		ed2_[i] = more[i];
	const u32 top = framed([]() {
		bl(ed2_[0]);
		bl(ed2_[1]);
		bl(ed2_[2]);
		STW(7, 8, 1);
		bl(ed_[6]);
		LI(5, 1);
		bl(ed2_[3]);
		bl(ed2_[4]);
	});
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(4, P_BUF >> 16);
	bl(top);
	b(pc_);
	for (u32 i = 0; i < 2; i++)
	{
		tprog t;
		prog(t, e, i ? "assume sibling_private\n" : "");
		CHECK(!t.p.cfg_bad);
		const auto wf = [&](u32 pc, u32 r) { return ss_has(fn(t, pc).sum.live_out, S_PS0 + r); };
		CHECK(want(t, a0, 5) == !i && wf(a0, 5) == !i && want(t, a0, 3) && wf(a0, 1) && want(t, a0, 7) && want(t, a0, 6));
		CHECK(want(t, a1, 5) && !want(t, a1, 7));
		CHECK(want(t, a2, 5) == !i && want(t, p2, 5) == !i && want(t, a2, 7) && want(t, p2, 7) && want(t, a2, 3));
		CHECK(in(t, p3, 5) == !i && in(t, p3, 6) && in(t, rd, 5));
		CHECK(want(t, a3, 5) && wf(a3, 5));
		for (u32 f : { a0, a2, p0, p2, p3 })
			CHECK(!(fn(t, f).sum.assumed & AA_SIBLING_PRIVATE) == !i);
		done(t);
	}
}

//---- abi_fprs , result_last ---- f14-f31 of one that writes them and doesn't bring them back , r3 r4 f1 with another call behind them
static void t_own()
{
	const auto hand = []() {
		const u32 a = pc_;
		LFS(14, 0, 4);
		LFD(1, 0, 4);
		LI(3, 3);
		BLR;
		return a;
	};
	start();
	u32 h[8];
	for (u32 i = 0; i < 8; i++)
		h[i] = hand();
	const u32 none = pc_;
	LI(5, 1);
	BLR;
	//(as one that saves it where nobody can tell)
	const u32 rd = pc_;
	STFD(14, 8, 4);
	BLR;
	const u32 rd1 = pc_;
	STFD(1, 8, 4);
	STW(3, 16, 4);
	BLR;
	for (u32 i = 0; i < 8; i++)
		ed_[i] = h[i];
	ed_[8] = none;
	ed_[9] = rd;
	ed_[10] = rd1;
	//saves f14 , brings it back
	const u32 sv = framed([]() {
		STFD(14, 8, 1);
		bl(ed_[3]);
		LFD(14, 8, 1);
	});
	ed_[11] = sv;
	//one or the other
	const u32 x = framed([]() {
		CMPLWI(3, 0);
		const u32 a = later();
		bl(ed_[2]);
		const u32 o = later();
		aim(a, BEQ, pc_);
		bl(ed_[11]);
		aim(o, 0x48000000, pc_);
	});
	ed_[12] = x;
	const u32 p[] = {
		framed([]() { bl(ed_[0]); bl(ed_[9]); }),//a later call reads it
		framed([]() { bl(ed_[1]); STFD(14, 8, 4); }),//an insn
		framed([]() {
		    //his own f14
		    STFD(14, 8, 1);
		    LFD(14, 0, 4);
		    LWZ(3, 0, 4);
		    bl(ed_[12]);
		    STFD(14, 8, 4);
		    LFD(14, 8, 1);
		}),
		framed([]() { bl(ed_[4]); bl(ed_[8]); }),//f1 , r3 : then another
		framed([]() { bl(ed_[5]); bl(ed_[10]); }),//.. that reads them
		framed([]() { bl(ed_[6]); bl(ed_[8]); STFD(1, 8, 4); STW(3, 16, 4); }),//an insn
		framed([]() { bl(ed_[7]); })//who calls
	};
	for (u32 i = 0; i < 7; i++)
		ed2_[i] = p[i];
	const u32 top = framed([]() {
		for (u32 i = 0; i < 6; i++)
		{
			bl(ed2_[i]);
			bl(ed_[8]);
			if (i == 3)
				bl(ed_[10]);
		}
		bl(ed_[10]);
		bl(ed2_[6]);
		STFD(1, 8, 4);
		STW(3, 16, 4);
	});
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(4, P_BUF >> 16);
	bl(top);
	b(pc_);
	static const char* const as[] = { "", "assume abi_fprs\n", "assume result_last\n", "assume abi_fprs\nassume result_last\nassume sibling_private\n" };
	for (u32 i = 0; i < 4; i++)
	{
		tprog t;
		prog(t, e, as[i]);
		CHECK(!t.p.cfg_bad);
		const bool a = i & 1, r = i & 2;
		const auto f = [&](u32 pc, u32 n) { return ss_has(fn(t, pc).sum.live_out, S_PS0 + n); };
		CHECK(f(h[0], 14) == !a && f(h[1], 14) && f(h[2], 14) == !a);
		//(what sv brings back is still wanted : x may have called nobody else)
		CHECK(f(sv, 14) && f(x, 14) && !f(h[3], 14));
		CHECK(f(h[4], 1) == !r && want(t, h[4], 3) == !r);
		CHECK(f(h[5], 1) && want(t, h[5], 3) && f(h[6], 1) && want(t, h[6], 3) && f(h[7], 1) && want(t, h[7], 3) && f(p[6], 1));
		CHECK(!(fn(t, h[0]).sum.assumed & AA_ABI_FPRS) == !a && !(fn(t, h[4]).sum.assumed & AA_RESULT_LAST) == !r);
		done(t);
	}
}

//f14-f31 by two functions , one puts them away and one gets them back : nobody's are lost . who reads what such a function left , not
//right behind it : a line for each
static void t_own_far()
{
	start();
	const u32 h = pc_;
	LFS(14, 0, 4);
	BLR;
	ed_[0] = h;
	ed_[1] = framed([]() { bl(ed_[0]); });
	//reads f14
	const u32 rd = pc_;
	STFD(14, 8, 4);
	LFD(14, 0, 4);
	BLR;
	ed_[2] = rd;
	const u32 put = pc_;
	STFD(14, 16, 4);
	BLR;
	const u32 get = pc_;
	LFD(14, 16, 4);
	BLR;
	ed_[3] = put;
	ed_[4] = get;
	const u32 own = pc_;
	LFD(14, 0, 4);
	LFD(15, 0, 4);
	w(DAB(63, 1, 14, 15, 21));
	BLR;
	ed_[6] = own;
	const u32 a = framed([]() {
		bl(ed_[3]);
		bl(ed_[6]);
		bl(ed_[4]);
	});
	ed_[7] = a;
	const auto saves = [](void (*f)()) {
		static void (*g)();
		g = f;
		return framed([]() {
			STFD(14, 8, 1);
			LFD(14, 0, 4);
			g();
			LFD(14, 8, 1);
		});
	};
	ed2_[0] = saves([]() { bl(ed_[1]); STFD(14, 8, 4); });//behind one in between
	ed2_[1] = saves([]() { bl(ed_[6]); bl(ed_[2]); });//the next one reads it
	ed2_[2] = saves([]() { bl(ed_[7]); STFD(14, 8, 4); });//his own , they were put away
	ed2_[3] = saves([]() { bl(ed_[6]); LFD(14, 0, 4); STFD(14, 8, 4); });//written again
	const u32 top = framed([]() {
		for (u32 i = 0; i < 4; i++)
			bl(ed2_[i]);
	});
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	LIS(4, P_BUF >> 16);
	bl(top);
	b(pc_);
	for (u32 i = 0; i < 2; i++)
	{
		tprog t;
		prog(t, e, i ? "assume abi_fprs\n" : "");
		const auto f = [&](u32 pc, u32 n) { return ss_has(fn(t, pc).sum.live_out, S_PS0 + n); };
		CHECK(f(get, 14));
		struct
		{
			u32 n, at[8], from[8];
		} q = { 0, {}, {} };
		const u32 n = aot_fprs_read(
		t.p, [](void* u, u32, u32 pc, u32 regs, u32 from) {
			auto& x = *(decltype(q)*)u;
			if (x.n < 8)
				x.at[x.n] = pc, x.from[x.n] = from;
			x.n += regs == 1u << 14;
		},
		&q);
		const auto in = [&](u32 pc) {
			u32 k = 0;
			for (u32 j = 0; j < q.n && j < 8; j++)
				k += aot_fn_at(t.p, pc) != AOT_NONE && q.at[j] - pc < 4 * fn(t, pc).ni;
			return k;
		};
		CHECK(n == (i ? 2u : 0u) && q.n == n);
		CHECK(!i || (in(ed2_[0]) == 1 && in(ed2_[1]) == 1 && q.from[0] == h && q.from[1] == own));
		if (n != (i ? 2u : 0u))
			for (u32 j = 0; j < q.n && j < 8; j++)
				printf("  read at %08X , from %08X\n", q.at[j], q.from[j]);
		done(t);
	}
}

//---- the assumptions that are off , names , passes left out ----
static void t_tool()
{
	start();
	//writes through a pointer from the data : the pipe's address , one that is stored to , one that is something else
	const u32 pw = pc_;
	u32 st[3];
	LIS(5, P_DATA >> 16);
	for (u32 i = 0; i < 3; i++)
	{
		LWZ(4, 4 * i, 5);
		st[i] = pc_;
		STW(3, 0, 4);
	}
	BLR;
	//a call through a pointer , r20 and r5 written before it ; found by a pointer itself
	const u32 un = pc_;
	MFLR(0);
	STWU(1, -16, 1);
	STW(0, 20, 1);
	LI(5, 7);
	LI(11, 9);
	MTCTR(4);
	BCTRL;
	LI(3, 1);
	LI(6, 2);
	LWZ(0, 20, 1);
	MTLR(0);
	ADDI(1, 1, 16);
	BLR;
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	bl(pw);
	LIS(6, P_DATA >> 16);
	LI(7, 0);
	STW(7, 4, 6);
	b(pc_);
	dw(0xCC008000);
	dw(0xCC008000);
	dw(P_BUF);
	dw(un);
	struct
	{
		const char* cfg;
		u8 cls0;
		bool unk;
	} rows[] = { { "", AMC_PTR, false }, { "assume pipe_words\n", AMC_GPIPE, false }, { "assume unknown_abi\n", AMC_PTR, true } };
	for (u32 i = 0; i < 3; i++)
	{
		tprog t;
		prog(t, e, rows[i].cfg);
		const u32 f = aot_fn_at(t.p, pw);
		CHECK(t.p.pw.n == 2 && !t.p.pw[0].wr && t.p.pw[1].wr);
		CHECK(aot_mem_class(t.p, f, st[0]) == rows[i].cls0 && aot_mem_class(t.p, f, st[1]) == AMC_PTR && aot_mem_class(t.p, f, st[2]) == AMC_PTR);
		CHECK(!(fn(t, pw).fa.assumed & AA_PIPE_WORDS) == (rows[i].cls0 != AMC_GPIPE));
		//what an unknown caller looks at after it , what an unknown callee reads
		const aot_fn& u = fn(t, un);
		CHECK(!(u.fl & AFN_CALLERS));
		CHECK(ss_has(u.sum.live_out, s_gpr(3)) && ss_has(u.sum.live_out, s_gpr(20)) && ss_has(u.sum.live_out, s_gpr(6)) != rows[i].unk);
		aot_seff x;
		CHECK(aot_site_eff(t.p, t.p.site[u.s0], &x) == rows[i].unk);
		CHECK(ss_has(x.in, s_gpr(5)) && ss_has(x.in, s_gpr(20)) && ss_has(x.in, s_gpr(11)) != rows[i].unk && !ss_has(x.pres, s_gpr(20)));
		CHECK(!(u.sum.assumed & AA_UNKNOWN_ABI) == !rows[i].unk);
		for (u32 k = 0; k < t.p.fn.n; k++)
			CHECK(!(t.p.fn[k].sum.assumed & ~t.c.assume));
		done(t);
	}
	//passes left out
	{
		tprog t;
		prog(t, e, "nopass consts cse\nnopass hptr\n");
		CHECK(t.c.nopass == (ANP_CONSTS | ANP_CSE | ANP_HPTR) && !aot_on(t.c, ANP_CSE) && aot_on(t.c, ANP_DSE));
		u64 bit = 0, had = 0;
		for (u32 n = 0; aot_pass_name(n, &bit); n++)
		{
			CHECK(bit && !(bit & (bit - 1)) && !(had & bit));
			had |= bit;
		}
		CHECK(had == aot_pass_all() && (had & ANP_PEEP));
		CHECK(aot_nopass(ANP_ALLOC) == (ANP_ALLOC | ANP_FRAME | ANP_CHARGE | ANP_CONV | ANP_HSAVES | ANP_FCONV) && aot_nopass(ANP_CSE) == ANP_CSE);
		done(t);
		aot_config c;
		char m[256];
		aot_config_init(c);
		CHECK(!aot_config_parse(c, "nopass cse magic", m, sizeof(m)) && !strcmp(m, "line 1: no such pass : magic"));
		aot_config_free(c);
	}
	//an elf of the same code : names . one byte else : none
	for (u32 k = 0; k < 4; k++)
	{
		static u8 f[0x2000];
		memset(f, 0, sizeof(f));
		const auto p32 = [&](u32 o, u32 v) {
			f[o] = v >> 24, f[o + 1] = v >> 16, f[o + 2] = v >> 8, f[o + 3] = v;
		};
		const u32 n = pc_ - P_CODE, sy = 0x1400, str = 0x1500;
		p32(0, 0x7F454C46);
		p32(4, 0x01020100);
		p32(16, 0x00020014);
		p32(32, 0x1000);
		p32(46, k == 3 ? 0x00280003 : 0x00280004);//e_shentsize , e_shnum
		const u32 sh[4][6] = { { 0, 0, 0, 0, 0, 0 }, { 1, 6, P_CODE, 0x100, n, 0 }, { 2, 0, 0, sy, 64, 3 }, { 3, 0, 0, str, 32, 0 } };
		for (u32 i = 0; i < 4; i++)
			for (u32 j = 0; j < 6; j++)
				p32(0x1000 + 40 * i + 4 + 4 * j, sh[i][j]);
		for (u32 i = 0; i < n; i++)
			f[0x100 + i] = g_r8(PA(P_CODE) + i);
		memcpy(f + str, "\0pipe it\0other\0third\0", 22);
		static const u32 at[4] = { 0, 1, 9, 15 };
		const u32 pc[4] = { 0, pw, un, un };
		for (u32 i = 1; i < 4; i++)
		{
			p32(sy + 16 * i, at[i]);
			p32(sy + 16 * i + 4, pc[i]);
			p32(sy + 16 * i + 12, (i == 3 ? 0u : 0x12000000u) | 1);
		}
		f[0x100 + n - 1] ^= k == 1;
		const char* path = "aot_find_test.elf";
		FILE* o = fopen(path, "wb");
		CHECK(o && fwrite(f, 1, k == 2 ? 0x900 : sizeof(f), o) == (k == 2 ? 0x900 : sizeof(f)));
		if (o)
			fclose(o);
		tprog t;
		char cfg[64], m[256];
		snprintf(cfg, sizeof(cfg), "fn %08X name mine\n", e);
		prog(t, e, cfg);
		CHECK(aot_elf(t.p, path, m, sizeof(m)) == (k == 0));
		CHECK(!strcmp(aot_name(t.p, pw), k ? "-" : "pipe_it") && !strcmp(aot_name(t.p, un), k ? "-" : "other") && !strcmp(aot_name(t.p, e), "mine"));
		done(t);
		remove(path);
	}
}

//---- random programs against the interpreter ----
static u32 rs(u32 n)
{
	return fz_rnd() % n;
}
//some of r14-r31 used , each saved and brought back but for a few ; locals , an array , pointers , r13 ; calls down (to[])
//and to itself while r3 counts
static bool some_bad;//(r30 may not come back)
static u32 gen(const u32* to, u32 n)
{
	const u32 pc0 = pc_, low = 18 + rs(14), frame = 96 + 8 * rs(4) + 4 * (32 - low + 7);
	const bool multi = rs(2) == 0, alig = rs(6) == 0, bad = rs(5) == 0, fp = rs(2) == 0;
	const u32 fr = frame & ~7u;
	some_bad |= bad;
	MFLR(0);
	if (alig)
	{
		w(0x542B06FE);
		MR(12, 1);
		w(DI(8, 11, 11, 0u - ((fr + 63) & ~31u)));
		w(DAB(31, 1, 1, 11, 183));
		STW(0, 4, 12);
	}
	else
	{
		STW(0, 4, 1);
		MR(12, 1);
		STWU(1, 0u - fr, 1);
	}
	if (multi)
		STMW(low, 0u - 4 * (32 - low), 12);
	else
		for (u32 r = low; r < 32; r++)
			STW(r, 0u - 4 * (32 - r), 12);
	if (fp)
		STFD(20 + low % 12, 72, 1);
	w(DAB(21, 3, 31, 0, 0) | 30 << 6 | 31 << 1);//r31 = r3 & 3 , how deep
	const u32 pr = low < 31 ? 30 : 10;
	la(pr, P_BUF + 4 * rs(64));
	const u32 len = 4 + rs(20);
	u32 skip = 0, left = 0;
	bool lost = false;//(pr is r10 : gone after a call)
	for (u32 i = 0; i < len; i++)
	{
		const u32 d = rs(3) ? 3 + rs(6) : low + rs(30 - low > 0 && low < 30 ? 30 - low : 1), x = 3 + rs(6);
		const u32 dd = d >= 30 ? 7 : d;
		if (skip && !--left)
		{
			aim(skip, BNE, pc_);
			skip = 0;
		}
		switch (rs(14))
		{
		case 0:
			STW(dd, 8 + 4 * rs(12), 1);
			break;
		case 1:
			LWZ(dd, 8 + 4 * rs(12), 1);
			break;
		case 2:
			ADDI(dd, 1, 8 + 4 * rs(8));
			w(DAB(21, x, 0, 2, 0) | 27 << 6 | 29 << 1);
			w(DAB(31, x, dd, 0, 151));//into the array
			break;
		case 3:
			STW(x, 4 * rs(32), 13);
			break;
		case 4:
			if (!lost)
				LWZ(dd, 4 * rs(32), pr);
			break;
		case 5:
			if (!lost)
				STW(x, 4 * rs(32), pr);
			break;
		case 6:
			if (n)
			{
				w(DI(13, 3, 31, -1));
				const u32 s = later();
				if (rs(3) == 0)
					ADDI(4, 1, 8 + 4 * rs(8));
				if (rs(3))
					bl(to[rs(n)]);
				else
				{
					la(12, to[rs(n)]);
					MTCTR(12);
					BCTRL;
				}
				aim(s, BEQ, pc_);
				lost = pr == 10 || some_bad;
			}
			break;
		case 7: {
			//itself , w/ less
			w(DI(13, 3, 31, -1));
			const u32 s = later();
			CMPWI(3, 0);
			const u32 s2 = later();
			bl(pc0);
			aim(s, BEQ, pc_);
			aim(s2, BLT, pc_);
			lost = pr == 10 || some_bad;
			break;
		}
		case 8:
			w(DI(11, rs(8) << 2, x, 0));
			break;
		case 9:
			if (!skip)
			{
				CMPWI(x, 0);
				skip = later();
				left = 1 + rs(4);
			}
			break;
		case 10:
			w(DAB(63, 20 + low % 12, 1, 2, 21));//fadd
			break;
		default:
			ADD(dd, x, 3 + rs(6));
		}
	}
	if (skip)
		aim(skip, BNE, pc_);
	if (fp)
		LFD(20 + low % 12, 72, 1);
	LWZ(12, 0, 1);
	if (multi && !bad)
		LMW(low, 0u - 4 * (32 - low), 12);
	else
		for (u32 r = low; r < 32; r++)
			if (!bad || rs(4))
				LWZ(r, 0u - 4 * (32 - (bad && !rs(6) ? low : r)), 12);
	LWZ(0, 4, 12);
	MTLR(0);
	MR(1, 12);
	if (n && !rs(4))
		b(to[rs(n)]);
	else
		BLR;
	return pc0;
}

struct actf
{
	u32 f, lr, sp;//the function , where it returns to
	u64 s[S_GUEST_END];
};
static void t_random()
{
	static actf st[512];
	u32 calls = 0, kept = 0, acc = 0, bad = 0, sure = 0, ran = 0;
	for (u32 k = 0; k < 400 && bad < 5; k++)
	{
		start();
		u32 f[6], n = 2 + rs(5);
		some_bad = false;
		for (u32 i = 0; i < n; i++)
			f[i] = gen(f, i);
		const u32 e = pc_;
		MFLR(0);
		STW(0, 4, 1);
		STWU(1, -16, 1);
		LIS(13, P_SDA >> 16);
		w(DI(24, 13, 13, 0));
		LI(3, 2);
		bl(f[n - 1]);
		LWZ(0, 20, 1);
		ADDI(1, 1, 16);
		MTLR(0);
		BLR;
		tprog t;
		prog(t, e);
		fz_state();
		gc_ctx()->msr |= 0x2000;
		mtag_update();
		for (u32 r = 0; r < 32; r++)
			slot_st(s_gpr(r), fz_rnd());
		slot_st(s_gpr(1), P_SP);
		slot_st(s_gpr(13), P_SDA);
		slot_st(S_LR, P_STOP);
		gc_context* c = gc_ctx();
		c->pc = c->npc = e;
		u32 ns = 0, steps = 0;
		bool enter = true;
		while (c->pc != P_STOP && ++steps < 40000)
		{
			if (enter && ns < 512)
			{
				//(a tail call : the function's own caller is where it comes back)
				actf& a = st[ns++];
				a.f = aot_fn_at(t.p, c->pc);
				a.lr = (u32)slot_ld(S_LR);
				a.sp = (u32)slot_ld(s_gpr(1));
				for (u32 i = 0; i < S_GUEST_END; i++)
					a.s[i] = slot_ld(i);
				CHECK(a.f != AOT_NONE);
				if (a.f == AOT_NONE)
					break;
				calls++;
			}
			if (!ns)
				break;
			const u32 op = g_fetch32(c->pc), g = gisa::decode(op), pc = c->pc, m = gisa::desc(g).mem;
			const actf& a = st[ns - 1];
			if (m)
			{
				//where it goes , what was said of it
				const u32 ra_ = op >> 16 & 31;
				u32 ea = ra_ || (m & gisa::MF_UPD) ? (u32)slot_ld(s_gpr(ra_)) : 0;
				ea += m & gisa::MF_X ? (u32)slot_ld(s_gpr(op >> 11 & 31)) : (u32)(s32)(s16)op;
				const aot_fact& fa = t.p.fn[a.f].fa;
				const aot_acc* x = 0;
				for (u32 i = 0; i < fa.na; i++)
					if (t.p.acc[fa.a0 + i].pc == pc)
						x = &t.p.acc[fa.a0 + i];
				const u32 sp = m & gisa::MF_UPD ? ea : (u32)slot_ld(s_gpr(1));
				const bool own = ea >= sp - 256 && ea < a.sp + 8;
				bool ok = x != 0;
				if (ok && x->cls == AMC_STACK)
					ok = own && (!(x->fl & AAC_AT) || ea == a.sp + x->addr);
				else if (ok && (x->cls == AMC_GLOBAL || x->cls == AMC_SDA))
					ok = ea == x->addr && !own;
				else if (ok && x->cls == AMC_PTR)
					ok = !own || (t.p.fn[a.f].fl & AFN_ESC);
				acc++;
				sure += x && x->cls != AMC_UNK;
				if (!ok && bad++ < 3)
					printf("  program %u : access at %08X (function %08X) ea %08X , r1 at entry %08X , class %s\n", k, pc, t.p.fn[a.f].pc, ea, a.sp, x ? amc_name(x->cls) : "none");
			}
			u64 was[S_GUEST_END];
			for (u32 i = 0; i < S_GUEST_END; i++)
				was[i] = slot_ld(i);
			c->npc = pc + 4;
			cpu_op_table[g](op);
			c->pc = c->npc;
			enter = false;
			//what it writes is said of all that wait for it to return , though they bring it back
			for (u32 i = 0; i < S_GUEST_END; i++)
				for (u32 j = 0; j < ns && slot_ld(i) != was[i]; j++)
					if (!ss_has(t.p.fn[st[j].f].fa.chg, i) && bad++ < 3)
					{
						char nm[32];
						printf("  program %u : %08X writes %s , function %08X doesn't say so\n", k, pc, slot_name(i, nm), t.p.fn[st[j].f].pc);
					}
			if (g == gisa::GOP_bx || g == gisa::GOP_bcctrx)
				enter = (op & 1) != 0 || aot_fn_at(t.p, c->pc) != AOT_NONE;
			//a return ends every activation that has this way back (tail calls)
			while (g == gisa::GOP_bclrx && ns && c->pc == st[ns - 1].lr && (u32)slot_ld(s_gpr(1)) == st[ns - 1].sp)
			{
				const actf& z = st[--ns];
				const sset& p_ = t.p.fn[z.f].fa.pres;
				for (u32 i = 0; i < S_GUEST_END; i++)
				{
					if (!ss_has(p_, i))
						continue;
					kept++;
					if (slot_ld(i) != z.s[i] && bad++ < 3)
					{
						char nm[32];
						printf("  program %u : function %08X changes %s\n", k, t.p.fn[z.f].pc, slot_name(i, nm));
					}
				}
				//(only one unless it was reached by a tail call)
				if (!ns || st[ns - 1].lr != c->pc || st[ns - 1].sp != z.sp)
					break;
			}
		}
		ran += c->pc == P_STOP;
		done(t);
	}
	printf("  400 programs (%u to their end) : %u calls , %u kept registers , %u accesses (%u w/ a class) , %u wrong\n", ran, calls, kept, acc, sure, bad);
	CHECK(ran > 350);
	fails += bad;
}

//---- one program run , everything the facts say held against it ----
//from e , r3 in : how many are wrong . constants at entry , blocks that are dead , gqrs that are always 0 , where accesses go ,
//registers that are kept . gives r3 at the end
static u32 follow(tprog& t, u32 e, u32 r3, const char* name, u32* res = 0)
{
	static actf st[64];
	static u8 data[0x1000];
	for (u32 i = 0; i < sizeof(data); i++)
		data[i] = g_r8(PA(P_DATA) + i);
	fz_state();
	for (u32 i = 0; i < sizeof(data); i++)
		g_w8(PA(P_DATA) + i, data[i]);
	gc_ctx()->msr |= 0x2000;
	mtag_update();
	for (u32 r = 0; r < 32; r++)
		slot_st(s_gpr(r), fz_rnd());
	for (u32 r = 0; r < 8; r++)
		slot_st(S_GQR + r, 0);
	slot_st(s_gpr(3), r3);
	slot_st(s_gpr(1), P_SP);
	slot_st(s_gpr(13), P_SDA);
	slot_st(S_LR, P_STOP);
	gc_context* c = gc_ctx();
	c->pc = c->npc = e;
	u32 ns = 0, steps = 0, bad = 0;
	char nm[32];
	bool enter = true;
#define BAD(c_, ...) do { if ((c_) && bad++ < 4) { printf("  %s : ", name); printf(__VA_ARGS__); printf("\n"); } } while (0)
	while (c->pc != P_STOP && ++steps < 5000)
	{
		if (enter && ns < 64)
		{
			actf& a = st[ns++];
			a.f = aot_fn_at(t.p, c->pc);
			if (a.f == AOT_NONE)
			{
				BAD(true, "no function at %08X", c->pc);
				break;
			}
			a.lr = (u32)slot_ld(S_LR);
			a.sp = (u32)slot_ld(s_gpr(1));
			for (u32 i = 0; i < S_GUEST_END; i++)
				a.s[i] = slot_ld(i);
			const aot_sum& m = t.p.fn[a.f].sum;
			for (u32 k = m.k0; k < m.k0 + m.nk; k++)
			{
				const aot_known& n = t.p.known[k];
				BAD(!n.bit && (u32)slot_ld(n.slot) != n.val, "%08X entered w/ %s = %X , known to be %X", c->pc, slot_name(n.slot, nm), (u32)slot_ld(n.slot), n.val);
			}
		}
		const actf& a = st[ns - 1];
		const aot_fn& F = t.p.fn[a.f];
		const u32 op = g_fetch32(c->pc), g = gisa::decode(op), pc = c->pc, m = gisa::desc(g).mem, ra = op >> 16 & 31;
		for (u32 k = 0; k < F.nb; k++)
			BAD(t.p.blk[F.b0 + k].pc == pc && (t.p.blk[F.b0 + k].fl & AB_DEAD), "%08X is a dead block", pc);
		for (u32 i = 0; i < 8; i++)
			BAD((t.p.gqr_ok >> i & 1) && slot_ld(S_GQR + i), "%08X : gqr%u isn't 0", pc, i);
		if (m)
		{
			u32 ea = ra || (m & gisa::MF_UPD) ? (u32)slot_ld(s_gpr(ra)) : 0;
			ea += m & gisa::MF_X ? (u32)slot_ld(s_gpr(op >> 11 & 31)) : m & gisa::MF_PSQ   ? (u32)((s32)(op << 20) >> 20)
			                                                            : m & gisa::MF_STR ? 0
			                                                                               : (u32)(s32)(s16)op;
			const u32 sp = m & gisa::MF_UPD ? ea : (u32)slot_ld(s_gpr(1));
			for (u32 i = F.fa.a0; i < F.fa.a0 + F.fa.na; i++)
			{
				const aot_acc& x = t.p.acc[i];
				if (x.pc != pc)
					continue;
				BAD(x.cls == AMC_PTR && ea >= sp && ea < a.sp && !(F.fl & AFN_ESC), "%08X : in the own frame , said not to be", pc);
				BAD(x.cls == AMC_STACK && (x.fl & AAC_AT) && ea != a.sp + x.addr, "%08X : elsewhere in the frame", pc);
				BAD((x.cls == AMC_GLOBAL || x.cls == AMC_SDA) && ea != x.addr, "%08X : at %08X , said %08X", pc, ea, x.addr);
			}
		}
		c->npc = pc + 4;
		cpu_op_table[g](op);
		c->pc = c->npc;
		enter = (g == gisa::GOP_bx || g == gisa::GOP_bcx || g == gisa::GOP_bcctrx) && c->pc != pc + 4 && ((op & 1) || aot_fn_at(t.p, c->pc) != AOT_NONE);
		while (g == gisa::GOP_bclrx && ns && c->pc == st[ns - 1].lr && (u32)slot_ld(s_gpr(1)) == st[ns - 1].sp)
		{
			const actf& z = st[--ns];
			for (u32 i = 0; i < S_GUEST_END; i++)
				BAD(ss_has(t.p.fn[z.f].fa.pres, i) && slot_ld(i) != z.s[i], "%08X changes %s", t.p.fn[z.f].pc, slot_name(i, nm));
			if (!ns || st[ns - 1].lr != c->pc || st[ns - 1].sp != z.sp)
				break;
		}
	}
#undef BAD
	CHECK(c->pc == P_STOP);
	if (res)
		*res = (u32)slot_ld(s_gpr(3));
	return bad;
}
static void pro(u32 fr)
{
	MFLR(0);
	STW(0, 4, 1);
	STWU(1, 0u - fr, 1);
}
static void epi(u32 fr)
{
	LWZ(0, fr + 4, 1);
	ADDI(1, 1, fr);
	MTLR(0);
	BLR;
}
//functions nobody is known to call yet : one goes on in a third one's start (not known to be one) , so does the next , which lies
//between the two . it is a function all the same : left out , a piece of it behind its last branch was taken for one and the rest
//came to pieces with it
static void t_gap_tail()
{
	start();
	BLR;
	STWU(1, -16, 1);
	ADDI(3, 3, 7);
	ADDI(1, 1, 16);
	const u32 g = later();
	const u32 f = pc_;
	STWU(1, -16, 1);
	const u32 l0 = pc_;
	ADDI(3, 3, -1);
	CMPWI(3, 5);
	const u32 away = later();
	CMPWI(3, 0);
	bc(BNE, l0);
	ADDI(1, 1, 16);
	const u32 z = later();
	const u32 l1 = pc_;
	ADDI(4, 4, 1);
	CMPWI(4, 3);
	bc(BNE, l0);
	b(l0);
	aim(away, BEQ, l1);
	const u32 h = pc_;
	ADDI(3, 3, 1);
	BLR;
	aim(g, 0x48000000, h);
	aim(z, 0x48000000, h);
	pro(16);
	bl(f);
	bl(h);
	epi(16);
	tprog t;
	prog(t, P_CODE);
	CHECK(fn(t, f).nb == 6 && has_blk(t, f, l1) && has_blk(t, f, l0));
	CHECK(aot_fn_at(t.p, l0) == AOT_NONE && aot_fn_at(t.p, l1) == AOT_NONE && fn(t, h).ni == 2);
	done(t);
}
//---- what is one function ----
static void t_parts()
{
	tprog t;
	//a loop whose cold piece is behind another function , no frame : one , though the piece looks like a tail call and the way back too .
	//what is behind a call that doesn't return , and goes on in the loop , is nobody
	{
		start();
		const u32 dies = pc_;
		b(pc_);
		const u32 f = pc_;
		CMPWI(3, 0);
		const u32 l = pc_;
		ADDI(4, 4, 1);
		const u32 x = later();
		const u32 back = pc_;
		ADDI(3, 3, -1);
		CMPWI(3, 0);
		bc(BNE, l);
		BLR;
		const u32 g = pc_;
		STWU(1, -16, 1);
		const u32 gl = pc_;
		CMPWI(3, 0);
		const u32 y = later();
		bl(dies);
		const u32 dead = pc_;
		b(gl);
		const u32 end = pc_;
		aim(y, BNE, end);
		ADDI(1, 1, 16);
		BLR;
		const u32 far = pc_;
		ADDI(4, 4, 5);
		b(back);
		aim(x, BEQ, far);
		const u32 e = pc_;
		MFLR(31);
		bl(f);
		bl(g);
		b(pc_);
		prog(t, e);
		CHECK(t.p.fn.n == 4 && !is_fn(t, far) && !is_fn(t, back) && !is_fn(t, l) && !is_fn(t, dead) && !is_fn(t, gl) && !is_fn(t, end));
		CHECK(has_blk(t, f, far) && has_blk(t, f, back) && fn(t, f).ns == 0 && fn(t, f).ni == 9 && !(fn(t, f).fl & AFN_DUP));
		CHECK((fn(t, f).fl & AFN_LR) && ss_has(fn(t, f).fa.pres, s_gpr(5)));
		done(t);
		//the config names the piece , and one w/ the frame up : functions
		char cfg[96];
		snprintf(cfg, sizeof(cfg), "fn %08X in r4 out r4\nfn %08X in r1 out r1\n", far, end);
		prog(t, e, cfg);
		CHECK(is_fn(t, far) && is_fn(t, end) && !t.p.cfg_bad);
		done(t);
	}
	//one jumps there , later somebody is found who calls it : no part , and what both go to isn't one either
	{
		start();
		const u32 e = pc_;
		const u32 x = later();
		const u32 h = later();
		b(pc_);
		const u32 f = pc_;
		CMPWI(3, 0);
		const u32 y = later();
		STWU(1, -16, 1);
		const u32 z = later();
		ADDI(1, 1, 16);
		const u32 v = later();
		const u32 other = pc_;
		BLR;
		const u32 g = pc_;
		const u32 q = later();
		BLR;
		const u32 to = pc_;
		LI(3, 1);
		const u32 o = later();
		const u32 u = pc_;
		LI(4, 1);
		BLR;
		aim(h, 0x48000001, other);
		aim(v, 0x48000000, u);
		aim(o, 0x48000000, u);
		aim(x, 0x48000001, f);
		aim(y, BEQ, to);
		aim(z, 0x48000001, g);
		aim(q, 0x48000001, to);
		prog(t, e);
		CHECK(t.p.fn.n == 6 && is_fn(t, to) && is_fn(t, u) && fn(t, f).ns == 3);
		done(t);
	}
	//a piece two get to : w/o a frame a function , and what only it goes to is its ; w/ a frame in one of them : a part of both ; in a
	//loop of one of them : the same , the loop stays whole . but not if that is much code
	for (u32 k = 0; k < 4; k++)
	{
		start();
		const u32 f1 = pc_;
		if (k == 1)
			STWU(1, -16, 1);
		const u32 l = pc_;
		CMPWI(3, 7);
		const u32 x = later();
		BLR;
		const u32 mid = pc_;
		LI(9, 9);
		BLR;
		const u32 f2 = pc_;
		ADDI(3, 3, 2);
		const u32 y = later();
		const u32 other = pc_;
		LI(9, 8);
		BLR;
		const u32 pc = pc_;
		if (k == 1)
			ADDI(1, 1, 16);
		for (u32 i = 0; i < (k == 3 ? 600u : 2u); i++)
			ADDI(3, 3, 1);
		CMPWI(3, 9);
		if (k >= 2)
			bc(BNE, l);
		const u32 z = later();
		const u32 e = pc_;
		bl(f1);
		bl(mid);
		bl(f2);
		bl(other);
		b(pc_);
		const u32 last = pc_;
		ADDI(3, 3, 3);
		BLR;
		aim(x, BEQ, pc);
		aim(y, 0x48000000, pc);
		aim(z, 0x48000000, last);
		prog(t, e);
		const bool one = k == 0 || k == 3;
		CHECK(is_fn(t, pc) == one && !is_fn(t, last) && has_blk(t, one ? pc : f1, last));
		CHECK(has_blk(t, f1, pc) == !one && has_blk(t, f2, pc) == !one && fn(t, f1).ns == (one ? 1u : 0u));
		CHECK((((fn(t, f1).fl | fn(t, f2).fl) & AFN_DUP) != 0) == !one);
		done(t);
	}
	//two pieces of 5000 , no frame : over the most a function may have , so it is cut where it goes on
	{
		start();
		const u32 f = pc_;
		for (u32 i = 0; i < 5000; i++)
			ADDI(3, 3, 1);
		const u32 x = later();
		const u32 g = pc_;
		LI(4, 1);
		BLR;
		const u32 p2 = pc_;
		for (u32 i = 0; i < 5000; i++)
			ADDI(3, 3, 1);
		BLR;
		const u32 e = pc_;
		aim(x, 0x48000000, p2);
		bl(f);
		bl(g);
		b(pc_);
		prog(t, e);
		CHECK(t.p.fn.n == 4 && t.p.skipped == 0 && is_fn(t, p2) && fn(t, f).ni == 5001 && fn(t, p2).ni == 5001);
		done(t);
	}
	//a jump table whose address is kept in the frame over a call that has a pointer into it , in a loop : its cases aren't functions
	{
		start();
		const u32 tab = P_DATA + 0x40;
		const u32 g = pc_;
		STW(3, 0, 3);
		BLR;
		const u32 f = pc_;
		pro(48);
		la(4, tab);
		STW(4, 40, 1);
		LI(30, 0);
		const u32 l = pc_;
		ADDI(3, 1, 16);
		bl(g);
		CMPLWI(30, 3);
		const u32 x = later();
		LWZ(9, 40, 1);
		SLWI(0, 30, 2);
		LWZX(0, 9, 0);
		MTCTR(0);
		BCTR;
		u32 c[4];
		for (u32 i = 0; i < 4; i++)
		{
			c[i] = pc_;
			ADDI(30, 30, 1);
			b(l);
		}
		aim(x, BGT, pc_);
		epi(48);
		const u32 e = pc_;
		bl(f);
		b(pc_);
		dp_ = tab;
		for (u32 i = 0; i < 4; i++)
			dw(c[i]);
		prog(t, e);
		CHECK(t.p.fn.n == 3 && t.p.jt.n == 1 && t.p.jt[0].count == 4 && has_blk(t, f, c[3]) && !(fn(t, f).fl & AFN_JTX));
		done(t);
	}
}

#define ORI(a, s, i) w(DI(24, s, a, i))
#define STFS(s, i, a) w(DI(52, s, a, i))
#define LBZ(d, i, a) w(DI(34, d, a, i))
#define STB(s, i, a) w(DI(38, s, a, i))
#define LSWI(d, a, n) w(DAB(31, d, a, n, 597))
#define STSWI(s, a, n) w(DAB(31, s, a, n, 725))
//li r3 , r3 & 1 ; the table's word into ctr
static void sw_load(u32 table, u32 r)
{
	SLWI(0, r, 2);
	la(4, table);
	LWZX(0, 4, 0);
	MTCTR(0);
}
//who breaks the abi , reads what a callee leaves in its arguments , hands an address on by an fpr , .. : asm does
static void t_odd()
{
	tprog t;
	//an address whose low half is 0 , by lis ori or lis alone , kept in memory as a callback is
	for (u32 k = 0; k < 3; k++)
	{
		start();
		const u32 q = 0x80010000u, e = pc_;
		pro(16);
		LI(3, 5);
		bl(q);
		LI(3, 6);
		if (k == 2)
		{
			LI(12, 0);
			w(DI(25, 12, 12, q >> 16));//oris
		}
		else
			LIS(12, q >> 16);
		if (!k)
			ORI(12, 12, 0);
		STW(12, 0, 13);
		LWZ(12, 0, 13);
		MTCTR(12);
		BCTRL;
		epi(16);
		pc_ = q;
		ADDI(3, 3, 1);
		CMPWI(3, 6);
		const u32 x = later();
		LI(3, 0);
		BLR;
		aim(x, BEQ, pc_);
		LI(3, 1);
		BLR;
		prog(t, e);
		u32 r = 1, r2 = 1;
		CHECK((fn(t, q).fl & (AFN_TAKEN | AFN_CALLERS)) == AFN_TAKEN);
		CHECK(!follow(t, e, 2, "low half 0", &r) && !r);
		//its ir , entered w/ 6
		{
			irx* X = irx_new();
			nir_arena* ar = nir_arena_new();
			nfn f;
			f.ar = ar;
			char err[512];
			CHECK(aot_ir(f, t.p, aot_fn_at(t.p, q), 0, AIR_AFTER, err, sizeof(err)));
			slot_st(S_LR, P_STOP);
			slot_st(s_gpr(3), 6);
			CHECK(irint_run(*X, f) == EK_RET);
			r2 = (u32)slot_ld(s_gpr(3));
			nir_arena_free(ar);
			irx_free(X);
		}
		CHECK(!r2);
		done(t);
	}
	//a conditional bctr w/ a table : on to the next insn too . run : both ways ; its ir gets there
	{
		start();
		const u32 tab = P_DATA + 0x40, h = pc_;
		LWZ(3, 0, 5);
		BLR;
		const u32 f = pc_;
		pro(16);
		CMPLWI(3, 1);
		const u32 x = later();
		sw_load(tab, 3);
		CMPWI(3, 0);
		w(0x4C820420);//bnectr
		const u32 on = pc_;
		LI(14, 1);
		LIS(5, 0x8012);
		bl(h);
		epi(16);
		const u32 cs = pc_;
		LI(3, 5);
		aim(x, BGT, pc_);
		epi(16);
		dp_ = tab;
		dw(cs);
		dw(cs);
		const u32 e = pc_;
		pro(16);
		bl(f);
		LIS(5, 0x8013);
		bl(h);
		epi(16);
		prog(t, e);
		CHECK(t.p.jt.n == 1 && t.p.jt[0].all && t.p.jt[0].sure);
		CHECK(!follow(t, e, 0, "conditional bctr") && !follow(t, e, 1, "conditional bctr"));
		const aot_fn& F = fn(t, f);
		CHECK(!ss_has(F.fa.pres, s_gpr(14)) && !ss_has(F.sum.def, s_gpr(14)) && ss_has(F.sum.out, s_gpr(14)));
		for (u32 i = 0; i < F.nb; i++)
			CHECK(t.p.blk[F.b0 + i].pc != on || !(t.p.blk[F.b0 + i].fl & AB_DEAD));
		done(t);
	}
	//.. all of whose cases never return : it may , by the next insn
	{
		start();
		const u32 tab = P_DATA + 0x40, f = pc_;
		w(DAB(21, 3, 0, 2, 0) | 29 << 6 | 29 << 1);//rlwinm r0 , r3 , 2 , 29 , 29
		la(4, tab);
		LWZX(0, 4, 0);
		MTCTR(0);
		CMPWI(3, 0);
		w(0x4C820420);
		LI(14, 1);
		BLR;
		const u32 cs = pc_;
		b(pc_);
		dp_ = tab;
		dw(cs);
		dw(cs);
		const u32 e = pc_;
		pro(16);
		bl(f);
		LI(15, 1);
		epi(16);
		prog(t, e);
		CHECK(t.p.jt.n == 1 && t.p.jt[0].all && !(fn(t, f).fl & AFN_NORET));
		CHECK(!follow(t, e, 0, "a way past the table"));
		done(t);
	}
	//a frame address left in r4 over a call that doesn't look at it , and changes it only sometimes
	{
		start();
		const u32 g = pc_;
		CMPWI(3, 0);
		const u32 x = later();
		LI(4, 0);
		aim(x, BNE, pc_);
		BLR;
		const u32 f = pc_;
		pro(32);
		STW(31, 28, 1);
		LI(31, 5);
		ADDI(4, 1, 28);
		bl(g);
		LI(0, 77);
		CMPWI(4, 0);
		const u32 z = later();
		STW(0, 0, 4);
		aim(z, BEQ, pc_);
		LWZ(31, 28, 1);
		epi(32);
		const u32 e = pc_;
		pro(16);
		bl(f);
		epi(16);
		prog(t, e);
		CHECK(!follow(t, e, 2, "an address over a call") && !ss_has(fn(t, f).fa.pres, s_gpr(31)));
		done(t);
	}
	//the frame's address gets out : in a struct copied by lfd , psq_l , lfs , lwzx + lfdx , lswi , bytes ; as stswi's second
	//register ; as an argument on the stack . the callee writes r31's place
	for (u32 k = 0; k < 8; k++)
	{
		static const char* const nm[] = { "out by lfd", "out by psq_l", "out by lfs", "out by lfdx", "out by lswi", "out by bytes", "out by stswi", "out on the stack" };
		start();
		const u32 g = pc_;
		if (k < 7)
		{
			la(5, P_BUF);
			LWZ(5, k == 6 ? 4 : 0, 5);
		}
		else
			LWZ(5, 8, 1);
		LI(0, 77);
		STW(0, 0, 5);
		BLR;
		const u32 f = pc_;
		pro(48);
		STW(31, 44, 1);
		LI(31, 5);
		ADDI(6, 1, 44);
		LI(5, 1);
		la(9, P_BUF);
		if (k != 6)
		{
			STW(6, 8, 1);
			STW(5, 12, 1);
		}
		switch (k)
		{
		case 0:
			LFD(0, 8, 1);
			STFD(0, 0, 9);
			break;
		case 1:
			PSQ_L(0, 8, 1);
			PSQ_ST(0, 0, 9);
			break;
		case 2:
			LFS(0, 8, 1);
			STFS(0, 0, 9);
			break;
		case 3:
			w(DAB(21, 3, 10, 0, 0) | 28 << 6 | 28 << 1);//r3 & 8 : 0
			ADDI(10, 10, 8);
			w(DAB(31, 0, 1, 10, 599));//lfdx
			STFD(0, 0, 9);
			break;
		case 4:
			ADDI(8, 1, 8);
			LSWI(10, 8, 8);
			STSWI(10, 9, 8);
			break;
		case 5:
			for (u32 i = 0; i < 4; i++)
			{
				LBZ(10, 8 + i, 1);
				STB(10, i, 9);
			}
			break;
		case 6:
			STSWI(5, 9, 8);
			break;
		}
		for (u32 r = 5; r < 12; r++)
			LI(r, 0);
		bl(g);
		LWZ(31, 44, 1);
		epi(48);
		const u32 e = pc_;
		pro(16);
		bl(f);
		epi(16);
		prog(t, e);
		CHECK(!follow(t, e, 2, nm[k]));
		CHECK((fn(t, f).fl & AFN_ESC) && !ss_has(fn(t, f).fa.pres, s_gpr(31)));
		done(t);
		//(those keep to their local then)
		prog(t, e, "assume local_bounds\n");
		CHECK(ss_has(fn(t, f).fa.pres, s_gpr(31)) && (fn(t, f).fa.assumed & AA_LOCAL_BOUNDS));
		done(t);
	}
	//a float array by index , nothing of the frame in it : nothing gets out ; a word of the frame's address written over by a double
	{
		start();
		const u32 f = pc_;
		pro(48);
		STW(31, 44, 1);
		LI(31, 5);
		ADDI(6, 1, 16);
		STW(6, 8, 1);
		STFD(1, 8, 1);
		LFD(2, 8, 1);
		STFD(2, 0, 13);
		LWZ(31, 44, 1);
		epi(48);
		prog(t, f);
		CHECK(!(fn(t, f).fl & AFN_ESC) && ss_has(fn(t, f).fa.pres, s_gpr(31)) && !follow(t, f, 0, "written over"));
		done(t);
	}
	//a constant kept in r14 over a call that changes it , into gqr1 or r13 ; by one that leaves it alone it is one
	for (u32 k = 0; k < 4; k++)
	{
		start();
		const bool q = k < 2, brk = !(k & 1);
		const u32 g = pc_;
		if (brk && q)
			LIS(14, 7);
		else if (brk)
			ADDI(14, 14, 0x100);
		BLR;
		const u32 u = pc_;
		if (q)
			PSQ_L(1, 0x1000, 13);
		else
			LWZ(3, 0, 13);
		BLR;
		const u32 e = pc_;
		pro(16);
		if (q)
			LI(14, 0);
		else
			LIS(14, P_SDA >> 16);
		bl(g);
		if (q)
			MTGQR(1, 14);
		else
			MR(13, 14);
		bl(u);
		epi(16);
		prog(t, e);
		t.p.gqr_boot = 0xFF;
		aot_prove(t.p);
		CHECK(!follow(t, e, 2, q ? "gqr1 from r14" : "r13 from r14"));
		CHECK((q ? t.p.gqr_ok == (brk ? 0xFD : 0xFF) : t.p.sda_ok[1] == !brk));
		done(t);
	}
	//r13 is read in a case of a jump table before it is set
	{
		start();
		const u32 tab = P_DATA + 0x40, set = pc_;
		LIS(13, P_SDA >> 16);
		ORI(13, 13, 0);
		BLR;
		const u32 f = pc_;
		w(DAB(21, 3, 0, 2, 0) | 29 << 6 | 29 << 1);
		la(4, tab);
		LWZX(0, 4, 0);
		MTCTR(0);
		BCTR;
		const u32 c0 = pc_;
		LWZ(3, 0, 13);
		BLR;
		dp_ = tab;
		dw(c0);
		dw(c0 + 4);
		const u32 e = pc_;
		pro(16);
		bl(f);
		bl(set);
		epi(16);
		prog(t, e);
		CHECK(t.p.jt.n == 1 && !t.p.sda_ok[1]);
		done(t);
	}
	//a table's index in r31 over a call : one that changes it , one that doesn't
	for (u32 k = 0; k < 2; k++)
	{
		start();
		const u32 tab = P_DATA + 0x40, g = pc_;
		ADDI(k ? 5 : 31, k ? 5 : 31, 2);
		BLR;
		const u32 h = pc_;
		LI(20, 1);
		BLR;
		const u32 f = pc_;
		pro(16);
		MR(31, 3);
		CMPLWI(31, 1);
		const u32 x = later();
		bl(g);
		sw_load(tab, 31);
		BCTR;
		dp_ = tab;
		for (u32 i = 0; i < 4; i++)
		{
			dw(pc_);
			if (i > 1)
				bl(h);
			else
				LI(3, i);
			epi(16);
		}
		aim(x, BGT, pc_);
		epi(16);
		const u32 e = pc_;
		pro(16);
		bl(f);
		epi(16);
		prog(t, e);
		CHECK(!follow(t, e, 1, "a table's index over a call"));
		CHECK(t.p.jt.n == 1 && t.p.jt[0].count == 2 && t.p.jt[0].all == (k == 1) && !t.p.jt[0].sure);
		CHECK(ss_has(fn(t, e).fa.pres, s_gpr(20)) == (k == 1));
		done(t);
	}
	//blr to what a pointer says (a return kept in a global , a word handed in) : nobody knows , it leaves there . off the
	//stack , out of a saved register : a return
	for (u32 k = 0; k < 5; k++)
	{
		start();
		const u32 h = pc_;
		LI(20, 1);
		MTLR(12);
		BLR;
		const u32 f = pc_;
		if (k == 4)
			pro(16);
		else
			MFLR(k == 3 ? 31 : 12);
		if (k == 0)
		{
			LWZ(11, 0, 3);
			MTLR(11);
		}
		else if (k == 1)
			MTLR(4);
		else if (k == 2)
		{
			STW(12, 0, 13);
			LWZ(0, 0, 13);
			MTLR(0);
		}
		else if (k == 3)
			MTLR(31);
		if (k == 4)
			epi(16);
		else
			BLR;
		const u32 e = pc_;
		pro(16);
		la(3, P_DATA);
		la(4, h);
		bl(f);
		epi(16);
		dw(h);
		prog(t, e);
		const aot_fn& F = fn(t, f);
		CHECK(!follow(t, e, 0, "blr by a pointer"));
		CHECK(!!(F.fl & AFN_LRX) == (k < 3) && ss_has(fn(t, e).fa.pres, s_gpr(20)) == (k > 2));
		nir_arena* ar = nir_arena_new();
		nfn x;
		x.ar = ar;
		char err[512];
		CHECK(aot_ir(x, t.p, aot_fn_at(t.p, f), 0, AIR_AFTER, err, sizeof(err)));
		//(it looks where to)
		for (u32 i = 0; i < x.nseq; i++)
			if (x.n[x.seq[i]].op == OP_ret)
				CHECK((x.n[x.seq[i]].a[0] != 0) == (k < 3));
		if (k < 3)
		{
			irx* X = irx_new();
			slot_st(s_gpr(3), P_DATA);
			slot_st(s_gpr(4), h);
			slot_st(s_gpr(13), P_SDA);
			slot_st(S_LR, P_STOP);
			irint_run(*X, x);
			CHECK(gc_ctx()->pc == (k == 2 ? P_STOP : h));
			irx_free(X);
		}
		nir_arena_free(ar);
		done(t);
	}
}

//small functions in their callers (aot_inl.cpp) : which calls , the ir , what is said of those that can't be
static u32 calls_(const nfn& f)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == OP_call;
	return n;
}
static void t_inline()
{
	start();
	u32 f[12];
	//two insns ; an if and an early return ; writes where it is told (the caller's frame) ; goes on in the first
	f[0] = pc_;
	ADDI(3, 3, 1);
	BLR;
	f[1] = pc_;
	CMPWI(3, 0);
	w(0x4D820020);//beqlr
	bc(BGT, pc_ + 8);
	ADDI(3, 3, 5);
	ADDI(3, 3, 6);
	BLR;
	f[2] = pc_;
	STW(4, 0, 3);
	BLR;
	f[3] = pc_;
	ADDI(3, 3, 2);
	b(f[0]);
	//varargs : cr1.eq is a value like others
	f[4] = pc_;
	bc(0x40860000u, pc_ + 8);//bne cr1
	ADDI(3, 3, 9);
	BLR;
	//a loop ; r1 moves ; lr is read ; what the caller left on the stack ; a syscall ; itself
	f[5] = pc_;
	ADDI(3, 3, -1);
	CMPWI(3, 0);
	bc(BGT, pc_ - 8);
	BLR;
	f[6] = pc_;
	STWU(1, -16, 1);
	ADDI(1, 1, 16);
	BLR;
	f[7] = pc_;
	MFLR(3);
	MTLR(3);
	BLR;
	f[8] = pc_;
	LWZ(3, 8, 1);
	BLR;
	f[9] = pc_;
	w(0x44000002);
	BLR;
	f[10] = pc_;
	CMPWI(3, 0);
	w(0x4D820020);
	ADDI(3, 3, -1);
	b(f[10]);
	//too big but for who asks for it
	f[11] = pc_;
	for (u32 k = 0; k < 60; k++)
		ADDI(3, 3, k);
	BLR;
	const u32 m = pc_;
	MFLR(0);
	STWU(1, -32, 1);
	STW(0, 36, 1);
	u32 at[12];
	for (u32 k = 0; k < 12; k++)
	{
		if (k == 2)
			ADDI(3, 1, 8);
		if (k == 4)
			w(0x4CC63182);//crclr 6
		at[k] = pc_;
		bl(f[k]);
	}
	LWZ(4, 8, 1);
	LWZ(0, 36, 1);
	MTLR(0);
	ADDI(1, 1, 32);
	BLR;
	const u32 e = pc_;
	LIS(1, P_SP >> 16);
	bl(m);
	b(pc_);
	nir_arena* const ar = nir_arena_new();
	nfn g;
	g.ar = ar;
	char msg[512], cfg[128];
	for (u32 y = 0; y < 4; y++)
	{
		snprintf(cfg, sizeof(cfg), y == 1 ? "fn %08X noinline\n" : y == 2   ? "fn %08X inline\n"
		                                                           : y == 3 ? "nopass inline\n"
		                                                                    : "",
		         f[y == 1 ? 1 : 11]);
		tprog t;
		prog(t, e, cfg);
		const u32 i = aot_fn_at(t.p, m);
		const aot_fn& x = fn(t, m);
		u32 ni = x.ni, n = 0;
		for (u32 k = 0; k < x.ns; k++)
		{
			const aot_site& s = t.p.site[x.s0 + k];
			const u32 q = (u32)(std::find(at, at + 12, s.pc) - at);
			CHECK(q < 12 && s.inl == (y != 3 && (q < 5 || (y == 2 && q == 11)) && !(y == 1 && q == 1)));
			ni += s.inl ? t.p.fn[t.p.tgt[s.t0]].ni : 0;
			n += s.inl;
		}
		CHECK(!t.p.cfg_bad && x.ns == 12 && t.p.site[fn(t, f[3]).s0].inl == (y != 3));
		//the insns of all , a call less each , the program's answer is another function's too : what it leaves for its callers stays
		CHECK(aot_ir(g, t.p, i, 0, AIR_AFTER, msg, sizeof(msg)) || !printf("  %s\n", msg));
		CHECK(g.ng == ni + (y != 3) * fn(t, f[0]).ni && calls_(g) == 12 - n && aot_cur.nin == n + 1 + (y != 3));
		CHECK(aot_owner(0) == i && !aot_inlined(0));
		for (u32 k = 0; k < g.ng; k++)
			if (g.g[k].gpc == f[3])
				CHECK(aot_inlined(k) && aot_owner(k) == aot_fn_at(t.p, f[3]) && aot_call_pc(g, k) == at[3]);
			else if (g.g[k].gpc == f[0] && aot_owner(k) != aot_fn_at(t.p, m) && k && g.g[k - 1].gpc == f[3] + 4)
				CHECK(aot_call_pc(g, k) == at[3]);
		//(nobody gets in there by this function)
		avec<an_pt> pt = { 0, 0, 0 };
		CHECK(aot_ir_final(g, msg, sizeof(msg), aot_cur.nopass) || !printf("  %s\n", msg));
		an_points(g, pt);
		CHECK(pt.n);
		for (u32 k = 0; k < pt.n; k++)
			CHECK(pt[k].gpc >= m);
		av_free(pt);
		CHECK(aot_ir(g, t.p, i, 0, AIR_BEFORE, msg, sizeof(msg)) && g.ng == x.ni && calls_(g) == 12);
		//one that may be left is none , whoever says so
		if (!y)
		{
			t.p.site[x.s0 + 9].inl = true;
			CHECK(!aot_ir(g, t.p, i, 0, AIR_AFTER, msg, sizeof(msg)) && strstr(msg, "inline: ") && strstr(msg, "may leave"));
		}
		done(t);
	}
	//a float where a device is , only the caller knows : nobody is left for the interpreter there
	{
		const u32 h = pc_;
		w(0xC0230000);//lfs 1 , 0(3)
		w(0xD0230004);//stfs
		BLR;
		const u32 h0 = pc_;
		LIS(1, P_SP >> 16);
		LIS(3, 0x8001);
		bl(h);
		LIS(3, 0xCC00);
		bl(h);
		b(pc_);
		tprog t;
		const bool fast = jit_fp_fast;
		const u32 msr = gc_ctx()->msr, fpscr = gc_ctx()->fpscr;
		jit_fp_fast = true;
		gc_ctx()->msr |= 0x2000;
		gc_ctx()->fpscr = 0;
		mtag_update();
		prog(t, h0, "nopass variants");
		CHECK(t.p.site[fn(t, h0).s0].inl && t.p.site[fn(t, h0).s0 + 1].inl);
		CHECK(aot_ir(g, t.p, aot_fn_at(t.p, h0), 0, AIR_AFTER, msg, sizeof(msg)) || !printf("  %s\n", msg));
		CHECK(!calls_(g));
		jit_fp_fast = fast;
		gc_ctx()->msr = msr;
		gc_ctx()->fpscr = fpscr;
		mtag_update();
		done(t);
	}
	nir_arena_free(ar);
	//asked for and it can't be : said , the build stops . one we do ourselves is none
	for (u32 k = 5; k < 11; k++)
	{
		tprog t;
		snprintf(cfg, sizeof(cfg), "fn %08X inline\n", f[k]);
		prog(t, e, cfg);
		CHECK(t.p.cfg_bad);
		done(t);
		snprintf(cfg, sizeof(cfg), "nopass inline\nfn %08X inline\n", f[k]);
		prog(t, e, cfg);
		CHECK(!t.p.cfg_bad);
		done(t);
	}
	aot_config c;
	aot_config_init(c);
	CHECK(aot_config_parse(c, "fn 80004000 inline\nfn 80004000 noinline\nfn 80004100 inline", msg, sizeof(msg)) && c.fn.n == 2 && c.fn[0].fl == ACF_NOINLINE && c.fn[1].fl == ACF_INLINE);
	CHECK(!aot_config_parse(c, "fn 80004000 inline 3", msg, sizeof(msg)));
	CHECK(aot_config_parse(c, "fn 80004000 nonote\nfn 80004100 noinline", msg, sizeof(msg)) && c.fn.n == 2 && c.fn[0].fl == (ACF_NOINLINE | ACF_NONOTE) && c.fn[1].fl == ACF_NOINLINE);
	CHECK(!aot_config_parse(c, "fn 80004000 nonote 1", msg, sizeof(msg)) && strstr(msg, "line 1: ") && strstr(msg, " nonote , ") && !aot_config_parse(c, "fn nonote", msg, sizeof(msg)));
	aot_config_free(c);
}

static int t_aot_find()
{
	fails = 0;
	fz_cfg fc;
	fz_default(fc);
	fc.iters = 1;
	fc.verbose = 0;
	fz_op(gisa::GOP_addi, fc);
	fz_state();
	gc_ctx()->msr |= 0x2000;
	mtag_update();
	gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	jit_fp_fast = true;
	jit_debug.validate = true;
	jit_board = true;
	rt_fm_on = 1;
	t_tables();
	t_find();
	t_config();
	t_facts();
	t_gap_tail();
	t_parts();
	t_tail_in();
	t_vars();
	t_assume();
	t_edges();
	t_unread();
	t_stray();
	t_sibling();
	t_own();
	t_own_far();
	t_tool();
	t_odd();
	t_inline();
	t_random();
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_update();
	return fails;
}
UNIT_TEST(aot_find, t_aot_find);
#endif
