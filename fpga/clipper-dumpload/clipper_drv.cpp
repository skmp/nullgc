//the ARM's driver (clipper_drv.h) : out of clipper.cpp's vector run , the same sequences , gold free . commands queue in
//the ring ; the waits poll STATUS every 256 clocks
#include "clipper_drv.h"
#include "gc/gx/setup/compact.h"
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
	l[n].flag = 0;
	l[n].on = true;
	return arm(n);
}

bool clipper_irq_sw::on_mem(u32 n, u32* flag, u32 bits, u32* zero)
{
	if (n >= CLIPPER_IRQ_N)
		return false;
	if (!l[n].on)
		l[n].s = {};
	l[n].flag = flag;
	l[n].bits = bits;
	l[n].zero = zero;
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
				if (l[n].flag)
				{
					__atomic_fetch_or(l[n].flag, l[n].bits, __ATOMIC_SEQ_CST);
					__atomic_thread_fence(__ATOMIC_SEQ_CST);
					if (l[n].zero)
						__atomic_store_n(l[n].zero, 0, __ATOMIC_RELAXED);
					l[n].s.n_sig++;
				}
				else if (!syscall(SYS_tgkill, getpid(), l[n].tid, l[n].sig))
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
	const u32 st = io->rd(CLIPPER_STATUS), e = io->rd(CLIPPER_ERR_DATA);
	if (st & CLIPPER_ST_ERROR && (st >> 8 & 0xFF) == GV_ERR_TILE)
		printf("%s: error 0x09 : a triangle's box isn't in the tile that lists it : state %u , tile %u , %u\n", d->who, e >> 10, e & 31, e >> 5 & 31);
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

u32 clipper_probe(clipper_drv* d, bool* ed)
{
	clipper_io* io = d->io;
	const u32 sb = GV_STATE_BASE(0), pb = GV_PRIM_BASE(0), tb = GV_LIST_BASE(0), nmis = d->nmis;
	const bool er = d->err_reset, q = d->quiet;
	*ed = false;
	//the state : its header , then the groups , registers of 0
	u32 s[8 + 24 + 80 + 24 + 64] = {}, *g = s + 8;
	const u32 bp[256] = {};
	s[0] = gv_isp_word(bp);
	s[2] = 1, s[3] = 4, s[4] = 14, s[5] = 17;
	static_assert(GV_PE_WORDS == 24 && GV_TEVC_WORDS == 80 && GV_TEVK_WORDS == 24 && GV_TEX_WORDS == 64, "the groups' places");
	for (u32 i = 0; i < GV_PE_WORDS; i++)
		*g++ = (u32)gv_pe_regs[i] << 24;
	for (u32 i = 0; i < GV_TEVC_WORDS; i++)
		*g++ = gv_tevc_reg(i) << 24;
	//(8-15 : the konst registers , bit 23)
	for (u32 i = 0; i < GV_TEVK_WORDS; i++)
		*g++ = gv_tevk_reg(i) << 24 | (i >= 8 && i < 16 ? 1u << 23 : 0);
	for (u32 i = 0; i < GV_TEX_WORDS; i++)
		*g++ = gv_tex_reg(i) << 24;
	const u32 sc[4] = { 0, 0, 639, 527 };
	suc_sc_put(sc, s);
	//the record , 3 vertices of (x , y , z , iw) behind it : 8 x 8 pixels in tile (1 , 1) , listed in tile 0
	u32 p[8 + 3 * 4] = {}, xy[3] = { 40 * 12, 48 * 12, 40 * 12 }, yy[3] = { 40 * 12, 40 * 12, 48 * 12 };
	u8 ix[24];
	for (u32 i = 0; i < 24; i++)
		ix[i] = (u8)(i % 3);
	suc_list_pack(8 / 2, 0, ix, p);
	for (u32 i = 0; i < 3; i++)
	{
		p[8 + i * 4] = xy[i] | yy[i] << 16;
		p[8 + i * 4 + 3] = 0x3F800000;
	}
	u32 tt[4] = { 0, tb + GV_TT_SIZE, 1, 0 }, ch[16] = { GV_REF_LIST | 1 };
	const u32 c[9] = { GV_CMD_HDR(GV_OP_SEGMENT, GV_SEG_COMPACT, 8), pb, sizeof(p), sb, sizeof(s), tb, 1, 0, 0 };
	u32 r = CLIPPER_PROBE_RST;
	d->err_reset = false;
	d->quiet = true;
	d->stop = false;
	if (clipper_soft_reset(d))
	{
		d->wp = d->rp = 0;
		clipper_start(d);
		io->mwr(sb, s, sizeof(s));
		io->mwr(pb, p, sizeof(p));
		io->mwr(tb, tt, sizeof(tt));
		io->mwr(tb + GV_TT_SIZE, ch, sizeof(ch));
		io->wr(CLIPPER_CTRL, CLIPPER_CTRL_RUN | clipper_ctrl(d));
		clipper_ring_cmd(d, c, 9);
		const u32 st = d->stop ? 0 : clipper_wait_idle(d);
		r = d->stop ? CLIPPER_PROBE_HANG : st & CLIPPER_ST_ERROR ? st >> 8 & 0xFF
		                                                         : 0;
		//(st 0 , tile 0 , 0)
		*ed = r == GV_ERR_TILE && !io->rd(CLIPPER_ERR_DATA);
	}
	if (!clipper_soft_reset(d))
		r = CLIPPER_PROBE_RST;
	d->wp = d->rp = 0;
	d->pend = d->stop = false;
	d->nmis = nmis;
	d->err_reset = er;
	d->quiet = q;
	return r;
}

const char* clipper_kind_name(u32 kind)
{
	return kind == GV_VERSION_RECORDS ? "records" : kind == GV_VERSION_COMPACT ? "compact"
	                                                                           : "strips";
}

u32 clipper_kind(clipper_drv* d, bool on, char* why, u32 n)
{
	const u32 ver = d->io->rd(CLIPPER_VERSION);
	if (ver == GV_VERSION_RECS)
		return ver;
	if (ver == GV_VERSION_RECORDS && !on)
		return ver;
	if (ver == GV_VERSION_RECORDS)
	{
		snprintf(why, n, "--clipper-strips on : the core's VERSION is 1 , it takes prim records only : leave the option out");
		return 0;
	}
	if (ver != GV_VERSION_COMPACT)
	{
		snprintf(why, n, "the core's VERSION is %u , this build knows %u (prim records) , %u (compact prims) and %u (strip and list records)", ver,
		         GV_VERSION_RECORDS, GV_VERSION_COMPACT, GV_VERSION_RECS);
		return 0;
	}
	bool ed;
	const u32 e = clipper_probe(d, &ed);
	//(a trial bitstream : what it takes is known by now , no option for it)
	if (e == GV_ERR_TILE && ed)
		return GV_VERSION_RECS;
	if (e == 0x04)
	{
		if (!on)
			return ver;
		snprintf(why, n, "--clipper-strips on : this core has no strip and list records (VERSION 2 , a list record is its error 0x04) : leave the option out , or load the trial bitstream");
		return 0;
	}
	if (e == CLIPPER_PROBE_RST)
		snprintf(why, n, "SOFT_RESET never finished (STATUS %08X) : load the bitstream again", d->io->rd(CLIPPER_STATUS));
	else if (e == CLIPPER_PROBE_HANG)
		snprintf(why, n, "the core says VERSION 2 and hangs on a list record (the start's probe , COMMANDS.md 5.4.2) : not one this build knows");
	else
		snprintf(why, n, "the core says VERSION 2 and ends a list record w/ error 0x%02X , not 0x04 or 0x09 (the start's probe , COMMANDS.md 5.4.2) : not one this build knows", e);
	return 0;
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
