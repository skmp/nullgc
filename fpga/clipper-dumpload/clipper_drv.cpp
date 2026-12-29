//the ARM's driver (clipper_drv.h) : out of clipper.cpp's vector run , the same sequences , gold free . commands queue in
//the ring ; the waits poll STATUS every 256 clocks
#include "clipper_drv.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <unistd.h>

u64 clipper_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000000000ull + t.tv_nsec;
}

u64 clipper_io::ns()
{
	return clipper_ns();
}

const mem_wc_irq clipper_irq_def[CLIPPER_IRQ_N] = {
	{ 1, 0, 0, MEM_WC_IRQ_ST | MEM_WC_IRQ_ACK, CLIPPER_IRQ_STATUS, 3, CLIPPER_IRQ_STATUS, 3 },
	{ 2, 0, 0, MEM_WC_IRQ_ST | MEM_WC_IRQ_ACK, CLIPPER_DSP_STAT, CLIPPER_DS_INT, CLIPPER_DSP_DMBL, 0 },
};

bool clipper_irq_sw::on(u32 n, int sig)
{
	if (n >= CLIPPER_IRQ_N)
		return false;
	if (!l[n].on)
		l[n].s = {};
	l[n].sig = sig;
	l[n].tid = (int)syscall(SYS_gettid);
	l[n].on = true;
	return arm(n);
}

void clipper_irq_sw::off(u32 n)
{
	if (n < CLIPPER_IRQ_N)
		l[n].on = l[n].armed = false;
}

bool clipper_irq_sw::arm(u32 n)
{
	if (n >= CLIPPER_IRQ_N || !l[n].on)
		return false;
	l[n].run = 0;
	l[n].armed = true;
	return true;
}

bool clipper_irq_sw::stat(u32 n, mem_wc_irq_stat* s)
{
	if (n >= CLIPPER_IRQ_N || !l[n].on)
		return false;
	*s = l[n].s;
	s->line = clipper_irq_def[n].line;
	s->armed = l[n].armed;
	return true;
}

//irq_take in mem_wc.c
void clipper_irq_sw::run(clipper_io* io)
{
	if (in)
		return;
	in = true;
	for (u32 n = 0; n < CLIPPER_IRQ_N; n++)
	{
		const mem_wc_irq& d = clipper_irq_def[n];
		//(one that stays up : on w/ the next call)
		for (u32 i = 0; i < 8 && l[n].armed && (io->irq_up() >> n & 1); i++)
		{
			bool hold = false;
			if (!(io->rd(d.st) & d.st_mask))
			{
				l[n].s.n_none++;
				hold = ++l[n].run >= MEM_WC_IRQ_RUN;
			}
			else
			{
				u32 k = 0;
				l[n].s.n_irq++;
				io->wr(d.ack, d.ack_val);
				while (k < 16 && (io->rd(d.st) & d.st_mask))
					k++;
				l[n].run = k < 16 ? 0 : l[n].run + 1;
				hold = l[n].run >= MEM_WC_IRQ_RUN;
				if (!syscall(SYS_tgkill, getpid(), l[n].tid, l[n].sig))
					l[n].s.n_sig++;
				else
					hold = true;
			}
			if (hold)
			{
				l[n].armed = false;
				l[n].s.n_mask++;
			}
		}
	}
	in = false;
}

void clipper_drv_init(clipper_drv* d, clipper_io* io, const char* who)
{
	memset((void*)d, 0, sizeof(*d));
	d->io = io;
	d->who = who;
	d->max_clk = ~0ull;
	d->gtop = CLIPPER_GTOP;
	d->gsize = CLIPPER_GSIZE;
}

static void hang(clipper_drv* d, const char* what)
{
	if (!d->quiet)
		printf("%s: clock %llu : %s : stopped\n", d->who, (unsigned long long)d->io->clk(), what);
	d->nmis++;
}

u32 clipper_ctrl(const clipper_drv* d)
{
	return (d->fwd ? CLIPPER_CTRL_FWD : 0) | CLIPPER_CTRL_IRQ_EN;
}

void clipper_diag(clipper_drv* d)
{
	clipper_io* io = d->io;
	printf("%s: STATUS %08X , RPTR %X , WPTR %X , ERR_INFO %X , ERR_DATA %08X , FENCE_DONE %08X , PERF 0 %u\n", d->who,
	       io->rd(CLIPPER_STATUS), io->rd(CLIPPER_RING_RPTR), io->rd(CLIPPER_RING_WPTR), io->rd(CLIPPER_ERR_INFO),
	       io->rd(CLIPPER_ERR_DATA), io->rd(CLIPPER_FENCE_DONE), io->rd(CLIPPER_PERF(0)));
	//where it stopped : the counters (COMMANDS.md 2) , what still moves 4096 clocks later
	u32 p[32];
	for (u32 k = 1; k < 32; k++)
		p[k] = io->rd(CLIPPER_PERF(k));
	io->wait(4096);
	printf("%s: PERF", d->who);
	for (u32 k = 1; k < 32; k++)
	{
		u32 v = io->rd(CLIPPER_PERF(k));
		if (v != p[k])
			printf(" %u:%u+%u", k, p[k], v - p[k]);
		else if (v)
			printf(" %u:%u", k, v);
	}
	printf("\n");
}

void clipper_start(clipper_drv* d)
{
	clipper_io* io = d->io;
	io->wr(CLIPPER_CTRL, 0);
	io->wr(CLIPPER_RING_BASE, CLIPPER_RING);
	io->wr(CLIPPER_RING_SIZE, CLIPPER_RING_SZ);
	io->wr(CLIPPER_FENCE_ADDR, CLIPPER_FENCE);
	io->wr(CLIPPER_GUEST_TOP, d->gtop);
	io->wr(CLIPPER_GUEST_SIZE, d->gsize);
	io->wr(CLIPPER_TMEM_BASE, CLIPPER_TMEM);
	io->wr(CLIPPER_EFB_BASE, CLIPPER_EFB);
	io->wr(CLIPPER_CTRL, clipper_ctrl(d));
	io->wr(CLIPPER_IRQ_MASK, 3);
	clipper_wait_idle(d);
}

u32 clipper_wait_idle(clipper_drv* d)
{
	clipper_io* io = d->io;
	u64 t0 = io->clk();
	for (;;)
	{
		u32 s = io->rd(CLIPPER_STATUS);
		if (s & (CLIPPER_ST_IDLE | CLIPPER_ST_ERROR))
		{
			d->pend = false;
			if ((s & CLIPPER_ST_ERROR) && d->err_reset && !d->stop)
			{
				hang(d, "ERROR");
				if (!d->quiet)
					clipper_diag(d);
				d->stop = true;
			}
			return s;
		}
		io->wait(256);
		if (d->waits)
			d->waits();
		if (io->clk() - t0 > 200000000ull || io->clk() > d->max_clk)
		{
			char b[96];
			snprintf(b, sizeof(b), "never idle (STATUS %08X , RPTR %X)", s, io->rd(CLIPPER_RING_RPTR));
			hang(d, b);
			if (d->err_reset && !d->quiet)
				clipper_diag(d);
			d->stop = true;
			return s;
		}
	}
}

bool clipper_wait_fence(clipper_drv* d, u32 v)
{
	clipper_io* io = d->io;
	u64 t0 = io->clk();
	u32 o = 0;
	for (bool first = true;; first = false)
	{
		u32 f = io->rd(CLIPPER_FENCE_DONE);
		if ((s32)(f - v) >= 0)
			return true;
		if (first || f != o)
			t0 = io->clk();
		o = f;
		bool e = (io->rd(CLIPPER_STATUS) & CLIPPER_ST_ERROR) != 0;
		if (e || io->clk() - t0 > 200000000ull || io->clk() > d->max_clk)
		{
			char b[96];
			snprintf(b, sizeof(b), "fence %u never retired (FENCE_DONE %u)", v, f);
			hang(d, e ? "ERROR" : b);
			if (d->err_reset && !d->quiet)
				clipper_diag(d);
			d->stop = true;
			return false;
		}
		io->wait(256);
		if (d->waits)
			d->waits();
	}
}

bool clipper_soft_reset(clipper_drv* d)
{
	clipper_io* io = d->io;
	u64 t0 = io->clk();
	io->wr(CLIPPER_CTRL, CLIPPER_CTRL_SOFT_RESET | clipper_ctrl(d));
	while (io->clk() - t0 < 400000)
	{
		if (io->rd(CLIPPER_STATUS) & CLIPPER_ST_IDLE)
			return true;
		io->wait(64);
	}
	return false;
}

static void ring_room(clipper_drv* d, u32 nb)
{
	//free bytes : one word kept empty (RPTR == WPTR is empty) . an error , or RPTR still for 200 M clocks : stopped
	clipper_io* io = d->io;
	u64 t0 = io->clk();
	for (;;)
	{
		u32 fr = (d->rp - d->wp - 4) & (CLIPPER_RING_SZ - 1);
		if (fr >= nb)
			return;
		io->wait(256);
		u32 rp = io->rd(CLIPPER_RING_RPTR), s = io->rd(CLIPPER_STATUS);
		if (rp != d->rp)
			t0 = io->clk();
		d->rp = rp;
		if (s & CLIPPER_ST_ERROR)
		{
			hang(d, "ERROR w/ the ring full");
			if (!d->quiet)
				clipper_diag(d);
			d->stop = true;
			return;
		}
		if (io->clk() - t0 > 200000000ull || io->clk() > d->max_clk)
		{
			hang(d, "the ring never drained");
			if (!d->quiet)
				clipper_diag(d);
			d->stop = true;
			return;
		}
	}
}

void clipper_ring_cmd(clipper_drv* d, const u32* w, u32 n)
{
	clipper_io* io = d->io;
	//a ZDEAD SEGMENT : room for the COPY after it too (a JUMP between them is an error 0x05)
	u32 nr = n + (n == 9 && w[0] >> 24 == GV_OP_SEGMENT && (w[7] >> 31) ? 15 : 0);
	if (d->wp + nr * 4 > CLIPPER_RING_SZ)
	{
		//a JUMP to 0 , or a NOP when only a word is left
		ring_room(d, CLIPPER_RING_SZ - d->wp + n * 4);
		u32 j[2] = { GV_CMD_HDR(GV_OP_JUMP, 0, 1), 0 }, nop = GV_CMD_HDR(GV_OP_NOP, 0, 0);
		if (CLIPPER_RING_SZ - d->wp >= 8)
			io->mwr(CLIPPER_RING + d->wp, j, 8);
		else
			io->mwr(CLIPPER_RING + d->wp, &nop, 4);
		d->wp = 0;
	}
	ring_room(d, n * 4);
	io->mwr(CLIPPER_RING + d->wp, w, n * 4);
	d->wp = (d->wp + n * 4) & (CLIPPER_RING_SZ - 1);
	io->wr(CLIPPER_RING_WPTR, d->wp);
	d->pend = true;
}

static bool has_clock(clipper_drv* d)
{
	return d->io->board && d->io->rd(CLIPPER_BOARD_REV) >= 2;
}

u32 clipper_clock_khz(clipper_drv* d, u32 sel)
{
	return has_clock(d) ? d->io->rd(sel ? CLIPPER_CLK_KHZ1 : CLIPPER_CLK_KHZ0) : 0;
}

int clipper_get_clock(clipper_drv* d)
{
	return has_clock(d) ? (d->io->rd(CLIPPER_CLK) & CLIPPER_CLK_CUR) != 0 : -1;
}

bool clipper_set_clock(clipper_drv* d, u32 sel)
{
	clipper_io* io = d->io;
	if (!has_clock(d))
		return false;
	sel &= 1;
	//crl_de10_csw : crl_core reset , the f2sdram port quiet , the clock gated , switched , let go (a few us ; the
	//bridge waits while the clock is off)
	io->wr(CLIPPER_CLK, sel);
	u64 t0 = clipper_ns();
	u32 c;
	while (((c = io->rd(CLIPPER_CLK)) & CLIPPER_CLK_SW) || ((c & CLIPPER_CLK_CUR) != 0) != (sel != 0))
		if (clipper_ns() - t0 > 50000000ull)
			return false;
	io->set_mhz(io->rd(sel ? CLIPPER_CLK_KHZ1 : CLIPPER_CLK_KHZ0) / 1000.0);
	d->wp = d->rp = 0;
	d->pend = false;
	clipper_start(d);
	return true;
}

int clipper_get_hdmi(clipper_drv* d)
{
	clipper_io* io = d->io;
	if (!io->board || io->rd(CLIPPER_BOARD_REV) < 3 || (io->rd(CLIPPER_CAPS) & CLIPPER_CAPS_HDMI) != CLIPPER_CAPS_HDMI)
		return -1;
	u32 c = io->rd(CLIPPER_HDMI_MODE) >> CLIPPER_HDMI_CUR;
	if (!(c & CLIPPER_HDMI_27))
		return CLIPPER_1080P;
	return (c & CLIPPER_HDMI_15K ? CLIPPER_480I : CLIPPER_480P) + (c & CLIPPER_HDMI_576 ? 1 : 0);
}

const char* clipper_hdmi_name(u32 mode, u32 vt)
{
	static const char* const n[] = { "1080p", "480p", "576p", "480i", "576i" };//CLIPPER_1080P ..
	if (clipper_hdmi_15k(mode) && vt && !(vt & 1))
		return mode == CLIPPER_480I ? "240p" : "288p";
	return n[mode];
}

bool clipper_hdmi_can(clipper_drv* d, u32 mode)
{
	return clipper_get_hdmi(d) >= 0 && (!clipper_hdmi_15k(mode) || (d->io->rd(CLIPPER_CAPS) & CLIPPER_CAPS_15K));
}

void clipper_hdmi_off(clipper_drv* d)
{
	if (clipper_hdmi_can(d, CLIPPER_480I))
		d->io->wr(CLIPPER_HDMI_MODE, CLIPPER_HDMI_OFF);
}

bool clipper_hdmi_total(u32 mode, u32 ht, u32 vt)
{
	if (mode == CLIPPER_480P || mode == CLIPPER_480I)
		return ht >= 856 && ht <= 860 && vt >= 524 && vt <= 528;
	return (mode == CLIPPER_576P || mode == CLIPPER_576I) && ht >= 862 && ht <= 866 && vt >= 623 && vt <= 627;
}

void clipper_ask_hdmi(clipper_drv* d, u32 mode, u32 ht, u32 vt)
{
	const bool p = mode == CLIPPER_576P || mode == CLIPPER_576I;
	u32 v = mode == CLIPPER_1080P ? 0 : p ? CLIPPER_HDMI_27 | CLIPPER_HDMI_576
	                                      : CLIPPER_HDMI_27;
	if (clipper_hdmi_15k(mode))
		v |= CLIPPER_HDMI_15K | (d->csync ? CLIPPER_HDMI_CSYNC : 0);
	if (clipper_hdmi_total(mode, ht, vt))
		v |= ((ht - (p ? 864 : 858)) & 7) << CLIPPER_HDMI_HT | ((vt - (p ? 625 : 525)) & 7) << CLIPPER_HDMI_VT;
	d->io->wr(CLIPPER_HDMI_MODE, v);
}

bool clipper_set_hdmi(clipper_drv* d, u32 mode)
{
	clipper_io* io = d->io;
	if (!clipper_hdmi_can(d, mode))
		return false;
	clipper_ask_hdmi(d, mode, 0, 0);
	u64 t0 = clipper_ns();
	while ((io->rd(CLIPPER_HDMI_MODE) & CLIPPER_HDMI_SW) || clipper_get_hdmi(d) != (int)mode)
		if (clipper_ns() - t0 > 50000000ull)
			return false;
	return true;
}

void clipper_vi_15k(clipper_io* io, u32 mode, u32 pa, u32 w, u32 nl, u32 st)
{
	const u32 max = mode == CLIPPER_576I ? 288 : 240;
	u32 low = 0;
	if (nl > 288)
	{
		low = st;
		nl /= 2;
		st *= 2;
	}
	if (nl > max)
	{
		pa += (nl - max) / 2 * st;
		nl = max;
	}
	io->wr(CLIPPER_VI_XFB, pa);
	io->wr(CLIPPER_VI_XFB, (pa + low) | CLIPPER_VI_XFB_LOW);
	io->wr(CLIPPER_VI_SIZE, w | nl << 16);
	io->wr(CLIPPER_VI_STRIDE, st);
	io->wr(CLIPPER_VI_CTRL, 1);
}

u32 clipper_vi_fit(u32 mode, bool frame, u32* nl, bool* dbl)
{
	*dbl = !frame && *nl <= (mode != CLIPPER_1080P ? CLIPPER_VI_DOUBLE_27 : CLIPPER_VI_DOUBLE_MAX);
	u32 max = *dbl ? 240 : 480;
	if (mode != CLIPPER_480P || *nl <= max)
		return 0;
	u32 sk = (*nl - max) / 2;
	*nl = max;
	return sk;
}
