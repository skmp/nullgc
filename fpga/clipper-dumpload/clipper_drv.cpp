//the ARM's driver (clipper_drv.h) : out of clipper.cpp's vector run , the same sequences , gold free . commands queue in
//the ring ; the waits poll STATUS every 256 clocks
#include "clipper_drv.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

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
