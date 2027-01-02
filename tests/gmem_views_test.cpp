//guest ram's two views (gmem.h , the clipper's window mode , docs/de10/DE10.md 3.1) w/o a board : the write combining
//view a separate buffer here (not the same bytes) , so where each access went shows . the queue (merges , op changes ,
//a full queue , the ipl's flush) , which view each access class takes (cached , 0xC , dma , dcbz) , the queue run
//before a write combining access and the cpu's next ram access , and programs on every cpu core : dcbst dcbf dcbi
//queued , sync runs them as one batch , 0xC stores / loads in the other view ; non coherent (the batches run as the
//board's : the guest's maintenance is what moves bytes) dma then dcbi then a load , dcbi then a store , dcbf then dma .
//mem_wc_abi.h (the module's and nullGC's) : its layout and numbers
#include "unit.h"
#include "gc/gc.h"
#include "gc/cpu_if.h"
#include "gc/gc_context.h"
#include "gc/mem/mem.h"
#include "gc/mem/l2cache.h"
#include "gc/gekko/regs.h"
#include <vector>
#ifdef __linux__
#include <stddef.h>
#include "../mister/mem_wc/mem_wc_abi.h"
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- the abi : what mem_wc.ko was built w/ (16 byte ranges and batches on both sides , the ioctl numbers)
#ifdef __linux__
static_assert(sizeof(mem_wc_range) == 16 && offsetof(mem_wc_range, len) == 8 && offsetof(mem_wc_range, op) == 12, "mem_wc_range");
static_assert(sizeof(mem_wc_batch) == 16 && offsetof(mem_wc_batch, n) == 8 && offsetof(mem_wc_batch, done) == 12, "mem_wc_batch");
//(powerpc , mips and sparc number the directions another way , the module is the de10's)
#if defined(__arm__) || defined(__aarch64__) || defined(__i386__) || defined(__x86_64__)
static_assert(MEM_WC_IOC_ABI == 0x80045740u && MEM_WC_IOC_MAINT == 0xC0105741u, "the ioctl numbers");
static_assert(MEM_WC_IOC_IRQ_ON == 0x40205742u && MEM_WC_IOC_IRQ_OFF == 0x40045743u && MEM_WC_IOC_IRQ_ARM == 0x40045744u && MEM_WC_IOC_IRQ_STAT == 0xC0285745u, "abi 2's");
static_assert(MEM_WC_IOC_IRQ_MEM == 0x40385746u, "abi 4's");
#endif
static_assert(sizeof(mem_wc_irq) == 32 && sizeof(mem_wc_irq_stat) == 40 && offsetof(mem_wc_irq_stat, n_irq) == 8, "mem_wc_irq");
static_assert(sizeof(mem_wc_irq_mem) == 56 && offsetof(mem_wc_irq_mem, flag) == 32 && offsetof(mem_wc_irq_mem, bits) == 48, "mem_wc_irq_mem");
static_assert(MEM_WC_ABI == 4 && MEM_WC_CLEAN == GMEM_CM_CLEAN && MEM_WC_INV == GMEM_CM_INV && MEM_WC_FLUSH == GMEM_CM_FLUSH, "ops");
#endif

//---- the batches gmem_cm_fn got ; nc : run them as the board would , the write combining buffer the memory below
//(clean / flush : the cached view's lines into it , inv : its lines into the cached view)
static std::vector<std::vector<gmem_cr>> got;
static bool nc;
static void rec(const gmem_cr* r, u32 n)
{
	got.push_back(std::vector<gmem_cr>(r, r + n));
	for (u32 i = 0; nc && i < n; i++)
		if (r[i].op == GMEM_CM_INV)
			memcpy(gptr(r[i].pa, r[i].n), gptr_uc(r[i].pa, r[i].n), r[i].n);
		else
			memcpy(gptr_uc(r[i].pa, r[i].n), gptr(r[i].pa, r[i].n), r[i].n);
}

static bool is(const gmem_cr& r, u32 pa, u32 n, u32 op)
{
	if (r.pa == pa && r.n == n && r.op == op)
		return true;
	printf("  range %X + %X op %u , want %X + %X op %u\n", r.pa, r.n, r.op, pa, n, op);
	return false;
}

static void t_queue()
{
	got.clear();
	//ascending lines (DCFlushRange) : one range ; touching from below too ; the same line again
	for (u32 a = 0x1000; a < 0x1100; a += 32)
		gmem_cm_add(a, 32, GMEM_CM_FLUSH);
	gmem_cm_add(0xFE0, 32, GMEM_CM_FLUSH);
	gmem_cm_add(0x1040, 32, GMEM_CM_FLUSH);
	//another op , then a gap : new ranges ; unaligned : whole lines
	gmem_cm_add(0x1100, 32, GMEM_CM_INV);
	gmem_cm_add(0x2004, 8, GMEM_CM_INV);
	gmem_cm_add(0x3010, 0x30, GMEM_CM_CLEAN);
	CHECK(got.empty() && gmem_cm_n == 4);
	gmem_cm_flush();
	CHECK(got.size() == 1 && gmem_cm_n == 0);
	if (got.size() == 1 && got[0].size() == 4)
	{
		CHECK(is(got[0][0], 0xFE0, 0x120, GMEM_CM_FLUSH));
		CHECK(is(got[0][1], 0x1100, 0x20, GMEM_CM_INV));
		CHECK(is(got[0][2], 0x2000, 0x20, GMEM_CM_INV));
		CHECK(is(got[0][3], 0x3000, 0x40, GMEM_CM_CLEAN));
	}
	else
		CHECK(false);
	//nothing queued : no batch ; outside ram : nothing ; the end of ram clipped
	gmem_cm_flush();
	gmem_cm_add(RAM_SIZE, 32, GMEM_CM_INV);
	gmem_cm_ea(0xCC003000, GMEM_CM_INV);
	CHECK(got.size() == 1 && gmem_cm_n == 0);
	gmem_cm_add(RAM_SIZE - 32, 0x1000, GMEM_CM_CLEAN);
	gmem_cm_ea(0xC0000044, GMEM_CM_CLEAN);
	gmem_cm_flush();
	CHECK(got.size() == 2 && got[1].size() == 2 && is(got[1][0], RAM_SIZE - 32, 32, GMEM_CM_CLEAN) && is(got[1][1], 0x40, 32, GMEM_CM_CLEAN));
	//a full queue runs on its own , the guest's order kept
	got.clear();
	for (u32 i = 0; i < GMEM_CM_MAX + 3; i++)
		gmem_cm_add(i * 64, 32, i & 1 ? GMEM_CM_INV : GMEM_CM_CLEAN);
	CHECK(got.size() == 1 && got[0].size() == GMEM_CM_MAX && gmem_cm_n == 3);
	gmem_cm_flush();
	CHECK(got.size() == 2 && got[1].size() == 3 && got[1][0].pa == GMEM_CM_MAX * 64 && got[1][2].pa == (GMEM_CM_MAX + 2) * 64);
	got.clear();
}

//the uc buffer's / the cached view's u32 at pa
static u32 uc32(u32 pa)
{
	u32 v;
	memcpy(&v, gptr_uc(pa, 4), 4);
	return v;
}

static void t_views()
{
	const u32 A = 0x00200000;
	got.clear();
	//cpu accesses : 0x8 / 0x0 cached , 0xC the other view (both ways)
	WriteMem32(0x80000000 | A, 0x11111111);
	WriteMem32(A + 4, 0x22222222);
	WriteMem32(0xC0000000 | (A + 8), 0x33333333);
	WriteMem16(0xC0000000 | (A + 12), 0x4444);
	WriteMem8(0xC0000000 | (A + 14), 0x55);
	WriteMem64(0xC0000000 | (A + 16), 0x6666666677777777ull);
	CHECK(g_r32(A) == 0x11111111 && g_r32(A + 4) == 0x22222222 && g_r32(A + 8) == 0);
	CHECK(uc32(A) == 0 && uc32(A + 4) == 0 && uc32(A + 8) == 0x33333333 && uc32(A + 16) == 0x66666666 && uc32(A + 20) == 0x77777777);
	CHECK(ReadMem32(0xC0000000 | (A + 8)) == 0x33333333 && ReadMem32(0x80000000 | (A + 8)) == 0);
	CHECK(ReadMem16(0xC0000000 | (A + 12)) == 0x4444 && ReadMem8(0xC0000000 | (A + 14)) == 0x55);
	CHECK(ReadMem64(0xC0000000 | (A + 16)) == 0x6666666677777777ull && ReadMem32(0xC0000000 | A) == 0);
	//code stored through 0xC : no dcbst has to follow , its page is marked as a dma's is
	gmem_dirty_drain(0);
	gmem_code_mark(A, 4);
	WriteMem32(0x80000000 | (A + 4), 0x22222222);
	CHECK(!gmem_dirty_pending());
	WriteMem8(0xC0000000 | (A + 14), 0x55);
	CHECK(gmem_dirty_pending() && gmem_dirty_drain(0) == 1);
	WriteMem64(0xC0000000 | (A + 16), 0x6666666677777777ull);
	CHECK(gmem_dirty_drain(0) == 1);
	WriteMem32(0xC0000000 | (A + 0x1000), 0);
	CHECK(!gmem_dirty_pending());
	gmem_code_clear();
	//dma : g_copy_in / g_fill write the other view , g_copy_out reads it
	u8 b[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, o[8];
	g_copy_in(A + 0x40, b, 8);
	CHECK(uc32(A + 0x40) == 0x01020304 && g_r32(A + 0x40) == 0);
	g_fill(A + 0x60, 0xAB, 4);
	CHECK(uc32(A + 0x60) == 0xABABABAB && g_r32(A + 0x60) == 0);
	g_copy_out(o, A + 0x40, 8);
	CHECK(!memcmp(o, b, 8));
	//dcbz : the cached view
	memset(gptr_uc(A + 0x80, 32), 0xEE, 32);
	memset(gptr(A + 0x80, 32), 0xDD, 32);
	g_zline(A + 0x80);
	CHECK(g_r32(A + 0x9C) == 0 && uc32(A + 0x9C) == 0xEEEEEEEE);
	CHECK(got.empty());
	//what's queued runs before a write combining access : a 0xC store , a dma read , a dma write
	gmem_cm_add(A, 32, GMEM_CM_CLEAN);
	WriteMem32(0xC0000000 | (A + 0x100), 1);
	CHECK(got.size() == 1 && gmem_cm_n == 0);
	gmem_cm_add(A, 32, GMEM_CM_CLEAN);
	g_copy_out(o, A, 8);
	CHECK(got.size() == 2 && gmem_cm_n == 0);
	gmem_cm_add(A, 32, GMEM_CM_CLEAN);
	g_copy_in(A, b, 8);
	CHECK(got.size() == 3 && gmem_cm_n == 0);
	//and before the cpu's next ram access (gmem_fast 0 meanwhile) , a dcbz , an icbi
	gmem_cm_add(A, 32, GMEM_CM_CLEAN);
	CHECK(gmem_fast == 0);
	ReadMem32(0x80000000 | A);
	CHECK(got.size() == 4 && gmem_cm_n == 0 && gmem_fast == 0x11);
	gmem_cm_add(A, 32, GMEM_CM_CLEAN);
	WriteMem8(A, 0);
	CHECK(got.size() == 5 && gmem_cm_n == 0);
	gmem_cm_add(A, 32, GMEM_CM_CLEAN);
	g_zline(A + 0x80);
	CHECK(got.size() == 6 && gmem_cm_n == 0);
	//the ipl's stores : the cached view , then all of ram flushed
	got.clear();
	gmem_ipl_begin();
	g_copy_in(A + 0x200, b, 8);
	CHECK(got.empty() && !gmem_uc);
	gmem_ipl_end();
	CHECK(g_r32(A + 0x200) == 0x01020304 && uc32(A + 0x200) == 0);
	CHECK(got.size() == 1 && got[0].size() == 1 && is(got[0][0], 0, RAM_SIZE, GMEM_CM_FLUSH));
	got.clear();
}

//---- a program on a core : dcbst dcbf dcbi sync , 0xC stores and loads
#define P0 0x80003100
static u32 X_(u32 a, u32 b, u32 xo)
{
	return 31u << 26 | a << 16 | b << 11 | xo << 1;
}
static u32 D_(u32 op, u32 d, u32 a, u32 imm)
{
	return op << 26 | d << 21 | a << 16 | (imm & 0xFFFF);
}
//an invalidate loop : one range , at the first dcbi ; the cached store after it isn't dropped by the sync
static void t_inv(cpu_if* core, const char* name)
{
	static const u32 code[] = {
		D_(15, 4, 0, 0x8010),//lis r4,0x8010
		D_(15, 5, 0, 0xC010),//lis r5,0xC010
		D_(14, 6, 0, 0x1234),//li r6,0x1234
		D_(14, 7, 0, 8),//li r7,8
		0x7CE903A6,//mtctr r7
		X_(0, 4, 470),//dcbi 0,r4
		D_(14, 4, 4, 32),//addi r4,r4,32
		0x4200FFF8,//bdnz -8
		D_(32, 8, 4, (u32)-32),//lwz r8,-32(r4)
		D_(36, 6, 4, (u32)-64),//stw r6,-64(r4)
		0x7C0004AC,//sync
		D_(32, 9, 4, (u32)-64),//lwz r9,-64(r4)
		D_(32, 10, 5, 0xC0),//lwz r10,0xC0(r5)
		X_(0, 4, 470),//dcbi 0,r4 (alone)
		0x48000000,//b .
	};
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < sizeof(code) / 4; i++)
		g_w32((P0 & 0x01FFFFFF) + i * 4, code[i]);
	for (u32 i = 0; i < 512; i += 4)
	{
		g_w32(0x100000 + i, 0xAAAA0000 + i);
		u32 v = 0xBBBB0000 + i;
		memcpy(gptr_uc(0x100000 + i, 4), &v, 4);
	}
	got.clear();
	nc = true;
	gc_set_test_mode(true, 100000);
	cpu->run();
	gc_set_test_mode(false, 0);
	nc = false;
	//r8 : what's below the dropped line , r9 : the store kept , r10 : 0xC sees no store of the cached view
	bool ok = gpr[8] == 0xBBBB00E0 && gpr[9] == 0x1234 && gpr[10] == 0xBBBB00C0;
	ok = ok && got.size() == 2 && got[0].size() == 1 && got[1].size() == 1;
	if (ok)
		ok = is(got[0][0], 0x100000, 256, GMEM_CM_INV) && is(got[1][0], 0x100100, 32, GMEM_CM_INV);
	if (!ok)
		printf("  %s : inv : r8 %X r9 %X r10 %X , %u batches\n", name, gpr[8], gpr[9], gpr[10], (u32)got.size());
	CHECK(ok);
	cpu = old;
	got.clear();
}
static void t_prog(cpu_if* core, const char* name)
{
	static const u32 code[] = {
		D_(14, 6, 0, 0x1234),//li r6,0x1234
		D_(15, 4, 0, 0x8010),//lis r4,0x8010
		D_(15, 5, 0, 0xC010),//lis r5,0xC010
		D_(36, 6, 4, 0),//stw r6,0(r4)
		D_(36, 6, 5, 4),//stw r6,4(r5)
		X_(0, 4, 54),//dcbst 0,r4
		D_(14, 4, 4, 32),//addi r4,r4,32
		X_(0, 4, 54),//dcbst 0,r4
		X_(0, 4, 86),//dcbf 0,r4
		X_(0, 4, 470),//dcbi 0,r4
		0x7C0004AC,//sync
		D_(32, 7, 5, 4),//lwz r7,4(r5)
		D_(32, 8, 5, 0),//lwz r8,0(r5)
		0x48000000,//b .
	};
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < sizeof(code) / 4; i++)
		g_w32((P0 & 0x01FFFFFF) + i * 4, code[i]);
	memset(gptr_uc(0x100000, 64), 0, 64);
	memset(gptr(0x100000, 64), 0, 64);
	got.clear();
	gc_set_test_mode(true, 100000);
	cpu->run();
	gc_set_test_mode(false, 0);
	bool ok = g_r32(0x100000) == 0x1234 && uc32(0x100000) == 0 && uc32(0x100004) == 0x1234 && g_r32(0x100004) == 0;
	ok = ok && gpr[7] == 0x1234 && gpr[8] == 0;
	ok = ok && got.size() == 1 && got[0].size() == 3;
	if (ok)
		ok = is(got[0][0], 0x100000, 64, GMEM_CM_CLEAN) && is(got[0][1], 0x100020, 32, GMEM_CM_FLUSH) && is(got[0][2], 0x100020, 32, GMEM_CM_INV);
	if (!ok)
		printf("  %s : r7 %X r8 %X , %u batches (%u ranges first)\n", name, gpr[7], gpr[8], (u32)got.size(), got.empty() ? 0 : (u32)got[0].size());
	CHECK(ok);
	cpu = old;
	got.clear();
}

//non coherent (nc) : a dma's bytes through the write combining view , then the guest's dcbi and a load : the new
//bytes (the queue ran before the load) ; dcbi , a store , dcbf : the store reaches the memory below (it isn't dropped
//by the inv after it) ; a store and dcbf , no sync : a dma read sees it
static void t_nc(cpu_if* core, const char* name)
{
	static const u32 code[] = {
		D_(15, 4, 0, 0x8010),//lis r4,0x8010
		D_(14, 4, 4, 0x100),//addi r4,r4,0x100
		X_(0, 4, 470),//dcbi 0,r4
		D_(32, 7, 4, 0),//lwz r7,0(r4)
		D_(14, 5, 4, 32),//addi r5,r4,32
		X_(0, 5, 470),//dcbi 0,r5
		D_(14, 6, 0, 0x1234),//li r6,0x1234
		D_(36, 6, 5, 0),//stw r6,0(r5)
		X_(0, 5, 86),//dcbf 0,r5
		0x7C0004AC,//sync
		D_(14, 6, 0, 0x5678),//li r6,0x5678
		D_(36, 6, 5, 32),//stw r6,32(r5)
		X_(0, 5, 86),//dcbf 0,r5 (the line before)
		D_(14, 5, 5, 32),//addi r5,r5,32
		X_(0, 5, 86),//dcbf 0,r5
		0x48000000,//b .
	};
	cpu_if* old = cpu;
	cpu = core;
	gc_reset(P0);
	for (u32 i = 0; i < sizeof(code) / 4; i++)
		g_w32((P0 & 0x01FFFFFF) + i * 4, code[i]);
	//the program through the write combining view too (the core's fetch : the cached one)
	g_copy_in(0x100100, "\0\0\xAA\xAA", 4);
	memset(gptr(0x100100, 96), 0, 96);
	memset(gptr_uc(0x100120, 64), 0, 64);
	nc = true;
	gc_set_test_mode(true, 100000);
	cpu->run();
	gc_set_test_mode(false, 0);
	u8 o[4];
	g_copy_out(o, 0x100140, 4);
	nc = false;
	bool ok = gpr[7] == 0xAAAA && uc32(0x100120) == 0x1234 && o[2] == 0x56 && o[3] == 0x78;
	if (!ok)
		printf("  %s nc : r7 %X , %X , %02X%02X\n", name, gpr[7], uc32(0x100120), o[2], o[3]);
	CHECK(ok);
	cpu = old;
	got.clear();
}

//a dma's writes , then the emulated gp's read through the cached view (gptr) w/o a dcbi : the new bytes ; what the cpu
//has dirty in the first and the last line outside of the dma stays
static bool all(const u8* p, u8 v, u32 n)
{
	for (u32 i = 0; i < n; i++)
		if (p[i] != v)
			return false;
	return true;
}

static void t_dma()
{
	cpu_if* old = cpu;
	cpu = GetInterpreter();
	gc_reset(P0);
	g_w32(P0 & 0x01FFFFFF, 0x48000000);//b .
	nc = true;
	u8 b[0x50];
	memset(b, 0x22, sizeof(b));
	memset(gptr(0x200000, 0x80), 0x11, 0x80);
	memset(gptr_uc(0x200000, 0x80), 0, 0x80);
	gmem_dma_pre(0x200010, 0x50);
	g_copy_in(0x200010, b, 0x50);
	gmem_dma_post(0x200010, 0x50);
	CHECK(all(gptr(0x200010, 0x50), 0x22, 0x50));
	CHECK(all(gptr(0x200000, 0x10), 0x11, 0x10) && all(gptr(0x200060, 0x20), 0x11, 0x20));
	CHECK(all(gptr_uc(0x200000, 0x10), 0x11, 0x10) && gmem_cm_n == 0 && gmem_fast == 0x11);

	//the locked cache's
	HID2 |= HID2_LCE;
	for (u32 i = 0; i < 64; i += 4)
		WriteMem32(0xE0000000 + i, 0x33333333);
	memset(gptr(0x210000, 96), 0x11, 96);
	l2c_dma(0x00210000, 0xE0000000 | (2 << 2) | 2);
	CHECK(all(gptr(0x210000, 64), 0x33, 64) && all(gptr(0x210040, 32), 0x11, 32));
	HID2 &= ~HID2_LCE;

	//aram's : 0s from there
	memset(gptr(0x220000, 96), 0x11, 96);
	WriteMem32(0xCC005020, 0x00220000);
	WriteMem32(0xCC005024, 0x00400000);
	WriteMem32(0xCC005028, 0x80000040);
	gc_set_test_mode(false, 1000000);
	cpu->run();
	gc_set_test_mode(false, 0);
	CHECK(all(gptr(0x220000, 64), 0, 64) && all(gptr(0x220040, 32), 0x11, 32));
	nc = false;
	cpu = old;
	got.clear();
}

static int gmem_views_tests()
{
	fails = 0;
	std::vector<u8> uc(RAM_SIZE + 4096);
	u8* lo = (u8*)(((uintptr_t)uc.data() + 4095) & ~(uintptr_t)4095);
	gmem_views(lo);
	gmem_cm_set(rec);
	CHECK(gmem_uc && gmem_fast == 0x11);
	t_queue();
	t_views();
	t_dma();
	t_prog(GetInterpreter(), "interp");
	t_inv(GetInterpreter(), "interp");
	t_nc(GetInterpreter(), "interp");
	cpu_if* ir = GetIrint();
	if (cpu == ir || ir->init())
	{
		t_prog(ir, "irint");
		t_inv(ir, "irint");
		t_nc(ir, "irint");
	}
	cpu_if* jt = GetJit();
	if (cpu == jt || jt->init())
	{
		t_prog(jt, "jit");
		t_inv(jt, "jit");
		t_nc(jt, "jit");
	}
	gmem_cm_set(0);
	gmem_views(0);
	CHECK(!gmem_uc && gmem_fast == 0x51);
	//off : nothing queued
	gmem_cm_add(0, 32, GMEM_CM_CLEAN);
	CHECK(gmem_cm_n == 0);
	gc_reset(P0);
	return fails;
}

UNIT_TEST(gmem_views, gmem_views_tests);
