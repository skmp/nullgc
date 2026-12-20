//the ARM's side of a golden vector run (clipper.h) : core_sim's run , now shared w/ clipper-dumpload . commands queue in
//the ring ; before a check , and before a write to memory a queued command may still read (MEM , DDR : the arenas
//alternate , as the ARM's fences would) , it waits for STATUS.IDLE (polled every 256 clocks) . it never inserts a
//command (a FENCE after a ZDEAD SEGMENT is an error 0x05)
#include "clipper.h"
#include "board/board_vi.h"
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <vector>

#define EFB_W 640
#define EFB_H 528
#define TILES 340
#define TMEM_SZ 0x100000u

u64 clipper_ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000000000ull + t.tv_nsec;
}

void clipper_init(clipper_run* r, clipper_io* io, const char* who)
{
	memset((void*)r, 0, sizeof(*r));
	static clipper_hooks none;
	r->io = io;
	r->hk = &none;
	r->who = who;
	r->frames_max = ~0u;
	r->max_clk = ~0ull;
	r->gtop = CLIPPER_GTOP;
	r->gsize = CLIPPER_GSIZE;
}

void clipper_mis(clipper_run* r, const char* f, ...)
{
	r->nmis++;
	if (r->nmis > 20)
		return;
	va_list a;
	va_start(a, f);
	printf("%s: clock %llu : ", r->who, (unsigned long long)r->io->clk());
	vprintf(f, a);
	printf("\n");
	va_end(a);
}

static void hang(clipper_run* r, const char* what)
{
	printf("%s: clock %llu : %s : stopped\n", r->who, (unsigned long long)r->io->clk(), what);
	r->nmis++;
}

static u32 efb_a(u32 t, bool z)
{
	return CLIPPER_EFB + (z ? 0x200000 : 0) + t * 4096;
}
static u32 rows(u32 t)
{
	return t >= 320 ? 16 : 32;
}
static u32 ctrl(clipper_run* r)
{
	return (r->fwd ? CLIPPER_CTRL_FWD : 0) | CLIPPER_CTRL_IRQ_EN;
}

//guest ram (COMMANDS.md 3.3) : guest order <-> the reversed (GUEST_FWD 0) or forward layout
static std::vector<u8> gtmp;
static void gwr(clipper_run* r, u32 pa, const u8* b, u32 n)
{
	if (r->fwd)
	{
		r->io->mwr(r->gtop + pa, b, n);
		return;
	}
	gtmp.resize(n);
	for (u32 i = 0; i < n; i++)
		gtmp[n - 1 - i] = b[i];
	r->io->mwr(r->gtop - pa - n, gtmp.data(), n);
}
static void grd(clipper_run* r, u32 pa, u8* b, u32 n)
{
	if (r->fwd)
	{
		r->io->mrd(r->gtop + pa, b, n);
		return;
	}
	gtmp.resize(n);
	r->io->mrd(r->gtop - pa - n, gtmp.data(), n);
	for (u32 i = 0; i < n; i++)
		b[i] = gtmp[n - 1 - i];
}

//============================================================ waits
static void diag(clipper_run* r)
{
	clipper_io* io = r->io;
	printf("%s: STATUS %08X , RPTR %X , WPTR %X , ERR_INFO %X , ERR_DATA %08X , FENCE_DONE %08X , PERF 0 %u\n", r->who,
	       io->rd(CLIPPER_STATUS), io->rd(CLIPPER_RING_RPTR), io->rd(CLIPPER_RING_WPTR), io->rd(CLIPPER_ERR_INFO),
	       io->rd(CLIPPER_ERR_DATA), io->rd(CLIPPER_FENCE_DONE), io->rd(CLIPPER_PERF(0)));
}

u32 clipper_wait_idle(clipper_run* r)
{
	clipper_io* io = r->io;
	u64 t0 = io->clk();
	for (;;)
	{
		u32 s = io->rd(CLIPPER_STATUS);
		if (s & (CLIPPER_ST_IDLE | CLIPPER_ST_ERROR))
		{
			r->pend = false;
			if ((s & CLIPPER_ST_ERROR) && r->err_reset && !r->stop)
			{
				hang(r, "ERROR");
				diag(r);
				r->stop = true;
			}
			return s;
		}
		io->wait(256);
		if (io->clk() - t0 > 200000000ull || io->clk() > r->max_clk)
		{
			char b[96];
			snprintf(b, sizeof(b), "never idle (STATUS %08X , RPTR %X)", s, io->rd(CLIPPER_RING_RPTR));
			hang(r, b);
			if (r->err_reset)
				diag(r);
			r->stop = true;
			return s;
		}
	}
}

bool clipper_soft_reset(clipper_run* r)
{
	clipper_io* io = r->io;
	u64 t0 = io->clk();
	io->wr(CLIPPER_CTRL, CLIPPER_CTRL_SOFT_RESET | ctrl(r));
	while (io->clk() - t0 < 400000)
	{
		if (io->rd(CLIPPER_STATUS) & CLIPPER_ST_IDLE)
			return true;
		io->wait(64);
	}
	return false;
}

//============================================================ the ring
static void ring_room(clipper_run* r, u32 nb)
{
	//free bytes : one word kept empty (RPTR == WPTR is empty) . an error , or RPTR still for 200 M clocks : stopped
	clipper_io* io = r->io;
	u64 t0 = io->clk();
	for (;;)
	{
		u32 fr = (r->rp - r->wp - 4) & (CLIPPER_RING_SZ - 1);
		if (fr >= nb)
			return;
		io->wait(256);
		u32 rp = io->rd(CLIPPER_RING_RPTR), s = io->rd(CLIPPER_STATUS);
		if (rp != r->rp)
			t0 = io->clk();
		r->rp = rp;
		if (s & CLIPPER_ST_ERROR)
		{
			hang(r, "ERROR w/ the ring full");
			diag(r);
			r->stop = true;
			return;
		}
		if (io->clk() - t0 > 200000000ull || io->clk() > r->max_clk)
		{
			hang(r, "the ring never drained");
			diag(r);
			r->stop = true;
			return;
		}
	}
}
static void ring_cmd(clipper_run* r, const u32* w, u32 n)
{
	clipper_io* io = r->io;
	//a ZDEAD SEGMENT : room for the COPY after it too (a JUMP between them is an error 0x05)
	u32 nr = n + (n == 9 && w[0] >> 24 == GV_OP_SEGMENT && (w[7] >> 31) ? 15 : 0);
	if (r->wp + nr * 4 > CLIPPER_RING_SZ)
	{
		//a JUMP to 0 , or a NOP when only a word is left
		ring_room(r, CLIPPER_RING_SZ - r->wp + n * 4);
		u32 j[2] = { GV_CMD_HDR(GV_OP_JUMP, 0, 1), 0 }, nop = GV_CMD_HDR(GV_OP_NOP, 0, 0);
		if (CLIPPER_RING_SZ - r->wp >= 8)
			io->mwr(CLIPPER_RING + r->wp, j, 8);
		else
			io->mwr(CLIPPER_RING + r->wp, &nop, 4);
		r->wp = 0;
	}
	ring_room(r, n * 4);
	io->mwr(CLIPPER_RING + r->wp, w, n * 4);
	r->wp = (r->wp + n * 4) & (CLIPPER_RING_SZ - 1);
	io->wr(CLIPPER_RING_WPTR, r->wp);
	r->pend = true;
}

//============================================================ the tile state (DBG target 2)
struct tst
{
	bool cpend, zpend;
	u32 cmask, cval, zval;
};
static void ts_get(clipper_run* r, u32 t, tst* s)
{
	r->io->wr(CLIPPER_DBG_ADDR, CLIPPER_DBG_TST | t * 4);
	u32 w[4];
	for (u32 k = 0; k < 4; k++)
		w[k] = r->io->rd(CLIPPER_DBG_DATA);
	s->cpend = w[0] & 1;
	s->zpend = w[0] >> 1 & 1;
	s->cmask = w[1];
	s->cval = w[2];
	s->zval = w[3];
}
static void ts_clear(clipper_run* r, u32 t)
{
	r->io->wr(CLIPPER_DBG_ADDR, CLIPPER_DBG_TST | t * 4);
	for (u32 k = 0; k < 4; k++)
		r->io->wr(CLIPPER_DBG_DATA, 0);
}

//============================================================ xfb copies : the VI , dumps
struct xfb
{
	u32 pa, w, gw, nl, st, fm;
};
//a COPY's payload : false if it isn't an xfb copy
static bool xfb_get(const u32* w, xfb* x)
{
	u32 sz = 0, dst = 0, stride = 0, ys = 0, ct = 0;
	for (u32 i = 0; i < 14; i++)
	{
		u32 a = w[i] >> 24, v = w[i] & 0xFFFFFF;
		if (a == 0x4A)
			sz = v;
		else if (a == 0x4B)
			dst = v;
		else if (a == 0x4D)
			stride = v;
		else if (a == 0x4E)
			ys = v;
		else if (a == 0x52)
			ct = v;
	}
	if (!(ct >> 14 & 1))
		return false;
	x->fm = ct >> 12 & 3;
	x->w = (sz & 0x3FF) + 1;
	u32 h = (sz >> 10 & 0x3FF) + 1, s = 256;
	x->gw = (x->w + 15) & ~15u;
	if (ct >> 10 & 1)
		s = (ys & 0x1FF) ? ys & 0x1FF : 256;
	x->pa = (dst << 5) & 0x1FFFFE0;
	x->st = (stride & 0x3FF) << 5;
	x->nl = 0;
	for (u32 pos = 0, i = 0; pos <= (h - 1) << 8 && x->nl < 1024; pos += s, i++)
		if (!x->fm || (i & 1) == x->fm - 2)
			x->nl++;
	return true;
}
static void xfb_dump(clipper_run* r, const xfb* x, u32 n)
{
	if (x->fm == 1)
		return;
	std::vector<u8> line(x->gw * 2), rgb(x->gw * 3 * x->nl);
	for (u32 y = 0; y < x->nl; y++)
	{
		grd(r, x->pa + y * x->st, line.data(), x->gw * 2);
		board_yuyv_line(line.data(), x->gw, &rgb[y * x->gw * 3]);
	}
	char fn[512];
	snprintf(fn, sizeof(fn), "%s/xfb_%u.ppm", r->dump, n);
	FILE* f = fopen(fn, "wb");
	if (!f)
	{
		printf("%s: can't write %s\n", r->who, fn);
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", x->gw, x->nl);
	fwrite(rgb.data(), 1, rgb.size(), f);
	fclose(f);
}
static void xfb_vi(clipper_run* r, const xfb* x)
{
	clipper_io* io = r->io;
	u32 w = x->gw > 640 ? 640 : x->gw, nl = x->nl > 576 ? 576 : x->nl;
	io->wr(CLIPPER_VI_XFB, x->pa);
	io->wr(CLIPPER_VI_SIZE, w | nl << 16);
	io->wr(CLIPPER_VI_STRIDE, x->st);
	io->wr(CLIPPER_VI_CTRL, 1 | (nl <= 288 ? 2 : 0));
}

//============================================================ frames
static void frame_end(clipper_run* r)
{
	clipper_wait_idle(r);
	u32 p = r->io->rd(CLIPPER_PERF(0));
	u64 t = clipper_ns();
	if (r->n_fr < sizeof(r->fr) / sizeof(r->fr[0]))
		r->fr[r->n_fr++] = { p - r->perf0, t - r->frame_ns };
	r->perf0 = p;
	r->frame_ns = t;
	r->frames++;
}

void clipper_frames(clipper_run* r)
{
	if (!r->n_fr)
		return;
	u64 b = 0, ns = 0;
	for (u32 i = 0; i < r->n_fr; i++)
	{
		b += r->fr[i].busy;
		ns += r->fr[i].ns;
		if (!r->quiet)
			printf("%s:   frame %u : %u busy clocks , %.3f ms\n", r->who, i, r->fr[i].busy, r->fr[i].ns * 1e-6);
	}
	printf("%s: %u frames : %llu busy clocks a frame (PERF 0) , %.3f ms a frame (the ARM's writes and checks too) , "
	       "%.1f frames a second\n",
	       r->who, r->n_fr, (unsigned long long)(b / r->n_fr), ns * 1e-6 / r->n_fr, ns ? r->n_fr * 1e9 / ns : 0.0);
}

void clipper_perf(clipper_run* r)
{
	static const u32 pk[] = { 0, 1, 2, 3, 26, 27, 28, 29, 30, 31 };
	printf("%s: PERF", r->who);
	for (u32 k : pk)
		printf(" %u:%u", k, r->io->rd(CLIPPER_PERF(k)));
	printf("\n");
}

//============================================================ the run
int clipper_pass(clipper_run* r, const char* path)
{
	clipper_io* io = r->io;
	clipper_hooks* hk = r->hk;
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, r->who, path);
		return 2;
	}
	if (g.hdr[3] != EFB_W || g.hdr[4] != EFB_H || g.hdr[5] != 32 || g.hdr[2] > r->gsize || (g.hdr[2] & 31))
	{
		printf("%s: unexpected header\n", r->who);
		gold_close(&g);
		return 2;
	}
	if (!hk->begin(g.hdr))
	{
		gold_close(&g);
		return 2;
	}
	//start (COMMANDS.md 12.1) : the registers , the reset's tile state pass , INIT , RUN
	io->wr(CLIPPER_CTRL, 0);
	io->wr(CLIPPER_RING_BASE, CLIPPER_RING);
	io->wr(CLIPPER_RING_SIZE, CLIPPER_RING_SZ);
	io->wr(CLIPPER_FENCE_ADDR, CLIPPER_FENCE);
	io->wr(CLIPPER_GUEST_TOP, r->gtop);
	io->wr(CLIPPER_GUEST_SIZE, r->gsize);
	io->wr(CLIPPER_TMEM_BASE, CLIPPER_TMEM);
	io->wr(CLIPPER_EFB_BASE, CLIPPER_EFB);
	io->wr(CLIPPER_CTRL, ctrl(r));
	io->wr(CLIPPER_IRQ_MASK, 3);
	clipper_wait_idle(r);
	gold_rec rc;
	u32 si_flags = 0, fence = 0;
	bool init = false, fenced = false, end = false, cut = false;//cut : --frames / --max-clk ended the run
	r->n_rec = 0;
	static u32 tc[1024], tz[1024];
	while (!r->stop && gold_next(&g, &rc))
	{
		if (hk->rec())
			break;
		r->n_rec++;
		if (io->clk() > r->max_clk)
		{
			printf("%s: --max-clk reached\n", r->who);
			cut = true;
			break;
		}
		switch (rc.type)
		{
		case GV_INIT: {
			if (rc.n != GV_TILES * 2048 + TMEM_SZ / 4 + GV_RING_BYTES / 4)
			{
				clipper_mis(r, "bad INIT");
				break;
			}
			if (r->pend)
				clipper_wait_idle(r);
			for (u32 t = 0; t < TILES; t++)
			{
				const u32* w = gold_init_tile(&rc, t);
				io->mwr(efb_a(t, false), w, 4096);
				io->mwr(efb_a(t, true), w + 1024, 4096);
				ts_clear(r, t);
			}
			const u8* tm = gold_init_tmem(&rc);
			io->mwr(CLIPPER_TMEM, tm, TMEM_SZ);
			const u8* ring = gold_init_ring(&rc);
			io->wr(CLIPPER_DBG_ADDR, CLIPPER_DBG_RING);
			for (u32 i = 0; i < GV_RING_BYTES / 4; i++)
			{
				u32 v;
				memcpy(&v, ring + i * 4, 4);
				io->wr(CLIPPER_DBG_DATA, v);
			}
			io->wr(CLIPPER_DBG_ADDR, CLIPPER_DBG_TLUT);
			for (u32 i = 0; i < 4096; i++)
				io->wr(CLIPPER_DBG_DATA, (u32)tm[0x80000 + 32 * i] << 8 | tm[0x80000 + 32 * i + 1]);
			hk->init(&rc, tm, ring);
			if (!init)
			{
				io->wr(CLIPPER_CTRL, CLIPPER_CTRL_RUN | ctrl(r));
				r->run_clk = io->clk();
				hk->run();
				if (r->frame_wait)
					r->perf0 = io->rd(CLIPPER_PERF(0));
				r->frame_ns = r->run_ns = clipper_ns();
			}
			init = true;
			break;
		}
		case GV_MEM: {
			u32 pa = rc.w[0], n = rc.w[1];
			if ((pa & 31) || (n & 31) || pa + n > r->gsize || rc.n < 2 + n / 4)
			{
				clipper_mis(r, "bad MEM record");
				break;
			}
			if (r->pend)
				clipper_wait_idle(r);
			gwr(r, pa, rc.b + 8, n);
			hk->mem(pa, rc.b + 8, n);
			break;
		}
		case GV_DDR:
			if (r->pend)
				clipper_wait_idle(r);
			io->mwr(rc.w[0], rc.b + 8, rc.w[1]);
			hk->ddr(rc.w[0], rc.b + 8, rc.w[1]);
			break;
		case GV_SEGINFO:
			si_flags = rc.n >= 2 ? rc.w[1] : 0;
			break;
		case GV_CMD: {
			u32 op = rc.w[0] >> 24;
			if (op == GV_OP_FENCE)
			{
				fence = rc.w[1];
				fenced = true;
			}
			hk->cmd(rc.w, rc.n);
			ring_cmd(r, rc.w, rc.n);
			xfb x;
			if (op == GV_OP_COPY && rc.n >= 15 && xfb_get(rc.w + 1, &x))
			{
				u32 n = r->n_xfb++;
				if (r->vi)
					xfb_vi(r, &x);
				if (r->dump)
				{
					clipper_wait_idle(r);
					xfb_dump(r, &x, n);
				}
			}
			if (op == GV_OP_MARK && (rc.w[0] >> 16 & GV_MARK_EOF))
			{
				if (r->frame_wait)
					frame_end(r);
				else if (r->frame_q)
					r->frames++;
			}
			if (r->frames_max != ~0u && r->frames >= r->frames_max)
				r->stop = cut = true;
			break;
		}
		case GV_CHECK_TILES: {
			if (r->pend)
				clipper_wait_idle(r);
			bool seg = rc.flags == GV_CK_SEGMENT;
			bool soft = seg && (si_flags & (GV_SI_INEXACT | GV_SI_SPLIT));
			u32 n = gold_ctiles(&rc);
			for (u32 i = 0; i < n; i++)
			{
				gold_ctile t = gold_ctile_get(&rc, i);
				if (t.t >= TILES)
					continue;
				r->nchk++;
				bool zc = !(t.flags & GV_CT_ZDEAD);
				tst s;
				ts_get(r, t.t, &s);
				io->mrd(efb_a(t.t, false), tc, 4096);
				io->mrd(efb_a(t.t, true), tz, 4096);
				u32 nb = 0, fk = 0, fp = 0, fd = 0, fx = 0;
				for (u32 k = 0; k < rows(t.t) * 32; k++)
				{
					u32 c = (s.cpend ? (tc[k] & ~s.cmask) | (s.cval & s.cmask) : tc[k]) & 0xFFFFFF;
					u32 z = (s.zpend ? s.zval : tz[k]) & 0xFFFFFF;
					bool bc = c != (t.c[k] & 0xFFFFFF), bz = zc && z != (t.z[k] & 0xFFFFFF);
					if ((bc || bz) && !nb)
					{
						fk = k;
						fp = bc ? 0 : 1;
						fd = bc ? c : z;
						fx = (bc ? t.c[k] : t.z[k]) & 0xFFFFFF;
					}
					nb += bc + bz;
				}
				if (!nb)
					continue;
				if (r->verbose && !soft)
				{
					//the tile's map : . equal , c colour , z z , b both
					for (u32 y = 0; y < rows(t.t); y++)
					{
						printf("  ");
						for (u32 x = 0; x < 32; x++)
						{
							u32 k = y * 32 + x;
							u32 c = (s.cpend ? (tc[k] & ~s.cmask) | (s.cval & s.cmask) : tc[k]) & 0xFFFFFF;
							u32 z = (s.zpend ? s.zval : tz[k]) & 0xFFFFFF;
							bool bc = c != (t.c[k] & 0xFFFFFF), bz = zc && z != (t.z[k] & 0xFFFFFF);
							putchar(bc && bz ? 'b' : bc   ? 'c'
							                         : bz ? 'z'
							                              : '.');
						}
						printf("\n");
					}
				}
				if (soft)
				{
					printf("%s: tile %u : %u words differ in an %s segment (reported , resynced)\n", r->who, t.t, nb,
					       si_flags & GV_SI_INEXACT ? "INEXACT" : "SPLIT");
					io->mwr(efb_a(t.t, false), t.c, 4096);
					if (zc)
						io->mwr(efb_a(t.t, true), t.z, 4096);
					ts_clear(r, t.t);
					hk->tile_set(t.t, t.c, zc ? t.z : 0);
					continue;
				}
				char mw[64];
				hk->tile_why(t.t, t.c, t.z, zc, fk, fp, mw, sizeof(mw));
				clipper_mis(r, "tile %u (record %u , %s) : %u words differ , first x %u y %u %s : dut %06X , expected %06X%s",
				            t.t, r->n_rec, seg ? "segment" : rc.flags == GV_CK_CLEAR ? "clear"
				                                                                     : "final",
				            nb, (t.t % 20) * 32 + fk % 32, (t.t / 20) * 32 + fk / 32, fp ? "z" : "c", fd, fx, mw);
			}
			if (seg)
				si_flags = 0;
			break;
		}
		case GV_CHECK_RAM: {
			if (r->pend)
				clipper_wait_idle(r);
			u32 pa = rc.w[0], n = rc.w[1], nb = 0, f = 0;
			r->nchk++;
			std::vector<u8> b(n);
			grd(r, pa, b.data(), n);
			for (u32 i = 0; i < n; i++)
				if (b[i] != rc.b[8 + i] && !nb++)
					f = i;
			if (nb)
				clipper_mis(r, "guest ram 0x%08X (%u bytes , record %u) : %u differ , the first at 0x%08X", pa, n, r->n_rec,
				            nb, pa + f);
			break;
		}
		case GV_CHECK_TMEM: {
			if (r->pend)
				clipper_wait_idle(r);
			u32 a = rc.w[0], n = rc.w[1], nb = 0;
			r->nchk++;
			std::vector<u8> b(n);
			for (u32 i = 0; i < n;)
			{
				//up to the image's end , then from its start
				u32 o = (a + i) & (TMEM_SZ - 1), k = n - i < TMEM_SZ - o ? n - i : TMEM_SZ - o;
				io->mrd(CLIPPER_TMEM + o, &b[i], k);
				i += k;
			}
			for (u32 i = 0; i < n; i++)
				nb += b[i] != rc.b[8 + i];
			if (nb)
				clipper_mis(r, "TMEM 0x%05X (%u bytes , record %u) : %u differ", a, n, r->n_rec, nb);
			break;
		}
		case GV_PEEK:
		case GV_POKE: {
			u32 x = rc.w[0], y = rc.w[1];
			bool z = rc.w[2] != 0;
			if (x >= EFB_W || y >= EFB_H)
				break;
			if (r->pend)
				clipper_wait_idle(r);
			io->wr(CLIPPER_APER_ADDR, x | y << 10 | (z ? 1u << 20 : 0));
			if (rc.type == GV_POKE)
			{
				io->wr(CLIPPER_APER_DATA, rc.w[3]);
				hk->poke(x, y, z, rc.w[3]);
			}
			else
			{
				r->nchk++;
				u32 d = io->rd(CLIPPER_APER_DATA);
				if (d != rc.w[3])
					clipper_mis(r, "peek (%u , %u , %c) : %08X , expected %08X", x, y, z ? 'z' : 'c', d, rc.w[3]);
			}
			break;
		}
		case GV_END:
			end = true;
			if (rc.n < GV_END_N || rc.w[GV_END_RECORDS] != r->n_rec)
				clipper_mis(r, "END totals don't match the stream (%u records read)", r->n_rec);
			break;
		default:
			break;
		}
	}
	gold_close(&g);
	int e = hk->end();
	if (e == 1)
	{
		printf("%s: %s : %u checks , %u mismatches\n", r->who, path, r->nchk, r->nmis);
		return 1;
	}
	if (e == -1)
	{
		//the vector again from the start (the reset dropped what was queued)
		r->wp = r->rp = 0;
		r->pend = false;
		r->frames = r->n_fr = r->n_xfb = 0;
		return -1;
	}
	//a vector cut short (a record half written , being recorded again) must not pass on the checks before it
	if (g.err)
		clipper_mis(r, "the file ends inside a record (record %u)", r->n_rec + 1);
	else if (!end && !cut && !r->stop)
		clipper_mis(r, "no END record (%u records)", r->n_rec);
	if (!init)
		clipper_mis(r, "no INIT record");
	u32 st = clipper_wait_idle(r);
	r->nchk++;
	if (st & CLIPPER_ST_ERROR)
		clipper_mis(r, "STATUS %08X : error 0x%02X (ERR_INFO %X , ERR_DATA %08X)", st, st >> 8 & 0xFF,
		            io->rd(CLIPPER_ERR_INFO), io->rd(CLIPPER_ERR_DATA));
	if (fenced)
	{
		u32 fd = io->rd(CLIPPER_FENCE_DONE), fw;
		io->mrd(CLIPPER_FENCE, &fw, 4);
		if (fd != fence || fw != fence)
			clipper_mis(r, "FENCE %08X : FENCE_DONE %08X , the fence word %08X", fence, fd, fw);
	}
	printf("%s: %s : %u checks , %u mismatches\n", r->who, path, r->nchk, r->nmis);
	//an error or a hang : leave the core reset (the PERF line after this reads the reset's zeros)
	if (r->err_reset && (r->stop || (st & CLIPPER_ST_ERROR)))
	{
		clipper_perf(r);
		bool ok = clipper_soft_reset(r);
		printf("%s: SOFT_RESET %s\n", r->who, ok ? "done" : "never finished");
	}
	return r->nmis ? 1 : 0;
}
