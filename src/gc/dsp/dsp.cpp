#include "dsp.h"
#include "gc/mem/gmem.h"
#include "dsp_core.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "gc/pi/pi.h"
#include "gc/ai/ai.h"
#include "gc/ai/ai_stream.h"
#include "gc/gc_config.h"
#include "dsp_lle.h"
#include <algorithm>

#define dsp (gc_ctx()->dsp)

//aram , guest byte order , outside the context
static u8* aram;
static bool aram_own;//malloc'ed (the fpga's is in its ddr3)
static const dsp_core* core = &dsp_core_hle;

//ai dma output , frames queued for the audio sink
#define AID_Q_FRAMES 256
static s16 aid_q[AID_Q_FRAMES * 2];
static u32 aid_qn;
static u32 aid_qrate;
static u64 aid_next;//when the block that plays is over (the next one to queue)

static void dsp_update_irq()
{
	u32 c = dsp.csr;
	pi_irq_set(PI_INT_DSP, (c & (c >> 1) & DSP_CSR_W1C) != 0);
}

//core side
bool dspif_running()
{
	return dsp.booted && !(dsp.csr & DSP_CSR_HALT);
}

bool dspif_cpu_mail_valid()
{
	return dsp.cmb_valid != 0;
}

u32 dspif_cpu_mail_take()
{
	dsp.cmb_valid = 0;
	return dsp.cmb;
}

bool dspif_mail_busy()
{
	return dsp.dmb_valid != 0;
}

bool dspif_mail_post(u32 mail)
{
	if (dsp.dmb_valid)
		return false;
	dsp.dmb = mail;
	dsp.dmb_valid = 1;
	return true;
}

u32 dspif_cpu_mail_peek()
{
	return (dsp.cmb & 0x7FFFFFFF) | (dsp.cmb_valid ? 0x80000000 : 0);
}

u32 dspif_mail_peek()
{
	return (dsp.dmb & 0x7FFFFFFF) | (dsp.dmb_valid ? 0x80000000 : 0);
}

void dspif_mail_set(u32 mail)
{
	dsp.dmb = mail;
	dsp.dmb_valid = 1;
}

void dspif_halt()
{
	dsp.csr |= DSP_CSR_HALT;
}

void dspif_raise_int()
{
	dsp.csr |= DSP_CSR_DSPINT;
	dsp_update_irq();
}

const u8* dspif_aram()
{
	return aram;
}

u8* dspif_aram_rw()
{
	return aram;
}

//aram dma , 32 byte blocks , main memory past ram reads 0 / drops writes ,
//aram past the internal 16 mb (no expansion) the same
static void ar_copy(u32 mm, u32 ar, u32 len, bool to_mram)
{
	u32 m0 = mm & 0x03FFFFE0;
	if (to_mram)
		gmem_dma_pre(m0, len);
	for (u32 i = 0; i < len; i += 32)
	{
		u32 m = (mm + i) & 0x03FFFFE0;
		u32 a = (ar + i) & 0x03FFFFE0;
		bool m_ok = m + 32 <= RAM_SIZE;
		bool a_ok = a + 32 <= ARAM_SIZE;
		if (to_mram)
		{
			if (!m_ok)
				continue;
			if (a_ok)
				g_copy_in(m, aram + a, 32);
			else
				g_fill(m, 0, 32);
		}
		else if (a_ok)
		{
			if (m_ok)
				g_copy_out(aram + a, m, 32);
			else
				memset(aram + a, 0, 32);
		}
	}
	if (to_mram)
		gmem_dma_post(m0, len);
}

static void ar_finish()
{
	sched_cancel(dsp.ar_ev);
	dsp.ar_ev = 0;
	u32 len = dsp.ar_job_cnt & 0x03FFFFE0;
	bool to_mram = (dsp.ar_job_cnt >> 31) != 0;
	ar_copy(dsp.ar_job_mm, dsp.ar_job_ar, len, to_mram);
	if (core->aram_wr && !to_mram && len)
		core->aram_wr(dsp.ar_job_ar, len);
	//over translated code , maybe from a register access inside a block : out to the dispatcher , it drops the pages
	if (gmem_dirty_pending())
		sched_break();
	dsp.ar_busy = 0;
	//the count runs down to 0 , the direction bit stays
	dsp.ar_cnt &= 0x80000000;
	dsp.csr |= DSP_CSR_ARINT;
	dsp_update_irq();
}

static void ar_done(u32 param, u32 late)
{
	dsp.ar_ev = 0;
	ar_finish();
}

static void ar_start()
{
	//a new dma while one runs : the running one completes first
	u32 cnt = dsp.ar_cnt;
	if (dsp.ar_busy)
		ar_finish();
	dsp.ar_cnt = cnt;
	dsp.ar_job_mm = dsp.ar_mm;
	dsp.ar_job_ar = dsp.ar_ar;
	dsp.ar_job_cnt = dsp.ar_cnt;
	u32 len = dsp.ar_cnt & 0x03FFFFE0;
	dsp.ar_busy = 1;
	dsp.ar_ev = sched_in(ARAM_DMA_SETUP + (u64)len * ARAM_DMA_CYC_B, ar_done, 0);
}

//ai dma : 32 byte blocks of be s16 stereo (r , l : the right one first) , 8 frames each , at the ai dma rate
//AIDINT when a buffer starts (start/length latched) , so the next one can be programmed while it plays
//no event for each block : one for the last of the buffer (the latch) , or for the one that fills the queue . the blocks before it are
//done then , or when somebody looks (aid_catch_up) , each as of its own time . their samples are read from ram then too , later than the
//dma would : a guest that writes over what of this buffer has played already , w/o having asked for the position , is heard w/ the new
//ones . a buffer's interrupt comes behind its samples
static u64 aid_block_cyc()
{
	//8 frames : 81000 @ 48k , 121500 @ 32k
	return 8ull * GEKKO_CLOCK / ai_dma_rate();
}

static void aid_latch()
{
	dsp.aid_addr = dsp.aid_start & 0x03FFFFE0;
	dsp.aid_left = dsp.aid_ctl & 0x7FFF;
	dsp.csr |= DSP_CSR_AIDINT;
	dsp_lle_stats_aid();
	if (core->aid)
		core->aid(dsp.aid_left * aid_block_cyc());
	dsp_update_irq();
}

static void aid_push()
{
	if (aid_qn)
		ais_dma_push(aid_q, aid_qn, aid_qrate);
	aid_qn = 0;
}

//n blocks into the queue , it has room for them
static void aid_copy(u32 n)
{
	s16* q = aid_q + aid_qn * 2;
	aid_qn += n * 8;
	//a dma : the write combining view w/ two (gmem.h)
	gmem_cm_flush();
	while (n)
	{
		const u32 a = dsp.aid_addr;
		const bool ram = a + 32 <= RAM_SIZE;
		const u32 k = std::min(n, ((ram ? RAM_SIZE : 0x04000000) - a) / 32), w = k * 8;
		if (ram)
		{
			//(uncached there : by words)
			const u8* const p = gptr_dma(a, 4);
			const ptrdiff_t d = gptr_dma(a + 4, 4) - p;
			for (u32 i = 0; i < w; i++)
			{
				u32 v;
				memcpy(&v, p + (ptrdiff_t)i * d, 4);
				q[i * 2] = (s16)v;
				q[i * 2 + 1] = (s16)(v >> 16);
			}
		}
		else
			memset(q, 0, w * 4);
		q += w * 2;
		dsp.aid_addr = (a + k * 32) & 0x03FFFFE0;
		n -= k;
	}
}

//all blocks whose time is over , but for the buffer's last one : that is the event's
static void aid_catch_up()
{
	const u64 now = sched_now();
	if (!dsp.aid_run || !dsp.aid_left || now < aid_next)
		return;
	const u64 cyc = aid_block_cyc();
	u32 n = (u32)std::min<u64>((now - aid_next) / cyc + 1, dsp.aid_left - 1);
	aid_next += n * cyc;
	aid_qrate = ai_dma_rate();
	dsp.aid_left -= n;
	while (n)
	{
		const u32 k = std::min(n, (AID_Q_FRAMES - aid_qn) / 8);
		aid_copy(k);
		if (aid_qn == AID_Q_FRAMES)
			aid_push();
		n -= k;
	}
}

static void aid_tick(u32 param, u32 late);
static void aid_book()
{
	sched_cancel(dsp.aid_ev);
	const u32 n = std::min<u32>(dsp.aid_left, (AID_Q_FRAMES - aid_qn) / 8);
	dsp.aid_ev = sched_add(aid_next + (n - 1) * aid_block_cyc(), aid_tick, 0);
}

static void aid_stop()
{
	aid_catch_up();
	sched_cancel(dsp.aid_ev);
	dsp.aid_ev = 0;
	dsp.aid_run = 0;
	aid_push();
	ais_dma_stop();
}

static void aid_tick(u32 param, u32 late)
{
	dsp.aid_ev = 0;
	aid_catch_up();
	//the buffer's last
	if (aid_next <= sched_now())
	{
		aid_qrate = ai_dma_rate();
		aid_copy(1);
		if (aid_qn == AID_Q_FRAMES)
			aid_push();
		aid_next += aid_block_cyc();
		aid_latch();
		//a 0 length buffer plays nothing , wait for a new one
		if (dsp.aid_left == 0)
		{
			aid_stop();
			return;
		}
	}
	aid_book();
}

void dsp_aid_flush()
{
	aid_catch_up();
	aid_push();
}

void dsp_aid_rate()
{
	if (dsp.aid_run)
		aid_book();
}

bool dsp_aid_runs()
{
	return dsp.aid_run != 0;
}

static void aid_ctl_write(u16 v)
{
	dsp.aid_ctl = v;
	if ((v & 0x8000) && !dsp.aid_run)
	{
		aid_latch();
		if (dsp.aid_left == 0)
			return;
		dsp.aid_run = 1;
		aid_next = sched_now() + aid_block_cyc();
		aid_book();
	}
	else if (!(v & 0x8000) && dsp.aid_run)
		aid_stop();
}

//csr
static u16 csr_read()
{
	mem_io_timed++;
	u64 now = sched_now();
	u32 v = dsp.csr;
	if (now < dsp.res_end)
		v |= DSP_CSR_RES;
	if (now < dsp.init_end)
		v |= DSP_CSR_INIT;
	if (dsp.ar_busy)
		v |= DSP_CSR_DMA;
	return (u16)v;
}

//the dsp starts once it is out of reset and not halted
static void dsp_check_start()
{
	if (dsp.booted || (dsp.csr & DSP_CSR_HALT))
		return;
	dsp.booted = 1;
	core->start((dsp.csr & DSP_CSR_BOOTROM) != 0);
}

static void csr_write(u16 v)
{
	if (core->sync)
		core->sync(DSP_CSR, v);
	u64 now = sched_now();
	u32 old = dsp.csr;
	if (v & DSP_CSR_RES)
	{
		dsp.res_end = now + DSP_RES_CYC;
		dsp.booted = 0;
		dsp.cmb_valid = 0;
		dsp.dmb_valid = 0;
		core->reset();
	}
	u32 c = (old & ~DSP_CSR_RW) | (v & DSP_CSR_RW);
	c &= ~(v & DSP_CSR_W1C);
	dsp.csr = c;
	//boot select dropped : the init code is copied from aram
	if ((old & DSP_CSR_BOOTROM) && !(c & DSP_CSR_BOOTROM))
		dsp.init_end = now + DSP_INIT_CYC;
	if (dsp.booted && ((old ^ c) & DSP_CSR_HALT))
		core->halt((c & DSP_CSR_HALT) != 0);
	dsp_check_start();
	if ((v & DSP_CSR_PIINT) && dspif_running())
		core->cpu_int();
	dsp_update_irq();
}

//side = false : no read side effects (narrow write merges)
static u16 dsp_r16_x(u32 off, bool side)
{
	if (core->sync && (off == DSP_CMB_HI || off == DSP_DMB_HI || off == DSP_CSR))
		core->sync(off, -1);
	switch (off)
	{
	case DSP_CMB_HI:
		return (u16)(((dsp.cmb_hi) & 0x7FFF) | (dsp.cmb_valid ? 0x8000 : 0));
	case DSP_CMB_LO:
		return (u16)dsp.cmb;
	case DSP_DMB_HI:
		if (side && !dsp.dmb_valid)
			core->dsp_mail_poll();
		return (u16)(((dsp.dmb >> 16) & 0x7FFF) | (dsp.dmb_valid ? 0x8000 : 0));
	case DSP_DMB_LO:
		if (side && dsp.dmb_valid)
		{
			dsp.dmb_valid = 0;
			core->dsp_mail_read();
		}
		return (u16)dsp.dmb;
	case DSP_CSR:
		return side ? csr_read() : (u16)(csr_read() & ~(DSP_CSR_W1C | DSP_CSR_RES));
	case DSP_AR_SIZE:
		return dsp.ar_size;
	case DSP_AR_MODE:
		//bit 0 : aram ready
		return dsp.ar_mode | 1;
	case DSP_AR_REFRESH:
		return dsp.ar_refresh;
	case DSP_AR_MM_HI:
		return (u16)(dsp.ar_mm >> 16);
	case DSP_AR_MM_LO:
		return (u16)dsp.ar_mm;
	case DSP_AR_AR_HI:
		return (u16)(dsp.ar_ar >> 16);
	case DSP_AR_AR_LO:
		return (u16)dsp.ar_ar;
	case DSP_AR_CNT_HI:
		return (u16)(dsp.ar_cnt >> 16);
	case DSP_AR_CNT_LO:
		return (u16)dsp.ar_cnt;
	case DSP_AID_HI:
		return (u16)(dsp.aid_start >> 16);
	case DSP_AID_LO:
		return (u16)dsp.aid_start;
	case DSP_AID_CTL:
		return dsp.aid_ctl;
	case DSP_AID_LEFT:
		mem_io_timed++;
		aid_catch_up();
		return dsp.aid_left;
	//unused halves of 32 bit accesses (0x08 + csr , 0x34 + ai dma control , 0x38 + blocks left)
	case 0x08:
	case 0x34:
	case 0x38:
		return 0;
	}
	if (side)
		mmio_unknown(MMIO_DSP, off, 2, false, 0);
	return 0;
}

static u16 dsp_r16(u32 off)
{
	return dsp_r16_x(off, true);
}

static u16 dsp_peek16(u32 off)
{
	return dsp_r16_x(off, false);
}

static void dsp_w16(u32 off, u16 v)
{
	switch (off)
	{
	case DSP_CMB_HI:
		dsp.cmb_hi = v;
		return;
	case DSP_CMB_LO:
		dsp.cmb = (dsp.cmb_hi << 16) | v;
		dsp.cmb_valid = 1;
		core->cpu_mail();
		return;
	case DSP_DMB_HI:
	case DSP_DMB_LO:
		//read only on the cpu side
		return;
	case DSP_CSR:
		csr_write(v);
		return;
	case DSP_AR_SIZE:
		dsp.ar_size = v;
		return;
	case DSP_AR_MODE:
		dsp.ar_mode = v;
		return;
	case DSP_AR_REFRESH:
		dsp.ar_refresh = v;
		return;
	case DSP_AR_MM_HI:
		dsp.ar_mm = (dsp.ar_mm & 0xFFFF) | ((u32)(v & 0x03FF) << 16);
		return;
	case DSP_AR_MM_LO:
		dsp.ar_mm = (dsp.ar_mm & 0xFFFF0000) | (v & 0xFFE0);
		return;
	case DSP_AR_AR_HI:
		dsp.ar_ar = (dsp.ar_ar & 0xFFFF) | ((u32)(v & 0x03FF) << 16);
		return;
	case DSP_AR_AR_LO:
		dsp.ar_ar = (dsp.ar_ar & 0xFFFF0000) | (v & 0xFFE0);
		return;
	case DSP_AR_CNT_HI:
		dsp.ar_cnt = (dsp.ar_cnt & 0xFFFF) | ((u32)(v & 0x83FF) << 16);
		return;
	case DSP_AR_CNT_LO:
		dsp.ar_cnt = (dsp.ar_cnt & 0xFFFF0000) | (v & 0xFFE0);
		ar_start();
		return;
	case DSP_AID_HI:
		dsp.aid_start = (dsp.aid_start & 0xFFFF) | ((u32)(v & 0x03FF) << 16);
		return;
	case DSP_AID_LO:
		dsp.aid_start = (dsp.aid_start & 0xFFFF0000) | (v & 0xFFE0);
		return;
	case DSP_AID_CTL:
		aid_ctl_write(v);
		return;
	case DSP_AID_LEFT:
	case 0x08:
	case 0x34:
	case 0x38:
		return;
	}
	mmio_unknown(MMIO_DSP, off, 2, true, v);
}

u32 dsp_read(u32 off, u32 sz)
{
	return mmio_rd16(off, sz, dsp_r16);
}

void dsp_write(u32 off, u32 v, u32 sz)
{
	mmio_wr16(off, v, sz, dsp_peek16, dsp_w16);
}

bool dsp_init()
{
	core = gc_cfg.dsp_lle ? &dsp_core_lle : &dsp_core_hle;
	aram = gc_cfg.dsp_fpga ? dsp_fpga_open() : 0;
	aram_own = !aram;
	if (aram)
		core = &dsp_core_fpga;
	else
		aram = (u8*)malloc(ARAM_SIZE);
	return aram != 0;
}

//power on : the dsp halted in reset , rom boot selected , aram refresh as the ipl leaves it
void dsp_reset()
{
	memset(aram, 0, ARAM_SIZE);
	aid_qn = 0;
	aid_qrate = 0;
	dsp.csr = DSP_CSR_HALT | DSP_CSR_BOOTROM;
	dsp.ar_refresh = 156;
	core->reset();
	if (core->aram_wr)
		core->aram_wr(0, ARAM_SIZE);
}

void dsp_term()
{
	dsp_aid_flush();
	dsp_lle_term();
	if (core == &dsp_core_fpga)
		dsp_fpga_close();
	if (aram_own)
		free(aram);
	aram = 0;
	core = &dsp_core_hle;
}
