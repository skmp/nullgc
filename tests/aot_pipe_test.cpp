//the gather pipe over loops (gc/aot/aot_pipe.cpp) : the position in a value , what the validator says to ir that breaks a rule ,
//random leaf functions w/ pipe writes in loops and branches , pointers to ram , to the pi's fifo registers and to the pipe in
//between : the bytes in the fifo , registers , memory and time against the interpreter's , by irint and on arm hosts as A32 code
//through the runtime (faults , bursts and events are real there) , ring armed or not , wrapping , w/ a consumer thread and a
//ring that is full
#include "unit.h"
#if NGC_AOT
#include "gx_util.h"
#include "jit_fuzz.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/gekko/gisa.h"
#undef spr
#undef lr
#undef ctr
#include "gc/gekko/mtag.h"
#include "gc/pi/pi.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot_opt.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u
#define P_SDA 0x80300000u//r13 : pointers , to load from , to store to
#define P_INT 0x80310000u//ints
#define P_FLT 0x80320000u//floats , nobody writes them
#define P_WIN 0x1000
#define P_FIFO 0x00600000u
#define PIPE 0xCC008000u
#define DAB(po, d, a, b, xo) ((po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))

static nir_arena *ar, *ar2;
static irx* X;
static char err[512];
static char txt[2 << 20], txt2[2 << 20];

//---- by hand ----
static bool piped(nfn& f, const char* t, nir_arena* a, bool held)
{
	nfn_init(f, a);
	//(over event heads : needs the allocator)
	aot_cur.nopass = held ? 0 : ANP_ALLOC;
	const bool ok = nir_parse(f, t, err, sizeof(err)) && aot_opt_m(f, err, sizeof(err));
	aot_cur.nopass = 0;
	if (!ok)
		printf("  %s\n", err);
	else
		nir_print(f, txt, sizeof(txt));
	return ok;
}
static u32 count(const nfn& f, u32 op)
{
	u32 n = 0;
	for (u32 i = 0; i < f.nseq; i++)
		n += f.n[f.seq[i]].op == op;
	return n;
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
	cfg_build(g);
	return nir_validate(g, err, sizeof(err));
}
//`has` in txt replaced , into txt2
static bool swp(const char* has, const char* by)
{
	const char* p = strstr(txt, has);
	if (!p)
	{
		printf("  no %s in\n%s", has, txt);
		return false;
	}
	memcpy(txt2, txt, p - txt);
	strcpy(txt2 + (p - txt), by);
	strcat(txt2, p + strlen(has));
	return true;
}
static bool broken(const char* has, const char* by)
{
	return swp(has, by) && !valid(txt2) && strstr(err, "position");
}
//a loop : 4 bytes , 4 or 5 by a branch , a load by a pointer , a call behind it
#define T_BODY(arm) \
	"rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0 = br b1\n" \
	"b1 @80004000 succ=b2,b3\n  %1 = gblk aux=0x80004000\n  %2:i32 = ld_slot r3\n  %3:i32 = ld_slot r4\n  %4 = gp_w32 %2 aux=0xCC008000\n  %5:i32 = ld32 %3\n" \
	"  %6:i32 = add %2, #-1\n  %7:i32 = st_slot r3, %6\n  %8:i1 = cmpeq %5, #0\n  %9 = cbr %8, b2, b3\n" \
	"b2 @80004010 succ=b4,-\n  %10 = gp_w32 %5 aux=0xCC008000\n  %11 = br b4\n" \
	"b3 @80004020 succ=b4,-\n  %12 = gp_w32 %6 aux=0xCC008000\n" arm "  %13 = br b4\n" \
	"b4 @80004030 succ=b5,b1\n  %14:i1 = cmpeq %6, #0\n  %15 = cbr %14, b5, b1\n" \
	"b5 @80004040 succ=-,-\n  %16 = call <*> aux=0x80005000\n  %17 = ret _, <*>\n"
static void t_hand()
{
	nfn f;
	//over the event head : one look an iteration
	CHECK(piped(f, T_BODY(""), ar, true));
	CHECK(count(f, OP_gp_open) == 1 && count(f, OP_gp_chk) == 1 && count(f, OP_gp_close) + count(f, OP_gp_done) == 1 && count(f, OP_gp_adv) == 0 && count(f, OP_gp_w32) == 0);
	CHECK(valid(txt));
	{
		nfn g;
		nfn_init(g, ar2);
		CHECK(nir_parse(g, txt, err, sizeof(err)));
		nir_print(g, txt2, sizeof(txt2));
		CHECK(!strcmp(txt, txt2));
	}
	//the rules , one at a time : the look left out , the bytes before it not counted , a map w/o the position or w/ another place ,
	//a write twice at a place , written back in front of the bytes
	CHECK(broken(" = gp_chk ", " = gp_adv "));
	CHECK(broken(", #8\n", ", #4\n"));
	CHECK(broken(" vm=[gp:val:", " ; ["));
	CHECK(broken(" vm=[gp:add:", " ; ["));
	{
		char *p = strstr(txt, "gp:add:"), *q = p ? strstr(p, ",#4]") : 0;
		CHECK(q != 0);
		if (q)
		{
			q[2] = '3';
			CHECK(!valid(txt) && strstr(err, "position"));
			q[2] = '4';
		}
		p = strstr(txt, "= gp_put32 ");
		p = p ? strstr(p + 1, "= gp_put32 ") : 0;
		q = p ? strstr(p, ", #4") : 0;
		CHECK(q != 0);
		if (q)
		{
			q[3] = '0';
			CHECK(!valid(txt) && strstr(err, "gap"));
			q[3] = '4';
		}
	}
	//one arm more : its bytes go to the position there
	CHECK(piped(f, T_BODY("  %20 = gp_w8 %6 aux=0xCC008000\n"), ar, true));
	CHECK(count(f, OP_gp_adv) == 1 && count(f, OP_gp_chk) == 1 && valid(txt));
	CHECK(broken(" = gp_adv ", " = add "));
	//w/o the allocator : closed at the head
	CHECK(piped(f, T_BODY(""), ar, false));
	CHECK(count(f, OP_gp_open) == 1 && count(f, OP_gp_chk) == 0 && count(f, OP_gp_close) == 2 && valid(txt));
	{
		char t[64];
		const char* q = strstr(txt, " = gp_close ");
		snprintf(t, sizeof(t), "%.*s", (int)(strchr(q, '\n') - q), q);
		CHECK(broken(t, " = gp_done %18"));
	}
	//out of a loop behind a load and nothing written since the look : a slow one may have left bytes aside
	CHECK(piped(f, "rgn @80004000 mtag=0x0 props=0xA\nb0 @00000000 succ=b1,-\n  %0:i32 = ld_slot r3\n  %1 = gp_w32 %0 aux=0xCC008000\n  %2 = br b1\n"
	               "b1 @80004000 succ=b3,b2\n  %3 = gblk aux=0x80004000\n  %4:i32 = ld_slot r4\n  %5:i32 = ld32 %4\n  %6:i32 = st_slot r4, %5\n  %7:i1 = cmpeq %5, #0\n  %8 = cbr %7, b3, b2\n"
	               "b2 @80004010 succ=b1,-\n  %9 = gp_w32 %5 aux=0xCC008000\n  %10 = br b1\n"
	               "b3 @80004020 succ=-,-\n  %11 = ret _, <*>\n",
	            ar, true));
	CHECK(count(f, OP_gp_close) == 1 && count(f, OP_gp_done) == 0 && valid(txt));
	{
		char t[64];
		const char* q = strstr(txt, " = gp_close ");
		q = q ? q : " = gp_close none\n";
		snprintf(t, sizeof(t), "%.*s", (int)(strcspn(q, ",")), q);
		char d[64];
		snprintf(d, sizeof(d), " = gp_done %s", t + strlen(" = gp_close "));
		strcat(t, ", #0");
		CHECK(broken(t, d));
	}
	//17 words in a row : a look before the last
	{
		static char t[8192];
		u32 l = (u32)snprintf(t, sizeof(t), "rgn @80004000 mtag=0x0 props=0xA\nb0 @80004000 succ=-,-\n  %%0:i32 = ld_slot r3\n");
		for (u32 i = 0; i < 17; i++)
			l += (u32)snprintf(t + l, sizeof(t) - l, "  %%%u = gp_w32 %%0 aux=0xCC008000\n", i + 1);
		snprintf(t + l, sizeof(t) - l, "  %%18 = ret _, <*>\n");
		CHECK(piped(f, t, ar, false));
		CHECK(count(f, OP_gp_chk) == 1 && count(f, OP_gp_close) == 1 && valid(txt));
		CHECK(broken(" = gp_chk ", " = gp_adv "));
	}
	//left out : nothing changes
	nfn_init(f, ar);
	CHECK(nir_parse(f, T_BODY(""), err, sizeof(err)));
	nir_print(f, txt2, sizeof(txt2));
	aot_cur.nopass = ANP_PIPE | ANP_SHARE | ANP_HPTRS;
	CHECK(aot_opt_m(f, err, sizeof(err)));
	aot_cur.nopass = 0;
	nir_print(f, txt, sizeof(txt));
	CHECK(!strcmp(txt, txt2));
}

//---- programs ----
static u32 pc_;
static void w(u32 x)
{
	g_w32(pc_ & 0x01FFFFFF, x);
	pc_ += 4;
}
static u32 rnd(u32 n)
{
	return fz_rnd() % n;
}
//(--fp fast rounds in its own way : floats are only moved)
static u32 rr()
{
	return 3 + rnd(8);
}
static void put()
{
	u32 b = 31;
	if (!rnd(4))
	{
		b = 11;
		w(DI(15, 11, 0, 0xCC01));
	}
	switch (rnd(8))
	{
	case 0:
	case 1:
		return w(DI(38, rr(), b, 0x8000));//stb
	case 2:
		return w(DI(44, rr(), b, 0x8000));//sth
	case 3:
		return w(DI(52, rnd(6), b, 0x8000));//stfs
	case 4:
		return w(DI(54, rnd(8), b, 0x8000));//stfd
	default:
		return w(DI(36, rr(), b, 0x8000));//stw
	}
}
static void one()
{
	const u32 d = rr(), a = rr(), b = rr();
	switch (rnd(17))
	{
	case 0:
		return w(DAB(31, d, a, b, 266));//add
	case 1:
		return w(DI(14, d, a, fz_rnd()));
	case 2:
		return w(DI(11, rnd(3) << 2, a, rnd(8)));//cmpwi
	case 3:
		return w(DAB(63, rnd(6), 0, rnd(6), rnd(2) ? 40 : 72));//fneg fmr
	case 4:
	case 5:
	case 6:
		//by a pointer : ram or the pi's fifo registers
		w(DI(32, 12, 13, 4 * rnd(8)));
		return w(DI(rnd(3) ? 32 : 40, d, 12, 0));
	case 7:
	case 8:
		//ram or the pipe
		w(DI(32, 12, 13, 0x40 + 4 * rnd(8)));
		return w(DI(rnd(2) ? 36 : rnd(2) ? 38
		                                 : 44,
		            d, 12, 0));
	case 9:
		w(DI(32, 12, 13, 0x40 + 4 * rnd(8)));
		return w(rnd(2) ? DI(52, rnd(6), 12, 0) : DI(54, rnd(8), 12, 0));//stfs stfd
	case 10:
	case 11:
	case 12:
		return w(rnd(4) ? DI(48, rnd(6), 29, 4 * rnd(64)) : DI(50, 6 + rnd(2), 29, 8 * rnd(32)));//lfs lfd (f6 f7 : no singles)
	case 13:
		return w(DI(32, d, 30, 4 * rnd(64)));
	case 14:
		return w(DI(36, d, 30, 4 * rnd(64)));
	case 15:
		if (!rnd(4))
			return w(DAB(31, d, 12, 8, 371));//mftb
		if (!rnd(4))
		{
			w(DI(15, 12, 0, 0xCC00));
			return w(DI(32, d, 12, 0x3014));//the pi's wptr , known
		}
		return;
	default:
		return w(DI(12, d, a, fz_rnd()));
	}
}
static void body(u32 depth, u32 n)
{
	for (u32 i = 0; i < n; i++)
	{
		const u32 k = rnd(depth < 3 ? 7 : 4);
		const u32 m = rnd(k == 1 ? 24 : 5);
		for (u32 j = 0; j < m; j++)
			rnd(3) ? put() : one();
		if (k == 2 || k == 3)
			one();
		else if (k == 4 || k == 5)
		{
			//if , maybe an else
			const u32 at = pc_;
			w((rnd(2) ? 0x40800000 : 0x41800000) | rnd(12) << 16);
			body(depth + 1, 1 + rnd(2));
			u32 to = pc_;
			if (rnd(2))
			{
				const u32 e = pc_;
				w(0x48000000);
				to = pc_;
				body(depth + 1, 1);
				g_w32(e & 0x01FFFFFF, 0x48000000 | (pc_ - e));
			}
			g_w32(at & 0x01FFFFFF, g_r32(at & 0x01FFFFFF) | (to - at));
		}
		else if (k == 6)
		{
			const u32 r = 26 + depth;
			w(DI(14, r, 0, 1 + rnd(12)));
			const u32 top = pc_;
			body(depth + 1, 1 + rnd(3));
			w(DI(13, r, r, 0xFFFF));
			w(0x40820000 | ((top - pc_) & 0xFFFC));
		}
	}
}
static void gen(u32 seed)
{
	fz_cfg fc;
	fz_default(fc);
	fc.iters = 0;
	fc.verbose = 0;
	fc.seed = 13 * seed + 5;
	fz_op(gisa::GOP_addi, fc);
	pc_ = P_CODE;
	w(DI(15, 31, 0, 0xCC01));
	body(0, 2 + rnd(6));
	w(0x4E800020);
}
static void prog(aot_prog& p, aot_config& c)
{
	aot_config_init(c);
	c.assume &= ~(u32)AA_DIV_DEFINED;//(the programs divide by anything)
	CHECK(aot_config_parse(c, "gqr 0 = 0\n", err, sizeof(err)));
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	p.entry = P_CODE;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.want = ss_all();
	aot_find(p);
	aot_graph(p);
	aot_sums(p);
	aot_vars_none(p);
}

//---- runs ----
#define FSZ 0x1000u//the fifo's size , a few hundred bytes more than a run w/o a look
struct fstate
{
	u64 s[S_GUEST_END];
	u64 cyc;
	u32 pc, bursts, wptr, fill;
	u8 rest[GP_BURST];
	u8 mem[P_WIN];
	u8 fifo[FSZ];
};
static fstate R, Q;
static u32 rs0_;
static u32 frnd()
{
	rs0_ = rs0_ * 1664525 + 1013904223;
	return rs0_ >> 8;
}
//the state program k starts w/ : fifo place , fill , how the pointers point
static void start(u32 k)
{
	rs0_ = k * 7919 + 1;
	gc_context* c = gc_ctx();
	gp_reset();
	WriteMem32(0xCC00300C, P_FIFO);
	WriteMem32(0xCC003010, P_FIFO + FSZ - 32);
	WriteMem32(0xCC003014, P_FIFO + (frnd() % (FSZ / 32)) * 32);
	for (u32 i = 0; i < FSZ; i += 4)
		g_w32(P_FIFO + i, 0);
	for (u32 i = 0; i < P_WIN; i += 4)
	{
		g_w32((P_INT & 0x01FFFFFF) + i, frnd() * 0x10001);
		g_w32((P_FLT & 0x01FFFFFF) + i, 0x3E000000u + (frnd() & 0x03FFFFFF));
	}
	for (u32 i = 0; i < 32; i++)
	{
		//(a slow write to the pipe waits for the next look , rt_fault.cpp : a wptr read by a pointer before that is a burst short)
		const bool st = i >= 16, io = frnd() % 3 == 0 && st == ((k >> 2) & 1);
		g_w32((P_SDA & 0x01FFFFFF) + 4 * i, io ? (st ? PIPE : 0xCC003014) : P_INT + 0x800 + 8 * (frnd() % 64));
	}
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (slot_inf(s).ty != T_NONE && !(slot_inf(s).fl & SL_RO) && (s < S_PS0 || (s >= S_CR && s <= S_CTR)))
			slot_st(s, s < S_PS0 ? frnd() * 0x101 : s < S_CA ? frnd() & 14
			                                                 : frnd() & 1);
	for (u32 i = 0; i < 32; i++)
		c->fpr[i].ps0 = c->fpr[i].ps1 = (f64)(s32)(frnd() % 4096) / 8 - 100;
	c->gpr[1] = 0x80400000;
	c->gpr[13] = P_SDA;
	c->gpr[29] = P_FLT;
	c->gpr[30] = P_INT;
	slot_st(S_LR, P_STOP);
	c->fpscr = 0;
	c->scyc = 1000;
	c->snext = 1ull << 60;
	c->pc = c->npc = P_CODE;
	for (u32 i = frnd() % 32; i--;)
		WriteMem8(PIPE, (u8)(0xA0 + i));
}
static void take(fstate& s)
{
	gc_context* c = gc_ctx();
	gp_settle();
	memset(&s, 0, sizeof(s));
	for (u32 i = 0; i < S_GUEST_END; i++)
		s.s[i] = i == S_FPSCR ? 0 : slot_ld(i);//(--fp fast leaves its result bits)
	s.cyc = c->scyc;
	s.pc = c->pc;
	s.bursts = c->gp_bursts;
	s.wptr = c->pi.fifo_wptr;
	s.fill = c->gp_fill;
	if (s.fill < GP_BURST)
		memcpy(s.rest, gp_ptr(c, 0, s.fill), s.fill);
	g_copy_out(s.mem, P_INT & 0x01FFFFFF, P_WIN);
	//(what is past the wptr : of the last time round , or bytes written ahead)
	for (u32 i = 0, at = (s.wptr & PI_FIFO_ADDR) - P_FIFO; i < FSZ && at < FSZ; i++)
		if (i < at || ((s.wptr & PI_FIFO_WRAP) && i >= at + GP_ARM_MIN + GP_BATCH * GP_BURST))
			s.fifo[i] = g_r8(P_FIFO + i);
}
static bool same(const char* how, u32 k)
{
	if (!memcmp(&R, &Q, sizeof(R)))
		return true;
	printf("  program %u %s : pc %08X %08X , cycles %llu %llu , bursts %u %u , fill %u %u\n", k, how, R.pc, Q.pc, (unsigned long long)R.cyc, (unsigned long long)Q.cyc, R.bursts, Q.bursts, R.fill, Q.fill);
	char n[16];
	u32 m = 0;
	for (u32 i = 0; i < S_GUEST_END; i++)
		if (R.s[i] != Q.s[i] && m++ < 4)
			printf("    %s %llX %llX\n", slot_name(i, n), (unsigned long long)R.s[i], (unsigned long long)Q.s[i]);
	for (u32 i = 0; i < FSZ; i++)
		if (R.fifo[i] != Q.fifo[i])
		{
			printf("    fifo + %X (wptr %X) : %02X %02X\n", i, R.wptr, R.fifo[i], Q.fifo[i]);
			break;
		}
	return false;
}
static void to_end()
{
	gc_context* c = gc_ctx();
	c->snext = 1ull << 60;
	while (c->pc != P_STOP)
		irint_interp_blk();
}
static bool ossa(nfn& f)
{
	static const jit_pass* const po[] = { &P_ossa };
	const jit_profile pr = { "aot_ossa", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, po, 1, true, true };
	const bool ok = pm_run(f, pr, err, sizeof(err));
	cfg_build(f);
	return ok;
}
#if NGC_JIT_HOST && NGC_JIT_A32
//the ret : an exit to where the lr says (the runtime has no whole functions)
static void ret_out(nfn& f)
{
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			if (f.n[id].op == OP_ret)
				nb_add(f, OP_exit_ind, T_NONE, mk_val(nb_add(f, OP_ld_slot, T_I32, mk_slot(S_LR), 0, 0, 0, f.gidx[id]), 0), mk_imm(EK_RET), 0, 0, f.gidx[id]);
			else
				nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
	cfg_build(f);
}
static bool native(nfn& f)
{
	static rt_bld b;
	rt_flush();
	hint_clear();
	f.mtag = gc_ctx()->mtag;//(the key it is looked up by , w/ the qid)
	if (!rt_begin(b, f, 0))
		return false;
	b.rgn = 1;
	if (!a32_emit(f, b))
	{
		snprintf(err, sizeof(err), "emit : %s", nir_fail_msg(f));
		rt_abort(b);
		return false;
	}
	if (rt_end(b))
		return true;
	snprintf(err, sizeof(err), "rt_end");
	return false;
}
static void run_native()
{
	gc_context* c = gc_ctx();
	u32 ek;
	for (bool first = true; c->pc != P_STOP; first = false)
	{
		const u32 r = rt_run(&ek);
		CHECK(!first || r != RT_MISS || c->pc != P_CODE);//(it's the code that runs , not the interpreter for it)
		if (r == RT_TIME)
			c->snext = 1ull << 60;
		if (r == RT_MISS && c->pc != P_STOP)
			irint_interp_blk();
	}
}
#endif
static void t_random()
{
	//(NGC_PI_N=<n> programs , NGC_PI_BASE=<n> the first one)
	const char *en = getenv("NGC_PI_N"), *eb = getenv("NGC_PI_BASE");
	const u32 n = en ? (u32)atoi(en) : 300, k0 = eb ? (u32)atoi(eb) : 0;
	u32 bad = 0, piped = 0, runs = 0, events = 0, held = 0, looks = 0, maps = 0, arm = 0;
	gp_far = 0;
	const u64 ff0 = rt_st.fm_faults;
	for (u32 k = k0; k < k0 + n; k++)
	{
		gen(k);
		gc_cfg.gx_relaxed = k % 4 != 3;
		aot_config c;
		aot_prog p;
		prog(p, c);
		start(k);
		to_end();
		take(R);
		const u64 len = R.cyc - 1000;
		for (u32 v = 0; v < 8; v++)
		{
			//0 : in ssa , 1 : held over event heads (that needs the allocator) , 2 : out of ssa , 3 : that and held , 4 5 : A32 code , the old
			//way (4 : as if the allocator had given up on it) , 6 7 : the allocator's (its maps aren't the jit runtime's : made only , aot_a32 and aot_frame run such) ; every other time w/ an event
			nfn f;
			static const char* const how[] = { "irint", "irint , held", "ossa", "ossa , held", "a32", "a32 , some passes out", "a32 , alloc", "a32 , alloc , some passes out" };
			c.nopass = v == 5 || v == 7 ? (fz_wide(fz_rnd()) & aot_pass_all() & ~(u64)(ANP_PIPE | ANP_ALLOC)) | (v == 5 ? ANP_ALLOC : 0) : v == 0 || v == 2 ? (u64)ANP_ALLOC
			                                                                                                                                                : 0;
			hint_clear();
			f.ar = ar;
			bool ok = aot_ir(f, p, 0, 0, AIR_AFTER, err, sizeof(err));
			if (ok && v == 0)
			{
				piped += count(f, OP_gp_open) != 0;
				looks += count(f, OP_gp_chk);
				for (u32 i = 0; i < f.nseq; i++)
					maps += f.vmap[f.seq[i]] != NIR_NOSMAP;
			}
			if (ok && v == 1)
				for (u32 i = 0; i < f.nseq; i++)
					held += f.n[f.seq[i]].op == OP_gblk && f.vmap[f.seq[i]] != NIR_NOSMAP;
			if (ok && (v == 2 || v == 3))
				ok = ossa(f);
#if NGC_JIT_HOST && NGC_JIT_A32
			if (ok && v >= 4)
				ret_out(f);
#endif
			if (v >= 4)
				ok = ok && aot_ir_final(f, err, sizeof(err), c.nopass | ANP_FRAME | (v < 6 ? ANP_ALLOC : 0));
			CHECK(ok);
			if (!ok)
			{
				printf("  program %u %s nopass %llX : %s\n", k, how[v], (unsigned long long)c.nopass, err);
				bad++;
				continue;
			}
			for (u32 e = 0; e < 2 && v < 6; e++)
			{
#if !(NGC_JIT_HOST && NGC_JIT_A32)
				if (v >= 4)
					continue;
#endif
				start(k);
				gc_ctx()->snext = e ? 1000 + fz_rnd() % (len + 1) : 1ull << 60;
				if (v < 4)
				{
					const u32 x = irint_run(*X, f);
					events += x == EK_EVENT;
					CHECK(x == EK_EVENT || x == EK_RET);
					if (x == EK_RET)
						gc_ctx()->pc = P_STOP;
					to_end();
				}
#if NGC_JIT_HOST && NGC_JIT_A32
				else
				{
					arm++;
					CHECK(native(f));//(a block that faulted is retired : there again for each run)
					run_native();
				}
#endif
				gc_ctx()->npc = gc_ctx()->pc;
				take(Q);
				runs++;
				if (!same(how[v], k))
				{
					bad++;
					if (bad < 3 && getenv("NGC_PI_DUMP"))
						nir_dump(f, stdout);
				}
			}
		}
		aot_prog_free(p);
		aot_config_free(c);
	}
	printf("  aot_pipe : %u programs , %u w/ a position , %u looks in the middle , %u accesses w/ it , %u event heads over it ; %u runs , %u bad , %u events ; %u as a32 code , %llu slow accesses there ; %u bytes too far\n", n, piped, looks, maps, held, runs, bad, events, arm, (unsigned long long)(rt_st.fm_faults - ff0), gp_far);
	fails += bad + gp_far;
	CHECK(n < 60 || (piped > n / 2 && looks && maps && held && events));
#if NGC_JIT_HOST && NGC_JIT_A32
	CHECK(n < 60 || rt_st.fm_faults > ff0);
#endif
}
//r3 the count , r4 r5 what goes to bp registers nobody looks at , one after the other
static void gen_consumer()
{
	pc_ = P_CODE;
	w(DI(15, 31, 0, 0xCC01));
	w(DI(14, 7, 0, 0x61));
	const u32 top = pc_;
	w(DI(38, 7, 31, 0x8000));
	w(DI(36, 4, 31, 0x8000));
	w(DAB(28, 3, 8, 0, 0) | 1);//andi. r8 , r3 , 1
	const u32 at = pc_;
	w(0x40820000);
	w(DI(38, 7, 31, 0x8000));
	w(DI(36, 5, 31, 0x8000));
	g_w32(at & 0x01FFFFFF, 0x40820000 | (pc_ - at));
	w(DI(32, 9, 6, 0));//by a pointer : ram , the pi's wptr
	w(DI(14, 4, 4, 1));
	w(DI(14, 5, 5, 1));
	w(DI(13, 3, 3, 0xFFFF));
	w(0x40820000 | ((top - pc_) & 0xFFFC));
	w(0x4E800020);
}
//the gx thread reads what the code writes , a small ring that is full most of the time : its registers in the end
static void t_consumer()
{
	aot_config c;
	aot_prog p;
	gc_cfg.gx_relaxed = true;
	for (u32 v = 0; v < 6; v++)
	{
		gxt_mode(false, P_FIFO, v & 1 ? 0x800 : 0x4000);
		gc_ctx()->msr |= 0x2000;
		mtag_update();
		gen_consumer();//(the mode's reset clears the ram)
		prog(p, c);
		hint_clear();
		nfn f;
		f.ar = ar;
		c.nopass = v < 2 ? (u64)ANP_ALLOC : 0;
		bool ok = aot_ir(f, p, 0, 0, AIR_AFTER, err, sizeof(err));
		gc_context* x = gc_ctx();
		x->gpr[3] = 30000;
		x->gpr[4] = 0xE8000000;
		x->gpr[5] = 0xE9000000;
		x->gpr[6] = v == 5 || v == 3 ? 0xCC003014 : P_INT;
		slot_st(S_LR, P_STOP);
		x->scyc = 1000;
		x->snext = 1ull << 60;
		x->pc = x->npc = P_CODE;
		if (v < 4)
			CHECK((ok && irint_run(*X, f) == EK_RET) || printf("  %s , pc %08X\n", err, x->pc) < 0);
#if NGC_JIT_HOST && NGC_JIT_A32
		else
		{
			ret_out(f);
			ok = ok && aot_ir_final(f, err, sizeof(err), ANP_ALLOC | ANP_FRAME) && native(f);
			CHECK(ok);
			if (ok)
				run_native();
		}
#else
		else
			continue;
#endif
		const u32 bytes = 30000 * 5 + 15000 * 5;
		gp_settle();
		CHECK(x->gpr[3] == 0 && x->gp_bursts == bytes / 32 && x->gp_fill == bytes % 32);
		for (u32 i = bytes % 32; i < 32; i++)
			WriteMem8(PIPE, 0);//(nops : the last commands leave)
		gxt_flush();
		CHECK(gx_bp.bp[0xE8] == 29999 && gx_bp.bp[0xE9] == 29998 && gxt_cp_dist() == 0 && gxt_cp_rptr() == gxt_cp_wptr());
		aot_prog_free(p);
		aot_config_free(c);
	}
}

static int t_aot_pipe()
{
	fails = 0;
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board, rx = gc_cfg.gx_relaxed, il = gc_cfg.gx_inline;
	const u8 fm0 = rt_fm_on;
	gc_cfg.gx_inline = false;
	gc_cfg.gx_relaxed = true;
	gc_reset(P_CODE);
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->fpscr = 0;
	mtag_update();
	jit_fp_fast = true;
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
	t_hand();
	t_random();
	t_consumer();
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
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	gc_cfg.gx_relaxed = rx;
	gc_cfg.gx_inline = il;
	gc_reset(P_CODE);
	return fails;
}
UNIT_TEST(aot_pipe, t_aot_pipe);
#endif
