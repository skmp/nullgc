//gx golden vectors (sw/sw_gold.cpp , docs/fpga/GOLDEN.md) : drives the sw backend through every kind of command
//the homebrew programs don't all reach (tmem loads w/ and w/o a conflict , preloaded and ci maps , a texture
//changed under the cache , blending , copy to a texture then sampled , copy + clear w/ z (ZDEAD) , peek/poke ,
//reset , what core_sim needs through every unit : partial colour masks pending , a FLUSH w/ z pending , the copy's
//box filter / gamma / y scale / filter saturation , a partial clear in rgba6 , the fog's range clamp , a
//saturating blend) , then reads the vectors back (fpga/common/gold_read) and checks the arm side choices : what got hoisted ,
//what closed a segment , the flags . the ctest gold_unit replays the same file w/ gold_replay (bit exactness)
//$NGC_GOLD_COMPACT : the vectors w/ compact prims (COMMANDS.md 5.4)
//output : $NGC_GOLD_OUT , or gx_golden_unit_<pid>.ngv removed after the read back
#include "unit.h"
#include "gx_util.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/sw/sw_gold.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"
#include "gold_read.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

#define TEX 0x00500000//rgb565 16x16
#define CI 0x00510000//ci8 16x16
#define PAL 0x00520000//ia8 palette , 256 entries
#define PRE 0x00530000//i8 16x16 , preloaded
#define CPY 0x00540000//efb copy to rgba8 32x32
#define XFB 0x00600000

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
	gx_be_sw.op(&S, r);
}

//a copy w/ a clear : its z w/ the test always (the clear z passes the test , gx_efb_test)
static void op_clr(u32 v)
{
	u32 zm = S.bp[BP_ZMODE];
	bp(BP_ZMODE, zm | 7 << 1);
	op(BP_COPY, v);
	bp(BP_ZMODE, zm);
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
	gx_be_sw.draw(&S, t, 2);
}

//map 0 : fmt w x h , ram at pa or preloaded (tmem even) , ci palette at tmem tl
static void map(u32 fmt, u32 w, u32 h, u32 pa, bool pre, u32 tl)
{
	bp(BP_TX(BP_TX_MODE0, 0), 0x10);//linear mag
	bp(BP_TX(BP_TX_IMAGE0, 0), (w - 1) | (h - 1) << 10 | fmt << 20);
	bp(BP_TX(BP_TX_IMAGE1, 0), pre ? 1 << 21 | (pa >> 5) : 0);
	bp(BP_TX(BP_TX_IMAGE2, 0), 0);
	bp(BP_TX(BP_TX_IMAGE3, 0), pa >> 5);
	bp(BP_TX(BP_TX_TLUT, 0), (tl - 0x80000) >> 9);
	bp(BP_TC_SCALE, w - 1);
	bp(BP_TC_SCALE + 1, h - 1);
}

//1 texgen , 1 color , 1 stage : texc * rasc , texa
static void st_default()
{
	memset(&S, 0, sizeof(S));
	bp(BP_GENMODE, 1 | 1 << 4);
	bp(BP_SCISSOR_TL, 342 | 342 << 12);
	bp(BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12);
	bp(BP_SCISSOR_OFS, 171 | 171 << 10);
	bp(BP_BLEND, 0x18);
	bp(BP_FIELD_MASK, 3);
	bp(BP_ZMODE, 1 | 3 << 1 | 1 << 4);//lequal , update
	bp(BP_PE_CTRL, 1 << 6);//rgb8 , early z
	bp(BP_TEV_ORDER, 0 | 0 << 3 | 1 << 6 | 0 << 7);
	bp(BP_TEV_COLOR, 15 | 8 << 4 | 10 << 8 | 15 << 12 | 1 << 19);//lerp(0 , rasc , texc)
	bp(BP_TEV_ALPHA, 7 << 4 | 7 << 7 | 7 << 10 | 4 << 13 | 1 << 19);//texa
	bp(BP_ALPHA_TEST, 7 << 16 | 7 << 19);//always
	bp(BP_COPY_FILTER0, 21 << 12 | 22 << 18);
	bp(BP_COPY_FILTER1, 21);
	map(TF_RGB565, 16, 16, TEX, false, 0x80000);
}

static u32 rs = 0x1234567;
static u32 rnd()
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return rs;
}

//a vertex near (x , y) , its random values drawn in a fixed order : a call's argument order is unspecified (gcc
//evaluates V's right to left on x86-64 , left to right on arm) . x86-64's order , the vectors as before
static gx_svtx Vr(f64 x, f64 y)
{
	f32 z = (f32)(rnd() & 0xFFFFFF);
	f32 t = (f32)(rnd() % 64) / 64;
	f32 s = (f32)(rnd() % 64) / 64;
	f64 dy = rnd() % 4096 / 128.0;
	f64 dx = rnd() % 4096 / 128.0;
	return V(x + dx, y + dy, s, t, z);
}

static void fill(u32 pa, u32 n)
{
	for (u32 i = 0; i < n; i += 4)
		g_w32(pa + i, rnd());
}

//fog : sloped small triangles over each other , a ramp over all of z , range adjust on and off . the fog's z is one a
//quad of the prim's covered pixels : early and late z , pixels a later prim of the batch hides , z textures , kills
static void fog()
{
	st_default();
	for (u32 k = 0; k < 12; k++)
	{
		u32 m = k % 6;//0 early , 1 late but in the isp , 2 blend , 3 alpha test , 4 z texture , early , 5 late
		bp(BP_PE_CTRL, (k & 1 ? 1 : 0) | (m == 0 || m == 4 ? 1 << 6 : 0));
		bp(BP_ZMODE, 1 | (k < 6 ? 3 : 6) << 1 | 1 << 4);
		bp(BP_BLEND, 0x18 | (m == 2 ? 1 | 4 << 8 | 5 << 5 | 1 << 11 : 4));
		bp(BP_ALPHA_TEST, m == 3 ? 0x80 | 4 << 16 | 7 << 19 : 7 << 16 | 7 << 19);
		map(m == 3 || k == 10 ? TF_I8 : TF_RGB565, 16, 16, m == 3 || k == 10 ? CI : TEX, false, 0x80000);
		bp(BP_ZTEX0, m >= 4 ? 0x1234 : 0);
		bp(BP_ZTEX1, m >= 4 ? (k > 6 ? 1 : 2) << 2 | 2 : 0);
		bp(BP_FOG0, 127 << 11 | 0x155);
		bp(BP_FOG0 + 3, 123 << 11 | 1 << 20 | (1 + k % 7) << 21);
		bp(BP_FOG_COLOR, 0xFF2060);
		bp(BP_FOG_RANGE, (342 + 500) | (k & 1) << 10);
		for (u32 i = 0; i < 5; i++)
			bp(BP_FOG_RANGE_K + i, 0x120110 + i * 0x18010);
		gx_tri t[24];
		for (u32 i = 0; i < 24; i++)
		{
			f64 x = 400 + rnd() % 200, y = 384 + rnd() % 100;
			for (u32 j = 0; j < 3; j++)
				t[i].v[j] = Vr(x, y);
			t[i].flags = 0;
		}
		gx_be_sw.draw(&S, t, 24);
	}
	//a field mask : the fog sees every row . early z bit w/ z off , on , and late z
	for (u32 k = 0; k < 6; k++)
	{
		bp(BP_FIELD_MASK, 1 + (k & 1));
		bp(BP_PE_CTRL, k < 4 ? 1 << 6 : 0);
		bp(BP_ZMODE, k < 2 ? 0 : 1 | 3 << 1 | 1 << 4);
		gx_tri t[16];
		for (u32 i = 0; i < 16; i++)
		{
			f64 x = 400 + rnd() % 200, y = 384 + rnd() % 100;
			for (u32 j = 0; j < 3; j++)
				t[i].v[j] = Vr(x, y);
			t[i].flags = 0;
		}
		gx_be_sw.draw(&S, t, 16);
	}
	st_default();
}

//the units' paths the scenes above leave to the unit benches (core_sim sees every unit through them , RTL.md 14)
static void more()
{
	//rgba6 , stored tiles (2 - 5 , 5 - 7) , then a clear w/ alpha update only and z over them : CPEND w/ CMASK 0x00003F
	//, ZPEND ; a rect over part of them loads colour through the merge (the tile engine's cm) , a poke into tile
	//(5 , 7) flushes it (colour through the merge , z ZVAL : the tile engine's zv)
	st_default();
	bp(BP_PE_CTRL, 1 | 1 << 6);
	rect(64, 160, 192, 256, 0.3f * 0xFFFFFF);
	bp(BP_BLEND, 0x10);
	bp(BP_CLEAR_AR, 0x5E20);
	bp(BP_CLEAR_GB, 0x7090);
	bp(BP_CLEAR_Z, 0x345678);
	bp(BP_COPY_SRC, 64 | 160 << 10);
	bp(BP_COPY_SIZE, 127 | 95 << 10);
	bp(BP_COPY_DST, XFB >> 5);
	bp(BP_COPY_STRIDE, 1280 >> 5);
	op_clr(1 << 14 | 1 << 11);
	bp(BP_BLEND, 0x18);
	rect(100, 170, 150, 230, 0.2f * 0xFFFFFF);
	gx_be_sw.sync();
	gx_be_sw.poke(180, 240, false, 0xFF405060);
	CHECK_EQ(gx_be_sw.peek(181, 241, true), 0x345678);
	//a partial clear (off the tile edges : the copy's read-modify-write) , rgba6 w/ alpha only (rgb565 : the model
	//isn't sw's for it , gx_model's mismatches)
	bp(BP_BLEND, 0x10);
	bp(BP_COPY_SRC, 330 | 170 << 10);
	bp(BP_COPY_SIZE, 49 | 39 << 10);
	op_clr(1 << 14 | 1 << 11);
	bp(BP_BLEND, 0x18);
	//texture copies (rgba8) : the box filter , gamma 1.7 and 2.2 , a filter that saturates ; an xfb copy w/ the y
	//scale
	st_default();
	rect(500, 260, 620, 360, 0.3f * 0xFFFFFF);
	bp(BP_COPY_SRC, 520 | 270 << 10);
	bp(BP_COPY_SIZE, 63 | 31 << 10);
	bp(BP_COPY_DST, CPY >> 5);
	bp(BP_COPY_STRIDE, (8 * 64) >> 5);
	op(BP_COPY, 6 << 4 | 1 << 9);
	op(BP_COPY, 6 << 4 | 1 << 7);
	op(BP_COPY, 6 << 4 | 2 << 7);
	bp(BP_COPY_FILTER0, 63 | 63 << 6 | 63 << 12 | 63 << 18);
	bp(BP_COPY_FILTER1, 63 | 63 << 6 | 63 << 12);
	op(BP_COPY, 6 << 4);
	op(BP_COPY, 6 << 4 | 1 << 9);
	bp(BP_COPY_FILTER0, 21 << 12 | 22 << 18);
	bp(BP_COPY_FILTER1, 21);
	bp(BP_COPY_SIZE, 63 | 47 << 10);
	bp(BP_COPY_DST, XFB >> 5);
	bp(BP_COPY_STRIDE, 1280 >> 5);
	bp(BP_COPY_YSCALE, 0xA0);
	op(BP_COPY, 1 << 14 | 1 << 10 | 2 << 7);
	//fog w/ range adjust far from its centre (|d| over 320 : the clamp)
	bp(BP_FOG0, 127 << 11 | 0x155);
	bp(BP_FOG0 + 3, 123 << 11 | 1 << 20 | 3 << 21);
	bp(BP_FOG_COLOR, 0xFF2060);
	bp(BP_FOG_RANGE, (342 + 620) | 1 << 10);
	for (u32 i = 0; i < 5; i++)
		bp(BP_FOG_RANGE_K + i, 0x120110 + i * 0x18010);
	rect(10, 270, 290, 300, 0.4f * 0xFFFFFF);
	bp(BP_FOG0 + 3, 0);
	//a blend that saturates : one + one , the tev's colour 1 + rasc texc (clamped)
	bp(BP_BLEND, 0x18 | 1 | 1 << 8 | 1 << 5);
	bp(BP_TEV_COLOR, 12 | 8 << 4 | 10 << 8 | 15 << 12 | 1 << 19);
	rect(300, 270, 420, 330, 0.1f * 0xFFFFFF);
	st_default();
	//only an indirect stage makes requests , no texcoord , between two draws w/ one
	{
		u32 g = S.bp[BP_GENMODE], o = S.bp[BP_TEV_ORDER], r = S.bp[BP_IND_REF];
		rect(430, 300, 530, 340, 0.05f * 0xFFFFFF);
		bp(BP_GENMODE, (g & ~(15u | 7u << 16)) | 1 << 16);
		bp(BP_TEV_ORDER, o & ~(1u << 6 | 1u << 18));
		bp(BP_IND_REF, 0);
		rect(440, 310, 540, 350, 0.04f * 0xFFFFFF);
		bp(BP_GENMODE, g);
		bp(BP_TEV_ORDER, o);
		bp(BP_IND_REF, r);
		rect(450, 320, 550, 360, 0.03f * 0xFFFFFF);
	}
}

static int t_golden()
{
	fails = 0;
	//w/o NGC_GOLD_OUT a file of this process (ngc_unit and ngc_unit_irint run in the same dir) , removed after
	const char* out = getenv("NGC_GOLD_OUT");
	char tmp[64];
	if (!out)
	{
		snprintf(tmp, sizeof(tmp), "gx_golden_unit_%d.ngv", (int)getpid());
		out = tmp;
	}
	gx_be_sw.reset();
	fill(TEX, 512);
	fill(CI, 256);
	fill(PAL, 512);
	fill(PRE, 256);
	const u32 cp0 = gc_cfg.gx_compact;
	gc_cfg.gx_compact = getenv("NGC_GOLD_COMPACT") ? (u32)atoi(getenv("NGC_GOLD_COMPACT")) : 0;//(CRL_*)
	sw_gold_open(out, 0, 0);
	gc_cfg.gx_compact = cp0;
	CHECK(sw_gold);
	st_default();
	//clear (z far) w/ an xfb copy
	bp(BP_COPY_SRC, 0);
	bp(BP_COPY_SIZE, 639 | 527 << 10);
	bp(BP_COPY_DST, XFB >> 5);
	bp(BP_COPY_STRIDE, 1280 >> 5);
	bp(BP_CLEAR_AR, 0xFF00);
	bp(BP_CLEAR_GB, 0x0080);
	bp(BP_CLEAR_Z, 0xFFFFFF);
	op_clr(1 << 14 | 1 << 11);
	//ram texture
	rect(10, 10, 200, 150, 0.5f * 0xFFFFFF);
	//tlut load , the segment sampled no tmem/ci map yet : hoisted
	bp(BP_TLUT_ADDR, PAL >> 5);
	op(BP_TLUT_LOAD, 0 | 16 << 10);//tmem 0x80000 , 256 entries
	//ci8 map
	map(TF_CI8, 16, 16, CI, false, 0x80000);
	rect(100, 100, 300, 250, 0.4f * 0xFFFFFF);
	//tlut load again : conflict , closes the segment first
	g_w32(PAL, 0x12345678);
	op(BP_TLUT_LOAD, 0 | 16 << 10);
	rect(120, 90, 330, 260, 0.3f * 0xFFFFFF);
	//the ram texture changes w/o an invalidate (the cache keeps the old texels) , then w/ one in the open segment
	map(TF_RGB565, 16, 16, TEX, false, 0x80000);
	rect(0, 300, 100, 400, 0.2f * 0xFFFFFF);
	g_w32(TEX, 0xDEADBEEF);
	rect(100, 300, 200, 400, 0.2f * 0xFFFFFF);
	op(BP_TEX_INVAL, 0);
	rect(200, 300, 300, 400, 0.2f * 0xFFFFFF);
	//preloaded i8 map (tmem 0x2000)
	bp(BP_PRELOAD_ADDR, PRE >> 5);
	bp(BP_PRELOAD_EVEN, 0x2000 >> 5);
	bp(BP_PRELOAD_ODD, 0);
	op(BP_PRELOAD, 8);
	map(TF_I8, 16, 16, 0x2000, true, 0x80000);
	rect(300, 50, 500, 200, 0.6f * 0xFFFFFF);
	//blending (reads the efb) , late z w/ an alpha test that can kill
	bp(BP_BLEND, 0x18 | 1 | 4 << 8 | 5 << 5);
	bp(BP_PE_CTRL, 0);
	bp(BP_ALPHA_TEST, 0x40 | 4 << 16 | 7 << 19);//a > 0x40 and always
	rect(50, 50, 400, 350, 0.1f * 0xFFFFFF);
	gx_be_sw.sync();
	//peek / poke
	u32 c0 = gx_be_sw.peek(60, 60, false), z0 = gx_be_sw.peek(60, 60, true);
	gx_be_sw.poke(61, 60, false, 0xFF102030);
	gx_be_sw.poke(61, 60, true, 0x123456);
	CHECK_EQ(gx_be_sw.peek(61, 60, true), 0x123456);
	(void)c0;
	(void)z0;
	//copy to an rgba8 texture , then sample it
	bp(BP_COPY_SRC, 40 | 40 << 10);
	bp(BP_COPY_SIZE, 31 | 31 << 10);
	bp(BP_COPY_DST, CPY >> 5);
	bp(BP_COPY_STRIDE, (8 * 64) >> 5);
	op(BP_COPY, 6 << 4);
	st_default();
	map(TF_RGBA8, 32, 32, CPY, false, 0x80000);
	rect(400, 300, 600, 500, 0.05f * 0xFFFFFF);
	//a texture copy over the sampled map : its cached lines stay , stale (as a Wii's) , until the xfb copy below drops
	//them ; the rect after it samples the new texels
	bp(BP_COPY_SRC, 300 | 60 << 10);
	bp(BP_COPY_DST, CPY >> 5);
	op(BP_COPY, 6 << 4);
	//xfb copy + clear w/ z (ZDEAD)
	bp(BP_COPY_SRC, 0);
	bp(BP_COPY_SIZE, 639 | 479 << 10);
	bp(BP_COPY_DST, XFB >> 5);
	bp(BP_COPY_STRIDE, 1280 >> 5);
	bp(BP_CLEAR_AR, 0xFF20);
	bp(BP_CLEAR_GB, 0x3040);
	bp(BP_CLEAR_Z, 0xFFFFFF);
	op_clr(1 << 14 | 1 << 11);
	rect(5, 5, 50, 50, 0.5f * 0xFFFFFF);
	//isp z functions : a band at z .1 | .3 | .6 , then a strip a function at z .3 over it (greater , equal , less
	//pixels) , update on the odd ones
	st_default();
	rect(20, 380, 60, 470, 0.1f * 0xFFFFFF);
	rect(60, 380, 100, 470, 0.3f * 0xFFFFFF);
	rect(100, 380, 140, 470, 0.6f * 0xFFFFFF);
	for (u32 f = 0; f < 8; f++)
	{
		bp(BP_ZMODE, 1 | f << 1 | (f & 1) << 4);
		rect(40, 381 + f * 11, 120, 391 + f * 11, 0.3f * 0xFFFFFF);
	}
	//late z that fails : an alpha test that can kill moves z to the pe , the band is partly in front
	bp(BP_ZMODE, 1 | 3 << 1 | 1 << 4);
	bp(BP_PE_CTRL, 0);
	bp(BP_ALPHA_TEST, 0x40 | 4 << 16 | 7 << 19);
	rect(30, 385, 130, 465, 0.45f * 0xFFFFFF);
	bp(BP_ALPHA_TEST, 7 << 16 | 7 << 19);
	//rgba6 : a colour + alpha batch prim , then an alpha only one over it (the batch key splits on WMASK , one
	//batch would lose the first one's rgb)
	bp(BP_PE_CTRL, 1 | 1 << 6);
	rect(200, 380, 300, 460, 0.2f * 0xFFFFFF);
	bp(BP_BLEND, 0x10);
	rect(250, 400, 350, 470, 0.2f * 0xFFFFFF);
	bp(BP_BLEND, 0x18);
	bp(BP_PE_CTRL, 1 << 6);
	fog();
	//copy + clear w/ z , a rect off the tile edges : the tiles partly inside it store their z (ZDEAD only for the
	//tiles fully inside)
	rect(20, 20, 200, 130, 0.7f * 0xFFFFFF);
	bp(BP_COPY_SRC, 40 | 40 << 10);
	bp(BP_COPY_SIZE, 99 | 69 << 10);
	bp(BP_COPY_DST, XFB >> 5);
	bp(BP_COPY_STRIDE, 1280 >> 5);
	op_clr(1 << 14 | 1 << 11);
	rect(30, 30, 150, 120, 0.8f * 0xFFFFFF);
	//a clear is wider than its copy (a multiple of 4) : 2 - 31 reaches the next tile , 0 - 637 covers the last one
	bp(BP_COPY_SRC, 2 | 64 << 10);
	bp(BP_COPY_SIZE, 29 | 31 << 10);
	bp(BP_CLEAR_Z, 0x123456);
	op_clr(1 << 14 | 1 << 11);
	rect(560, 70, 630, 90, 0.8f * 0xFFFFFF);
	bp(BP_COPY_SRC, 0 | 64 << 10);
	bp(BP_COPY_SIZE, 637 | 31 << 10);
	op_clr(1 << 14 | 1 << 11);
	//an odd h clears its last line only every other pixel pair : y 1 , 63 lines leave line 63 partly , tile row 1
	//keeps its z store
	rect(5, 40, 60, 60, 0.6f * 0xFFFFFF);
	bp(BP_COPY_SRC, 0 | 1 << 10);
	bp(BP_COPY_SIZE, 63 | 62 << 10);
	op_clr(1 << 14 | 1 << 11);
	more();
	//a texture stage and no texcoord : (0 , 0) , between two draws w/ one (the core waited for the coordinate forever)
	{
		u32 g = S.bp[BP_GENMODE];
		bp(BP_GENMODE, g & ~15u);
		rect(420, 380, 520, 470, 0.05f * 0xFFFFFF);
		bp(BP_GENMODE, g);
		rect(480, 400, 560, 450, 0.04f * 0xFFFFFF);
	}
	gx_be_sw.sync();
	//reset , a draw after it
	gx_be_sw.reset();
	rect(5, 5, 70, 70, 0.5f * 0xFFFFFF);
	gx_be_sw.sync();
	sw_gold_close();
	CHECK(!sw_gold);

	//read it back : the commands in ring order , w/ the arm side choices
	gold_file g;
	CHECK(gold_open(&g, out));
	if (!g.f)
	{
		if (out == tmp)
			remove(tmp);
		return fails;
	}
	gold_rec r;
	std::vector<u32> ops;
	u32 n_mem = 0, n_inexact = 0, n_tmem = 0, n_peek = 0, n_poke = 0, n_zdead_tiles = 0, n_rec = 0, seg_flags = 0, n_init = 0;
	u32 n_clr = 0;//clears that touched tile 1 , 2
	u32 n_zd01 = 0;//elided z stores of tile (0 , 1)
	bool zd_seg = false, zd_copy = false, zd_last = false, end = false;
	while (gold_next(&g, &r))
	{
		n_rec++;
		switch (r.type)
		{
		case GV_INIT:
			n_init++;
			break;
		case GV_MEM:
			n_mem++;
			break;
		case GV_SEGINFO:
			seg_flags |= r.w[1];
			n_inexact += (r.w[1] & GV_SI_INEXACT) != 0;
			break;
		case GV_CMD:
			ops.push_back(r.w[0] >> 24);
			if (r.w[0] >> 24 == GV_OP_SEGMENT && r.w[7] >> 31)
				zd_seg = true;
			if (r.w[0] >> 24 == GV_OP_COPY && zd_seg && ((r.w[14] >> 11) & 1))
				zd_copy = true;
			break;
		case GV_CHECK_TILES:
			for (u32 i = 0; i < gold_ctiles(&r); i++)
			{
				gold_ctile c = gold_ctile_get(&r, i);
				n_zdead_tiles += (c.flags & GV_CT_ZDEAD) != 0;
				n_clr += r.flags == GV_CK_CLEAR && c.t == 2 * GV_TILES_X + 1;
				zd_last |= (c.flags & GV_CT_ZDEAD) && c.t == 2 * GV_TILES_X + 19;
				n_zd01 += (c.flags & GV_CT_ZDEAD) && c.t == GV_TILES_X;
			}
			break;
		case GV_CHECK_TMEM:
			n_tmem++;
			break;
		case GV_PEEK:
			n_peek++;
			if (r.w[2])
				CHECK_EQ(r.w[3], r.w[4]);
			break;
		case GV_POKE:
			n_poke++;
			break;
		case GV_END:
			end = true;
			CHECK_EQ(r.w[GV_END_RECORDS], n_rec);
			break;
		}
	}
	CHECK(!g.err);
	CHECK(end);
	gold_close(&g);
	CHECK_EQ(n_init, 1);
	//TLUT_LOAD #1 hoisted before the first SEGMENT , #2 after one (the conflict)
	std::vector<u32> want = { GV_OP_TLUT_LOAD, GV_OP_SEGMENT, GV_OP_TLUT_LOAD };
	u32 k = 0;
	for (u32 o : ops)
		if (k < want.size() && o == want[k])
			k++;
	CHECK_EQ(k, 3);
	//the invalidate is hoisted : ahead of its segment's SEGMENT , the segment is inexact (the texture changed
	//under it)
	CHECK(n_inexact >= 1);
	CHECK(seg_flags & GV_SI_TMEMTEX);
	CHECK(seg_flags & GV_SI_RAMTEX);
	//2 tlut loads + 1 preload
	CHECK_EQ(n_tmem, 3);
	//sync + 4 peeks (the fence once) , 2 pokes ; more()'s peek and poke
	CHECK_EQ(n_peek, 4);
	CHECK_EQ(n_poke, 3);
	//the copy + clear w/ z elides the z store of the tiles inside its rect
	CHECK(zd_seg && zd_copy);
	CHECK(n_zdead_tiles > 0);
	//the clears are a multiple of 4 wide
	CHECK_EQ(n_clr, 5);
	CHECK(zd_last);
	//the odd h clear's tile row 1 is not whole
	CHECK_EQ(n_zd01, 0);
	u32 nreset = 0, nfence = 0;
	for (u32 o : ops)
	{
		nreset += o == GV_OP_EFB_RESET;
		nfence += o == GV_OP_FENCE;
	}
	CHECK_EQ(nreset, 1);
	CHECK_EQ(nfence, 4);
	//the textures were read : their bytes went to the model
	CHECK(n_mem >= 5);
	gx_be_sw.reset();
	if (out == tmp)
	{
		//another version : refused , w/ the version it has (gold_open_err prints it)
		FILE* f = fopen(tmp, "r+b");
		CHECK(f);
		if (f)
		{
			fseek(f, 4, SEEK_SET);
			fputc(GV_VERSION - 1, f);
			fclose(f);
		}
		CHECK(!gold_open(&g, tmp) && !g.f && g.err);
		CHECK_EQ(g.hdr[1], GV_VERSION - 1);
		remove(tmp);
		f = fopen(tmp, "rb");
		CHECK(!f);
		if (f)
			fclose(f);
	}
	return fails;
}
UNIT_TEST(gx_golden, t_golden);
