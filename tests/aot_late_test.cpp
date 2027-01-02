//floats left as f32s in the context , singles that are only moved (docs/dynarec/AOT-STAGES.md stage 8) : what the passes make of
//small functions , each rule broken once , the runtime's part . the random programs : aot_frame , aot_fuzz , aot_a32
#include "unit.h"
#if NGC_AOT
#include "jit_fuzz.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_late.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_opt.h"
#include "gc/gc_context.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"
#if NGC_JIT_A32
#include <sys/mman.h>
#endif
//native code here runs from the runtime on : an arm does until then what other hosts do
#undef NGC_JIT_A32
#define NGC_JIT_A32 0

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static char err[512], txt[1 << 18], txt2[1 << 18];
static nir_arena *ar, *ar2;
static bool run(nfn& f, const char* t, const jit_pass* p)
{
	const jit_pass* const ps[] = { p, &P_dce };
	const jit_profile pr = { "aot_late", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, ps, 2, true, true };
	nfn_init(f, ar);
	const bool ok = nir_parse(f, t, err, sizeof(err)) && pm_run(f, pr, err, sizeof(err));
	if (!ok)
		printf("  %s\n", err);
	nir_print(f, txt, sizeof(txt));
	return ok;
}
static bool valid(const char* t)
{
	nfn g;
	nfn_init(g, ar2);
	if (!nir_parse(g, t, err, sizeof(err)))
		return false;
	cfg_build(g);
	return nir_validate(g, err, sizeof(err));
}
//`has` replaced (the first one behind `from`) : the text is good and what it says is refused by this rule
static bool no(const char* from, const char* has, const char* by, const char* why)
{
	const char* p = strstr(txt, from);
	p = p ? strstr(p, has) : 0;
	if (!p)
		return false;
	memcpy(txt2, txt, p - txt);
	strcpy(txt2 + (p - txt), by);
	strcat(txt2, p + strlen(has));
	const bool r = !valid(txt2) && strstr(err, why);
	if (!r)
		printf("  %s -> %s : %s\n", has, by, err);
	return r;
}
static u32 count(const nfn& f, u32 op)
{
	u32 k = 0;
	for (u32 i = 0; i < f.nseq; i++)
		k += f.n[f.seq[i]].op == op;
	return k;
}

static void t_rules()
{
	//f1 one f32 for both lanes , f2 two , f4-f7 doubles , then somebody else , f1 is read , a lane of f3 is written ; f15 isn't one of them
	static const char t[] =
	"rgn @80004000 mtag=0x0 props=0xA\n"
	"b0 @00000000 succ=-,-\n  %0:i32 = ld_slot r3\n  %1:f64 = fflds %0\n  %2:f32 = fsldq %0\n  %3:f64 = fcvt_sd %2\n  %4:f32 = fsldq %0\n  %5:f64 = fcvt_sd %4\n  %6:f64 = const $0x3FB999999999999A\n"
	"  %10:f64 = st_slot f1.0, %1\n  %11:f64 = st_slot f1.1, %1\n  %12:f64 = st_slot f2.0, %3\n  %13:f64 = st_slot f2.1, %5\n"
	"  %14:f64 = st_slot f4.0, %6\n  %15:f64 = st_slot f4.1, %6\n  %16:f64 = st_slot f5.0, %6\n  %17:f64 = st_slot f5.1, %6\n  %18:f64 = st_slot f6.0, %6\n  %19:f64 = st_slot f6.1, %6\n  %20:f64 = st_slot f7.0, %6\n  %21:f64 = st_slot f7.1, %6\n"
	"  %22:f64 = st_slot f15.0, %1\n  %23:f64 = st_slot f15.1, %1\n"
	"  %30 = call <*> aux=0x80005000\n  %31:f64 = ld_slot f1.0\n  %32:f64 = st_slot f3.0, %31\n  %33 = ret _, <*>\n";
	nfn f;
	CHECK(run(f, t, &P_late));
	CHECK((f.props & P_LATE) && valid(txt));
	CHECK(count(f, OP_lt_st) == 2 && count(f, OP_lt_look) == 2 && count(f, OP_lt_mark) == 3);//f4-f7's at once
	CHECK(strstr(txt, "lt_st f1.0") && strstr(txt, "lt_look f1.0") && strstr(txt, "lt_look f3.0") && strstr(txt, "st_slot f15.0"));
	CHECK(no("lt_look f1.0", "f1.0", "f8.0", "may be an f32"));//a load w/o a look
	CHECK(no("lt_look f3.0", "f3.0", "f8.0", "may be an f32"));//.. a store of a lane
	CHECK(no("lt_mark f4.0", "f4.0", "f8.0", "may be an f32"));//f64s over what still says f32
	CHECK(no("lt_mark f1.0", "aux=0x21", "aux=0x11", "another mark"));
	CHECK(no("lt_mark f1.0", "f1.0", "f0.0", "not what was stored"));
	CHECK(no("lt_mark f4.0", "aux=0x4", "aux=0x3", "marks nothing"));
	CHECK(no("lt_st f1.0", "f1.0", "f15.0", "not a pair"));
	CHECK(no("rgn", "props=0x80A", "props=0xA", "knows of it"));
	//(a mark missing : somebody else looks at an f32 nothing says is one)
	const char* m = strstr(txt, "lt_mark f1.0");
	CHECK(m != 0);
	if (m)
	{
		const char *a = m, *e = strchr(m, '\n');
		while (a[-1] != '\n')
			a--;
		memcpy(txt2, txt, a - txt);
		strcpy(txt2 + (a - txt), e + 1);
		CHECK(!valid(txt2) && strstr(err, "another thing than its mark says"));
	}
	//what a call is known not to touch is as it was
	static const char k[] =
	"rgn @80004000 mtag=0x0 props=0xA\n"
	"b0 @00000000 succ=-,-\n  %0:i32 = ld_slot r3\n  %1:f64 = ld_slot f1.0\n  %2 = call <in r3 out r3 f2.0> aux=0x80005000\n  %3:f64 = ld_slot f1.1\n  %4:f64 = ld_slot f2.0\n"
	"  %5:f64 = ff2 %3, %4 aux=0x4\n  %6:f64 = ff2 %5, %1 aux=0x4\n  %7:f64 = st_slot f15.0, %6\n  %8 = ret _, <*>\n";
	CHECK(run(f, k, &P_late) && count(f, OP_lt_look) == 2);
	CHECK(valid(txt));
}
//at a return a lane nobody reads gets the other one's , instead of a look : only one the function is said to write , only if that is known
static void t_alone()
{
	static const char t[] =
	"rgn @80004000 mtag=0x0 props=0xA\n"
	"b0 @00000000 succ=%s\n  %%0:i32 = ld_slot r3\n  %%1:f64 = fflds %%0\n  %%2:f64 = st_slot f1.%u, %%1\n%s  %%3 = ret _, <in r3 lr%s>\n";
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	aot_prog_init(p, &c);
	aot_fn& w = av_add(p.fn);
	aot_cur.p = &p;
	for (u32 k = 0; k < 16; k++)
	{
		//.. : the lane written , the other one read behind it , written by it , read in between , a call there , the return in the next
		//block behind an access , nobody leaves f32s in that one
		static const char* const mid[] = { "", "", "", "  %%4:f64 = ld_slot f1.%u\n  %%5:f64 = st_slot f15.0, %%4\n", "  %%4 = call <in r3 out r3> aux=0x80005000\n", "", "  %%4 = br b1\nb1 @00000000 succ=-,-\n  %%5:i32 = ld32 %%0\n  %%6:i32 = st_slot r4, %%5\n", "" };
		const u32 l = k & 1, how = k >> 1;
		w.sum.chg = ss_none();
		ss_add(w.sum.chg, S_PS0 + 1 + 32 * l);
		if (how != 1)
			ss_add(w.sum.chg, S_PS0 + 1 + 32 * !l);
		p.f64s = how == 7 ? 2 : 0;
		char in[16], m[128], s[512];
		snprintf(in, sizeof(in), how == 2 ? " f1.%u" : how == 5 ? " f2.0"
		                                                        : "",
		         !l);
		snprintf(m, sizeof(m), mid[how], !l);
		snprintf(s, sizeof(s), t, how == 6 ? "b1,-" : "-,-", l, m, in);
		nfn f;
		CHECK(run(f, s, &P_late) && valid(txt));
		const bool one = how == 0 || how == 5 || how == 6;
		CHECK(count(f, OP_lt_st) == one && count(f, OP_lt_mark) == one && count(f, OP_lt_look) == (!one && how != 7) && count(f, OP_st_slot) == (how == 3 ? 2u : how == 7 || how == 6 ? 1u
		                                                                                                                                                                              : (u32)!one));
	}
	p.f64s = 2;
	CHECK(no("st_slot f1.1", "st_slot f1.1", "lt_st f1.0", "not a pair"));
	//behind a guest's b that calls : the store has to go in front of it , not one of a lane who is called knows
	for (u32 k = 0; k < 4; k++)
	{
		w.sum.chg = ss_none();
		ss_add(w.sum.chg, S_PS0 + 1);
		ss_add(w.sum.chg, S_PS1 + 1);
		p.f64s = 0;
		char s[512];
		snprintf(s, sizeof(s), "rgn @80004000 mtag=0x0 props=0xA\ngi 0 @80004000 4800%s +0 ; b\n"
		                       "b0 @80004000 succ=-,- g=0+1\n  %%0:i32 = ld_slot r3\n  %%1:f64 = fflds %%0\n  %%2 = call <in r3 out r3%s> aux=0x80005000 gi=0\n"
		                       "  %%3:f64 = st_slot f1.1, %%1\n  %%4 = ret _, <in r3 lr>\n",
		         k & 2 ? "1001" : "1000", k & 1 ? " f1.0" : "");
		nfn f;
		CHECK(run(f, s, &P_late) && valid(txt) && count(f, OP_lt_st) == (k != 1));
	}
	aot_cur = aot_curt();
	aot_prog_free(p);
	aot_config_free(c);
}
//through the allocator and the frame
static void t_final()
{
	static const char t[] =
	"rgn @80004000 mtag=0x0 props=0xA\ngi 0 @80004000 3BFF0001 +0\n"
	"b0 @80004000 succ=-,- g=0+1\n  %9 = gblk aux=0x80004000 gi=0\n  %0:i32 = ld_slot r3\n  %1:f64 = fflds %0\n  %2:f64 = st_slot f1.0, %1\n  %3:f64 = st_slot f1.1, %1\n  %4 = call <*> aux=0x80005000\n"
	"  %5:f64 = ld_slot f1.0\n  %6:f64 = st_slot f15.0, %5\n  %7 = ret _, <*>\n";
	for (u32 k = 0; k < 3; k++)
	{
		//(left out : not a trace of it)
		nfn f;
		nfn_init(f, ar);
		aot_cur = aot_curt();
		const bool ok = nir_parse(f, t, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), k == 0 ? 0 : k == 1 ? (u32)ANP_FCONV
		                                                                                                           : (u32)ANP_CONV);
		CHECK(ok);
		if (!ok)
			printf("  %s\n", err);
		CHECK(count(f, OP_a32_ltst) == !k && count(f, OP_a32_ltmk) == !k && count(f, OP_a32_ltlk) == !k && !(f.props & P_LATE) == (k != 0));
		if (k)
			continue;
		nir_print(f, txt, sizeof(txt));
		CHECK(valid(txt));
		CHECK(no("a32_ltlk", "f1.0", "f2.0", "may be an f32"));
	}
}
//every register's bytes f32s : C has f64s , once
static void t_c()
{
	gc_context* c = gc_ctx();
	u8* const k = (u8*)&c->AN_LATE;
	memset(k, 0, LT_N);
	an_late();
	for (u32 r = 0; r < LT_N; r++)
	{
		const f32 x[2] = { -2.0f - r, 1.5f + r };
		c->fpr[r].ps0 = 77;
		memcpy(mem_base + slot_inf(S_PS1 + r).ofs, x, 8);
		k[r] = r % 3;
	}
	const f64 y = c->fpr[3].ps1;
	for (u32 q = 0; q < 2; q++)
	{
		an_late();
		for (u32 r = 0; r < LT_N; r++)
			CHECK(!k[r] && (r % 3 ? c->fpr[r].ps0 == 1.5 + r && c->fpr[r].ps1 == (r % 3 == LT_ONE ? 1.5 + r : -2.0 - r) : c->fpr[r].ps0 == 77));
	}
	CHECK(!memcmp(&y, &c->fpr[3].ps1, 8));
}
//lfs , stfs into the pipe around a loop , the register read behind it : a word . used as a float there too : an f32
static void t_bits()
{
	char t[2048];
	for (u32 k = 0; k < 2; k++)
	{
		snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %%0:i32 = ld_slot r3\n  %%1:f64 = ld_slot f3.0\n  %%2 = br b1\n"
		                       "b1 @80004000 succ=b2,b1\n  %%3:i32 = phi [%%0, %%4]\n  %%12:f64 = phi [%%1, %%14]\n  %%4:i32 = add %%3, #-1\n  %%13:f32 = fmld %%4\n  %%14:f64 = fcvt_sd %%13\n  %%15:i32 = fsbits %%13\n  %%16 = gp_w32 %%15\n  %%21:i32 = fsbits %%13\n  %%19 = gp_w32 %%21\n%s"
		                       "  %%6:i1 = cmpeq %%4, #0\n  %%7 = cbr %%6, b2, b1\nb2 @80004010 succ=-,-\n  %%8:f64 = st_slot f1.0, %%12\n  %%9 = ret _, <*>\n",
		         k ? "  %20:f64 = ff2 %14, %14 aux=0x6\n  %17:f64 = ff2 %14, %20 aux=0x4\n  %18:f64 = st_slot f2.0, %17\n" : "");
		nfn f;
		CHECK(run(f, t, &P_bits));
		CHECK(count(f, OP_ld32) == !k && count(f, OP_fflds) == !k && count(f, OP_fmld) == k && count(f, OP_fcvt_sd) == k && count(f, OP_fsbits) == 2 * k);
	}
}
//a single that is loaded , stored and wanted as a word by a phi alone : a word all the way , no fsbits of what is none any more
static const char t_word[] =
"rgn @80004000 mtag=0x%X props=0xA\ngi 0 @80004000 C0240000 +0\ngi 1 @80004004 D0240000 +0\nb0 @80004000 succ=b2,b1\n  %%0:i32 = ld_slot r4\n  %%1:f32 = fmld %%0 gi=0\n  %%2 = fmst %%0, %%1 aux=0x0 gi=1\n  %%3:i32 = fsbits %%1\n  %%4:i32 = ld_slot r5\n"
"  %%5:i1 = cmpeq %%4, #0\n  %%6 = cbr %%5, b2, b1\nb1 @80004010 succ=b2,-\n  %%7:i32 = add %%4, #7\n  %%8 = br b2\nb2 @80004020 succ=-,-\n  %%9:i32 = phi [%%3, %%7]\n  %%10:i32 = st_slot r6, %%9\n  %%11 = ret _, <*>\n";
static void t_words()
{
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	nfn f;
	nfn_init(f, ar);
	snprintf(txt, sizeof(txt), t_word, gc_ctx()->mtag);
	CHECK(nir_parse(f, txt, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0));
	CHECK(count(f, OP_a32_hst32) + count(f, OP_a32_fst32) == 1 && count(f, OP_a32_fsbits) == 0);
	rt_fm_on = fm;
}
#if NGC_JIT_A32
//one function leaves f32s , another finds them : reads both lanes , writes one , writes doubles over them . the rest C sees
static const char t_main[] =
"rgn @80004000 mtag=0x%X props=0xA\nb0 @80004000 succ=-,-\n  %%0 = call <*> aux=0x80005000\n  %%1 = call <*> aux=0x80006000\n  %%2 = ret _, <*>\n";
static const char t_left[] =
"rgn @80005000 mtag=0x%X props=0xA\nb0 @80005000 succ=-,-\n  %%0:i32 = ld_slot r4\n  %%1:i32 = ld_slot r5\n  %%2:f64 = fflds %%0\n  %%3:f64 = fflds %%1\n"
"  %%10:f64 = st_slot f1.0, %%2\n  %%11:f64 = st_slot f1.1, %%3\n  %%12:f64 = st_slot f2.0, %%2\n  %%13:f64 = st_slot f2.1, %%2\n  %%14:f64 = st_slot f3.0, %%2\n  %%15:f64 = st_slot f3.1, %%3\n"
"  %%16:f64 = st_slot f4.0, %%2\n  %%17:f64 = st_slot f4.1, %%2\n  %%18:f64 = st_slot f5.0, %%2\n  %%19:f64 = st_slot f5.1, %%3\n  %%20:f64 = st_slot f6.0, %%3\n  %%21:f64 = st_slot f6.1, %%3\n"
"  %%22:f32 = fcvt_ds %%2\n  %%23:f32 = fcvt_ds %%3\n  %%24:v2f32 = fppk %%22, %%23\n  %%25:v2f32 = fp2 %%24, %%24 aux=0x0\n  %%26:f32 = fplane %%25\n  %%27:f32 = fplane %%25 aux=0x1\n  %%28:f64 = fcvt_sd %%26\n  %%29:f64 = fcvt_sd %%27\n  %%31:f64 = st_slot f7.0, %%28\n  %%32:f64 = st_slot f7.1, %%29\n  %%33:f64 = st_slot f8.0, %%28\n  %%34:f64 = st_slot f8.1, %%29\n  %%30 = ret _, <*>\n";
static const char t_found[] =
"rgn @80006000 mtag=0x%X props=0xA\nb0 @80006000 succ=-,-\n  %%0:f64 = ld_slot f1.1\n  %%1:f64 = ld_slot f1.0\n  %%2:f64 = ld_slot f2.0\n  %%3:f64 = ld_slot f2.1\n  %%4:f64 = const $0x3FB999999999999A\n"
"  %%10:f64 = st_slot f15.0, %%0\n  %%11:f64 = st_slot f15.1, %%1\n  %%12:f64 = st_slot f16.0, %%2\n  %%13:f64 = st_slot f16.1, %%3\n  %%14:f64 = st_slot f3.0, %%4\n  %%15:f64 = st_slot f4.0, %%4\n  %%16:f64 = st_slot f4.1, %%4\n  %%20:f64 = ld_slot f7.0\n  %%21:f64 = ld_slot f7.1\n  %%22:f64 = st_slot f17.0, %%20\n  %%23:f64 = st_slot f17.1, %%21\n  %%30 = ret _, <*>\n";
//.. it goes to one that has f1 in d0 , by a stub . w/ f2 in d1 to one that isn't here
static const char t_to[] =
"rgn @80004000 mtag=0x%X props=0xA\nb0 @80004000 succ=-,-\n  %%0 = call <*> aux=0x80005000\n  %%1 = call <*> aux=0x80006000\n  %%2 = ret _, <*>\n";
static const char t_taken[] =
"rgn @80006000 mtag=0x%X props=0xA\nconv in: f1.0=d0:both out:\nb0 @80006000 succ=-,-\n  %%0:f64 = cv_get f1.0 pl=d0:both\n  %%1:f64 = st_slot f15.0, %%0\n  %%5 = ret _, <*>\n";
static const char t_gone[] =
"rgn @80004000 mtag=0x%X props=0xA\nb0 @80004000 succ=-,-\n  %%0 = call <*> aux=0x80005000\n  %%2:f64 = const $0x3FB999999999999A\n"
"  %%3:f64 = cv_put f2.0, %%2 pl=d1\n  %%4 = call <*> aux=0x80007000\n  %%5 = ret _, <*>\n";
static bool go(const char* const* t, u32 nt, f32 x, f32 y, u32 to)
{
	gc_context* c = gc_ctx();
	void* const p = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(p != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)p, 1 << 16, (u64)(uintptr_t)p);
	bool ok = true;
	for (u32 i = 0; i < nt && ok; i++)
	{
		nfn f;
		nfn_init(f, ar);
		snprintf(txt, sizeof(txt), t[i], c->mtag);
		ok = nir_parse(f, txt, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0);
		//(no guest insn says what it does : nothing for aot_enter_valid.cpp)
		jit_debug.validate = false;
		ok = ok && an_add(m, f, 0);
		jit_debug.validate = true;
		CHECK(t[i] != t_left || count(f, OP_a32_ltst) == 8);
		CHECK(t[i] != t_found || (count(f, OP_a32_ltlk) == 4 && count(f, OP_a32_ltmk) == 1));
	}
	ok = ok && an_link(m, 0x80004000, 0x3000);
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	__builtin___clear_cache((char*)p, (char*)p + m.c.len);
	memcpy(&c->gpr[4], &x, 4);
	memcpy(&c->gpr[5], &y, 4);
	c->pc = 0x80004000;
	c->spr_lr = 0x80001234;
	c->snext = c->scyc + 100000;
	ok = ok && an_run(m) && c->pc == to;
	an_free(m);
	munmap(p, 1 << 16);
	return ok;
}
static void t_native()
{
	const gc_context* c = gc_ctx();
	const f32 x = 1.5f, y = -7.25f;
	const auto is = [&](u32 r, f64 a, f64 b) {
		return c->fpr[r].ps0 == a && c->fpr[r].ps1 == b;
	};
	static const char* const a[] = { t_main, t_left, t_found };
	CHECK(go(a, 3, x, y, 0x80001234));
	CHECK(is(1, x, y) && is(2, x, x) && is(15, y, x) && is(16, x, x));
	CHECK(is(3, 0.1, y) && is(4, 0.1, 0.1) && is(5, x, y) && is(6, y, y));
	CHECK(is(7, 2 * x, 2 * y) && is(17, 2 * x, 2 * y) && is(8, 2 * x, 2 * y));//a pair : looked at , C's
	static const char* const b[] = { t_to, t_left, t_taken };
	CHECK(go(b, 3, y, x, 0x80001234) && c->fpr[15].ps0 == y && is(5, y, x));
	static const char* const d[] = { t_gone, t_left };
	static const char* const e[] = { t_word };
	g_w32(0x00100000, 0xC0E80000);
	f32 at;
	const u32 ea = 0x80100000;
	memcpy(&at, &ea, 4);
	const u8 fm = rt_fm_on;
	rt_fm_on = 1;
	CHECK(go(e, 1, at, 0, 0x80001234) && c->gpr[6] == 0xC0E80000);
	rt_fm_on = fm;
	CHECK(go(d, 2, x, y, 0x80007000) && c->fpr[2].ps0 == 0.1 && c->fpr[2].ps1 == x && is(5, x, y));
}
#endif
static int t_aot_late()
{
	fails = 0;
	const gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board;
	jit_fp_fast = jit_debug.validate = jit_board = true;
	aot_cur = aot_curt();
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	t_rules();
	t_alone();
	t_final();
	t_c();
	t_bits();
	t_words();
#if NGC_JIT_A32
	t_native();
#endif
	nir_arena_free(ar);
	nir_arena_free(ar2);
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	*gc_ctx() = keep;
	return fails;
}
UNIT_TEST(aot_late, t_aot_late);
#endif
