//the ways in (docs/dynarec/AOT-FILE.md 5) : random programs (aot_fuzz.h) left at each look at the time in turn and entered again right there ,
//joined , by side blocks alone (an_nojoin) , w/o the pointers' tests (an_noram) ; each place has a way in .
//NGC_AS_N=<n> programs of each kind , NGC_AS_BASE=<n> the first one less 1 , NGC_AS_KIND
#include "unit.h"
#if NGC_AOT
#include "aot_fuzz.h"
#include "gc/aot/aot_conv.h"
#include "gc/aot/aot_nat.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/mem.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/spr.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"
#include "jit_fuzz.h"
#if NGC_JIT_A32
#include <sys/mman.h>
#endif

//a small program at 80004000
static aot_config cfg;
static aot_prog p;
static void small(const u32* code, u32 n, u32 data = 0, const char* lines = "nopass inline\n")//data : a word there , in a section of its own ; lines : the config's (each function is one : it is about calls)
{
	const u32 pc = 0x80004000;
	for (u32 i = 0; i < n; i++)
		g_w32((pc & 0x01FFFFFF) + 4 * i, code[i]);
	aot_config_init(cfg);
	static char why[256];
	verify(aot_config_parse(cfg, lines, why, sizeof(why)));
	aot_prog_init(p, &cfg);
	aot_sect& s = av_add(p.sect);
	s.addr = pc;
	s.size = 4 * n;
	s.kind = AX_TEXT;
	if (data)
	{
		aot_sect& d = av_add(p.sect);
		d.addr = data;
		d.size = 4;
		d.kind = AX_DATA;
	}
	p.entry = pc;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.want = ss_all();
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
}
#if NGC_JIT_A32
//all of it but the function at no
static bool made(an_mod& m, void* x, u32 n, u32 no)
{
	an_init(m, (u8*)x, 1 << 16, (u64)(uintptr_t)x);
	nir_arena* const ar = nir_arena_new();
	char err[256] = "";
	bool ok = true;
	for (u32 i = 0; i < p.fn.n && ok; i++)
	{
		nfn f;
		f.ar = ar;
		ok = p.fn[i].pc == no || (aot_ir(f, p, p.fn[i].base, p.fn[i].var, AIR_AFTER, err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), aot_cur.nopass) && an_add(m, f, p.fn[i].var));
	}
	ok = ok && an_sides(m, p, AIR_AFTER, AOT_NONE, err, sizeof(err)) && an_link(m, 0x80004000, n);
	if (!ok)
		printf("  aot_side : %s %s\n", err, m.why);
	__builtin___clear_cache((char*)x, (char*)x + m.c.len);
	nir_arena_free(ar);
	return ok;
}
static u32 look_, leave_;//looks at the time , which one leaves
static bool side_time()
{
	gc_ctx()->snext = gc_ctx()->scyc;
	return ++look_ == leave_;
}
#endif
//a function entered by the dispatcher behind a call of its , it goes on in a third that isn't in the code and is only told its lr : the
//context has the lr from the guest's stack then , not the one the call left there
static int t_told()
{
	int bad = 0;
	static const u32 code[] = {
		0x7C0802A6, 0x90010004, 0x9421FFF0, 0x4800001D, 0x48000039, 0x80010014, 0x38210010, 0x7C0803A6, 0x4E800020,//80004000 : its lr to the stack , bl f , bl g , blr
		0x60000000,
		0x7C0802A6, 0x90010004, 0x9421FFF0, 0x4800003D, 0x80010014, 0x38210010, 0x7C0803A6, 0x48000004,//80004028 f : bl h , b g
		0x7C0802A6, 0x90010004, 0x9421FFF0, 0x4800001D, 0x80010014, 0x38210010, 0x7C0803A6, 0x4E800020,//80004048 g : bl h , blr
		0x60000000, 0x60000000,
		0x38630010, 0x4E800020//80004070 h
	};
	const u32 n = sizeof(code) / 4, f = 0x80004028, g = 0x80004048;
	small(code, n);
	const u32 fn = aot_fn_at(p, f);
	bad += fn == AOT_NONE || fn >= p.conv.n || !an_told(p.conv[fn]) || aot_fn_at(p, g) == AOT_NONE;
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	const bool ok = made(m, x, n, g);
	//(behind its call , the lr is what that left . the stack in ram , in the locked cache)
	static const u32 sp[] = { 0x8000FFF0, 0xE0000FF0 };
	HID2 |= HID2_LCE;
	for (const u32 r1 : sp)
	{
		c->pc = c->npc = c->spr_lr = f + 16;
		c->gpr[1] = r1;
		WriteMem32(r1 + 20, 0x80001234);
		c->gpr[3] = 5;
		c->scyc = 1000;
		c->snext = 1ull << 40;
		if (!ok || !an_run(m) || c->pc != g || c->spr_lr != 0x80001234 || c->gpr[3] != 5 || c->gpr[1] != r1 + 16 || c->scyc != 1004)
		{
			printf("  aot_side : r1 %08X : goes on at %08X , lr %08X , r1 %08X , r3 %X , cycle %llu\n", r1, c->pc, c->spr_lr, c->gpr[1], c->gpr[3], (unsigned long long)c->scyc);
			bad++;
		}
	}
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : a tail call to nobody w/ its lr told , %d bad\n", bad);
	return bad;
}
//one that jumps out by a pointer w/ its frame in the guest's stack still : who called it has r31 to put there , where its own r1 was
static int t_down()
{
	int bad = 0;
	static const u32 code[] = {
		0x7C0802A6, 0x90010004, 0x9421FFF0, 0x93E1000C, 0x3BE00007, 0x4800001D, 0x7C63FA14, 0x83E1000C, 0x80010014, 0x38210010, 0x7C0803A6, 0x4E800020,//80004000 : r31 to the stack , 7 , bl f , r3 += r31 , blr
		0x9421FFE0, 0x7CA903A6, 0x4E800420//80004030 f : stwu r1 , -32(r1) , bctr
	};
	const u32 n = sizeof(code) / 4, f = 0x80004030, to = 0x80007000;
	(void)to;//(arm)
	small(code, n);
	const u32 fn = aot_fn_at(p, f);
	bad += fn == AOT_NONE || !(p.fn[fn].fl & AFN_HSP) || (p.fn[aot_fn_at(p, 0x80004000)].fl & AFN_HSP);
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	const bool ok = made(m, x, n, AOT_NONE);
	const u32 r1 = 0x8000FFF0;
	c->pc = c->npc = 0x80004000;
	c->spr_lr = 0x80001234;
	c->gpr[1] = r1;
	c->gpr[5] = to;
	c->gpr[31] = 0x31313131;
	for (u32 k = 0; k < 24; k++)
		WriteMem32(r1 - 64 + 4 * k, 0xEEEEEEEE);
	c->scyc = 1000;
	c->snext = 1ull << 40;
	u32 k = 0;
	while (ok && k < 4 && c->pc != to && an_run(m))
		k++;
	if (c->pc != to || c->gpr[1] != r1 - 48 || c->gpr[31] != 7 || ReadMem32(r1 - 4) != 0x31313131 || ReadMem32(r1 - 36) != 0xEEEEEEEE || ReadMem32(r1 + 4) != 0x80001234 || c->scyc != 1009)
	{
		printf("  aot_side : goes on at %08X , r1 %08X , r31 %X , its save %08X , 32 below %08X , cycle %llu\n", c->pc, c->gpr[1], c->gpr[31], ReadMem32(r1 - 4), ReadMem32(r1 - 36), (unsigned long long)c->scyc);
		bad++;
	}
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : a jump out w/ r1 not back , %d bad\n", bad);
	return bad;
}
//a loop that writes to the pipe , entered at its head by a side block : what the register has isn't known there , the pipe or ram
static int t_pipe()
{
	int bad = 0;
	static const u32 code[] = {
		0x3CA0CC01, 0x90658000, 0x90858000, 0x90658000, 0x38C6FFFF, 0x2C060000, 0x4082FFEC, 0x4E800020//80004000 : lis r5 , L : r3 , r4 , r3 to -8000(r5) , r6-- , bne L , blr
	};
	small(code, sizeof(code) / 4);
	aot_hints_init(p);
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	an_nojoin = true;
	const bool ok = made(m, x, sizeof(code) / 4, AOT_NONE);
	an_nojoin = false;
	for (u32 ram = 0; ram < 2; ram++)
	{
		c->pc = c->npc = 0x80004004;
		c->spr_lr = 0x80001234;
		c->gpr[3] = 0x33333333;
		c->gpr[4] = 0x44444444;
		c->gpr[5] = ram ? 0x80010000 : 0xCC010000;
		c->gpr[6] = 2;
		c->gp_fill = 0;
		WriteMem32(0x80008000, 0);
		c->scyc = 1000;
		c->snext = 1ull << 40;
		u32 k = 0;
		while (ok && k < 8 && c->pc != 0x80001234 && an_run(m))
			k++;
		u32 w[6];
		for (u32 i = 0; i < 6; i++)
			memcpy(&w[i], gp_ptr(c, 4 * i, 4), 4);
		const bool gp = w[0] == 0x33333333 && w[1] == 0x44444444 && w[2] == w[0] && w[3] == w[0] && w[4] == w[1] && w[5] == w[0];
		if (c->pc != 0x80001234 || c->gpr[6] || c->gp_fill != (ram ? 0 : 24) || (ram ? ReadMem32(0x80008000) != 0x33333333 : !gp) || c->scyc != 1013)
		{
			printf("  aot_side : %s : goes on at %08X , r6 %X , %u bytes in the pipe , ram %08X , cycle %llu\n", ram ? "ram" : "the pipe", c->pc, c->gpr[6], c->gp_fill, ReadMem32(0x80008000), (unsigned long long)c->scyc);
			bad++;
		}
	}
	c->gp_fill = 0;
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : a run of writes , to the pipe or not , %d bad\n", bad);
	return bad;
}
//the pipe's address in a word of data : it isn't believed , the stores through it test it
static int t_word()
{
	int bad = 0;
	static const u32 code[] = {
		0x3D208000, 0x80A95000, 0x90650000, 0x98850000, 0xB0650000, 0x90650000, 0x4E800020//80004000 : r5 = the word at 80005000 , r3 , a byte of r4 , half of r3 , r3 to it , blr
	};
	const u32 at = 0x80005000, ram = 0x80008000;
	(void)ram;//(arm)
	WriteMem32(at, 0xCC008000);
	small(code, sizeof(code) / 4, at);
	bad += p.gst.n != 4 || p.gst[0] != 0x80004008 || p.gst[3] != 0x80004014;
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	const bool ok = made(m, x, sizeof(code) / 4, AOT_NONE);
	for (u32 r = 0; r < 2; r++)
	{
		WriteMem32(at, r ? ram : 0xCC008000);
		WriteMem32(ram, 0);
		c->pc = c->npc = 0x80004000;
		c->spr_lr = 0x80001234;
		c->gpr[3] = 0x31323334;
		c->gpr[4] = 0x41424344;
		c->gp_fill = 0;
		c->scyc = 1000;
		c->snext = 1ull << 40;
		const bool in = ok && an_run(m);
		static const u8 want[11] = { 0x31, 0x32, 0x33, 0x34, 0x44, 0x33, 0x34, 0x31, 0x32, 0x33, 0x34 };
		bool same = c->gp_fill == (r ? 0u : 11u) && ReadMem32(ram) == (r ? 0x31323334u : 0u);
		for (u32 i = 0; i < 11 && !r && same; i++)
			same = *gp_ptr(c, i, 1) == want[i];
		if (!in || c->pc != 0x80001234 || !same || c->scyc != 1007)
		{
			printf("  aot_side : %s : goes on at %08X , %u bytes in the pipe , ram %08X , cycle %llu\n", r ? "ram" : "the pipe", c->pc, c->gp_fill, ReadMem32(ram), (unsigned long long)c->scyc);
			bad++;
		}
	}
	c->gp_fill = 0;
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : the pipe's address in a word of data , %d bad\n", bad);
	return bad;
}
//a function in two , the frame of the first is taken off by the second , that loads the lr from there : he who comes in at the second
//(also at the look it begins w/) has another lr , the last call's . so has who comes in at a third part , that only jumps to the second
static int t_half()
{
	int bad = 0;
	static const u32 code[] = {
		0x7C0802A6, 0x90010004, 0x9421FFF0, 0x48000009, 0x48000024,//80004000 : its frame , bl f , b h
		0x38630001, 0x4E800020,//80004014 f : r3 ++
		0x4BFFFFF9, 0x80010014, 0x38210010, 0x7C0803A6, 0x4E800020,//8000401C g : bl f , lr from the frame , it is gone , blr
		0x4BFFFFEC,//80004030 : b g , nobody goes there
		0x38630001, 0x4BFFFFE4,//80004034 h : r3 ++ , b g
		0x4BFFFFF8//8000403C : b h , as 80004030
	};
	const u32 at[] = { 0x8000401C, 0x80004034, 0x80004000 };
	static const char* const who[] = { "its second half", "the part that jumps there", "the start" };
	(void)who;//(arm)
	small(code, sizeof(code) / 4, 0, "nopass inline\nfn 8000401C name g\nfn 80004034 name h\n");//(they would be parts of the first)
	for (u32 pc : at)
		if (const u32 fn = aot_fn_at(p, pc); fn == AOT_NONE || p.fn[fn].pc != pc || (p.fn[fn].fl & AFN_LR))
		{
			printf("  aot_side : %08X is no function , or one that returns to its own lr\n", pc);
			bad++;
		}
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	const bool ok = made(m, x, sizeof(code) / 4, AOT_NONE);
	for (u32 i = 0; i < 3; i++)
	{
		const bool whole = i == 2;
		const u32 r1 = 0x8000FFF0;
		c->pc = c->npc = at[i];
		c->spr_lr = whole ? 0x80001234 : 0x80004010;
		c->gpr[1] = whole ? r1 : r1 - 16;
		WriteMem32(r1 + 4, whole ? 0 : 0x80001234);
		c->scyc = 1000;
		c->snext = 1ull << 40;
		u32 k = 0;
		while (ok && k < 8 && c->pc != 0x80001234 && an_run(m))
			k++;
		if (c->pc != 0x80001234 || c->gpr[1] != r1 || c->spr_lr != 0x80001234 || c->scyc != (whole ? 1016u : i ? 1009u
		                                                                                                       : 1007u))
		{
			printf("  aot_side : from %s : goes on at %08X , r1 %08X , lr %08X , cycle %llu\n", who[i], c->pc, c->gpr[1], c->spr_lr, (unsigned long long)c->scyc);
			bad++;
		}
	}
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : the lr of who called the first half , %d bad\n", bad);
	return bad;
}
//what overflows for few values only : the so behind the addo isn't the one before the loop , though it is for nearly all of them .
//cr3 is of before the loop , with that so : he who comes in at the loop's head has another
static int t_edge()
{
	int bad = 0;
	static const u32 code[] = {
		0x54E7073E, 0x2D89000E, 0x39800002, 0x7D8903A6, 0x7C0A3E14, 0x7C800026, 0x4200FFF8, 0x4E800020//80004000 : r7 &= 15 , cmpwi cr3,r9,14 , ctr = 2 , L : addo r0,r10,r7 , mfcr r4 , bdnz L , blr
	};
	small(code, sizeof(code) / 4);
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	const bool ok = made(m, x, sizeof(code) / 4, AOT_NONE);
	static const u32 r10[] = { 0x7FFFFFFF, 0x7FFFFFF8, 0x7FFFFFF7, 0x80000000, 0xFFFFFFFF };
	for (u32 i = 0; i < 15; i++)
	{
		//(from the start , at the loop's head w/o an overflow so far , w/ one)
		const u32 a = r10[i / 3], way = i % 3;
		c->pc = c->npc = way ? 0x80004010 : 0x80004000;
		c->spr_lr = 0x80001234;
		c->spr_ctr = 2;
		c->xer.so = way == 2;
		memset(c->cr, 0, sizeof(c->cr));
		c->cr[3].bit1 = way != 0;
		c->gpr[7] = 8;
		c->gpr[9] = 15;
		c->gpr[10] = a;
		c->scyc = 1000;
		c->snext = 1ull << 40;
		u32 k = 0;
		while (ok && k < 4 && c->pc != 0x80001234 && an_run(m))
			k++;
		const u32 so = way == 2 || (a + 8 > 0x7FFFFFFF && a < 0x80000000);
		if (c->pc != 0x80001234 || c->gpr[0] != a + 8 || c->gpr[4] != 0x00040000 || c->xer.so != so)
		{
			printf("  aot_side : %08X + 8 , way %u : %08X , cr %08X , so %u , goes on at %08X\n", a, way, c->gpr[0], c->gpr[4], c->xer.so, c->pc);
			bad++;
		}
	}
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : an overflow of few values , %d bad\n", bad);
	return bad;
}
//two functions w/ one tail , a loop : left in it at each look , whoever's copy it is , he goes on by side blocks , not in the one's copy
static int t_shared()
{
	int bad = 0;
	static const u32 code[] = {
		0x7C0802A6, 0x90010004, 0x9421FFF0, 0x4800002D, 0x7CA72B78, 0x48000035, 0x7C673214, 0x80010014, 0x38210010, 0x7C0803A6, 0x4E800020,//80004000 : bl f , mr r7,r5 , bl g , add r3,r7,r6
		0x60000000, 0x60000000, 0x60000000,
		0x9421FFF0, 0x38A00001, 0x38C00000, 0x48000010,//80004038 f : li r5,1 , li r6,0 , b
		0x9421FFF0, 0x38A00000, 0x38C00002,//80004048 g : li r5,0 , li r6,2
		0x39000004, 0x7D0903A6, 0x38A50003, 0x38C60005, 0x4200FFF8, 0x38210010, 0x4E800020//80004054 : four times r5 += 3 , r6 += 5
	};
	const u32 n = sizeof(code) / 4;
	small(code, n);
	bad += aot_fn_at(p, 0x80004038) == AOT_NONE || aot_fn_at(p, 0x80004048) == AOT_NONE;
#if NGC_JIT_A32
	gc_context* const c = gc_ctx();
	void* const x = mmap(0, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	verify(x != MAP_FAILED);
	an_mod m;
	const bool ok = made(m, x, n, AOT_NONE);
	const an_ent* const e = ok ? an_entry(m, 0x8000405C) : 0;
	bad += !e || !(e->fl & AFE_SHARED);
	bool (*const t0)() = an_time;
	an_time = side_time;
	u64 end = 0;
	u32 all = 0;
	for (u32 i = 0; i <= all && ok; i++)
	{
		leave_ = i ? i : ~0u;
		look_ = 0;
		c->pc = c->npc = 0x80004000;
		c->spr_lr = 0x80001234;
		c->gpr[1] = 0x8000FFF0;
		c->scyc = c->snext = 1000;
		bool in = true;
		while (in && c->pc != 0x80001234)
			in = an_run(m);
		all = i ? all : look_;
		end = i ? end : c->scyc;
		if (!in || c->gpr[3] != 35 || c->spr_lr != 0x80001234 || c->gpr[1] != 0x8000FFF0 || c->scyc != end)
		{
			printf("  aot_side : left at look %u of %u : at %08X , r3 %u , lr %08X , cycle %llu\n", i, all, c->pc, c->gpr[3], c->spr_lr, (unsigned long long)c->scyc);
			bad++;
		}
	}
	bad += all < 8;
	an_time = t0;
	an_free(m);
	munmap(x, 1 << 16);
#endif
	aot_prog_free(p);
	aot_config_free(cfg);
	printf("  aot_side : two functions w/ one tail , %d bad\n", bad);
	return bad;
}
static int t_aot_side()
{
	const gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board, il0 = gc_cfg.gx_inline, rx0 = gc_cfg.gx_relaxed;
	const u8 fm0 = rt_fm_on;
	jit_board = gc_cfg.gx_relaxed = true;
	gc_cfg.gx_inline = false;
	rt_fm_on = 1;
	jit_debug.validate = true;
	jit_fp_fast = true;
	int bads = t_told() + t_down() + t_pipe() + t_word() + t_half() + t_edge() + t_shared();
	af_init();
	af_low(true);
	const char *en = getenv("NGC_AS_N"), *eb = getenv("NGC_AS_BASE"), *ek = getenv("NGC_AS_KIND");
	const u32 n = en ? (u32)atoi(en) : 4, from = eb ? (u32)atoi(eb) : 0;
	static const u32 kinds[] = { AF_INT, AF_FPX, AF_PIPE, AF_INT | AF_HLE, AF_FPX | AF_HLE, AF_PIPE | AF_HLE };
	static const char* const how[] = { "joined", "side blocks alone", "no ram tests" };
	for (const u32 k : kinds)
	{
		if (ek && k != (u32)atoi(ek))
			continue;
		for (u32 h = 0; h < 3; h++)
		{
			an_nojoin = h == 1;
			an_noram = h == 2;
			memset(&af_st, 0, sizeof(af_st));
			u32 bad = 0, turns = 0;
			for (u32 i = from + 1; i <= from + n; i++)
			{
				af_prog a;
				gc_ctx()->fpscr = 0;
				gc_ctx()->msr |= 0x2000;
				fz_state();
				gc_ctx()->fpscr = 0;
				mtag_update();
				af_exc(i % 3 != 0);
				af_gen(a, k, i);
				af_sums(a);
				af_gst = i % 2 == 0;
				af_own(a, AA_DEFAULT | AA_PS1_SINGLE);
				af_gst = false;
				af_seed(i * 64);
				u32 t;
				const u32 r = af_turns(a, AW_SUMS | AW_LR | AW_FINAL | AW_NATIVE, 200, bad < 6, &t);
				turns += t;
				if (r && bad++ < 6)
					printf("  aot_side : kind %u program %u , %s\n", k, i, how[h]);
				af_free(a);
				af_exc(false);
			}
			printf("  aot_side kind %u , %s : %u programs , left and entered again %u times , %u bad\n", k, how[h], n, turns, bad);
			bads += bad || (NGC_JIT_A32 && !turns);
		}
	}
	an_nojoin = an_noram = false;
	af_low(false);
	af_term();
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	gc_cfg.gx_inline = il0;
	gc_cfg.gx_relaxed = rx0;
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
	return bads;
}
UNIT_TEST(aot_side, t_aot_side);
#endif
