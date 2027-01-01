#include "vi.h"
#include "gc/mem/gmem.h"
#include "gc/gc_context.h"
#include "gc/mmio.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "gc/pi/pi.h"
#include "gc/gx/gx.h"
#include "gc/host/video_out.h"
#include "gc/gx/prof/prf.h"

//timing model : the vi counts samples of a 27 mhz domain clock (13.5 mhz samples , or 27 mhz w/ the 54 mhz
//clock select) , a line is two half lines of hlw samples , a field is 3*equ (pre eq , vsync , post eq)
//+ prb + 2*acv + psb half lines (odd field from vto , even from vte) , interlaced frames are both fields ,
//progressive ones a single field , vct/hct are computed from the scheduler clock , the display interrupts
//and field starts are scheduler events at the exact cycle the beam gets there

#define vi (gc_ctx()->vi)
#define R(o) (vi.reg[(o) >> 1])
#define R32(o) (((u32)R(o) << 16) | R((o) + 2))

static void (*vi_field_hook)(u32 field);

bool vi_calc_timing(const u16* reg, vi_timing* t)
{
	memset(t, 0, sizeof(*t));
	u16 dcr = reg[VI_DCR >> 1];
	if (!(dcr & VI_DCR_ENB) || (dcr & VI_DCR_RST))
		return false;
	u32 vtr = reg[VI_VTR >> 1];
	u32 equ = vtr & 0xF;
	u32 acv = (vtr >> 4) & 0x3FF;
	t->hlw = reg[(VI_HTR0 + 2) >> 1] & 0x1FF;
	t->spc = (reg[VI_CLK >> 1] & 1) ? VI_CYC_27 : VI_CYC_27 * 2;
	t->hl_cyc = t->hlw * t->spc;
	u32 prb_o = reg[(VI_VTO + 2) >> 1] & 0x3FF, psb_o = reg[VI_VTO >> 1] & 0x3FF;
	u32 prb_e = reg[(VI_VTE + 2) >> 1] & 0x3FF, psb_e = reg[VI_VTE >> 1] & 0x3FF;
	t->hl_odd = 3 * equ + prb_o + 2 * acv + psb_o;
	t->hl_even = (dcr & VI_DCR_NIN) ? 0 : 3 * equ + prb_e + 2 * acv + psb_e;
	t->frame_cyc = (u64)(t->hl_odd + t->hl_even) * t->hl_cyc;
	//vct is 11 bits , hct 1..2*hlw
	if (t->hlw == 0 || t->hl_odd == 0 || ((dcr & VI_DCR_NIN) == 0 && t->hl_even == 0) || (t->hl_odd + t->hl_even) / 2 + 1 > 0x7FF)
	{
		memset(t, 0, sizeof(*t));
		return false;
	}
	return true;
}

//hl half lines of hlw samples of spc / 18 27 mhz pixels each : at 13.5 mhz a half line is a line of 2 * hlw pixels , at 27
//two are
void vi_raster(const vi_timing* t, u32* ht, u32* vt)
{
	u32 n = (t->hl_odd + t->hl_even) * (t->spc / VI_CYC_27), d = t->hl_even ? 4 : 2;
	*ht = t->hlw * 2;
	*vt = n % d ? 0 : n / d;
}

static void vi_irq_update()
{
	bool on = false;
	for (u32 i = 0; i < 4; i++)
	{
		u16 hi = R(VI_DI0 + i * 4);
		on |= (hi & VI_DI_INT) && (hi & VI_DI_ENB);
	}
	pi_irq_set(PI_INT_VI, on);
}

//offset in the current frame (cycles)
static u64 vi_pos()
{
	mem_io_timed++;
	return (sched_now() - vi.anchor) % vi.frame_cyc;
}

//first cycle >= from where the frame offset is ofs
static u64 vi_next_at(u64 from, u64 ofs)
{
	u64 k = from - vi.anchor;
	u64 t = vi.anchor + (k - k % vi.frame_cyc) + ofs;
	if (t < from)
		t += vi.frame_cyc;
	return t;
}

u32 vi_vct()
{
	if (!vi.on)
		return vi.vct_off;
	return (u32)(vi_pos() / vi.hl_cyc / 2 + 1);
}

u32 vi_hct()
{
	if (!vi.on)
		return vi.hct_off;
	u64 o = vi_pos();
	u64 hl = o / vi.hl_cyc;
	return (u32)((hl & 1) * vi.hlw + (o % vi.hl_cyc) / vi.spc + 1);
}

u32 vi_line_cycles()
{
	return vi.on ? vi.hl_cyc * 2 : 0;
}

u32 vi_field_lines()
{
	if (!vi.on)
		return 0;
	u32 hl = (vi.hl_even && vi_pos() >= (u64)vi.hl_odd * vi.hl_cyc) ? vi.hl_even : vi.hl_odd;
	return (hl + 1) / 2;
}

void vi_set_field_hook(void (*fn)(u32 field))
{
	vi_field_hook = fn;
}

//display interrupts
static void vi_di_event(u32 n, u32 late);

static void vi_di_sched(u32 n, u64 from)
{
	sched_cancel(vi.ev_di[n]);
	vi.ev_di[n] = 0;
	u32 v = R32(VI_DI0 + n * 4);
	if (!vi.on || !(v & (VI_DI_ENB << 16)))
		return;
	u32 hct = v & 0x3FF, vct = (v >> 16) & 0x3FF;
	if (hct == 0 || vct == 0)
		return;
	u64 ofs = ((u64)(vct - 1) * 2 * vi.hlw + hct - 1) * vi.spc;
	//past the end of the frame : never matches
	if (ofs >= vi.frame_cyc)
		return;
	vi.di_at[n] = vi_next_at(from, ofs);
	vi.ev_di[n] = sched_add(vi.di_at[n], vi_di_event, n);
}

static void vi_di_event(u32 n, u32 late)
{
	vi.ev_di[n] = 0;
	R(VI_DI0 + n * 4) |= VI_DI_INT;
	vi_irq_update();
	vi_di_sched(n, vi.di_at[n] + 1);
}

//field starts , the first one >= from
static void vi_field_event(u32 param, u32 late);

static void vi_field_sched(u64 from)
{
	sched_cancel(vi.ev_field);
	//off : a blank field every VI_IDLE_FIELD_CYC (from is the last one + 1)
	if (!vi.on)
		vi.field_at = from - 1 + VI_IDLE_FIELD_CYC;
	else
	{
		u64 t = vi_next_at(from, 0);
		if (t == vi.field_done)
			t = vi_next_at(t + 1, 0);
		if (vi.hl_even)
		{
			u64 t1 = vi_next_at(from, (u64)vi.hl_odd * vi.hl_cyc);
			if (t1 == vi.field_done)
				t1 = vi_next_at(t1 + 1, (u64)vi.hl_odd * vi.hl_cyc);
			if (t1 < t)
				t = t1;
		}
		vi.field_at = t;
	}
	vi.ev_field = sched_add(vi.field_at, vi_field_event, 0);
}

//xfb of a field , blank (0 size) when the address is 0 (nothing set up yet)
//poff and xof are TFBL's for both fields : games set them there only , for an xfb past 16 MB (BFBL is addr>>5 too , w/o
//the flag) or one w/ skipped pixels
static void vi_field_desc(vo_field* f, u32 field)
{
	memset(f, 0, sizeof(*f));
	f->interlaced = vi.hl_even != 0;
	f->field = f->interlaced ? field : 0;
	u32 hl = field ? vi.hl_even : vi.hl_odd;
	f->rate_mhz = (u32)((u64)GEKKO_CLOCK * 1000 / ((u64)hl * vi.hl_cyc));
	vi_timing t = { vi.hlw, vi.spc, vi.hl_cyc, vi.hl_odd, vi.hl_even, vi.frame_cyc };
	vi_raster(&t, &f->ht, &f->vt);
	f->prog = !f->interlaced && t.spc == VI_CYC_27;
	u32 top = R32(VI_TFBL);
	u32 base = (f->field ? R32(VI_BFBL) : top) & 0xFFFFFF;
	u32 other = !f->interlaced ? 0 : (f->field ? top : R32(VI_BFBL)) & 0xFFFFFF;
	if (top & 0x10000000)
	{
		base <<= 5;
		other <<= 5;
	}
	u32 xof = (top >> 24) & 0xF;
	u16 hsw = R(VI_HSW);
	u32 wpl = (hsw >> 8) & 0x7F;
	if (base == 0 || wpl * 16 <= xof)
		return;
	f->xfb = base + xof * 2;
	f->stride = (hsw & 0xFF) * 32;
	f->width = wpl * 16 - xof;
	f->height = (R(VI_VTR) >> 4) & 0x3FF;
	//the picture (the first half line's end of blank to the second's start) against bt.601's 720 pixels , from sync's start both :
	//CEA-861 has those 119 (858 a line) or 132 (864) pixels in . 0 when HTR1 has none
	const u32 h = R32(VI_HTR1), hbe = h >> 7 & 0x3FF, hbs = h >> 17 & 0x3FF;
	if (hbe && hbs && !f->prog)
		f->dx = (s32)(hbe + hbs + t.hlw) / 2 - (t.hlw > 430 ? 132 : 119) - 360;
	if (!f->interlaced)
		return;
	f->xfb2 = other ? other + xof * 2 : 0;
	//the field w/ more half lines before its picture is the lower one (as many : the bottom field)
	s32 d = (s32)(R(VI_VTE + 2) & 0x3FF) - (s32)(R(VI_VTO + 2) & 0x3FF);
	f->low = f->field ? d >= 0 : d < 0;
}

static void vi_field_event(u32 param, u32 late)
{
	//efb -> xfb copies already sent land before the scan out (threaded : waits for the consumer ; async : no wait)
	gx_poll(true);
	gx_field();
	vi.ev_field = 0;
	vi.field_done = vi.field_at;
	vo_field f;
	u32 field = 0;
	if (vi.on)
	{
		field = (vi.hl_even && (vi.field_at - vi.anchor) % vi.frame_cyc != 0) ? 1 : 0;
		vi_field_desc(&f, field);
	}
	else
	{
		memset(&f, 0, sizeof(f));
		f.rate_mhz = (u32)((u64)GEKKO_CLOCK * 1000 / VI_IDLE_FIELD_CYC);
	}
	f.at = vi.field_done;
	vi_field_sched(vi.field_at + 1);
	if (vi_field_hook)
		vi_field_hook(field);
	if (gx_prf_en)
		gx_prf_field(&f, vo_field_count());
	vo_post(&f);
}

//timing regs changed : keep the beam at the same half line (and sample in it) under the new timing ,
//a vi that just got enabled starts at the top of the odd field
static void vi_retime()
{
	u64 now = sched_now();
	u64 hl = 0, sub = 0;
	bool was = vi.on != 0;
	if (was)
	{
		u64 o = vi_pos();
		hl = o / vi.hl_cyc;
		sub = (o % vi.hl_cyc) / vi.spc;
		vi.vct_off = (u16)vi_vct();
		vi.hct_off = (u16)vi_hct();
	}
	vi_timing t;
	vi.on = vi_calc_timing(vi.reg, &t);
	vi.hlw = t.hlw;
	vi.spc = t.spc;
	vi.hl_cyc = t.hl_cyc;
	vi.hl_odd = t.hl_odd;
	vi.hl_even = t.hl_even;
	vi.frame_cyc = t.frame_cyc;
	if (vi.on)
	{
		u32 n = vi.hl_odd + vi.hl_even;
		if (hl >= n)
			hl = n - 1;
		if (sub >= vi.hlw)
			sub = vi.hlw - 1;
		u64 back = hl * vi.hl_cyc + sub * vi.spc;
		//(a longer half line near time 0 : start the frame at 0)
		vi.anchor = now >= back ? now - back : 0;
	}
	//the blank field clock keeps running while off , restarted on a change of state
	if (vi.on || was)
		vi_field_sched(now);
	for (u32 i = 0; i < 4; i++)
		vi_di_sched(i, now);
}

static u16 vi_r16(u32 off)
{
	switch (off)
	{
	case VI_VCT:
		return (u16)vi_vct();
	case VI_HCT:
		return (u16)vi_hct();
	case VI_SEL:
		return 0;
	}
	if (off < sizeof(vi.reg))
		return R(off);
	mmio_unknown(MMIO_VI, off, 2, false, 0);
	return 0;
}

static void vi_w16(u32 off, u16 v)
{
	if (off >= sizeof(vi.reg))
	{
		mmio_unknown(MMIO_VI, off, 2, true, v);
		return;
	}
	switch (off)
	{
	case VI_VCT:
	case VI_HCT:
	case VI_SEL:
		//read only
		return;
	case VI_VTR:
	case VI_DCR:
	case VI_HTR0 + 2:
	case VI_VTO:
	case VI_VTO + 2:
	case VI_VTE:
	case VI_VTE + 2:
	case VI_CLK:
		if (R(off) != v)
		{
			R(off) = v;
			vi_retime();
		}
		return;
	}
	if (off >= VI_DI0 && off < VI_DI0 + 16)
	{
		u32 n = (off - VI_DI0) >> 2;
		if ((off & 2) == 0)
		{
			//status : writing 0 acks , writing 1 keeps what is there
			v = (v & ~VI_DI_INT) | (v & R(off) & VI_DI_INT);
		}
		R(off) = v;
		vi_irq_update();
		//(a match at this very cycle already happened , ie the ack of it)
		vi_di_sched(n, sched_now() + 1);
		return;
	}
	R(off) = v;
}

u32 vi_read(u32 off, u32 sz)
{
	return mmio_rd16(off, sz, vi_r16);
}

void vi_write(u32 off, u32 v, u32 sz)
{
	mmio_wr16(off, v, sz, vi_r16, vi_w16);
}

bool vi_init()
{
	return true;
}

//what the ipl leaves running : ntsc 480i (640 wide , both fields from one frame buffer) , no xfb yet
//(blank until software sets TFBL/BFBL)
void vi_reset()
{
	static const struct
	{
		u16 off, v;
	} init[] = {
		{ VI_VTR, 0x0F06 },//equ 6 , acv 240
		{ VI_HTR0, 0x4769 },
		{ VI_HTR0 + 2, 0x01AD },//hlw 429
		{ VI_HTR1, 0x02EA },
		{ VI_HTR1 + 2, 0x5140 },
		{ VI_VTO, 0x0003 },
		{ VI_VTO + 2, 0x0018 },//psb 3 , prb 24
		{ VI_VTE, 0x0002 },
		{ VI_VTE + 2, 0x0019 },//psb 2 , prb 25
		{ VI_BBOI, 0x410C },
		{ VI_BBOI + 2, 0x410C },
		{ VI_BBEI, 0x40ED },
		{ VI_BBEI + 2, 0x40ED },
		{ VI_HSW, 0x2850 },//40 * 16 pixels , stride 2 lines
		{ VI_HSR, 0x0100 },
		//retrace interrupts at both field starts (line 263 sample 430 , line 1 sample 1) , like the sdk
		//sets them up , software that finds the vi running keeps them (statuses latch , intmr masks them)
		{ VI_DI0, 0x1000 | 263 },
		{ VI_DI0 + 2, 430 },
		{ VI_DI1, 0x1000 | 1 },
		{ VI_DI1 + 2, 1 },
		{ VI_DCR, VI_DCR_ENB },
	};
	memset(vi.reg, 0, sizeof(vi.reg));
	for (u32 i = 0; i < sizeof(init) / sizeof(init[0]); i++)
		R(init[i].off) = init[i].v;
	vi.on = 0;
	vi.vct_off = vi.hct_off = 1;
	vi.ev_field = 0;
	vi.field_done = ~0ull;
	for (u32 i = 0; i < 4; i++)
		vi.ev_di[i] = 0;
	vi_retime();
	if (!vi.on)
		vi_field_sched(sched_now());
	vi_irq_update();
}

void vi_term()
{
	vi_field_hook = 0;
}
