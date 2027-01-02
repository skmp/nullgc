//an access that wasn't ram becomes a branch to a stub (gc/aot/aot_patch.h) : each form the emitter has . everywhere : the stub's words are
//ones the checker's decoder knows , its branches stay in it or go where they may . on arm : the same access from the same state by the fault
//and by the stub , whatever it met first : registers , flags , the clock , the context , what is in memory
#include "unit.h"
#if NGC_AOT
#include "gc/aot/aot_a32_dec.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_patch.h"
#include "gc/cpu_if.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/jit.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/mem.h"
#include "gc/sched.h"
#undef spr
#include <setjmp.h>
#include <string>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- the forms ----
struct form
{
	std::string n;
	u32 w, rn, d;//the lowest address it reaches is rn's + d , or (rx) r11 - rn
	bool rx;
};
static std::vector<form> F;
static u32 seed = 4711;
static u32 rn(u32 n)
{
	return (seed = seed * 1664525 + 1013904223) / 65536 % n;
}
static u32 word_(void (*e)(cbuf& c, u32 r, u32 b, s32 o), u32 r, u32 b, s32 o)
{
	u8 t[8];
	cbuf c;
	cb_init(c, t, sizeof(t), 0);
	e(c, r, b, o);
	verify(c.len == 4 && !c.oflow);
	return cb_get32(c, 0);
}
static void forms()
{
	F.clear();
	static const struct
	{
		const char* n;
		void (*e)(cbuf& c, u32 r, u32 b, s32 o);
		u8 k;//0 : any gpr , 1 : the first of two , 2 : s , 3 : d , any
		s16 o0, o1;
	} k[] = {
		{ "ldr", [](cbuf& c, u32 r, u32 b, s32 o) { a_ldr(c, r, b, o); }, 0, -4095, 4095 },
		{ "str", [](cbuf& c, u32 r, u32 b, s32 o) { a_str(c, r, b, o); }, 0, -4095, 4095 },
		{ "ldrb", [](cbuf& c, u32 r, u32 b, s32 o) { a_ldrb(c, r, b, o); }, 0, -4095, 4095 },
		{ "strb", [](cbuf& c, u32 r, u32 b, s32 o) { a_strb(c, r, b, o); }, 0, -4095, 4095 },
		{ "ldrh", [](cbuf& c, u32 r, u32 b, s32 o) { a_ldrh(c, r, b, o); }, 0, -255, 255 },
		{ "strh", [](cbuf& c, u32 r, u32 b, s32 o) { a_strh(c, r, b, o); }, 0, -255, 255 },
		{ "ldrsh", [](cbuf& c, u32 r, u32 b, s32 o) { a_ldrsh(c, r, b, o); }, 0, -255, 255 },
		{ "ldrd", [](cbuf& c, u32 r, u32 b, s32 o) { a_ldrd(c, r, b, o); }, 1, -255, 255 },
		{ "strd", [](cbuf& c, u32 r, u32 b, s32 o) { a_strd(c, r, b, o); }, 1, -255, 255 },
		{ "vldr.s", [](cbuf& c, u32 r, u32 b, s32 o) { a_vldr_s(c, r, b, o); }, 2, -255, 255 },
		{ "vstr.s", [](cbuf& c, u32 r, u32 b, s32 o) { a_vstr_s(c, r, b, o); }, 2, -255, 255 },
		{ "vldr.d", [](cbuf& c, u32 r, u32 b, s32 o) { a_vldr(c, r, b, o); }, 3, -255, 255 },
		{ "vstr.d", [](cbuf& c, u32 r, u32 b, s32 o) { a_vstr(c, r, b, o); }, 3, -255, 255 },
		{ "ldr.x", [](cbuf& c, u32 r, u32 b, s32) { a_ldr(c, r, A32_BASE, a_ixn(b)); }, 0, 1, 1 },
		{ "str.x", [](cbuf& c, u32 r, u32 b, s32) { a_str(c, r, A32_BASE, a_ixn(b)); }, 0, 1, 1 },
		{ "vld1", [](cbuf& c, u32 r, u32 b, s32) { a_vld1(c, r, b); }, 3, 0, 0 },
		{ "vst1", [](cbuf& c, u32 r, u32 b, s32) { a_vst1(c, r, b); }, 3, 0, 0 },
		{ "vst1.s", [](cbuf& c, u32 r, u32 b, s32) { a_vst1x(c, r, b); }, 2, 0, 0 },
		{ "vst1.s hi", [](cbuf& c, u32 r, u32 b, s32) { a_vst1x(c, r + 32, b); }, 2, 0, 0 },
		{ "vld1.s", [](cbuf& c, u32 r, u32 b, s32) { a_vld1x(c, 2 * r + (r & 1), b); }, 2, 0, 0 },
		{ "vld1 []", [](cbuf& c, u32 r, u32 b, s32) { a_vld1d(c, r, b); }, 3, 0, 0 },
		{ "vld1 x2", [](cbuf& c, u32 r, u32 b, s32) { a_vld1n(c, r & 15, 2, b); }, 3, 0, 0 },
		{ "vld1 x3", [](cbuf& c, u32 r, u32 b, s32) { a_vld1n(c, r & 15, 3, b); }, 3, 0, 0 },
		{ "vld1 x4", [](cbuf& c, u32 r, u32 b, s32) { a_vld1n(c, 27, 4, b); }, 3, 0, 0 },
	};
	for (const auto& e : k)
		for (u32 i = 0; i < 4; i++)
		{
			static const u8 g[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 14 };
			const u32 b = i == 3 ? 12u : g[rn(12)], ld = strstr(e.n, "ld") != 0;
			u32 r = e.k == 0 ? g[rn(12)] : e.k == 1 ? 2 * rn(5)
			                                        : rn(32);
			//(a load may be over its address , a store of it isn't worth much but may be)
			if (e.k == 1 && b - r < 2)
				r = (r + 2) % 10;
			if (i == 2 && e.k == 0 && ld)
				r = b;
			s32 o = i == 0 ? 4 : i == 1 ? 0
			                            : (s32)rn((u32)(e.o1 - e.o0 + 1)) + e.o0;
			o = o < e.o0 ? e.o0 : o > e.o1   ? e.o1
			                      : e.k >= 2 ? o & ~3
			                                 : o;
			const bool rx = e.n[strlen(e.n) - 1] == 'x';
			char t[64];
			snprintf(t, sizeof(t), "%s %u , r%u , %d", e.n, r, b, rx ? 0 : o);
			F.push_back({ t, word_(e.e, r, b, o), b, rx ? 0 : (u32)o, rx });
		}
}
//---- who wants the flags ----
static void t_dead()
{
	//a line : what stands in front of a cmp , and may
	static const u32 no[] = { 0xE1A00000, 0xE3012345, 0xE3412345, 0xE16F1F12, 0xE0910002, 0xE0010392, 0xE1D120B4, 0xE5912000, 0xE7912002, 0xE6EF1072, 0xE7E01051, 0xE8911111, 0xE92D4010, 0xEE300A01, 0xED910A00, 0xF2000D40, 0xF421078F, 0xF5D1F000, 0xEA0000FE };
	//.. and what reads one , leaves one as it was , or goes somewhere
	static const u32 yes[] = { 0x05912000, 0xE0A10002, 0xE2C10000, 0xE1A00061, 0xE7912062, 0xE10F0000, 0xE128F000, 0xE12FFF1E, 0xE12FFF31, 0xE1110002, 0xE1B00001, 0xE0110392, 0xE591F000, 0xE8918001, 0xEAFFFFF0, 0xEA000001, 0xEB000001, 0xE681FFB2, 0xE1A0F00E, 0xE28FF004, 0xEF000000, 0xEE070F15, 0xE7F000F0 };
	const auto dead = [](u32 a, u32 b) {
		static u8 t[1024];
		memcpy(t, &a, 4);
		memcpy(t + 4, &b, 4);
		return ap_dead(t, t + 8, t + sizeof(t));
	};
	for (const u32 w : no)
	{
		//(adds is one that makes them)
		const bool ok = w == 0xE0910002 ? dead(w, 0) : dead(w, 0xE3510000) && dead(w, 0xEEF1FA10) && !dead(w, 0xE1A00000) && !dead(w, 0x0A000001);
		if (!ok)
			printf("  aot_patch : %08X keeps the flags\n", w);
		CHECK(ok);
	}
	for (const u32 w : yes)
	{
		if (dead(w, 0xE3510000))
			printf("  aot_patch : %08X wants the flags\n", w);
		CHECK(!dead(w, 0xE3510000));
	}
}
//---- their words ----
static void t_words()
{
	u32 most = 0, bad = 0, n = 0;
	for (const form& f : F)
		for (u32 v = 0; v < 16; v++)
		{
			u8 b[AP_SLOT];
			cbuf c;
			cb_init(c, b, sizeof(b), 0x10200000);
			const ap_acc a = ap_decode(f.w);
			const ap_site s = { f.w, 0x10000004, 0x101FFF00, (v & 1) != 0, (v & 2) != 0, (v & 4) != 0, (v & 8) != 0, 0x20304058 };
			bool ok = ap_stub(c, a, s);
			u32 back = 0, call = 0, own = 0, pop = 0, push = 0;
			for (u32 i = 0; i < c.len && ok; i += 4, n++)
			{
				ad_insn x;
				const u32 w = cb_get32(c, i);
				if (!ad_decode(w, &x))
				{
					//(the access itself , a form of the jit's alone)
					ok = w == f.w && !strncmp(f.n.c_str(), "strd", 4);
					own++;
					continue;
				}
				const u32 to = (u32)c.at + i + 8 + x.imm - 8;//(from the insn on)
				own += w == f.w;
				if (x.op == AI_B)
				{
					back += to == s.on;
					ok = to == s.on || (x.cc != 14 && to > c.at + i && to < c.at + c.len);
				}
				else if (x.op == AI_BL)
					call += to == s.common, ok = to == s.common;
				push += x.op == AI_STM;
				pop += x.op == AI_LDM;
				ok &= x.op != AI_BX && x.op != AI_BLX && x.op != AI_UDF;
			}
			const u32 ways = v & 4 ? 0 : 1 + ((v & 1) && !a.ld && (a.k == 1 || (a.fp && a.k == 2)));
			ok &= back == 1 + ways && call == 1 && push == (ways ? 1u : 0u) && pop == (ways ? 1 + ways : 0) && own == (ways && ((a.k == 1 && !a.fp) || f.w >> 28 == 15) ? 1u : 0u);
			most = std::max(most, c.len);
			if (!ok && !bad++)
				printf("  aot_patch : %s , %u : %u bytes , %u back , %u calls , %u push , %u pop\n", f.n.c_str(), v, c.len, back, call, push, pop);
		}
	CHECK(!bad && most <= AP_SLOT);
	//what isn't an access , or none of ours
	for (const u32 w : { 0xE1A00000u, 0x05912000u, 0xE5B12004u, 0xE4912004u, 0xE8911111u, 0xEA000000u, 0xE7F000F0u, 0xE7910062u, 0xF4210A8Du })
		CHECK(!ap_decode(w).ok);
	u8 b[AP_SLOT];
	cbuf c;
	cb_init(c, b, sizeof(b), 0);
	CHECK(!ap_stub(c, ap_decode(0xE59D0000), { 0xE59D0000, 0, 0, false, false, false, false, 0 }));
	t_dead();
	printf("  aot_patch : %u forms , %u words , a stub has %u bytes at most\n", (u32)F.size(), n, most);
}

#if NGC_JIT_HOST && NGC_JIT_A32
//---- a program of its own ---- the fault stub , a way in and out that takes all registers , each form some times
#define COPIES 8
static an_mod M;
static std::vector<u8> code;
static std::vector<af_rel> rel;
static std::vector<char> names;
static std::vector<u32> flt;
static af_info info;
static af_fn fn;
static aot_mod mod;
static u32 in_at, at0;
static char err[256];
static bool make(const form& f, bool pos, u8 said, bool dead = false)
{
	aot_stop();
	code.assign(16384, 0);
	an_init(M, code.data(), (u32)code.size(), 0);
	an_cstubs(M);
	cbuf& c = M.c;
	//in(an_regs* , code , an_regs*)
	in_at = c.len;
	a_push(c, 0x4FF8);
	a_vpush(c, 8, 8);
	a_str_pre(c, A_R2, A_SP, -8);
	a_str_pre(c, A_R1, A_SP, -8);
	a_add(c, A_R3, A_R0, a_imm(72));
	a_vldm(c, A_R3, AM_IA, true, 0, 16);
	a_vldm(c, A_R3, AM_IA, false, 16, 16);
	a_ldr(c, A_R3, A_R0, 64);
	a_msr(c, A_R3);
	a_ldr(c, A_LR, A_R0, 4 * A_LR);
	a_ldm(c, A_R0, AM_IA, false, 0x1FFF);
	a_ldr_post(c, A_PC, A_SP, 8);
	const u32 out = c.len;
	a_push(c, 0x5FFF);
	a_ldr(c, A_R0, A_SP, 56);
	a_mrs(c, A_R1);
	a_str(c, A_R1, A_R0, 64);
	a_add(c, A_R1, A_R0, a_imm(72));
	a_vstm(c, A_R1, AM_IA, true, 0, 16);
	a_vstm(c, A_R1, AM_IA, false, 16, 16);
	a_ldm(c, A_SP, AM_IA, true, 0x1FFE);
	a_stm(c, A_R0, AM_IA, false, 0x1FFE);
	a_ldm(c, A_SP, AM_IA, true, 6);
	a_str(c, A_R1, A_R0, 48);
	a_str(c, A_R2, A_R0, 56);
	a_add(c, A_SP, A_SP, a_imm(8));
	a_vpop(c, 8, 8);
	a_pop(c, 0x8FF8);
	at0 = c.len;
	//its records : as aot_build.cpp writes them
	std::vector<u8> r(8);
	const auto v7 = [&](u32 v) {
		for (; v > 127; v >>= 7)
			r.push_back((u8)(v | 128));
		r.push_back((u8)v);
	};
	for (u32 i = 0; i < COPIES; i++)
	{
		v7(i ? 3 : 0);
		v7(i ? 0 : 2 * 5);
		v7(2 * 2 * 7 | (pos || said));
		if (pos || said)
			r.push_back((u8)((pos ? A_R9 | AFX_POS | AFX_GO : 0) | (said ? AFX_SAID : 0)));
		if (pos)
			r.push_back(3);
		if (said)
			r.push_back(said);
		cb_u32(c, f.w);
		//cmp sp , #0 , or a nop (reads them , for all ap_dead knows)
		cb_u32(c, dead ? 0xE35D0000 : 0xE320F000);
		a_b(c, out);
	}
	verify(!c.oflow);
	const u32 n = (u32)r.size(), o[2] = { 8, n };
	memcpy(r.data(), o, 8);
	flt.assign((n + 3) / 4, 0);
	memcpy(flt.data(), r.data(), n);
	names.assign(1, 0);
	rel.clear();
	for (u32 i = 0; i < M.relo.n; i++)
	{
		const an_reloc& q = M.relo[i];
		verify(q.kind == AFR_CALL);
		cb_put32(c, q.at, 0xEB000000);
		rel.push_back({ q.at, (u32)(q.kind | names.size() << 8) });
		names.insert(names.end(), an_cfns[q.v].name, an_cfns[q.v].name + strlen(an_cfns[q.v].name) + 1);
	}
	memset(&info, 0, sizeof(info));
	info.image = info.cold = c.len;
	info.fault = M.fault;
	memset(&fn, 0, sizeof(fn));
	fn.at = at0;
	fn.len = c.len - at0;
	fn.pc = 0x80004000;
	memset(&mod, 0, sizeof(mod));
	mod.info = &info;
	mod.code = code.data();
	mod.rel = rel.data();
	mod.nrel = (u32)rel.size();
	mod.cnam = names.data();
	mod.ncnam = (u32)names.size();
	mod.fn = &fn;
	mod.nfn = 1;
	mod.flt = (const u8*)flt.data();
	mod.nflt = n;
	an_free(M);
	return aot_start(&mod, err, sizeof(err));
}
//---- a run ----
struct res
{
	an_regs R;
	gc_context c;
	u8 ram[5][64];
	u32 hw[2], lc[2];
	u64 end;//the clock as r10 has it
};
#define HW 0xCC006804u//(exi.mar0 , exi.len0 : they hold what is written)
#define FIFO 0x100000u
#define RING 0x200000u
#define RAMA 0x3000u
static const u32 kRam[5] = { FIFO, RING, RAMA, 0, RAM_SIZE - 64 };
static gc_context c0;
//how the pipe is : in gp_buf w/ some bytes , nearly full , in the ring
static void run(const form& f, u32 ea, u32 pipe, bool pos, u32 copy, u32 lot, res& o)
{
	seed = lot;
	*gc_ctx() = c0;
	gc_context* c = gc_ctx();
	mtag_update();
	for (const u32 a : kRam)
		for (u32 i = 0; i < 64; i += 4)
			g_w32(a + i, rn(65536) << 16 | rn(65536));
	WriteMem32(HW, 0x3F6A0040);
	WriteMem32(HW + 4, 0x01234560);
	WriteMem32(0xE0000100, 0x12345678);
	WriteMem32(0xE0000104, 0x9ABCDEF1);
	c->pi.fifo_base = FIFO;
	c->pi.fifo_end = FIFO + 0x1000;
	c->pi.fifo_wptr = FIFO;
	c->gp_fill = pipe == 0 ? rn(20) : 31;
	c->gp_lim = GP_BURST;
	if (pipe == 2)
	{
		c->gp_wptr = RING;
		c->gp_fill = GP_RING + RING + 3;
		c->gp_lim = GP_RING + RING + 0x1000;
	}
	an_regs R;
	for (u32& r : R.r)
		r = rn(65536) << 16 | rn(65536);
	for (u64& d : R.d)
		d = (u64)(rn(65536) << 16 | rn(65536)) << 32 | rn(65536) << 16 | rn(65536);
	const ap_acc a = ap_decode(f.w);
	const u32 b = (u32)(uintptr_t)mem_base, h = b + 4 - a.n * a.k - (ea & 0x7FFFFFFF);
	R.r[A32_BASE] = b;
	R.r[A_R9] = pos ? b - c->gp_fill : R.r[A_R9];
	R.r[f.rn] = f.rx ? b - h : h - f.d;
	R.r[A32_DC] = (u32)aot_clk_out(0);
	R.psr = rn(16) << 28 | 0x10;
	typedef void go(const an_regs*, const void*, an_regs*);
	const u8* const p = aot_image();
	memset((void*)&o, 0, sizeof(o));
	((go*)(uintptr_t)(p + in_at))(&R, p + at0 + 12 * copy, &o.R);
	o.end = aot_dcref - (u64)(s64)(s32)o.R.r[A32_DC];
	o.R.psr &= 0xF0000000;
	o.c = *c;
	if (pos && !c->gp_lim)
	{
		//(the code's next look)
		c->gp_fill = b - R.r[A_R9] + 3;
		gp_hold_end();
	}
	gp_settle();
	for (u32 i = 0; i < 5; i++)
		for (u32 k = 0; k < 64; k += 4)
		{
			const u32 v = g_r32(kRam[i] + k);
			memcpy(o.ram[i] + k, &v, 4);
		}
	for (u32 i = 0; i < 2; i++)
		o.hw[i] = ReadMem32(HW + 4 * i);
	for (u32 i = 0; i < 2; i++)
		o.lc[i] = ReadMem32(0xE0000100 + 4 * i);
}
static bool same(const form& f, const res& a, const res& b, u32 first, u32 ea)
{
	const char* w = 0;
	u32 at = 0;
	for (u32 i = 0; i < 15 && !w; i++)
		if (i != A32_DC && i != A_SP && a.R.r[i] != b.R.r[i])
			w = "register", at = i;
	for (u32 i = 0; i < 32 && !w; i++)
		if (a.R.d[i] != b.R.d[i])
			w = "d", at = i;
	if (!w && a.R.psr != b.R.psr)
		w = "the flags";
	if (!w && a.end != b.end)
		w = "the clock";
	//(who wasn't in C leaves the clock and the pc where they were)
	for (u32 i = 0; i < sizeof(gc_context) && !w; i++)
		if (((const u8*)&a.c)[i] != ((const u8*)&b.c)[i])
			w = "context", at = i;
	if (!w && (memcmp(a.ram, b.ram, sizeof(a.ram)) || memcmp(a.hw, b.hw, sizeof(a.hw)) || memcmp(a.lc, b.lc, sizeof(a.lc))))
		w = "memory";
	if (w)
		printf("  aot_patch : %s : first %08X , then %08X : %s %u isn't the fault's\n", f.n.c_str(), first, ea, w, at);
	return !w;
}
static jmp_buf out_;
static char told[300];
static void wrong(const char* t)
{
	snprintf(told, sizeof(told), "%s", t);
	longjmp(out_, 1);
}
//the stubs' bytes : nobody writes there once they are made
static std::vector<u8> stubs()
{
	const u8* const p = aot_image() + ((aot_pieces()->hi + 63) & ~63u);
	return std::vector<u8>(p, p + AP_HEAD + COPIES * AP_SLOT);
}
static void t_runs()
{
	u32 bad = 0, n = 0;
	c0 = *gc_ctx();
	//(an access is charged some cycles ahead : not from before 0)
	c0.scyc += 1200;
	static res a, b;
	for (u32 nf = 0; nf < F.size(); nf++)
	{
		const form& f = F[nf];
		const ap_acc q = ap_decode(f.w);
		const u32 by = q.n * q.k, part = by == 1 || nf % 4 ? 0 : q.fp || q.k > 1 ? (by == 4 ? 0 : 4)
		                                                                         : by / 2;
		for (u32 pos = 0; pos < 2; pos++)
		{
			//(r9 has the pipe's position)
			if (pos && (f.rn == A_R9 || (!q.fp && A_R9 - q.r < q.k)))
				continue;
			for (const u32 first : { HW, 0xCC008000u })
			{
				if (q.ld && first == 0xCC008000)
					continue;
				if (!make(f, pos, 0, nf & 1))
				{
					printf("  aot_patch : %s\n", err);
					bad++;
					break;
				}
				u32 copy = 0;
				run(f, first, 0, pos, copy++, 99, a);
				if (aot_n.faults != 1)
					printf("  aot_patch : %s : no fault\n", f.n.c_str()), bad++;
				for (const u32 ea : { HW, 0xCC008000u, 0x80003000u, 0xC0003004u, 0xE0000100u, 0x80000000 + RAM_SIZE - part, 0xCC008004u, 0x80000000u + RAM_SIZE - by, 0x80003001u })
				{
					if ((q.ld && ea >> 12 == 0xCC008) || (!part && ea == 0x80000000 + RAM_SIZE))
						continue;
					for (u32 pipe = 0; pipe < (ea >> 12 == 0xCC008 ? 3u : 1u) && !bad; pipe++, n++)
					{
						const bool ram = ea - 0x80000000 + by <= RAM_SIZE, in = ram || (ea == 0xCC008000 && !pos && pipe != 1 && q.k <= (q.fp ? 2 : 1));
						if (copy == COPIES)
						{
							//(a new one has met something first again)
							copy = 1;
							if (!make(f, pos, 0, nf & 1))
								bad++;
							run(f, first, 0, pos, 0, 99, a);
						}
						const bool odd = (ea & 3) && f.w >> 28 != 15 && (q.fp || q.k > 1);
						const u64 m0 = aot_n.met, f0 = aot_n.faults;
						run(f, ea, pipe, pos, copy++, 1000 + n, a);
						const u64 f1 = aot_n.faults;
						const std::vector<u8> was = stubs();
						run(f, ea, pipe, pos, 0, 1000 + n, b);
						if (was != stubs())
							printf("  aot_patch : %s : %08X : it writes where the stubs' code is\n", f.n.c_str(), ea), bad++;
						if (in)
						{
							b.c.pc = a.c.pc;
							b.c.npc = a.c.npc;
							b.c.scyc = a.c.scyc;
							b.c.exc_taken = a.c.exc_taken;
							memcpy(&b.c.AN_TCYC, &a.c.AN_TCYC, 16);
							//(C has put the pipe's rest aside)
							if (odd && pos && f1 != f0)
								b.c = a.c;
						}
						bad += !same(f, a, b, first, ea);
						if ((f1 != f0 + !ram && !odd) || aot_n.faults != f1 || aot_n.met != m0 + !in)
							printf("  aot_patch : %s : %08X : %u faults , %u by C\n", f.n.c_str(), ea, (u32)(f1 - f0), (u32)(aot_n.met - m0)), bad++;
					}
				}
			}
		}
	}
	printf("  aot_patch : %u runs by a fault and by a stub , %u bad\n", n, bad);
	CHECK(!bad);
	//no room for a third one , one that has to be ram : the end , nothing is patched
	const u32 max = aot_met_max;
	aot_wrong_fn = wrong;
	aot_met_max = 2;
	CHECK(make(F[0], false, 0));
	static u32 k;
	told[0] = 0;
	k = 0;
	if (!setjmp(out_))
		for (; k < 4; k++)
			run(F[0], HW, 0, false, k, 1, a);
	CHECK(k == 2 && strstr(told, "no room for one more : access 80004014 mixed\n"));
	aot_met_max = max;
	for (const u8 said : { (u8)AFL_SAID, (u8)AFL_MOVED })
	{
		CHECK(make(F[0], false, said));
		told[0] = 0;
		const u32 w = *(const u32*)(aot_image() + at0);
		if (!setjmp(out_))
			run(F[0], HW, 0, false, 0, 1, a);
		CHECK(strstr(told, said == AFL_SAID ? "access 80004014 ram (or fastmem for its function) . it is wrong\n" : "the config needs : access 80004014 mixed\n") && w == *(const u32*)(aot_image() + at0));
	}
	aot_wrong_fn = 0;
	aot_stop();
	*gc_ctx() = c0;
}
#endif

static int t_patch()
{
	fails = 0;
	forms();
	t_words();
#if NGC_JIT_HOST && NGC_JIT_A32
	const gc_context keep = *gc_ctx();
	const u8 fm0 = rt_fm_on;
	const bool il0 = gc_cfg.gx_inline, ap = jit_board;
	cpu_if* const jt = GetJit();
	const bool own = cpu != jt;
	if (own && !jt->init())
	{
		CHECK(false);
		return fails;
	}
	jit_board = true;
	gc_cfg.gx_inline = false;
	gc_reset(0x80004000);
	gc_ctx()->spr_hid2 |= 0x10000000;//hid2[lce]
	t_runs();
	gc_reset(0x80004000);
	gc_cfg.gx_inline = il0;
	jit_board = ap;
	if (own)
		jt->term();
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_update();
#endif
	return fails;
}
UNIT_TEST(aot_patch, t_patch);
#endif
