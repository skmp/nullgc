//whole functions as A32 ir (gc/aot/aot_a32.cpp , pins.h) : what stays in registers over calls , what the ra validator says to
//ir that breaks the rules , random programs by both allocators , the text read back . on arm hosts they run
//(a32_emit_t mode 2 , the callees in the interpreter) against irint : the registers at the end , and at every call the state a
//special return would write back . every guest program is made here
#include "unit.h"
#if NGC_AOT
#include "jit_fuzz.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/cpu_ops.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/pins.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot.h"
#include "gc/aot/aot_hle.h"
#include "gc/aot/aot_opt.h"
#include "aot_hle_test.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_conv.h"
#if NGC_JIT_A32
#include <cfenv>
#include <sys/mman.h>
#endif

bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode);

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static nir_arena *ar, *ar2;
static char err[512];
static char txt[4 << 20], txt2[4 << 20];

//---- by hand ----
//parsed (M) , w/ registers . pins : the jit's pins and registers in a block , over a whole function
static bool final_of(nfn& f, const char* t, bool pins = true)
{
	static const jit_pass* const pp[] = { &P_ossa, &P_a32_legal, &P_a32_sel, &P_a32_mem, &P_pins, &P_ra, &P_a32_peep };
	static const jit_profile pv = { "aot_a32_pins", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pp, 7, true, true };
	nfn_init(f, ar);
	f.hd = &kA32;
	bool ok = nir_parse(f, t, err, sizeof(err)) && (pins ? pm_run(f, pv, err, sizeof(err)) : aot_ir_final(f, err, sizeof(err), ANP_FRAME));
	if (!ok)
		printf("  %s\n", err);
	return ok;
}
static u32 count(const nfn& f, u32 op, u32 s)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == op && slot_of(f.n[f.seq[i]].a[0]) == s;
	return n;
}
static u32 count_op(const nfn& f, u32 op)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == op;
	return n;
}
//r31 counts , r3 goes in and comes back , r30 is only read , a call in a loop
#define T_LOOP(call, ret) \
	"rgn @80004000 mtag=0x0 props=0xA\n" \
	"b0 @00000000 succ=b1,-\n  %0 = br b1\n" \
	"b1 @80004000 succ=b1,b2\n  %1:i32 = ld_slot r31\n  %2:i32 = add %1, #1\n  %3:i32 = st_slot r31, %2\n" \
	"  %4:i32 = ld_slot r3\n  %14:i32 = ld_slot r30\n  %5:i32 = add %4, %14\n  %6:i32 = st_slot r3, %5\n" \
	"  %7 = call " call " aux=0x80005000\n" \
	"  %8:i32 = ld_slot r3\n  %9:i32 = ld_slot r31\n  %15:i32 = ld_slot r30\n  %16:i32 = add %9, %15\n  %10:i1 = cmpeq %8, %16\n  %11 = cbr %10, b1, b2\n" \
	"b2 @80004010 succ=-,-\n  %12 = ret _, " ret "\n"
//the line w/ `has` (after the one w/ `from`) taken out of txt , into txt2
static bool cut(const char* from, const char* has)
{
	const char* p = strstr(txt, from);
	p = p ? strstr(p, has) : 0;
	if (!p)
		return false;
	while (p > txt && p[-1] != '\n')
		p--;
	const char* e = strchr(p, '\n') + 1;
	memcpy(txt2, txt, p - txt);
	strcpy(txt2 + (p - txt), e);
	return true;
}
//`has` replaced
static bool swp(const char* has, const char* by)
{
	const char* p = strstr(txt, has);
	if (!p)
		return false;
	memcpy(txt2, txt, p - txt);
	strcpy(txt2 + (p - txt), by);
	strcat(txt2, p + strlen(has));
	return true;
}
static bool valid(const char* t)
{
	nfn g;
	nfn_init(g, ar2);
	if (!nir_parse(g, t, err, sizeof(err)))
	{
		printf("  parse: %s\n", err);
		CHECK(false);
		return false;
	}
	g.props |= P_FN;//(not in the text)
	cfg_build(g);
	return nir_validate(g, err, sizeof(err)) && ((g.props & P_GRA) || ra_validate(g, *g.hd, err, sizeof(err)));
}
static u32 pin_hr(const nfn& f, u32 s)
{
	const u32 p = pin_of(f, s);
	return p == 0xFF ? (u32)HR_NONE : f.pin[p].hr;
}
static void t_hand()
{
	const u32 r3 = s_gpr(3), r30 = s_gpr(30), r31 = s_gpr(31);
	nfn f;
	char t[256], h1[8], h3[8];
	CHECK(final_of(f, T_LOOP("<in r3 out r3 r4>", "<in r3>")));
	nir_print(f, txt, sizeof(txt));
	//r31 : never in the context (the ret doesn't want it) , over the call in a callee saved register
	CHECK(pin_hr(f, r31) != HR_NONE && count(f, OP_h_ldctx, r31) == 1 && count(f, OP_h_stctx, r31) == 0);
	CHECK(hr_units(kA32, pin_hr(f, r31)) & kA32.bank[0].callee);
	CHECK(count(f, OP_h_ldctx, r30) == 1);
	//r3 : stored before it , loaded after it ; what the ret needs is in the context by then
	CHECK(pin_hr(f, r3) == HR_NONE || (count(f, OP_h_stctx, r3) == 1 && count(f, OP_h_ldctx, r3) == 2));
	hr_name(&kA32, pin_hr(f, r31), h1);
	snprintf(t, sizeof(t), "r31=%s*", hr_name(&kA32, pin_hr(f, r31), h1));
	CHECK(strstr(txt, t) != 0);
	snprintf(t, sizeof(t), " r30=%s ", hr_name(&kA32, pin_hr(f, r30), h1));
	CHECK(strstr(txt, t) != 0);
	CHECK(valid(txt));
	//the rules broken , one at a time
	snprintf(t, sizeof(t), "r31:reg:%s", hr_name(&kA32, pin_hr(f, r31), h1));
	CHECK(swp(t, "") || printf("%s", txt) < 0);
	//(the context hasn't r31 and the state map doesn't say where it is)
	CHECK(!valid(txt2));
	CHECK(swp(t, "r31:reg:r2") && !valid(txt2));
	snprintf(t, sizeof(t), "r31:home:%s", hr_name(&kA32, pin_hr(f, r31), h1));
	{
		char u[64];
		snprintf(u, sizeof(u), "r31:reg:%s", hr_name(&kA32, pin_hr(f, r31), h1));
		CHECK(swp(u, t) && !valid(txt2));
	}
	CHECK(swp("out r3-r4", "out r3-r4 r31") && !valid(txt2));//the callee changes it
	CHECK(swp("<in r3 out", "<in r3 r31 out") && !valid(txt2));//reads it
	CHECK(swp("%12 = h_ret _, <in r3>", "%12 = h_ret _, <in r3>") || swp("h_ret _, <in r3>", "h_ret _, <in r3>"));
	CHECK(swp("h_ret _, <in r3>", "h_ret _, <in r3 r31>") && !valid(txt2));//the callers want it
	CHECK(swp("h_ret _, <in r3>", "h_ret _, <in r3 r30>") && valid(txt2));//(that one was only read)
	if (pin_hr(f, r3) != HR_NONE)
	{
		CHECK(cut("b1 @", "h_stctx r3") && !valid(txt2));
		snprintf(t, sizeof(t), "aux=0x%X gi", pin_hr(f, r3));
		CHECK(cut("h_call", "h_pinwr r3") && !valid(txt2));
		hr_name(&kA32, pin_hr(f, r3), h3);
	}
	//an unknown callee : everything there before it , all of it loaded again
	CHECK(final_of(f, T_LOOP("<*>", "<*>")));
	nir_print(f, txt, sizeof(txt));
	CHECK(count(f, OP_h_stctx, r31) >= 1 && valid(txt) && strstr(txt, "* stored") == 0);
	//one that leaves at a test for ram (gc/aot/aot_share.cpp) : all of it in the context
	CHECK(final_of(f, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0 = br b1\n"
	                  "b1 @80004000 succ=b3,b2\n  %1:i32 = ld_slot r31\n  %2:i32 = add %1, #1\n  %3:i32 = st_slot r31, %2\n  %4:i1 = cmpeq %2, #77\n  %5 = cbr %4, b3, b2\n"
	                  "b2 @80004010 succ=b1,b4\n  %6 = call <in r3 out r3> aux=0x80005000\n  %7:i32 = ld_slot r3\n  %8:i1 = cmpeq %7, #0\n  %9 = cbr %8, b1, b4\n"
	                  "b3 @00000000 succ=-,- fl=0x4\n  %10 = exit #8 aux=0x80004000\n"
	                  "b4 @80004020 succ=-,-\n  %11 = ret _, <in r3>\n"));
	nir_print(f, txt, sizeof(txt));
	CHECK(pin_hr(f, r31) != HR_NONE && valid(txt) && cut("b3 @", "h_stctx r31") && !valid(txt2));
	//a leaf : one the callee saves
	CHECK(final_of(f, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0 = br b1\n"
	                  "b1 @80004000 succ=b1,b2\n  %1:i32 = ld_slot r3\n  %2:i32 = add %1, #1\n  %3:i32 = st_slot r3, %2\n  %4:i1 = cmpeq %2, #77\n  %5 = cbr %4, b2, b1\n"
	                  "b2 @80004010 succ=-,-\n  %6 = ret _, <in r3>\n"));
	aot_a32 s;
	aot_a32_stats(f, &s, true);
	CHECK(pin_hr(f, r3) != HR_NONE && s.save && s.emitted && s.bytes);
	aot_a32_head(f, s, txt, sizeof(txt));
	CHECK(strstr(txt, "regs     ") != 0);
	//two slots never live together : one register
	CHECK(final_of(f, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0 = br b1\n"
	                  "b1 @80004000 succ=b1,b2\n  %1:i32 = ld_slot r20\n  %2:i32 = add %1, #1\n  %3:i32 = st_slot r20, %2\n  %4:i1 = cmpeq %2, #77\n  %5 = cbr %4, b2, b1\n"
	                  "b2 @80004010 succ=b3,-\n  %6 = call <in out r3> aux=0x80005000\n  %7:i32 = st_slot r21, #5\n  %8 = br b3\n"
	                  "b3 @80004020 succ=b3,b4\n  %9:i32 = ld_slot r21\n  %10:i32 = add %9, #1\n  %11:i32 = st_slot r21, %10\n  %15 = call <in out r3> aux=0x80005000\n  %12:i1 = cmpeq %10, #77\n  %13 = cbr %12, b4, b3\n"
	                  "b4 @80004030 succ=-,-\n  %14 = ret _, <in r3>\n"));
	CHECK(pin_hr(f, s_gpr(21)) != HR_NONE);
	nir_print(f, txt, sizeof(txt));
	CHECK(valid(txt));
	//rlwimi after rlwimi into a pinned register whose old value the first one reads
	CHECK(final_of(f, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0 = br b1\n"
	                  "b1 @80004000 succ=b1,b2\n  %1:i32 = ld_slot r4\n  %2:i32 = ld_slot r5\n  %3:i32 = ld_slot r9\n  %4:i32 = slw %2, #8\n"
	                  "  %5:i32 = rotlmi %1, #0, %4 aux=0xFF\n  %6:i32 = rotlmi %3, #16, %5 aux=0xFF0000\n  %7:i32 = st_slot r4, %6\n"
	                  "  %8 = call <in out r3> aux=0x80005000\n  %9:i32 = ld_slot r3\n  %10:i1 = cmpeq %9, #0\n  %11 = cbr %10, b2, b1\n"
	                  "b2 @80004010 succ=-,-\n  %12 = ret _, <in r4>\n"));
	CHECK(pin_hr(f, s_gpr(4)) != HR_NONE && count_op(f, OP_a32_bfi) == 2);
	//both lanes in one register , set on one of two ways to the ret , which wants a lane of it : either one is stored
	for (u32 k = 0; k < 3; k++)
	{
		static const char* const want[] = { "f30.0", "f30.1", "f30" };
		char u[2048];
		snprintf(u, sizeof(u), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0 = br b1\n"
		                       "b1 @80004000 succ=b2,b4\n  %%1:i32 = ld_slot r3\n  %%2:i1 = cmpeq %%1, #7\n  %%3 = cbr %%2, b2, b4\n"
		                       "b2 @80004010 succ=b3,-\n  %%4:f32 = fmld %%1\n  %%5:f64 = fcvt_sd %%4\n  %%6:f64 = st_slot f30.0, %%5\n  %%7:f64 = st_slot f30.1, %%5\n  %%8 = br b3\n"
		                       "b3 @80004020 succ=b4,b5\n  %%9 = call <in r3 out r3> aux=0x80005000\n  %%10:i32 = ld_slot r3\n  %%11:f32 = fmld %%10\n  %%12:f64 = fcvt_sd %%11\n  %%13:f64 = ld_slot f30.0\n"
		                       "  %%14:cr4 = ffcmp %%12, %%13\n  %%15:i1 = crbit %%14, #2\n  %%16 = cbr %%15, b4, b5\n"
		                       "b4 @80004030 succ=-,-\n  %%17 = ret _, <in r3 %s>\n"
		                       "b5 @80004040 succ=b4,b3\n  %%18 = call <in r3 out r3> aux=0x80005000\n  %%19:i32 = ld_slot r3\n  %%20:f32 = fmld %%19\n  %%21:f64 = fcvt_sd %%20\n  %%22:f64 = ld_slot f30.0\n"
		                       "  %%23:cr4 = ffcmp %%21, %%22\n  %%24:i1 = crbit %%23, #0\n  %%25 = cbr %%24, b4, b3\n",
		         want[k]);
		CHECK(final_of(f, u));
		const u32 q = pin_of(f, S_PS0 + 30);
		CHECK(q != 0xFF && f.pin[q].tw);
		CHECK((k == 1 || count(f, OP_h_stctx, S_PS0 + 30) + count(f, OP_a32_fpst, S_PS0 + 30)) && (k == 0 || count(f, OP_h_stctx, S_PS1 + 30) + count(f, OP_a32_fpst, S_PS1 + 30)));
	}
}

//---- programs ----
#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u
#define P_SP 0x80400000u
#define P_MEM 4096
static u32 pc_;
static void w(u32 x)
{
	g_w32(pc_ & 0x01FFFFFF, x);
	pc_ += 4;
}
#define DAB(po, d, a, b, xo) ((po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
static u32 rnd(u32 n)
{
	return fz_rnd() % n;
}
//a leaf uses the volatile ones , the others the saved ones too
static u32 rr(bool top)
{
	return top && rnd(2) ? 14 + rnd(17) : 3 + rnd(8);
}
//singles and pairs only : f26-f28 (the outermost one's) are one float in both lanes , f29-f31 and the volatile ones may be two
static bool sgl;
static u32 fr(bool top)
{
	if (sgl && top)
		return rnd(4) ? 26 + rnd(6) : 1 + rnd(8);
	return top && rnd(2) ? 14 + rnd(18) : 1 + rnd(8);
}
static u32 cf(bool top)
{
	return top ? rnd(5) : rnd(2);
}
static void sgl_op(bool top)
{
	const u32 x = fr(top), y = fr(top), z = fr(top), c = fr(top), o = 40 + rnd(4) * 4;
	const bool one = x >= 26 && x < 29;
	switch (rnd(12))
	{
	case 0:
		return w(DI(48, x, 1, o));//lfs
	case 1:
		return w(DI(52, x, 1, o));//stfs
	case 2:
		return w(DAB(59, x, y, z, 21));//fadds
	case 3:
		return w(DAB(59, x, y, z, 20));//fsubs
	case 4:
		return w(DAB(59, x, y, 0, 25) | z << 6);//fmuls
	case 5:
		return w(DAB(59, x, y, z, 29) | c << 6);//fmadds
	case 6:
		return w(DAB(63, cf(top) << 2, x, y, 0));//fcmpu
	case 7:
		return w(DAB(4, cf(top) << 2, x, y, 64));//ps_cmpu1
	case 8:
		return w(60u << 26 | x << 21 | 1 << 16 | (40 + rnd(2) * 8));//psq_st , both lanes
	case 9:
		return w(DAB(4, x, y, one ? y : z, rnd(2) ? 592 : 528));//ps_merge11 , ps_merge00
	case 10:
		return w(one ? DAB(59, x, x, y, 21) : DAB(4, x, y, z, 21));//ps_add
	default:
		return w(one ? DI(48, x, 1, o) : 56u << 26 | x << 21 | 1 << 16 | (40 + rnd(2) * 8));//psq_l
	}
}
static void rnd_op(bool top)
{
	if (sgl && rnd(2))
		return sgl_op(top);
	const u32 d = rr(top), a = rr(top), b = rr(top), rc = rnd(4) == 0, x = fr(top), y = fr(top), z = fr(top);
	switch (rnd(sgl ? 13 : 20))
	{
	case 0:
	case 1:
		return w(DAB(31, d, a, b, 266) | rc);//add
	case 2:
		return w(DI(14, d, a, fz_rnd()));//addi
	case 3:
		return w(DAB(31, d, a, b, 40) | rc);//subf
	case 4:
		return w(DAB(21, d, a, rnd(32), 0) | (fz_rnd() & 0x3FE) | rc);//rlwinm
	case 5:
		return w(DI(11, cf(top) << 2, a, fz_rnd()));//cmpwi
	case 6:
		return w(DAB(31, cf(top) << 2, a, b, 32));//cmplw
	case 7:
		return w(DI(12, d, a, fz_rnd()));//addic
	case 8:
		return w(DAB(31, d, a, b, 138) | rc);//adde
	case 9:
		return w(DI(36, d, 1, 8 + rnd(8) * 4));//stw
	case 10:
		return w(DI(32, d, 1, 8 + rnd(8) * 4));//lwz
	case 11:
		return w(DAB(31, d, a, b, 459));//divwu : C
	case 12:
		return w(DAB(31, a, d, b, 316));//xor
	case 13:
		return w(DI(48, x, 1, 40 + rnd(4) * 4));//lfs
	case 14:
		return w(DI(52, x, 1, 40 + rnd(4) * 4));//stfs
	case 15:
		return w(DAB(59, x, y, z, 21));//fadds
	case 16:
		return w(DAB(59, x, y, z, 20));//fsubs
	case 17:
		return w(DAB(63, x, 0, y, 72));//fmr
	case 18:
		return w(DAB(63, x, y, z, 21));//fadd
	default:
		return w(DAB(63, cf(top) << 2, x, y, 0));//fcmpu
	}
}
static void bl(u32 to)
{
	w(0x48000001 | ((to - pc_) & 0x3FFFFFC));
}
//shared values and host pointers (gc/aot/aot_share.cpp , aot_hp.cpp) in the frame : ints at 8 .. 39 , floats at 40 .. 55 . a loop
//w/ the same loads and index sums in several blocks , pointers a step at a time up and down , floats through one
static void sh_index(u32 m)
{
	w(DI(rnd(4) ? 40 : 42, 6, 3, 0));//lhz / lha
	w(DAB(21, 6, 6, 0, 0) | 30 << 6 | 31 << 1);//& 3
	w(DI(7, 7, 6, m));//mulli
	w(DAB(31, 7, 7, 1, 266));
	w(DI(32, 8, 7, 8 + 4 * rnd(2)));
}
static void sh_some(u32 m, bool fp)
{
	switch (rnd(fp ? 8 : 6))
	{
	case 0:
		return sh_index(m);
	case 4:
		w(DI(7, 7, 9, 12));//the count's , 12 .. 36
		w(DAB(31, 7, 7, 1, 266));
		return w(DI(32, 8, 7, 0));
	case 5:
		w(DI(7, 7, 5, 7));//the same every time
		return w(DAB(31, 7, 7, 5, 235));//mullw
	case 1:
		return w(DI(32, 7, 4, 4 * rnd(2)));
	case 2:
		return w(DI(36, 8, 4, 4 * rnd(2)));
	case 3:
		return w(DI(44, 7, 3, 2 * rnd(2)));//sth
	case 6:
		return w(DI(48, 1 + rnd(4), 10, 4 * rnd(2)));//lfs
	default:
		return w(DI(52, 1 + rnd(4), 10, 4 * rnd(2)));
	}
}
static void sh_part(bool fp)
{
	const u32 m = 4 * (1 + rnd(3)), up = rnd(4) ? 4 : (u32)-4;
	w(DAB(21, 1, 11, 0, 0) | (rnd(8) == 0) << 6 | 31 << 1);//r11 : r1 , or 0x00.. (ram here , but not to a test)
	w(DI(14, 3, 11, 8 + 2 * rnd(4)));
	w(DI(14, 4, 1, up == 4 ? 16 : 28));
	w(DI(14, 10, 1, 40));
	w(DI(14, 9, 0, 1 + rnd(3)));
	const u32 lp = pc_;
	sh_index(m);
	for (u32 k = 1 + rnd(3); k--;)
	{
		sh_some(m, fp);
		const u32 at = pc_;
		w((rnd(2) ? 0x40800000 : 0x41800000) | rnd(8) << 16);
		for (u32 n = 1 + rnd(3); n--;)
			sh_some(m, fp);
		g_w32(at & 0x01FFFFFF, g_r32(at & 0x01FFFFFF) | (pc_ - at));
		sh_index(m);
		w(DI(11, 0, 8, rnd(16)));
	}
	w(DI(14, 3, 3, 2 * (1 + rnd(3))));
	w(DI(14, 4, 4, up));
	w(DI(14, 10, 10, 4));
	w(DI(13, 9, 9, 0xFFFF));
	w(0x40820000 | ((lp - pc_) & 0xFFFC));
}
//a function of nb parts , calls to to[n] . top : r14-r31 , f14-f31 and cr2-cr4 are its own to change (the outermost one)
//calls of functions we do ourselves (gc/aot/aot_hle.h) : hf_ , 0 : none . new values after it for what they leave
//something in , sometimes not for one
static u32 hf_[3];
static void hle_call()
{
	const u32 k = rnd(3), miss = rnd(3) ? 99 : rnd(14);
	if (k)
	{
		w(DI(14, 3, 1, 8 + rnd(4) * (rnd(3) ? 4 : 1)));
		//(not from or to the floats : a nan read as an int is another there . the code , or on itself)
		if (k == 1 && rnd(4))
		{
			w(DI(15, 4, 0, P_CODE >> 16));
			w(DI(24, 4, 4, (P_CODE & 0xFFFF) + rnd(256)));
		}
		else
			w(k == 2 ? DI(14, 4, 3 + rnd(8), rnd(256)) : DI(14, 4, 1, 8 + rnd(12)));
		w(DI(14, 5, 0, rnd(20)));
	}
	else
		w(DAB(63, 1, 0, 1, 264));//(fabs : no nans of its own)
	bl(hf_[k]);
	if (!k)
		w(DAB(63, 1, 0, 1, 12));//(frsp : singles are all there is)
	for (u32 r = 0; r < 13; r++)
		if (r != miss && r != 1 && r != 2 && !(r == 3 && k))
			w(DI(32, r, 1, 8 + 4 * rnd(8)));
	if (miss != 13)
		w(0x7C0C2120 | (3 + rnd(8)) << 21);//mtcrf : cr0 cr1 cr6
	w(DI(12, 0, 0, rnd(2) - 1));
	w(DAB(31, 12, 9, 0, 467));
}
static u32 gen_fn(u32 nb, u32 len, const u32* to, u32 n, bool top)
{
	const u32 pc0 = pc_;
	static u32 fix[256], ft[256];
	u32 nf = 0, nsh = 0;
	w(0x7C0802A6);//mflr r0
	w(DI(37, 1, 1, -80));//stwu
	w(DI(36, 0, 1, 84));
	w(DI(36, 31, 1, 72));
	for (u32 r = 0; r < 8; r++)
		w(DI(36, 3 + r % 4, 1, 8 + r * 4));
	for (u32 r = 0; r < 4; r++)
		w(DI(52, 1 + r, 1, 40 + r * 4));
	for (u32 r = 26; r < 32 && sgl && top; r++)
		w(DI(48, r, 1, 40 + r % 4 * 4));
	for (u32 b = 0; b < nb; b++)
	{
		const u32 k = rnd(8);
		for (u32 i = 0; i < nf;)
			if (ft[i] == b)
			{
				g_w32(fix[i] & 0x01FFFFFF, g_r32(fix[i] & 0x01FFFFFF) | ((pc_ - fix[i]) & 0xFFFC));
				fix[i] = fix[--nf];
				ft[i] = ft[nf];
			}
			else
				i++;
		if (rnd(3) == 0 && nsh++ < 4)//(the runs' frame has no room for the names of more)
			sh_part(top);
		u32 lp = 0;
		if (k <= 1)
		{
			w(DI(14, 31, 0, 1 + rnd(5)));
			lp = pc_;
		}
		for (u32 i = 0, l = 1 + rnd(len); i < l; i++)
			rnd_op(top);
		if (n && (k == 1 || k == 2 || k == 3))
			hf_[0] && rnd(3) ? hle_call() : bl(to[rnd(n)]);
		if (k == 1)
			rnd_op(top);
		if (k <= 1)
		{
			w(DI(13, 31, 31, 0xFFFF));//addic.
			w(0x40820000 | ((lp - pc_) & 0xFFFC));//bne
		}
		else if (k == 4 && n)
		{
			const u32 t = to[rnd(n)];
			w(DI(15, 12, 0, t >> 16));
			w(DI(24, 12, 12, t));
			w(0x7D8903A6);
			w(0x4E800421);//bctrl
		}
		else if (k >= 5 && b + 1 < nb && nf < 250)
		{
			fix[nf] = pc_;
			ft[nf++] = b + 1 + rnd(nb - b - 1 < 6 ? nb - b - 1 : 6);
			w((rnd(2) ? 0x40800000 : 0x41800000) | (cf(top) * 4 + rnd(4)) << 16);
		}
	}
	for (u32 i = 0; i < nf; i++)
		g_w32(fix[i] & 0x01FFFFFF, g_r32(fix[i] & 0x01FFFFFF) | ((pc_ - fix[i]) & 0xFFFC));
	w(DI(32, 0, 1, 84));
	w(DI(32, 31, 1, 72));
	w(DI(14, 1, 1, 80));
	w(0x7C0803A6);//mtlr r0
	w(0x4E800020);
	return pc0;
}
static void prog(aot_prog& p, aot_config& c, u32 entry, const char* lines = "")
{
	aot_config_init(c);
	c.assume &= ~(u32)AA_DIV_DEFINED;
	CHECK(aot_config_parse(c, lines, err, sizeof(err)));
	CHECK(aot_config_parse(c, "gqr 0 = 0\n", err, sizeof(err)));
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	p.entry = entry;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	aot_find(p);
	aot_graph(p);
	aot_hle_mark(p);
	do
		aot_sums(p);
	while (aot_hle_refuse(p));
	aot_vars_none(p);
}
//what every callee here reads and changes at most (hle : cr6 , by hle_put's sqrt)
static void sums(aot_prog& p, bool hle)
{
	for (u32 j = 0; j < p.fn.n; j++)
	{
		aot_sum& s = p.fn[j].sum;
		//(hle_put's are looked at as they are)
		const aot_cfn* k = aot_config_fn(*p.cfg, p.fn[j].pc);
		if (k && k->hle)
			continue;
		s.ok = true;
		s.out = s.in = ss_none();
		static const char* const o[] = { "r0", "r3-r12", "f1-f8", "cr0-cr1", "ca", "lr", "ctr", "fpscr" };
		for (u32 k = 0; k < sizeof(o) / sizeof(o[0]); k++)
			ss_word(&s.out, o[k], (u32)strlen(o[k]));
		static const char* const i[] = { "r0-r12", "f1-f8", "cr0-cr1", "ca", "so", "lr", "ctr", "fpscr", "msr", "hid2" };
		for (u32 k = 0; k < sizeof(i) / sizeof(i[0]); k++)
			ss_word(&s.in, i[k], (u32)strlen(i[k]));
		if (hle)
			ss_word(&s.out, "cr6", 3);
		//(gen_fn's frame)
		s.chg = s.out;
		ss_word(&s.chg, "r31", 3);
		s.mrd = s.mwr = AMC_ALL;
	}
	//conventions of these , any of them : what is chosen for them in earnest needs more than one function to show
	const u32 no = rnd(16), g0 = rnd(4), d0 = rnd(8);
	for (u32 j = 0; j < p.fn.n && !(p.cfg->nopass & (ANP_CONV | ANP_SUMS)); j++)
	{
		nir_conv& c = av_add(p.conv);
		memset(&c, 0, sizeof(c));
		const aot_sum& s = p.fn[j].sum;
		const aot_cfn* k = aot_config_fn(*p.cfg, p.fn[j].pc);
		if (k && k->hle)
			continue;
		u32 g = 0, d = 0;
		const u32 g1 = rnd(4), d1 = rnd(8), few = rnd(4);
		for (u32 x = 0; x < S_FPSCR; x++)
		{
			const bool r = x == S_GPR + 1 || (x >= S_GPR + 3 && x <= S_GPR + 10) || x == S_LR;
			if ((!r && (x < S_PS0 + 1 || (x > S_PS0 + 8 && x < S_PS1 + 1) || x > S_PS1 + 8)) || (r ? g == 4 : d == 8) || rnd(few + 1))
				continue;
			const bool both = (ss_has(s.chg, x) && !ss_has(s.out, x)) || !rnd(5) || x == S_GPR + 1;
			c.in[c.ni++] = { (u8)x, (u8)(r ? mk_hr(A32C_G, (g1 + g++) & 3) : mk_hr(A32C_D, (d1 + d++) & 7)), (u8)(both ? CVF_BOTH : 0), 0, 0 };
		}
		static const u8 o[] = { 3, 4, S_PS0 + 1, S_PS1 + 1 };
		for (u32 q = 0; q < 4; q++)
			if (no >> q & 1)
				c.out[c.no++] = { o[q], (u8)(q < 2 ? mk_hr(A32C_G, (g0 + q) & 3) : mk_hr(A32C_D, (d0 + q) & 7)), 0, 0, 0 };
	}
}

#if NGC_JIT_A32
//---- runs ----
#define NST (S_FPSCR - 0)//slots compared
struct mstate
{
	u64 s[NST];
};
static u64 sd[NST];
static u8 mem1[P_MEM], mem2[P_MEM];
static void st_set()
{
	gc_context* c = gc_ctx();
	for (u32 s = 0; s < NST; s++)
		slot_st(s, sd[s]);
	slot_st(s_gpr(1), P_SP);
	slot_st(S_LR, P_STOP);
	for (u32 i = 0; i < P_MEM; i += 4)
	{
		float v = (float)(s32)(i - 1500) / 8;
		u32 x;
		memcpy(&x, &v, 4);
		g_w32((P_SP & 0x01FFFFFF) - P_MEM + i, x);
	}
	c->fpscr = 0;
	fesetround(FE_TONEAREST);//(what fz_state's fpscr had : neon doesn't follow it)
	//(the config's : a type that is none gives what was there , in the interpreter's callees)
	c->spr_gqr[0] = 0;
	mtag_gqr_changed();
	mtag_update();
	c->pc = c->npc = 0;
	c->scyc = 1000;
	c->snext = 1ull << 60;
}
static void st_get(mstate& m, u8* mem)
{
	for (u32 s = 0; s < NST; s++)
		m.s[s] = slot_ld(s);
	for (u32 i = 0; i < P_MEM && mem; i++)
		mem[i] = g_r8((P_SP & 0x01FFFFFF) - P_MEM + i);
}
static bool nan64(u64 v)
{
	return (v & ~(1ull << 63)) > 0x7FFull << 52;
}
//what irint_vm_junk leaves in slot s , as slot_ld has it
static u64 irint_junk(u32 s)
{
	const u32 ty = slot_inf(s).ty;
	return ty == T_F64 ? 0x40DEADBEEF000001ull : ty == T_I1 || ty == T_CR4 ? 1
	                                             : ty == T_I8              ? 0x01
	                                                                       : 0xEF000001u;
}
static u32 bad_at(const mstate& a, const mstate& b)
{
	for (u32 s = 0; s < NST; s++)
		//(neon has one nan , the others keep the operand's)
		if (a.s[s] != b.s[s] && !(s >= S_PS0 && s < S_CR && nan64(a.s[s]) && nan64(b.s[s])))
			return s;
	return NST;
}
//a float under the smallest single that isn't denormal : neon makes it 0 , what comes after isn't the same any more
static bool tiny(const mstate& m)
{
	for (u32 s = S_PS0; s < S_CR; s++)
		if ((m.s[s] << 1) && (m.s[s] >> 52 & 0x7FF) < 1023 - 126)
			return true;
	return false;
}
//the memory , nan words alike
static bool same_mem(const u8* a, const u8* b, u32 n)
{
	for (u32 i = 0; i < n; i += 4)
		if (memcmp(a + i, b + i, 4) && !((a[i] & 0x7F) == 0x7F && a[i + 1] > 0x80 && (b[i] & 0x7F) == 0x7F && b[i + 1] > 0x80))
			return false;
	return true;
}
//the state at the calls of the function that runs
#define NCALLS 4096
static mstate* cst;
static u32 ncst, icst, cbad, ckept, crun, tcst, cargs, cres;//tcst : the first call w/ a tiny float
static const nfn* xf;
static u32 xprg;
static void callee(u32 target)
{
	gc_context* c = gc_ctx();
	const u32 lr = (u32)slot_ld(S_LR) & ~3u, sp = (u32)slot_ld(s_gpr(1));
	c->pc = c->npc = target;
	do
		irint_interp_blk();
	while (c->pc != lr || (u32)slot_ld(s_gpr(1)) != sp);
}
//one that left at a test for ram , to the end
static void rest()
{
	while (gc_ctx()->pc != P_STOP)
		irint_interp_blk();
}
static u32 i_call(u32 target, u32 var)
{
	irint_args_ctx();
	if (ncst < NCALLS)
		st_get(cst[ncst++], 0);
	callee(target);
	return EK_RET;
}
static u32 slot_sz(u32 s)
{
	const u32 ty = slot_inf(s).ty;
	return ty == T_F64 ? 8 : ty == T_I1 || ty == T_I8 ? 1
	                                                  : 4;
}
static u64 xdr[8];//d0-d7 at a call , at the entry and at the ret
static u32 xgr[4];//r0-r3 at the entry and at the ret
//a call site : regs d8-d15 , r4-r12 , lr as they are there , the frame above them
static void a_site(u32 target, const u8* regs, u32, const u32* d)
{
	const nfn& f = *xf;
	u32 id = NIR_NOBLK;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		if ((n.op == OP_h_call || n.op == OP_h_call_ind) && (opay(n.a[n.op == OP_h_call_ind]) & 0xFFFF) == d[1])
			id = f.seq[i];
	}
	verify(id != NIR_NOBLK);
	const u8* fr = regs + 8 * 8 + 10 * 4;
	//its arguments into the context , only the callee gets to see them there
	const auto at = [&](u32 hr) { return hr_cls(hr) == A32C_G ? (void*)(fr + RT_FRAME + 24 + 4 * hr_reg(hr)) : (void*)&xdr[hr_reg(hr)]; };
	u64 pw[CV_IN];
	u32 ps[CV_IN], np = 0;
	u32 sq = 0;
	while (f.seq[sq] != id)
		sq++;
	//(moves and loads of the allocator's in between)
	for (u32 i = sq; f.n[f.seq[i - 1]].op == OP_h_cvput || (f.n[f.seq[i - 1]].fl & NF_RA); i--)
	{
		if (f.n[f.seq[i - 1]].op != OP_h_cvput || cv_hr(f.aux[f.seq[i - 1]]) == HR_NONE)
			continue;
		const u32 s = slot_of(f.n[f.seq[i - 1]].a[0]), x = f.aux[f.seq[i - 1]];
		pw[np] = 0;
		memcpy(&pw[np], mem_base + slot_inf(s).ofs, slot_sz(s));
		ps[np++] = s;
		cargs++;
		cbad += (cv_fl(x) & CVF_BOTH) && memcmp(mem_base + slot_inf(s).ofs, at(cv_hr(x)), slot_sz(s));
		memcpy(mem_base + slot_inf(s).ofs, at(cv_hr(x)), slot_sz(s));
	}
	static u64 keep[2 * S_GUEST_END], was[S_GUEST_END];
	static bool there[2 * S_GUEST_END];//(its flag says nobody wrote it so far : the context has it)
	u32 l = f.smap[id], n = l == NIR_NOSMAP ? 0 : (u32)f.pool[l];
	for (u32 s = 0; s < S_GUEST_END; s++)
	{
		was[s] = 0;
		memcpy(&was[s], mem_base + slot_inf(s).ofs, slot_sz(s));
	}
	//a register of the map , or a spill slot : its bits
	auto bits = [&](u32 h) {
		u64 v = 0;
		if (sm_sp(h))
			memcpy(&v, fr + RT_SPILL_OFS + 8 * sm_spn(h), 8);
		else if (hr_cls(h) == A32C_G)
			memcpy(&v, regs + 64 + 4 * (hr_reg(h) - 4), 4);
		else if (hr_cls(h) == A32C_D)
			memcpy(&v, regs + 8 * (hr_reg(h) - 8), 8);
		else
			memcpy(&v, regs + 4 * (hr_reg(h) - 16), 4);
		return v;
	};
	//what a special return would store (the compares last)
	for (u32 q = 0; q < 2; q++)
		for (u32 j = 0; j < n; j += sm_words(sm_kind(f.pool[l + 1 + j])))
		{
			const u64 e = f.pool[l + 1 + j];
			const u32 s = sm_slot(e), k = sm_kind(e), h = sm_loc(e) & 0xFF, fl = sm_loc(e) >> 8;
			if ((k == SMK_CMPS || k == SMK_CMPU) != (q != 0))
				continue;
			u8* at = mem_base + slot_inf(s).ofs;
			const u32 sz = slot_sz(s);
			const u64 w = sm_words(k) == 2 ? f.pool[l + 2 + j] : 0;
			u64 v = 0;
			if (k == SMK_SPILL)
				memcpy(&v, fr + RT_SPILL_OFS + 8 * h, 8);
			else if (k != SMK_K && k != SMK_CTX && h != HR_NONE)
				v = bits(h);
			u32 set = 1;
			if (k == SMK_F32 || (k == SMK_HOME && hr_cls(h) == A32C_S))
			{
				float x;
				memcpy(&x, &v, 4);
				const double y = x;
				memcpy(&v, &y, 8);
			}
			else if (k == SMK_K)
				v = w;
			else if (k == SMK_CTX)
				v = was[sm_loc(e)];
			else if (k == SMK_ADD)
				v = (u32)(v + w);
			else if (k == SMK_HPTR)
				v = (u32)((fl == HR_NONE ? w : bits(fl)) - v);
			else if (k == SMK_CMPS || k == SMK_CMPU)
			{
				const u32 a = h == HR_NONE ? (u32)w : (u32)v, b = fl != HR_NONE ? (u32)bits(fl) : h == HR_NONE ? 0
				                                                                                               : (u32)w;
				const bool lt = k == SMK_CMPS ? (s32)a < (s32)b : a < b;
				memcpy(&keep[j], at, sz);
				slot_st(s, (lt ? 8 : a == b ? 2
				                            : 4) |
				           (u32)(slot_ld(S_SO) & 1));
				v = 0;
				memcpy(&v, at, sz);
			}
			if ((k == SMK_F32 || k == SMK_REG || k == SMK_HOME) && fl)
				memcpy(&set, fr + RT_PFLG_OFS + 4 * (fl - 1), 4);
			if (k < SMK_CMPS || k > SMK_CMPU)
				keep[j] = 0, memcpy(&keep[j], at, sz);
			if (set)
				memcpy(at, &v, sz);
			there[j] = !set;
			if (k == SMK_HOME)
				cbad += memcmp(at, &keep[j], sz) != 0;
			ckept++;
		}
	mstate m;
	st_get(m, 0);
	if (icst < ncst && icst < tcst)
	{
		//(what irint_vm_junk left there : the function says nothing about the slot)
		for (u32 s = 0; s < NST; s++)
			if (cst[icst].s[s] == irint_junk(s))
				m.s[s] = cst[icst].s[s];
		const u32 b = bad_at(m, cst[icst]);
		if (b != NST)
		{
			char t[16];
			if (cbad++ < (getenv("NGC_AA_ALL") ? 1u << 30 : 1u))
				printf("  program %u call %u of %08X : %s is %llX , irint %llX\n", xprg, icst, f.pc0, slot_name(b, t), (unsigned long long)m.s[b], (unsigned long long)cst[icst].s[b]);
		}
	}
	icst++;
	//the callee doesn't get to see them , behind it the words are what they were (it changes none of them : chg) , a value from
	//before the map's may still be loaded from there
	auto word = [&](u32 j) { return sm_kind(f.pool[l + 1 + j]) != SMK_HOME && !there[j]; };
	for (u32 j = 0; j < n; j += sm_words(sm_kind(f.pool[l + 1 + j])))
	{
		const u32 s = sm_slot(f.pool[l + 1 + j]);
		if (!word(j))
			continue;
		const u64 junk = slot_inf(s).ty == T_F64 ? 0x40DEADBEEF000000ull : slot_inf(s).ty == T_I1 ? 1
		                                                                                          : 0x01000100ull;
		memcpy(mem_base + slot_inf(s).ofs, &junk, slot_inf(s).ty == T_F64 ? 8 : slot_inf(s).ty == T_I1 ? 1
		                                                                                               : 4);
	}
	callee(target);
	for (u32 j = 0; j < n; j += sm_words(sm_kind(f.pool[l + 1 + j])))
		if (const u32 s = sm_slot(f.pool[l + 1 + j]); word(j))
			memcpy(mem_base + slot_inf(s).ofs, &was[s], slot_sz(s));
	//what it never writes is as it was there , its results aren't there
	const ir_eff& ef = f.eff[d[1]];
	for (u32 k = 0; k < np; k++)
		if (!ss_has(ef.chg, ps[k]))
			memcpy(mem_base + slot_inf(ps[k]).ofs, &pw[k], slot_sz(ps[k]));
	for (sq++; f.n[f.seq[sq]].op == OP_h_cvget; sq++)
	{
		const u32 s = slot_of(f.n[f.seq[sq]].a[0]);
		memcpy(at(cv_hr(f.aux[f.seq[sq]])), mem_base + slot_inf(s).ofs, slot_sz(s));
		slot_st(s, 0x40DEADBEEF000000ull);
		cres++;
	}
	crun++;
}
static u32 x_ev(u32 a0, u32 a1, u32 a2, const u32* d)
{
	const u32 op = d[0] & 0xFFFF, ty = d[0] >> 16;
	const op_info& o = kOps[op];
	u64 a[3] = { a0, a1, a2 }, r[2] = { 0, 0 };
	for (u32 j = 0; j < 3; j++)
		a[j] = j < o.na ? ty_mask(o.at[j] == T_ANY ? ty : o.at[j], a[j]) : 0;
	o.eval(r, a, d[1]);
	return (u32)ty_mask(ty, r[0]);
}
static u32 xin, xcyc;//r10 at the end
static u32 x_in(u32, u32, u32, const u32* d)
{
	gc_context* c = gc_ctx();
	c->pc = d[1];
	c->npc = d[1] + 4;
	cpu_op_table[gisa::decode(d[0])](d[0]);
	xin++;
	return 0;
}
//a block head , before / after what its map says was stored : as irint had it , then as it was
static mstate* gst;
static u32 ngst, igst, gbad;
static void i_gblk()
{
	if (ngst < NCALLS)
		st_get(gst[ngst++], 0);
}
static void x_gblk(u32 id, u32 after)
{
	static u64 was[S_GUEST_END];
	if (!after)
	{
		for (u32 s = 0; s < S_GUEST_END; s++)
			memcpy(&was[s], mem_base + slot_inf(s).ofs, slot_sz(s));
		return;
	}
	if (igst < ngst)
	{
		mstate m;
		st_get(m, 0);
		for (u32 s = 0; s < NST; s++)
			if (gst[igst].s[s] == irint_junk(s))
				m.s[s] = gst[igst].s[s];
		const u32 b = bad_at(m, gst[igst]);
		char t[16];
		if (b != NST && gbad++ < (getenv("NGC_AA_ALL") ? 1u << 30 : 1u))
			printf("  program %u block head %u (%%%u) of %08X : %s is %llX , irint %llX\n", xprg, igst, id, xf->pc0, slot_name(b, t), (unsigned long long)m.s[b], (unsigned long long)gst[igst].s[b]);
	}
	igst++;
	for (u32 s = 0; s < S_GUEST_END; s++)
		memcpy(mem_base + slot_inf(s).ofs, &was[s], slot_sz(s));
}
typedef void tramp_fn(const void* code, u8* base, const void* ev, const void* in);
#define XMEM (1 << 20)
static bool run_a32(nfn& f)
{
	static u8* xmem;
	static rt_bld XB;
	if (!xmem)
	{
		void* p = mmap(0, XMEM, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
			return false;
		xmem = (u8*)p;
	}
	memset(&XB, 0, sizeof(XB));
	cb_init(XB.cb, xmem, XMEM, (u64)(uintptr_t)xmem);
	cbuf& c = XB.cb;
	//the calls' thunk
	a_push(c, 0x5FF0);
	a_vpush(c, 8, 8);
	a_mov(c, A_R1, a_reg(A_SP));
	a_movk(c, A32_IP, (u32)(uintptr_t)xdr);
	a_vstm(c, A32_IP, AM_IA, false, 0, 8);
	const u32 xc = (u32)(uintptr_t)&a_site;
	a_movw(c, A32_IP, xc & 0xFFFF);
	a_movt(c, A32_IP, xc >> 16);
	a_blx(c, A32_IP);
	a_movk(c, A32_IP, (u32)(uintptr_t)xdr);
	a_vldm(c, A32_IP, AM_IA, false, 0, 8);
	a_vpop(c, 8, 8);
	a_pop(c, 0x9FF0);
	const u32 en = c.len;
	a_push(c, 0x5FF0);
	a_vpush(c, 8, 8);
	a_sub(c, A_SP, A_SP, a_imm(RT_FRAME));
	a_sub(c, A_SP, A_SP, a_imm(40));
	a_mov(c, A32_DC, a_imm(0));
	const u32 bk = c.len;
	a_movw(c, A32_IP, 0);
	a_movt(c, A32_IP, 0);
	a_str(c, A32_IP, A_SP, RT_FRAME);
	a_str(c, A_R2, A_SP, RT_FRAME + 4);
	a_str(c, A_R3, A_SP, RT_FRAME + 8);
	a_movw(c, A32_IP, (u32)(uintptr_t)xmem & 0xFFFF);
	a_movt(c, A32_IP, (u32)(uintptr_t)xmem >> 16);
	a_str(c, A32_IP, A_SP, RT_FRAME + 12);
	const u32 xg = (u32)(uintptr_t)&x_gblk;
	a_movw(c, A32_IP, xg & 0xFFFF);
	a_movt(c, A32_IP, xg >> 16);
	a_str(c, A32_IP, A_SP, RT_FRAME + 16);
	a_mov(c, A32_BASE, a_reg(A_R1));
	a_mov(c, A_LR, a_reg(A_R0));
	a_movk(c, A32_IP, (u32)(uintptr_t)xdr);
	a_vldm(c, A32_IP, AM_IA, false, 0, 8);
	a_movk(c, A32_IP, (u32)(uintptr_t)xgr);
	a_ldm(c, A32_IP, AM_IA, false, 0xF);
	a_bx(c, A_LR);
	const u32 back = (u32)(uintptr_t)xmem + c.len, end = c.len;
	c.len = bk;
	a_movw(c, A32_IP, back & 0xFFFF);
	a_movt(c, A32_IP, back >> 16);
	c.len = end;
	a_movk(c, A32_IP, (u32)(uintptr_t)xdr);
	a_vstm(c, A32_IP, AM_IA, false, 0, 8);
	a_movk(c, A32_IP, (u32)(uintptr_t)xgr);
	a_stm(c, A32_IP, AM_IA, false, 0xF);
	const u32 xd = (u32)(uintptr_t)&xcyc;
	a_movw(c, A32_IP, xd & 0xFFFF);
	a_movt(c, A32_IP, xd >> 16);
	a_str(c, A32_DC, A32_IP, 0);
	a_add(c, A_SP, A_SP, a_imm(RT_FRAME));
	a_add(c, A_SP, A_SP, a_imm(40));
	a_vpop(c, 8, 8);
	a_pop(c, 0x9FF0);
	const u32 code = c.len;
	XB.f = &f;
	if (!a32_emit_t(f, XB, 2) || c.oflow)
	{
		printf("  emit : %s\n", nir_fail_msg(f));
		return false;
	}
	__builtin___clear_cache((char*)xmem, (char*)xmem + c.len);
	xf = &f;
	const auto at = [](u32 hr) { return hr_cls(hr) == A32C_G ? (void*)&xgr[hr_reg(hr)] : (void*)&xdr[hr_reg(hr)]; };
	const nir_conv& v = f.fr.cv;
	memset(xdr, 0x7B, sizeof(xdr));
	memset(xgr, 0x7B, sizeof(xgr));
	for (u32 k = 0; k < v.ni; k++)
		if (v.in[k].hr != HR_NONE)
			memcpy(at(v.in[k].hr), mem_base + slot_inf(v.in[k].slot).ofs, slot_sz(v.in[k].slot));
	((tramp_fn*)(uintptr_t)(xmem + en))(xmem + code, mem_base, (const void*)x_ev, (const void*)x_in);
	if (gc_ctx()->pc == P_STOP)
		for (u32 k = 0; k < v.no; k++)
			memcpy(mem_base + slot_inf(v.out[k].slot).ofs, at(v.out[k].hr), slot_sz(v.out[k].slot));
	return true;
}
#endif

//the rows' costs : every word of the code belongs to one but the pool's , what the notes say is in the text
static u32 r_words;
static u8 hp0;
static bool il0;
static void r_row(const nfn&, u32, const cbuf&, u32 l0, u32 l1, bool)
{
	r_words += (l1 - l0) / 4;
}
static void t_rows(nfn& f, const aot_a32& s, u32 pool)
{
	static rt_bld B;
	static u8 code[2 << 20];
	memset(&B, 0, sizeof(B));
	cb_init(B.cb, code, sizeof(code), 0x10000000);
	B.f = &f;
	r_words = 0;
	a32_row = r_row;
	CHECK(a32_emit_t(f, B, 1));
	a32_row = 0;
	u32 n = 0, c = 0, cold = 0, dead = 0;
	for (u32 b = 0; b < f.nb; b++)
		dead += f.rpoi[b] == NIR_NOBLK;//(a branch to itself , in no row)
	for (u32 i = 0; i < f.nseq; i++)
	{
		const aot_row& r = aot_row_at(f.seq[i]);
		n += r.n + r.cold;
		cold += r.cold;
		c += r.c;
		CHECK(r.kind < AK_COUNT && r.c >= 2 * !!r.n);
	}
	CHECK(r_words + pool == s.bytes / 4 && n + dead >= r_words && c + cold >= n);
}
static void t_cycles()
{
	static u8 b[256];
	cbuf c;
	cb_init(c, b, sizeof(b), 0x10000000);
	static const u8 want[] = { 2, 3, 4, 4, 5, 2, 6, 8, 5, 6, 8, 25, 45, 30, 60, 5, 2, 4, 4 };
	a_add(c, A_R0, A_R1, a_reg(A_R2));
	a_add(c, A_R0, A_R1, a_reg(A_R2, AS_LSL, 4));
	a_ldr(c, A_R0, A32_BASE, 8);
	a_ldr(c, A_R0, A32_BASE, a_ixn(A_R1));
	a_ldrb(c, A_R0, A_R1, 3);
	a_str(c, A_R0, A32_BASE, 8);
	a_mul(c, A_R0, A_R1, A_R2);
	a_smull(c, A_R0, A_R1, A_R2, A_R3);
	a_vadd(c, 0, 1, 2);
	cb_u32(c, 0xEE200A81);//vmul.f32 s0 , s1 , s2
	a_vmul(c, 0, 1, 2);
	cb_u32(c, 0xEE800A81);
	a_vdiv(c, 0, 1, 2);
	cb_u32(c, 0xEEB10AE0);
	a_vsqrt(c, 0, 1);
	a_vcvt_sd(c, 0, 1);
	a_b_fwd(c);
	a_vldr(c, 0, A32_BASE, 8);
	a_bx(c, A_LR);
	CHECK(c.len == 4 * sizeof(want));
	for (u32 i = 0; i < sizeof(want); i++)
	{
		const u32 x = aot_a9_cyc(cb_get32(c, 4 * i));
		CHECK(x == want[i]);
		if (x != want[i])
			printf("  cycles of insn %u : %u , not %u\n", i, x, want[i]);
	}
}
//cold tails : fp exact has them (fp fast mostly none)
static void t_cold()
{
	const bool fast = jit_fp_fast;
	jit_fp_fast = false;
	u32 cold = 0;
	for (u32 k = 0; k < 12; k++)
	{
		fz_cfg fc;
		fz_default(fc);
		fc.iters = 0;
		fc.verbose = 0;
		fc.seed = 11 * k + 5;
		fz_op(gisa::GOP_addi, fc);
		pc_ = P_CODE;
		sgl = false;
#if NGC_JIT_A32
		xprg = k;
#endif
		const u32 e = gen_fn(8, 10, 0, 0, true);
		aot_config c;
		aot_prog p;
		prog(p, c, e);
		nfn f;
		f.ar = ar;
		const bool ok = aot_ir(f, p, aot_fn_at(p, e), 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err));
		CHECK(ok);
		if (ok)
		{
			aot_a32 s;
			const u64 pw = a32_st.pool;
			aot_a32_stats(f, &s, true);
			t_rows(f, s, (u32)(a32_st.pool - pw));
			for (u32 i = 0; i < f.nseq; i++)
				cold += aot_row_at(f.seq[i]).cold;
			//three words of a row , one of its tail
			static u8 w[16];
			cbuf b;
			cb_init(b, w, sizeof(w), 0x10000000);
			for (u32 i = 0; i < 4; i++)
				cb_u32(b, 0xE0811002);
			const u32 id = f.seq[0];
			aot_rows_clear(f);
			aot_row_add(f, id, b, 0, 12, false);
			aot_row_add(f, id, b, 12, 16, true);
			CHECK(aot_row_at(id).n == 3 && aot_row_at(id).cold == 1 && aot_row_at(id).c == 3 * aot_a9_cyc(0xE0811002));
		}
		aot_prog_free(p);
		aot_config_free(c);
	}
	CHECK(cold);
	jit_fp_fast = fast;
}
//a guest address made again of a host pointer : its top bits too
static void t_hpea()
{
	static const u32 at[] = { 0x00100000, 0x4C003000 | 0x80000000, 0xE0000010, 0x017FFFF0 };
	for (u32 i = 0; i < sizeof(at) / sizeof(at[0]); i++)
	{
		nfn f;
		CHECK(final_of(f, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0 = br b1\n"
		                  "b1 @80004000 succ=-,-\n  %1:i32 = ld_slot r3\n  %2:ptr = hptr %1\n  %3:ptr = hpadd %2, #8\n  %4:i32 = hpea %3\n  %5:i32 = st_slot r4, %4\n  %6 = ret _, <in r4>\n"));
		CHECK(count_op(f, OP_a32_hpea) == 1);
#if NGC_JIT_A32
		st_set();
		slot_st(s_gpr(3), at[i]);
		CHECK(run_a32(f) && (u32)slot_ld(s_gpr(4)) == at[i] + 8);
#endif
	}
}
//hle : programs w/ functions we do ourselves
static void t_random(bool hle)
{
	CHECK((gc_ctx()->mtag & (MT_PSE | MT_LSQE | MT_FPX0)) == (MT_PSE | MT_LSQE | MT_FPX0));
	u32 tight = 0, few_no = 0;
	u32 fns = 0, kept = 0, bad = 0, enc = 0, spill = 0, done = 0, left = 0;
	alloc_st = aot_alloc_stats();
	memset(&sh_n, 0, sizeof(sh_n));
	memset(&uw_n, 0, sizeof(uw_n));
#if NGC_JIT_A32
	irx* X = irx_new();
	cst = (mstate*)malloc(NCALLS * sizeof(mstate));
	gst = (mstate*)malloc(NCALLS * sizeof(mstate));
	mstate *const c0 = cst, *const c1 = (mstate*)malloc(NCALLS * sizeof(mstate));
	irint_call = i_call;
	u32 runs = 0, diff = 0, small = 0, miss = 0, heads = 0, lastb = 0;
	cbad = ckept = crun = gbad = cargs = cres = 0;
#endif
	//(NGC_AA_N=<n> : more of them , NGC_AA_BASE=<n> : the first one , NGC_AA_HLE=0 / 1 : only those w/o , w/ hle)
	const char *en = getenv("NGC_AA_N"), *eb = getenv("NGC_AA_BASE");
	const u32 k0 = eb ? (u32)atoi(eb) : 0;
	const u32 n = en ? (u32)atoi(en) : hle ? 60
	                                       : 180;
	for (u32 k = k0; k < k0 + n; k++)
	{
		fz_cfg fc;
		fz_default(fc);
		fc.iters = 0;
		fc.verbose = 0;
		fc.seed = 7 * k + 1;
		fz_op(gisa::GOP_addi, fc);
		pc_ = P_CODE;
		char lines[256] = "";
		if (hle)
		{
			hle_fns h;
			hle_put(pc_, h);
			hle_lines(h, lines, sizeof(lines));
			hf_[0] = h.sqrt, hf_[1] = h.memcpy, hf_[2] = h.memset;
			pc_ = h.end;
		}
		u32 f1[2];
		sgl = k % 3 == 2;
#if NGC_JIT_A32
		xprg = k;
#endif
		f1[0] = gen_fn(1 + rnd(3), 5, 0, 0, false);
		f1[1] = gen_fn(1 + rnd(5), 5, f1, 1, false);
		const u32 e = gen_fn(2 + rnd(k % 10 ? 16 : 90), 10, f1, 2, true);
		aot_config c;
		aot_prog p;
		hf_[0] = 0;
		prog(p, c, e, lines);
		for (u32 s = 0; s < p.site.n; s++)
		{
			done += p.site[s].hle == AHS_ON;
			left += p.site[s].hle == AHS_NO;
		}
		c.nopass = k % 2 ? fz_wide(fz_rnd()) & aot_pass_all() : 0;
		const u32 i = aot_fn_at(p, e);
		if (k % 4)
			sums(p, hle);
#if NGC_JIT_A32
		for (u32 s = 0; s < NST; s++)
		{
			const double v = (double)(s32)(fz_rnd() & 0xFFFF) / 16 - 1000;
			sd[s] = s < S_PS0 ? fz_rnd() : 0;
			if (s >= S_PS0 && s < S_CR)
				memcpy(&sd[s], &v, 8);
			else if (s >= S_CR && s < S_CA)
				sd[s] = fz_rnd() & 14;
		}
#endif
		//(few registers , now and then : a function may need more , it is refused then)
		const bool few = k % 3 == 1;
		//(the program's passes , the same w/o the allocator over the function)
		for (u32 t = 0; t < (c.nopass & ANP_ALLOC ? 1u : 2u); t++)
		{
			nfn f;
			f.ar = ar;
			bool ok = aot_ir(f, p, i, 0, AIR_AFTER, err, sizeof(err));
#if NGC_JIT_A32
			cst = c0;
			mstate a, b;
			u32 cyc = 0;
			bool out = false;//left at a test
			if (ok)
			{
				st_set();
				ncst = icst = ngst = igst = 0;
				const u32 ek = irint_run(*X, f);
				CHECK(ek == EK_RET || ek == EK_PRECOND);
				if (ek == EK_PRECOND)
				{
					out = true;
					miss++;
					rest();
				}
				cyc = (u32)gc_ctx()->scyc;
				st_get(a, mem1);
				for (tcst = 0; tcst < ncst && !tiny(cst[tcst]);)
					tcst++;
				tcst += tcst == ncst && !tiny(a);//(past the end : none)
				small += tcst <= ncst;
			}
#endif
#if NGC_JIT_A32
			//(a callee that only saves r31 doesn't read it by its record : the junk of a_site is in its dead frame then)
			const u32 m0 = k % 4 ? P_MEM - 80 : 0;
			//(its calls see what the values' maps say : a slot nobody reads any more isn't stored there)
			if (ok && !t && !(c.nopass & ANP_ALLOC))
			{
				//(singles : a fmadds of what P_sink knows to be some is two f32s' ops , --fp fast , its last bit is another . the others'
				//values are as if it wasn't there)
				static const jit_pass* const pp[] = { &P_conv, &P_promote, &P_dce, &P_sink, &P_dce };
				jit_profile pv = { "aot_a32_vals", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pp, 3, true, true };
				const bool snk = sgl && !(c.nopass & ANP_SINK);
				pv.npipe = snk ? 5 : 3;
				ok = pm_run(f, pv, err, sizeof(err));
				CHECK(ok);
				if (ok)
				{
					cst = c1;
					st_set();
					ncst = icst = ngst = igst = 0;
					irint_vm_junk = true;
					irint_gblk = i_gblk;
					const u32 ek = irint_run(*X, f);
					irint_vm_junk = false;
					irint_gblk = 0;
					CHECK(ek == (out ? (u32)EK_PRECOND : (u32)EK_RET));
					if (ek == EK_PRECOND)
						rest();
					st_get(b, mem2);
					if (const bool is = bad_at(b, a) == NST && same_mem(mem1 + m0, mem2 + m0, P_MEM - m0); snk && !is)
					{
						lastb++;
						a = b;
						memcpy(mem1, mem2, P_MEM);
					}
					else
						CHECK(is);
				}
				ok = aot_ir(f, p, i, 0, AIR_AFTER, err, sizeof(err));
			}
#endif
			if (few && !t)
			{
				alloc_k[0] = 6 + k / 3 % 5;
				alloc_k[1] = 8 + 2 * (k / 3 % 7);
			}
			ok = ok && aot_ir_final(f, err, sizeof(err), c.nopass | ANP_FRAME | (t ? (u64)ANP_ALLOC : 0));
			const bool less = alloc_k[0] && !(c.nopass & ANP_ALLOC);
			alloc_k[0] = alloc_k[1] = 0;
			CHECK(a32_mem_hp == hp0 && gc_cfg.gx_inline == il0);
			if (!ok && less && !strncmp(err, "alloc: ", 7))
			{
				few_no++;
				continue;
			}
			tight += less;
			CHECK(ok);
			if (!ok)
			{
				printf("  program %u way %u nopass %llX : %s\n", k, t, (unsigned long long)c.nopass, err);
				bad++;
				continue;
			}
			fns++;
			aot_a32 s;
			const u64 pw = a32_st.pool;
			aot_a32_stats(f, &s, true);
			t_rows(f, s, (u32)(a32_st.pool - pw));
			kept += s.keep;
			spill += s.spill.n;
			enc += s.emitted;
			nir_print(f, txt, sizeof(txt));
			const bool v = valid(txt);
			CHECK(v);
			if (!v)
				printf("  program %u way %u : %s\n", k, t, err);
			nfn g;
			nfn_init(g, ar2);
			nir_parse(g, txt, err, sizeof(err));
			nir_print(g, txt2, sizeof(txt2));
			CHECK(!strcmp(txt, txt2));
#if NGC_JIT_A32
			st_set();
			CHECK(run_a32(f));
			const u32 pc = gc_ctx()->pc;
			if (out && pc != P_STOP)
				rest();
			const u32 cyc2 = (u32)gc_ctx()->scyc - xcyc;
			st_get(b, mem2);
			const u32 x = bad_at(a, b);
			runs++;
			heads += igst;
			cst = c0;
			if ((tcst > ncst && (x != NST || !same_mem(mem1 + m0, mem2 + m0, P_MEM - m0))) || (pc != P_STOP) != out || icst != ncst || cyc != cyc2 || ((f.props & P_GRA) && igst != ngst))
			{
				if (diff++ < (getenv("NGC_AA_ALL") ? 1u << 30 : 1u))
				{
					char n[16];
					printf("  program %u way %u nopass %llX : pc %08X calls %u / %u cycles %u / %u", k, t, (unsigned long long)c.nopass, pc, icst, ncst, cyc2, cyc);
					if (x != NST)
						printf(" , %s %llX , irint %llX", slot_name(x, n), (unsigned long long)b.s[x], (unsigned long long)a.s[x]);
					for (u32 q = m0; q < P_MEM; q++)
						if (mem1[q] != mem2[q])
						{
							printf(" , sp - %u : %02X%02X%02X%02X , irint %02X%02X%02X%02X", P_MEM - (q & ~3u), mem2[q & ~3u], mem2[(q & ~3u) + 1], mem2[(q & ~3u) + 2], mem2[q | 3], mem1[q & ~3u], mem1[(q & ~3u) + 1], mem1[(q & ~3u) + 2], mem1[q | 3]);
							break;
						}
					printf("\n");
				}
			}
#endif
		}
		aot_prog_free(p);
		aot_config_free(c);
	}
	printf("  share : %u values , %u loads , %u tests for ram , %u before a loop , %u i * m stepped ; %u pointers stepped , %u of them down , %u w/o their register , %u over blocks ; %u shifts folded , %u stores earlier\n", sh_n.val, sh_n.load, sh_n.chk, sh_n.out, sh_n.step, sh_n.hstep, sh_n.hdown, sh_n.hkey, sh_n.hblk, cb_n[1], ea_n);
	printf("  unswitch : %u loops , %u tests in front of them , %u copies\n", uw_n.loops, uw_n.tests, uw_n.copies);
	CHECK(uw_n.loops && sh_n.val && sh_n.load && sh_n.chk && sh_n.hstep && sh_n.hdown && sh_n.hkey && sh_n.hblk && cb_n[1] && ea_n);
	printf("  %u functions w/ registers , %u failed , %u encoded , %u kept over calls , %u spills , %u w/ few registers , %u had too few\n", fns, bad, enc, kept, spill, tight, few_no);
	if (hle)
		printf("  %u calls done here , %u left to the function's own code\n", done, left);
	CHECK(enc == fns && kept && spill && alloc_st.fns && tight && few_no < tight && (!hle || (done && left)));
#if NGC_JIT_A32
	printf("  arm : %u runs , %u w/ tiny floats , %u w/ another last bit by P_sink , %u left at a test , %u differ ; %u calls , %u registers over them , %u arguments , %u results , %u wrong ; %u block heads , %u wrong ; %u insns interpreted\n", runs, small, lastb, miss, diff, crun, ckept, cargs, cres, cbad, heads, gbad, xin);
	CHECK(heads);
	fails += diff + cbad + gbad + (small > runs / 8) + (lastb > runs / 16);
	irint_call = 0;
	cst = c0;
	free(c1);
	free(cst);
	free(gst);
	irx_free(X);
#endif
}

//what P_sink leaves of an M text
static bool sunk(nfn& f, const char* t)
{
	static const jit_pass* const ps[] = { &P_sink, &P_dce };
	static const jit_profile pr = { "aot_a32_sink", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, ps, 2, true, true };
	nfn_init(f, ar);
	const bool ok = nir_parse(f, t, err, sizeof(err)) && pm_run(f, pr, err, sizeof(err));
	if (!ok)
		printf("  %s\n", err);
	return ok;
}
static u32 blk_of(const nfn& f, u32 op)
{
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op == op)
				return b;
	return ~0u;
}
static void t_sink()
{
	nfn f;
	char t[2048];
	//a compare only what is behind the loop wants , w/ another thing the loop goes by : made behind it , before it nothing
	snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0:i32 = ld_slot r3\n  %%1:i1 = ld_slot so\n  %%2 = br b1\n"
	                       "b1 @80004000 succ=b1,b2\n  %%3:i32 = phi [%%0, %%4]\n  %%4:i32 = add %%3, #-1\n  %%5:cr4 = cmp4s %%4, #7, %%1\n  %%6:i1 = cmpeq %%4, #0\n  %%7 = cbr %%6, b2, b1\n"
	                       "b2 @80004010 succ=-,-\n  %%8:cr4 = st_slot cr0, %%5\n  %%9 = ret _, <*>\n");
	CHECK(sunk(f, t) && blk_of(f, OP_cmp4s) == 2);
	//read in the loop too : it stays
	snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0:i32 = ld_slot r3\n  %%1:i1 = ld_slot so\n  %%2 = br b1\n"
	                       "b1 @80004000 succ=b1,b2\n  %%3:i32 = phi [%%0, %%4]\n  %%4:i32 = add %%3, #-1\n  %%5:cr4 = cmp4s %%4, #7, %%1\n  %%10:i32 = st_slot r5, %%4\n  %%11 = gblk aux=0x80004000 vm=[cr1:val:%%5]\n"
	                       "  %%6:i1 = cmpeq %%4, #0\n  %%7 = cbr %%6, b2, b1\nb2 @80004010 succ=-,-\n  %%8:cr4 = st_slot cr0, %%5\n  %%9 = ret _, <*>\n");
	CHECK(sunk(f, t) && blk_of(f, OP_cmp4s) == 1);
	//singles on all ways , 1.5 is one too , 0.1 isn't ; two slots w/ the same on every way are one phi
	for (u32 k = 0; k < 2; k++)
	{
		snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0:i32 = ld_slot r3\n  %%1:f64 = const $%s\n  %%2 = br b1\n"
		                       "b1 @80004000 succ=b1,b2\n  %%3:i32 = phi [%%0, %%4]\n  %%12:f64 = phi [%%1, %%14]\n  %%15:f64 = phi [%%1, %%14]\n  %%4:i32 = add %%3, #-1\n  %%13:f32 = fsldq %%4\n  %%14:f64 = fcvt_sd %%13\n"
		                       "  %%6:i1 = cmpeq %%4, #0\n  %%7 = cbr %%6, b2, b1\nb2 @80004010 succ=-,-\n  %%8:f64 = st_slot f1.0, %%12\n  %%10:f64 = st_slot f1.1, %%15\n  %%9 = ret _, <*>\n",
		         k ? "0x3FB999999999999A" : "0x3FF8000000000000");
		CHECK(sunk(f, t));
		u32 n = 0, s = 0;
		for (u32 i = 0; i < f.nseq; i++)
			if (const irn& x = f.n[f.seq[i]]; x.op == OP_phi && x.ty != T_I32)
			{
				n++;
				s += x.ty == T_F32;
			}
		CHECK(n == 1 && s == !k);
	}
}
//compares in a map w/ a constant first : the register or slot second , of two constants how it comes out
static void t_const_map()
{
	static const char* const by[][2] = { { "cr1:cmps:#5,%4", "cr1:cmps:-:0x5" }, { "cr1:cmpu:#5,%4", "cr1:cmpu:-:0x5" }, { "cr1:cmps:#5,#8", "cr1:cmps:-/255:0xFFFFFFFF" }, { "cr1:cmps:#8,#-1", "cr1:cmps:-/255:0x1" }, { "cr1:cmpu:#8,#-1", "cr1:cmps:-/255:0xFFFFFFFF" }, { "cr1:cmpu:#8,#8", "cr1:cmps:-/255:0x0" } };
	for (const auto& q : by)
	{
		nfn f;
		snprintf(txt2, sizeof(txt2), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0:i32 = ld_slot r3\n  %%2 = br b1\n"
		                             "b1 @80004000 succ=b2,b1\n  %%3:i32 = phi [%%0, %%4]\n  %%4:i32 = add %%3, #-1\n  %%11 = gblk aux=0x80004000 vm=[r3:val:%%4 %s]\n"
		                             "  %%6:i1 = cmpeq %%4, #0\n  %%7 = cbr %%6, b2, b1\nb2 @80004010 succ=-,-\n  %%8:i32 = st_slot r3, %%4\n  %%9 = ret _, <in r3>\n",
		         q[0]);
		nfn was;
		static nir_snap h;
		static const jit_pass* const ps[] = { &P_a32_legal, &P_a32_sel };
		static const jit_pass* const pa[] = { &P_alloc };
		static const jit_profile sel = { "aot_a32_cm", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, ps, 2, true, true }, al = { "aot_a32_cm", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pa, 1, true, true };
		nfn_init(f, ar);
		f.hd = &kA32;
		bool ok = nir_parse(f, txt2, err, sizeof(err)) && pm_run(f, sel, err, sizeof(err));
		nir_save(h, f);
		aot_alloc_fresh();
		aot_alloc_try();
		ok = ok && pm_run(f, al, err, sizeof(err));
		if (!ok)
			printf("  %s : %s\n", q[0], err);
		CHECK(ok);
		if (!ok)
			continue;
		nir_view(was, h);
		CHECK(aot_alloc_validate(f, was, err, sizeof(err)) || !printf("  %s\n", err));
		nir_print(f, txt, sizeof(txt));
		const char* at = strstr(txt, q[1]);
		CHECK(at != 0 || !printf("%s", txt));
		nfn g;
		nfn_init(g, ar2);
		CHECK(nir_parse(g, txt, err, sizeof(err)) || !printf("  %s\n", err));
		nir_print(g, txt2, sizeof(txt2));
		CHECK(!strcmp(txt, txt2));
		//another constant , signed for unsigned
		for (u32 i = 0; i < f.nseq; i++)
			if (const u32 l = f.smap[f.seq[i]]; l != NIR_NOSMAP)
				for (u32 j = 1; j <= f.pool[l]; j += sm_words(sm_kind(f.pool[l + j])))
					if (const u64 e = f.pool[l + j]; sm_slot(e) == s_cr(1))
					{
						f.pool[l + j + 1] ^= 2;
						CHECK(!aot_alloc_validate(f, was, err, sizeof(err)));
						f.pool[l + j + 1] ^= 2;
						f.pool[l + j] ^= (u64)(SMK_CMPS ^ SMK_CMPU) << 16;
						CHECK(!aot_alloc_validate(f, was, err, sizeof(err)));
						f.pool[l + j] = e;
					}
	}
}
#if NGC_JIT_A32
//a loop turns n gprs and m fprs round (each takes the next one's , the last the first's) , singles among the doubles : rings of
//moves , more than there are registers in memory , phis there that take each other's
static void t_rings()
{
	static const u8 nm[][2] = { { 2, 2 }, { 12, 3 }, { 13, 15 }, { 5, 31 }, { 24, 24 }, { 28, 31 } };
	irx* X = irx_new();
	for (const auto& q : nm)
		for (u32 sg = 0; sg < 3; sg++)
		{
			char* p = txt2;
			u32 id = 1;
			p += sprintf(p, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0 = br b1\nb1 @80004000 succ=b2,b1\n");
			u32 g[32], h[32];
			for (u32 i = 0; i < q[0]; i++)
				p += sprintf(p, "  %%%u:i32 = ld_slot r%u\n", g[i] = id++, i + 2);
			for (u32 i = 0; i < q[1]; i++)
			{
				p += sprintf(p, "  %%%u:f64 = ld_slot f%u.0\n", h[i] = id++, i);
				if (sg && i % 3 < sg)
				{
					p += sprintf(p, "  %%%u:f32 = fcvt_ds %%%u\n", id, h[i]);
					p += sprintf(p, "  %%%u:f64 = fcvt_sd %%%u\n", id + 1, id);
					h[i] = id + 1;
					id += 2;
				}
			}
			for (u32 i = 0; i < q[0]; i++)
				p += sprintf(p, "  %%%u:i32 = st_slot r%u, %%%u\n", id++, i + 2, g[(i + 1) % q[0]]);
			for (u32 i = 0; i < q[1]; i++)
				p += sprintf(p, "  %%%u:f64 = st_slot f%u.0, %%%u\n", id++, i, h[(i + 1) % q[1]]);
			p += sprintf(p, "  %%%u:i32 = ld_slot ctr\n  %%%u:i32 = add %%%u, #-1\n  %%%u:i32 = st_slot ctr, %%%u\n  %%%u:i1 = cmpeq %%%u, #0\n  %%%u = cbr %%%u, b2, b1\n", id, id + 1, id, id + 2, id + 1, id + 3, id + 1, id + 4, id + 3);
			sprintf(p, "b2 @80004010 succ=-,-\n  %%%u = ret _, <*>\n", id + 5);
			for (u32 s = 0; s < NST; s++)
			{
				const double v = (double)(s32)(fz_rnd() & 0xFFFF) / 16 - 1000;
				sd[s] = s < S_PS0 ? fz_rnd() : 0;
				if (s >= S_PS0 && s < S_CR)
					memcpy(&sd[s], &v, 8);
			}
			sd[S_CTR] = 7 + rnd(20);
			mstate a, b;
			nfn f;
			nfn_init(f, ar);
			CHECK(nir_parse(f, txt2, err, sizeof(err)));
			st_set();
			ncst = icst = ngst = igst = 0;
			CHECK(irint_run(*X, f) == EK_RET);
			st_get(a, mem1);
			const bool ok = final_of(f, txt2, false);
			CHECK(ok);
			if (!ok)
				printf("  %u gprs , %u fprs : %s\n", q[0], q[1], err);
			if (!ok)
				continue;
			st_set();
			CHECK(run_a32(f));
			st_get(b, mem2);
			CHECK(bad_at(a, b) == NST);
		}
	irx_free(X);
}
#endif
//one thing changed in what the allocator made : its validator says no , or it does the same (arm hosts run it)
static u32 mutate(nfn& f, u32 kind)
{
	const u32 id = f.seq[rnd(f.nseq)];
	irn& n = f.n[id];
	switch (kind)
	{
	case 0: {//a register
		const u32 h = f.hreg[id][0];
		if (h == HR_NONE)
			return 0;
		const u32 c = hr_cls(h), x = mk_hr(c, rnd(kA32.cls[c].nregs));
		if (x == h || (hr_units(kA32, x) & ~kA32.bank[hr_bank(kA32, x)].alloc))
			return 0;
		f.hreg[id][0] = (u8)x;
		return 1;
	}
	case 1://a slot
		if ((n.op != OP_h_fill && n.op != OP_h_spill) || f.nspill < 2)
			return 0;
		n.a[0] = mk_imm((s32)((imm_val(n.a[0]) + 1 + rnd(f.nspill - 1)) % f.nspill));
		return 1;
	case 2: {//a place in a map
		const u32 l = f.smap[id];
		if (l == NIR_NOSMAP)
			return 0;
		const u32 j = rnd((u32)f.pool[l]);
		for (u32 i = 0; i < j; i++)
			if (i + 1 == j && sm_words(sm_kind(f.pool[l + 1 + i])) == 2)
				return 0;
		u64& e = f.pool[l + 1 + j];
		if (sm_kind(e) == SMK_REG)
			e = sm_ent(sm_slot(e), SMK_REG, mk_hr(hr_cls(sm_loc(e) & 0xFF), rnd(12)));
		else if (sm_kind(e) == SMK_SPILL && f.nspill)
			e = sm_ent(sm_slot(e), SMK_SPILL, rnd(f.nspill));
		else
			return 0;
		return 1;
	}
	case 3: {//two moves the other way round
		const u32 i = rnd(f.nseq - 1);
		const irn &x = f.n[f.seq[i]], &y = f.n[f.seq[i + 1]];
		if (!(x.fl & y.fl & NF_RA) || x.op == OP_h_phi || y.op == OP_h_phi || (okind(y.a[0]) == K_VAL && val_id(y.a[0]) == f.seq[i]) || (okind(y.a[1]) == K_VAL && val_id(y.a[1]) == f.seq[i]))
			return 0;
		std::swap(f.seq[i], f.seq[i + 1]);
		return 1;
	}
	default://a store less
		if (n.op != OP_h_spill)
			return 0;
		nb_begin(f);
		for (u32 b = 0; b < f.nb; b++)
		{
			nb_at(f, (u16)b);
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				if (f.seq[i] != id)
					nb_keep(f, f.seq[i]);
		}
		nb_end(f);
		cfg_build(f);
		return 1;
	}
}
static void t_mutants()
{
	static const jit_pass* const pv[] = { &P_conv, &P_promote, &P_dce, &P_sink, &P_dce };
	static const jit_pass* const ps[] = { &P_sink, &P_dce, &P_a32_legal, &P_a32_sel, &P_a32_mem };
	static const jit_pass* const pa[] = { &P_alloc };
	jit_profile prom = { "aot_a32_vals", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pv, 3, true, true };
	static const jit_profile vals = { "aot_a32_h", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, ps, 5, true, true };
	static const jit_profile regs = { "aot_a32_ra", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pa, 1, true, true };
	static nir_snap h, s;
	u32 made[5] = { 0 }, no[5] = { 0 }, same = 0, wrong = 0;
#if NGC_JIT_A32
	cst = (mstate*)malloc(NCALLS * sizeof(mstate));
	gst = (mstate*)malloc(NCALLS * sizeof(mstate));
	irx* X = irx_new();
	irint_call = i_call;
#endif
	const char *en = getenv("NGC_AA_N"), *eb = getenv("NGC_AA_BASE");
	const u32 k0 = eb ? (u32)atoi(eb) : 0;
	for (u32 k = k0, nk = k0 + (en ? (u32)atoi(en) : 180) / 6; k < nk; k++)
	{
		fz_cfg fc;
		fz_default(fc);
		fc.iters = 0;
		fc.verbose = 0;
		fc.seed = 11 * k + 5;
		fz_op(gisa::GOP_addi, fc);
		pc_ = P_CODE;
		sgl = k % 3 == 2;
		u32 f1[2];
		f1[0] = gen_fn(1 + rnd(3), 5, 0, 0, false);
		f1[1] = gen_fn(1 + rnd(5), 5, f1, 1, false);
		const u32 e = gen_fn(3 + rnd(12), 10, f1, 2, true);
		aot_config c;
		aot_prog p;
		prog(p, c, e);
		sums(p, false);
		nfn f, was;
		f.ar = ar;
		bool ok = aot_ir(f, p, aot_fn_at(p, e), 0, AIR_AFTER, err, sizeof(err));
#if NGC_JIT_A32
		//(the dead frames of the callees : t_random)
		const u32 m0 = P_MEM - 80;
		mstate a, b;
		for (u32 q = 0; q < NST; q++)
		{
			const double v = (double)(s32)(fz_rnd() & 0xFFFF) / 16 - 1000;
			sd[q] = q < S_PS0 ? fz_rnd() : 0;
			if (q >= S_PS0 && q < S_CR)
				memcpy(&sd[q], &v, 8);
			else if (q >= S_CR && q < S_CA)
				sd[q] = fz_rnd() & 14;
		}
#endif
		f.hd = &kA32;
		//(t_random's)
		prom.npipe = sgl ? 5 : 3;
		ok = ok && pm_run(f, prom, err, sizeof(err));
#if NGC_JIT_A32
		if (ok)
		{
			st_set();
			ncst = icst = ngst = igst = 0;
			irint_vm_junk = true;
			irint_gblk = i_gblk;
			//(a pointer that isn't to ram : left before anything was done , nothing to compare)
			const u32 ek = irint_run(*X, f);
			CHECK(ek == EK_RET || ek == EK_PRECOND);
			ok = ek == EK_RET;
			irint_vm_junk = false;
			irint_gblk = 0;
			st_get(a, mem1);
		}
#endif
		ok = ok && pm_run(f, vals, err, sizeof(err));
		if (ok)
			nir_save(h, f);
		aot_alloc_fresh();
		aot_alloc_try();
		alloc_kept[0] = 6;
		alloc_kept[1] = 8;
		alloc_k[0] = 7;
		alloc_k[1] = 12;
		for (u32 q = 0; q < 8 && ok; q++)
		{
			ok = pm_run(f, regs, err, sizeof(err));
			if (ok || !alloc_again)
				break;
			nir_restore(f, h);
			ok = true;
		}
		alloc_k[0] = alloc_k[1] = 0;
		if (ok)
		{
			nir_view(was, h);
			const bool good = aot_alloc_validate(f, was, err, sizeof(err));
			CHECK(good);
			if (!good)
				printf("  program %u : %s\n", k, err);
			nir_save(s, f);
		}
		for (u32 q = 0; q < 200 && ok; q++)
		{
			const u32 kd = q % 5;
			//(the first one as it is)
			u32 tries = 40;
			while (q && tries && !mutate(f, kd))
				tries--;
			if (!tries)
				continue;
			made[kd] += q != 0;
			cfg_build(f);
			if (!aot_alloc_validate(f, was, err, sizeof(err)) || !nir_validate(f, err, sizeof(err)))
				no[kd]++;
#if NGC_JIT_A32
			else
			{
				st_set();
				icst = igst = 0;
				const u32 c0 = cbad + gbad;
				const bool run = run_a32(f);
				st_get(b, mem2);
				if (run && bad_at(a, b) == NST && same_mem(mem1 + m0, mem2 + m0, P_MEM - m0) && gc_ctx()->pc == P_STOP && icst == ncst && cbad + gbad == c0)
					same++;
				else
				{
					wrong++;
					printf("  mutant %u of program %u , kind %u : not refused , and does something else\n", q, k, kd);
				}
			}
#endif
			nir_restore(f, s);
		}
		aot_prog_free(p);
		aot_config_free(c);
	}
	printf("  mutants : %u registers , %u refused ; %u slots , %u ; %u places in maps , %u ; %u orders , %u ; %u stores , %u ; let through : %u the same , %u not\n", made[0], no[0], made[1], no[1], made[2], no[2], made[3], no[3], made[4], no[4], same, wrong);
	CHECK(no[0] && no[1] && no[2] && no[4]);
	fails += wrong;
#if NGC_JIT_A32
	irint_call = 0;
	irx_free(X);
	free(cst);
	free(gst);
#endif
}
//places (nir.h nir_conv) in the text : there and back , each rule of them broken once
static void t_places()
{
	static const char* const T = "rgn @80004000 mtag=0x0 props=0xA\nconv in: r1=r2:both r3=r0 r4=known:0x20 f1.0=d3 lr=told out: r3=r1\nb0 @00000000 succ=b1,-\n"
	                             "  %0:i32 = cv_get r1 pl=r2:both\n  %1:i32 = cv_get r3 pl=r0\n  %2:f64 = cv_get f1.0 pl=d3\n  %3 = br b1\n"
	                             "b1 @80004000 succ=-,-\n  %4:i32 = add %1, #1\n  %5:i32 = cv_put r3, %4 pl=r0\n  %6:i32 = cv_put r5, #32 pl=known\n  %7 = cv_put lr, _ pl=told\n"
	                             "  %8 = call <in r3 r5 lr out r3 chg r3> aux=0x80005000 vm=[r4:val:#32 r5:val:#32 lr:val:#7]\n  %9:i32 = cv_get r3 pl=r1\n  %10:i32 = cv_put r3, %9 pl=r1\n  %11 = ret _, <in>\n";
	static const struct
	{
		const char *has, *by, *why;
	} no[] = {
		{ "pl=r2:both\n", "pl=r3:both\n", "conv line" },
		{ "pl=r2:both\n", "pl=r2\n", "conv line" },
		{ "  %1:i32 = cv_get r3 pl=r0\n  %2", "  %1:i32 = const aux=0x1\n  %2", "arguments taken" },
		{ "f1.0=d3 lr", "f1.0=d3 f2.0=d4 lr", "arguments taken" },
		{ "r3, %4 pl=r0", "r3, %4 pl=r4", "another's" },
		{ "r3, %4 pl=r0", "r3, %4 pl=d0", "no register for it" },
		{ "pl=known", "pl=r0", "another's" },
		{ "r5, #32 pl=known", "r5, #32 pl=known\n  %12:i32 = cv_put r5, #32 pl=known", "not a place" },
		{ "r5, #32 pl=known", "r5, %4 pl=known", "not a place" },
		{ "cv_put lr, _ pl=told", "cv_put ctr, _ pl=told", "told" },
		{ "  %7 = cv_put", "  %12 = gblk aux=0x80004000\n  %7 = cv_put", "between arguments" },
		{ "  %9:i32 = cv_get r3 pl=r1\n", "  %12:i32 = add %4, #1\n  %9:i32 = cv_get r3 pl=r1\n", "not behind a call" },
		{ "r3, %9 pl=r1", "r3, %9 pl=r2", "conv line" },
		{ "  %10:i32 = cv_put r3, %9 pl=r1\n", "", "results" },
		{ "r3 r5 lr out", "r3 r5 r6 lr out", 0 },
	};
	nfn f;
	const auto ok = [&](const char* t) {
		nfn_init(f, ar);
		if (!nir_parse(f, t, err, sizeof(err)))
			return false;
		f.props |= P_FN;
		cfg_build(f);
		return nir_validate(f, err, sizeof(err));
	};
	const bool good = ok(T);
	CHECK(good || printf("  %s\n", err) < 0);
	nir_print(f, txt, sizeof(txt));
	CHECK(ok(txt));
	nir_print(f, txt2, sizeof(txt2));
	CHECK(!strcmp(txt, txt2) && strstr(txt2, "conv in: r1=r2:both r3=r0 r4=known:0x20 f1.0=d3 lr=told out: r3=r1\n"));
	strcpy(txt, T);
	for (const auto& x : no)
	{
		CHECK(swp(x.has, x.by));
		err[0] = 0;
		const bool v = ok(txt2);
		const bool said = !x.why || strstr(err, x.why);
		if (v != !x.why || !said)
		{
			printf("  places : `%s` for `%s` : %s\n", x.by, x.has, v ? "nothing said" : err);
			fails++;
		}
	}
}
static int t_aot_a32()
{
	fails = 0;
	fz_cfg fc;
	fz_default(fc);
	fc.iters = 1;
	fc.verbose = 0;
	fz_op(gisa::GOP_addi, fc);
	fz_state();
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->fpscr = 0;//(no traps : else every fp insn is the interpreter's)
	mtag_update();
	gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	hp0 = a32_mem_hp, il0 = gc_cfg.gx_inline;
	jit_fp_fast = true;
	jit_debug.validate = true;
	jit_board = true;
	rt_fm_on = 1;
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	t_hand();
	t_places();
	t_cycles();
	t_cold();
	t_hpea();
	t_sink();
	t_const_map();
#if NGC_JIT_A32
	t_rings();
#endif
	if (!(getenv("NGC_AA_HLE") && atoi(getenv("NGC_AA_HLE"))))
		t_random(false);
	if (!getenv("NGC_AA_HLE") || atoi(getenv("NGC_AA_HLE")))
		t_random(true);
	t_mutants();
	nir_arena_free(ar);
	nir_arena_free(ar2);
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_update();
	return fails;
}
UNIT_TEST(aot_a32, t_aot_a32);
#endif
