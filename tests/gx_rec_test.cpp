//gx/meas/gx_rec.h (NGC_GX_REC builds) : a stream of random commands whose memory changes while it runs , recorded . tests/gx_rec.py runs
//it (GXR_TAPE , GXR_FILE , GXR_SEED , GXR_INLINE ; w/o them : nothing) and compares the tape w/ a replay's
#include "unit.h"
#include "gx_util.h"
#include "gc/gx/meas/gx_rec.h"
#if NGC_GX_REC && defined(__linux__)
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/gx_fifo.h"
#include "gc/gx/backend.h"
#include "gc/gx/clipper/clipper.h"
#include "gc/gx/xf/xf.h"
#include "gc/mem/gmem.h"
#include "gc/mem/mem.h"
#include "gc/gc_config.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK GXT_CHECK

#define A_POS 0x00300000
#define A_CLR 0x00310000
#define A_MTX 0x00320000
#define A_TEX 0x00200000
#define A_DL 0x00500000
#define A_XFB 0x00600000

static u32 rs;
static u32 rn(u32 n)
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return rs % n;
}
static u32 fw(f32 v)
{
	u32 w;
	memcpy(&w, &v, 4);
	return w;
}
static f32 rp()
{
	return (f32)rn(2000) / 900.0f - 1.1f;
}

//to the pipe or into a display list
static u32 dl;
static void p8(u32 v)
{
	if (dl)
		g_w8(dl++, (u8)v);
	else
		gxt_u8(v);
}
static void p16(u32 v)
{
	p8(v >> 8 & 0xFF);
	p8(v & 0xFF);
}
static void p32(u32 v)
{
	p16(v >> 16);
	p16(v & 0xFFFF);
}

static void mtx(f32 x, u32 to)
{
	const f32 m[12] = { 1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, -0.5f };
	u32 w[12];
	memcpy(w, m, sizeof(w));
	if (!to)
		gxt_xf(0, 12, w);
	for (u32 i = 0; to && i < 12; i++)
		g_w32(to + i * 4, w[i]);
}

static void setup()
{
	static const f32 vp[6] = { 320, -240, 16777215.0f, 342 + 320, 342 + 240, 16777215.0f }, pr[6] = { 1, 0, 1, 0, 1, 0 };
	static const u32 xf[][2] = { { XF_PROJ_TYPE, 1 }, { XF_MATIDX_A, 0 }, { XF_NUM_COLORS, 1 }, { XF_COLOR_CTRL0, 1 }, { XF_ALPHA_CTRL0, 1 }, { XF_NUM_TEXGENS, 1 }, { XF_TEXGEN, 5 << 7 }, { XF_CLIP_DISABLE, 0 } };
	static const u32 bp[][2] = { { BP_SCISSOR_TL, 342 | 342 << 12 }, { BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12 }, { BP_SCISSOR_OFS, 171 | 171 << 10 }, { BP_GENMODE, 1 << 4 | 1 }, { BP_TEV_ORDER, 0x40 }, { BP_TX_MODE0, 0 }, { BP_TX_IMAGE0, 31 | 31 << 10 | 5 << 20 }, { BP_TX_IMAGE1, 3 << 15 | 3 << 18 }, { BP_TX_IMAGE3, A_TEX >> 5 }, { BP_TC_SCALE, 31 }, { BP_TC_SCALE + 1, 31 }, { BP_COPY_SRC, 0 }, { BP_COPY_SIZE, 639 | 479 << 10 }, { BP_COPY_DST, A_XFB >> 5 }, { BP_COPY_STRIDE, 40 }, { BP_COPY_YSCALE, 256 } };
	static const u32 cp[][2] = { { CPR_MATIDX_A, 0 }, { CPR_VAT_A, 1 | 4 << 1 | 1 << 13 | 5 << 14 | 1u << 30 | 1 << 21 | 4 << 22 }, { CPR_VAT_B, 0 }, { CPR_VAT_C, 0 }, { CPR_VCD_HI, 1 }, { CPR_ARRAY_BASE, A_POS }, { CPR_ARRAY_STRIDE, 12 }, { CPR_ARRAY_BASE + 2, A_CLR }, { CPR_ARRAY_STRIDE + 2, 4 }, { CPR_ARRAY_BASE + 12, A_MTX }, { CPR_ARRAY_STRIDE + 12, 48 } };
	mtx(0, 0);
	for (u32 i = 0; i < 6; i++)
	{
		const u32 a = fw(vp[i]), b = fw(pr[i]);
		gxt_xf(XF_VIEWPORT + i, 1, &a);
		gxt_xf(XF_PROJ + i, 1, &b);
	}
	for (const auto& r : xf)
		gxt_xf(r[0], 1, &r[1]);
	for (const auto& r : bp)
		gxt_bp(r[0], r[1]);
	for (const auto& r : cp)
		gxt_cp(r[0], r[1]);
}

static void w_pos(u32 n)
{
	for (; n; n--)
	{
		const u32 a = A_POS + rn(256) * 12;
		g_w32(a, fw(rp()));
		g_w32(a + 4, fw(rp()));
		g_w32(a + 8, fw(-0.25f));
	}
}
static void w_any(u32 a, u32 words, u32 n)
{
	for (; n; n--)
		g_w32(a + rn(words) * 4, rn(~0u));
}

//what comes between two draws . the cpu writes to memory w/ the gx through , as a game does
static void between()
{
	switch (rn(9))
	{
	case 0:
		gxt_flush();
		w_pos(1 + rn(40));
		break;
	case 1:
		gxt_flush();
		w_any(A_CLR, 256, 1 + rn(20));
		break;
	case 2:
		gxt_flush();
		w_any(A_TEX, 1024, 1 + rn(20));
		gxt_bp(BP_TEX_INVAL, 0);
		break;
	case 3:
		mtx((f32)rn(100) / 200.0f, 0);
		break;
	case 4:
		gxt_bp(BP_TOKEN, rn(65536));
		break;
	case 5:
		gxt_flush();
		ReadMem32(0xC8000000 | rn(600) << 2 | rn(400) << 12);
		break;
	case 6: {
		gxt_flush();
		const u32 k = rn(8);
		mtx((f32)rn(100) / 300.0f, A_MTX + k * 48);
		gxt_u8(GXC_LOAD_INDX_A);
		gxt_u32(k << 16 | 11 << 12);
		break;
	}
	}
}

static void draw()
{
	static const u8 pr[7] = { GX_PRIM_QUADS, GX_PRIM_TRIS, GX_PRIM_TRIS, GX_PRIM_STRIP, GX_PRIM_FAN, GX_PRIM_LINES, GX_PRIM_POINTS };
	const u32 p = pr[rn(7)], pos = 1 + rn(3), clr = 1 + rn(3), n = p == GX_PRIM_QUADS ? 4 * (1 + rn(40)) : 3 + rn(rn(6) ? 100 : 3000);
	gxt_cp(CPR_VCD_LO, pos << 9 | clr << 13);
	const u32 at = A_DL + rn(6) * 0x20000;
	if (!rn(3))
	{
		gxt_flush();
		dl = at;
	}
	p8(0x80 | p << 3);
	p16(n);
	for (u32 i = 0; i < n; i++)
	{
		if (pos == GX_VA_DIRECT)
		{
			p32(fw(rp()));
			p32(fw(rp()));
			p32(fw(-0.25f));
		}
		else if (pos == GX_VA_INDEX8)
			p8(rn(255));
		else
			p16(rn(256));
		if (clr == GX_VA_DIRECT)
			p32(rn(~0u));
		else if (clr == GX_VA_INDEX8)
			p8(rn(255));
		else
			p16(rn(256));
		p32(fw((f32)rn(100) / 50.0f));
		p32(fw((f32)rn(100) / 50.0f));
	}
	if (!dl)
		return;
	while (dl & 31)
		p8(0);
	const u32 e = dl;
	dl = 0;
	gxt_u8(GXC_CALL_DL);
	gxt_u32(at);
	gxt_u32(e - at);
}

static int gx_rec_tests()
{
	fails = 0;
	const char *tape = getenv("GXR_TAPE"), *seed = getenv("GXR_SEED"), *inl = getenv("GXR_INLINE");
	gxr_file = getenv("GXR_FILE");
	if (!tape || !gxr_file || !seed || !inl)
		return 0;
	rs = (u32)atoi(seed) * 7919 + 1;
	gxt_mode(atoi(inl) != 0, 0x00400000, rn(2) ? 0x40000 : 0x10000);
	xf_term();
	gc_cfg.xf_fast = true;
	gc_cfg.gx_compact = true;
	gc_cfg.clipper_io = tape;
	//(which draws go together depends on where the bytes ended)
	xf_no_join = true;
	xf_init();
	xf_reset();
	CHECK(gx_be_clipper.init());
	gx_be_clipper.reset();
	gx_be = &gx_be_clipper;
	setup();
	gxt_flush();
	w_pos(4000);
	w_any(A_CLR, 256, 2000);
	w_any(A_TEX, 1024, 9000);
	gxr_skip = 1;
	gxr_count = 12;
	for (u32 f = 0; f < 16; f++)
	{
		for (u32 d = 0; d < 60; d++)
		{
			between();
			draw();
		}
		if (!rn(3))
		{
			gxt_flush();
			gx_fifo_abort();
		}
		gxt_bp(BP_COPY, 0x4000 | (rn(2) ? 0x800 : 0));
	}
	gxt_flush();
	CHECK(!gxr_on);
	gx_be_clipper.term();
	fflush(stdout);
	//(the machine isn't what the other tests expect)
	_exit(fails ? 1 : 0);
}

UNIT_TEST(gx_rec, gx_rec_tests);
#endif
