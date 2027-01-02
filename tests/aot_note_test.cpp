//notes of the guest's copy loops (gc/aot/aot_note.cpp , gc/gx/gx_note.h) : loops of all shapes as ir and as A32 code against the
//interpreter's bytes , left at each look at the time and entered again there ; what each note says asked of the bytes in the fifo :
//two passes w/ one number have the same bytes but for the rest . what the validators say when a rule is broken . nobody reads the fifo
//here , gx_note (gx_xc_test.cpp) has the same code and the gx thread
#include "unit.h"
#if NGC_AOT
#include "gx_util.h"
#include "nt_code.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#undef spr
#include "gc/gekko/mtag.h"
#include "gc/pi/pi.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/gx_note.h"
#include "gc/cp/cp.h"
#include "gc/jit/irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_a32_valid.h"
#include "gc/aot/aot_a32_dec.h"
#include <map>
#include <string>
#include <vector>
#if NGC_JIT_A32
#include "gc/aot/aot_run.h"
#include <sys/mman.h>
#endif
#undef spr

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)
#define DAB(po, d, a, b, xo) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((u32)(po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
#define BC(bo, bi, by) (16u << 26 | (bo) << 21 | (bi) << 16 | ((4 * (by)) & 0xFFFC))
#define BLR 0x4E800020u
#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u
#define P_LIST 0x80100000u
#define P_TWO 0x80110000u//the second pointer's
#define P_TAB 0x80800000u
#define P_OUT 0x80180000u
#define PA(a) ((a)&0x01FFFFFF)
#define FIFO 0x00600000u
#define FSZ 0x40000u
#define PIPE 0xCC008000u

static nir_arena *ar, *ar2;
static char err[512], txt[1 << 20], txt2[1 << 20];
static u32 rs_ = 1;
static u32 rn(u32 n)
{
	rs_ = rs_ * 1664525 + 1013904223;
	return (u32)((u64)rs_ * n >> 32);
}

//---- a loop ----
//where a word of a vertex comes from
enum
{
	W_TAB,//base + number * size
	W_TWO,//a pointer that steps
	W_REG,//from outside
	W_NUM,//the number
	W_ANY,//one of the table's two by a bit of the second pointer's
	W_SAME//one of the table's two by a bit that's the same each time
};
//how it is counted
enum
{
	C_CTR,
	C_DOWN,//!= 0
	C_LT,//up , signed
	C_LTU,
	C_LE,//.. a constant , once more
	C_GT,//down , signed
	C_GE,//.. once more
	C_COUNT
};
//what makes it none
enum
{
	B_NO,
	B_STORE,
	B_WIDE,//a number of 32 bits
	B_CALL
};
struct shape
{
	u32 num;//its load : 34 lbz , 40 lhz , 42 lha
	u32 nw;
	u8 w[NT_PASS / 4 + 1];//W_*
	u8 k[NT_PASS / 4 + 1];//.. as 0 a word , 1 two halfs , 2 bytes , 3 a single
	u32 size;//an element
	u32 cnt, bad;
	u32 n;
};
static std::vector<u32> gen(const shape& s)
{
	std::vector<u32> c;
	const auto w = [&](u32 x) { c.push_back(x); };
	w(DI(15, 12, 0, 0xCC01));
	w(DI(14, 10, 0, 0));
	w(s.cnt == C_CTR ? DAB(31, 5, 9, 0, 467) : 0x60000000u);
	const size_t top = c.size();
	w(DI(s.bad == B_WIDE ? 32 : s.num, 9, 3, 0));
	w(DI(14, 3, 3, s.bad == B_WIDE ? 4 : s.num == 34 ? 1
	                                                 : 2));
	w(DI(7, 11, 9, s.size));
	w(DAB(31, 11, 11, 4, 266));
	u32 two = 0;
	const auto word = [&](u32 k, u32 b, u32 o) {
		if (k == 1)
			for (u32 i = 0; i < 2; i++)
				w(DI(40, 0, b, o + 2 * i)), w(DI(44, 0, 12, 0x8000));
		else if (k == 2)
			for (u32 i = 0; i < 4; i++)
				w(DI(34, 0, b, o + i)), w(DI(38, 0, 12, 0x8000));
		else
			w(DI(k ? 48 : 32, 0, b, o)), w(DI(k ? 52 : 36, 0, 12, 0x8000));
	};
	for (u32 i = 0; i < s.nw; i++)
		switch (s.w[i])
		{
		case W_TAB:
			word(s.k[i], 11, 4 * i);
			break;
		case W_TWO:
			word(s.k[i], 6, 4 * two++);
			break;
		case W_REG:
			w(DI(36, 8, 12, 0x8000));
			break;
		case W_NUM:
			w(DI(36, 9, 12, 0x8000));
			break;
		default: {
			if (s.w[i] == W_ANY)
				w(DI(32, 7, 6, 4 * two++));
			w(DI(28, 7, 0, 1));//andi.
			const size_t at = c.size();
			w(0);
			word(0, 11, 4 * i);
			const size_t b = c.size();
			w(0);
			c[at] = BC(4, 2, c.size() - at);
			word(0, 11, i ? 0 : 4);
			c[b] = 0x48000000u | (u32)(4 * (c.size() - b));
		}
		}
	w(DI(14, 6, 6, 4 * two));
	if (s.bad == B_STORE)
		w(DI(36, 9, 13, 0));
	const auto back = [&](u32 bo, u32 bi) { w(BC(bo, bi, (u32)(top - c.size()))); };
	switch (s.cnt)
	{
	case C_CTR:
		back(16, 0);
		break;
	case C_DOWN:
		w(DI(13, 5, 5, 0xFFFF));
		back(4, 2);
		break;
	case C_LT:
	case C_LTU:
		w(DI(14, 10, 10, 1));
		w(DAB(31, 0, 10, 5, s.cnt == C_LT ? 0 : 32));
		back(12, 0);
		break;
	case C_LE:
		w(DI(14, 10, 10, 1));
		w(DI(11, 0, 10, s.n - 1));
		back(4, 1);
		break;
	default:
		w(DI(14, 5, 5, 0xFFFF));
		w(DI(11, 0, 5, 0));
		s.cnt == C_GT ? back(12, 1) : back(4, 0);
	}
	w(BLR);
	return c;
}
static void regs(const shape& s, u32 flag)
{
	gc_context* c = gc_ctx();
	for (u32 r = 0; r < 32; r++)
		c->gpr[r] = 0x100 + r;
	c->gpr[3] = P_LIST;
	c->gpr[4] = P_TAB;
	c->gpr[5] = s.n - (s.cnt == C_GE);
	c->gpr[6] = P_TWO;
	c->gpr[7] = flag;
	c->gpr[8] = 0x3F812345;
	c->gpr[13] = P_OUT;
	for (u32 k = 0; k < 8; k++)
		slot_st(S_CR + k, 0);
	slot_st(S_LR, P_STOP);
	for (u32 r : { S_CA, S_OV, S_SO, S_CTR })
		slot_st(r, 0);
	c->pc = c->npc = P_CODE;
	c->scyc = 1000;
	c->snext = 1ull << 60;
}
static u32 nlist_;//numbers there are
static void data(const shape& s, u32 seed)
{
	rs_ = seed;
	nlist_ = 4 + rn(40);
	for (u32 i = 0; i < s.n; i++)
	{
		const u32 x = rn(nlist_);
		if (s.bad == B_WIDE)
			g_w32(PA(P_LIST) + 4 * i, x);
		else if (s.num == 34)
			g_w8(PA(P_LIST) + i, (u8)x);
		else
			g_w16(PA(P_LIST) + 2 * i, (u16)x);
	}
	for (u32 i = 0; i <= nlist_ * s.size; i += 4)
		g_w32(PA(P_TAB) + i, 0x3F000000 + rn(0x800000));
	for (u32 i = 0; i < s.n * s.nw; i++)
		g_w32(PA(P_TWO) + 4 * i, 0x3F000000 + rn(0x800000));
}
//other bytes in the table : somebody else's turn
static void poke(const shape& s)
{
	for (u32 i = 0; i <= nlist_ * s.size; i += 4)
		g_w32(PA(P_TAB) + i, 0x3F000000 + rn(0x800000));
}
//an empty fifo nobody reads , pre bytes in it
static u32 w0_, made_;
static bool apart_;//the pipe goes elsewhere than where the cp reads
static void pipe(u32 pre)
{
	g_fill(FIFO, 0, FSZ);
	gxt_fifo(FIFO, FSZ);
	gxt_cp_cr(CP_CR_LINK);
	if (apart_)
	{
		WriteMem32(0xCC00300C, FIFO + 0x100);
		WriteMem32(0xCC003014, FIFO + 0x100);
	}
	while (pre--)
		WriteMem8(PIPE, 0);
	w0_ = gx_nt.w;
	made_ = gx_nt.made;
}
struct end_s
{
	u32 g[32], cr[8], out;
	u64 cyc;
	u32 wptr;
	std::vector<u8> f;
};
static void take(end_s& e)
{
	gc_context* c = gc_ctx();
	memcpy(e.g, c->gpr, sizeof(e.g));
	for (u32 k = 0; k < 8; k++)
		e.cr[k] = (u32)slot_ld(S_CR + k);
	e.out = g_r32(PA(P_OUT));
	e.cyc = c->scyc;
	while (gp_part(c))
		WriteMem8(PIPE, 0);
	gp_settle();
	e.wptr = c->pi.fifo_wptr;
	e.f.resize(FSZ);
	g_copy_out(e.f.data(), FIFO, FSZ);
	//(what was written ahead)
	for (u32 i = (e.wptr & PI_FIFO_ADDR) - FIFO; i < FSZ; i++)
		e.f[i] = 0;
}
static bool same(const end_s& a, const end_s& b)
{
	return !memcmp(a.g, b.g, sizeof(a.g)) && !memcmp(a.cr, b.cr, sizeof(a.cr)) && a.out == b.out && a.cyc == b.cyc && a.wptr == b.wptr && a.f == b.f;
}
static u32 rest_;//the last one's
//what the notes since pipe() say , of the bytes that are there . passes that hold , ~0 : one is wrong
static u32 claims(const end_s& e)
{
	u32 all = 0;
	for (u32 r = w0_; r != gx_nt.w;)
	{
		const gx_note* h = (const gx_note*)(gx_nt.b + (r & (NT_SIZE - 1)));
		if (!h->pass)
		{
			r += NT_SIZE - (r & (NT_SIZE - 1));
			continue;
		}
		const u16* x = (const u16*)(h + 1);
		const u32 at = (h->key & ((1u << NT_LAP) - 1)) - FIFO;
		std::map<u32, u32> first;
		rest_ = h->rest;
		for (u32 i = 0; i < h->n; i++)
		{
			const u32 o = at + i * h->pass;
			if (o + h->pass > FSZ)
				return ~0u;
			if (x[i] == NT_NONE)
				continue;
			all++;
			const auto f = first.insert({ x[i], o });
			for (u32 k = 0; k < h->pass && !f.second; k++)
				if (!(h->rest >> k / 4 & 1) && e.f[o + k] != e.f[f.first->second + k])
				{
					printf("  a note : pass %u of %u , number %X , byte %u : %02X , %02X\n", i, h->n, x[i], k, e.f[o + k], e.f[f.first->second + k]);
					return ~0u;
				}
		}
		r += (u32)sizeof(gx_note) + ((h->max * 2 + 15) & ~15u);
	}
	return all;
}
static bool by_interp()
{
	gc_ctx()->snext = 1ull << 60;
	for (u32 n = 0; gc_ctx()->pc != P_STOP; n++)
	{
		if (n == 1000000)
			return false;
		irint_interp_blk();
	}
	return true;
}

//---- made into code ----
struct made
{
	nfn f;
	nir_arena* ar;
	an_mod m;
	u8* code;
	u32 len;
	bool ok;
};
static void unmake(made& q)
{
	an_free(q.m);
#if NGC_JIT_A32
	munmap(q.code, q.len);
#else
	free(q.code);
#endif
	if (q.ar)
		nir_arena_free(q.ar);
}
//ir : what irint runs is kept too
static bool make(made& q, const std::vector<u32>& code, u32 pc, u64 nopass, bool ir, const char* cfg = "")
{
	for (u32 i = 0; i < code.size(); i++)
		g_w32(PA(pc) + 4 * i, code[i]);
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	CHECK(aot_config_parse(c, cfg, err, sizeof(err)));
	c.nopass |= nopass;
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = pc;
	s.size = 4 * (u32)code.size();
	s.kind = AX_TEXT;
	p.entry = pc;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
	memset(nt_n, 0, sizeof(nt_n));
	q.len = 1 << 17;
#if NGC_JIT_A32
	void* const mp = mmap(0, q.len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(mp != MAP_FAILED);
	q.code = (u8*)mp;
#else
	q.code = (u8*)malloc(q.len);
#endif
	q.m = {};
	an_init(q.m, q.code, q.len, NGC_JIT_A32 ? (u64)(uintptr_t)q.code : 0);
	q.ar = ir ? nir_arena_new() : 0;
	nfn f;
	f.ar = ar;
	q.ok = aot_ir(f, p, aot_fn_at(p, pc), 0, AIR_AFTER, err, sizeof(err));
	if (q.ok)
	{
		nir_print(f, txt, sizeof(txt));
		if (ir)
		{
			nfn_init(q.f, q.ar);
			q.ok = nir_parse(q.f, txt, err, sizeof(err));
			nir_print(q.f, txt2, sizeof(txt2));
			CHECK(!strcmp(txt, txt2));
			cfg_build(q.f);
		}
	}
	q.ok = q.ok && aot_ir_final(f, err, sizeof(err), nopass);
	if (q.ok && !an_add(q.m, f, 0))
	{
		snprintf(err, sizeof(err), "%s", nir_fail_msg(f));
		q.ok = false;
	}
	q.ok = q.ok && an_sides(q.m, p, AIR_AFTER, AOT_NONE, err, sizeof(err)) && an_link(q.m, pc, (u32)code.size());
	if (!q.ok)
		printf("  %s %s\n", err, q.m.why);
#if NGC_JIT_A32
	__builtin___clear_cache((char*)q.code, (char*)q.code + q.m.c.len);
#endif
	aot_prog_free(p);
	aot_config_free(c);
	return q.ok;
}
#if NGC_JIT_A32
static u32 look_, leave_, mid_;//the looks at the time , the one it is left at (0 none) , times it was entered in the middle
static bool looked()
{
	gc_ctx()->snext = gc_ctx()->scyc;
	return ++look_ == leave_;
}
static bool run(made& q, u32 pc, void (*left)(const shape&), const shape* s, bool blk)
{
	gc_context* c = gc_ctx();
	look_ = 0;
	for (u32 n = 0; c->pc != P_STOP; n++)
	{
		if (n == 100000)
			return false;
		const u32 was = c->pc, l = look_;
		const bool ran = an_run(q.m);
		mid_ += ran && was != pc;
		if (c->pc == P_STOP)
			break;
		if (ran && left)
			left(*s);
		if (!ran || blk || (c->pc == was && look_ == l))
			irint_interp_blk();
	}
	return true;
}
#endif
static u32 runs_, left_, held_, loops_, notes_;
//a shape : ok , rest what has to come of it
static void shape_run(const shape& s, u32 seed, u32 want, u32 rest)
{
	static irx* X = irx_new();
	static end_s a, b;
	made q;
	const u32 f0 = (u32)fails;
	CHECK(make(q, gen(s), P_CODE, 0, true));
	loops_++;
	CHECK(nt_n[NTW_OK] == want || printf("  %u loops , not : num %u ways %u store %u op %u pos %u count %u bytes %u short %u\n", nt_n[NTW_OK], nt_n[NTW_NONUM], nt_n[NTW_WAYS], nt_n[NTW_STORE], nt_n[NTW_OP], nt_n[NTW_POS], nt_n[NTW_COUNT_], nt_n[NTW_BYTES], nt_n[NTW_SHORT]) < 0);
	const u32 pre = rn(70), flag = rn(2);
	const auto start = [&] {
		data(s, seed);
		pipe(pre);
		regs(s, flag);
	};
	start();
	CHECK(by_interp());
	take(a);
	CHECK(gx_nt.made == made_);
	const bool on = want && !apart_ && s.n >= NT_MIN && s.n <= NT_MAX;
	const u64 len = a.cyc - 1000;
	//(way 0 : to its end , then left here and there , the last ones w/ another table behind it)
	for (u32 way = 0; way < 12 && q.ok; way++)
	{
		start();
		gc_ctx()->snext = way ? 1000 + len * (way * 2 - 1) / 22 + rn(9) : 1ull << 60;
		const u32 how = irint_run(*X, q.f);
		runs_++;
		if (how == EK_RET)
			gc_ctx()->pc = P_STOP;
		left_ += how == EK_EVENT;
		if (how == EK_EVENT && way > 8)
			poke(s);
		CHECK((way ? how == EK_RET || how == EK_EVENT : how == EK_RET) && by_interp());
		take(b);
		CHECK(way > 8 || same(a, b));
		const u32 k = claims(b);
		CHECK(k != ~0u && !gc_ctx()->NT_CTX);
		held_ += k;
		notes_ += gx_nt.made - made_;
		if (way)
			continue;
		CHECK(gx_nt.made - made_ == on && k == (on ? s.n : 0));
		if (on)
			CHECK(rest_ == rest || printf("  rest %X\n", rest_) < 0);
	}
#if NGC_JIT_A32
	//the code : to its end , left at each look (or some of many) and entered again there , a block of the interpreter's in between , another
	//table
	bool (*const t0)() = an_time;
	an_time = looked;
	u32 looks = 0;
	//(the time isn't up , it is at every look and nobody leaves)
	for (u32 i = 0; i < 2 && q.ok; i++)
	{
		start();
		leave_ = 0;
		gc_ctx()->snext = i ? gc_ctx()->scyc : 1ull << 60;
		CHECK(run(q, P_CODE, 0, &s, false));
		looks = look_;
		take(b);
		const u32 k = claims(b);
		CHECK(same(a, b) && k != ~0u && !gc_ctx()->NT_CTX && gx_nt.made - made_ == on);
		CHECK(i || k == (on ? s.n : 0) || printf("  %u of %u passes\n", k, s.n) < 0);
		held_ += k;
		notes_ += gx_nt.made - made_;
	}
	for (u32 way = 1; way <= 3 * looks && q.ok; way += looks > 24 ? 1 + rn(looks / 8) : 1)
	{
		start();
		gc_ctx()->snext = gc_ctx()->scyc;
		leave_ = 1 + (way - 1) % looks;
		const u32 kind = (way - 1) / looks;
		CHECK(run(q, P_CODE, kind == 2 ? poke : 0, &s, kind == 1));
		runs_++;
		take(b);
		const u32 k = claims(b);
		CHECK(kind == 2 || same(a, b) || printf("  way %u of %u looks : cycle %llu , %llu\n", way, looks, (unsigned long long)b.cyc, (unsigned long long)a.cyc) < 0);
		CHECK(k != ~0u && !gc_ctx()->NT_CTX);
		held_ += k;
		if ((u32)fails > f0 + 6)
			break;
	}
	an_time = t0;
#endif
	if ((u32)fails > f0)
	{
		printf("  aot_note : seed %u : load %u , %u words", seed, s.num, s.nw);
		for (u32 i = 0; i < s.nw; i++)
			printf(" %u.%u", s.w[i], s.k[i]);
		printf(" , count %u , bad %u , %u passes of an element of %u\n", s.cnt, s.bad, s.n, s.size);
		if (getenv("NGC_JIT_DUMP"))
			printf("%s", txt);
	}
	unmake(q);
}
static shape plain(u32 nw, u32 n)
{
	shape s = {};
	s.num = 40;
	s.nw = nw;
	s.size = 4 * nw;
	s.n = n;
	return s;
}
static void t_shapes()
{
	//each count , each load
	for (u32 c = 0; c < C_COUNT; c++)
		for (const u32 l : { 34u, 40u, 42u })
		{
			shape s = plain(3 + c, 40);
			s.cnt = c;
			s.num = l;
			shape_run(s, 100 + c, 1, 0);
		}
	//a second pointer : first , last , in the middle ; the number itself , a register
	for (u32 at = 0; at < 9; at++)
		for (const u32 k : { W_TWO, W_NUM, W_REG, W_ANY, W_SAME })
		{
			shape s = plain(9, 30 + at);
			s.w[at] = (u8)k;
			shape_run(s, 200 + at, k == W_SAME ? 2 : 1, k == W_REG || k == W_SAME ? 0 : 1u << at);
		}
	//the largest pass , one more ; the fewest bytes by the number , fewer
	shape_run(plain(32, 50), 300, 1, 0);
	shape_run(plain(33, 50), 301, 0, 0);
	shape_run(plain(2, 50), 302, 1, 0);
	shape_run(plain(1, 50), 303, 0, 0);
	//too few and too many times around : known when it is made , when it runs
	for (const u32 n : { 1u, NT_MIN - 1u, NT_MIN + 0u, NT_MAX + 0u, NT_MAX + 1u })
		for (const u32 c : { C_CTR, C_LE })
		{
			shape s = plain(4, n);
			s.cnt = c;
			shape_run(s, 310, c == C_LE && (n < NT_MIN || n > NT_MAX) ? 0 : 1, 0);
		}
	//what isn't one
	for (const u32 b : { B_STORE, B_WIDE })
	{
		shape s = plain(6, 40);
		s.bad = b;
		shape_run(s, 320, 0, 0);
	}
	//the pipe goes elsewhere
	apart_ = true;
	shape_run(plain(9, 40), 330, 1, 0);
	apart_ = false;
}
static void t_random()
{
	const char *en = getenv("NGC_NT_N"), *es = getenv("NGC_NT_SEED");
	const u32 n = en ? (u32)atoi(en) : 150;
	for (u32 i = es ? (u32)atoi(es) : 1000, e = es ? i + 1 : i + n; i < e; i++)
	{
		rs_ = i * 7919;
		shape s = plain(1 + rn(rn(4) ? 12 : 32), 1 + rn(rn(4) ? 60 : 300));
		s.num = rn(3) ? 40 : rn(2) ? 34
		                           : 42;
		s.size += 4 * rn(4);
		s.cnt = rn(C_COUNT);
		u32 sure = 0, rest = 0;
		bool two = false;
		for (u32 k = 0; k < s.nw; k++)
		{
			s.w[k] = rn(3) ? (u8)W_TAB : (u8)rn(W_SAME + 1);
			//(one test that is moved out at most)
			if (s.w[k] == W_SAME && (two || s.nw > 12))
				s.w[k] = W_TAB;
			two |= s.w[k] == W_SAME;
			s.k[k] = (u8)(rn(2) ? 0 : rn(4));
			const bool r = s.w[k] == W_TWO || s.w[k] == W_NUM || s.w[k] == W_ANY;
			rest |= (u32)r << k;
			sure += 4 * (s.w[k] == W_TAB || s.w[k] == W_SAME);
		}
		//(r7 is the other one's too)
		for (u32 k = 0; two && k < s.nw; k++)
			if (s.w[k] == W_ANY)
				s.w[k] = W_TWO;
		if (!rn(12))
			s.bad = B_STORE;
		const bool known = s.cnt == C_LE && s.n < NT_MIN;
		const u32 want = sure < 8 || s.bad || known ? 0 : two ? 2
		                                                      : 1;
		shape_run(s, i, want, rest);
	}
}
//the second pointer gets to the pi's wptr : what was written is sent there , the access is a slow one
static void t_device()
{
	static end_s a, b;
	static irx* X = irx_new();
	shape s = plain(6, 40);
	s.w[2] = W_TWO;
	made q;
	std::vector<u32> c = gen(s);
	//(it stays where it is)
	for (u32& x : c)
		if (x == DI(14, 6, 6, 4))
			x = DI(14, 6, 6, 0);
	CHECK(make(q, c, P_CODE, 0, true) && nt_n[NTW_OK] == 1);
	for (u32 way = 0; way < 2 + NGC_JIT_A32 && q.ok; way++)
	{
		data(s, 5);
		pipe(12);
		regs(s, 0);
		gc_ctx()->gpr[6] = 0xCC003014;
		if (!way)
			CHECK(by_interp());
		else if (way == 1)
		{
			CHECK(irint_run(*X, q.f) == EK_RET);
			gc_ctx()->pc = P_STOP;
		}
#if NGC_JIT_A32
		else
			CHECK(run(q, P_CODE, 0, &s, false));
#endif
		take(way ? b : a);
		if (way)
		{
			const u32 k = claims(b);
			CHECK(same(a, b) && k != ~0u && !gc_ctx()->NT_CTX);
		}
	}
	unmake(q);
}
//no room in the ring : the third of three large ones
static void t_full()
{
	static end_s a, b;
	static irx* X = irx_new();
	const shape s = plain(3, 2900);
	made q;
	CHECK(make(q, gen(s), P_CODE, 0, true));
	for (u32 way = 0; way < 2 + NGC_JIT_A32 && q.ok; way++)
	{
		data(s, 9);
		//(from the ring's start : two fit , wherever the tests before have left it)
		gx_nt.w = 0;
		pipe(4);
		for (u32 k = 0; k < 3; k++)
		{
			regs(s, 0);
			if (!way)
				CHECK(by_interp());
			else if (way == 1)
			{
				CHECK(irint_run(*X, q.f) == EK_RET);
				gc_ctx()->pc = P_STOP;
			}
#if NGC_JIT_A32
			else
				CHECK(run(q, P_CODE, 0, &s, false));
#endif
		}
		take(way ? b : a);
		if (way)
			CHECK(same(a, b) && gx_nt.made - made_ == 2 && claims(b) == 2 * s.n);
	}
	unmake(q);
}
static bool valid(const char* t)
{
	nfn g;
	nfn_init(g, ar2);
	if (!nir_parse(g, t, err, sizeof(err)))
	{
		printf("  parse: %s\n", err);
		CHECK(false);
		return true;
	}
	cfg_build(g);
	return nir_validate(g, err, sizeof(err));
}
//the line w/ a in txt : gone , or again in front of the one w/ to
static bool broken(const char* a, const char* to)
{
	const std::string t = txt;
	const size_t at = t.find(a);
	CHECK(at != std::string::npos);
	if (at == std::string::npos)
		return true;
	const size_t b = t.rfind('\n', at) + 1, e = t.find('\n', at) + 1;
	std::string l = t.substr(b, e - b), u = t.substr(0, b) + t.substr(e);
	if (to)
	{
		const size_t x = u.rfind('\n', u.find(to)) + 1;
		u.insert(x, l);
	}
	const bool ok = valid(u.c_str());
	if (ok || !strstr(err, "note"))
		printf("  %s : %s\n", a, ok ? "nobody minds" : err);
	return !ok && strstr(err, "note");
}
//.. w/ b in a's place
static bool other(const char* a, const char* b)
{
	std::string t = txt;
	const size_t at = t.find(a);
	CHECK(at != std::string::npos);
	if (at == std::string::npos)
		return true;
	t.replace(at, strlen(a), b);
	const bool ok = valid(t.c_str());
	if (ok || !strstr(err, "note"))
		printf("  %s : %s\n", b, ok ? "nobody minds" : err);
	return !ok && strstr(err, "note");
}
static u32 bits_, by_, rows_;
//each bit of the words of a note's rows : another one is refused
static void spoil(const nfn& f, const av_code& c)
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
			if (f.n[id].op >= OP_a32_ntopen && f.n[id].op <= OP_a32_ntend)
			{
				rows_++;
				for (u32 a = at; a < to; a += 4)
					for (u32 k = 0; k < 32; k++)
					{
						u32 w;
						memcpy(&w, &p[a - c.at], 4);
						ad_insn in;
						const bool is = ad_decode(w, &in);
						//(flags nobody asks for , 0 turned , + 0 is as good as - 0 for an eq)
						if (is && in.op == AI_DP && (k == 20 || (!(w & 0xFF) && (w >> 25 & 1) && ((k >= 8 && k < 12) || ((w >> 21 & 15) == 10 && k == 21)))))
							continue;
						//(where a bl goes : asked where the image is linked . r0 is there already , or nobody's yet)
						if ((w >> 24 == 0xEB && k < 24) || (is && in.op == AI_LDR && f.n[id].op == OP_a32_ntopen && !in.d))
							continue;
						p[a - c.at + k / 8] ^= 1 << (k & 7);
						bits_++;
						if (av_check(f, x, e, sizeof(e)) && by_++ < 8)
							printf("  note : row %u , + %u , %08X , bit %u : nobody minds\n", f.n[id].op - OP_a32_ntopen, a - at, w, k);
						p[a - c.at + k / 8] ^= 1 << (k & 7);
					}
			}
			at = to;
		}
	av_tap = was;
}
static void t_broken()
{
	made q;
	shape s = plain(9, 40);
	s.w[1] = W_TWO;
	av_tap = { 0, spoil, 0 };
	CHECK(make(q, gen(s), P_CODE, 0, false));
	av_tap = { 0, 0, 0 };
	unmake(q);
	CHECK(rows_ == 3 && bits_ > 300 && !by_);
	CHECK(valid(txt));
	CHECK(broken(" = nt_put ", 0));
	CHECK(broken(" = nt_end", 0));
	CHECK(broken(" = nt_open ", 0));
	CHECK(broken(" = nt_put ", " = cbr "));
	CHECK(other("aux=0x24", "aux=0x28"));
	CHECK(other("aux=0x24", "aux=0x26"));
	printf("  aot_note : %u bits of the rows' code changed , %u not seen\n", bits_, by_);
	//w/o the pass
	CHECK(make(q, gen(s), P_CODE, ANP_NOTE, false) && !nt_n[NTW_OK] && !strstr(txt, "nt_"));
	unmake(q);
}

//---- fn ADDR nonote ----
//two such functions , called by a third : the text of the three , loops that went w/o notes by the line
static std::string three(const char* cfg, u64 nopass, u32* off)
{
	const std::vector<u32> g = gen(plain(9, 40));
	std::vector<u32> c = { 18u << 26 | 12 | 1, 18u << 26 | (8 + 4 * (u32)g.size()) | 1, 18u << 26 };
	c.insert(c.end(), g.begin(), g.end());
	c.insert(c.end(), g.begin(), g.end());
	for (u32 i = 0; i < c.size(); i++)
		g_w32(PA(P_CODE) + 4 * i, c[i]);
	aot_config k;
	aot_prog p;
	aot_config_init(k);
	CHECK(aot_config_parse(k, cfg, err, sizeof(err)));
	k.nopass |= nopass;
	aot_prog_init(p, &k);
	aot_sect& s = av_add(p.sect);
	s.addr = p.entry = P_CODE;
	s.size = 4 * (u32)c.size();
	s.kind = AX_TEXT;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
	CHECK(!p.cfg_bad && aot_nbase(p) == 3);
	std::string t;
	nfn f;
	f.ar = ar;
	for (u32 i = 0; i < 3 && i < aot_nbase(p); i++)
	{
		CHECK(aot_ir(f, p, i, 0, AIR_AFTER, err, sizeof(err)) || !printf("  %s\n", err));
		off[i] = p.fn[i].sum.nonote = aot_cur.nonote;
		CHECK(aot_ir_final(f, err, sizeof(err), aot_cur.nopass) || !printf("  %s\n", err));
		nir_print(f, txt, sizeof(txt));
		t += txt;
		t += '\1';
	}
	aot_nonote_say(p, false);
	aot_prog_free(p);
	aot_config_free(k);
	return t;
}
static std::string part(const std::string& t, u32 i)
{
	size_t a = 0;
	while (i--)
		a = t.find('\1', a) + 1;
	return t.substr(a, t.find('\1', a) - a);
}
static void t_nonote()
{
	char cfg[128];
	made q, r;
	snprintf(cfg, sizeof(cfg), "fn %08X nonote\n", P_CODE);
	//the bytes of nopass note
	const std::vector<u32> c = gen(plain(9, 40));
	CHECK(make(r, c, P_CODE, ANP_NOTE, false) && make(q, c, P_CODE, 0, false, cfg));
	CHECK(nt_n[NTW_OFF] == 1 && !nt_n[NTW_OK] && !strstr(txt, "nt_"));
	CHECK(q.m.c.len == r.m.c.len && q.m.relo.n == r.m.relo.n && (NGC_JIT_A32 || !memcmp(q.code, r.code, q.m.c.len)));
	unmake(q);
	unmake(r);
	//nothing to leave out there
	shape s = plain(9, 40);
	s.bad = B_STORE;
	CHECK(make(q, gen(s), P_CODE, 0, false, cfg) && !nt_n[NTW_OFF] && !nt_n[NTW_OK]);
	unmake(q);
	//of two such functions one
	u32 n[3];
	const u32 two = P_CODE + 12 + 4 * (u32)c.size();
	const std::string all = three("", 0, n), no = three("", ANP_NOTE, n);
	CHECK(!n[0] && !n[1] && !n[2]);
	snprintf(cfg, sizeof(cfg), "fn %08X nonote\nfn %08X nonote\n", two, P_CODE);
	const std::string one = three(cfg, 0, n);
	CHECK(!n[0] && !n[1] && n[2] == 1);
	CHECK(part(one, 0) == part(all, 0) && part(one, 1) == part(all, 1) && part(one, 2) == part(no, 2));
	CHECK(strstr(part(one, 1).c_str(), "ntopen") && !strstr(part(one, 2).c_str(), "nto") && part(all, 2) != part(no, 2));
	three(cfg, ANP_NOTE, n);
	CHECK(!n[2]);
}

#if NGC_JIT_A32
//---- for gx_note ----
static std::map<u64, made*> kept_;
static u32 cleft_, cruns_;
static bool at_times()
{
	gc_ctx()->snext = gc_ctx()->scyc + (rn(4) ? rn(4) ? 1u << 20 : rn(200) : 0);
	const bool l = !rn(10);
	cleft_ += l;
	return l;
}
static void quit()
{
	for (auto& k : kept_)
	{
		unmake(*k.second);
		delete k.second;
	}
	kept_.clear();
}
bool nt_code_run(const u8* b, u32 n, u32 pass, u32 rest, const u16* ix, u32 seed)
{
	gc_context* c = gc_ctx();
	if (pass & 3 || pass < 12 || pass > NT_PASS || !n)
		return false;
	//(one number is one vertex ?)
	std::map<u32, u32> first;
	for (u32 i = 0; i < n; i++)
	{
		const auto f = first.insert({ ix[i], i });
		for (u32 k = 0; k < pass; k++)
			if (ix[i] == NT_NONE || (!(rest >> k / 4 & 1) && b[i * pass + k] != b[f.first->second * pass + k]))
				return false;
	}
	c->msr |= 0x2000;
	c->fpscr = 0;
	mtag_update();
	shape s = plain(pass / 4, n);
	for (u32 k = 0; k < s.nw; k++)
		s.w[k] = rest >> k & 1 ? (u8)W_TWO : (u8)W_TAB;
	const bool f0 = jit_fp_fast, v0 = jit_debug.validate, b0 = jit_board;
	const u8 fm = rt_fm_on;
	jit_fp_fast = jit_debug.validate = jit_board = true;
	rt_fm_on = 1;
	nir_arena* const a0 = ar;
	ar = nir_arena_new();
	made*& q = kept_[(u64)pass << 32 | rest];
	const u32 pc = P_CODE + 0x400 * (pass / 4);
	const std::vector<u32> code = gen(s);
	if (!q)
	{
		q = new made;
		CHECK(make(*q, code, pc, 0, false));
	}
	for (u32 i = 0; i < code.size(); i++)
		g_w32(PA(pc) + 4 * i, code[i]);
	nir_arena_free(ar);
	ar = a0;
	for (u32 i = 0, t = 0; i < n; i++)
	{
		g_w16(PA(P_LIST) + 2 * i, ix[i]);
		for (u32 k = 0; k < pass; k++)
			if (rest >> k / 4 & 1)
				g_w8(PA(P_TWO) + t++, b[i * pass + k]);
			else
				g_w8(PA(P_TAB) + ix[i] * pass + k, b[i * pass + k]);
	}
	const gc_context keep = *c;
	regs(s, 0);
	c->pc = c->npc = pc;
	rs_ = seed;
	c->snext = c->scyc + (rn(3) ? 1u << 20 : rn(3000));
	bool (*const t0)() = an_time;
	an_time = at_times;
	cruns_++;
	u32 k = 0;
	while (q->ok && c->pc != P_STOP && k++ < 100000)
		if (!an_run(q->m) || !rn(3))
			if (c->pc != P_STOP)
				irint_interp_blk();
	CHECK(c->pc == P_STOP && !c->NT_CTX);
	an_time = t0;
	memcpy(c->gpr, keep.gpr, sizeof(c->gpr));
	c->pc = c->npc = keep.pc;
	c->scyc = keep.scyc;
	c->snext = keep.snext;
	jit_fp_fast = f0;
	jit_debug.validate = v0;
	jit_board = b0;
	rt_fm_on = fm;
	return true;
}
void nt_code_begin()
{
	fails = 0;
	cleft_ = cruns_ = 0;
}
u32 nt_code_end(u32* loops, u32* left)
{
	*loops = cruns_;
	*left = cleft_;
	quit();
	return (u32)fails;
}
#endif

static int t_aot_note()
{
	fails = 0;
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board, rx = gc_cfg.gx_relaxed, il = gc_cfg.gx_inline;
	const u8 fm0 = rt_fm_on;
	gc_cfg.gx_relaxed = true;
	gxt_mode(false, FIFO, FSZ);
	gc_ctx()->msr |= 0x2000;
	gc_ctx()->fpscr = 0;
	mtag_update();
	jit_fp_fast = jit_debug.validate = jit_board = true;
	rt_fm_on = 1;
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	t_broken();
	t_nonote();
	t_shapes();
	t_random();
	t_device();
	t_full();
	printf("  aot_note : %u loops , %u runs , %u left in the middle , %u notes , %u passes held\n", loops_, runs_, left_, notes_, held_);
	CHECK(left_ && held_);
#if NGC_JIT_A32
	printf("  aot_note : as code entered %u times in the middle\n", mid_);
	CHECK(mid_);
#endif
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
UNIT_TEST(aot_note, t_aot_note);
#endif
