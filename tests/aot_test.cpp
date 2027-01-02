//whole functions (NGC_AOT , docs/dynarec/AOT.md) : the text form of calls and effect records , the config file , functions of
//some thousand insns through the pipeline w/ the validators on , calls in irint against the interpreter . every guest
//program is made here
#include "unit.h"
#if NGC_AOT
#include "jit_fuzz.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_conv.h"
#include "gc/aot/aot_opt.h"
#include "gc/jit/a32_regs.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static nir_arena *ar, *ar2;
static char err[512];
static char txt[16 << 20], txt2[16 << 20];

static bool round_trip(const nfn& f)
{
	u32 n = nir_print(f, txt, sizeof(txt));
	nfn g;
	nfn_init(g, ar2);
	bool ok = n < sizeof(txt) && nir_parse(g, txt, err, sizeof(err));
	if (!ok)
		printf("  parse: %s\n", err);
	nir_print(g, txt2, sizeof(txt2));
	return ok && strcmp(txt, txt2) == 0;
}

//---- text ----
static const char* const text_ok[] = {
	"rgn @80004000 mtag=0x0 props=0x2\nb0 @00000000 succ=-,-\n  %0 = call <in r3-r5 f1 f2.0 out r0 r3 f1 cr0 cr6-cr7 ca lr rd=stack,ptr wr=-> aux=0x80005000\n  %1 = ret _, <in r3 r14-r31>\n",
	"rgn @80004000 mtag=0x0 props=0x2\nb0 @00000000 succ=-,-\n  %0:i32 = ld_slot ctr\n  %1 = call_ind %0, <*>\n  %2 = call <* noret> aux=0x80005000\n  %3:i32 = ld_slot lr\n  %4 = ret %3, <*>\n",
	"rgn @80004000 mtag=0x0 props=0x2\nb0 @00000000 succ=-,-\n  %0 = call <in out chg r29-r31> aux=0x80005000\n  %1 = chk_npc #1 aux=0x80004004\n  %2 = ret _, <in *>\n",
};
//value maps : text , the validator , compaction , irint ; the allocator's state maps ; conventions
static const char* const vmap_bad[] = {
	"r31:val:%1 r31:val:%2",//twice
	"r31:f32:%1",//an f32 is no gpr's
	"cr0:add:%1,#4",
	"r31:val:%3",//the type
	"r31:val:%9",//no such node
	"r31:hptr:%1,#8",//not a pointer
};
static void t_maps()
{
	static const char* const head = "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=-,-\n  %1:i32 = const aux=0x12345\n  %2:i32 = const aux=0x7\n  %3:f32 = const aux=0x3FC00000\n  %4:i32 = const aux=0x10001\n  %5 = exit #0";
	static char t[4096];
	nfn f;
	nfn_init(f, ar);
	snprintf(t, sizeof(t), "%s aux=0x80004000 vm=[r31:val:%%1 r30:val:#5 r29:add:%%1,#-4 so:val:#1 cr0:cmps:%%2,#8 cr1:cmpu:%%1,%%2 cr2:word:%%4 f1.0:f32:%%3 r28:val:$0x80000000]\n", head);
	bool ok = nir_parse(f, t, err, sizeof(err));
	CHECK(ok);
	f.props |= P_MIR;
	nir_count_uses(f);
	cfg_build(f);
	CHECK(ok && nir_validate(f, err, sizeof(err)) && round_trip(f) && f.nuses[1] == 3 && f.nuses[3] == 1);
	f.vmap[1] = f.vmap[5];//no map there
	CHECK(!nir_validate(f, err, sizeof(err)) && strstr(err, "can't leave"));
	f.vmap[1] = NIR_NOSMAP;
	const jit_pass* const pp[] = { &P_dce };
	const jit_profile pd = { "dce", 1, 1, true, true, false, false, 2, pp, 1, true, true };
	CHECK(pm_run(f, pd, err, sizeof(err)) && f.nseq == 5);
	//(the ids move)
	CHECK(nir_compact(f) && f.nn == 5);
	//(a list two sites have , once)
	const u16 np = f.npool;
	f.vmap[0] = f.vmap[4];
	CHECK(nir_compact(f) && f.npool == np && f.vmap[0] == f.vmap[4]);
	f.vmap[0] = NIR_NOSMAP;
	slot_st(S_SO, 0);
	irx* x = irx_new();
	CHECK(irint_run(*x, f) == EK_FIXED);
	irx_free(x);
	CHECK(slot_ld(s_gpr(31)) == 0x12345 && slot_ld(s_gpr(30)) == 5 && slot_ld(s_gpr(29)) == 0x12341 && slot_ld(s_gpr(28)) == 0x80000000);
	CHECK(slot_ld(s_cr(0)) == 9 && slot_ld(s_cr(1)) == 5 && slot_ld(s_cr(2)) == 0xA && slot_ld(S_PS0 + 1) == 0x3FF8000000000000ull);
	slot_st(S_SO, 0);
	for (u32 i = 0; i < sizeof(vmap_bad) / sizeof(vmap_bad[0]); i++)
	{
		nfn_init(f, ar);
		snprintf(t, sizeof(t), "%s aux=0x80004000 vm=[%s]\n", head, vmap_bad[i]);
		ok = nir_parse(f, t, err, sizeof(err));
		f.props |= P_MIR;
		cfg_build(f);
		CHECK(!ok || !nir_validate(f, err, sizeof(err)));
	}
	//phis stay over the select (P_SSA | P_HIR) , a pointer and the pipe's place in a map
	nfn_init(f, ar);
	ok = nir_parse(f, "rgn @80004000 mtag=0x0 props=0x88 host=a32\nb0 @00000000 succ=b1,-\n  %0:i32 = h_const aux=0x1\n  %1 = h_br b1\nb1 @80004000 succ=b1,b2\n  %2:i32 = h_phi [%0, %4]\n  %3 = h_gblk aux=0x80004000 vm=[r3:val:%2 gp:val:%2]\n  %8:i32 = a32_fld32 %2 vm=[gp:add:%2,#8]\n  %4:i32 = a32_add %2, #1\n  %5:i32 = a32_cmp %4, #9\n  %6 = a32_bcc #1, b1, b2\nb2 @00000000 succ=-,-\n  %7 = h_exit #0 aux=0x80004000 sm=[r3:k:-:0x5 r4:hptr:r4/255:0x80000008 r8:hptr:r4/5:0x0 r5:add:r6:0x10 cr0:cmps:h7.3/255:0x0 r7:ctx:r3 lr:ret:0 gp:add:r2:0x8]\n", err, sizeof(err));
	CHECK(ok);
	cfg_build(f);
	ok = ok && nir_validate(f, err, sizeof(err));
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	CHECK(round_trip(f));
	//over a call : what it neither reads nor writes (brought back or not)
	for (u32 i = 0; i < 5; i++)
	{
		static const char* const what[] = { "in r3 out r4 chg r31", "in r3 out r4 chg r30-r31", "in r3 r30 out r4", "in out r30", "*" };
		nfn_init(f, ar);
		snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=-,-\n  %%1:i32 = const aux=0x10\n  %%2 = call <%s> aux=0x80005000 vm=[r30:val:%%1]\n  %%3 = ret _, <in r3>\n", what[i]);
		CHECK(nir_parse(f, t, err, sizeof(err)));
		f.props |= P_MIR;
		cfg_build(f);
		ok = nir_validate(f, err, sizeof(err));
		CHECK(ok == (i == 0) && (ok || strstr(err, "r30 has to be in the context")));
	}
	//what is made again at a resume point , once right , once not
	for (u32 i = 0; i < 2; i++)
	{
		nfn_init(f, ar);
		snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=-,-\n  %%1:i32 = const aux=0x10\n  %%2:i32 = add %%1, #4\n  %%3:i32 = add %%1, #%u\n  %%4:i32 = rmk %%2, %%3\n  %%5 = exit #0 aux=0x80004000\n", 4 + i);
		CHECK(nir_parse(f, t, err, sizeof(err)));
		f.props |= P_MIR;
		cfg_build(f);
		CHECK(nir_validate(f, err, sizeof(err)) && round_trip(f));
		CHECK(aot_remake(f, 1) == 1 && aot_remake(f, 2) == 1 && aot_remake(f, 4) == RM_NO);
		x = irx_new();
		CHECK(irint_run(*x, f) == EK_FIXED && rmk_bad == i);
		irx_free(x);
	}
	rmk_bad = 0;
	//(the passes w/ nothing to do leave it as it is)
	nir_print(f, txt, sizeof(txt));
	aot_cur = { 0, 0, 0, 0 };
	CHECK(aot_opt_m(f, err, sizeof(err)));
	nir_print(f, t, sizeof(t));
	CHECK(!strcmp(t, txt));
	nir_conv c = {};
	cv_str(c.in, c.ni, t, sizeof(t));
	CHECK(!strcmp(t, ""));
	c.in[c.ni++] = { (u8)s_gpr(1), (u8)hr_find(&kA32, "r1", 2), CVF_BOTH, 0, 0 };
	c.in[c.ni++] = { (u8)(S_PS0 + 1), (u8)hr_find(&kA32, "d0", 2), 0, 0, 0 };
	c.in[c.ni++] = { S_LR, HR_NONE, CVF_TOLD, 0, 0 };
	cv_str(c.in, c.ni, t, sizeof(t));
	CHECK(!strcmp(t, " r1=r1:both f1.0=d0 lr=told") && !aot_conv_same(c.in, 3, c.in, 2) && aot_conv_same(c.in, 3, c.in, 3));
}
static void t_text()
{
	for (u32 i = 0; i < sizeof(text_ok) / sizeof(text_ok[0]); i++)
	{
		nfn f;
		nfn_init(f, ar);
		bool ok = nir_parse(f, text_ok[i], err, sizeof(err));
		CHECK(ok);
		if (!ok)
		{
			printf("  %u: %s\n", i, err);
			continue;
		}
		f.props |= P_MIR;
		cfg_build(f);
		ok = nir_validate(f, err, sizeof(err));
		CHECK(ok);
		if (!ok)
			printf("  %u: %s\n", i, err);
		CHECK(round_trip(f));
	}
	nfn f;
	nfn_init(f, ar);
	CHECK(nir_parse(f, text_ok[0], err, sizeof(err)));
	const ir_eff& e = f.eff[0];
	CHECK(!(e.fl & EF_UNK) && ss_has(e.in, s_gpr(4)) && !ss_has(e.in, s_gpr(6)) && ss_has(e.in, S_PS0 + 1) && ss_has(e.in, S_PS0 + 33));
	CHECK(ss_has(e.in, S_PS0 + 2) && !ss_has(e.in, S_PS0 + 34) && ss_has(e.out, S_LR) && ss_count(e.out) == 9);
	CHECK(ss_eq(e.chg, e.out));
	CHECK(e.mrd == (1u << AMC_STACK | 1u << AMC_PTR) && e.mwr == 0);
	//rejected
	nfn_init(f, ar);
	CHECK(!nir_parse(f, "rgn @80004000 mtag=0x0 props=0x2\nb0 @00000000 succ=-,-\n  %0 = call <in r3 r99 out> aux=0x80005000\n  %1 = ret _, <*>\n", err, sizeof(err)));
	nfn_init(f, ar);
	CHECK(nir_parse(f, "rgn @80004000 mtag=0x0 props=0x2\nb0 @00000000 succ=-,-\n  %0 = call <in r3 out r3>\n  %1 = ret _, <*>\n", err, sizeof(err)));
	f.props |= P_MIR;
	cfg_build(f);
	CHECK(!nir_validate(f, err, sizeof(err)));//no target
	t_maps();
	//sets
	char s[1024];
	sset a = ss_all();
	ss_print(a, s, sizeof(s));
	CHECK(!strcmp(s, "*") && ss_count(a) == S_GUEST_END);
	for (u32 k = 0; k < 2000; k++)
	{
		sset x = { { ((u64)fz_rnd() << 32) | fz_rnd(), ((u64)fz_rnd() << 32) | fz_rnd() } }, y = ss_none();
		x.m[1] &= a.m[1];
		CHECK(ss_print(x, s, sizeof(s)) < sizeof(s));
		for (char* t = strtok(s, " "); t; t = strtok(0, " "))
			CHECK(ss_word(&y, t, (u32)strlen(t)));
		CHECK(ss_eq(x, y));
	}
}

//---- config ----
static void t_config()
{
	aot_config c;
	aot_config_init(c);
	CHECK(c.assume == (AA_DEFAULT | (jit_fp_fast ? AA_PS1_SINGLE | AA_FCTIW_LOW : 0) | (jit_fp_fast && jit_fp_loose ? (u32)AA_ROOT_CONSTS : 0)) && c.variants == 4);
	CHECK(!(AA_DEFAULT & (AA_LOCAL_BOUNDS | AA_INDIRECT_ABI)));//named , off
	const bool fast = jit_fp_fast;
	jit_fp_fast = !fast;
	aot_config_init(c);
	CHECK(((c.assume & AA_PS1_SINGLE) != 0) == !fast);
	jit_fp_fast = fast;
	aot_config_init(c);
	bool ok = aot_config_parse(c, "# a comment\nassume indirect_abi\nnoassume stack_private  # x\nfn 80004000 name foo\nfn 80004000 fastmem\nfn 80004100 in r3 r4 out r3\n"
	                              "site 80004010 targets 80004100 80004200\nsite 80004020 abi\ngqr 0 = 0\ngqr 2 = 0x40004\nconst 80301234 = 5\nvariants 2\n",
	                           err, sizeof(err));
	CHECK(ok);
	if (!ok)
		printf("  %s\n", err);
	CHECK((c.assume & AA_INDIRECT_ABI) && !(c.assume & AA_STACK_PRIVATE) && c.variants == 2 && c.gqr_set == 5 && c.gqr[2] == 0x40004);
	const aot_cfn* f = aot_config_fn(c, 0x80004000);
	CHECK(f && !strcmp(f->name, "foo") && f->fl == ACF_FASTMEM);
	f = aot_config_fn(c, 0x80004100);
	CHECK(f && f->fl == ACF_GIVEN && ss_count(f->in) == 2 && ss_has(f->out, s_gpr(3)));
	const aot_csite* s = aot_config_site(c, 0x80004010);
	CHECK(s && s->nt == 2 && c.tgt[s->t0 + 1] == 0x80004200 && aot_config_site(c, 0x80004020)->abi && c.con.n == 1);
	static const char* const bad[] = { "assume nothing", "fn 80004001 fastmem", "fn 80004000 in r3 out q", "fn 80004000 in r3", "gqr 8 = 0", "variants 0", "what", "site 80004000 targets" };
	for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		CHECK(!aot_config_parse(c, bad[i], err, sizeof(err)));
	//types of vertices (their names : gx_vfile)
	CHECK(aot_config_parse(c, "vertex vb16,nt0,nc0/0,p:1.4.3.0+0\n vertex\tpos,p:1.4.3.0+0 # x\r\nvertex pos,p:1.4.3.1+0", err, sizeof(err)) && c.vert.n == 3);
	static const char* const vbad[][2] = { { "\nvertex", "line 2: vertex NAME" }, { "vertex pos,p:1.4.3.0+0 x", "vertex NAME" }, { "vertex pos,p:1.4.3.0+0", "is there already : pos,p:1.4.3.0+0" }, { "vertex vb16,nt0,nc0/0,p:1.4.3.0", "no vertex type's name : vb16,nt0,nc0/0,p:1.4.3.0" }, { "vertex pos,p:1.4.3.0+00", "vertex : " }, { "vertex pos,p:9.4.3.0+0", "vertex : " } };
	for (const auto& b : vbad)
		CHECK(!aot_config_parse(c, b[0], err, sizeof(err)) && strstr(err, b[1]));
	CHECK(c.vert.n == 3);
	ok = true;
	for (u32 i = 3; i < 193 && ok; i++)
	{
		char l[64];
		snprintf(l, sizeof(l), "vertex pos,p:1.4.3.0+%u", i);
		ok = aot_config_parse(c, l, err, sizeof(err));
		CHECK(ok == (i < 192));
	}
	CHECK(c.vert.n == 192 && strstr(err, "more than 192 types"));
	aot_config_free(c);
	u32 lo, hi;
	CHECK(aot_only_arg("80004000-0x80005000", &lo, &hi) && lo == 0x80004000 && hi == 0x80005000);
	CHECK(aot_only_arg("80004000", &lo, &hi) && hi == lo && !aot_only_arg("80004000-", &lo, &hi) && !aot_only_arg("x", &lo, &hi));
}

//---- programs ----
#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u//where the outermost function returns to
#define P_SP 0x80400000u
static u32 pc_;
static void w(u32 x)
{
	g_w32(pc_ & 0x01FFFFFF, x);
	pc_ += 4;
}
#define DAB(po, d, a, b, xo) ((po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
static u32 rr()
{
	u32 k = fz_rnd() % 11;
	return k == 10 ? 31 : k + 3;
}
static void rnd_op()
{
	const u32 d = rr(), a = rr(), b = rr(), rc = fz_rnd() & 1;
	switch (fz_rnd() % 11)
	{
	case 0:
		return w(DAB(31, d, a, b, 266) | rc);//add
	case 1:
		return w(DI(14, d, a, fz_rnd()));//addi
	case 2:
		return w(DAB(31, d, a, b, 40) | rc);//subf
	case 3:
		return w(DAB(21, d, a, fz_rnd() & 31, 0) | (fz_rnd() & 0x3FE) | rc);//rlwinm
	case 4:
		return w(DI(11, (fz_rnd() & 7) << 2, a, fz_rnd()));//cmpwi
	case 5:
		return w(DAB(31, (fz_rnd() & 7) << 2, a, b, 32));//cmplw
	case 6:
		return w(DI(12, d, a, fz_rnd()));//addic
	case 7:
		return w(DAB(31, d, a, b, 138) | rc);//adde
	case 8:
		return w(DI(36, d, 1, 8 + (fz_rnd() & 7) * 4));//stw
	case 9:
		return w(DI(32, d, 1, 8 + (fz_rnd() & 7) * 4));//lwz
	default:
		return w(DAB(31, d, a, b, 316) | rc);//xor
	}
}
static void bl(u32 to)
{
	w(0x48000001 | ((to - pc_) & 0x3FFFFFC));
}
//a function of nb parts (random insns , a forward branch , a counted loop , a call to one of to[n]) , r30 the loops' count ,
//r30 r31 saved . returns its pc
static u32 gen_fn(u32 nb, u32 len, const u32* to, u32 n, bool tail)
{
	const u32 pc0 = pc_;
	static u32 fix[4096], ft[4096];
	u32 nf = 0;
	w(0x7C0802A6);//mflr r0
	w(DI(37, 1, 1, -64));//stwu
	w(DI(36, 0, 1, 68));
	w(DI(36, 31, 1, 60));
	w(DI(36, 30, 1, 56));
	for (u32 r = 0; r < 8; r++)
		w(DI(36, 3 + r % 4, 1, 8 + r * 4));//(what the lwz read)
	for (u32 b = 0; b < nb; b++)
	{
		const u32 k = fz_rnd() % 8;
		for (u32 i = 0; i < nf;)
			if (ft[i] == b)
			{
				g_w32(fix[i] & 0x01FFFFFF, g_r32(fix[i] & 0x01FFFFFF) | ((pc_ - fix[i]) & 0xFFFC));
				fix[i] = fix[--nf];
				ft[i] = ft[nf];
			}
			else
				i++;
		u32 top = 0;
		if (k == 1)
		{
			w(DI(14, 30, 0, 1 + fz_rnd() % 5));
			top = pc_;
		}
		for (u32 i = 0, l = 1 + fz_rnd() % len; i < l; i++)
			rnd_op();
		if (k == 1)
		{
			w(DI(13, 30, 30, 0xFFFF));//addic.
			w(0x40820000 | ((top - pc_) & 0xFFFC));//bne
		}
		else if (k == 2 && n)
			bl(to[fz_rnd() % n]);
		else if (k == 3 && n)
		{
			//bctrl
			const u32 t = to[fz_rnd() % n];
			w(DI(15, 12, 0, t >> 16));
			w(DI(24, 12, 12, t));
			w(0x7D8903A6);
			w(0x4E800421);
		}
		else if (k >= 5 && b + 1 < nb && (nb < 1000 || nf < 60))
		{
			fix[nf] = pc_;
			ft[nf++] = b + 1 + fz_rnd() % (nb - b - 1 < 6 ? nb - b - 1 : 6);
			w((fz_rnd() & 1 ? 0x40800000 : 0x41800000) | (fz_rnd() & 31) << 16);
		}
	}
	for (u32 i = 0; i < nf; i++)
		g_w32(fix[i] & 0x01FFFFFF, g_r32(fix[i] & 0x01FFFFFF) | ((pc_ - fix[i]) & 0xFFFC));
	w(DI(32, 0, 1, 68));
	w(DI(32, 31, 1, 60));
	w(DI(32, 30, 1, 56));
	w(DI(14, 1, 1, 64));
	w(0x7C0803A6);//mtlr r0
	if (tail && n)
		w(0x48000000 | ((to[0] - pc_) & 0x3FFFFFC));
	else
		w(0x4E800020);
	return pc0;
}
static void prog(aot_prog& p, aot_config& c, u32 entry)
{
	aot_config_init(c);
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	p.entry = entry;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	aot_find(p);
	aot_graph(p);
	aot_sums(p);
	aot_vars_none(p);
}

//---- capacities ----
static void t_big()
{
	static const u32 parts[] = { 60, 400, 1100 };
	for (u32 k = 0; k < 3; k++)
	{
		pc_ = P_CODE;
		u32 leaf[2];
		leaf[0] = gen_fn(3, 6, 0, 0, false);
		leaf[1] = gen_fn(4, 6, 0, 0, false);
		u32 e = gen_fn(parts[k], 9, leaf, 2, false);
		aot_config c;
		aot_prog p;
		prog(p, c, e);
		const u32 i = aot_fn_at(p, e);
		CHECK(p.fn.n == 3 && i != AOT_NONE && !p.fn[i].fl);
		for (u32 j = 0; j < 3 && i != AOT_NONE; j++)
		{
			nfn f;
			f.ar = ar;
			const u64 t0 = plat_time_us();
			bool ok = aot_ir(f, p, i, 0, j, err, sizeof(err));
			const u64 t1 = plat_time_us();
			CHECK(ok);
			if (!ok)
				printf("  %s\n", err);
			else
			{
				printf("  %u insns , %u blocks , ir %u : %u blocks , %u nodes , %u pool , %u ms\n", p.fn[i].ni, p.fn[i].nb, j, f.nb, f.nseq, f.npool, (u32)((t1 - t0) / 1000));
				CHECK(round_trip(f));
			}
		}
		aot_prog_free(p);
		aot_config_free(c);
	}
	//over the cap : said , not made
	pc_ = P_CODE;
	for (u32 i = 0; i < AOT_MAXI + 1; i++)
		w(0x38630001);
	w(0x4E800020);
	aot_config c;
	aot_prog p;
	prog(p, c, P_CODE);
	CHECK(p.skipped == 1 && (p.fn[0].fl & AFN_BIG));
	nfn f;
	f.ar = ar;
	CHECK(!aot_ir(f, p, 0, 0, AIR_BEFORE, err, sizeof(err)));
	aot_prog_free(p);
	aot_config_free(c);
}

//---- calls ----
struct mstate
{
	u32 r[32], lr, ctr;
	u64 fl[S_CTR - S_CR];
	u64 cyc;
	u8 mem[1024];
};
static u32 seed[32];
static void st_set()
{
	gc_context* c = gc_ctx();
	for (u32 i = 0; i < 32; i++)
		slot_st(s_gpr(i), seed[i]);
	slot_st(s_gpr(1), P_SP);
	for (u32 s = S_CR; s < S_LR; s++)
		slot_st(s, 0);
	slot_st(S_LR, P_STOP);
	slot_st(S_CTR, 0);
	g_fill((P_SP & 0x01FFFFFF) - 1024, 0x5A, 1024);
	c->pc = c->npc = 0;
	c->scyc = 1000;
	c->snext = 1ull << 60;
}
static void st_get(mstate& m)
{
	memset(&m, 0, sizeof(m));
	for (u32 i = 0; i < 32; i++)
		m.r[i] = (u32)slot_ld(s_gpr(i));
	m.lr = (u32)slot_ld(S_LR);
	m.ctr = (u32)slot_ld(S_CTR);
	for (u32 s = S_CR; s < S_LR; s++)
		m.fl[s - S_CR] = slot_ld(s);
	m.cyc = gc_ctx()->scyc;
	for (u32 i = 0; i < 1024; i++)
		m.mem[i] = g_r8((P_SP & 0x01FFFFFF) - 1024 + i);
}
static void t_calls()
{
	irx* X = irx_new();
	u32 bad = 0, runs = 0;
	for (u32 k = 0; k < 150; k++)
	{
		pc_ = P_CODE;
		u32 f1[3];
		f1[0] = gen_fn(1 + fz_rnd() % 4, 6, 0, 0, false);
		f1[1] = gen_fn(1 + fz_rnd() % 6, 6, f1, 1, false);
		f1[2] = gen_fn(1 + fz_rnd() % 6, 6, f1, 2, (k & 1) != 0);
		const u32 e = gen_fn(2 + fz_rnd() % 12, 6, f1, 3, (k & 2) != 0);
		aot_config c;
		aot_prog p;
		prog(p, c, e);
		const u32 i = aot_fn_at(p, e);
		for (u32 j = 0; j < 32; j++)
			seed[j] = fz_rnd();
		st_set();
		gc_ctx()->pc = e;
		while (gc_ctx()->pc != P_STOP)
			irint_interp_blk();
		mstate a, b;
		st_get(a);
		for (u32 m = 0; m < 4; m++)
		{
			//m 2 : the callees' effects told (by hand : every one of these keeps r1 r2 r13-r31) , 3 : and the lr checked
			if (m == 2)
				for (u32 j = 0; j < p.fn.n; j++)
				{
					aot_sum& s = p.fn[j].sum;
					s.ok = true;
					s.out = ss_none();
					ss_word(&s.out, "r0", 2);
					ss_word(&s.out, "r3-r12", 6);
					ss_word(&s.out, "cr0-cr7", 7);
					ss_word(&s.out, "ca", 2);
					ss_word(&s.out, "lr", 2);
					ss_word(&s.out, "ctr", 3);
				}
			if (m == 3)
				c.assume &= ~(u32)AA_LR_PAIRED;
			nfn f;
			f.ar = ar;
			bool ok = aot_ir(f, p, i, 0, m ? AIR_AFTER : AIR_BEFORE, err, sizeof(err));
			CHECK(ok);
			if (!ok)
			{
				printf("  %s\n", err);
				continue;
			}
			//ids renumbered on the way : the same function
			if (k & 1)
			{
				CHECK(nir_compact(f) && f.nn == f.nseq);
				cfg_build(f);
				ok = nir_validate(f, err, sizeof(err));
				CHECK(ok);
			}
			st_set();
			const u32 ek = irint_run(*X, f);
			st_get(b);
			runs++;
			if (ek != EK_RET || gc_ctx()->pc != P_STOP || memcmp(&a, &b, sizeof(a)))
			{
				if (!bad++)
				{
					printf("  program %u way %u : exit %u pc %08X cyc %llu / %llu\n", k, m, ek, gc_ctx()->pc, (unsigned long long)b.cyc, (unsigned long long)a.cyc);
					for (u32 r = 0; r < 32; r++)
						if (a.r[r] != b.r[r])
							printf("    r%u %08X , interp %08X\n", r, b.r[r], a.r[r]);
				}
			}
			//registers for it , validated
			ok = aot_ir_final(f, err, sizeof(err));
			CHECK(ok);
			if (!ok)
				printf("  %s\n", err);
		}
		aot_prog_free(p);
		aot_config_free(c);
	}
	printf("  calls : %u runs , %u differ\n", runs, bad);
	fails += bad;
	irx_free(X);
}

//a jump table by hand : bctr to one of three blocks
static void t_switch()
{
	pc_ = P_CODE;
	w(DI(15, 4, 0, P_CODE >> 16));//lis r4
	w(DI(24, 4, 4, P_CODE + 6 * 4));//ori
	w(DAB(21, 3, 3, 3, 0) | 27 << 6 | 28 << 1);//rlwinm r3 , r3 , 3 , 27 , 28 : 8 bytes a case
	w(DAB(31, 4, 4, 3, 266));//add
	w(0x7C8903A6);//mtctr r4
	w(0x4E800420);//bctr
	for (u32 i = 0; i < 3; i++)
	{
		w(DI(14, 5, 0, 100 + i));
		w(0x4E800020);
	}
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	aot_fn& fn = av_add(p.fn);
	fn.pc = P_CODE;
	fn.ni = 12;
	fn.nb = 4;
	for (u32 i = 0; i < 4; i++)
	{
		aot_blk& b = av_add(p.blk);
		b.pc = i ? P_CODE + 24 + (i - 1) * 8 : P_CODE;
		b.ng = i ? 2 : 6;
		b.fl = i ? AB_RET : 0;
		b.taken = b.fall = b.site = AOT_NONE;
		b.jt = i ? AOT_NONE : 0;
		av_add(p.tgt) = i + 1;
	}
	aot_jt& t = av_add(p.jt);
	t.nt = 3;
	t.pc = P_CODE + 20;
	aot_sums(p);
	aot_vars_none(p);
	irx* X = irx_new();
	for (u32 i = 0; i < 4; i++)
	{
		nfn f;
		f.ar = ar;
		bool ok = aot_ir(f, p, 0, 0, AIR_AFTER, err, sizeof(err));
		CHECK(ok);
		if (!ok)
		{
			printf("  %s\n", err);
			break;
		}
		st_set();
		slot_st(s_gpr(3), i);
		const u32 k = irint_run(*X, f);
		//(the fourth isn't in the table : it leaves)
		if (i < 3)
			CHECK(k == EK_RET && slot_ld(s_gpr(5)) == 100 + i);
		else
			CHECK(k == EK_IND && gc_ctx()->pc == P_CODE + 48);
		CHECK(aot_ir_final(f, err, sizeof(err)));
	}
	irx_free(X);
	aot_prog_free(p);
	aot_config_free(c);
}

//a field that waits as a compare in an event's map has the so of its slot : nobody reads that one any more (mtxer behind the loop) ,
//but the map does . k 0 : P_dse's compare of slots , 1 : a compare the values are there of , 2 : one of a constant
static void t_so()
{
	irx* X = irx_new();
	for (u32 k = 0; k < 3; k++)
		for (u32 so = 0; so < 2; so++)
		{
			pc_ = P_CODE;
			w(DAB(31, 4, 1, 0, 467));//mtxer r4
			if (k == 2)
				w(DI(14, 5, 0, 7));
			else
				w(DAB(31, 5, 6, 7, 266));//add r5 , r6 , r7
			w(DI(11, 0, 5, 9));//cmpwi r5 , 9
			w(DI(14, 8, 0, 6));
			w(0x7D0903A6);//mtctr r8
			w(DAB(31, 9, 9, 8, 266));//add r9 , r9 , r8
			w(0x4200FFFC);//bdnz
			w(DI(56, 1, 1, 3 << 12));//psq_l f1 , 0(r1) , 0 , 3 : the interpreter's (nobody knows gqr3)
			w(DAB(31, 10, 1, 0, 467));//mtxer r10
			w(0x4E800020);
			aot_config c;
			aot_prog p;
			prog(p, c, P_CODE);
			c.nopass = k == 1 ? ANP_DSE : 0;
			nfn f;
			f.ar = ar;
			static const jit_pass* const po[] = { &P_conv, &P_promote, &P_dce };
			static const jit_profile pr = { "aot_so", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, po, 3, true, true };
			const bool ok = aot_ir(f, p, aot_fn_at(p, P_CODE), 0, AIR_AFTER, err, sizeof(err)) && pm_run(f, pr, err, sizeof(err));
			CHECK(ok);
			if (ok)
			{
				st_set();
				gc_context* g = gc_ctx();
				slot_st(s_gpr(4), so ? 0x80000000 : 0);
				slot_st(s_gpr(6), 20);
				slot_st(s_gpr(7), 30);
				slot_st(s_gpr(10), so ? 0 : 0x80000000);
				slot_st(S_SO, !so);
				slot_st(s_cr(0), 0);
				g->snext = g->scyc + 8;
				const u32 ek = irint_run(*X, f);
				g->snext = 1ull << 60;
				CHECK(ek == EK_EVENT && g->pc == P_CODE + 20);
				CHECK(slot_ld(s_cr(0)) == (k == 2 ? 8u : 4u) + so);
				if (slot_ld(s_cr(0)) != (k == 2 ? 8u : 4u) + so)
					printf("  so : %u %u : cr0 %X\n", k, so, (u32)slot_ld(s_cr(0)));
			}
			aot_prog_free(p);
			aot_config_free(c);
		}
	irx_free(X);
}

//a phi that is a slot reads it at its block's head , though it is only written after that : b4 , in between , is where nobody else wants
//it , and on the other way the context has it . k 0 : the same value stored again (it has to be stored) , 1 : another one , the phi's goes elsewhere
static void t_home()
{
	static const char t[] = "rgn @80004000 mtag=0x0 props=0xA\nb0 @80004000 succ=b1,b2\n  %%0:i32 = ld_slot r3\n  %%1:i32 = ld_slot r4\n  %%2:i1 = cmpeq %%0, #0\n  %%3 = cbr %%2, b1, b2\n"
	                        "b1 @80004010 succ=b5,-\n  %%4:i32 = ld_slot r6\n  %%6 = br b5\n"
	                        "b2 @80004020 succ=b3,b4\n  %%7:i32 = add %%1, #2\n  %%8:i32 = st_slot r6, %%7\n  %%9:i1 = cmpeq %%0, #1\n  %%10 = cbr %%9, b3, b4\n"
	                        "b3 @80004030 succ=b4,-\n  %%11 = br b4\n"
	                        "b4 @80004040 succ=b5,-\n  %%12 = br b5\n"
	                        "b5 @80004050 succ=-,-\n  %%13:i32 = phi [%%4, %%7] aux=0x80000006\n%s  %%15 = ret _, <in *>\n";
	irx* X = irx_new();
	for (u32 k = 0; k < 2; k++)
		for (u32 r3 = 0; r3 < 3; r3++)
		{
			nfn f;
			nfn_init(f, ar);
			snprintf(txt, sizeof(txt), t, k ? "  %14:i32 = st_slot r7, %13\n  %16:i32 = st_slot r6, #9\n" : "  %14:i32 = st_slot r6, %13\n");
			static const jit_pass* const po[] = { &P_promote, &P_dce };
			static const jit_profile pr = { "aot_home", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, po, 2, true, true };
			bool ok = nir_parse(f, txt, err, sizeof(err));
			f.props |= P_FN;
			ok = ok && pm_run(f, pr, err, sizeof(err));
			CHECK(ok);
			if (!ok)
			{
				printf("  %s\n", err);
				continue;
			}
			st_set();
			slot_st(s_gpr(3), r3);
			slot_st(s_gpr(4), 100);
			slot_st(s_gpr(6), 77);
			CHECK(irint_run(*X, f) == EK_RET);
			CHECK(slot_ld(s_gpr(6 + k)) == (r3 ? 102u : 77u) && (!k || slot_ld(s_gpr(6)) == 9));
		}
	irx_free(X);
}

static int t_aot()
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
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	t_text();
	t_config();
	t_switch();
	t_calls();
	t_so();
	t_home();
	t_big();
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
UNIT_TEST(aot, t_aot);
#endif
