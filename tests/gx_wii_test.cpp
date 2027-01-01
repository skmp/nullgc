//rasterizer vs a wii : tiles and triangles out of the captured efbs the rules were measured on / checked with
//(docs/hw/GX_RASTER.md) , run through the whole pipe (cp , vtx , xf , setup , sw renderer , tex) . picked at random (a
//fixed seed) before any comparison , the pixels where the efb cells themselves are unreliable left out
//  tests/data/gx_wii.bin , big endian , everything padded to 4 bytes :
//  "GXW1" , textures , scenes
//  a texture : pa , size , bytes ; size 0 : 256x256 rgba8 , texel (s , t) is r s g t b 0
//  a scene : name (16) , kind (0 coverage , 1 color , 2 color and z) , textures it needs (bits) , pixels known to differ ,
//  fifo bytes , rects , pixel bytes ; the fifo stream ; the rects (u16 x y w h , efb) ; their pixels , run length coded :
//  0 n : n pixels not drawn , else the pixel's hash (1 for coverage)
//  hash : ((color ^ (z & 0x7FFFFF) 0x9E3779B1) 0x85EBCA6B) >> 24 , 0 -> 1 (z 0 for color scenes) : a wrong pixel gets
//  through once in 256 , a wrong triangle doesn't
//  x71 , x3 (lighting , texgens , emboss , light denominators of 0 : a point each) , d74 (texcoord divides , bilinear) : out
//  of the captures that checked the 12 bit lighting and the divide
//the same scenes w/o the fast paths , on 4 raster threads and on the webgpu backend (NGC_GX_WEBGPU builds w/ an adapter) ,
//every pixel the same as the first run's . NGC_GOLD_WII=file : golden vectors of the first run , the ctest model_wii
//holds the fpga model to them
#include "unit.h"
#include "gx_util.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gx/gx.h"
#include "gc/gx/backend.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/sw/sw_gold.h"
#include "gc/mem/gmem.h"
#ifdef NGC_GX_WEBGPU
#include "gc/gx/webgpu/wg.h"
#endif
#include <stdlib.h>
#include <vector>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

static const u8* P;
static u32 r32()
{
	P += 4;
	return (u32)P[-4] << 24 | (u32)P[-3] << 16 | (u32)P[-2] << 8 | P[-1];
}
static u32 r16()
{
	P += 2;
	return (u32)P[-2] << 8 | P[-1];
}
static const u8* blk(u32 n)
{
	const u8* p = P;
	P += (n + 3) & ~3u;
	return p;
}

static u32 phash(u32 kind, u32 c, u32 z)
{
	//the capture cleared to black , z 0xFFFFFF (its z were read back w/ 23 bits)
	if (!c && (kind != 2 || z >> 1 == 0x7FFFFF))
		return 0;
	if (!kind)
		return 1;
	u32 h = ((c ^ (kind == 2 ? (z >> 1) * 0x9E3779B1u : 0)) * 0x85EBCA6Bu) >> 24;
	return h ? h : 1;
}

//all the scenes , returns a hash of the pixels (colors , z)
static u32 run(const std::vector<u8>& f, const char* how)
{
	P = f.data() + 4;
	u32 nt = r32(), ns = r32(), tpx = 0, tbad = 0, all = 0x811C9DC5;
	struct
	{
		u32 a, n;
		const u8* p;
	} tex[32];
	CHECK(nt <= 32);
	for (u32 i = 0; i < nt; i++)
	{
		tex[i].a = r32();
		tex[i].n = r32();
		tex[i].p = blk(tex[i].n);
	}
	for (u32 s = 0; s < ns; s++)
	{
		char name[17] = { 0 };
		memcpy(name, blk(16), 16);
		u32 kind = r32(), tm = r32(), known = r32(), n = r32(), nr = r32(), np = r32();
		const u8 *st = blk(n), *rc = P, *px = rc + nr * 8;
		P = px + ((np + 3) & ~3u);
		const u8* end = P;
		gxt_mode(true, 0x00100000);
		for (u32 i = 0; i < nt; i++)
			if (tm >> i & 1)
			{
				for (u32 k = 0; k < tex[i].n; k++)
					g_w8(tex[i].a + k, tex[i].p[k]);
				//4x4 blocks : 16 a r , 16 g b
				for (u32 k = 0; k < 256 * 256 && !tex[i].n; k++)
				{
					u32 x = k & 255, y = k >> 8, a = tex[i].a + (y >> 2) * 4096 + (x >> 2) * 64 + (y & 3) * 8 + (x & 3) * 2;
					g_w8(a, 255);
					g_w8(a + 1, (u8)x);
					g_w8(a + 32, (u8)y);
					g_w8(a + 33, 0);
				}
			}
		for (u32 i = 0; i < n; i++)
			gxt_u8(st[i]);
		gxt_flush();
		u32 bad = 0, tot = 0, zr = 0;
		P = rc;
		for (u32 i = 0; i < nr; i++)
		{
			u32 x0 = r16(), y0 = r16(), w = r16(), h = r16();
			for (u32 k = 0; k < w * h; k++)
			{
				u32 x = x0 + k % w, y = y0 + k / w, want = 0;
				if (zr)
					zr--;
				else if ((want = *px++) == 0)
					zr = *px++ - 1u;
				u32 c = gx_be->peek(x, y, false) & 0xFFFFFF, z = kind == 2 ? gx_be->peek(x, y, true) & 0xFFFFFF : 0;
				u32 got = phash(kind, c, z);
				all = ((all ^ c) * 0x01000193 ^ z) * 0x01000193;
				tot += want || got;
				if (want != got && bad++ < 2)
					printf("gx_wii %s%s : rect %u pixel %u,%u color 0x%06X z 0x%06X isn't the wii's%s\n", name, how, i, x, y, c, z, want ? "" : " (not drawn there)");
			}
		}
		if (bad > known)
		{
			fails++;
			printf("FAIL gx_wii %s%s : %u of %u pixels differ , %u known\n", name, how, bad, tot, known);
		}
		tpx += tot;
		tbad += bad;
		P = end;
	}
	printf("gx_wii%s : %u scenes , %u pixels , %u differ\n", how, ns, tpx, tbad);
	return all;
}

static int gx_wii_tests()
{
	fails = 0;
	std::vector<u8> f;
	FILE* h = fopen(NGC_TEST_DATA "/gx_wii.bin", "rb");
	CHECK(h != 0);
	if (!h)
		return fails;
	u8 b[4096];
	for (size_t n; (n = fread(b, 1, sizeof(b), h)) > 0;)
		f.insert(f.end(), b, b + n);
	fclose(h);
	CHECK(f.size() > 12 && !memcmp(f.data(), "GXW1", 4));
	if (fails)
		return fails;
	const char* out = getenv("NGC_GOLD_WII");
	if (out)
	{
		const u32 cp0 = gc_cfg.gx_compact;
		gc_cfg.gx_compact = getenv("NGC_GOLD_COMPACT") ? (u32)atoi(getenv("NGC_GOLD_COMPACT")) : 0;//(CRL_*)
		sw_gold_open(out, 0, 0);
		gc_cfg.gx_compact = cp0;
	}
	u32 h0 = run(f, "");
	if (out)
		sw_gold_close();
	bool g = sw_generic;
	sw_generic = true;
	CHECK_EQ(run(f, " generic"), h0);
	sw_generic = g;
	if (sw_par_init(4))
	{
		sw_par = true;
		CHECK_EQ(run(f, " 4 threads"), h0);
		sw_par_term();
	}
	else
		CHECK(!"threads");
#ifdef NGC_GX_WEBGPU
	gx_backend* old = gx_be;
	if (gx_be_webgpu.init())
	{
		gx_be = &gx_be_webgpu;
		CHECK_EQ(run(f, " webgpu"), h0);
		gx_be = old;
		CHECK(!gx_be_failed);
	}
	else if (wg_no_adapter)
		printf("gx_wii : no adapter , skipped\n");
	else
		CHECK(!"webgpu init");
	gx_be_webgpu.term();
#endif
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(gx_wii, gx_wii_tests);
