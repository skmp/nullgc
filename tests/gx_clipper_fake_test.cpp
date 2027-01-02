//the clipper backend and its driver against a fake core (clipper_io) that queues : the commands written stay in the
//ring until the arm waits (STATUS , RPTR) , then they're parsed (JUMP , NOP , no command across the end , a ZDEAD
//SEGMENT's COPY right after it) . the ARM's ddr3 writes and reads outside the ring , and the aperture , while
//commands are queued count as faults (the backend's idle before arenas , uploads , readback) ; ring writes over the
//queued bytes too . then : the ring's ends (driver) , thousands of segments and copies over a few wraps , guest ram
//(an epoch a sync , owned lines skipped , read back at sync and term , one entry a destination , read back past 64 w/o a
//sync , BP_COPY bit 3) , the board VI's xfb aligned and its line double , errors and a
//hang recovered every time . gx_clipper_vi : what the board scans out , from the vi's registers
#include "unit.h"
#include "gx_util.h"
#ifdef __linux__
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/cpu_if.h"
#include "gc/sched.h"
#include "gc/gx/gx.h"
#include "gc/host/fpga_irq.h"
#include "gc/gx/backend.h"
#include "gc/gx/clipper/clipper.h"
#include "gc/gx/clipper/cb_stats.h"
#include "gc/gx/clipper/cb_audio.h"
#include "gc/gx/clipper/cb_hdmi.h"
#include "gc/host/audio_out.h"
#include "gc/host/audio_stretch.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/host/video_out.h"
#include "gc/host/shot.h"
#include "gc/vi/vi.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "../fpga/clipper-dumpload/clipper_drv.h"
#include <math.h>
#include <stdio.h>
#include "gc/cp/cp.h"
#include "gc/pe/pe.h"
#include "gc/pi/pi.h"
#include "gc/gekko/bits.h"
#include "platform/plat.h"
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

struct fk_io : clipper_io
{
	std::vector<u8> m;
	u32 wptr = 0, rptr = 0;
	bool err = false, hang = false, zd = false, stuck = false;//stuck : no SOFT_RESET finishes
	int arm = 0;//doorbells until an error
	u32 nsoft = 0, nbusy = 0, nfault = 0, njump = 0, nnop = 0, nseg = 0, nzd = 0, ncopy = 0;
	u32 vi_xfb = 0, vi_size = 0, vi_ctrl = 0, vi_band = 0, vi_stride = 0, caps = 0;
	u32 ver = GV_VERSION_RECORDS;//VERSION : a segment w/ the other kind of prims is a fault
	u32 pr_e = 4, pr_d = 0, npr = 0;//VERSION 2 : what a list record (the driver's probe) ends w/ (0 : nothing , ~0 : a hang) , ERR_DATA
	u32 ec = 0;//the error's code
	u32 rev = 0, clk_ask = 0, clk_cur = 0, clk_sw = 0, nclkw = 0;//crl_board's CLK (BOARD_REV 2) : reads switching a while
	u32 hd_1st = 0;//the first write of it
	u32 hd_ask = 0, hd_cur = 0, hd_sw = 0, nhdw = 0;//its HDMI_MODE (CAPS bits 2 , 3)
	u32 hd_tot = 0, nhds = 0;//the totals' bits , mode switches
	bool hd_on = false;//a signal (CAPS_15K : from the first mode , or VI_CTRL's first bits)
	u32 n15 = 0, n31 = 0;//writes that left it a 15 kHz one , another
	u32 vi_low = 0;//VI_XFB w/ bit 2
	double mhz = 0;
	u32 wlo = 0, whi = 0, nwatch = 0;//ddr3 writes into [wlo , whi)
	u64 c = 0;
	u32 burst = 1000000;//commands a look at it runs
	virtual void fence(u32, bool)
	{
	}
	//what was written to ddr3 so far is there (a test that looks into it)
	virtual void settle()
	{
	}
	fk_io() : m(CLIPPER_DDR_SPAN)
	{
	}
	u32 w32(u32 off)
	{
		u32 v;
		memcpy(&v, &m[CLIPPER_RING - CLIPPER_DDR_BASE + off], 4);
		return v;
	}
	//the tile table at tt : its first reference is to a list record
	bool list_rec(u32 tt)
	{
		u32 c, r;
		memcpy(&c, &m[tt + 4 - CLIPPER_DDR_BASE], 4);
		if (c < CLIPPER_DDR_BASE || c >= CLIPPER_DDR_BASE + CLIPPER_DDR_SPAN)
			return false;
		memcpy(&r, &m[c - CLIPPER_DDR_BASE], 4);
		return (r & GV_REF_LIST) != 0;
	}
	bool queued()
	{
		return rptr != wptr;
	}
	void fault(const char* what)
	{
		if (nfault++ < 8)
			printf("fake core: %s (RPTR %X , WPTR %X)\n", what, rptr, wptr);
	}
	//the queued commands run
	void run()
	{
		if (err || hang || !queued())
			return;
		nbusy++;
		for (u32 k = 0; rptr != wptr && k < burst; k++)
		{
			u32 h = w32(rptr), op = h >> 24, nw = h & 0xFFFF;
			if (rptr + 4 * (1 + nw) > CLIPPER_RING_SZ)
			{
				fault("a command across the ring's end");
				rptr = wptr;
				return;
			}
			if (zd && op != GV_OP_COPY)
				fault("a ZDEAD SEGMENT w/o its COPY right after");
			zd = false;
			if (op == GV_OP_JUMP)
			{
				if (w32(rptr + 4))
					fault("a JUMP not to 0");
				njump++;
				rptr = 0;
				continue;
			}
			if (op == GV_OP_NOP)
				nnop++;
			else if (op == GV_OP_SEGMENT && ver == GV_VERSION_COMPACT && nw == 8 && list_rec(w32(rptr + 20)))
			{
				npr++;
				hang = pr_e == ~0u;
				err = pr_e && !hang;
				ec = pr_e;
				if (pr_e)
					return;
			}
			else if (op == GV_OP_SEGMENT)
			{
				nseg++;
				if (((h >> 16) & 0xFF) != (ver >= GV_VERSION_COMPACT ? GV_SEG_COMPACT : 0u))
					fault("a SEGMENT w/ prims this core doesn't take");
				if (nw == 8 && w32(rptr + 28) >> 31)
				{
					zd = true;
					nzd++;
				}
			}
			else if (op == GV_OP_COPY)
				ncopy++;
			else if (op == GV_OP_FENCE)
				fence(w32(rptr + 4), h >> 16 & 1);
			else if (op != GV_OP_MARK && op != GV_OP_PRELOAD && op != GV_OP_TLUT_LOAD && op != GV_OP_TEX_INVAL && op != GV_OP_EFB_RESET)
				fault("an unknown op");
			rptr = (rptr + 4 * (1 + nw)) & (CLIPPER_RING_SZ - 1);
		}
	}
	u32 rd(u32 r) override
	{
		c += 4;
		if (r == CLIPPER_ID)
			return CLIPPER_ID_VAL;
		if (r == CLIPPER_VERSION)
			return ver;
		if (r == CLIPPER_STATUS)
		{
			if (stuck)
				return CLIPPER_ST_BUSY;
			if (!err)
				run();
			if (err)
				return CLIPPER_ST_ERROR | ec << 8;
			return queued() ? CLIPPER_ST_BUSY : CLIPPER_ST_IDLE;
		}
		if (r == CLIPPER_RING_RPTR)
		{
			run();
			return rptr;
		}
		if (r == CLIPPER_RING_WPTR)
			return wptr;
		if (r == CLIPPER_ERR_DATA && err)
			return pr_d;
		if (r == CLIPPER_APER_DATA && queued())
			fault("an aperture read w/ commands queued");
		if (r == CLIPPER_BOARD_REV)
			return rev;
		if (r == CLIPPER_CAPS && rev >= 3)
			return caps;
		if (r == CLIPPER_CLK && rev >= 2)
		{
			if (clk_sw && !--clk_sw)
				clk_cur = clk_ask;
			return clk_ask | (clk_sw ? CLIPPER_CLK_SW : 0) | (clk_cur ? CLIPPER_CLK_CUR : 0);
		}
		if (r == CLIPPER_HDMI_MODE && rev >= 3 && (caps & CLIPPER_CAPS_HDMI) == CLIPPER_CAPS_HDMI)
		{
			if (hd_sw && !--hd_sw)
				hd_cur = hd_ask;
			return (k15() && !hd_on ? CLIPPER_HDMI_OFF : 0) | hd_ask | hd_tot | (hd_sw || hd_cur != hd_ask ? CLIPPER_HDMI_SW : 0) | hd_cur << CLIPPER_HDMI_CUR;
		}
		if (r == CLIPPER_CLK_KHZ0 && rev >= 2)
			return 75000;
		if (r == CLIPPER_CLK_KHZ1 && rev >= 2)
			return 105000;
		return 0;
	}
	void set_mhz(double m) override
	{
		mhz = m;
	}
	bool k15() const
	{
		return rev >= 3 && (caps & CLIPPER_CAPS_15K);
	}
	void sig()
	{
		if (hd_on)
			(hd_ask & CLIPPER_HDMI_15K ? n15 : n31)++;
	}
	void wr(u32 r, u32 v) override
	{
		c += 4;
		if (k15() && r == CLIPPER_VI_CTRL && v)
		{
			hd_on = true;
			sig();
		}
		if (r == CLIPPER_CTRL && (v & CLIPPER_CTRL_SOFT_RESET))
		{
			nsoft++;
			err = hang = zd = false;
			rptr = wptr = 0;
		}
		else if (r == CLIPPER_RING_WPTR)
		{
			wptr = v;
			if (arm && !--arm)
				err = true;
		}
		else if (r == CLIPPER_APER_DATA && queued())
			fault("an aperture write w/ commands queued");
		else if (r == CLIPPER_VI_XFB)
			(k15() && v & CLIPPER_VI_XFB_LOW ? vi_low : vi_xfb) = v;
		else if (r == CLIPPER_VI_SIZE)
			vi_size = v;
		else if (r == CLIPPER_VI_STRIDE)
			vi_stride = v;
		else if (r == CLIPPER_VI_CTRL)
			vi_ctrl = v;
		else if (r == CLIPPER_VI_BAND)
			vi_band = v;
		else if (r == CLIPPER_HDMI_MODE)
		{
			if (!nhdw++)
				hd_1st = v;
			if (rev < 3 || (caps & CLIPPER_CAPS_HDMI) != CLIPPER_CAPS_HDMI)
				fault("HDMI_MODE written on a board w/o it");
			u32 a = v & 1 ? v & (k15() ? 13 : 5) : 0;
			if (a != hd_ask)
			{
				hd_sw = 3;
				nhds++;
			}
			hd_ask = a;
			hd_tot = v & (k15() ? 0x7F00 : 0x7700);
			hd_on = !(v & CLIPPER_HDMI_OFF);
			if (k15())
				sig();
		}
		else if (r == CLIPPER_CLK && rev >= 2)
		{
			//the switch resets crl_core
			nclkw++;
			clk_ask = v & 1;
			clk_sw = 3;
			err = hang = zd = false;
			rptr = wptr = 0;
		}
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		if (pa >= CLIPPER_RING && pa < CLIPPER_RING + CLIPPER_RING_SZ)
		{
			//[rptr , wptr) is the core's
			for (u32 o = pa - CLIPPER_RING; o < pa - CLIPPER_RING + n; o += 4)
				if (((o - rptr) & (CLIPPER_RING_SZ - 1)) < ((wptr - rptr) & (CLIPPER_RING_SZ - 1)))
				{
					fault("a ring write over queued commands");
					break;
				}
		}
		else if (queued() && !(pa >= CLIPPER_BAND && pa < CLIPPER_BAND + CB_BAND_W * CB_BAND_H * 2))
			fault("a ddr3 write w/ commands queued");
		if (pa < whi && wlo < pa + n)
			nwatch++;
		memcpy(&m[pa - CLIPPER_DDR_BASE], s, n);
	}
	void mrd(u32 pa, void* d, u32 n) override
	{
		if (queued())
			fault("a ddr3 read w/ commands queued");
		memcpy(d, &m[pa - CLIPPER_DDR_BASE], n);
	}
	void wait(u32 n) override
	{
		c += n;
	}
	u64 clk() override
	{
		return c;
	}
	bool irq_wait(u32) override
	{
		return false;
	}
};

static fk_io* F;
static void* fk_open()
{
	return (clipper_io*)F;
}

//guest ram [pa , pa + n) in the window (as the backend : le hosts reversed below GUEST_TOP)
static u8* win(u32 pa, u32 n)
{
	F->settle();
	u32 a = HOST_BIG_ENDIAN ? CLIPPER_GBASE + pa : CLIPPER_GTOP - pa - n;
	return &F->m[a - CLIPPER_DDR_BASE];
}

static void watch(u32 pa, u32 n)
{
	u32 a = HOST_BIG_ENDIAN ? CLIPPER_GBASE + pa : CLIPPER_GTOP - pa - n;
	F->settle();
	F->wlo = a;
	F->whi = a + n;
	F->nwatch = 0;
}

//---------------------------------------------------------------- the driver : the ring's end
static int ring_run(fk_io& io)
{
	fails = 0;
	F = &io;
	clipper_drv d;
	clipper_drv_init(&d, &io, "fake");
	d.err_reset = true;
	clipper_start(&d);
	u32 seg[9] = { GV_CMD_HDR(GV_OP_SEGMENT, 0, 8), 0, 0, 0, 0, 0, 0, 1u << 31, 0 };
	u32 cpy[15] = { GV_CMD_HDR(GV_OP_COPY, 0, 14) };
	u32 mk[2] = { GV_CMD_HDR(GV_OP_MARK, 0, 1), 0 };
	//a ZDEAD SEGMENT that fits w/ 40 bytes left , its COPY wouldn't : a JUMP before both
	d.wp = d.rp = io.wptr = io.rptr = CLIPPER_RING_SZ - 40;
	clipper_ring_cmd(&d, seg, 9);
	clipper_ring_cmd(&d, cpy, 15);
	clipper_wait_idle(&d);
	CHECK_EQ(io.njump, 1);
	CHECK_EQ(io.nzd, 1);
	CHECK_EQ(io.ncopy, 1);
	CHECK_EQ(d.wp, 96);
	//the same w/o ZDEAD , 48 bytes left : the SEGMENT fits , the JUMP comes before the COPY
	seg[7] = 0;
	d.wp = d.rp = io.wptr = io.rptr = CLIPPER_RING_SZ - 48;
	clipper_ring_cmd(&d, seg, 9);
	clipper_ring_cmd(&d, cpy, 15);
	clipper_wait_idle(&d);
	CHECK_EQ(io.njump, 2);
	CHECK_EQ(io.nseg, 2);
	CHECK_EQ(d.wp, 60);
	//a word left : a NOP
	d.wp = d.rp = io.wptr = io.rptr = CLIPPER_RING_SZ - 4;
	clipper_ring_cmd(&d, mk, 2);
	clipper_wait_idle(&d);
	CHECK_EQ(io.nnop, 1);
	CHECK_EQ(io.njump, 2);
	CHECK_EQ(d.wp, 8);
	//an exact fit : nothing
	d.wp = d.rp = io.wptr = io.rptr = CLIPPER_RING_SZ - 8;
	clipper_ring_cmd(&d, mk, 2);
	clipper_wait_idle(&d);
	CHECK_EQ(io.nnop, 1);
	CHECK_EQ(d.wp, 0);
	//a full ring w/o waits : RPTR read for room , never over the queued bytes
	for (u32 i = 0; i < 4 * CLIPPER_RING_SZ / 60; i++)
		clipper_ring_cmd(&d, cpy, 15);
	clipper_wait_idle(&d);
	CHECK(io.njump + io.nnop >= 6);
	CHECK_EQ(io.ncopy, 2 + 4 * CLIPPER_RING_SZ / 60);
	CHECK_EQ(io.nfault, 0);
	CHECK(!d.stop);
	F = 0;
	return fails;
}
static int t_ring()
{
	fk_io io;
	return ring_run(io);
}
UNIT_TEST(clipper_drv_ring, t_ring);

//the board's writes as they may arrive , at their latest (clipper_hw.cpp) : memory's wait in the store buffers till a strongly
//ordered access (wr , rd) , wr_post's are on their way till the next wr , some of them land w/ any call , in order ; a rd
//doesn't wait for them . weak : the doorbell posted too (the mistake)
struct late_io : fk_io
{
	struct ent
	{
		u32 a;
		std::vector<u8> b;
	};
	std::vector<ent> mem;
	std::vector<std::pair<u32, u32>> reg;
	bool weak = false;
	u32 rnd = 1, n_late = 0, n_post = 0;
	void drain()
	{
		for (const ent& e : mem)
			fk_io::mwr(e.a, e.b.data(), (u32)e.b.size());
		mem.clear();
	}
	void settle() override
	{
		drain();
	}
	void land(bool all)
	{
		rnd = rnd * 1664525 + 1013904223;
		size_t n = all ? reg.size() : (rnd >> 16) % (reg.size() + 1);
		for (size_t i = 0; i < n; i++)
			fk_io::wr(reg[i].first, reg[i].second);
		reg.erase(reg.begin(), reg.begin() + n);
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		mem.push_back({ pa, std::vector<u8>((const u8*)s, (const u8*)s + n) });
		land(false);
	}
	void mrd(u32 pa, void* d, u32 n) override
	{
		drain();
		fk_io::mrd(pa, d, n);
	}
	u32 rd(u32 r) override
	{
		if (!weak)
			drain();
		land(false);
		n_late += !reg.empty();
		return fk_io::rd(r);
	}
	void wr(u32 r, u32 v) override
	{
		if (weak && r == CLIPPER_RING_WPTR)
		{
			fk_io::wr(r, v);
			return;
		}
		drain();
		land(true);
		fk_io::wr(r, v);
	}
	void wr_post(u32 r, u32 v) override
	{
		n_post++;
		reg.push_back({ r, v });
		land(false);
	}
};

static int t_ring_late()
{
	late_io io, bad;
	int f = ring_run(io);
	//the doorbell before the ring's words : seen here
	u32 mk[2] = { GV_CMD_HDR(GV_OP_MARK, 0, 1), 0 };
	F = &bad;
	clipper_drv d;
	clipper_drv_init(&d, &bad, "fake");
	clipper_start(&d);
	bad.weak = true;
	memset(&bad.m[0], 0xFF, 64);
	clipper_ring_cmd(&d, mk, 2);
	bad.rd(CLIPPER_STATUS);
	f += bad.nfault == 0;
	F = 0;
	return f;
}
UNIT_TEST(clipper_drv_ring_late, t_ring_late);

//---------------------------------------------------------------- the backend
#define TEX 0x00700000//rgb565 16x16
#define CPY 0x00740000//efb copy to rgba8 32x32 , 4096 bytes
#define CPY2 0x00750000
#define XFB 0x00780000
#define CPYN 0x00800000//copies to 100 places

static gx_snap S;
static u32 seqc = 0x70000000;

static void bp(u32 r, u32 v)
{
	S.bp[r] = v & 0xFFFFFF;
	S.seq = ++seqc;
}

static void op(u32 r, u32 v)
{
	bp(r, v);
	gx_be_clipper.op(&S, r);
}

static gx_svtx V(f64 x, f64 y, f32 s, f32 t, f32 z)
{
	gx_svtx v;
	memset(&v, 0, sizeof(v));
	v.x = (s32)floor((x + 342) * 12 + 0.5);
	v.y = (s32)floor((y + 342) * 12 + 0.5);
	v.z = z;
	v.w = 1;
	for (u32 c = 0; c < 4; c++)
		v.clr[0][c] = (f32)(40 + 50 * c);
	v.tex[0][0] = s;
	v.tex[0][1] = t;
	v.tex[0][2] = 1;
	return v;
}

static void rect(f64 x0, f64 y0, f64 x1, f64 y1, f32 z)
{
	gx_tri t[2];
	t[0].v[0] = V(x0, y0, 0, 0, z);
	t[0].v[1] = V(x1, y0, 1, 0, z);
	t[0].v[2] = V(x1, y1, 1, 1, z);
	t[1].v[0] = V(x0, y0, 0, 0, z);
	t[1].v[1] = V(x1, y1, 1, 1, z);
	t[1].v[2] = V(x0, y1, 0, 1, z);
	t[0].flags = t[1].flags = 0;
	gx_be_clipper.draw(&S, t, 2);
}

static void map(u32 fmt, u32 w, u32 h, u32 pa)
{
	bp(BP_TX(BP_TX_MODE0, 0), 0x10);
	bp(BP_TX(BP_TX_IMAGE0, 0), (w - 1) | (h - 1) << 10 | fmt << 20);
	bp(BP_TX(BP_TX_IMAGE1, 0), 0);
	bp(BP_TX(BP_TX_IMAGE2, 0), 0);
	bp(BP_TX(BP_TX_IMAGE3, 0), pa >> 5);
	bp(BP_TC_SCALE, w - 1);
	bp(BP_TC_SCALE + 1, h - 1);
}

static void st_default()
{
	memset(&S, 0, sizeof(S));
	bp(BP_GENMODE, 1 | 1 << 4);
	bp(BP_SCISSOR_TL, 342 | 342 << 12);
	bp(BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12);
	bp(BP_SCISSOR_OFS, 171 | 171 << 10);
	bp(BP_BLEND, 0x18);
	bp(BP_FIELD_MASK, 3);
	bp(BP_ZMODE, 1 | 3 << 1 | 1 << 4);
	bp(BP_PE_CTRL, 1 << 6);
	bp(BP_TEV_ORDER, 0 | 0 << 3 | 1 << 6 | 0 << 7);
	bp(BP_TEV_COLOR, 15 | 8 << 4 | 10 << 8 | 15 << 12 | 1 << 19);
	bp(BP_TEV_ALPHA, 7 << 4 | 7 << 7 | 7 << 10 | 4 << 13 | 1 << 19);
	bp(BP_ALPHA_TEST, 7 << 16 | 7 << 19);
	bp(BP_COPY_FILTER0, 21 << 12 | 22 << 18);
	bp(BP_COPY_FILTER1, 21);
	map(TF_RGB565, 16, 16, TEX);
}

//an xfb copy + clear w/ z always / update : ZDEAD
static void xfb_clear(u32 h)
{
	bp(BP_COPY_SRC, 0);
	bp(BP_COPY_SIZE, 63 | (h - 1) << 10);
	bp(BP_COPY_DST, XFB >> 5);
	bp(BP_COPY_STRIDE, 1280 >> 5);
	bp(BP_CLEAR_AR, 0xFF00);
	bp(BP_CLEAR_GB, 0x0080);
	bp(BP_CLEAR_Z, 0xFFFFFF);
	u32 zm = S.bp[BP_ZMODE];
	bp(BP_ZMODE, zm | 7 << 1);
	op(BP_COPY, 1 << 14 | 1 << 11);
	bp(BP_ZMODE, zm);
}

//a texture copy , rgba8 32x32 at dst (bit 3 : r for y , the same blocks)
static void tex_copy(u32 dst, u32 b3 = 0)
{
	bp(BP_COPY_SRC, 40 | 40 << 10);
	bp(BP_COPY_SIZE, 31 | 31 << 10);
	bp(BP_COPY_DST, dst >> 5);
	bp(BP_COPY_STRIDE, (8 * 64) >> 5);
	op(BP_COPY, 6 << 4 | b3 << 3);
}

static void pattern(u32 pa, u32 n, u32 seed)
{
	u8* w = win(pa, n);
	for (u32 i = 0; i < n; i++)
		w[i] = (u8)(seed + i * 7);
}

static bool same(u32 pa, u32 n)
{
	return !memcmp(gptr(pa, n), win(pa, n), n);
}

static bool open_fake()
{
	gc_cfg.clipper_io = "sim";
	gx_clipper_sim_open = fk_open;
	return gx_be_clipper.init();
}

static int t_fake_v(u32 ver, bool late)
{
	const char* io0 = gc_cfg.clipper_io;
	bool fl0 = gx_be_failed;
	fk_io* io = late ? new late_io : new fk_io;
	F = io;
	io->ver = ver;
	bool ok = open_fake();
	CHECK(ok);
	//the xf writes what the core's version takes
	CHECK((gx_be_clipper.pbegin != 0) == (ver == GV_VERSION_RECORDS));
	CHECK((gx_be_clipper.cbegin != 0) == (ver != GV_VERSION_RECORDS));
	if (!ok)
	{
		gx_be_clipper.term();
		gc_cfg.clipper_io = io0;
		gx_clipper_sim_open = 0;
		delete io;
		return fails;
	}
	gx_be_failed = false;
	for (u32 i = 0; i < 512; i += 4)
		g_w32(TEX + i, i * 0x01010101u ^ 0x5A5A5A5A);
	st_default();

	//ordering : segments , ZDEAD copies , texture copies and uploads w/ commands queued , a few ring wraps
	u32 ncp = 0;
	for (u32 i = 0; i < 6000; i++)
	{
		rect(10 + (i & 63), 10, 200, 150, 0.5f * 0xFFFFFF);
		if (i % 5 == 0)
		{
			//a texture the core hasn't got : uploaded w/ the segment and copy queued
			g_w32(TEX + (i & 0x1E0), i);
			op(BP_TEX_INVAL, 0);
		}
		xfb_clear(16);
		ncp++;
		if (i % 97 == 0)
		{
			tex_copy(CPY);
			ncp++;
		}
		if (i % 50 == 49)
			gx_be_clipper.sync();
	}
	gx_be_clipper.sync();
	CHECK_EQ(io->nfault, 0);
	CHECK_EQ(io->ncopy, ncp);
	CHECK(io->nzd >= 4000);
	CHECK(io->njump + io->nnop >= 2);
	CHECK(io->nbusy > 1000);
	CHECK(!gx_be_failed);

	//an epoch a sync : the same state , a texture line changed w/o TEX_INVAL , uploaded after the sync
	st_default();
	rect(10, 10, 100, 100, 0.5f * 0xFFFFFF);
	gx_be_clipper.sync();
	g_w32(TEX + 128, 0x13572468);
	watch(TEX, 512);
	rect(10, 10, 100, 100, 0.5f * 0xFFFFFF);
	io->settle();
	CHECK_EQ(io->nwatch, 1);
	CHECK(same(TEX + 128, 32));
	gx_be_clipper.sync();

	//owned : a copy's destination the core wrote , the cpu's write in it not uploaded when sampled , the core's bytes
	//read back at sync
	tex_copy(CPY);
	pattern(CPY, 4096, 0x31);
	g_w32(CPY + 64, 0xCAFEBABE);
	watch(CPY, 4096);
	st_default();
	map(TF_RGBA8, 32, 32, CPY);
	rect(400, 300, 600, 500, 0.05f * 0xFFFFFF);
	io->settle();
	CHECK_EQ(io->nwatch, 0);
	gx_be_clipper.sync();
	CHECK(same(CPY, 4096));

	//a screenshot's rows (shot.h) : what the core copied , not read back , from the window , the rest from gmem ; no wait for
	//the core , the lines still owned after
	{
		u8 d[256];
		pattern(CPY, 4096, 0x31);
		for (u32 a = CPY - 64; a < CPY + 4096 + 64; a += 4)
			g_w32(a, 0x01020304);
		CHECK(shot_row_hook && shot_lock_hook);
		CHECK(shot_lock_hook(true));
		CHECK(!shot_row_hook(d, CPY - 64, 64));
		shot_lock_hook(false);
		CHECK(!same(CPY, 4096));
		tex_copy(CPY);
		pattern(CPY, 4096, 0x31);
		CHECK(shot_lock_hook(true));
		u32 nb = io->nbusy, nf = io->nfault, ow = gx_clipper_owned();
		CHECK(shot_row_hook(d, CPY + 128, 256) && !memcmp(d, win(CPY + 128, 256), 256));
		CHECK(shot_row_hook(d, CPY - 32, 64) && !memcmp(d + (HOST_BIG_ENDIAN ? 32 : 0), win(CPY, 32), 32) && !memcmp(d + (HOST_BIG_ENDIAN ? 0 : 32), gptr(CPY - 32, 32), 32));
		CHECK(!shot_row_hook(d, CPY + 4096, 64));
		CHECK_EQ(io->nbusy, nb);
		CHECK_EQ(gx_clipper_owned(), ow);
		//(this fake calls a read w/ commands queued a fault)
		io->nfault = nf;
		//the gx thread's readback doesn't come between two rows
		u32 done = 0;
		std::thread gx([&] { gx_be_clipper.sync(); __atomic_store_n(&done, 1, __ATOMIC_RELEASE); });
		plat_sleep_ms(30);
		CHECK(!__atomic_load_n(&done, __ATOMIC_ACQUIRE));
		CHECK_EQ(gx_clipper_owned(), ow);
		CHECK(shot_row_hook(d, CPY + 128, 256));
		shot_lock_hook(false);
		gx.join();
		io->nfault = nf;
		CHECK(same(CPY, 4096));
		CHECK(shot_lock_hook(true) && !shot_row_hook(d, CPY + 128, 256));
		shot_lock_hook(false);
	}

	//no sync (a game w/o DRAW_DONE or tokens) : the same xfb copy each frame is one owned entry ; past OW_MAX
	//destinations the copies are read back w/o a sync
	for (u32 i = 0; i < 500; i++)
		xfb_clear(16);
	CHECK_EQ(gx_clipper_owned(), 1u);
	tex_copy(CPY);
	pattern(CPY, 4096, 0x5C);
	CHECK(!same(CPY, 4096));
	for (u32 i = 0; i < 100; i++)
		tex_copy(CPYN + i * 4096);
	CHECK(gx_clipper_owned() < 64);
	CHECK(same(CPY, 4096));
	gx_be_clipper.sync();
	CHECK_EQ(gx_clipper_owned(), 0u);

	//BP_COPY bit 3 doesn't change the blocks (copy_tex) : read back the same
	tex_copy(CPY, 1);
	pattern(CPY, 4096, 0x45);
	gx_be_clipper.sync();
	CHECK(same(CPY, 4096));

	//the board VI : an xfb 6 bytes in (XOF 3) starts at the line , 3 pixels wider
	io->board = true;
	vo_field f;
	memset(&f, 0, sizeof(f));
	f.xfb = XFB + 6;
	f.stride = 1280;
	f.width = 634;
	f.height = 240;
	CHECK(vo_post_hook != 0);
	if (vo_post_hook)
		vo_post_hook(&f);
	CHECK_EQ(io->vi_xfb, XFB);
	CHECK_EQ(io->vi_size, 638 | 240 << 16);
	CHECK_EQ(io->vi_ctrl, 3u);
	//line double only up to 270 lines (1080p shows 540) : a 288 line pal field at 2x
	f.xfb = XFB;
	f.height = 288;
	vo_post_hook(&f);
	CHECK_EQ(io->vi_size, 634 | 288 << 16);
	CHECK_EQ(io->vi_ctrl, 1u);
	f.height = 270;
	vo_post_hook(&f);
	CHECK_EQ(io->vi_ctrl, 3u);
	io->board = false;

	//errors : each one SOFT_RESET , the core out of ERROR after the sync ; a hang the same
	for (u32 k = 0; k < 3; k++)
	{
		u32 s0 = io->nsoft;
		io->arm = 1;
		rect(10, 10, 100, 100, 0.5f * 0xFFFFFF);
		gx_be_clipper.sync();
		CHECK_EQ(io->nsoft, s0 + 1);
		CHECK(!io->err);
		CHECK(gx_be_failed);
	}
	{
		u32 s0 = io->nsoft;
		io->hang = true;
		rect(10, 10, 100, 100, 0.5f * 0xFFFFFF);
		gx_be_clipper.sync();
		CHECK_EQ(io->nsoft, s0 + 1);
		CHECK(!io->hang);
	}
	//still working : a copy read back
	tex_copy(CPY);
	pattern(CPY, 4096, 0x77);
	gx_be_clipper.sync();
	CHECK(same(CPY, 4096));

	//term reads the copies back
	tex_copy(CPY2);
	pattern(CPY2, 4096, 0x99);
	gx_be_clipper.term();
	CHECK(same(CPY2, 4096));
	CHECK_EQ(io->nfault, 0);

	gc_cfg.clipper_io = io0;
	gx_clipper_sim_open = 0;
	gx_be_failed = fl0;
	F = 0;
	delete io;
	return fails;
}

//the prims a core takes : its VERSION , what it does w/ a list record when it says 2 , --clipper-strips
static void t_kind()
{
	const struct
	{
		u32 ver, e, d;
		bool on;
		u32 kind;
		const char* why;//in what it says
	} t[] = {
		{ 1, 4, 0, false, GV_VERSION_RECORDS, 0 },
		{ 2, 4, 0, false, GV_VERSION_COMPACT, 0 },
		{ 3, 4, 0, false, GV_VERSION_RECS, 0 },
		{ 3, 4, 0, true, GV_VERSION_RECS, 0 },
		//the first trials
		{ 2, GV_ERR_TILE, 0, true, GV_VERSION_RECS, 0 },
		{ 2, GV_ERR_TILE, 0, false, GV_VERSION_RECS, 0 },
		//the option on another core
		{ 1, 4, 0, true, 0, "leave the option out" },
		{ 2, 4, 0, true, 0, "leave the option out" },
		//what no core does
		{ 2, GV_ERR_TILE, 5, true, 0, "error 0x09" },
		{ 2, 0, 0, false, 0, "error 0x00" },
		{ 2, 3, 0, false, 0, "error 0x03" },
		{ 2, ~0u, 0, false, 0, "hangs" },
		{ 2, ~0u, 0, true, 0, "hangs" },
		{ 0, 4, 0, false, 0, "VERSION is 0" },
		{ 4, 4, 0, true, 0, "VERSION is 4" },
	};
	for (const auto& x : t)
	{
		std::unique_ptr<fk_io> io(new fk_io);
		F = io.get();
		io->ver = x.ver, io->pr_e = x.e, io->pr_d = x.d;
		clipper_drv d;
		clipper_drv_init(&d, F, "fake");
		d.err_reset = true;
		char why[256] = "";
		CHECK_EQ(clipper_kind(&d, x.on, why, sizeof(why)), x.kind);
		CHECK(x.why ? strstr(why, x.why) != 0 : !*why);
		CHECK_EQ(io->npr, x.ver == 2 ? 1u : 0u);
		//nothing of it stays
		CHECK(!d.nmis && !d.stop && !d.pend && !d.wp && !d.rp && d.err_reset && !d.quiet);
		CHECK(!io->err && !io->hang && !io->rptr && !io->wptr && !io->nfault);
		F = 0;
	}
	//a core a killed run left stuck : not called an unknown one
	std::unique_ptr<fk_io> io(new fk_io);
	F = io.get();
	io->ver = 2;
	io->stuck = true;
	clipper_drv d;
	clipper_drv_init(&d, F, "fake");
	char why[256] = "";
	CHECK_EQ(clipper_kind(&d, false, why, sizeof(why)), 0u);
	CHECK(strstr(why, "SOFT_RESET never finished") && !io->npr);
	F = 0;
}

//each kind of core , from its VERSION ; another VERSION : the backend doesn't start
static int t_fake()
{
	fails = 0;
	t_kind();
	for (bool late : { false, true })
	{
		t_fake_v(GV_VERSION_RECORDS, late);
		t_fake_v(GV_VERSION_COMPACT, late);
	}
	const char* io0 = gc_cfg.clipper_io;
	//(12 : one that says 2 and ends a list record w/ an error no core has)
	for (u32 v : { 0u, 4u, 12u })
	{
		F = new fk_io;
		F->ver = v % 10;
		F->pr_e = v == 12 ? 3 : 4;
		CHECK(!open_fake());
		gx_be_clipper.term();
		delete F;
		F = 0;
	}
	gc_cfg.clipper_io = io0;
	gx_clipper_sim_open = 0;
	return fails;
}
UNIT_TEST(gx_clipper_fake, t_fake);

//---------------------------------------------------------------- async (--fpga-irq async) : the gx thread , the backend and
//the interrupt on a core that runs its commands when it's told to (held) or one a look (slow) . window mode . the test's
//thread is the cpu's
struct as_io : fk_io
{
	std::recursive_mutex mx;
	clipper_irq_sw iq;
	u8* lo = 0;
	std::vector<u8> uc, pr;
	u32 ist = 0, done = 0x7FFFFFF0;//(the fences go on from there and wrap to negative)
	bool held = false, noirq = false;
	u32 nfence = 0, nfirq = 0, nover = 0;
	typedef std::lock_guard<std::recursive_mutex> lk;
	void fence(u32 v, bool irq) override
	{
		done = v;
		nfence++;
		nfirq += irq;
		ist |= irq;
	}
	//n commands
	void go(u32 n)
	{
		lk g(mx);
		u32 b = burst;
		burst = n;
		run();
		burst = b;
		iq.run(this);
	}
	//up to the next fence (it too)
	void next()
	{
		lk g(mx);
		for (u32 f = nfence; f == nfence && queued();)
			go(1);
	}
	//the SEGMENTs that wait , w/ word i of theirs in [a , a + n)
	u32 segs(u32 i, u32 a, u32 n)
	{
		u32 k = 0;
		for (u32 p = rptr; p != wptr;)
		{
			u32 h = w32(p), op = h >> 24;
			if (op == GV_OP_SEGMENT)
				k += w32(p + 4 * i) - a < n;
			p = op == GV_OP_JUMP ? 0 : (p + 4 * (1 + (h & 0xFFFF))) & (CLIPPER_RING_SZ - 1);
		}
		return k;
	}
	u32 irq_up() override
	{
		return ist ? 1u << CLIPPER_IRQ_GX : 0;
	}
	u32 rd(u32 r) override
	{
		lk g(mx);
		u32 v;
		if (r == CLIPPER_IRQ_STATUS)
			return ist;
		if (held && (r == CLIPPER_STATUS || r == CLIPPER_RING_RPTR))
			v = r == CLIPPER_RING_RPTR ? rptr : err        ? CLIPPER_ST_ERROR
			                                    : queued() ? CLIPPER_ST_BUSY
			                                               : CLIPPER_ST_IDLE;
		else
			v = fk_io::rd(r);
		if (r == CLIPPER_FENCE_DONE)
			v = done;
		iq.run(this);
		return v;
	}
	void wr(u32 r, u32 v) override
	{
		lk g(mx);
		if (r == CLIPPER_IRQ_STATUS)
			ist &= ~v;
		fk_io::wr(r, v);
		if (err)
			ist |= 2;
		iq.run(this);
	}
	void mwr(u32 pa, const void* s, u32 n) override
	{
		lk g(mx);
		if (pa >= GV_STATE_BASE(0) && pa < GV_PRIM_BASE(0) + 2 * GV_PRIM_SIZE)
		{
			//an arena a queued segment still reads
			if (segs(3, pa, n) || segs(5, pa, n) || segs(1, pa, n))
				fault("an arena write under a queued segment");
			nover += queued();
			memcpy(&m[pa - CLIPPER_DDR_BASE], s, n);
			return;
		}
		bool h = pa >= CLIPPER_RING && pa < CLIPPER_RING + CLIPPER_RING_SZ;
		if (h)
			fk_io::mwr(pa, s, n);
	}
	//(the prims go there from now on)
	void* map(u32 pa, u32 n) override
	{
		lk g(mx);
		if (segs(1, pa, n))
			fault("the prim arena of a queued segment opened");
		pr.resize(2 * GV_PRIM_SIZE + 32);
		//(line aligned , as the board's mapping)
		return (u8*)(((uintptr_t)pr.data() + 31) & ~(uintptr_t)31) + (pa - GV_PRIM_BASE(0));
	}
	u8* gram(u8* l, u32, u32 n, char*, u32) override
	{
		lo = l;
		uc.assign(l, l + n);
		return uc.data();
	}
	bool cm(const mem_wc_range* r, u32 n) override
	{
		lk g(mx);
		for (u32 i = 0; i < n; i++)
		{
			u64 a = r[i].va - (uintptr_t)lo;
			if (r[i].op == MEM_WC_INV)
				memcpy(lo + a, &uc[a], r[i].len);
			else
				memcpy(&uc[a], lo + a, r[i].len);
		}
		return true;
	}
	u64 clk() override
	{
		lk g(mx);
		return c += hang ? 1000000 : 1;
	}
	void wait(u32 n) override
	{
		lk g(mx);
		c += n;
	}
	bool irq_on(u32 n, int sig, char* why, u32 nwhy) override
	{
		lk g(mx);
		snprintf(why, nwhy, "no module");
		return !noirq && iq.on(n, sig);
	}
	void irq_off(u32 n) override
	{
		lk g(mx);
		iq.off(n);
	}
	bool irq_arm(u32 n) override
	{
		lk g(mx);
		return iq.arm(n);
	}
	bool irq_stat(u32 n, mem_wc_irq_stat* s) override
	{
		lk g(mx);
		return iq.stat(n, s);
	}
};

#define PI_SR() ReadMem32(0xCC003000)
#define PE_TOK() ReadMem16(0xCC00100E)
#define PE_IS(v) WriteMem16(0xCC00100A, v)
#define FIN PI_INT_PE_FINISH
#define TKI PI_INT_PE_TOKEN

//the core goes on in ms
struct as_later
{
	std::thread t;
	as_later(as_io* io, u32 ms) : t([=] {
		                              plat_sleep_ms(ms);
		                              as_io::lk g(io->mx);
		                              io->held = false;
		                              io->go(1000000);
	                              })
	{
	}
	~as_later()
	{
		t.join();
	}
};

static bool as_open(as_io* io)
{
	F = io;
	gc_cfg.fpga_irq = gc_cfg.gx_relaxed = true;
	gx_stop();
	gx_be = &gx_be_clipper;
	if (!open_fake())
		return false;
	gxt_mode(false);
	PE_IS(PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN);
	return true;
}

static void as_close()
{
	gx_stop();
	gx_be_clipper.term();
	CHECK_EQ(F->nfault, 0);
	F = 0;
}

static void as_order()
{
	as_io io;
	CHECK(as_open(&io) && gx_async());
	CHECK(!gx_idle_wait());
	//held : no read waits for it , or says what isn't through
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_TOKEN, 0x11);
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_TOKEN, 0x22);
	gxt_bp(BP_TOKEN_INT, 0x22);
	gxt_flush();
	CHECK_EQ(PE_TOK(), 0);
	CHECK(!(PI_SR() & (FIN | TKI)));
	CHECK_EQ(gxt_cp_sr() & (CP_SR_CMD_IDLE | CP_SR_RD_IDLE), CP_SR_RD_IDLE);
	//a fence at a time , in order
	io.next();
	CHECK_EQ(PE_TOK(), 0x11);
	CHECK(!(PI_SR() & (FIN | TKI)));
	io.next();
	CHECK_EQ(PI_SR() & (FIN | TKI), FIN);
	CHECK_EQ(PE_TOK(), 0x11);
	CHECK(!(gxt_cp_sr() & CP_SR_CMD_IDLE));
	io.next();
	//(the token's fence and the interrupt's)
	io.next();
	CHECK_EQ(PI_SR() & (FIN | TKI), FIN | TKI);
	CHECK_EQ(PE_TOK(), 0x22);
	CHECK(gxt_cp_sr() & CP_SR_CMD_IDLE);
	PE_IS(PE_ISR_TOKEN | PE_ISR_FINISH | 3);
	CHECK(!(PI_SR() & (FIN | TKI)));

	//a finish that retires between the handler's look and its ack isn't acked w/ the first
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	io.next();
	CHECK(PI_SR() & FIN);
	io.next();
	PE_IS(PE_ISR_FINISH | 3);
	CHECK(PI_SR() & FIN);
	PE_IS(PE_ISR_FINISH | 3);
	CHECK(!(PI_SR() & FIN));

	//nothing in between : the same fence , one that has retired too
	u32 n = io.nfence;
	for (u32 i = 0; i < 10; i++)
		gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	CHECK_EQ(io.nfence, n);
	CHECK(PI_SR() & FIN);
	PE_IS(PE_ISR_FINISH | 3);
	as_close();
}

static void as_idle()
{
	as_io io;
	gx_fence_stat s0;
	CHECK(as_open(&io));
	gc_ctx()->msr |= MSR_EE;
	//the guest idles : the time stands still until the finish is there , then it may go on
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	u64 t = sched_now();
	s0 = gx_fst;
	{
		as_later l(&io, 20);
		CHECK(gx_idle_wait());
	}
	CHECK_EQ(sched_now(), t);
	CHECK(gx_fst.waits == s0.waits + 1 && gx_fst.us - s0.us > 10000);
	CHECK(gc_ctx()->pi.intsr & FIN);
	PE_IS(PE_ISR_FINISH | 3);
	CHECK(!gx_idle_wait());

	//work w/o a fence behind it (a copy , no draw done) : one goes in , the wait is for all of it
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_flush();
	{
		as_later l(&io, 20);
		CHECK(!gx_idle_wait());
		CHECK_EQ(io.rptr, io.wptr);
	}
	//a token the guest gets no interrupt for : it looks again
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_TOKEN, 0x77);
	gxt_flush();
	{
		as_later l(&io, 5);
		CHECK(gx_idle_wait());
	}
	CHECK_EQ(gc_ctx()->pe.token, 0x77);
	CHECK(!gx_idle_wait());

	//an interrupt that got lost (the line masked) : the wait ends , and a busy guest sees it 1 ms later at the latest
	io.iq.l[0].armed = false;
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	{
		as_later l(&io, 5);
		CHECK(gx_idle_wait());
	}
	PE_IS(PE_ISR_FINISH | 3);
	//(one that came late : not lost)
	fpga_irq_raise(FPGA_IRQ_GX);
	PI_SR();
	CHECK(!gx_irq_lost);
	io.iq.l[0].armed = false;
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	io.next();
	CHECK(!(PI_SR() & FIN));
	sched_cyc += 486000;
	CHECK(PI_SR() & FIN);
	PE_IS(PE_ISR_FINISH | 3);
	//it never came : polled from then on , a timeslice late
	plat_sleep_ms(10);
	PI_SR();
	CHECK(gx_irq_lost);
	for (u32 i = 0; i < 3; i++)
	{
		io.iq.l[0].armed = false;
		io.held = true;
		gxt_bp(BP_TEX_INVAL, 0);
		gxt_bp(BP_DRAW_DONE, 2);
		gxt_flush();
		io.next();
		sched_cyc += 16384;
		CHECK(PI_SR() & FIN);
		PE_IS(PE_ISR_FINISH | 3);
	}
	//(once : those came since the guest last idled)
	CHECK(gx_idle_wait() && !gx_idle_wait());
	io.held = true;
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	{
		as_later l(&io, 5);
		CHECK(gx_idle_wait());
	}
	CHECK(gc_ctx()->pi.intsr & FIN);
	gx_irq_lost = false;
	as_close();
}

//a hang w/o an error and a guest that waits in a loop of its own (no idle skip , the interpreter) : only the looks are left
static void as_hang()
{
	bool fl0 = gx_be_failed;
	as_io io;
	CHECK(as_open(&io));
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_flush();
	{
		as_io::lk g(io.mx);
		io.hang = true;
	}
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	for (u32 i = 0; i < 20000 && !(gc_ctx()->pi.intsr & FIN); i++)
	{
		sched_cyc += 16384;
		gx_poll_irq();
	}
	CHECK(gc_ctx()->pi.intsr & FIN);
	CHECK(gx_be_failed && !io.hang);
	gx_irq_lost = false;
	as_close();
	gx_be_failed = fl0;
}

static void as_many()
{
	as_io io;
	CHECK(as_open(&io));
	//more than the queue holds , the cpu only sends : the gx thread waits by itself ; few of them interrupt
	io.held = true;
	u32 n0 = io.nfirq;
	{
		as_later l(&io, 20);
		for (u32 i = 1; i <= 300; i++)
		{
			gxt_bp(BP_TEX_INVAL, 0);
			gxt_bp(BP_TOKEN, i);
			gxt_bp(BP_DRAW_DONE, 2);
		}
		gxt_flush();
	}
	io.go(1000000);
	while (gx_idle_wait())
		;
	CHECK_EQ(PE_TOK(), 300);
	CHECK(PI_SR() & FIN);
	CHECK(io.nfirq > n0 && io.nfirq - n0 < 300);
	//held all the time : FQ_IRQS (4)
	gc_reset(0x80003100);
	gxt_mode(false);
	io.held = true;
	n0 = gx_fst.nirq;
	for (u32 i = 0; i < 20; i++)
	{
		gxt_bp(BP_TEX_INVAL, 0);
		gxt_bp(BP_DRAW_DONE, 2);
	}
	gxt_flush();
	CHECK_EQ(gx_fst.nirq - n0, 4);
	//the pi's fifo reset : all of it waited for , none comes later
	{
		as_later l(&io, 10);
		WriteMem32(0xCC003018, 1);
	}
	CHECK_EQ(io.rptr, io.wptr);
	PE_IS(3);
	sched_cyc += 1000000;
	//(once : the dropped ones came since the guest last idled)
	gx_idle_wait();
	CHECK(!gx_idle_wait() && !(PI_SR() & (FIN | TKI)));
	as_close();
}

//the core stops : the idle guest's wait ends , all the draw dones come , and it goes on
static void as_stop()
{
	bool fl0 = gx_be_failed;
	as_io io;
	CHECK(as_open(&io));
	for (u32 k = 0; k < 2; k++)
	{
		u32 s0 = io.nsoft;
		gx_be_failed = false;
		PE_IS(PE_ISR_FINISH | 3);
		{
			as_io::lk g(io.mx);
			io.hang = k != 0;
			io.arm = k ? 0 : 1;
		}
		gxt_bp(BP_TEX_INVAL, 0);
		gxt_bp(BP_DRAW_DONE, 2);
		gxt_flush();
		CHECK(gx_idle_wait());
		CHECK(PI_SR() & FIN);
		CHECK_EQ(io.nsoft, s0 + 1);
		CHECK(gx_be_failed && !io.err && !io.hang);
		while (gx_idle_wait())
			;
	}
	PE_IS(PE_ISR_FINISH | 3);
	gxt_bp(BP_TEX_INVAL, 0);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	CHECK(gx_idle_wait() && (PI_SR() & FIN));
	as_close();
	gx_be_failed = fl0;
}

//the arenas : a core that is behind never has the one it reads written over , and the arm works ahead of it
static void as_arena(u32 ver)
{
	as_io io;
	io.ver = ver;
	CHECK(as_open(&io));
	io.burst = 1;
	st_default();
	for (u32 i = 0; i < 4000; i++)
	{
		rect(10 + (i & 63), 10, 200, 150, 0.5f * 0xFFFFFF);
		xfb_clear(16);
		if (i % 7 == 0)
			tex_copy(CPY);
		if (i % 50 == 49)
			gx_be_clipper.fence(i & 1);
	}
	gx_be_clipper.fence_wait(gx_be_clipper.fence(true));
	CHECK_EQ(gx_be_clipper.fence_done(), io.done);
	CHECK(io.nseg >= 4000 && io.nzd >= 4000 && io.nover > 1000);
	CHECK(!gx_be_failed);
	as_close();
}

static int t_async()
{
	fails = 0;
	gc_config c0 = gc_cfg;
	gx_backend* be = gx_be;
	u32 m0 = gc_ctx()->msr;
	gc_cfg.clipper_mem = "window";
	as_order();
	as_hang();
	as_idle();
	as_many();
	as_stop();
	as_arena(GV_VERSION_RECORDS);
	as_arena(GV_VERSION_COMPACT);
	//no interrupts , or the mirror : as sync , the same commands
	for (u32 k = 0; k < 2; k++)
	{
		as_io io;
		io.noirq = k == 0;
		gc_cfg.clipper_mem = k ? "mirror" : "window";
		CHECK(as_open(&io) && !gx_async() && !gx_idle_wait());
		gc_cfg.pe_finish_delay = 0;
		gxt_bp(BP_TOKEN, 0x33);
		gxt_bp(BP_DRAW_DONE, 2);
		gxt_flush();
		CHECK(PE_TOK() == 0x33 && (PI_SR() & FIN));
		as_close();
	}
	gc_cfg = c0;
	gx_clipper_sim_open = 0;
	gx_be = be;
	gc_reset(0x80003100);
	gc_ctx()->msr = m0;
	return fails;
}
UNIT_TEST(gx_clipper_async, t_async);

//480i from two xfbs past 16 MB , flipped every frame , TFBL as addr>>5 w/ poff , BFBL w/o it : every field's VI_XFB and
//the window's bytes there are the field's lines of its xfb , top and bottom . m 0 : --deinterlace off ; 1 : auto , each
//time the whole frame ; 2 : --scanlines fields , the field w/ its place in VI_XFB's low bits ; 3 : asked from an older
//bitstream , as 1 ; 4 : as 3 w/ --deinterlace off , as 0
static void t_vi_m(u32 m, bool late)
{
	gc_config c0 = gc_cfg;
	gc_cfg.scan_fields = m >= 2;
	gc_cfg.no_weave = m == 0 || m == 4;
	fk_io* io = late ? new late_io : new fk_io;
	F = io;
	io->board = true;
	io->rev = 3;
	io->caps = m >= 3 ? CLIPPER_CAPS_DSP : CLIPPER_CAPS_FIELDS;
	bool ok = open_fake();
	CHECK(ok);
	if (ok)
	{
		static const u32 xfb[2] = { 0x01470000, 0x01510000 };
#define VIR(o) (0xCC002000 + (o))
		gc_reset(0x80003100);
		for (u32 b = 0; b < 2; b++)
			for (u32 y = 0; y < 480; y++)
				memset(gptr(xfb[b] + y * 1280, 1280), 1 + b * 2 + (y & 1), 1280);
		WriteMem16(VIR(VI_DCR), VI_DCR_RST);
		WriteMem16(VIR(VI_VTR), 0x0F06);
		WriteMem32(VIR(VI_HTR0), 0x476901AD);
		WriteMem32(VIR(VI_VTO), 0x00030018);
		WriteMem32(VIR(VI_VTE), 0x00020019);
		WriteMem16(VIR(VI_HSW), 0x2850);
		u64 t = sched_now();
		for (u32 i = 0; i < 8; i++)
		{
			u32 b = i >> 1 & 1, n0 = vo_field_count();
			WriteMem32(VIR(VI_TFBL), 0x10000000 | xfb[b] >> 5);
			WriteMem32(VIR(VI_BFBL), (xfb[b] + 1280) >> 5);
			if (!i)
				WriteMem16(VIR(VI_DCR), VI_DCR_ENB);
			//a field : 525 half lines of 429 samples
			while (sched_next <= t)
			{
				if (sched_next > sched_cyc)
					sched_cyc = sched_next;
				sched_run_due();
			}
			sched_cyc = t;
			t += 525 * 15444;
			CHECK_EQ(vo_field_count() - n0, 1u);
			u32 fr = m & 1, nl = fr ? 480 : 240, st = fr ? 1280 : 2560, bad = 0;
			CHECK_EQ(io->vi_xfb, xfb[b] + (fr ? 0 : (i & 1) * 1280) + (m == 2 ? 1 + (i & 1) * 2 : 0));
			CHECK_EQ(io->vi_size, 640 | nl << 16);
			CHECK_EQ(io->vi_stride, st);
			CHECK_EQ(io->vi_ctrl, fr ? 1u : 3u);
			for (u32 y = 0; y < nl; y++)
				for (u32 x = 0; x < 1280; x++)
					bad += *win((io->vi_xfb & ~31u) + y * st + x, 1) != 1 + b * 2 + (fr ? y & 1 : i & 1);
			CHECK_EQ(bad, 0u);
		}
#undef VIR
		gx_be_clipper.term();
		CHECK_EQ(io->nfault, 0);
		gc_reset(0x80003100);
	}
	gc_cfg = c0;
	gx_clipper_sim_open = 0;
	F = 0;
	delete io;
}
static int t_vi()
{
	fails = 0;
	for (u32 m = 0; m < 5; m++)
		for (bool late : { false, true })
			t_vi_m(m, late);
	return fails;
}
UNIT_TEST(gx_clipper_vi, t_vi);

//the core clock and the stats band : --clipper-clock oc switches (CLK , the switching bit awaited) , the MHz from
//CLK_KHZ1 ; a bitstream w/o the switch (BOARD_REV 1) left as it is at 75 ; --stats-band : the first field puts the
//band up (VI_BAND , VI_CTRL bit 2 next to the scan out bits) w/ its text ; the font : every char the lines use
static int t_clock()
{
	fails = 0;
	gc_config c0 = gc_cfg;
	for (u32 rev = 1; rev <= 2; rev++)
	{
		fk_io* io = new fk_io;
		F = io;
		io->board = true;
		io->rev = rev;
		gc_cfg.clipper_clock = 1;
		gc_cfg.clipper_mhz = 0;
		gc_cfg.stats_band = true;
		bool ok = open_fake();
		CHECK(ok);
		CHECK_EQ(io->nclkw, rev == 2 ? 1u : 0u);
		CHECK_EQ(io->clk_cur, rev == 2 ? 1u : 0u);
		CHECK(io->mhz == (rev == 2 ? 105.0 : 75.0));
		vo_field f;
		memset(&f, 0, sizeof(f));
		f.xfb = 0x100000;
		f.stride = 1280;
		f.width = 640;
		f.height = 240;
		f.rate_mhz = 59940;
		if (ok && vo_post_hook)
			vo_post_hook(&f);
		CHECK_EQ(io->vi_band, CLIPPER_BAND);
		CHECK_EQ(io->vi_ctrl, 7u);
		const u8* b = &io->m[CLIPPER_BAND - CLIPPER_DDR_BASE];
		u32 ink = 0, bg = 0;
		for (u32 i = 0; i < CB_BAND_W * CB_BAND_H * 2; i += 2)
		{
			ink += b[i] == 235;
			bg += b[i] == 40;
			if (b[i + 1] != 128)
				fails++;
		}
		CHECK(ink > 500 && bg > 15000);
		//the S of SPEED : row 0 of its cell (y 2 , x 9-13) is 0x0F
		u32 r0 = 0;
		for (u32 x = 0; x < 5; x++)
			r0 = r0 << 1 | (b[2 * CB_BAND_W * 2 + (9 + x) * 2] == 235);
		CHECK_EQ(r0, 0x0Fu);
		//scan out off : the band stays
		f.width = f.height = 0;
		vo_post_hook(&f);
		CHECK_EQ(io->vi_ctrl, 4u);
		gx_be_clipper.term();
		CHECK_EQ(io->nfault, 0);
		gx_clipper_sim_open = 0;
		F = 0;
		delete io;
	}
	gc_cfg = c0;
	cb_stats s = {};
	s.mhz = 105;
	s.oc = true;
	s.cpu = "jit";
	s.cpu_wait = s.gx_idle = s.gx_core = 100;
	char l0[96], l1[96], l2[96];
	cb_stats_lines(&s, l0, l1, l2, sizeof(l0));
	for (const char* l : { l0, l1, l2 })
		for (const char* p = l; *p; p++)
			if (*p != ' ')
			{
				bool any = false;
				for (u32 r = 0; r < 7; r++)
					any |= cb_stats_glyph(*p, r) != 0;
				if (!any)
				{
					printf("cb_stats : no glyph for '%c'\n", *p);
					fails++;
				}
			}
	return fails;
}
UNIT_TEST(gx_clipper_clock, t_clock);

//the HDMI out : --hdmi-mode 480p / 576p asked of a board that has them (switched before the first picture , a field's lines
//doubled up to 288 , 480p shows the middle 240 / 480 , 576p all , back to 1080p at the end) and of an older one (a line , 1080p
//as ever) ; 1080p asked of a board left in another mode
static const struct
{
	u32 h, n[3], sk4, d[3];//lines -> what the vi gets in 1080p , 480p , 576p , the first one in 480p , line double
} hd_t[] = { { 240, { 240, 240, 240 }, 0, { 1, 1, 1 } }, { 224, { 224, 224, 224 }, 0, { 1, 1, 1 } }, { 243, { 243, 240, 243 }, 1, { 1, 1, 1 } }, { 288, { 288, 240, 288 }, 24, { 0, 1, 1 } }, { 287, { 287, 240, 287 }, 23, { 0, 1, 1 } }, { 480, { 480, 480, 480 }, 0, { 0, 0, 0 } }, { 448, { 448, 448, 448 }, 0, { 0, 0, 0 } }, { 574, { 574, 480, 574 }, 47, { 0, 0, 0 } } };
static const u32 hd_reg[3] = { 0, 1, 5 };

static int t_hdmi()
{
	fails = 0;
	gc_config c0 = gc_cfg;
	for (u32 k = 0; k < 7; k++)
	{
		//0 1080p , 1 480p , 2 576p , 3 480p and 4 guest of an older bitstream , 5 and 6 1080p , the board left in 480p , 576p
		const bool old = k == 3 || k == 4;
		const u32 md = k < 3 ? k : 0;
		fk_io* io = new fk_io;
		F = io;
		io->board = true;
		io->rev = 3;
		io->caps = CLIPPER_CAPS_FIELDS | (old ? 0 : CLIPPER_CAPS_HDMI);
		io->hd_ask = io->hd_cur = k == 5 ? 1 : k == 6 ? 5
		                                              : 0;
		gc_cfg.hdmi_mode = k == 3 ? HDMI_480P : k == 4 ? HDMI_GUEST
		                                               : md;
		bool ok = open_fake();
		CHECK(ok);
		CHECK_EQ(io->hd_cur, hd_reg[md]);
		CHECK_EQ(io->hd_ask, hd_reg[md]);
		CHECK_EQ(io->hd_tot, 0u);
		for (auto& x : hd_t)
		{
			vo_field f;
			memset(&f, 0, sizeof(f));
			f.xfb = 0x100000;
			f.stride = 1280;
			f.width = 640;
			f.height = x.h;
			//(fixed : the game's rate does nothing)
			f.ht = 864;
			f.vt = 624;
			f.rate_mhz = 50080;
			for (u32 i = 0; i < CB_HDMI_N + 1; i++)
				if (ok && vo_post_hook)
					vo_post_hook(&f);
			CHECK_EQ(io->vi_xfb, 0x100000 + (md == 1 ? x.sk4 * 1280 : 0));
			CHECK_EQ(io->vi_size, 640 | x.n[md] << 16);
			CHECK_EQ(io->vi_ctrl, 1 | x.d[md] << 1);
		}
		static const u32 fr[3][2] = { { 540, 18 }, { 480, 48 }, { 576, 0 } };
		//a 576 line frame of two fields : 576p shows it whole , the others its middle (540 , 480)
		vo_field f;
		memset(&f, 0, sizeof(f));
		f.xfb = 0x100000;
		f.stride = 2560;
		f.width = 640;
		f.height = 288;
		f.interlaced = 1;
		f.xfb2 = f.xfb + 1280;
		for (u32 i = 0; i < 4; i++)
		{
			f.field = f.low = i & 1;
			if (ok && vo_post_hook)
				vo_post_hook(&f);
			u32 t = f.xfb;
			f.xfb = f.xfb2;
			f.xfb2 = t;
		}
		CHECK_EQ(io->vi_size, 640 | fr[md][0] << 16);
		CHECK_EQ(io->vi_xfb, 0x100000 + fr[md][1] * 1280);
		CHECK_EQ(io->vi_ctrl, 1u);
		if (ok)
			gx_be_clipper.term();
		//1080p for what comes next
		CHECK_EQ(io->hd_ask, 0u);
		CHECK_EQ(io->nhdw, old ? 0u : md ? 2u
		                                 : 1u);
		CHECK_EQ(io->nfault, 0);
		gx_clipper_sim_open = 0;
		F = 0;
		delete io;
	}
	gc_cfg = c0;
	//the driver : every way while it runs , the totals' range , no such register
	fk_io io;
	clipper_drv d;
	clipper_drv_init(&d, &io, "fake");
	CHECK_EQ(clipper_get_hdmi(&d), -1);
	CHECK(!clipper_set_hdmi(&d, CLIPPER_480P));
	io.board = true;
	io.rev = 3;
	io.caps = CLIPPER_CAPS_HDMI;
	for (u32 i = 0; i < 9; i++)
	{
		u32 md = i * i % 3 + (i & 1);
		CHECK(clipper_set_hdmi(&d, md));
		CHECK_EQ(clipper_get_hdmi(&d), (int)md);
		CHECK_EQ(io.hd_ask, hd_reg[md]);
	}
	static const struct
	{
		u32 m, ht, vt, reg;
	} t[] = { { 1, 858, 525, 0x0001 }, { 1, 858, 526, 0x1001 }, { 1, 856, 524, 0x7601 }, { 1, 860, 528, 0x3201 }, { 1, 861, 525, 1 }, { 1, 855, 525, 1 }, { 1, 858, 529, 1 }, { 1, 858, 523, 1 }, { 2, 864, 624, 0x7005 }, { 2, 862, 623, 0x6605 }, { 2, 866, 627, 0x2205 }, { 2, 867, 625, 5 }, { 2, 864, 622, 5 }, { 2, 864, 628, 5 }, { 2, 858, 525, 5 }, { 0, 2200, 1125, 0 }, { 0, 858, 526, 0 }, { 1, 0, 0, 1 } };
	for (auto& x : t)
	{
		clipper_ask_hdmi(&d, x.m, x.ht, x.vt);
		CHECK_EQ(io.hd_ask | io.hd_tot, x.reg);
	}
	CHECK_EQ(io.nfault, 0);
	return fails;
}
UNIT_TEST(gx_clipper_hdmi, t_hdmi);

//--hdmi-mode guest : the vi's own registers , run a field at a time : the board's mode and totals follow them (480p at the
//start , a game that goes to 50 Hz and back , progressive , 240p and 288p by the totals alone) CB_HDMI_N fields after the change ,
//not a glitch shorter than that , not a vi that is off ; totals off every standard : the standard's nearest in rate , said once
//w 0 guest , 1 guest15 : the 15 kHz modes , 240p and 288p by an even number of half lines , nothing else ever ; 2 guest15 w/ the
//interlaced games (and 480p) converted
static int hdmi_follow(u32 w)
{
	fails = 0;
	gc_config c0 = gc_cfg;
	gc_cfg.hdmi_mode = w ? HDMI_GUEST15 : HDMI_GUEST;
	gc_cfg.hdmi_conv = w == 2;
	gc_cfg.no_weave = w == 2;//(nothing there)
	fk_io* io = new fk_io;
	F = io;
	io->board = true;
	io->rev = 3;
	io->caps = CLIPPER_CAPS_FIELDS | CLIPPER_CAPS_HDMI | (w ? CLIPPER_CAPS_15K : 0);
	bool ok = open_fake();
	CHECK(ok);
	CHECK_EQ(io->hd_cur, w == 1 ? 9u : 1u);
	struct tim
	{
		u16 vtr;
		u32 htr0, vto, vte;
		u16 clk, dcr;
		u32 reg[3];//HDMI_MODE's bits
	};
	static const tim ntsc = { 0x0F06, 0x476901AD, 0x00030018, 0x00020019, 0, VI_DCR_ENB, { 1, 9, 1 } },
	                 n240 = { 0x0F06, 0x476901AD, 0x00040018, 0x00040018, 0, VI_DCR_ENB | VI_DCR_NIN, { 0x1001, 0x1009, 0x1009 } },
	                 prog = { 0x1E0C, 0x476901AD, 0x00060030, 0x00060030, 1, VI_DCR_ENB | VI_DCR_NIN, { 1, 9, 1 } },
	                 pal = { 0x11F5, 0x4B6A01B0, 0x00010023, 0x00000024, 0, VI_DCR_ENB | 0x100, { 5, 13, 5 } },
	                 p288 = { 0x1205, 0x4B6A01B0, 0x00000021, 0x00000021, 0, VI_DCR_ENB | VI_DCR_NIN | 0x100, { 0x7005, 0x700D, 0x700D } },
	                 odd60 = { 0x0F06, 0x476901A0, 0x00030018, 0x00020019, 0, VI_DCR_ENB, { 1, 9, 1 } },
	                 odd50 = { 0x11F5, 0x4B6A01BA, 0x00010023, 0x00000024, 0, VI_DCR_ENB | 0x100, { 5, 13, 5 } };
	if (ok)
	{
		gc_reset(0x80003100);
#define VIR(o) (0xCC002000 + (o))
		auto set = [&](const tim& t) {
			WriteMem16(VIR(VI_DCR), VI_DCR_RST);
			WriteMem16(VIR(VI_VTR), t.vtr);
			WriteMem32(VIR(VI_HTR0), t.htr0);
			WriteMem32(VIR(VI_VTO), t.vto);
			WriteMem32(VIR(VI_VTE), t.vte);
			WriteMem16(VIR(VI_CLK), t.clk);
			WriteMem16(VIR(VI_DCR), t.dcr);
		};
		auto fields = [&](u32 n) {
			u32 n0 = vo_field_count();
			while (vo_field_count() - n0 < n)
			{
				if (sched_next > sched_cyc)
					sched_cyc = sched_next;
				sched_run_due();
			}
		};
		auto now = [&] { return io->hd_ask | io->hd_tot; };
		set(ntsc);
		fields(20);
		CHECK_EQ(now(), ntsc.reg[w]);
		//(15 kHz : no signal first)
		CHECK_EQ(io->nhdw, w ? 2u : 1u);
		//what runs , what comes : each way ; a change of the totals alone is no switch
		const tim* seq[] = { &ntsc, &pal, &ntsc, &n240, &prog, &p288, &pal, &n240, &p288, &n240, &ntsc };
		for (u32 i = 1; i < sizeof(seq) / sizeof(seq[0]); i++)
		{
			u32 sw = io->nhds, was = now();
			set(*seq[i]);
			fields(CB_HDMI_N - 1);
			CHECK_EQ(now(), was);
			fields(2);
			CHECK_EQ(now(), seq[i]->reg[w]);
			CHECK_EQ(io->nhds - sw, (u32)((was & 13) != (seq[i]->reg[w] & 13)));
			fields(30);
			CHECK_EQ(now(), seq[i]->reg[w]);
		}
		//a picture , both fields in one frame buffer : 576i whole in 576p , 574 lines (the sdk's) , 480i in 480p ; in 15 kHz a field's lines ,
		//each field's address , the picture 3 pixels right of the middle in ntsc (the sdk's HTR1) , on it in pal
		for (u32 k = 0; k < 2; k++)
		{
			set(k ? pal : ntsc);
			WriteMem32(VIR(VI_HTR1), k ? 0x02F85640 : 0x02EA5140);
			WriteMem32(VIR(VI_TFBL), 0x10000000 | 0x100000 >> 5);
			WriteMem32(VIR(VI_BFBL), 0x100500 >> 5);
			WriteMem32(VIR(VI_HSW), 0x28500100);
			fields(CB_HDMI_N + 4);
			const u32 h = k ? 287 : 240;
			CHECK_EQ(io->vi_ctrl, 1u);
			CHECK_EQ(io->vi_xfb, 0x100000u);
			if (w == 1)
			{
				CHECK_EQ(io->vi_low, 0x100504u);
				CHECK_EQ(io->vi_size, h << 16 | (k ? 0u : 3u) << 10 | 640);
				CHECK_EQ(io->vi_stride, 2560u);
			}
			else
			{
				CHECK_EQ(io->vi_size, (2 * h) << 16 | 640);
				CHECK_EQ(io->vi_stride, 1280u);
			}
			WriteMem32(VIR(VI_TFBL), 0);
			WriteMem32(VIR(VI_BFBL), 0);
		}
		set(ntsc);
		fields(20);
		//glitches : up to CB_HDMI_N - 1 fields of another timing , over and over
		u32 nw = io->nhdw;
		for (u32 k = 1; k < CB_HDMI_N - 1; k++)
		{
			set(pal);
			fields(k);
			set(ntsc);
			fields(3);
		}
		//the vi off for long , and in the middle of a change
		WriteMem16(VIR(VI_DCR), VI_DCR_RST);
		fields(40);
		CHECK_EQ(io->nhdw, nw);
		set(pal);
		fields(CB_HDMI_N / 2);
		WriteMem16(VIR(VI_DCR), VI_DCR_RST);
		fields(10);
		CHECK_EQ(io->nhdw, nw);
		set(pal);
		fields(CB_HDMI_N);
		CHECK_EQ(now(), pal.reg[w]);
		CHECK_EQ(io->nhdw, nw + 1);
		//no standard's totals : by the rate , the standard's own (832 x 525 : 61.8 Hz , 884 x 625 : 48.9)
		set(odd50);
		fields(20);
		CHECK_EQ(io->nhdw, nw + 1);
		set(odd60);
		fields(20);
		CHECK_EQ(now(), odd60.reg[w]);
		set(odd50);
		fields(20);
		CHECK_EQ(now(), odd50.reg[w]);
#undef VIR
		gx_be_clipper.term();
		CHECK_EQ(io->hd_ask | io->hd_tot, 0u);
		CHECK_EQ(io->nfault, 0);
		if (w)
			CHECK(!io->hd_on && io->n15);
		if (w == 1)
			CHECK_EQ(io->n31, 0u);
		gc_reset(0x80003100);
	}
	gc_cfg = c0;
	gx_clipper_sim_open = 0;
	F = 0;
	delete io;
	return fails;
}

static int t_hdmi_guest()
{
	if (hdmi_follow(0))
		return fails;
	//said once a change
	cb_hdmi h;
	cb_hdmi_init(&h, CLIPPER_480P);
	u32 no = 0, nc = 0;
	for (u32 i = 0; i < 100; i++)
		if (cb_hdmi_field(&h, i < 50 ? 884 : 832, 625, i < 50 ? 48870 : 51923))
			no += h.odd, nc += h.change;
	CHECK_EQ(no, 2u);
	CHECK_EQ(nc, 1u);
	CHECK_EQ(h.mode, (u32)CLIPPER_576P);
	//no whole number of lines : as well
	cb_hdmi_init(&h, CLIPPER_480P);
	no = 0;
	for (u32 i = 0; i < 20; i++)
		no += cb_hdmi_field(&h, 858, 0, 59900) && h.odd;
	CHECK_EQ(no, 1u);
	CHECK_EQ(h.mode, (u32)CLIPPER_480P);
	return fails;
}
UNIT_TEST(gx_clipper_hdmi_guest, t_hdmi_guest);

//15 kHz : guest15 ; 480i and 576i as fixed modes : each picture's lines on the two fields , whatever the game's video is ; a signal of another
//rate never , from the open to the end (no signal there) ; a bitstream w/o CAPS_15K : not started , nothing written ; the driver
static int t_hdmi_15k()
{
	if (hdmi_follow(1) || hdmi_follow(2))
		return fails;
	gc_config c0 = gc_cfg;
	for (u32 k = 0; k < 6; k++)
	{
		//480i , 576i , 480i w/ composite sync ; an older bitstream , each of the three modes
		const bool old = k > 2, pal = k == 1;
		fk_io* io = new fk_io;
		F = io;
		io->board = true;
		io->rev = 3;
		io->caps = CLIPPER_CAPS_FIELDS | CLIPPER_CAPS_HDMI | (old ? 0 : CLIPPER_CAPS_15K);
		gc_cfg.hdmi_mode = old ? HDMI_480I + k - 3 : pal ? HDMI_576I
		                                                 : HDMI_480I;
		gc_cfg.hdmi_csync = k == 2;
		gc_cfg.scan_fields = k == 1;//(nothing there)
		const bool ok = open_fake();
		CHECK_EQ(ok, !old);
		if (ok)
		{
			CHECK_EQ(io->hd_ask | io->hd_tot, pal ? 13u : k == 2 ? 0x809u
			                                                     : 9u);
			CHECK_EQ(io->hd_cur, pal ? 13u : 9u);
			//(a killed run's 1080p : off before anything else)
			CHECK_EQ(io->hd_1st, CLIPPER_HDMI_OFF);
			const u32 max = pal ? 288 : 240;
			for (auto& x : hd_t)
				for (u32 il = 0; il < 2; il++)
				{
					vo_field f;
					memset(&f, 0, sizeof(f));
					if (il && x.h > 288)
						continue;
					vo_post_hook(&f);
					CHECK_EQ(io->vi_ctrl, 0u);
					f.xfb = 0x100000;
					f.stride = il ? 2560 : 1280;
					f.width = 640;
					f.height = x.h;
					f.interlaced = il;
					f.xfb2 = il ? 0x100500 : 0;
					f.dx = 40;
					vo_post_hook(&f);
					const bool two = !il && x.h > 288;
					const u32 h = two ? x.h / 2 : x.h, st = two ? 2560 : f.stride, n = h > max ? max : h, sk = (h - n) / 2 * st;
					CHECK_EQ(io->vi_xfb, 0x100000 + sk);
					CHECK_EQ(io->vi_low, (0x100000 + sk + (il || two ? 1280 : 0)) | 4);
					CHECK_EQ(io->vi_size, n << 16 | 31 << 10 | 640);
					CHECK_EQ(io->vi_stride, st);
					CHECK_EQ(io->vi_ctrl, 1u);
				}
			gx_be_clipper.term();
			CHECK(!io->hd_on && io->n15 && !io->hd_ask);
		}
		else
			CHECK(!io->nhdw && !io->vi_ctrl);
		CHECK_EQ(io->n31, 0u);
		CHECK_EQ(io->nfault, 0);
		gx_clipper_sim_open = 0;
		F = 0;
		delete io;
		gc_cfg = c0;
	}
	//a killed run's 480p , then a core that isn't started (not one this build knows , one that's stuck) : the signal goes off all the same
	for (u32 k = 0; k < 2; k++)
	{
		std::unique_ptr<fk_io> io(new fk_io);
		F = io.get();
		io->board = io->hd_on = true;
		io->rev = 3;
		io->caps = CLIPPER_CAPS_FIELDS | CLIPPER_CAPS_HDMI | CLIPPER_CAPS_15K;
		io->hd_ask = io->hd_cur = 1;
		io->ver = 2;
		io->pr_e = 3;
		io->stuck = k;
		gc_cfg.hdmi_mode = HDMI_480I;
		CHECK(!open_fake());
		CHECK(!io->hd_on && !io->n31);
		CHECK_EQ(io->hd_1st, CLIPPER_HDMI_OFF);
		gx_clipper_sim_open = 0;
		F = 0;
		gc_cfg = c0;
	}
	fk_io io;
	clipper_drv d;
	clipper_drv_init(&d, &io, "fake");
	io.board = true;
	io.rev = 3;
	io.caps = CLIPPER_CAPS_HDMI;
	CHECK(!clipper_hdmi_can(&d, CLIPPER_480I) && clipper_hdmi_can(&d, CLIPPER_576P) && !clipper_set_hdmi(&d, CLIPPER_576I));
	clipper_hdmi_off(&d);
	CHECK_EQ(io.nhdw, 0u);
	io.caps |= CLIPPER_CAPS_15K;
	static const struct
	{
		u32 m, ht, vt, reg;
		const char* n;
	} t[] = { { 3, 858, 525, 9, "480i" }, { 3, 858, 526, 0x1009, "240p" }, { 3, 858, 524, 0x7009, "240p" }, { 3, 860, 527, 0x2209, "480i" }, { 3, 858, 523, 9, "480i" }, { 4, 864, 625, 13, "576i" }, { 4, 864, 624, 0x700D, "288p" }, { 4, 864, 626, 0x100D, "288p" }, { 4, 864, 621, 13, "576i" } };
	for (auto& x : t)
	{
		CHECK(clipper_set_hdmi(&d, x.m));
		CHECK_EQ(clipper_get_hdmi(&d), (int)x.m);
		clipper_ask_hdmi(&d, x.m, x.ht, x.vt);
		CHECK_EQ(io.hd_ask | io.hd_tot, x.reg);
		CHECK(!strcmp(clipper_hdmi_name(x.m, x.vt), x.n));
	}
	CHECK_EQ(io.n31, 0u);
	return fails;
}
UNIT_TEST(gx_clipper_hdmi_15k, t_hdmi_15k);

//the board's sound : the sink's frames in AUDIO_DATA , 48 khz as they are , 32 khz 3 for 2 on the line between them ,
//the rest dropped when the queue is full , the queue left silent
struct aud_io : clipper_io
{
	std::vector<u32> q;
	u32 lvl = 0, nover = 0;
	u32 n_rd = 0, top = 0;
	u32 rd(u32 r) override
	{
		n_rd++;
		return r == CLIPPER_AUDIO_DATA ? lvl : 0;
	}
	void wr(u32 r, u32 v) override
	{
		if (r != CLIPPER_AUDIO_DATA)
			return;
		if (lvl >= 2048)
			nover++;
		lvl++;
		top = lvl > top ? lvl : top;
		q.push_back(v);
	}
	void mwr(u32, const void*, u32) override
	{
	}
	void mrd(u32, void*, u32) override
	{
	}
	void wait(u32) override
	{
	}
	u64 clk() override
	{
		return 0;
	}
	bool irq_wait(u32) override
	{
		return false;
	}
};

static int gx_clipper_audio_tests()
{
	fails = 0;
	aud_io a;
	s16 in[2 * 4096];
	for (u32 i = 0; i < 4096; i++)
	{
		in[i * 2] = (s16)(i * 6);
		in[i * 2 + 1] = (s16)(-(s32)i * 6);
	}
	cb_audio_open(&a);
	audio_sink_push(in, 512, 48000);
	CHECK(a.q.size() == 512);
	for (u32 i = 1; i < a.q.size(); i++)
		CHECK((s16)a.q[i] == in[(i - 1) * 2] && (s16)(a.q[i] >> 16) == in[(i - 1) * 2 + 1]);
	//32 khz , in two pushes : no seam
	cb_audio_open(&a);
	a.q.clear();
	a.lvl = 0;
	audio_sink_push(in, 100, 32000);
	audio_sink_push(in + 200, 412, 32000);
	CHECK(a.q.size() >= 767 && a.q.size() <= 769);
	for (u32 i = 2; i < a.q.size(); i++)
	{
		s32 want = (s32)i * 4 - 6;
		CHECK(abs((s16)a.q[i] - want) <= 1 && abs((s16)(a.q[i] >> 16) + want) <= 1);
	}
	//full scale steps don't wrap
	s16 st[8] = { 32767, -32768, -32768, 32767, 32767, -32768, -32768, 32767 };
	cb_audio_open(&a);
	a.q.clear();
	a.lvl = 0;
	audio_sink_push(st, 4, 48000);
	CHECK(a.q.size() == 4 && a.q[1] == 0x80007FFF && a.q[2] == 0x7FFF8000);
	//no room
	a.q.clear();
	a.lvl = 1900;
	audio_sink_push(in, 4096, 48000);
	CHECK(a.lvl < 2048 && a.q.size() > 100 && !a.nover);
	a.q.clear();
	audio_sink_push(in, 64, 48000);
	CHECK(a.q.empty());
	a.lvl = 10;
	cb_audio_close();
	CHECK(a.q.size() == 1 && a.q[0] == 0);
	audio_sink_push(in, 64, 48000);
	CHECK(a.q.size() == 1);
	return fails;
}
UNIT_TEST(gx_clipper_audio, gx_clipper_audio_tests);

//the frames posted : up to 20 of them on their way , also when the level is read next
struct late_aud : aud_io
{
	std::vector<u32> way;
	bool lazy = false;//20 always
	u32 rnd = 1;
	void land(size_t n)
	{
		for (size_t i = 0; i < n; i++)
			aud_io::wr(CLIPPER_AUDIO_DATA, way[i]);
		way.erase(way.begin(), way.begin() + n);
	}
	void wr(u32 r, u32 v) override
	{
		land(way.size());
		aud_io::wr(r, v);
	}
	void wr_post(u32, u32 v) override
	{
		way.push_back(v);
		rnd = rnd * 1664525 + 1013904223;
		if (way.size() > 20)
			land(way.size() - 20);
		else if (!lazy)
			land((rnd >> 16) % (way.size() + 1));
	}
};

static int gx_clipper_audio_late_tests()
{
	fails = 0;
	late_aud a;
	aud_io b;
	static s16 in[2 * 160];
	for (u32 i = 0; i < 320; i++)
		in[i] = (s16)(i * 97);
	//both full , then played on : never over , the same frames in the same order
	cb_audio_open(&b);
	for (u32 i = 0; i < 12; i++)
		audio_sink_push(in, 160, 48000);
	cb_audio_open(&a);
	for (u32 i = 0; i < 12; i++)
		audio_sink_push(in, 160, 48000);
	a.land(a.way.size());
	CHECK(a.q == b.q && a.q.size() == 12 * 160);
	for (u32 i = 0; i < 400; i++)
	{
		audio_sink_push(in, 160, 48000);
		a.lvl -= a.lvl < i % 7 ? a.lvl : i % 7;
	}
	a.land(a.way.size());
	CHECK(a.top <= 2048 && !a.nover);
	//two in a row up to the top : the second doesn't see the first's last 20
	a.lazy = true;
	a.lvl = 1800;
	audio_sink_push(in, 160, 48000);
	CHECK(a.way.size() == 20);
	audio_sink_push(in, 160, 48000);
	a.land(a.way.size());
	CHECK(a.top > 2000 && a.top <= 2048 && !a.nover);
	a.lvl = 0;
	cb_audio_close();
	CHECK(a.way.empty() && !a.q.back());
	return fails;
}
UNIT_TEST(gx_clipper_audio_late, gx_clipper_audio_late_tests);

//--audio-stretch on the board : the guest at 'pct' % of the console , a second . the frames that came out
static u64 as_us;
static u64 as_time()
{
	return as_us;
}
static u32 as_second(aud_io* a, u32 pct)
{
	s16 in[2 * 160];
	for (u32 i = 0; i < 160; i++)
		in[i * 2] = in[i * 2 + 1] = (s16)(i < 80 ? 9000 : -9000);
	a->q.clear();
	a->n_rd = a->top = 0;
	u32 dry = 0;
	static u64 at;
	for (u32 i = 0; i < 48000; i++)
	{
		as_us += i % 6 ? 21 : 20;
		a->lvl ? a->lvl-- : dry++;
		sched_cyc += (u64)GEKKO_CLOCK / 48000 * pct / 100;
		if (sched_now() - at >= GEKKO_CLOCK / 300)
		{
			at = sched_now();
			audio_sink_push(in, 160, 48000);
		}
		if (sched_now() >= audio_pump_at)
			audio_pump();
	}
	return 48000 - dry;
}

static int gx_clipper_audio_stretch_tests()
{
	fails = 0;
	aud_io a;
	u32 lo, hi;
	u64 cyc = sched_cyc;
	as_us = 1000000;
	audio_time = as_time;
	gc_cfg.audio_stretch = true;
	cb_audio_open(&a);
	CHECK(audio_pump_at != ~0ull);
	//limited , 30% , then 100% , then faster than it should be
	vo_set_pacing(true);
	as_second(&a, 30);
	ast_range(&lo, &hi);
	CHECK(as_second(&a, 30) == 48000 && ast_range(&lo, &hi) && lo >= 27 && hi <= 34);
	CHECK(a.n_rd < 1200 && a.top <= 1536 && !a.nover);
	CHECK(as_second(&a, 100) == 48000);
	CHECK(as_second(&a, 150) == 48000 && ast_range(&lo, &hi) && hi == 100);
	//no limit
	vo_set_pacing(false);
	as_second(&a, 200);
	ast_range(&lo, &hi);
	CHECK(as_second(&a, 200) == 48000 && ast_range(&lo, &hi) && lo > 190 && hi < 210);
	CHECK(a.top <= 1536 && !a.nover);
	cb_audio_close();
	CHECK(audio_pump_at == ~0ull && !a.q.back());
	gc_cfg.audio_stretch = false;
	audio_time = plat_time_us;
	sched_cyc = cyc;
	return fails;
}
UNIT_TEST(gx_clipper_audio_stretch, gx_clipper_audio_stretch_tests);

//a peek that waits for the core for 100 ms : the sound goes on in it , not in the gx thread's waits
struct slow_io : fk_io
{
	u64 busy = 0;//us
	u32 rd(u32 r) override
	{
		if (r == CLIPPER_STATUS && as_us < busy)
			return CLIPPER_ST_BUSY;
		return fk_io::rd(r);
	}
	void wait(u32 n) override
	{
		as_us += 4;
		fk_io::wait(n);
	}
};
static f64 pw_lvl;
static u64 pw_us;
static u32 pw_n, pw_dry;
static u32 pw_level()
{
	pw_lvl -= (as_us - pw_us) * 0.048;
	pw_us = as_us;
	pw_dry += pw_lvl < 0;
	pw_lvl = pw_lvl < 0 ? 0 : pw_lvl;
	return (u32)pw_lvl;
}
static void pw_sink(const s16*, u32 n, u32)
{
	pw_lvl += n;
	pw_n++;
}

static int gx_clipper_audio_peek_tests()
{
	fails = 0;
	gc_config c0 = gc_cfg;
	slow_io* io = new slow_io;
	F = io;
	as_us = pw_us = 1000000;
	pw_lvl = 0;
	audio_time = as_time;
	gc_cfg.audio_stretch = true;
	gc_cfg.gx_inline = false;
	bool ok = open_fake();
	CHECK(ok);
	if (ok)
	{
		audio_sink_set(pw_sink, 0, pw_level, 288);
		static const s16 in[2 * 240] = {};
		for (u32 i = 0; i < 100; i++)
		{
			as_us += 5000;
			sched_cyc += GEKKO_CLOCK / 200;
			audio_sink_push(in, 240, 48000);
		}
		pw_n = pw_dry = 0;
		io->busy = as_us + 100000;
		//(a command that is queued)
		gx_be_clipper.fence(true);
		gx_be_clipper.peek(10, 10, false);
		pw_level();
		CHECK(as_us >= io->busy && pw_n > 5 && !pw_dry);
		pw_n = 0;
		io->busy = as_us + 100000;
		gx_be_clipper.sync();
		CHECK(as_us >= io->busy && !pw_n);
		audio_sink_set(0);
	}
	gx_be_clipper.term();
	audio_time = plat_time_us;
	gc_cfg = c0;
	gx_clipper_sim_open = 0;
	F = 0;
	delete io;
	return fails;
}
UNIT_TEST(gx_clipper_audio_peek, gx_clipper_audio_peek_tests);
#endif
