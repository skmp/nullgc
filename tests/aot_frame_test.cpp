//functions w/ a native frame (docs/dynarec/AOT.md , aot_nat.h) : random programs (aot_fuzz.h) linked and run by a dispatcher , the
//time up now and then , the interpreter in between ; the small ones for what those don't have : exceptions , msr , maps , tables .
//NGC_FR_N=<n> programs of each kind , NGC_FR_BASE=<n> the first one less 1 , NGC_FR_KIND , NGC_FR_WAY=<AW_*> , NGC_FR_SALT=<n> other times for the
//same programs
#include "unit.h"
#if NGC_AOT
#include "aot_fuzz.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_late.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_nat.h"
#include "jit_fuzz.h"
#include "gc/gc_context.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/a32.h"
#include "gc/jit/hreg.h"
#include "gc/jit/passes.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"
#include <string>
#if NGC_JIT_A32
#include <sys/mman.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- the maps ---- every kind of entry , on any host
static void t_maps()
{
	gc_context* c = gc_ctx();
	an_regs R;
	af_fn f;
	u8 fr[64];
	memset(&R, 0, sizeof(R));
	memset(&f, 0, sizeof(f));
	memset(fr, 0, sizeof(fr));
	f.spl = 1;
	f.pfl = 3;
	const u32 g5 = mk_hr(A32C_G, 5), g6 = mk_hr(A32C_G, 6), s3 = mk_hr(A32C_S, 3), d9 = mk_hr(A32C_D, 9);
	const f32 x = 1.5f;
	const f64 y = -2.25;
	const u64 sp0 = 0x123456789ull;
	R.r[5] = 0xFFFFFFF0;
	R.r[6] = 16;
	memcpy((u8*)R.d + 4 * 3, &x, 4);
	memcpy(&R.d[9], &y, 8);
	memcpy(fr + 8 * f.spl, &sp0, 8);
	c->gpr[20] = 77;
	c->gpr[21] = 5;
	c->fpr[4].ps0 = 9.0;
	slot_st(S_SO, 1);
	const u64 e[] = { 31, sm_ent(s_gpr(3), SMK_REG, g5), sm_ent(s_gpr(4), SMK_SPILL, 0), sm_ent(s_ps0(2), SMK_F32, s3), sm_ent(s_ps0(4), SMK_F32, s3 | 1 << 8),
	                  sm_ent(s_ps0(3), SMK_REG, d9), sm_ent(s_gpr(5), SMK_K, HR_NONE), 0xCAFE0001, sm_ent(s_gpr(6), SMK_ADD, g5), 0x20, sm_ent(s_gpr(20), SMK_K, HR_NONE), 78,
	                  sm_ent(s_gpr(7), SMK_CTX, s_gpr(20)), sm_ent(S_LR, SMK_RET, 0), sm_ent(s_cr(1), SMK_CMPS, g5 | g6 << 8), 0, sm_ent(s_cr(2), SMK_CMPU, g5 | g6 << 8), 0,
	                  sm_ent(s_cr(3), SMK_CMPS, g6 | HR_NONE << 8), 16, sm_ent(s_cr(4), SMK_CMP, sm_cmp(s_gpr(20), false, true, 2)), sm_ent(80, SMK_HOME, 0), sm_ent(s_ps0(6), SMK_K, HR_NONE), 0x4004000000000000ull,
	                  sm_ent(s_cr(5), SMK_CMPS, HR_NONE | g6 << 8), 15, sm_ent(s_cr(6), SMK_CMPU, HR_NONE | g5 << 8), 0xFFFFFFF1, sm_ent(s_cr(7), SMK_CMPS, HR_NONE | HR_NONE << 8), 0xFFFFFFFF, sm_ent(s_cr(0), SMK_CMPS, HR_NONE | HR_NONE << 8), 0 };
	static an_out w;
	memset((void*)&w, 0, sizeof(w));
	//(as the file has them)
	u32 pk[256];
	CHECK(an_pack_map(e, AOT_NONE, pk) != 0);
	an_store(pk, R, fr, f, 0x80001234, &w, 0, 0);
	CHECK(c->gpr[3] == 0xFFFFFFF0 && c->gpr[4] == 0x23456789 && c->gpr[5] == 0xCAFE0001 && c->gpr[6] == 0x10);
	CHECK(c->gpr[20] == 78 && c->gpr[7] == 77);//(the context's from before)
	CHECK(slot_ld(S_LR) == 0x80001234);
	CHECK(c->fpr[2].ps0 == 1.5 && c->fpr[3].ps0 == -2.25 && c->fpr[4].ps0 == 9.0);//(its flag is 0)
	CHECK(slot_ld(s_cr(1)) == 9 && slot_ld(s_cr(2)) == 5 && slot_ld(s_cr(3)) == 3 && slot_ld(s_cr(4)) == 9);
	CHECK(slot_ld(s_cr(5)) == 9 && slot_ld(s_cr(6)) == 5 && slot_ld(s_cr(7)) == 9 && slot_ld(s_cr(0)) == 3);//(a constant first , two)
	CHECK((w.w[0] >> s_gpr(3) & 1) && (w.w[s_cr(4) >> 6] >> (s_cr(4) & 63) & 1) && !(w.w[0] >> s_gpr(21) & 1) && c->fpr[6].ps0 == 2.5);
	//the flag set ; a slot again , w/ another value : counted
	const u32 one = 1;
	memcpy(fr + 8 * f.pfl, &one, 4);
	an_st.twice = 0;
	const u64 e2[] = { 2, e[3], e[4] };
	w.w[s_ps0(4) >> 6] |= 1ull << (s_ps0(4) & 63);
	CHECK(an_pack_map(e2, AOT_NONE, pk) != 0);
	an_store(pk, R, fr, f, 0, &w, 0, 0);
	CHECK(c->fpr[4].ps0 == 1.5 && an_st.twice == 1);
	an_st.twice = 0;
}

//---- the text , the rules ----
static char err[512], txt[1 << 18], txt2[1 << 18];
static nir_arena *ar, *ar2;
static bool valid(const char* t)
{
	nfn g;
	nfn_init(g, ar2);
	if (!nir_parse(g, t, err, sizeof(err)))
		return false;
	cfg_build(g);
	return nir_validate(g, err, sizeof(err)) && ((g.props & P_GRA) || ra_validate(g, *g.hd, err, sizeof(err))) && aot_frame_valid(g, err, sizeof(err));
}
//`has` replaced (the first one behind `from`)
static bool swp(const char* from, const char* has, const char* by)
{
	const char* p = strstr(txt, from);
	p = p ? strstr(p, has) : 0;
	if (!p)
		return false;
	memcpy(txt2, txt, p - txt);
	strcpy(txt2 + (p - txt), by);
	strcat(txt2, p + strlen(has));
	return true;
}
static void t_text()
{
	//r31 counts , a call in a loop
	static const char t[] =
	"rgn @80004000 mtag=0x0 props=0xA\n"
	"gi 0 @80004000 3BFF0001 +0\n"
	"b0 @00000000 succ=b1,-\n  %0 = br b1\n"
	"b1 @80004000 succ=b1,b2 g=0+1\n  %1:i32 = ld_slot r31\n  %10 = gblk aux=0x80004000 gi=0 vm=[r31:val:%1]\n  %2:i32 = add %1, #1\n  %3:i32 = st_slot r31, %2\n"
	"  %4 = call <in r3 out r3 r4> aux=0x80005000\n"
	"  %5:i32 = ld_slot r3\n  %6:i32 = ld_slot r31\n  %7:i1 = cmpeq %5, %6\n  %8 = cbr %7, b1, b2\n"
	"b2 @80004010 succ=-,-\n  %9 = ret _, <in r3>\n";
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	nfn f;
	nfn_init(f, ar);
	//(what is read behind the head is of the function before this one)
	memset((void*)gd_live(0), 0, 2 * sizeof(u64));
	bool ok = nir_parse(f, t, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0);
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	nir_print(f, txt, sizeof(txt));
	CHECK(valid(txt));
	CHECK(strstr(txt, "frame saves=r4,lr slots=0 ret=paired\n") != 0);
	CHECK(swp("frame", "paired", "checked") && valid(txt2));
	//the rules broken , one at a time
	CHECK(swp("frame", "r4,lr", "r5,lr") && !valid(txt2));//nobody saves r4
	CHECK(swp("frame", "r4,lr", "r4,r11") && !valid(txt2));//.. lr
	CHECK(swp("frame", "r4,lr", "r4,r5,lr") && !valid(txt2));//an odd number
	CHECK(swp("frame", "r4,lr", "-") && !valid(txt2));
	CHECK(swp("frame", "r4,lr", "r4,cat") && !valid(txt2));
	CHECK(swp("b0 ", " = a32_prol\n", " = a32_gchg #0\n") && !valid(txt2));
	CHECK(swp("b2 ", " = a32_fchg #0\n", " = a32_prol\n") && !valid(txt2));//two , one of them late , no charge
	CHECK(swp("b1 ", "a32_gblk #1", "a32_gblk #2") && !valid(txt2));//the clock is off at the call
	CHECK(swp("b1 ", "a32_gblk #1", "a32_gblk #0") && !valid(txt2));
	CHECK(swp("b2 ", "a32_fchg #0", "a32_fchg #1") && !valid(txt2));
	CHECK(swp("b2 ", "a32_fchg", "a32_gchg") && !valid(txt2));//its flags are what the caller looks at
	//one that never returns , it goes away by a pointer w/ or w/o the call before : the frame is there in front of both
	static const char t2[] =
	"rgn @80004000 mtag=0x0 props=0xA\n"
	"b0 @80004000 succ=b1,b2\n  %0:i32 = ld_slot r3\n  %1:i1 = cmpeq %0, #0\n  %2 = cbr %1, b1, b2\n"
	"b1 @80004008 succ=b2,-\n  %3 = call <in r3 out r3 r4> aux=0x80005000\n  %4 = br b2\n"
	"b2 @80004010 succ=-,-\n  %5:i32 = ld_slot ctr\n  %6 = exit_ind %5, #3\n";
	nfn_init(f, ar);
	ok = nir_parse(f, t2, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), ANP_ALLOC);
	CHECK(ok && f.n[f.seq[blk_beg(f, 0)]].op == OP_a32_prol);
	if (!ok)
		printf("  %s\n", err);
	nir_print(f, txt, sizeof(txt));
	CHECK(valid(txt));
	CHECK(swp("b0 ", " = a32_prol\n", " = a32_gchg #0\n"));
	strcpy(txt, txt2);
	CHECK(swp("b1 ", " = a32_call", " = a32_prol\n  %99 = a32_call") && !valid(txt2) && strstr(err, "w/ or w/o"));
	//a table , the frame is for all of its ways but the first : not in the second case , the table goes past it
	std::string t3 = "rgn @80004000 mtag=0x0 props=0xA\ngi 0 @80004000 4E800420 +0\n";
	char q[400];
	for (u32 k = 0; k < 3; k++)
	{
		snprintf(q, sizeof(q), "b%u @80004000 succ=b%u,b%u fl=0x100 tpc=%08X\n%s  %%%u:i32 = brtgt %%1\n  %%%u:i32 = const aux=0x%08X\n  %%%u:i1 = cmpeq %%%u, %%%u\n  %%%u = cbr %%%u, b%u, b%u gi=0\n", k, k + 4, k + 1, 0x80004010 + 16 * k,
		         k ? "" : "  %1:i32 = ld_slot ctr\n", 10 * k + 10, 10 * k + 11, 0x80004010 + 16 * k, 10 * k + 12, 10 * k + 10, 10 * k + 11, 10 * k + 13, 10 * k + 12, k + 4, k + 1);
		t3 += q;
	}
	t3 += "b3 @80004000 succ=-,-\n  %50 = exit_ind %1, #3 gi=0\nb4 @80004010 succ=-,-\n  %51 = ret _, <in r3>\n";
	for (u32 k = 5; k < 7; k++)
	{
		snprintf(q, sizeof(q), "b%u @%08X succ=-,-\n  %%%u = call <in r3 out r3 r4> aux=0x80005000\n  %%%u:i32 = ld_slot r3\n  %%%u:i32 = add %%%u, #1\n  %%%u:i32 = st_slot r3, %%%u\n  %%%u = ret _, <in r3>\n", k, 0x80003FD0 + 16 * k, 10 * k + 10, 10 * k + 11,
		         10 * k + 12, 10 * k + 11, 10 * k + 13, 10 * k + 12, 10 * k + 14);
		t3 += q;
	}
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	aot_prog_init(p, &c);
	av_add(p.fn).pc = 0x80004000;
	aot_jt& j = av_add(p.jt);
	j.pc = 0x80004000;
	j.all = true;
	aot_cur.p = &p;
	aot_cur.fn = 0;
	nfn_init(f, ar);
	ok = nir_parse(f, t3.c_str(), err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0);
	aot_cur.p = 0;
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	nir_print(f, txt, sizeof(txt));
	CHECK(strstr(txt, "a32_swc") && strstr(txt, "a32_prol") && strstr(txt, "a32_prol") < strstr(txt, "a32_sw "));
	CHECK(swp("a32_swc", " = a32_swc", " = a32_prol\n  %99 = a32_swc") && !valid(txt2));
	aot_prog_free(p);
	nir_arena_free(ar);
	nir_arena_free(ar2);
}

//---- where it can be entered again ---- by hand : what has to be there , out of the context
static avec<an_pt> pts;
static bool points(const char* body)
{
	snprintf(txt, sizeof(txt), "rgn @80004000 mtag=0x0 props=0xD80 host=a32 nspill=2\nframe saves=r4,lr slots=2 ret=paired\ngi 0 @80004000 3BFF0001 +0\ngi 1 @80004010 3BFF0001 +0\n%s", body);
	ar = nir_arena_new();
	nfn f;
	nfn_init(f, ar);
	const bool ok = nir_parse(f, txt, err, sizeof(err));
	if (!ok)
		printf("  %s\n", err);
	static an_lay l;
	for (u32 i = 0; i < pts.n; i++)
		an_pt_free(pts[i]);
	aot_cur.p = 0;
	if (ok)
	{
		cfg_build(f);
		an_layout(f, l);
		an_points(f, pts);
		//(it makes them , what it says of the body is nothing here)
		if (!an_enter_valid(f, l, pts.p, pts.n, err, sizeof(err)))
			printf("  %s\n", err);
	}
	nir_arena_free(ar);
	return ok;
}
//what the way in at pc does ("" : there is none)
static const char* way(u32 pc)
{
	static char t[1024];
	t[0] = 0;
	for (u32 i = 0; i < pts.n; i++)
		if (const an_pt& p = pts[i]; p.gpc == pc && !p.why)
			return an_way_str(p.x.p, p.to.p, p.to.n, p.tst.p, p.tst.n, p.ret, t, sizeof(t));
	return t;
}
static bool wants(u32 pc, const char* e)
{
	const char* const t = way(pc);
	const bool ok = strstr(t, e) != 0;
	if (!ok)
		printf("  the way in at %08X : %s , not %s\n", pc, t, e);
	return ok;
}
static bool point(u32 pc)
{
	bool r = false;
	for (u32 i = 0; i < pts.n; i++)
		r |= pts[i].gpc == pc && !pts[i].why;
	return r;
}
static void t_points()
{
	//a compare that waits , both of its values in the frame (h7.0 , 225 : h7.1) : nobody reads it , they aren't asked for
	CHECK(points("b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %2 = h_spill #0, %1\n  %3 = h_spill #1, %1\n  %4 = h_br b1\n"
	             "b1 @80004000 succ=b1,b2 g=0+1\n  %5 = a32_gblk #1 aux=0x80004000 gi=0 sm=[r3:reg:r4 cr5:cmpu:h7.0/225:0x0]\n  %6:i32 = a32_cmp %1, #0\n  %7 = a32_bcc #0, b1, b2\n"
	             "b2 @80004010 succ=-,-\n  %8 = a32_fchg #0\n  %9 = a32_fret _, <in r3>\n"));
	CHECK(!strcmp(way(0x80004000), "r4=r3"));
	//in a loop that has its test in front (0x200 BF_RAM) , behind one at a head (0x800 BF_NOENT) : no way in if nobody knows the test
	static const char t[] = "b0 @00000000 succ=b1,-\n  %%0 = a32_prol\n  %%1:i32 = h_ldctx r3 hr=r4\n  %%4 = h_br b1\n"
	                        "b1 @80004000 succ=b1,b2 fl=0x%X g=0+1\n  %%5 = a32_gblk #1 aux=0x80004000 gi=0 sm=[r3:reg:r4 r5:reg:r4]\n  %%6:i32 = a32_cmp %%1, #0\n  %%7 = a32_bcc #0, b1, b2\n"
	                        "b2 @80004010 succ=b3,b2 fl=0x%X g=1+1\n  %%10 = a32_gblk #1 aux=0x80004010 gi=1 sm=[r3:reg:r4 r5:reg:r4]\n  %%11:i32 = a32_cmp %%1, #0\n  %%12 = a32_bcc #0, b3, b2\n"
	                        "b3 @80004020 succ=-,-\n  %%8 = a32_fchg #0\n  %%9 = a32_fret _, <in r3>\n";
	static char b[4096];
	for (u32 k = 0; k < 3; k++)
	{
		snprintf(b, sizeof(b), t, k == 1 ? 0x800 : 0, k == 2 ? 0x200 : 0);
		CHECK(points(b));
		CHECK(point(0x80004000) == (k != 1) && point(0x80004010) == (k != 2));
	}
	for (u32 i = 0; i < pts.n; i++)
		an_pt_free(pts[i]);
	av_free(pts);
}

static u32 dev;//the load at this pc is a device's , 0 : none
static u32 hid;//AA_STACK_PRIVATE and no AFN_ESC : nobody else gets to the frame , is said
//---- the maps' checker ---- aot_enter_valid.cpp : body as it is , or w/ its ways in changed by turn . "" : it has nothing to say
//live : what its callers read , its summary says it writes r3
static const char* checked(const char* gis, const char* body, void (*turn)(an_pt* pt, u32 n) = 0, const sset* live = 0)
{
	static char e[256];
	snprintf(txt, sizeof(txt), "rgn @80004000 mtag=0x0 props=0xD80 host=a32 nspill=2\nframe saves=r4,lr slots=2 ret=paired\n%s%s", gis, body);
	ar = nir_arena_new();
	nfn f;
	nfn_init(f, ar);
	snprintf(e, sizeof(e), "no text");
	if (nir_parse(f, txt, e, sizeof(e)))
	{
		static an_lay l;
		for (u32 i = 0; i < pts.n; i++)
			an_pt_free(pts[i]);
		aot_cur.p = 0;
		cfg_build(f);
		an_layout(f, l);
		an_points(f, pts);
		an_turn = turn;
		aot_prog p;
		aot_config c;
		memset((void*)&p, 0, sizeof(p));
		memset((void*)&c, 0, sizeof(c));
		p.cfg = &c;
		aot_fn& x = av_add(p.fn);
		memset((void*)&x, 0, sizeof(x));
		x.sum.ok = true;
		x.sum.live_out = live ? *live : ss_none();
		ss_add(x.sum.out, s_gpr(3));
		c.assume = hid;
		if (live)
			aot_cur.p = &p, aot_cur.fn = 0;
		if (dev)
			av_add(p.acl) = aot_cacc{ dev, dev + 4, 0, ACK_MMIO };
		if (an_enter_valid(f, l, pts.p, pts.n, e, sizeof(e)))
			e[0] = 0;
		an_turn = 0;
		aot_cur.p = 0;
		av_free(p.fn);
		av_free(p.acl);
	}
	nir_arena_free(ar);
	return e;
}
//.. w/ has instead of what is said there
static const char* turned(const char* gis, const char* body, const char* what, const char* has, const sset* live = 0, void (*turn)(an_pt* pt, u32 n) = 0)
{
	static char b[4096];
	const char* const p = strstr(body, what);
	if (!p)
		return "nothing to turn";
	snprintf(b, sizeof(b), "%.*s%s%s", (int)(p - body), body, has, p + strlen(what));
	return checked(gis, b, turn, live);
}
static bool says(const char* e, const char* what)
{
	const bool ok = *what ? strstr(e, what) != 0 : !*e;
	if (!ok)
		printf("  said : %s , not : %s\n", e, what);
	return ok;
}
static void t_checked()
{
	//r3 counts in r4 , the context has it at the end only
	static const char g[] = "gi 0 @80004000 38630001 +0\n";
	static const char t[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %4 = h_br b1\n"
	                        "b1 @80004000 succ=b1,b2 g=0+1\n  %2:i32 = h_phi [%1, %5] hr=r4\n  %3 = a32_gblk #1 aux=0x80004000 gi=0 sm=[r3:reg:r4]\n"
	                        "  %5:i32 = a32_add %2, #1 gi=0 hr=r4\n  %6:i32 = a32_cmp %5, #0\n  %7 = a32_bcc #0, b1, b2\n"
	                        "b2 @80004010 succ=-,-\n  %8 = a32_fchg #0\n  %10:i32 = h_stctx r3, %5\n  %9 = a32_fret _, <in r3>\n";
	CHECK(says(checked(g, t), ""));
	CHECK(pts.n == 1 && wants(0x80004000, "r4=r3"));
	//the ways out
	CHECK(says(turned(g, t, "sm=[r3:reg:r4]", "sm=[]"), "left w/o r3"));
	CHECK(says(turned(g, t, "r3:reg:r4", "r3:reg:r5"), "slot 3 can't be it"));
	CHECK(says(turned(g, t, "r3:reg:r4", "r3:reg:r4 r6:reg:r4"), ""));//(nobody reads it)
	CHECK(says(turned(g, t, "sm=[r3:reg:r4]", "sm=[r3:reg:r4 lr:reg:r4]"), ""));
	CHECK(says(turned(g, t, "  %10:i32 = h_stctx r3, %5\n", ""), "left w/o r3"));
	//(the register stays what it was : each time around the guest has another)
	CHECK(says(turned(g, t, "%2, #1 gi=0 hr=r4", "%2, #1 gi=0 hr=r5"), "slot 3 can't be it"));
	//the ways in
	CHECK(says(checked(g, t, [](an_pt* p, u32) { p->to.n = 0; }), "nobody says what is in r4"));
	CHECK(says(checked(g, t, [](an_pt* p, u32) { p->x[p->to[0].e].s = s_gpr(5); }), "another value than there is comes in r4"));
	CHECK(says(checked(g, t, [](an_pt* p, u32) { p->gpc += 4; }), "w/o coming by here"));
	//the clock : two insns charged for one
	CHECK(says(turned(g, t, "a32_gblk #1", "a32_gblk #2"), "cycles charged ahead"));

	//r5 = r3 , then r3 + 1 : stored before its insn goes by , or what is there after it
	static const char g2[] = "gi 0 @80004000 7C651B78 +0\ngi 1 @80004004 38630001 +1\n";
	static const char t2[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %4 = h_br b1\n"
	                         "b1 @80004000 succ=b1,b2 g=0+2\n  %2:i32 = h_phi [%1, %5] hr=r4\n  %3 = a32_gblk #2 aux=0x80004000 gi=0 sm=[r3:reg:r4]\n"
	                         "  %11:i32 = h_stctx r5, %2 gi=0\n  %5:i32 = a32_add %2, #1 gi=1 hr=r4\n  %6:i32 = a32_cmp %5, #0\n  %7 = a32_bcc #0, b1, b2\n"
	                         "b2 @80004010 succ=-,-\n  %8 = a32_fchg #0\n  %10:i32 = h_stctx r3, %5\n  %9 = a32_fret _, <in r3 r5>\n";
	CHECK(says(checked(g2, t2), ""));
	CHECK(says(turned(g2, t2, "  %11:i32 = h_stctx r5, %2 gi=0\n  %5:i32 = a32_add %2, #1 gi=1 hr=r4\n", "  %5:i32 = a32_add %2, #1 gi=1 hr=r4\n  %11:i32 = h_stctx r5, %5 gi=1\n"), "left w/o r5"));

	//f3 = f2 rounded , used in the loop as the double it is : f2 as it comes isn't it . no way in , or one that says so
	static const char g3[] = "gi 0 @80004000 FC601018 +0\ngi 1 @80004004 38630001 +0\ngi 2 @80004008 FC801890 +0\n";
	static const char t3[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %12 = h_br b1\n"
	                         "b1 @80004000 succ=b2,- g=0+1\n  %13 = a32_gchg #1 aux=0x80004000 gi=0\n  %1:i32 = h_ldctx r3 hr=r4\n  %2:f64 = h_ldctx f2.0 gi=0 hr=d16\n  %3:f32 = a32_ffcvd %2 gi=0 hr=s0\n  %4:f64 = a32_ffcvs %3 gi=0 hr=d17\n"
	                         "  %5:f64 = h_stctx f3.0, %4 gi=0\n  %6:f64 = h_stctx f3.1, %4 gi=0\n  %14 = h_br b2\n"
	                         "b2 @80004004 succ=b2,b3 g=1+1\n  %7:i32 = h_phi [%1, %9] hr=r4\n  %8 = a32_gblk #1 aux=0x80004004 gi=1 sm=[r3:reg:r4]\n"
	                         "  %9:i32 = a32_add %7, #1 gi=1 hr=r4\n  %15:i32 = a32_cmp %9, #0\n  %16 = a32_bcc #0, b2, b3\n"
	                         "b3 @80004008 succ=-,- g=2+1\n  %20 = a32_gchg #1 aux=0x80004008 gi=2\n  %17 = a32_fchg #0\n  %10:i32 = h_stctx r3, %9\n  %11:f64 = h_stctx f4.0, %4 gi=2\n  %19 = a32_fret _, <in r3 f3.0 f3.1 f4.0 f4.1>\n";
	CHECK(says(checked(g3, t3), ""));
	CHECK(wants(0x80004004, "d17=f3.0"));
	CHECK(says(checked(g3, t3, [](an_pt* p, u32) { for (u32 i = 0; i < p->to.n; i++) if (p->to[i].k == ANO_D) p->x[p->to[i].e].s = s_ps0(2); }), "another value than there is comes in s"));

	//r3 = [r6] , r5 = [r6] : one load , in a function w/ a test for ram . the interpreter made two : who comes in has to look
	static const char g4[] = "gi 0 @80004000 80660000 +0\ngi 1 @80004004 80A60000 +1\ngi 2 @80004008 2C030000 +0\ngi 3 @8000400C 2C050000 +0\n";
	static const char t4[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1 = h_br b1\n"
	                         "b1 @80004000 succ=b2,- g=0+2\n  %2 = a32_gchg #2 aux=0x80004000 gi=0\n  %3:i32 = h_ldctx r6 hr=r5\n  %4:i32 = a32_hptr %3 hr=r5\n  %5:i32 = a32_hld32 %4 gi=0 hr=r4\n"
	                         "  %6:i32 = h_stctx r3, %5 gi=0\n  %7:i32 = h_stctx r5, %5 gi=1\n  %8 = h_br b2\n"
	                         "b2 @80004008 succ=b2,b3 g=2+1\n  %9 = a32_gblk #1 aux=0x80004008 gi=2\n  %10:i32 = a32_cmp %5, #0\n  %11 = a32_bcc #0, b2, b3\n"
	                         "b3 @8000400C succ=b3,b4 fl=0x200 g=3+1\n  %12 = a32_gblk #1 aux=0x8000400C gi=3\n  %13:i32 = a32_cmp %5, #0\n  %14 = a32_bcc #0, b3, b4\n"
	                         "b4 @80004010 succ=-,-\n  %15 = a32_fchg #0\n  %16 = a32_fret _, <in r3 r5>\n";
	CHECK(says(checked(g4, t4), ""));
	CHECK(point(0x80004008) && !point(0x8000400C));
	CHECK(says(checked(g4, t4, [](an_pt* p, u32) { p->tst.n = 0; }), "nobody asks"));

	//[r7] = f1 , a double , r3 = the word at r6 + 4 , r5 = the one at r7 + 4 : that is half of f1 , r6's needn't be
	static const char g4b[] = "gi 0 @80004000 D8270000 +0\ngi 1 @80004004 80660004 +1\ngi 2 @80004008 80A70004 +2\n";
	static const char t4b[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1 = h_br b1\n"
	                          "b1 @80004000 succ=-,- g=0+3\n  %2 = a32_gchg #3 aux=0x80004000 gi=0\n  %3:i32 = h_ldctx r6 hr=r5\n  %4:i32 = a32_hptr %3 hr=r5\n  %5:i32 = h_ldctx r7 hr=r6\n  %6:i32 = a32_hptr %5 hr=r6\n"
	                          "  %7:i32 = a32_hld32 %4 gi=1 hr=r4\n  %8:i32 = a32_hld32 %6 gi=2 hr=r7\n  %9:i32 = h_stctx r3, %7 gi=1\n  %10:i32 = h_stctx r5, %8 gi=2\n  %11 = a32_fchg #0\n  %12 = a32_fret _, <in r3 r5>\n";
	CHECK(says(checked(g4b, t4b), ""));
	CHECK(says(turned(g4b, t4b, "r3, %7", "r3, %8"), "left w/o r3"));

	//r5 = r3 , r3 = a device's word at r6 , twice (the second a loop's copy) : r5 is what the first has read
	static const char g4c[] = "gi 0 @80004000 7C651B78 +0\ngi 1 @80004004 80660000 +1\n";
	static const char t4c[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r6 hr=r5\n  %2 = h_br b1\n"
	                          "b1 @80004000 succ=b2,- g=0+2\n  %3 = a32_gchg #2 aux=0x80004000 gi=0\n  %4:i32 = a32_fld32 %1 gi=1 hr=r4\n  %5 = h_br b2\n"
	                          "b2 @80004000 succ=-,- fl=0x1000 g=0+2\n  %6 = a32_gchg #2 aux=0x80004000 gi=0\n  %7:i32 = a32_fld32 %1 gi=1 hr=r6\n  %8:i32 = h_stctx r3, %7 gi=1\n  %9:i32 = h_stctx r5, %4 gi=1\n"
	                          "  %10 = a32_fchg #0\n  %11 = a32_fret _, <in r3 r5>\n";
	sset two = ss_none();
	ss_add(two, s_gpr(3)), ss_add(two, s_gpr(5));
	dev = 0x80004004;
	CHECK(says(checked(g4c, t4c, 0, &two), ""));
	CHECK(says(turned(g4c, t4c, "r5, %4", "r5, %7", &two), "left w/o r5"));
	dev = 0;

	//f3 = the halfword at r6 by a gqr , r5 = the same , r7 = r5 ^ r3 : one load , psq_l's
	static const char g5[] = "gi 0 @80004000 E0668000 +0\ngi 1 @80004004 A0A60000 +1\ngi 2 @80004008 7CA71A78 +2\n";
	static const char t5[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1 = h_br b1\n"
	                         "b1 @80004000 succ=-,- g=0+3\n  %2 = a32_gchg #3 aux=0x80004000 gi=0\n  %3:i32 = h_ldctx r6 gi=0 hr=r5\n  %4:i32 = h_ldctx r3 gi=2 hr=r6\n  %5:i32 = a32_fld16 %3 gi=0 hr=r4\n"
	                         "  %6:i32 = a32_eor %5, %4 gi=2 hr=r6\n  %7:i32 = h_stctx r7, %6 gi=2\n  %8:i32 = h_stctx r5, %5 gi=1\n  %9 = a32_fchg #0\n  %10 = a32_fret _, <in r5 r7>\n";
	CHECK(says(checked(g5, t5), ""));
	CHECK(says(turned(g5, t5, "a32_eor %5, %4", "a32_eor %5, %3"), "left w/o r7"));

	//r29 = r3 , r3 = 5 , r3 = 5 again : it is stored once , ahead of the copy as the way in sees them . that 5 isn't r29's
	static const char g6[] = "gi 0 @80004000 7C7D1B78 +0\ngi 1 @80004004 38600005 +1\ngi 2 @80004008 38600005 +0\ngi 3 @8000400C 38840001 +0\n";
	static const char t6[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r5\n  %2:i32 = h_ldctx r4 hr=r4\n  %3 = h_br b1\n"
	                         "b1 @80004000 succ=b2,- g=0+2\n  %4 = a32_gchg #2 aux=0x80004000 gi=0\n  %5:i32 = h_const aux=0x5 gi=1 hr=r0\n  %6:i32 = h_stctx r3, %5 gi=1\n  %7 = h_br b2\n"
	                         "b2 @80004008 succ=b3,- g=2+1\n  %8 = a32_gchg #1 aux=0x80004008 gi=2\n  %9 = h_br b3\n"
	                         "b3 @8000400C succ=b3,b4 g=3+1\n  %10:i32 = h_phi [%2, %12] hr=r4\n  %11 = a32_gblk #1 aux=0x8000400C gi=3 sm=[r4:reg:r4 r29:reg:r5]\n"
	                         "  %12:i32 = a32_add %10, #1 gi=3 hr=r4\n  %13:i32 = a32_cmp %12, #0\n  %14 = a32_bcc #0, b3, b4\n"
	                         "b4 @80004010 succ=-,-\n  %15 = a32_fchg #0\n  %16:i32 = h_stctx r4, %12\n  %17:i32 = h_stctx r29, %1\n  %18 = a32_fret _, <in r3 r4 r29>\n";
	CHECK(says(checked(g6, t6), ""));

	//r5 = r3 twice , stored once , between two loops nobody reads the first one in : who was left in the first one says nothing of r5
	static const char g6b[] = "gi 0 @80004000 7C651B78 +0\ngi 1 @80004004 38840001 +0\ngi 2 @80004008 38840001 +0\ngi 3 @8000400C 7C651B78 +0\n";
	static const char t6b[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r5\n  %2:i32 = h_ldctx r4 hr=r4\n  %3 = h_br b1\n"
	                          "b1 @80004000 succ=b2,- g=0+1\n  %4 = a32_gchg #1 aux=0x80004000 gi=0\n  %5 = h_br b2\n"
	                          "b2 @80004004 succ=b2,b3 g=1+1\n  %6:i32 = h_phi [%2, %8] hr=r4\n  %7 = a32_gblk #1 aux=0x80004004 gi=1 sm=[r4:reg:r4]\n"
	                          "  %8:i32 = a32_add %6, #1 gi=1 hr=r4\n  %9:i32 = a32_cmp %8, #0\n  %10 = a32_bcc #0, b2, b3\n"
	                          "b3 @00000000 succ=b4,-\n  %11:i32 = h_stctx r5, %1\n  %12 = h_br b4\n"
	                          "b4 @80004008 succ=b4,b5 g=2+1\n  %13:i32 = h_phi [%8, %15] hr=r4\n  %14 = a32_gblk #1 aux=0x80004008 gi=2 sm=[r4:reg:r4]\n"
	                          "  %15:i32 = a32_add %13, #1 gi=2 hr=r4\n  %16:i32 = a32_cmp %15, #0\n  %17 = a32_bcc #0, b4, b5\n"
	                          "b5 @8000400C succ=-,- g=3+1\n  %18 = a32_gchg #1 aux=0x8000400C gi=3\n  %19 = a32_fchg #0\n  %20:i32 = h_stctx r4, %15\n  %21 = a32_fret _, <in r3 r4 r5>\n";
	CHECK(says(checked(g6b, t6b), ""));
	CHECK(wants(0x80004008, "ctx.r5=r3"));
	CHECK(says(checked(g6b, t6b, [](an_pt* p, u32 n) {
		           for (u32 i = 0; i < n; i++)
			           for (u32 j = p[i].to.n; j-- > 0;)
				           if (p[i].to[j].k == ANO_C)
					           p[i].to[j] = p[i].to[--p[i].to.n];
	           }),
	           "the context's r5 is an older value"));
	//(it says it : asked for , nothing to do)
	CHECK(says(turned(g6b, t6b, "gi=1 sm=[r4:reg:r4]", "gi=1 sm=[r4:reg:r4 r5:reg:r5]"), ""));
	CHECK(!strstr(way(0x80004008), "r5=r3"));

	//over a call : what it clobbers is nobody's value , what it reads or puts back is in the context when it is left in there
	static const char g7[] = "gi 0 @80004000 48001001 +0\ngi 1 @80004004 48001001 +0\n";
	static const char t7[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %2 = h_br b1\n"
	                         "b1 @80004000 succ=b2,- g=0+1\n  %3 = a32_gchg #1 aux=0x80004000 gi=0\n  %4:i32 = h_const aux=0x80004004 gi=0 hr=r0\n  %5:i32 = h_stctx lr, %4 gi=0\n"
	                         "  %6 = a32_call <in r5 out r6 chg r7> aux=0x80005000 gi=0 sm=[r3:reg:r4]\n  %7 = h_br b2\n"
	                         "b2 @80004004 succ=-,- g=1+1\n  %8 = a32_gchg #1 aux=0x80004004 gi=1\n  %9:i32 = h_const aux=0x80004008 gi=1 hr=r0\n  %10:i32 = h_stctx lr, %9 gi=1\n"
	                         "  %11 = a32_call <in r5 out r6 chg r7> aux=0x80005000 gi=1 sm=[r3:reg:r4]\n  %12 = a32_fchg #0\n  %13 = a32_fret _, <in r3>\n";
	CHECK(says(checked(g7, t7), ""));
	CHECK(says(turned(g7, t7, "gi=1 sm=[r3:reg:r4]", "gi=1 sm=[r3:reg:r1]"), "slot 3 can't be it"));
	CHECK(says(turned(g7, t7, "gi=1 sm=[r3:reg:r4]", "gi=1 sm=[r3:reg:r4 r5:reg:r4]"), "slot 5 can't be it"));
	CHECK(says(turned(g7, t7, "gi=1 sm=[r3:reg:r4]", "gi=1 sm=[r3:reg:r4 r7:reg:r4]"), "r7 is in the map of a call that may change it"));
	//(r3 changed before it : the context has the old one)
	static const char g7b[] = "gi 0 @80004000 38630001 +0\ngi 1 @80004004 48001001 +1\n";
	static const char t7b[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %2 = h_br b1\n"
	                          "b1 @80004000 succ=-,- g=0+2\n  %3 = a32_gchg #2 aux=0x80004000 gi=0\n  %4:i32 = a32_add %1, #1 gi=0 hr=r4\n  %5:i32 = h_const aux=0x80004008 gi=1 hr=r0\n  %6:i32 = h_stctx lr, %5 gi=1\n"
	                          "  %7 = a32_call <in r5 out r6> aux=0x80005000 gi=1 sm=[r3:reg:r4]\n  %8 = a32_fchg #0\n  %9:i32 = h_stctx r3, %4\n  %10 = a32_fret _, <in r3>\n";
	CHECK(says(checked(g7b, t7b), ""));
	CHECK(says(turned(g7b, t7b, "sm=[r3:reg:r4]", "sm=[]"), "left w/o r3"));
	//r3 = r1 - 8 , given to a call : said to be nobody else's it may still be written there
	static const char g7c[] = "gi 0 @80004000 3861FFF8 +0\ngi 1 @80004004 48001001 +1\n";
	static const char t7c[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r1 hr=r4\n  %2 = h_br b1\n"
	                          "b1 @80004000 succ=-,- g=0+2\n  %3 = a32_gchg #2 aux=0x80004000 gi=0\n  %4:i32 = a32_add %1, #-8 gi=0 hr=r5\n  %5:i32 = h_stctx r3, %4 gi=0\n"
	                          "  %6:i32 = h_const aux=0x80004008 gi=1 hr=r0\n  %7:i32 = h_stctx lr, %6 gi=1\n  %8 = a32_call <in r3 out r6> aux=0x80005000 gi=1\n  %9 = a32_fchg #0\n  %10 = a32_fret _, <in r3>\n";
	sset r3 = ss_none();
	ss_add(r3, s_gpr(3));
	CHECK(says(checked(g7c, t7c, 0, &r3), ""));
	hid = AA_STACK_PRIVATE;
	CHECK(says(checked(g7c, t7c, 0, &r3), "r3 is an address in the frame"));
	CHECK(says(turned(g7c, t7c, "<in r3 out r6>", "<in out r6>", &r3), ""));
	hid = 0;

	//cr1 = r3 < > 7 waits in the map
	static const char g8[] = "gi 0 @80004000 2C830007 +0\ngi 1 @80004004 38840001 +0\n";
	static const char t8[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %2:i32 = h_ldctx r4 hr=r5\n  %3 = h_br b1\n"
	                         "b1 @80004000 succ=b2,- g=0+1\n  %4 = a32_gchg #1 aux=0x80004000 gi=0\n  %5 = h_br b2\n"
	                         "b2 @80004004 succ=b2,b3 g=1+1\n  %6:i32 = h_phi [%2, %8] hr=r5\n  %7 = a32_gblk #1 aux=0x80004004 gi=1 sm=[r4:reg:r5 cr1:cmps:r4/255:0x7]\n"
	                         "  %8:i32 = a32_add %6, #1 gi=1 hr=r5\n  %9:i32 = a32_cmp %8, #0\n  %10 = a32_bcc #0, b2, b3\n"
	                         "b3 @80004008 succ=-,-\n  %11 = a32_fchg #0\n  %12:i32 = h_stctx r4, %8\n  %13:i1 = h_ldctx so hr=r0\n  %14:i32 = a32_cmp %1, #7\n  %15:i32 = a32_crf #2 hr=r1\n"
	                         "  %16:i32 = a32_orr %15, %13 aux=0x18 hr=r1\n  %17:i32 = h_stctx cr1, %16\n  %18 = a32_fret _, <in r4 cr1>\n";
	CHECK(says(checked(g8, t8), ""));
	CHECK(says(turned(g8, t8, "cr1:cmps:", "cr1:cmpu:"), "can't be it"));
	CHECK(says(turned(g8, t8, "r4/255:0x7", "r4/255:0x8"), "can't be it"));
	CHECK(says(turned(g8, t8, "cr1:cmps:r4", "cr1:cmps:r5"), "can't be it"));

	//the pipe's position is the one its rows go by
	static const char g9[] = "gi 0 @80004000 38630001 +0\n";
	static const char t9[] = "b0 @00000000 succ=b1,-\n  %0 = a32_prol\n  %1:i32 = h_ldctx r3 hr=r4\n  %2:i32 = a32_gpos hr=r5\n  %3 = h_br b1\n"
	                         "b1 @80004000 succ=b1,b2 g=0+1\n  %4:i32 = h_phi [%1, %6] hr=r4\n  %5 = a32_gblk #1 aux=0x80004000 gi=0 sm=[gp:reg:r5 r3:reg:r4]\n"
	                         "  %6:i32 = a32_add %4, #1 gi=0 hr=r4\n  %7:i32 = a32_cmp %6, #0\n  %8 = a32_bcc #0, b1, b2\n"
	                         "b2 @80004004 succ=-,-\n  %9 = a32_gpdone %2\n  %10 = a32_fchg #0\n  %11:i32 = h_stctx r3, %6\n  %12 = a32_fret _, <in r3>\n";
	CHECK(says(checked(g9, t9), ""));
	CHECK(says(turned(g9, t9, "gp:reg:r5", "gp:reg:r6"), "can't be it"));
	CHECK(says(turned(g9, t9, "a32_gpdone %2", "a32_gpdone %6"), "another position of the pipe"));

	//who called has r8 in the context , the summary says it stays . the one it goes on in says nothing of r7
	sset live = ss_none();
	ss_add(live, s_gpr(3)), ss_add(live, s_gpr(7)), ss_add(live, s_gpr(8));
	static const char ga[] = "gi 0 @80004000 38630001 +0\n";
	static const char ta[] = "b0 @80004000 succ=-,- g=0+1\n  %0 = a32_prol\n  %1 = a32_gchg #1 aux=0x80004000 gi=0\n  %2:i32 = h_ldctx r3 hr=r4\n  %3:i32 = a32_add %2, #1 gi=0 hr=r4\n"
	                         "  %4:i32 = h_stctx r3, %3 gi=0\n  %5 = a32_fchg #0\n  %6 = a32_fret _, <in r3>\n";
	CHECK(says(checked(ga, ta, 0, &live), ""));
	CHECK(says(turned(ga, ta, "  %5 = a32_fchg", "  %7:i32 = h_stctx r8, %3\n  %5 = a32_fchg", &live), "goes back w/ r8 changed"));
	static const char gb[] = "gi 0 @80004000 38E70001 +0\ngi 1 @80004004 48000FFC +1\n";
	static const char tb[] = "b0 @80004000 succ=-,- g=0+2\n  %0 = a32_prol\n  %1 = a32_gchg #2 aux=0x80004000 gi=0\n  %2:i32 = h_ldctx r7 hr=r4\n  %3:i32 = a32_add %2, #1 gi=0 hr=r4\n"
	                         "  %4:i32 = h_stctx r7, %3 gi=0\n  %5 = a32_tail <in r4 out r3> aux=0x80005000 gi=1\n";
	CHECK(says(checked(gb, tb, 0, &live), ""));
	CHECK(says(turned(gb, tb, "  %4:i32 = h_stctx r7, %3 gi=0\n", "", &live), "left w/o r7"));
	for (u32 i = 0; i < pts.n; i++)
		an_pt_free(pts[i]);
	av_free(pts);
}

#if NGC_JIT_A32
//---- frames in frames ---- both functions keep what the other one doesn't know of in the same host registers , the context has
//none of it until they are left : at the n-th look at the time , for each n
//r31 : times round the outer loop , f20 its sign ; r29 , f21 : the inner one's , four for each . an insn a round
static const char t_outer[] =
"rgn @80004000 mtag=0x%X props=0xA\n"
"gi 0 @80004000 3BFF0001 +0\n"
"b0 @00000000 succ=b1,-\n  %%0 = br b1\n"
"b1 @80004000 succ=b2,b1 g=0+1\n  %%1:i32 = ld_slot r31\n  %%2:f64 = ld_slot f20.0\n  %%3 = gblk aux=0x80004000 gi=0 vm=[r31:val:%%1 f20.0:val:%%2]\n"
"  %%4:i32 = add %%1, #1\n  %%5:i32 = st_slot r31, %%4\n  %%6:f64 = fneg_b %%2\n  %%7:f64 = st_slot f20.0, %%6\n"
"  %%8 = call <in r29 f21.0 out r29 f21.0> aux=0x80005000 gi=0\n"
"  %%20:f64 = ld_slot f20.0\n  %%21:f64 = fneg_b %%20\n  %%22:f64 = st_slot f20.0, %%21\n  %%23:f64 = ld_slot f20.0\n  %%24:f64 = fneg_b %%23\n  %%25:f64 = st_slot f20.0, %%24\n"
"  %%9:i32 = ld_slot r31\n  %%10:i1 = cmpeq %%9, #6\n  %%11 = cbr %%10, b2, b1\n"
"b2 @80004010 succ=-,-\n  %%12 = ret _, <in r29 r31 f20.0 f21.0>\n";
static const char t_inner[] =
"rgn @80005000 mtag=0x%X props=0xA\n"
"gi 0 @80005000 3BBD0001 +0\n"
"b0 @00000000 succ=b1,-\n  %%0 = br b1\n"
"b1 @80005000 succ=b2,b1 g=0+1\n  %%1:i32 = ld_slot r29\n  %%2:f64 = ld_slot f21.0\n  %%3 = gblk aux=0x80005000 gi=0 vm=[r29:val:%%1 f21.0:val:%%2]\n"
"  %%4:i32 = add %%1, #1\n  %%5:i32 = st_slot r29, %%4\n  %%6:f64 = fneg_b %%2\n  %%7:f64 = st_slot f21.0, %%6\n"
"  %%8 = call <in out> aux=0x80006000 gi=0\n"
"  %%20:f64 = ld_slot f21.0\n  %%21:f64 = fneg_b %%20\n  %%22:f64 = st_slot f21.0, %%21\n  %%23:f64 = ld_slot f21.0\n  %%24:f64 = fneg_b %%23\n  %%25:f64 = st_slot f21.0, %%24\n"
"  %%9:i32 = ld_slot r29\n  %%10:i32 = and %%9, #3\n  %%11:i1 = cmpeq %%10, #0\n  %%12 = cbr %%11, b2, b1\n"
"b2 @80005010 succ=-,-\n  %%13 = ret _, <in r29 f21.0>\n";
static const char t_leaf[] =
"rgn @80006000 mtag=0x%X props=0xA\nb0 @80006000 succ=-,-\n  %%0 = ret _, <in>\n";
static u32 looks, stop;
static bool look()
{
	gc_ctx()->snext = gc_ctx()->scyc;
	return ++looks == stop;
}
static void t_nested()
{
	gc_context* c = gc_ctx();
	void* const p = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(p != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)p, 1 << 16, (u64)(uintptr_t)p);
	ar = nir_arena_new();
	bool ok = true;
	static const char* const t[] = { t_outer, t_inner, t_leaf };
	u32 same = ~0u, d8 = 1;
	for (u32 i = 0; i < 3 && ok; i++)
	{
		nfn f;
		nfn_init(f, ar);
		snprintf(txt, sizeof(txt), t[i], c->mtag);
		ok = nir_parse(f, txt, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0);
		//(its guest insns aren't what it does)
		jit_debug.validate = false;
		ok = ok && an_add(m, f, 0);
		jit_debug.validate = true;
		same &= i < 2 ? f.fr.g & 0x3F0 : ~0u;
		d8 &= i < 2 ? f.fr.nd : 1;
	}
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	CHECK(same && d8);
	ok = ok && an_link(m, 0x80004000, 0x3000);
	CHECK(ok);
	__builtin___clear_cache((char*)p, (char*)p + m.c.len);
	bool (*const t0)() = an_time;
	an_time = look;
	const u64 y0 = c->scyc;
	const u32 lr0 = c->spr_lr;
	u32 bad = 0, n = 0;
	for (bool end = false; ok && !end && n < 200; n++)
	{
		c->pc = 0x80004000;
		c->spr_lr = 0x80001234;
		c->gpr[29] = c->gpr[31] = 0;
		c->fpr[20].ps0 = 3.0;
		c->fpr[21].ps0 = 5.0;
		c->snext = c->scyc = y0;
		looks = 0;
		stop = n + 1;
		ok = an_run(m);
		end = looks < stop;
		const u32 o = c->gpr[31], in = c->gpr[29];
		const bool good = o + in == (u32)(c->scyc - y0) && c->fpr[20].ps0 == (o & 1 ? -3.0 : 3.0) && c->fpr[21].ps0 == (in & 1 ? -5.0 : 5.0) && (o == (in + 3) / 4 || (o == in / 4 + 1 && !(in & 3)));
		bad += !good || (end && (o != 6 || in != 24 || c->pc != 0x80001234));
		if (!good && bad == 1)
			printf("  left at %08X , look %u : r31 %u r29 %u , f20 %g f21 %g , cycle %u\n", c->pc, n + 1, o, in, c->fpr[20].ps0, c->fpr[21].ps0, (u32)(c->scyc - y0));
	}
	CHECK(ok && !bad && n > 30 && n < 200);
	printf("  aot_frame : frames in frames , left at each of %u looks , %u bad\n", n, bad);
	an_time = t0;
	c->scyc = y0;
	c->spr_lr = lr0;
	an_free(m);
	nir_arena_free(ar);
	munmap(p, 1 << 16);
}
//slots vldr doesn't reach (past 1020 bytes) : left in the loop f20 r29 are what is in them , f21's and r30's
static const char t_far[] =
"rgn @80004000 mtag=0x%X props=0xD80 host=a32 nspill=202\nframe saves=r4,lr slots=202 ret=paired\ngi 0 @80004000 3BFF0001 +0\n"
"b0 @00000000 succ=b1,-\n  %%0 = a32_prol\n  %%1:i32 = h_ldctx r31 hr=r4\n  %%2:f64 = h_ldctx f21.0 hr=d16\n  %%3:f64 = h_spill #200, %%2\n"
"  %%4:i32 = h_ldctx r30 hr=r3\n  %%5:i32 = h_spill #201, %%4\n  %%6 = h_br b1\n"
"b1 @80004000 succ=b1,b2 g=0+1\n  %%7 = a32_gblk #1 aux=0x80004000 gi=0 sm=[r29:spill:201 r31:reg:r4 f20.0:spill:200]\n"
"  %%8:i32 = a32_cmp %%1, #0\n  %%9 = a32_bcc #1, b1, b2\n"
"b2 @80004010 succ=-,-\n  %%10 = a32_fchg #0\n  %%11 = a32_fret _, <in r31>\n";
static void t_farslots()
{
	gc_context* c = gc_ctx();
	void* const p = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(p != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)p, 1 << 16, (u64)(uintptr_t)p);
	ar = nir_arena_new();
	nfn f;
	nfn_init(f, ar);
	snprintf(txt, sizeof(txt), t_far, c->mtag);
	bool ok = nir_parse(f, txt, err, sizeof(err));
	if (ok)
		cfg_build(f);
	//(as above)
	jit_debug.validate = false;
	ok = ok && an_add(m, f, 0) && an_link(m, 0x80004000, 0x3000);
	jit_debug.validate = true;
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	__builtin___clear_cache((char*)p, (char*)p + m.c.len);
	bool (*const t0)() = an_time;
	an_time = look;
	c->pc = 0x80004000;
	c->spr_lr = 0x80001234;
	c->gpr[29] = 1;
	c->gpr[30] = 77;
	c->gpr[31] = 5;
	c->fpr[20].ps0 = 3.0;
	c->fpr[21].ps0 = 5.0;
	c->snext = c->scyc;
	looks = 0;
	stop = 3;
	CHECK(ok && an_run(m) && looks == 3 && c->pc == 0x80004000);
	CHECK(c->gpr[29] == 77 && c->gpr[31] == 5 && c->fpr[20].ps0 == 5.0);
	an_time = t0;
	an_free(m);
	nir_arena_free(ar);
	munmap(p, 1 << 16);
}
//---- variants ---- called w/ everything in the context (twice) , w/ its own convention , w/ another one , and a variant that isn't there :
//the generic one is . the variant's body takes its arguments in registers , nothing but a stub made for the call brings them
static const char v_main[] =
"rgn @80004000 mtag=0x%X props=0xA\nb0 @80004000 succ=-,-\n  %%0:i32 = const aux=0x100\n  %%1:i32 = st_slot r3, %%0\n  %%2:f64 = ld_slot f2.0\n  %%3:f64 = st_slot f1.0, %%2\n"
"  %%10 = call <in r3 f1.0 out r3 r5 f3.0 var=1> aux=0x80005000\n  %%11:i32 = ld_slot r3\n  %%12:i32 = st_slot r6, %%11\n  %%13:f64 = ld_slot f3.0\n  %%14:f64 = st_slot f4.0, %%13\n"
"  %%20 = call <in r3 f1.0 out r3 r5 f3.0 var=1> aux=0x80005000\n  %%21:i32 = ld_slot r3\n  %%22:i32 = st_slot r7, %%21\n"
"  %%30:i32 = cv_put r3, %%21 pl=r0\n  %%31:f64 = cv_put f1.0, %%2 pl=d3\n  %%32 = call <in r3 f1.0 out r3 r5 f3.0 var=1> aux=0x80005000\n  %%33:i32 = cv_get r3 pl=r1\n  %%34:i32 = st_slot r8, %%33\n"
"  %%40:i32 = cv_put r3, %%33 pl=r2\n  %%42 = call <in r3 f1.0 out r3 r5 f3.0 var=1> aux=0x80005000\n  %%43:i32 = ld_slot r3\n  %%44:i32 = st_slot r9, %%43\n"
"  %%50 = call <in r3 f1.0 out r3 r5 f3.0 var=2> aux=0x80005000\n  %%60 = ret _, <in r3 r5-r9 f3.0 f4.0>\n";
static const char v_gen[] =
"rgn @80005000 mtag=0x%X props=0xA\nb0 @80005000 succ=-,-\n  %%0:i32 = ld_slot r3\n  %%1:i32 = add %%0, #4096\n  %%2:i32 = st_slot r3, %%1\n  %%3 = ret _, <in r3 r5 f3.0>\n";
static const char v_var[] =
"rgn @80005000 mtag=0x%X props=0xA\nconv in: r3=r0 f1.0=d3 out: r3=r1\nb0 @80005000 succ=-,-\n  %%0:i32 = cv_get r3 pl=r0\n  %%1:f64 = cv_get f1.0 pl=d3\n"
"  %%2:i32 = st_slot r5, %%0\n  %%3:f64 = fneg_b %%1\n  %%4:f64 = st_slot f3.0, %%3\n  %%5:i32 = add %%0, #1\n  %%6:i32 = cv_put r3, %%5 pl=r1\n  %%7 = ret _, <in r5 f3.0>\n";
static void t_variant()
{
	gc_context* c = gc_ctx();
	void* const p = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(p != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)p, 1 << 16, (u64)(uintptr_t)p);
	ar = nir_arena_new();
	bool ok = true;
	static const char* const t[] = { v_main, v_gen, v_var };
	for (u32 i = 0; i < 3 && ok; i++)
	{
		nfn f;
		nfn_init(f, ar);
		snprintf(txt, sizeof(txt), t[i], c->mtag);
		ok = nir_parse(f, txt, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0);
		//(as above)
		jit_debug.validate = false;
		ok = ok && an_add(m, f, i == 2);
		jit_debug.validate = true;
	}
	ok = ok && an_link(m, 0x80004000, 0x3000);
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	__builtin___clear_cache((char*)p, (char*)p + m.c.len);
	const u64 y0 = c->scyc, s0 = c->snext;
	const u32 lr0 = c->spr_lr;
	c->pc = 0x80004000;
	c->spr_lr = 0x80001234;
	c->snext = y0 + 100000;
	c->fpr[1].ps0 = c->fpr[3].ps0 = 77.0;
	c->fpr[2].ps0 = 2.5;
	CHECK(ok && an_run(m) && c->pc == 0x80001234);
	CHECK(c->gpr[6] == 0x101 && c->gpr[7] == 0x102 && c->gpr[8] == 0x103 && c->gpr[9] == 0x104 && c->gpr[3] == 0x1104 && c->gpr[5] == 0x103);
	CHECK(c->fpr[4].ps0 == -2.5 && c->fpr[3].ps0 == -2.5);
	//(one stub for both of the first two , one for the other convention)
	CHECK(m.nthunk == 2);
	c->scyc = y0;
	c->snext = s0;
	c->spr_lr = lr0;
	an_free(m);
	nir_arena_free(ar);
	munmap(p, 1 << 16);
}
#endif

static int t_random()
{
	int bads = 0;
	af_init();
	af_low(true);
	const char *en = getenv("NGC_FR_N"), *eb = getenv("NGC_FR_BASE"), *ek = getenv("NGC_FR_KIND"), *ew = getenv("NGC_FR_WAY"), *es = getenv("NGC_FR_SALT");
	const u32 salt = es ? (u32)atoi(es) : 0;
	const u32 n = en ? (u32)atoi(en) : 40, from = eb ? (u32)atoi(eb) : 0;
	static const char* const kn[] = { "int", "fp exact", "fp fast", "pipe", "int hle", "fp exact hle", "fp fast hle", "pipe hle" };
	static const u32 ways[] = { AW_LR, AW_SUMS, AW_SUMS | AW_LR, AW_SUMS | AW_HOLES, AW_SUMS | AW_LR | AW_HOLES };
	for (u32 k = 0; k < 8; k++)
	{
		//(k & 3 , AF_HLE)
		if (ek && k != (u32)atoi(ek))
			continue;
		memset(&af_st, 0, sizeof(af_st));
		memset(&an_st, 0, sizeof(an_st));
		memset(&lt_n, 0, sizeof(lt_n));
		memset(cb_n, 0, sizeof(cb_n));
		memset(id_n, 0, sizeof(id_n));
		sh_n.hkey = sh_n.hdown = ea_n = 0;
		u32 bad = 0, runs = 0, lp = 0, wp = 0;//.. : programs that leave f32s , w/ singles that are words
		const u64 w1 = aot_words;
		//(some that went wrong once : a way in behind an exit that kept the lr for itself , a caller's compare w/ the so its callee made ,
		//one whose functions are entered w/ guest saves to read , few are . fp fast : a way in behind a call where a branch goes too , its
		//block joined to the one before . fp exact : an lr that is only told stored for nobody . fp
		//fast hle : a way in that finds its lr by an r1 nobody has stored . and what an_enter_valid refused though
		//nothing was wrong : x & x by two loads , an lhaux , x / x , 1.0 by 1.0 , a loop w/ a product , one it went around too often in ,
		//ps_sum0's halves , the memory behind a pipe's function we do ourselves . pipe hle , the last : told its lr by the dispatcher , it
		//goes on in another that is told and left there . then two psq_l of the same , ps_sum1 done twice in a loop ; one w/ a compare
		//of a constant in a map (alloc , mapk) , and two names of one register in a sum ; crorc of a bit w/ itself ; a
		//prologue in front of a table , a load of what the callee reads too ahead of a tail call . pipe , the last : a way in w/ xer's so by its ov , two bits of one nego . int , 1000001 : a cr
		//word three ways bring . fp exact , 890003 : left w/ an argument the way in had left out . fp fast , 830024 : two bits next to
		//each other of one word taken for one . int , 1030017 : orc of a register w/ itself . fp fast hle , 1100004 :
		//a word by one pointer behind a double by another . int , 1105010 : a cr field two ways bring w/ another so than theirs . fp
		//fast hle , 1105006 : ps_sum1's sum of two pairs done twice . pipe hle , 1210007 : our sqrt had the name of f1.1 ; 52040 :
		//a mask gone by bits known of a value from before ways met . then
		//reads that weren't any : behind the other way of cr1.eq's branch , the nops of saves that went , a call at the end of where it goes .
		//pipe 25 is among the first 40 : af_sums didn't say that a callee was told where in the frame to write)
		static const struct
		{
			u32 k, i;
			const char* np;//the passes left out (what is drawn on ARM is another set , its runs draw too)
		} again[] = { { 0, 11035 }, { 0, 11059 }, { 0, 40074 }, { 0, 1000001 }, { 0, 1030017 }, { 2, 70011 }, { 2, 500020 }, { 2, 500090 }, { 2, 600087 }, { 1, 500180 }, { 3, 500115 }, { 4, 500141 }, { 4, 500187 }, { 4, 500080, "0x15870CDC" }, { 6, 500163, "0x3DF20C47" }, { 1, 43 }, { 2, 653027 }, { 2, 770010, "0xF447F123" }, { 4, 653011 }, { 7, 634003 }, { 7, 610021 }, { 2, 800043 }, { 6, 800059 }, { 5, 800040 }, { 7, 2504 }, { 0, 910106, "0x247A17E5" }, { 1, 910028 }, { 3, 7008 }, { 2, 901003 }, { 2, 903016 }, { 3, 905004 }, { 1, 907003 }, { 6, 911011 }, { 6, 907024 }, { 6, 907029 }, { 5, 940032, "0x8D44A551" }, { 7, 911047 }, { 0, 907034 }, { 2, 940077, "0x1C9E3113" }, { 3, 920031 }, { 1, 925013 }, { 6, 920018 }, { 7, 952036 }, { 7, 921023 }, { 4, 926019 }, { 2, 920032 }, { 7, 952098 }, { 2, 921066 }, { 2, 930026 }, { 2, 955014 }, { 2, 970001 }, { 1, 890003 }, { 2, 830024, "0x800" }, { 6, 1100004 }, { 0, 1105010 }, { 6, 1105006 }, { 7, 1210007 }, { 7, 1210045 }, { 0, 36 }, { 2, 139 }, { 4, 103 }, { 7, 29 }, { 1, 7133 }, { 2, 3036 }, { 6, 3023 }, { 7, 52040 }, { 2, 88031 } };
		u32 ag[24], na = 0;
		const char* np[24];
		for (const auto& q : again)
			if (q.k == k && !en && !eb)
				np[na] = q.np, ag[na++] = q.i;
		for (u32 y = 1; y <= n + na; y++)
		{
			const u32 i = y <= n ? from + y : ag[y - n - 1];
			const u32 l0 = lt_n.st;
			const u64 w0 = aot_words;
			af_prog a;
			gc_ctx()->fpscr = 0;
			gc_ctx()->msr |= 0x2000;
			fz_state();
			gc_ctx()->fpscr = 0;
			mtag_update();
			//(two of three w/ exceptions and msr)
			af_exc(i % 3 != 0);
			const u32 far = i % 4 == 2 ? 1 + (i >> 2 & 1) : 0;//(returns to other places too , past the caller)
			af_far(far);
			af_leaf(y <= n && i / 3 % 2 == 0);
			af_gen(a, k, i);
			af_leaf(false);
			af_sums(a);
			for (u32 q = 0; q < 2; q++)
			{
				const char* const l = y > n ? np[y - n - 1] : 0;
				if (q && l)
					setenv("NGC_AF_NOPASS", l, 1);
				af_gst = y <= n && i % 4 == 3;
				if (q)
					af_own(a, AA_DEFAULT | AA_PS1_SINGLE);
				af_gst = false;
				if (q && l)
					unsetenv("NGC_AF_NOPASS");
				for (u32 j = 0; j < sizeof(ways) / sizeof(ways[0]); j++)
				{
					if ((far && !(ways[j] & AW_LR)) || (far > 1 && (ways[j] & AW_SUMS)) || (!q && a.wild && (ways[j] & AW_SUMS)) || (q && !(ways[j] & AW_SUMS)) || (ew && ways[j] != strtoul(ew, 0, 0)))
						continue;
					//(a big one takes minutes to check : one way , but for who asks for more)
					if (!(i % 20) && !en && !ew && !(q && ways[j] == (AW_SUMS | AW_LR)))
						continue;
					//(the same run w/ NGC_FR_WAY)
					af_seed((i + 1000 * salt) * 64 + 8 * q + j);
					const u32 r = af_run(a, ways[j] | AW_FINAL | AW_NATIVE, bad < 6);
					runs++;
					if (r && bad++ < 6)
						printf("  aot_frame : program %u (%s) , way %X , summaries %s , nopass %llX\n", i, kn[k], ways[j], q ? "own" : "sums", (unsigned long long)a.c.nopass);
				}
			}
			lp += lt_n.st != l0;
			wp += aot_words != w0;
			af_free(a);
			af_exc(false);
			af_far(0);
		}
		const af_stat& s = af_st;
		printf("  aot_frame %s : %u programs , %u runs , %u bad ; %llu insns , entered %llu (%llu in the middle) , %llu blocks between , time %llu , left %llu , %llu frames , %llu slots , %llu to no code , %llu twice ; %llu by their fp , %llu too big\n", kn[k], n, runs, bad, (unsigned long long)s.insns, (unsigned long long)s.nat, (unsigned long long)s.res, (unsigned long long)s.blks, (unsigned long long)s.looks, (unsigned long long)an_st.exits, (unsigned long long)an_st.frames, (unsigned long long)an_st.slots, (unsigned long long)an_st.nocode, (unsigned long long)an_st.twice, (unsigned long long)s.fpd, (unsigned long long)s.big);
		printf("  aot_frame %s : calls that may go anywhere %llu , lean copies %llu , standard entries w/ junk %llu , access lines %llu , calls inlined %llu\n", kn[k], (unsigned long long)s.open, (unsigned long long)s.lean, (unsigned long long)s.junk, (unsigned long long)s.lines, (unsigned long long)s.inl);
		printf("  aot_frame %s : guest saves the host's : %llu in %llu functions of %llu programs , %llu w/o an lr but for that ; %llu written on the way out\n", kn[k], (unsigned long long)s.hss, (unsigned long long)s.hsf, (unsigned long long)s.hsp, (unsigned long long)s.hsl, (unsigned long long)an_st.saves);
		printf("  aot_frame %s : %u words copied into the pipe at once , %u shifts folded , %u compares w/ 0 gone , %u bits , %u fields , %u guest registers only a pointer's , %u pointers down , %u stores earlier\n", kn[k], cb_n[0], cb_n[1], cb_n[2], id_n[0], id_n[1], sh_n.hkey, sh_n.hdown, ea_n);
		if (wp)
			printf("  aot_frame %s : %u programs w/ singles loaded as words : %llu\n", kn[k], wp, (unsigned long long)(aot_words - w1));
		if (lt_n.st)
			printf("  aot_frame %s : %u programs w/ f32s in the context : %u fprs left so (one for both lanes %u) , %u looks , %u marks taken back , %llu made f64s for C\n", kn[k], lp, lt_n.st, lt_n.both, lt_n.look, lt_n.clr, (unsigned long long)an_st.late);
		bads += bad || an_st.twice || (NGC_JIT_A32 && n >= 40 && !(s.res && s.lines && s.inl && an_st.nocode && an_st.frames > an_st.exits && an_st.saves && ea_n && cb_n[1] && cb_n[2] && id_n[0] && id_n[1] && (cb_n[0] || (k & 3) != AF_PIPE)));
	}
	//hundreds of frames w/ their saves on the way out
	u32 bad = 0;
	for (u32 i = 1; i <= (ek ? 0u : 12u); i++)
	{
		af_prog a;
		fz_state();
		mtag_update();
		af_gen(a, AF_INT, i, 300 + 50 * i);
		af_sums(a);
		af_own(a, AA_DEFAULT);
		a.c.nopass = 0;
		bad += af_run(a, AW_SUMS | AW_FINAL | AW_NATIVE, bad < 6) != 0;
		af_free(a);
	}
	if (!ek)
		printf("  aot_frame : deep recursion , %u bad , %llu guest saves waited at once\n", bad, (unsigned long long)an_st.deep);
	bads += bad || (NGC_JIT_A32 && !ek && an_st.deep < 4096);
	af_low(false);
	af_term();
	return bads;
}

static int t_aot_frame()
{
	fails = 0;
	const gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	jit_board = true;
	rt_fm_on = 1;
	jit_debug_env();
	jit_debug.validate = true;
	aot_cur = aot_curt();//(the ones by hand are no program's)
	t_maps();
	t_text();
	t_points();
	jit_fp_fast = true;//(a single is in both lanes)
	t_checked();
	jit_fp_fast = fast0;
#if NGC_JIT_A32
	jit_fp_fast = true;//(fprs in registers)
	t_nested();
	t_farslots();
	t_variant();
	jit_fp_fast = fast0;
#endif
	fails += t_random();
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
	return fails;
}
UNIT_TEST(aot_frame, t_aot_frame);
#endif
