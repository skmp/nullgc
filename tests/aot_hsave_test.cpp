//guest saves that are the host's (gc/aot/aot_hsave.h) : which ones , their text and the validators' rules , each broken once ; on
//arm : frames in frames left at every look at the time , registers and the guest's stack as the interpreter has them there .
//random programs : aot_fuzz_test.cpp , aot_frame_test.cpp , aot_a32_test.cpp
#include "unit.h"
#if NGC_AOT
#include "gc/aot/aot_hsave.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_conv.h"
#include "gc/jit/a32.h"
#include "gc/jit/passes.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"
#include "gc/jit/irint.h"
#include "gc/jit/cpu_irint.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/cpu_ops.h"
#include <sys/mman.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- the guest's code ----
#define DAB(po, d, a, b, xo) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define P_CODE 0x80004000
#define P_SP 0x80010000
#define P_STOP 0x80003F00
#define STK 0x400
static u32 pc_, inner_, leaf_, outer_, mid_, sure_;//(sure_ : inner's call of leaf)
static void w(u32 x)
{
	g_w32(pc_ & 0x01FFFFFF, x);
	pc_ += 4;
}
static void bl(u32 to)
{
	w(0x48000001 | ((to - pc_) & 0x03FFFFFC));
}
static void back(u32 to)//bne
{
	w(0x40820000 | ((to - pc_) & 0xFFFC));
}
enum
{
	BR_LOCAL = 1,//the frame's address is a store's
	BR_ONCE = 2,//r31 is loaded where it wasn't stored
	BR_RUDE = 8,//inner's r31 is made by one that doesn't save it
	BR_LR = 16,//outer takes the lr mid returned by
	BR_GROW = 32,//mid's frame grows by a register (alloca) , r1 is made from r31 behind the call : nobody reads inner's
	BR_ANY = 64,//.. by who knows how much
	BR_NOP = 256,//nops while r0 has mid's lr
	BR_NEVER = 512,//mid reads its lr behind a branch that is always taken
	BR_COND = 128,//inner calls leaf by a bnel that is always taken
	BR_PLACE = 4//lr's place is written once more
};
//outer : r31 r30 one by one , f31 both lanes ; mid : saves lr only ; inner : r28-r31 at once , f30 f31 , takes outer's away ; leaf :
//its own r31 , rounds of a loop
static void prog(u32 br)
{
	pc_ = P_CODE;
	outer_ = pc_;
	w(0x7C0802A6);//mflr r0
	w(DI(36, 0, 1, 4));
	w(DI(37, 1, 1, -64));//stwu
	const u32 skip = pc_;
	if (br & BR_ONCE)
		w(0);
	w(DI(36, 31, 1, 60));
	if (br & BR_ONCE)
		g_w32(skip & 0x01FFFFFF, 0x41820000 | (pc_ - skip));//beq
	w(DI(36, 30, 1, 56));
	w(DI(54, 31, 1, 40));//stfd
	w(DI(60, 31, 1, 48));//psq_st
	if (br & BR_LOCAL)
	{
		w(DI(14, 9, 1, 8));
		w(DAB(31, 3, 9, 4, 151));//stwx r3 , r9 , r4
	}
	if (br & BR_PLACE)
		w(DI(36, 3, 1, 68));
	w(DI(14, 31, 0, 3));
	w(DI(14, 30, 3, 0));
	w(0x13E00890);//ps_mr f31 , f1
	const u32 l = pc_;
	w(DI(14, 3, 30, 1));
	const u32 c0 = pc_;
	w(0);
	if (br & BR_LR)
		w(0x7C6802A6);//mflr r3
	w(DI(14, 30, 3, 5));
	w(0x13FF082A);//ps_add f31 , f31 , f1
	w(DI(13, 31, 31, -1));//addic.
	back(l);
	w(DI(14, 3, 30, 0));
	w(0x1020F890);//ps_mr f1 , f31
	w(DI(32, 0, 1, 68));
	w(DI(56, 31, 1, 48));
	w(DI(50, 31, 1, 40));
	w(DI(32, 31, 1, 60));
	w(DI(32, 30, 1, 56));
	w(DI(14, 1, 1, 64));
	w(0x7C0803A6);
	w(0x4E800020);
	mid_ = pc_;
	const bool grow = br & BR_GROW;
	const u32 sz = grow ? 32 : 16;
	w(0x7C0802A6);
	w(DI(37, 1, 1, 0 - sz));
	w(DI(36, 0, 1, sz + 4));
	if (br & BR_NOP)
		w(0x60000000);
	if (br & BR_NEVER)
	{
		w(0x4CC63182);//crclr 6
		w(0x40860008);//bne cr1 , +8
		w(DAB(31, 3, 3, 0, 266));
	}
	if (grow)
	{
		w(DI(36, 31, 1, 28));
		w(DAB(31, 1, 31, 1, 444));//mr r31 , r1
		w(DI(14, 12, 0, -64));
		if (br & BR_ANY)
		{
			w(DAB(21, 1, 12, 1, 0) | 25 << 6 | 25 << 1);//rlwinm r12 , r1 , 1 , 25 , 25 : 64
			w(DAB(31, 12, 12, 0, 104));//neg
		}
		w(DAB(31, 1, 1, 12, 183));//stwux r1 , r1 , r12
	}
	const u32 c1 = pc_;
	w(0);
	w(DI(14, 3, 3, 2));
	if (grow)
	{
		w(DAB(31, 31, 1, 31, 444));
		w(DI(32, 31, 1, 28));
	}
	w(DI(32, 0, 1, sz + 4));
	w(DI(14, 1, 1, sz));
	w(0x7C0803A6);
	w(0x4E800020);
	inner_ = pc_;
	w(0x7C0802A6);
	w(DI(37, 1, 1, -96));
	w(DI(36, 0, 1, 100));
	w(DI(47, 28, 1, 80));//stmw r28
	for (u32 k = 0; k < 2; k++)
	{
		w(DI(54, 31 - k, 1, 64 - 8 * k));
		w(DI(60, 31 - k, 1, 48 - 8 * k));
	}
	const u32 c3 = pc_;
	w(DI(14, 31, 3, 7));
	w(DI(14, 28, 0, 2));
	w(0xEFE1082A);//fadds f31 , f1 , f1
	w(0xEFDF082A);//fadds f30 , f31 , f1
	const u32 m = pc_;
	w(DI(14, 3, 31, 0));
	if (br & BR_COND)
		w(0x4CC63182);//crclr 6
	const u32 c2 = pc_;
	w(0);
	w(DAB(31, 31, 31, 3, 266));//add
	w(0xEFFEF82A);//fadds f31 , f30 , f31
	w(DI(13, 28, 28, -1));
	back(m);
	w(DI(14, 3, 31, 0));
	for (u32 k = 0; k < 2; k++)
	{
		w(DI(56, 31 - k, 1, 48 - 8 * k));
		w(DI(50, 31 - k, 1, 64 - 8 * k));
	}
	w(DI(32, 0, 1, 100));
	w(DI(46, 28, 1, 80));//lmw
	w(DI(14, 1, 1, 96));
	w(0x7C0803A6);
	w(0x4E800020);
	leaf_ = pc_;
	w(DI(37, 1, 1, -16));
	w(DI(36, 31, 1, 12));
	w(DI(14, 31, 0, 2));
	const u32 q = pc_;
	w(DI(14, 3, 3, 1));
	w(DI(13, 31, 31, -1));
	back(q);
	w(DI(32, 31, 1, 12));
	w(DI(14, 1, 1, 16));
	w(0x4E800020);
	const u32 rude = pc_;
	w(DI(14, 31, 3, 7));
	w(DI(14, 9, 0, 2));
	const u32 e = pc_;
	w(DI(13, 9, 9, -1));
	back(e);
	w(0x4E800020);
	const u32 end = br & BR_RUDE ? pc_ : rude;
	if (br & BR_RUDE)
	{
		pc_ = c3;
		bl(rude);
	}
	pc_ = c0;
	bl(mid_);
	pc_ = c1;
	bl(inner_);
	pc_ = c2;
	if (br & BR_COND)
		w(0x40860001 | ((leaf_ - c2) & 0xFFFC));
	else
		bl(leaf_);
	sure_ = c2;
	pc_ = end;
}
//(the paired loads and stores : both lanes)
#define GQ "gqr 0 = 0\n"
struct one
{
	aot_config c;
	aot_prog p;
};
static char err[512], txt[1 << 18], txt2[1 << 18];
static nir_arena *ar, *ar2;
static void facts(one& o, const char* lines)//of what is at P_CODE
{
	aot_config_init(o.c);
	CHECK(aot_config_parse(o.c, lines, err, sizeof(err)));
	aot_prog_init(o.p, &o.c);
	aot_sect& s = av_add(o.p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	o.p.entry = P_CODE;
	o.p.mtag = gc_ctx()->mtag & ~MT_QID;
	//(who calls : by the abi)
	o.p.want = ss_none();
	ss_word(&o.p.want, "r1-r3", 5);
	ss_word(&o.p.want, "f1", 2);
	ss_word(&o.p.want, "r13-r31", 7);
	ss_word(&o.p.want, "f14-f31", 7);
	aot_find(o.p);
	aot_graph(o.p);
	aot_prove(o.p);
}
static void open(one& o, u32 br, const char* lines)
{
	prog(br);
	facts(o, lines);
}
static void shut(one& o)
{
	aot_prog_free(o.p);
	aot_config_free(o.c);
}
static u32 have(const one& o, u32 pc)
{
	return o.p.fn[aot_fn_at(o.p, pc)].nh;
}
static bool has(const one& o, u32 pc, u32 s)
{
	return aot_hs_find(o.p, aot_fn_at(o.p, pc), s) != AOT_NONE;
}

//a function that goes to a helper which restores (addi r11 , r1 , n ; b : gcc -Os) : right as it is , refused when the helper isn't
//the one its summary was made of any more
static void t_helper()
{
	pc_ = P_CODE;
	const u32 h = P_CODE + 0x40, f0 = P_CODE + 0x60, f1 = P_CODE + 0xA0, lf = P_CODE + 0xE0;
	const auto to = [](u32 a) {
		while (pc_ < a)
			w(0);
	};
	w(0x7C0802A6);
	w(DI(36, 0, 1, 4));
	w(DI(37, 1, 1, -16));
	bl(f0);
	bl(f1);
	w(DAB(31, 3, 31, 30, 266));//(who called has them , and r1)
	bl(lf + 8);
	w(DI(32, 0, 1, 20));
	w(DI(14, 1, 1, 16));
	w(0x7C0803A6);
	w(0x4E800020);
	to(h);
	w(DI(32, 30, 11, -8));
	w(DI(32, 0, 11, 4));
	w(DI(32, 31, 11, -4));
	w(0x7C0803A6);
	w(DAB(31, 11, 1, 11, 444));//mr r1 , r11
	w(0x4E800020);
	for (u32 a : { f0, f1 })
	{
		to(a);
		w(DI(37, 1, 1, -16));
		w(0x7C0802A6);
		w(DI(36, 31, 1, 12));
		w(DI(36, 30, 1, 8));
		w(DI(14, 31, 3, 7));
		w(DI(14, 30, 3, 9));
		w(0x7D4000A6);//mfmsr r10 , mtmsr r10 : r30 r31 are in the context there
		w(0x7D400124);
		w(DI(36, 0, 1, 20));
		bl(lf);
		//(new ones : not stored , the helper writes them)
		w(DAB(31, 31, 3, 31, 266));
		w(DAB(31, 30, 31, 30, 266));
		w(DAB(31, 3, 31, 30, 266));
		w(DI(14, 11, 1, 16));
		w(0x48000000 | ((h - pc_) & 0x03FFFFFC));
	}
	to(lf);
	w(DI(14, 3, 3, 1));
	w(0x4E800020);
	w(0x48000000 | ((h - pc_) & 0x03FFFFFC));//(w/o a frame)
	one o;
	char lines[64];
	snprintf(lines, sizeof(lines), GQ "fn %08X name h\n", h);//(else both have a copy)
	facts(o, lines);
	const u32 fi = aot_fn_at(o.p, f0), hi = aot_fn_at(o.p, h);
	CHECK(fi != AOT_NONE && hi != AOT_NONE && (o.p.fn[hi].fl & AFN_HELPER) && !ss_has(o.p.fn[fi].sum.out, S_GPR + 31));
	jit_debug.validate = true;
	static u8 code[1 << 16];
	const auto made = [&](const char* why) {
		an_mod m;
		an_init(m, code, sizeof(code), (u64)(uintptr_t)code);
		nfn f;
		f.ar = ar;
		const bool ok = aot_ir(f, o.p, fi, 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), aot_cur.nopass) && an_add(m, f, 0);
		const char* const is = nir_fail_msg(f);
		if (why ? ok || (!strstr(is, why) && !strstr(err, why)) : !ok)
			printf("  %s : %s | %s\n", why ? why : "right", is, err);
		an_free(m);
		return why ? !ok && (strstr(is, why) || strstr(err, why)) : ok;
	};
	CHECK(made(0));
	const auto with = [&](u32 at, u32 x, const char* why) {
		const u32 was = g_r32(at & 0x01FFFFFF);
		g_w32(at & 0x01FFFFFF, x);
		CHECK(made(why));
		g_w32(at & 0x01FFFFFF, was);
	};
	with(h + 8, DI(32, 31, 11, -8), "goes back w/ r31 changed");
	with(h, DI(32, 30, 11, -12), "goes back w/ r30 changed");
	CHECK(made(0));
	shut(o);
}
//one that calls a helper to save and another to restore (addi r11 , r1 , n ; bl) : what is only saved isn't read , who checks the
//reads knows it too
static void t_savers()
{
	pc_ = P_CODE;
	const u32 sv = P_CODE + 0x40, rs = P_CODE + 0x50, f0 = P_CODE + 0x60, lf = P_CODE + 0xC0;
	const auto to = [](u32 a) {
		while (pc_ < a)
			w(0);
	};
	w(0x7C0802A6);
	w(DI(36, 0, 1, 4));
	w(DI(37, 1, 1, -16));
	bl(f0);
	w(DI(32, 0, 1, 20));
	w(DI(14, 1, 1, 16));
	w(0x7C0803A6);
	w(0x4E800020);
	to(sv);
	w(DI(36, 30, 11, -8));
	w(DI(36, 31, 11, -4));
	w(0x4E800020);
	to(rs);
	w(DI(32, 30, 11, -8));
	w(DI(32, 31, 11, -4));
	w(0x4E800020);
	to(f0);
	w(DI(37, 1, 1, -32));
	w(0x7C0802A6);
	w(DI(36, 0, 1, 36));
	w(DI(14, 11, 1, 32));
	bl(sv);
	w(DI(14, 31, 3, 7));
	w(DI(14, 30, 3, 9));
	bl(lf);
	w(DAB(31, 3, 31, 30, 266));
	w(DI(14, 11, 1, 32));
	bl(rs);
	w(DI(32, 0, 1, 36));
	w(0x7C0803A6);
	w(DI(14, 1, 1, 32));
	w(0x4E800020);
	to(lf);
	w(DI(14, 3, 3, 1));
	w(0x4E800020);
	one o;
	facts(o, GQ "nopass inline variants\n");
	const u32 fi = aot_fn_at(o.p, f0), hi = aot_fn_at(o.p, sv);
	CHECK(fi != AOT_NONE && hi != AOT_NONE && (o.p.fn[hi].fl & AFN_HELPER) && !ss_has(o.p.fn[fi].sum.in, S_GPR + 30) && !ss_has(o.p.fn[fi].sum.in, S_GPR + 31));
	jit_debug.validate = true;
	static u8 code[1 << 16];
	const auto made = [&](const char* why) {
		an_mod m;
		an_init(m, code, sizeof(code), (u64)(uintptr_t)code);
		nfn f;
		f.ar = ar;
		const bool ok = aot_ir(f, o.p, fi, 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), aot_cur.nopass) && an_add(m, f, 0);
		const char* const is = nir_fail_msg(f);
		if (why ? ok || !strstr(is, why) : !ok)
			printf("  %s : %s | %s\n", why ? why : "right", is, err);
		an_free(m);
		return why ? !ok && strstr(is, why) : ok;
	};
	CHECK(made(0));
	//(somebody looks at where it is saved)
	u32 n = 0;
	for (u32 i = 0; i < o.p.fn[fi].fa.nv; i++)
		if (aot_save& x = o.p.sv[o.p.fn[fi].fa.v0 + i]; x.r == 30 && !(x.fl & ASV_LD) && (x.fl & ASV_PURE))
			x.fl &= (u8)~ASV_PURE, n++;
	CHECK(n == 1 && made("r30 is read , the callers aren't told"));
	shut(o);
}
static void t_which()
{
	one o;
	open(o, 0, GQ);
	//(inner's r30 : outer writes it before it reads it , it isn't saved at all)
	CHECK(have(o, outer_) == 5 && have(o, mid_) == 1 && have(o, inner_) == 8 && have(o, leaf_) == 1);
	CHECK(has(o, outer_, S_LR) && has(o, outer_, S_GPR + 31) && has(o, outer_, S_PS0 + 31) && has(o, outer_, S_PS1 + 31));
	const aot_fn &f = o.p.fn[aot_fn_at(o.p, outer_)], &m = o.p.fn[aot_fn_at(o.p, mid_)];
	//(nobody down there takes them out of the context , outer's caller doesn't see anything)
	CHECK(!ss_has(f.sum.chg, S_GPR + 31) && !ss_has(f.sum.chg, S_PS0 + 31) && !ss_has(m.sum.chg, S_GPR + 28) && ss_has(f.sum.chg, S_GPR + 3));
	CHECK(m.fl & AFN_HLR);
	//where : before the store , behind it , its own , back again
	const u32 i = aot_fn_at(o.p, leaf_);
	const aot_hpt *a = aot_hs_at(o.p, i, leaf_), *b = aot_hs_at(o.p, i, leaf_ + 8), *c = aot_hs_at(o.p, i, leaf_ + 12), *d = aot_hs_at(o.p, i, leaf_ + 28);
	CHECK(a && b && c && d);
	CHECK(!a->own && !a->open && a->sp == 0 && a->at);
	CHECK(!b->own && b->open == 1 && b->sp == 16);
	CHECK(c->own == 1 && c->open == 1);
	CHECK(!d->own && d->sp == 16);
	shut(o);
	//(each on its own)
	open(o, 0, GQ "nopass hsaves");
	CHECK(!o.p.hs.n && !have(o, outer_) && ss_has(o.p.fn[aot_fn_at(o.p, outer_)].sum.chg, S_GPR + 31));
	shut(o);
	open(o, BR_LOCAL, GQ);
	CHECK(!have(o, outer_) && have(o, inner_) == 8);
	shut(o);
	open(o, BR_LOCAL, GQ "assume local_bounds");
	CHECK(have(o, outer_) == 5 && (o.p.hs[o.p.fn[aot_fn_at(o.p, outer_)].h0].assumed & AA_LOCAL_BOUNDS));
	shut(o);
	open(o, BR_ONCE, GQ);
	CHECK(!has(o, outer_, S_GPR + 31) && has(o, outer_, S_GPR + 30));
	shut(o);
	//(its callers have to give r31 to the context)
	open(o, BR_RUDE, GQ);
	CHECK(has(o, inner_, S_GPR + 31) && ss_has(o.p.fn[aot_fn_at(o.p, inner_)].sum.chg, S_GPR + 31) && !ss_has(o.p.fn[aot_fn_at(o.p, outer_)].sum.chg, S_GPR + 31));
	shut(o);
	//(where the frames above are isn't known then)
	open(o, BR_GROW, GQ);
	CHECK(!(o.p.fn[aot_fn_at(o.p, mid_)].fl & AFN_HSP) && ss_has(o.p.fn[aot_fn_at(o.p, inner_)].sum.live_out, S_GPR + 1));
	shut(o);
	open(o, BR_GROW | BR_ANY, GQ);
	CHECK((o.p.fn[aot_fn_at(o.p, mid_)].fl & AFN_HSP) && !(o.p.fn[aot_fn_at(o.p, outer_)].fl & AFN_HSP));
	shut(o);
	//(what is behind the call isn't dead)
	open(o, BR_COND, GQ);
	const aot_hpt* h = aot_hs_at(o.p, aot_fn_at(o.p, inner_), sure_ + 4);
	CHECK(have(o, inner_) && h && h->open);
	shut(o);
	//(it isn't a look at r0)
	open(o, BR_NOP, GQ);
	CHECK(o.p.fn[aot_fn_at(o.p, mid_)].fl & AFN_HLR);
	shut(o);
	//(it does , for who doesn't look at branches)
	for (u32 k = 0; k < 2; k++)
	{
		open(o, BR_NEVER, k ? GQ "nopass branches" : GQ);
		CHECK((o.p.fn[aot_fn_at(o.p, mid_)].fl & AFN_HLR) == (k ? 0 : AFN_HLR));
		shut(o);
	}
	open(o, BR_PLACE, GQ);
	CHECK(!has(o, outer_, S_LR) && !(o.p.fn[aot_fn_at(o.p, outer_)].fl & AFN_HLR));
	shut(o);
	//(r0 has the lr on one way only : nobody reads it , but an fp insn w/ a cr1 is the interpreter's , that sees all of them)
	for (u32 k = 0; k < 2; k++)
	{
		pc_ = P_CODE;
		w(0x7C0802A6);//mflr r0
		w(DI(36, 0, 1, 4));
		w(DI(37, 1, 1, -16));
		w(DI(11, 0, 3, 0));//cmpwi r3 , 0
		w(0x41820008);//beq
		w(DI(14, 0, 0, 5));
		w(0x1021082A | k);//ps_add(.) f1 , f1 , f1
		const u32 c = pc_;
		w(0);
		w(DI(32, 0, 1, 20));
		w(DI(14, 1, 1, 16));
		w(0x7C0803A6);
		w(0x4E800020);
		const u32 end = pc_ + 8;
		const u32 leaf = pc_;
		pc_ = c;
		bl(leaf);
		pc_ = leaf;
		w(DI(14, 3, 3, 1));
		w(0x4E800020);
		pc_ = end;
		facts(o, "gqr 0 = 0\n");
		CHECK(has(o, P_CODE, S_LR) && (o.p.fn[aot_fn_at(o.p, P_CODE)].fl & AFN_HLR) == (k ? 0u : (u32)AFN_HLR));
		shut(o);
	}
	open(o, 0, GQ "noassume lr_paired");
	CHECK(!has(o, outer_, S_LR) && has(o, outer_, S_GPR + 31));
	shut(o);
}

//---- the text , the rules ----
static bool valid(const char* t)
{
	nfn g;
	nfn_init(g, ar2);
	if (!nir_parse(g, t, err, sizeof(err)))
		return false;
	cfg_build(g);
	return nir_validate(g, err, sizeof(err));
}
static bool swp(const char* from, const char* what, const char* by)
{
	const char* p = strstr(txt, from);
	p = p ? strstr(p, what) : 0;
	if (!p)
		return false;
	memcpy(txt2, txt, p - txt);
	strcpy(txt2 + (p - txt), by);
	strcat(txt2, p + strlen(what));
	return true;
}
//f's text and back
static bool twice(const nfn& f)
{
	nir_print(f, txt, sizeof(txt));
	nfn g;
	nfn_init(g, ar2);
	if (!nir_parse(g, txt, err, sizeof(err)))
		return false;
	nir_print(g, txt2, sizeof(txt2));
	return !strcmp(txt, txt2);
}
static u32 mem_ent(const nfn& f, u32 id, u32 slot)
{
	for (u32 j = 0, l = f.smap[id]; l != NIR_NOSMAP && j < f.pool[l]; j += sm_words(sm_kind(f.pool[l + 1 + j])))
		if (sm_slot(f.pool[l + 1 + j]) == S_MEM + slot)
			return l + 1 + j;
	return AOT_NONE;
}
static void t_rules()
{
	one o;
	open(o, 0, GQ);
	nfn f;
	f.ar = ar;
	CHECK(aot_ir(f, o.p, aot_fn_at(o.p, inner_), 0, AIR_AFTER, err, sizeof(err)));
	CHECK(twice(f) && f.fr.nh == 8);
	CHECK(strstr(txt, "hsaves ") && strstr(txt, "m.lr:ret:_") && strstr(txt, " m.r31:val:%") && strstr(txt, " m.f30.1:val:%"));
	CHECK(!strstr(txt, "ld_ent") && !strstr(txt, "st32_") && valid(txt));
	CHECK(swp("b0 ", "m.r31:val", "m.r27:val") && !valid(txt2));//not one of them
	CHECK(swp("b0 ", "m.r31:val", "m.r30:val") && !valid(txt2));//twice
	CHECK(swp("b0 ", "m.lr:ret:_", "m.r31:ret:_") && !valid(txt2));
	CHECK(swp("b0 ", "m.lr:ret:_", "m.lr:word:_") && !valid(txt2));
	CHECK(swp("hsaves", "r31:", "cat:") && !valid(txt2));
	//told : who reads the lr in the context
	CHECK(aot_ir(f, o.p, aot_fn_at(o.p, mid_), 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0));
	CHECK(twice(f) && strstr(txt, "lr=told") && !strstr(txt, "h_ldctx lr"));
	for (u32 i = 0, n = 0; i < f.nseq && !n; i++)
		if (irn& x = f.n[f.seq[i]]; x.op == OP_h_ldctx && slot_of(x.a[0]) < 32)
		{
			n++;
			CHECK(nir_validate(f, err, sizeof(err)));
			x.a[0] = mk_slot(S_LR);
			CHECK(!nir_validate(f, err, sizeof(err)));
		}
	//what a map says , against the values : the wrong place , nothing said
	static nir_snap h;
	static const jit_pass* const pv[] = { &P_conv, &P_promote, &P_dce, &P_a32_legal, &P_a32_sel, &P_a32_mem };
	static const jit_pass* const pa[] = { &P_alloc };
	static const jit_profile vals = { "hsave_h", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pv, 6, true, true };
	static const jit_profile regs = { "hsave_ra", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pa, 1, true, true };
	bool ok = aot_ir(f, o.p, aot_fn_at(o.p, inner_), 0, AIR_AFTER, err, sizeof(err));
	f.hd = &kA32;
	ok = ok && pm_run(f, vals, err, sizeof(err));
	nir_save(h, f);
	aot_alloc_fresh();
	aot_alloc_try();
	ok = ok && pm_run(f, regs, err, sizeof(err));
	CHECK(ok);
	nfn was;
	nir_view(was, h);
	CHECK(ok && aot_alloc_validate(f, was, err, sizeof(err)));
	u32 n[3] = { 0, 0, 0 };
	for (u32 i = 0; i < f.nseq && ok; i++)
	{
		const u32 e = mem_ent(f, f.seq[i], S_GPR + 31), r = mem_ent(f, f.seq[i], S_LR);
		if (e == AOT_NONE || r == AOT_NONE)
			continue;
		const u64 x = f.pool[e], y = f.pool[r];
		n[0]++;
		f.pool[e] = sm_ent(S_MEM + S_GPR + 31, SMK_CTX, S_GPR + 27);
		n[1] += !aot_alloc_validate(f, was, err, sizeof(err));
		f.pool[e] = x;
		f.pool[r] = sm_ent(S_MEM + S_LR, SMK_CTX, S_LR);
		n[2] += !aot_alloc_validate(f, was, err, sizeof(err));
		f.pool[r] = y;
	}
	CHECK(n[0] && n[1] == n[0] && n[2] == n[0]);
	CHECK(aot_alloc_validate(f, was, err, sizeof(err)));
	//the encoder : a place it may be left at says all of them
	static u8 buf[1 << 16];
	for (u32 k = 0; k < 2; k++)
	{
		CHECK(aot_ir(f, o.p, aot_fn_at(o.p, inner_), 0, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0));
		for (u32 i = 0; i < f.nseq && k; i++)
			if (const u32 e = mem_ent(f, f.seq[i], S_GPR + 31); e != AOT_NONE)
			{
				f.pool[e] = sm_ent(S_GPR + 31, SMK_CTX, S_GPR + 31);
				break;
			}
		an_mod m;
		an_init(m, buf, sizeof(buf), 0);
		CHECK(an_add(m, f, 0) == !k);
		an_free(m);
	}
	shut(o);
}

#if NGC_JIT_A32
//---- left at the n-th look , for each n ----
static u32 looks, stop;
static bool look()
{
	gc_ctx()->snext = gc_ctx()->scyc;
	return ++looks == stop;
}
static void start()
{
	gc_context* c = gc_ctx();
	for (u32 r = 0; r < 32; r++)
	{
		c->gpr[r] = 0x1000 * r + 1;
		c->fpr[r].ps0 = r + .5;
		c->fpr[r].ps1 = r + .25;
	}
	c->gpr[1] = P_SP;
	c->gpr[3] = 3;
	c->fpr[1].ps0 = c->fpr[1].ps1 = 1.5;
	c->spr_lr = P_STOP;
	c->pc = c->npc = P_CODE;
	c->scyc = 1000;
	c->snext = 1ull << 60;
	for (u32 i = 0; i < STK; i += 4)
		g_w32((P_SP & 0x01FFFFFF) - STK + 64 + i, 0x5A5A5A5A);
}
//an insn by the interpreter (a block goes on over the heads the code has)
static void step()
{
	gc_context* c = gc_ctx();
	const u32 x = g_r32(c->pc & 0x01FFFFFF);
	c->npc = c->pc + 4;
	cpu_op_table[gisa::decode(x)](x);
	c->pc = c->npc;
	c->scyc++;
}
struct state
{
	u32 pc, lr, r[32], stk[STK / 4];
	f64 f[64];
};
static void get(state& s)
{
	const gc_context* c = gc_ctx();
	s.pc = c->pc;
	s.lr = c->spr_lr;
	for (u32 r = 0; r < 32; r++)
	{
		s.r[r] = c->gpr[r];
		s.f[2 * r] = c->fpr[r].ps0;
		s.f[2 * r + 1] = c->fpr[r].ps1;
	}
	for (u32 i = 0; i < STK; i += 4)
		s.stk[i / 4] = g_r32((P_SP & 0x01FFFFFF) - STK + 64 + i);
}
//(on the way : the guest's stack , a register nobody reads any more is anything . at the end : all but the temporaries)
static u32 differ(const state& a, const state& b, bool end, u32 br)
{
	u32 n = (a.pc != b.pc) + (a.r[1] != b.r[1]) + (end && a.r[3] != b.r[3]);
	for (u32 r = 14; r < 32 && end; r++)
		n += a.r[r] != b.r[r] || a.f[2 * r] != b.f[2 * r] || a.f[2 * r + 1] != b.f[2 * r + 1];
	const u32 in = P_SP - (br & BR_GROW ? 160 : 80);//inner's frame is below that
	for (u32 i = 0; i < STK / 4; i++)
	{
		//(a psq_st's first word : the double beside it is what comes back . where a callee has its lr : none is there)
		const u32 at = P_SP - STK + 64 + 4 * i;
		n += at >= a.r[1] && at != a.r[1] + 4 && at != P_SP - 16 && at != in - 48 && at != in - 56 && a.stk[i] != b.stk[i];
	}
	return n;
}
static void t_looks(const char* name, u32 br, const char* lines, bool in)
{
	gc_context* c = gc_ctx();
	one o;
	open(o, br, lines);
	void* const p = mmap(0, 1 << 18, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(p != MAP_FAILED);
	an_mod m;
	an_init(m, (u8*)p, 1 << 18, (u64)(uintptr_t)p);
	bool ok = true;
	for (u32 i = 0; i < o.p.fn.n && ok; i++)
	{
		nfn f;
		f.ar = ar;
		ok = aot_ir(f, o.p, o.p.fn[i].base, o.p.fn[i].var, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), aot_cur.nopass) && an_add(m, f, o.p.fn[i].var);
	}
	ok = ok && an_link(m, P_CODE, (pc_ - P_CODE) / 4);
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	__builtin___clear_cache((char*)p, (char*)p + m.c.len);
	bool (*const t0)() = an_time;
	an_time = look;
	static state a, b, end;
	start();
	while (ok && c->pc != P_STOP)
		irint_interp_blk();
	get(end);
	const u64 last = c->scyc;
	u32 bad = 0, n = 0, more = 0;
	an_st = an_stat();
	for (bool done = false; ok && !done && !bad && n < 1000; n++)
	{
		start();
		c->snext = c->scyc;
		looks = 0;
		stop = n + 1;
		ok = an_run(m);
		done = looks < stop;
		get(a);
		const u64 t = c->scyc;
		//(the interpreter , to where it left)
		start();
		while (c->scyc < t && c->pc != P_STOP)
			step();
		get(b);
		//(done in the guest's stack they may save what isn't in the context : it isn't wanted then)
		const u32 d = c->scyc != t || b.pc != a.pc ? 1000 : o.p.hs.n ? differ(b, a, false, br)
		                                                             : 0;
		//.. , to the end from there , by the code when it can go in
		start();
		c->snext = c->scyc;
		looks = 0;
		an_run(m);
		c->snext = 1ull << 60;
		for (u32 k = 0; c->pc != P_STOP && k < 10000; k++)
		{
			const u64 y = c->scyc;
			if (!in || k % 3 != 1 || !an_run(m) || c->scyc == y)
				irint_interp_blk();
			else
				more++;
		}
		get(b);
		const u32 e = differ(end, b, true, br) + (c->scyc != last);
		if ((d || e) && !bad++)
			printf("  left at %08X , look %u , cycle %llu : %u differ , %u at the end\n", a.pc, n + 1, (unsigned long long)t, d, e);
	}
	//(mid is the interpreter's then , it is left there)
	CHECK(ok && !bad && n > (br & BR_ANY ? 2u : 40u) && n < 1000);
	printf("  aot_hsave : %s : left at each of %u looks , %u bad ; %llu frames , %llu saves written , %u more ways in\n", name, n, bad, (unsigned long long)an_st.frames, (unsigned long long)an_st.saves, more);
	CHECK(!an_st.twice && (!o.p.hs.n || an_st.saves));
	an_time = t0;
	an_free(m);
	munmap(p, 1 << 18);
	shut(o);
}
#endif

static int t_aot_hsave()
{
	fails = 0;
	const gc_context keep = *gc_ctx();
	const bool fast = jit_fp_fast, val = jit_debug.validate, board = jit_board;
	const u8 fm = rt_fm_on;
	jit_fp_fast = true;
	jit_debug.validate = true;
	jit_board = true;
	rt_fm_on = 1;
	gc_ctx()->fpscr = 0;
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->spr_gqr[0] = 0;//(as GQ says , the test before this one may leave another)
	mtag_gqr_changed();
	mtag_update();
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	CHECK(irint_cache_init());
	irint_cache_drop();
	t_which();
	t_helper();
	t_savers();
	t_rules();
#if NGC_JIT_A32
	t_looks("all of it", 0, GQ "nopass saves", true);
	t_looks("w/o conv", 0, GQ "nopass saves\nnopass conv", true);
	t_looks("w/o hsaves", 0, GQ "nopass saves\nnopass hsaves", true);
	t_looks("r31 made by a callee", BR_RUDE, GQ "nopass saves", true);
	t_looks("a callee's lr taken", BR_LR, GQ "nopass saves", true);
	t_looks("nops", BR_NOP, GQ "nopass saves", true);
	t_looks("a frame that grows", BR_GROW, GQ "nopass saves", true);
	t_looks(".. nobody knows how much", BR_GROW | BR_ANY, GQ "nopass saves", true);
	t_looks("a call by a condition that holds", BR_COND, GQ "nopass saves", true);
	t_looks("w/o charge , sink", 0, GQ "nopass saves\nnopass charge\nnopass sink", false);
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
UNIT_TEST(aot_hsave, t_aot_hsave);
#endif
