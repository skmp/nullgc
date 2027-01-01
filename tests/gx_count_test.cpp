//gx/meas/gx_count.h (NGC_GX_COUNT builds) : draws whose vertices are known , the report's numbers against ones counted here ; what
//xc_new found (32 bit arm) against the counters' own look at the same vertices
#include "unit.h"
#include "gx_util.h"
#include "gc/gx/meas/gx_count.h"
#if NGC_GX_COUNT && defined(__linux__)
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/backend.h"
#include "gc/gx/xf/xf.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#include <set>
#include <string>
#include <vector>
#include <stdlib.h>
#include <unistd.h>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

//a grid's triangles as a list , each one's corners by number
#define GW 12
#define GH 5
static std::vector<u32> grid()
{
	std::vector<u32> v;
	for (u32 y = 0; y < GH; y++)
		for (u32 x = 0; x < GW; x++)
		{
			const u32 a = y * (GW + 1) + x, b = a + 1, c = a + GW + 1, d = c + 1;
			for (u32 i : { a, c, b, b, c, d })
				v.push_back(i);
		}
	return v;
}
static f32 px(u32 i)
{
	return -0.8f + 0.13f * (f32)(i % (GW + 1));
}
static f32 py(u32 i)
{
	return -0.8f + 0.3f * (f32)(i / (GW + 1));
}
static void one(u32 reg, f32 v)
{
	u32 w;
	memcpy(&w, &v, 4);
	gxt_xf(reg, 1, &w);
}

//the position matrix : 1 , moved by x (whole rows : the xf takes nothing less there)
static void mtx(f32 x)
{
	const f32 m[12] = { 1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, -0.5f };
	u32 w[12];
	memcpy(w, m, sizeof(w));
	gxt_xf(0, 12, w);
}

static std::string rep;
//a line's total (the second number) , ofs : the k th line that starts so
static u64 num(const char* what, u32 k = 0)
{
	size_t p = 0;
	const std::string s = std::string("\n") + what;
	for (;; k--)
	{
		p = rep.find(s, p);
		if (p == std::string::npos)
		{
			fails++;
			printf("FAIL gx_count : no line '%s'\n", what);
			return ~0ull;
		}
		p += s.size();
		if (!k)
			break;
	}
	f64 a = 0;
	unsigned long long t = 0;
	sscanf(rep.c_str() + p, "%lf %llu", &a, &t);
	return t;
}
//a table's found % and kept % , k : the first list or the second
static void pct(const char* what, u32 k, f64 v[2])
{
	size_t p = 0;
	const std::string s = std::string("\n  ") + what;
	v[0] = v[1] = -1;
	for (;; k--)
	{
		p = rep.find(s, p);
		if (p == std::string::npos)
			return;
		p += s.size();
		if (!k)
			break;
	}
	sscanf(rep.c_str() + p, "%lf %lf", &v[0], &v[1]);
}
static bool near(f64 a, f64 b)
{
	return a > b - 0.006 && a < b + 0.006;
}

static int gx_count_tests()
{
	fails = 0;
	const bool was = gc_cfg.xf_fast;
	const u32 cwas = gc_cfg.gx_compact;
	const char* io0 = gc_cfg.clipper_io;
	gxt_mode(true, 0x00400000, 0x40000);
	xf_term();
	gc_cfg.xf_fast = true;
	gc_cfg.gx_compact = true;
	gc_cfg.clipper_io = "tape:/dev/null";
	xf_init();
	xf_reset();
	gx_backend* old = gx_be;
	CHECK(gx_be_clipper.init());
	gx_be_clipper.reset();
	gx_be = &gx_be_clipper;

	//the view -1 .. 1
	mtx(0);
	const f32 vp[6] = { 320, -240, 16777215.0f, 342 + 320, 342 + 240, 16777215.0f }, pr[6] = { 1, 0, 1, 0, 1, 0 };
	for (u32 i = 0; i < 6; i++)
	{
		one(XF_VIEWPORT + i, vp[i]);
		one(XF_PROJ + i, pr[i]);
	}
	const u32 o1 = 1, o0 = 0, ctl = 1;
	gxt_xf(XF_PROJ_TYPE, 1, &o1);
	gxt_xf(XF_MATIDX_A, 1, &o0);
	gxt_xf(XF_NUM_COLORS, 1, &o1);
	gxt_xf(XF_COLOR_CTRL0, 1, &ctl);
	gxt_xf(XF_ALPHA_CTRL0, 1, &ctl);
	gxt_xf(XF_NUM_TEXGENS, 1, &o0);
	gxt_xf(XF_CLIP_DISABLE, 1, &o0);
	gxt_bp(BP_SCISSOR_TL, 342 | 342 << 12);
	gxt_bp(BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12);
	gxt_bp(BP_SCISSOR_OFS, 171 | 171 << 10);
	gxt_bp(BP_GENMODE, 1 << 4);
	gxt_cp(CPR_MATIDX_A, 0);
	gxt_cp(CPR_VCD_LO, 1 << 9 | 1 << 13);
	gxt_cp(CPR_VCD_HI, 0);
	gxt_cp(CPR_VAT_A, 1 | 4 << 1 | 1 << 13 | 5 << 14 | 1u << 30);
	gxt_cp(CPR_VAT_B, 0);
	gxt_cp(CPR_VAT_C, 0);
	gxt_flush();

	char fn[] = "/tmp/gx_countXXXXXX";
	const int fd = mkstemp(fn);
	CHECK(fd >= 0);
	close(fd);
	const char* f0 = gxc_file;
	gxc_file = fn;
	gxc_open();
	const std::vector<u32> g = grid();
	const u32 n = (u32)g.size(), nd = (GW + 1) * (GH + 1);
	//twice the same draw : direct
	for (u32 k = 0; k < 2; k++)
	{
		gxt_draw(GX_PRIM_TRIS, 0, n);
		for (u32 i : g)
		{
			gxt_f32(px(i));
			gxt_f32(py(i));
			gxt_f32(-0.25f);
			gxt_u32(0x10203040 * (i & 3) + i);
		}
	}
	//the matrix again , then another one : the positions the same w/ other colors , so nothing is there twice
	mtx(0);
	gxt_draw(GX_PRIM_TRIS, 0, 3);
	for (u32 i = 0; i < 3; i++)
	{
		gxt_f32(i == 1 ? 0.5f : 0.0f);
		gxt_f32(i == 2 ? 0.5f : 0.0f);
		gxt_f32(-0.25f);
		gxt_u32(0xAAAA0000 + i);
	}
	mtx(0.125f);
	gxt_draw(GX_PRIM_TRIS, 0, 3);
	for (u32 i = 0; i < 3; i++)
	{
		gxt_f32(0.25f);
		gxt_f32(0.25f);
		gxt_f32(-0.25f);
		gxt_u32(0xBBBB0000 + i);
	}
	//indexed
	for (u32 i = 0; i < nd; i++)
	{
		const f32 p[3] = { px(i), py(i), -0.25f };
		for (u32 k = 0; k < 3; k++)
		{
			u32 w;
			memcpy(&w, &p[k], 4);
			g_w32(0x00300000 + i * 12 + k * 4, w);
		}
	}
	gxt_cp(CPR_VCD_LO, 2 << 9 | 1 << 13);
	gxt_cp(CPR_ARRAY_BASE, 0x00300000);
	gxt_cp(CPR_ARRAY_STRIDE, 12);
	gxt_draw(GX_PRIM_TRIS, 0, n);
	for (u32 i : g)
	{
		gxt_u8(i);
		gxt_u32(i);
	}
	gxt_flush();
	gxc_close();
	gxc_file = f0;
	rep.clear();
	if (FILE* f = fopen(fn, "r"))
	{
		char b[512];
		while (fgets(b, sizeof(b), f))
			rep += b;
		fclose(f);
	}
	if (getenv("GXC_SHOW"))
		printf("%s", rep.c_str());
	remove(fn);

	CHECK_EQ(num("  draws"), 5);
	CHECK_EQ(num("    w/ something indexed"), 1);
	const u64 all = 3 * n + 6;
	CHECK_EQ(num("  vertices"), all);
	CHECK_EQ(num("    their bytes in the stream"), (u64)(2 * n + 6) * 16 + n * 5);
	CHECK_EQ(num("  different ones in their draw , by all of their bytes"), 3 * nd + 6);
	//(the one w/ a single position)
	CHECK_EQ(num("    by the position's bytes"), 3 * nd + 3 + 1);
	CHECK_EQ(num("  of the different ones : in an earlier draw of the frame too"), nd);
	CHECK_EQ(num("    and no xf state , format or texture size changed since"), nd);
	CHECK_EQ(num("  again in the draw"), 3 * (n - nd));
	//(all of them lists)
	CHECK_EQ(num("  triangles"), 3 * (n - nd));
	//how far back , counted here
	{
		u32 far[5] = {};
		std::vector<s32> last(nd, -1);
		for (u32 i = 0; i < n; i++)
		{
			const s32 l = last[g[i]];
			if (l >= 0)
			{
				const u32 d = i - (u32)l;
				far[d <= 8 ? 0 : d <= 16      ? 1
				                 : d <= 64    ? 2
				                   : d <= 256 ? 3
				                              : 4]++;
			}
			last[g[i]] = (s32)i;
		}
		static const char* const l[5] = { "1 .. 8 back", "9 .. 16", "17 .. 64", "65 .. 256", "more" };
		for (u32 i = 0; i < 5; i++)
			CHECK_EQ(num((std::string("    the last one ") + l[i]).c_str()), 3 * far[i]);
	}
	//the tables , kept for a draw (the pieces are the fifo's)
	f64 v[2];
	pct("every vertex of the draw (no limit)", 0, v);
	CHECK(near(v[1], 100.0 * 3 * (n - nd) / (f64)all));
	const f64 ideal = v[0];
	pct("multiplied position , 256", 0, v);
	CHECK(v[0] > 0 && v[0] <= ideal);
	//the index : as many places as there are different ones
	pct("array index (indexed draws only) , 256", 0, v);
	CHECK(near(v[1], 100.0 * (n - nd) / n));
	for (u32 k : { 2, 4, 8 })
	{
		//(the last ones that weren't found)
		u32 hit = 0;
		std::vector<u32> q;
		for (u32 i : g)
		{
			bool h = false;
			for (u32 j = 0; j < k && j < q.size(); j++)
				h = h || q[q.size() - 1 - j] == i;
			hit += h;
			if (!h)
				q.push_back(i);
		}
		pct(("the last " + std::to_string(k) + " that weren't found").c_str(), 0, v);
		if (!near(v[1], 100.0 * 3 * hit / (f64)all))
		{
			fails++;
			printf("FAIL gx_count : the last %u : %.2f , not %.2f\n", k, v[1], 100.0 * 3 * hit / (f64)all);
		}
	}
	//what was written : nothing before the second , the same matrix before the third , another one before the 4th
	CHECK_EQ(num("  nothing"), 1);
	CHECK_EQ(num("  only values that were there already"), 1);
	CHECK_EQ(num("  only matrices , their indices"), 1);
	CHECK(rep.find("any triangles (as an index list) : 3.0 instead of 5.0") != std::string::npos);
	CHECK(rep.find("THE COUNTERS ARE WRONG") == std::string::npos);
#if defined(__arm__) && defined(__ARM_NEON)
	{
		//a list's vertices are each asked for once , but the triangle w/o an area's
		const u64 ask = num("  asked for"), hit = num("    found"), miss = num("    not found");
		CHECK_EQ(ask, all - 3);
		CHECK_EQ(ask, hit + miss);
		CHECK_EQ(num("  vertices no drawn triangle needs (or only a clipped one)"), 3);
		const u64 ev = num("      was in the table , another one took its place"), em = num("      was in it before it was emptied (a piece , a segment)");
		CHECK_EQ(num("      not in the draw or an earlier one of the frame") + num("      in an earlier draw , the state is another one"), 2 * nd + 3);
		CHECK_EQ(num("      in an earlier draw , w/ the same state"), nd);
		CHECK_EQ(ev + em + 3 * nd + 3, miss);
		//a table w/o limits finds what this one did and what it threw out
		pct("every vertex of the draw (no limit)", 1, v);
		CHECK(near(v[0], 100.0 * (f64)(hit + ev) / (f64)ask));
		CHECK(hit > 0);
	}
#endif
	gx_be = old;
	gx_be_clipper.term();
	xf_term();
	gc_cfg.xf_fast = was;
	gc_cfg.gx_compact = cwas;
	gc_cfg.clipper_io = io0;
	xf_init();
	gxt_mode(true);
	return fails;
}
UNIT_TEST(gx_count, gx_count_tests);
#endif
