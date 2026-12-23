//dsp_rec : nullGC_headless (src/nullGC.cpp) w/ --dsp lle that also writes what the dsp got from outside to $NGC_DSP_REC ,
//from guest second $NGC_DSP_REC_AT on , for $NGC_DSP_REC_N instructions (dsp_env.h) . the calls between the core's files
//are wrapped by the linker (CMakeLists.txt) , the core itself is as it ships
#include "dsp_env.h"
#include "gc/dsp/dsp.h"
#include "gc/dsp/dsp_core.h"
#include "gc/gc_context.h"
#include "gc/sched.h"
#include "gc/mem/gmem.h"
#include <vector>

#define dsp (gc_ctx()->dsp)
static FILE* f;
static int st = -1;//-1 not asked yet , 0 off , 1 waits , 2 on , 3 done
static u64 at_cyc, len;
static dr_idle idle;
static u32 cmb, cmb_v, dmb_v;
static bool boundary;
struct pend
{
	u32 at, n;
};
static std::vector<pend> ar_w;

static void put(const void* p, size_t n)
{
	if (fwrite(p, 1, n, f) != n)
	{
		printf("dsp_rec : write error\n");
		exit(1);
	}
}
static void ev(u32 k, u32 a, u32 b)
{
	dr_ev e = { k, a, b, 0, idle.n };
	put(&e, sizeof(e));
}
static u32 vbits()
{
	return dsp.cmb_valid | dsp.dmb_valid << 1;
}

static void start(dsp_lle_state& s)
{
	dr_head h = { DR_MAGIC, sizeof(s), dsp.cmb, dsp.cmb_valid, dsp.dmb, dsp.dmb_valid };
	put(&h, sizeof(h));
	put(&s, sizeof(s));
	put(dsp_iram, sizeof(dsp_iram));
	put(dsp_dram, sizeof(dsp_dram));
	for (u32 i = 0; i < DSP_IROM_N; i++)
	{
		u16 v = dsp_imem_rd((u16)(0x8000 + i));
		put(&v, 2);
	}
	for (u32 i = 0; i < DSP_COEF_N; i++)
	{
		u16 v = dsp_dmem_rd(s, (u16)(0x1000 + i));
		put(&v, 2);
	}
	put(dspif_aram(), ARAM_SIZE);
	cmb = dsp.cmb, cmb_v = dsp.cmb_valid, dmb_v = dsp.dmb_valid;
	ar_w.clear();
	st = 2;
	printf("dsp_rec : on at %.3f s\n", sched_now() / 486e6);
}

extern "C" u32 __real__Z8dsp_execR13dsp_lle_state(dsp_lle_state& s);
extern "C" u32 __wrap__Z8dsp_execR13dsp_lle_state(dsp_lle_state& s)
{
	if (st < 0)
	{
		const char* n = getenv("NGC_DSP_REC");
		st = n ? 1 : 0;
		if (n)
		{
			f = fopen(n, "wb");
			at_cyc = (u64)(atof(getenv("NGC_DSP_REC_AT")) * 486e6);
			len = strtoull(getenv("NGC_DSP_REC_N"), 0, 0);
		}
	}
	if (st == 1 && sched_now() >= at_cyc && !s.rep && !s.exc && !s.lp_new && s.cyc >= s.dma_end)
		start(s);
	if (st != 2)
		return __real__Z8dsp_execR13dsp_lle_state(s);
	//what came since the last one
	if (dsp.cmb_valid && (!cmb_v || dsp.cmb != cmb))
		ev(DR_CMB, dsp.cmb, 0);
	if (dmb_v && !dsp.dmb_valid)
		ev(DR_DMB, 0, 0);
	if (s.exc >> DEXC_INT & 1 && !(boundary))
		ev(DR_INT, 0, 0);
	for (const pend& p : ar_w)
	{
		ev(DR_ARAM, p.at, p.n);
		put(dspif_aram() + p.at, p.n);
	}
	ar_w.clear();
	static dsp_lle_state was;
	was = s;
	u16 pc = s.pc;
	u32 r = __real__Z8dsp_execR13dsp_lle_state(s);
	if (dr_side(was, s) || dsp.cmb_valid != (cmb_v = dsp.cmb_valid))
		idle.side++;
	if (s.dma_end != was.dma_end)
	{
		u32 mm = (s.ifx[0xCE] << 16 | s.ifx[0xCF]) & 0x03FFFFFC, n = s.ifx[0xCB] & 0xFFFC, c = s.ifx[0xC9] & 3;
		std::vector<u8> b(n);
		const u16* m = c & 2 ? dsp_iram : dsp_dram;
		//as it is on the dsp's side , both ways
		for (u32 i = 0; i < n / 2; i++)
		{
			u16 w = m[((s.ifx[0xCD] & 0xFFFE) + i) & 0xFFF];
			b[i * 2] = (u8)(w >> 8);
			b[i * 2 + 1] = (u8)w;
		}
		ev(DR_DMA, mm, c << 16 | n);
		put(b.data(), n);
	}
	cmb = dsp.cmb, cmb_v = dsp.cmb_valid, dmb_v = dsp.dmb_valid;
	boundary = s.exc >> DEXC_INT & 1;
	idle.step(s, pc, vbits());
	if (idle.n >= len)
	{
		ev(DR_END, 0, 0);
		fclose(f);
		st = 3;
		printf("dsp_rec : done at %.3f s\n", sched_now() / 486e6);
	}
	return r;
}
extern "C" void __real__Z11dsp_dmem_wrR13dsp_lle_statett(dsp_lle_state& s, u16 a, u16 v);
extern "C" void __wrap__Z11dsp_dmem_wrR13dsp_lle_statett(dsp_lle_state& s, u16 a, u16 v)
{
	idle.side++;
	__real__Z11dsp_dmem_wrR13dsp_lle_statett(s, a, v);
}
extern "C" void __real__Z17dsp_lle_stats_aidv();
extern "C" void __wrap__Z17dsp_lle_stats_aidv()
{
	if (st == 2)
		ev(DR_AID, 0, 0);
	__real__Z17dsp_lle_stats_aidv();
}
extern "C" void __real__Z10g_copy_outPvjj(void* d, u32 pa, u32 n);
extern "C" void __wrap__Z10g_copy_outPvjj(void* d, u32 pa, u32 n)
{
	__real__Z10g_copy_outPvjj(d, pa, n);
	const u8* a = dspif_aram();
	if (st == 2 && (u8*)d >= a && (u8*)d < a + ARAM_SIZE)
	{
		u32 o = (u32)((u8*)d - a);
		if (!ar_w.empty() && ar_w.back().at + ar_w.back().n == o)
			ar_w.back().n += n;
		else
			ar_w.push_back({ o, n });
	}
}
