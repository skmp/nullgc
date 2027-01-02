//gx xf : transform , projection , viewport/su setup , clipping (near/far/guard band) , culling , primitive
//assembly , lighting (diffuse fns , spot/specular attenuation , masks , sources , both channels) , texgen
//(regular rows/forms/projections , matrix indices , color , emboss , dual tex post + normalize) , lines/points
//expected values are worked out by hand from the gx math (see each test) , the xf is fed gx_vtx directly
//(state through the fifo) and its triangles are caught w/ a capture backend
#include "unit.h"
#include "gx_util.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/backend.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/xf/xf_lu.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/mem/gmem.h"
#include "gc/gc_config.h"
#include <math.h>
#include <vector>
#include <algorithm>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ
#define CHECK_NEAR(a, b, e) do { f32 _a = (a), _b = (b); if (!(fabsf(_a - _b) <= (e))) { fails++; printf("FAIL %s:%d : %s ~ %s : got %f want %f\n", __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)

#define R24 16777215.0f

static std::vector<gx_tri> cap;
static void cap_draw(const gx_snap* st, const gx_tri* t, u32 n)
{
	cap.insert(cap.end(), t, t + n);
}

static gx_backend be_cap;

static void xf_f(u32 addr, std::initializer_list<f32> v)
{
	u32 w[16];
	u32 n = 0;
	for (f32 f : v)
		memcpy(&w[n++], &f, 4);
	gxt_xf(addr, n, w);
}
static void xf_u(u32 addr, u32 v)
{
	gxt_xf(addr, 1, &v);
}

//3x4 identity at row idx of the pos/tex matrices , 3x3 at the normal matrix (idx & 31)
static void mtx_ident(u32 idx)
{
	xf_f(idx * 4, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 });
	xf_f(XF_NRM_MTX + (idx & 31) * 3, { 1, 0, 0, 0, 1, 0, 0, 0, 1 });
}

//viewport 640x480 at 0 , z range near 0 far 1 of 24 bits (the sdk's GX_SetViewport form)
static void viewport()
{
	xf_f(XF_VIEWPORT, { 320, -240, R24, 342 + 320, 342 + 240, R24 });
}

//ortho identity : z' = z - 0.5 (z = 0 -> window z R24/2)
static void ortho()
{
	xf_f(XF_PROJ, { 1, 0, 1, 0, 1, -0.5f });
	xf_u(XF_PROJ_TYPE, 1);
}

//perspective , x/y unscaled , near 1 far 3
static void persp()
{
	xf_f(XF_PROJ, { 1, 0, 1, 0, -0.5f, -1.5f });
	xf_u(XF_PROJ_TYPE, 0);
}

//the vcd of the vertices the tests feed : pos , normal , both colors , every texcoord (the xf fills what isn't there)
#define VCD_LO_ALL (1 << 9 | 1 << 11 | 1 << 13 | 1 << 15)
#define VCD_HI_ALL 0x5555

//base state : ortho , pos/nrm matrix 0 identity , 1 color channel from the vertex , no texgens , no cull
static void base()
{
	gxt_mode(true);
	gxt_cp(CPR_VCD_LO, VCD_LO_ALL);
	gxt_cp(CPR_VCD_HI, VCD_HI_ALL);
	viewport();
	ortho();
	mtx_ident(0);
	xf_u(XF_MATIDX_A, 0);
	xf_u(XF_MATIDX_B, 0);
	xf_u(XF_NUM_COLORS, 1);
	xf_u(XF_COLOR_CTRL0, 1);
	xf_u(XF_ALPHA_CTRL0, 1);
	xf_u(XF_NUM_TEXGENS, 0);
	xf_u(XF_DUALTEX, 0);
	gxt_bp(BP_GENMODE, 0);
	gxt_bp(BP_LINE_PT, 0);
	gxt_flush();
}

static gx_vtx vx(f32 x, f32 y, f32 z = 0)
{
	gx_vtx v;
	memset(&v, 0, sizeof(v));
	v.pos[0] = x;
	v.pos[1] = y;
	v.pos[2] = z;
	v.nrm[2] = 1;
	for (u32 i = 0; i < 4; i++)
		v.clr[0][i] = v.clr[1][i] = 255;
	return v;
}

//the triangles of one draw
static void draw(u32 prim, const std::vector<gx_vtx>& v)
{
	cap.clear();
	gx_backend* old = gx_be;
	gx_be = &be_cap;
	gx_draw_state();
	xf_draw(prim, v.data(), (u32)v.size());
	gx_tri_flush();
	gx_be = old;
}

static s64 area(const gx_tri& t)
{
	return (s64)(t.v[1].x - t.v[0].x) * (t.v[2].y - t.v[0].y) - (s64)(t.v[2].x - t.v[0].x) * (t.v[1].y - t.v[0].y);
}

//su = floor((ndc * scale * rcp(1) + offset) * 12) , the xf's 1 / 1.0 is 1 - 2^-24 (a wii , xf_prim.cpp) : a sum that
//would be a whole number above the offset is 1/12 px lower
#define RCP1 (1 - 1 / 16777216.0)
#define SUX(n) ((s32)(((n) * 320 * RCP1 + 662) * 12))
#define SUY(n) ((s32)((582 - (n) * 240 * RCP1) * 12))

static void t_ortho()
{
	base();
	draw(GX_PRIM_TRIS, { vx(0, 0), vx(0.5f, 0), vx(0.5f, 0.5f) });
	CHECK_EQ(cap.size(), 1);
	if (cap.size() != 1)
		return;
	const gx_tri& t = cap[0];
	CHECK_EQ(t.v[0].x, SUX(0));
	CHECK_EQ(t.v[0].y, SUY(0));
	CHECK_EQ(t.v[1].x, SUX(0.5f));
	CHECK_EQ(t.v[2].y, SUY(0.5f));
	//822 , 462
	CHECK_EQ(t.v[2].x, 822 * 12 - 1);
	CHECK_EQ(t.v[2].y, 462 * 12);
	CHECK_NEAR(t.v[0].z, R24 * 0.5f, 1);
	CHECK_NEAR(t.v[0].w, 1, 0);
	CHECK_NEAR(t.v[0].clr[0][0], 255, 0);
	CHECK_NEAR(t.v[0].clr[1][0], 0, 0);
	//subpixel : ndc 1/640 = half a pixel -> 5/12 (5.99..) , 1/1280 -> 2/12 , 1/5120 -> 0 (floored)
	draw(GX_PRIM_TRIS, { vx(1 / 640.0f, 0), vx(1 / 1280.0f, 1), vx(1 / 5120.0f, -1) });
	CHECK_EQ(cap.size(), 1);
	if (cap.size() == 1)
	{
		CHECK_EQ(cap[0].v[0].x, 662 * 12 + 5);
		CHECK_EQ(cap[0].v[1].x, 662 * 12 + 2);
		CHECK_EQ(cap[0].v[2].x, 662 * 12);
	}
}

//(1 1 -2) : clip (1 1 -0.5 2) -> ndc (0.5 0.5 -0.25) -> window 822 462 , z 0.75 * R24
static void t_persp()
{
	base();
	persp();
	gxt_flush();
	draw(GX_PRIM_TRIS, { vx(1, 1, -2), vx(-1, 1, -2), vx(0, -1, -2) });
	CHECK_EQ(cap.size(), 1);
	if (cap.size() != 1)
		return;
	CHECK_EQ(cap[0].v[0].x, 822 * 12 - 1);
	CHECK_EQ(cap[0].v[0].y, 462 * 12);
	CHECK_NEAR(cap[0].v[0].z, R24 * 0.75f, 2);
	CHECK_NEAR(cap[0].v[0].w, 2, 0);
}

//pos matrix index : the vertex's w/ the vcd bit , else XF_MATIDX_A
static void t_matidx()
{
	base();
	xf_f(3 * 4, { 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0 });
	xf_f(6 * 4, { 1, 0, 0, -0.5f, 0, 1, 0, 0, 0, 0, 1, 0 });
	xf_u(XF_MATIDX_A, 6);
	gxt_flush();
	std::vector<gx_vtx> v = { vx(0, 0), vx(0, 0.5f), vx(0.2f, 0) };
	for (auto& x : v)
		x.pnmtx = 3;
	draw(GX_PRIM_TRIS, v);
	CHECK(cap.size() == 1 && cap[0].v[0].x == SUX(-0.5f));
	gxt_cp(CPR_VCD_LO, VCD_LO_ALL | 1);
	gxt_flush();
	draw(GX_PRIM_TRIS, v);
	CHECK(cap.size() == 1 && cap[0].v[0].x == SUX(0.5f));
}

//screen clockwise (y down) = front : tl tr br in ndc (y up)
static void t_cull()
{
	base();
	std::vector<gx_vtx> cw = { vx(-0.5f, 0.5f), vx(0.5f, 0.5f), vx(0.5f, -0.5f) };
	std::vector<gx_vtx> ccw = { vx(-0.5f, 0.5f), vx(0.5f, -0.5f), vx(0.5f, 0.5f) };
	static const u32 want_cw[4] = { 1, 1, 0, 0 }, want_ccw[4] = { 1, 0, 1, 0 };
	for (u32 m = 0; m < 4; m++)
	{
		gxt_bp(BP_GENMODE, m << 14);
		gxt_flush();
		draw(GX_PRIM_TRIS, cw);
		CHECK_EQ(cap.size(), want_cw[m]);
		if (cap.size())
		{
			CHECK(area(cap[0]) > 0);
			CHECK_EQ(cap[0].flags, 0);
		}
		draw(GX_PRIM_TRIS, ccw);
		CHECK_EQ(cap.size(), want_ccw[m]);
		if (cap.size())
			CHECK_EQ(cap[0].flags, GX_TRI_BACK);
	}
	//zero area is dropped
	gxt_bp(BP_GENMODE, 0);
	gxt_flush();
	draw(GX_PRIM_TRIS, { vx(0, 0), vx(0.5f, 0), vx(-0.5f, 0) });
	CHECK_EQ(cap.size(), 0);
}

static void t_assembly()
{
	base();
	//quads : 2 quads -> 4 triangles , (0 1 2) (0 2 3)
	std::vector<gx_vtx> q = { vx(-0.5f, 0.5f), vx(0.5f, 0.5f), vx(0.5f, -0.5f), vx(-0.5f, -0.5f) };
	std::vector<gx_vtx> q2 = q;
	q2.insert(q2.end(), q.begin(), q.end());
	q2.push_back(vx(0, 0));//leftover
	draw(GX_PRIM_QUADS, q2);
	CHECK_EQ(cap.size(), 4);
	if (cap.size() == 4)
	{
		CHECK_EQ(cap[1].v[0].x, SUX(-0.5f));
		CHECK_EQ(cap[1].v[1].y, SUY(-0.5f));
		CHECK_EQ(cap[1].v[2].x, SUX(-0.5f));
		CHECK_EQ(cap[1].v[2].y, SUY(-0.5f));
	}
	draw(GX_PRIM_QUADS2, q);
	CHECK_EQ(cap.size(), 2);
	//strip : tl bl tr br -> 2 triangles , the same facing
	draw(GX_PRIM_STRIP, { vx(-0.5f, 0.5f), vx(-0.5f, -0.5f), vx(0.5f, 0.5f), vx(0.5f, -0.5f), vx(1, 0.5f) });
	CHECK_EQ(cap.size(), 3);
	for (auto& t : cap)
		CHECK_EQ(t.flags, cap[0].flags);
	if (cap.size() == 3)
	{
		//odd triangle : (v2 v1 v3)
		CHECK_EQ(cap[1].v[0].x, SUX(0.5f));
		CHECK_EQ(cap[1].v[0].y, SUY(0.5f));
		CHECK_EQ(cap[1].v[1].y, SUY(-0.5f));
		CHECK_EQ(cap[1].v[1].x, SUX(-0.5f));
	}
	//fan : 5 vertices -> 3 triangles around v0
	draw(GX_PRIM_FAN, { vx(0, 0), vx(0.5f, 0), vx(0.5f, -0.5f), vx(0, -0.5f), vx(-0.5f, -0.5f) });
	CHECK_EQ(cap.size(), 3);
	for (auto& t : cap)
		CHECK(t.v[0].x == SUX(0) && t.v[0].y == SUY(0) && t.flags == cap[0].flags);
	draw(GX_PRIM_TRIS, { vx(0, 0), vx(0.5f, 0) });
	CHECK_EQ(cap.size(), 0);
	//lines : 2 triangles each , strip n-1 lines , points 2 each , all w/ cull all
	gxt_bp(BP_GENMODE, 3 << 14);
	gxt_bp(BP_LINE_PT, 6 | 6 << 8);
	gxt_flush();
	draw(GX_PRIM_TRIS, q);
	CHECK_EQ(cap.size(), 0);
	draw(GX_PRIM_LINES, q);
	CHECK_EQ(cap.size(), 4);
	draw(GX_PRIM_LINESTRIP, q);
	CHECK_EQ(cap.size(), 6);
	for (auto& t : cap)
		CHECK_EQ(t.flags, GX_TRI_LINE);
	draw(GX_PRIM_POINTS, q);
	CHECK_EQ(cap.size(), 8);
	for (auto& t : cap)
		CHECK_EQ(t.flags, GX_TRI_POINT);
}

//sum of the areas (2x su^2) of the triangles caught
static f64 area_sum()
{
	f64 s = 0;
	for (auto& t : cap)
		s += (f64)(area(t) < 0 ? -area(t) : area(t));
	return s;
}

static void t_clip()
{
	base();
	persp();
	gxt_flush();
	//c is in front of near (z -0.5) : the triangle becomes a quad , 2 new vertices on the near plane (window z 0 , w 1)
	draw(GX_PRIM_TRIS, { vx(-1, -1, -2), vx(1, -1, -2), vx(0, 1, -0.5f) });
	CHECK_EQ(cap.size(), 2);
	u32 on_near = 0;
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
		{
			CHECK(t.v[i].z >= -2 && t.v[i].w >= 1 - 1e-5f);
			if (fabsf(t.v[i].z) < 2 && fabsf(t.v[i].w - 1) < 1e-5f)
				on_near++;
		}
	CHECK_EQ(on_near, 3);//polygon a b b' c' -> (a b b') (a b' c')
	//behind the far plane (z -4) : new vertices at window z R24 , w 3
	draw(GX_PRIM_TRIS, { vx(-1, -1, -2), vx(1, -1, -2), vx(0, 1, -4) });
	CHECK_EQ(cap.size(), 2);
	u32 on_far = 0;
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
		{
			CHECK(t.v[i].z <= R24 + 2);
			if (fabsf(t.v[i].z - R24) < 4 && fabsf(t.v[i].w - 3) < 1e-4f)
				on_far++;
		}
	CHECK_EQ(on_far, 3);
	//colors are interpolated times w : the near point of the edge a (red 0 , w 2) .. c (red 255 , w 0.5) , z -2 .. -0.5
	//crosses z -1 (w 1) at 2/3 : 255 * 0.5 * 2/3 / 1
	std::vector<gx_vtx> v = { vx(-1, -1, -2), vx(1, -1, -2), vx(0, 1, -0.5f) };
	v[0].clr[0][0] = v[1].clr[0][0] = 0;
	draw(GX_PRIM_TRIS, v);
	bool found = false;
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
			if (fabsf(t.v[i].w - 1) < 1e-5f)
			{
				CHECK_NEAR(t.v[i].clr[0][0], 85, 1);
				found = true;
			}
	CHECK(found);
	//all of it outside : nothing
	draw(GX_PRIM_TRIS, { vx(-1, -1, -0.5f), vx(1, -1, -0.5f), vx(0, 1, -0.2f) });
	CHECK_EQ(cap.size(), 0);
	//guard band : a huge ortho triangle covers all of +-2 ndc (22 .. 1302 , 102 .. 1062) , clipped to it (a new vertex can
	//be a step off)
	ortho();
	gxt_flush();
	draw(GX_PRIM_TRIS, { vx(-100, -100), vx(100, -100), vx(0, 100) });
	CHECK(cap.size() >= 2);
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
			CHECK(t.v[i].x >= 22 * 12 - 1 && t.v[i].x <= 1302 * 12 + 1 && t.v[i].y >= 102 * 12 - 1 && t.v[i].y <= 1062 * 12 + 1);
	CHECK_NEAR((f32)area_sum(), 2.0f * 15360 * 11520, 2.0f * 4 * (15360 + 11520));
}

//lighting , 8 bit colors , 12 bit floats cut toward 0 (1/sqrt(1) is 4095/4096) : a light adds trunc(256 c / 255 f) , the
//sum s comes out as (s + (s >> 7)) mat >> 8 , so 127 is 126 w/ a white material . light 0 , white material from the reg , no ambient , normal +z , vertex at the origin
#define CC_MAT_VTX 1
#define CC_LIGHT 2
#define CC_L(i) ((i) < 4 ? 4u << (i) : 0x800u << ((i) - 4))
#define CC_AMB_VTX 0x40
#define CC_DIFF(d) ((d) << 7)
#define CC_ATTN 0x200
#define CC_SPOT 0x400

static void light(u32 i, u32 clr, std::initializer_list<f32> a, std::initializer_list<f32> k, std::initializer_list<f32> pos, std::initializer_list<f32> dir)
{
	u32 b = XF_LIGHTS + i * 16;
	xf_u(b + 3, clr);
	xf_f(b + 4, a);
	xf_f(b + 7, k);
	xf_f(b + 10, pos);
	xf_f(b + 13, dir);
}

static f32 lit(u32 ctl, u32 ch = 0, u32 comp = 0)
{
	xf_u(XF_COLOR_CTRL0 + ch, ctl);
	gxt_flush();
	std::vector<gx_vtx> v = { vx(0, 0), vx(0.001f, 0), vx(0.001f, -0.001f) };
	draw(GX_PRIM_TRIS, v);
	if (cap.size() != 1)
	{
		fails++;
		printf("FAIL lit : %u triangles\n", (u32)cap.size());
		return -1;
	}
	return cap[0].v[0].clr[ch][comp];
}

static void t_light()
{
	base();
	xf_u(XF_MATERIAL0, 0xFFFFFFFF);
	xf_u(XF_AMBIENT0, 0x000000FF);
	//60 degrees from the normal , far away : n.l = 0.5
	light(0, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0.8660254f * 1e4f, 0.5f * 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(2)), 126, 0.01f);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(1)), 126, 0.01f);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(3)), 126, 0.01f);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(0)), 255, 0.01f);
	//not in the mask : ambient only
	CHECK_NEAR(lit(CC_LIGHT | CC_L(1) | CC_SPOT | CC_DIFF(2)), 0, 0.01f);
	//lighting off : the material
	CHECK_NEAR(lit(CC_L(0) | CC_DIFF(2)), 255, 0.01f);
	//light below (n.l = -0.5) , ambient 128 : clamp 128 , sign 128 - 128 , none 128 + 256 -> 255
	xf_u(XF_AMBIENT0, 0x808080FF);
	light(0, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0.8660254f * 1e4f, -0.5f * 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(2)), 128, 0.01f);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(1)), 0, 0.01f);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(0)), 255, 0.01f);
	//material x lit : material 0x80 , light under 0.5 -> 127 * 128 >> 8
	xf_u(XF_AMBIENT0, 0x000000FF);
	xf_u(XF_MATERIAL0, 0x80808080);
	light(0, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0.8660254f * 1e4f, 0.5f * 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(2)), 63, 0);
	xf_u(XF_MATERIAL0, 0xFFFFFFFF);
	//spot : light at (0 0 10) , direction (0 .6 .8) : cos 0.8 , angle a = (0 1 0) -> 0.8 , k (1 0 0)
	light(0, 0xFFFFFFFF, { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, 10 }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 204, 0.05f);
	//distance : a (0.25 0 0) / k (0 0.05 0) at distance 10 -> 0.5
	light(0, 0xFFFFFFFF, { 0.25f, 0, 0 }, { 0, 0.05f, 0 }, { 0, 0, 10 }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 128, 0.01f);
	//distance squared : k (0 0 0.02) -> 0.25 / 2 , 32 * 255 >> 8
	light(0, 0xFFFFFFFF, { 0.25f, 0, 0 }, { 0, 0, 0.02f }, { 0, 0, 10 }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 31, 0.01f);
	//angle term (cos^2) , spot behind (cos < 0 -> 0)
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 0, 10 }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 163, 0.01f);
	light(0, 0xFFFFFFFF, { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, 10 }, { 0, -0.6f, -0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 0, 0.01f);
	//the cos itself clamps before the polynomial : cos^2 of -0.8 would be 0.64
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 0, 10 }, { 0, -0.6f, -0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 0, 0.01f);
	//spot off (a 1 0 0) w/ a garbage direction : cos ~1e35 , cos^2 overflows , the zero terms drop -> plain
	//distance attenuation k (2 0 0) , 0.5
	light(0, 0xFFFFFFFF, { 1, 0, 0 }, { 2, 0, 0 }, { 0, 0, 10 }, { 1e35f, 0, 1e35f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT | CC_DIFF(2)), 126, 0.01f);
	//a term that is still nan (an infinite attenuation x a 0 light color) adds nothing , the ambient 0x40 stays
	xf_u(XF_AMBIENT0, 0x404040FF);
	light(0, 0x000000FF, { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 10 }, { 1e35f, 0, 1e35f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT | CC_DIFF(2)), 63, 0.01f);
	xf_u(XF_AMBIENT0, 0x000000FF);
	//specular : half angle (0 .6 .8) , n.h = 0.8 , a (0 0 1) -> 0.64 , k (1 0 0)
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN), 163, 0.01f);
	//k (0.5 0.5 0) : 0.64 / (0.5 + 0.4) , a step under it
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 0.5f, 0.5f, 0 }, { 0, 0, 1e4f }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN), 181, 0.01f);
	//light behind the surface : 0
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 0, -1e4f }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN), 0, 0.01f);
	//light colors per component , two lights summed , light 5 (the hi mask bits)
	light(0, 0x40000000, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0, 1 });
	light(5, 0x20FF0000, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_L(5) | CC_SPOT | CC_DIFF(2), 0, 0), 95, 0);//(64 + 32) * 255 >> 8
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_L(5) | CC_SPOT | CC_DIFF(2), 0, 1), 255, 0.05f);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(5) | CC_SPOT | CC_DIFF(2), 0, 0), 31, 0);
	//vertex sources : material and ambient from the vertex color
	xf_u(XF_COLOR_CTRL0, CC_MAT_VTX);
	gxt_flush();
	std::vector<gx_vtx> v = { vx(0, 0), vx(0.5f, 0), vx(0.5f, -0.5f) };
	v[0].clr[0][0] = 200;
	v[0].clr[0][1] = 100;
	v[0].clr[0][3] = 7;
	draw(GX_PRIM_TRIS, v);
	CHECK(cap.size() == 1 && cap[0].v[0].clr[0][0] == 200 && cap[0].v[0].clr[0][1] == 100 && cap[0].v[0].clr[0][3] == 7);
	//ambient from the vertex (200 100) + light 5 (32 255) on a reg material of 255
	xf_u(XF_COLOR_CTRL0, CC_LIGHT | CC_AMB_VTX | CC_L(5) | CC_SPOT | CC_DIFF(2));
	gxt_flush();
	draw(GX_PRIM_TRIS, v);
	CHECK(cap.size() == 1);
	if (cap.size())
	{
		CHECK_NEAR(cap[0].v[0].clr[0][0], 232, 0.01f);
		CHECK_NEAR(cap[0].v[0].clr[0][1], 255, 0.01f);
	}
	//alpha has its own ctrl : light alpha 0x40 , ambient alpha 0 , material reg alpha 0xFF
	xf_u(XF_COLOR_CTRL0, 0);
	xf_u(XF_AMBIENT0, 0);
	xf_u(XF_ALPHA_CTRL0, CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(2));
	light(0, 0x000000FF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(0, 0, 3), 255, 0.01f);
	light(0, 0xFFFFFF40, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(0, 0, 3), 63, 0.01f);
	CHECK_NEAR(lit(0, 0, 0), 255, 0.01f);
	//channel 1 : its own regs , only w/ 2 colors
	xf_u(XF_NUM_COLORS, 2);
	xf_u(XF_MATERIAL0 + 1, 0x10203040);
	xf_u(XF_ALPHA_CTRL0 + 1, 0);
	CHECK_NEAR(lit(0, 1, 0), 16, 0.01f);
	CHECK_NEAR(lit(0, 1, 3), 64, 0.01f);
	xf_u(XF_AMBIENT0 + 1, 0x000000FF);
	light(2, 0x80808080, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0, 1 });
	xf_u(XF_MATERIAL0 + 1, 0xFFFFFFFF);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(2) | CC_SPOT | CC_DIFF(2), 1, 2), 128, 0.01f);
	//normals go through the normal matrix (here : a rotation of +z to +y) , then are renormalized
	xf_f(XF_NRM_MTX, { 2, 0, 0, 0, 0, 2, 0, -2, 0 });
	light(2, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 1e4f, 0 }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(2) | CC_SPOT | CC_DIFF(2), 1, 0), 255, 0.01f);
	light(2, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 1e4f }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(2) | CC_SPOT | CC_DIFF(2), 1, 0), 0, 0.01f);
}

//what the old ieee lighting got wrong , measured on a wii
static void t_light_hw()
{
	base();
	xf_u(XF_MATERIAL0, 0xFFFFFFFF);
	xf_u(XF_AMBIENT0, 0x000000FF);
	//w/o the spot bit the diffuse isn't n.l / |l| but n.l / sqrt(|n.l|) : 1/4 at a distance of 1/16 , 4 at 16
	light(0, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 0.0625f }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_DIFF(2)), 62, 0);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(2)), 255, 0);
	light(0, 0x10101010, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 16 }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_DIFF(2)), 63, 0);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_SPOT | CC_DIFF(2)), 15, 0);
	//specular : n.l of exactly 0 keeps n.h (0.64) , under 0 it's dropped
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 10, 0 }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN), 163, 0);
	light(0, 0xFFFFFFFF, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 10, -0.01f }, { 0, 0.6f, 0.8f });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN), 0, 0);
	//a denominator of 0 : +-255 , 0 over 0 is 0 and so is a light color of 0
	xf_u(XF_AMBIENT0, 0x202020FF);
	light(0, 0x01000000, { 0.001f, 0, 0 }, { 0, 0, 0 }, { 0, 0, 10 }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 255, 0);
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT, 0, 1), 31, 0);
	light(0, 0xFF000000, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 10 }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 31, 0);
	light(0, 0xFF000000, { 1, 0, 0 }, { 0, 0, 0 }, { 0, 0, -10 }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT | CC_DIFF(1)), 0, 0);
	//the sum is held to 255 after every light : 255 + 255 - 255 (light 5 is below) is 0 , not 255
	xf_u(XF_AMBIENT0, 0xFFFFFFFF);
	light(0, 0xFFFFFFFF, { 1, 0, 0 }, { 1, 0, 0 }, { 0, 0, 10 }, { 0, 0, 1 });
	light(5, 0xFFFFFFFF, { 2, 0, 0 }, { 1, 0, 0 }, { 0, 0, -10 }, { 0, 0, -1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_L(5) | CC_ATTN | CC_SPOT | CC_DIFF(1)), 0, 0);
	//1/x of a denominator at or past 2^127 (pin/xf/r2 ho1 , lr1902) : spot , diffuse off , a (a0 0 0) , light at (10 10 10)
	//so l.l = 300 . 1/x's exponent field wraps (253 - e) , m 2^128 past f32 ; a product k1 |l| or k2 l.l at or past 2^127
	//is inf , 1/inf 2^128 ; a sum k0 + k2 l.l there stays a number
	struct
	{
		f32 a0, k[3];
		u32 clr;
		u8 want[3];
	} big[] = {
		{ 0x1.199614p-126f, { 0, 0x1.2cda6ap+123f, 0 }, 0x0A0120, { 43, 3, 141 } },//k1
		{ 0x1.96c78ap-126f, { 0, 0, 0x1.58fe0ap+119f }, 0x081319, { 50, 120, 159 } },//k2
		{ 0x1.075ee8p-125f, { 0x1.f71b64p+126f, 0, 0x1.ad5166p+118f }, 0x06100C, { 49, 134, 99 } },//k0k2
		{ 0x1.8b166p-126f, { 0x1p+127f, 0, 0 }, 0x0A140E, { 122, 247, 173 } },//exact
		{ 0x1.6a7146p-126f, { 0, 0x1.cf4a98p+124f, 0 }, 0x120A16, { 101, 55, 124 } },//k1ovf
		{ 0x1.e7ddb6p-126f, { 0x1.845f5cp+127f, 0, 0 }, 0x160E08, { 221, 141, 79 } },//ho1 0
		{ 0x1.2f51dap-126f, { 0x1.bd384cp+127f, 0, 0 }, 0x0F0418, { 81, 20, 131 } },//ho1 4
		{ 0x1.95632p-125f, { 0x1.c64afap+127f, 0, 0 }, 0x020106, { 27, 13, 84 } },//ho1 8
		{ 0x1.a682bp-124f, { 0, 0, 0x1.4e56f2p+120f }, 0x14070A, { 255, 185, 255 } },//ho1 12
		{ 0x1p+100f, { 0x1.b33334p+126f, 0, 0 }, 0x03091B, { 0, 0, 0 } },//ho1 16
	};
	xf_u(XF_AMBIENT0, 0x000000FF);
	for (auto& b : big)
	{
		light(0, b.clr << 8 | 0xFF, { b.a0, 0, 0 }, { b.k[0], b.k[1], b.k[2] }, { 10, 10, 10 }, { 0, 0.6f, 0.8f });
		for (u32 c = 0; c < 3; c++)
			CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT, 0, c), b.want[c], 0);
	}
	//the unit's corners : a product at 2^127 is inf , a sum isn't ; 1/x wraps , 1/inf is 2^128 ; 1/sqrt(inf) is 2^-64
	//(lb1301 L7 : a light at 1e20 , l.l overflows)
	CHECK(isinf(xl_mul(0x1p64f, 0x1.8p63f)));
	CHECK(xl_mul(0x1p63f, 0x1.8p63f) == 0x1.8p126f);
	CHECK(xl_add(0x1p126f, 0x1p126f) == 0x1p127f);
	CHECK(xl_rcp(INFINITY) == 0x1p128);
	CHECK(xl_rcp(0x1p127f) == 0x1.ffep128);
	CHECK(xl_rcp(0x1p126f) == 0);
	CHECK(xl_rsq(INFINITY) == 0x1p-64f);
	CHECK(xl_mulw(0x1p-126f, 0x1p128) == 4);
}

#define TG_STQ 2
#define TG_ABC1 4
#define TG_TYPE(t) ((t) << 4)
#define TG_ROW(r) ((r) << 7)
#define TG_EMB(src, l) ((src) << 12 | (l) << 15)

//a light's denominator of 0 (pin r4 lZ / lE : spot , k 0) : no special case , 1/0 is 0x1.ffep126 ; 1/sqrt(0) 0x1.6ap63 , a
//sum that cancels under 2^-126 is +0 ; a0 2^-126 over k 0 is a factor of 2 (2 - 2^-11 , cut)
static void t_light_zero()
{
	base();
	xf_u(XF_MATERIAL0, 0xFFFFFFFF);
	xf_u(XF_AMBIENT0, 0x000000FF);
	CHECK(xl_rcp(0.0f) == 0x1.ffep126);
	CHECK(xl_rcp(-0.0f) == -0x1.ffep126);
	CHECK(xl_rsq(0.0f) == 0x1.6ap63f);
	f32 z = xl_add(0x1.8p-126f, -0x1p-125f);
	CHECK(z == 0 && !signbit(z));
	CHECK(xl_add(0x1p-126f, 0x1p-126f) == 0x1p-125f);
	//64 c 2 : 128 , (128 + 1) 255 >> 8
	light(0, 0x40404040, { 0x1p-126f, 0, 0 }, { 0, 0, 0 }, { 0, 0, 10 }, { 0, 0, 1 });
	CHECK_NEAR(lit(CC_LIGHT | CC_L(0) | CC_ATTN | CC_SPOT), 128, 0);
}

//XF_CLIP_DISABLE : bit 1 draws what the view volume test drops unclipped , bit 0 doesn't clip what it keeps (pin r4)
static void t_clip_dis()
{
	base();
	gxt_bp(BP_LINE_PT, 6 | 6 << 8);
	gxt_flush();
	//beyond x > w : dropped , w/ bit 1 the whole triangle , its su clamped
	std::vector<gx_vtx> far = { vx(1.5f, 0), vx(3, 0), vx(3, 0.5f) };
	draw(GX_PRIM_TRIS, far);
	CHECK_EQ(cap.size(), 0);
	xf_u(XF_CLIP_DISABLE, 2);
	gxt_flush();
	draw(GX_PRIM_TRIS, far);
	CHECK(cap.size() == 1 && cap[0].v[0].x == SUX(1.5f) && cap[0].v[1].x == GX_SU_MAX);
	//bit 0 alone : still dropped
	xf_u(XF_CLIP_DISABLE, 1);
	gxt_flush();
	draw(GX_PRIM_TRIS, far);
	CHECK_EQ(cap.size(), 0);
	//across the guard band (x 2w) : clipped , w/ bit 0 one triangle to x 4 ndc (clamped)
	std::vector<gx_vtx> gb = { vx(0, 0), vx(4, 0), vx(0, 0.5f) };
	draw(GX_PRIM_TRIS, gb);
	CHECK(cap.size() == 1 && cap[0].v[1].x == GX_SU_MAX);
	xf_u(XF_CLIP_DISABLE, 0);
	gxt_flush();
	draw(GX_PRIM_TRIS, gb);
	CHECK(cap.size() >= 1);
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
			CHECK(t.v[i].x <= 1302 * 12 + 1);
	//a line w/ both ends past the guard band , a point outside : dropped , drawn w/ bit 1
	std::vector<gx_vtx> ln = { vx(2.5f, 0), vx(3, 0.5f) };
	draw(GX_PRIM_LINES, ln);
	CHECK_EQ(cap.size(), 0);
	draw(GX_PRIM_POINTS, { vx(2.5f, 0) });
	CHECK_EQ(cap.size(), 0);
	xf_u(XF_CLIP_DISABLE, 2);
	gxt_flush();
	draw(GX_PRIM_LINES, ln);
	CHECK_EQ(cap.size(), 2);
	draw(GX_PRIM_POINTS, { vx(2.5f, 0) });
	CHECK_EQ(cap.size(), 2);
	xf_u(XF_CLIP_DISABLE, 0);
	gxt_bp(BP_LINE_PT, 0);
	gxt_flush();
}

//a vertex w/o color 0 reads the 16th colored vertex back (a ring , pin r3 item 34) , the fifo reset starts it over ; a
//normal / texcoord that isn't there is the last one loaded (pin r3 h15)
static void t_stale()
{
	base();
	std::vector<gx_vtx> v;
	for (u32 i = 0; i < 21; i++)
	{
		v.push_back(vx(0.1f * (i % 3), 0.1f * (i % 3 == 2)));
		v.back().clr[0][0] = (u8)(10 + i);
	}
	//21 colored vertices : wp 5 , ring[5] is vertex 5 (the 16th back)
	draw(GX_PRIM_TRIS, v);
	xf_u(XF_INVTXSPEC, 0);
	gxt_cp(CPR_VCD_LO, 1 << 9);
	gxt_cp(CPR_VCD_HI, 0);
	gxt_flush();
	std::vector<gx_vtx> u = { vx(0, 0), vx(0.1f, 0), vx(0.1f, 0.1f) };
	for (auto& x : u)
	{
		x.clr[0][0] = 0;
		memset(x.nrm, 0, sizeof(x.nrm));
	}
	draw(GX_PRIM_TRIS, u);
	CHECK(cap.size() == 1 && cap[0].v[0].clr[0][0] == 10 + 5 && cap[0].v[2].clr[0][0] == 10 + 5);
	xf_fifo_reset();//what the fifo reset (PI 0x3018) does to the xf
	draw(GX_PRIM_TRIS, u);
	CHECK(cap.size() == 1 && cap[0].v[0].clr[0][0] == 10 + 16);
	//texgen 0 from the normal , 1 from tex0 : w/o them the vertices get what the last draw loaded
	base();
	mtx_ident(3);
	xf_u(XF_MATIDX_A, 3 << 6 | 3 << 12);
	xf_u(XF_TEXGEN, TG_ROW(1));
	xf_u(XF_TEXGEN + 1, TG_ROW(5));
	for (auto& x : u)
	{
		x.nrm[0] = 0.5f;
		x.tex[0][0] = 0.25f;
		x.tex[0][1] = 0.5f;
	}
	std::vector<gx_vtx> w = u;
	for (auto& x : w)
	{
		memset(x.nrm, 0, sizeof(x.nrm));
		memset(x.tex, 0, sizeof(x.tex));
	}
	xf_u(XF_NUM_TEXGENS, 2);
	gxt_flush();
	draw(GX_PRIM_TRIS, u);
	std::vector<gx_tri> ref = cap;
	gxt_cp(CPR_VCD_LO, 1 << 9 | 1 << 13);
	gxt_cp(CPR_VCD_HI, 0);
	gxt_flush();
	draw(GX_PRIM_TRIS, w);
	CHECK(ref.size() == 1 && cap.size() == 1 && ref[0].v[1].tex[0][0] > 0.4f && ref[0].v[1].tex[1][1] > 0.4f);
	if (ref.size() == 1 && cap.size() == 1)
		CHECK(!memcmp(ref[0].v[1].tex, cap[0].v[1].tex, sizeof(ref[0].v[1].tex)));
}

//LOAD_XF into the matrix memory (0x000 - 0x0FF) : word pairs at (a & ~3) + 2k , an odd last word dropped (pin r4 race)
static void t_xf_pairs()
{
	base();
	u32 z[16] = {};
	gxt_xf(0x40, 16, z);
	gxt_xf(0x400, 3, z);
	u32 w[5] = { 1, 2, 3, 4, 5 };
	gxt_xf(0x41, 1, w);//lost
	gxt_xf(0x46, 2, w);//0x44 0x45
	gxt_xf(0x48, 5, w);//0x48 - 0x4B , 5 dropped
	gxt_xf(0x400, 1, w + 2);//normals : single words
	gxt_xf(0x401, 1, w + 3);
	gxt_flush();
	static const u32 want[16] = { 0, 0, 0, 0, 1, 2, 0, 0, 1, 2, 3, 4, 0, 0, 0, 0 };
	for (u32 i = 0; i < 16; i++)
		CHECK_EQ(gx_xf.mem[0x40 + i], want[i]);
	CHECK(gx_xf.mem[0x400] == 3 && gx_xf.mem[0x401] == 4);
}

static const gx_tri* tg_draw(u32 ntex, std::vector<gx_vtx> v)
{
	xf_u(XF_NUM_TEXGENS, ntex);
	gxt_flush();
	draw(GX_PRIM_TRIS, v);
	if (cap.size() != 1)
	{
		fails++;
		printf("FAIL texgen : %u triangles\n", (u32)cap.size());
		return 0;
	}
	return &cap[0];
}

static void t_texgen()
{
	base();
	//tex matrix 30 : s = 2x + 0.25 , t = 3y + z , q = x + y + z + 1
	xf_f(30 * 4, { 2, 0, 0, 0.25f, 0, 3, 1, 0, 1, 1, 1, 1 });
	xf_u(XF_MATIDX_A, 30 << 6 | 30 << 12);
	std::vector<gx_vtx> v = { vx(0.5f, 0.25f, 0.125f), vx(0, 0.5f), vx(0.5f, 0.5f) };
	v[0].nrm[0] = 0.25f;
	v[0].nrm[1] = -1;
	v[0].nrm[2] = 0.5f;
	v[0].tex[1][0] = 0.75f;
	v[0].tex[1][1] = 2;
	//pos , ab11 (z -> 1) , st : s = 1.25 , t = 0.75 + 1 , q = 1
	xf_u(XF_TEXGEN, TG_ROW(0));
	const gx_tri* t = tg_draw(1, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][0], 1.25f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][1], 1.75f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][2], 1, 0);
		CHECK_NEAR(t->v[0].tex[1][0], 0, 0);
	}
	//abc1 , stq : t = 0.875 , q = 1.875
	xf_u(XF_TEXGEN, TG_ROW(0) | TG_ABC1 | TG_STQ);
	t = tg_draw(1, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][1], 0.875f / 1.875f, 1e-6f);//the xf divides
		CHECK_NEAR(t->v[0].tex[0][2], 1.875f, 1e-6f);
	}
	//normal (object space) , abc1 : s = 0.75 , t = -2.5
	xf_u(XF_TEXGEN, TG_ROW(1) | TG_ABC1);
	t = tg_draw(1, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][0], 0.75f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][1], -2.5f, 1e-6f);
	}
	//tex1 into texgen 1 (its matrix from the reg , 30) : (s t 1 1) -> s = 1.75 , t = 7
	xf_u(XF_TEXGEN, 0);
	xf_u(XF_TEXGEN + 1, TG_ROW(5 + 1) | TG_ABC1 | TG_STQ);
	t = tg_draw(2, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[1][0], 1.75f / 4.75f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][1], 7 / 4.75f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][2], 4.75f, 1e-6f);
	}
	//texmtx index from the vertex (vcd bit 1 + coord) : texgen 1 w/ matrix 33 (scale 0.5)
	xf_f(33 * 4, { 0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 1, 0 });
	gxt_cp(CPR_VCD_LO, VCD_LO_ALL | 1 << 2);
	for (auto& x : v)
		x.texmtx[1] = 33;
	t = tg_draw(2, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[1][0], 0.375f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][1], 1, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][2], 1, 1e-6f);
	}
	gxt_cp(CPR_VCD_LO, VCD_LO_ALL);
	//color texgens : (r g 1) of the lit channel 0 / 1
	v[0].clr[0][0] = 51;
	v[0].clr[0][1] = 102;
	v[0].clr[1][0] = 255;
	v[0].clr[1][1] = 0;
	xf_u(XF_NUM_COLORS, 2);
	xf_u(XF_COLOR_CTRL0 + 1, 1);
	xf_u(XF_TEXGEN, TG_TYPE(2) | TG_ROW(2));
	xf_u(XF_TEXGEN + 1, TG_TYPE(3) | TG_ROW(2));
	t = tg_draw(2, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][0], 0.2f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][1], 0.4f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][2], 1, 0);
		CHECK_NEAR(t->v[0].tex[1][0], 1, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][1], 0, 1e-6f);
	}
	//color texgens : c f32(1 / 255) cut to 24 bits , what the setup sees (s 2^20) is (c 0x808081) >> 11 (pin/xf ctg on a
	//wii : every c)
	xf_u(XF_NUM_COLORS, 1);
	xf_u(XF_TEXGEN, TG_TYPE(2) | TG_ROW(2));
	for (u32 c = 0; c < 256; c += 3)
	{
		for (auto& x : v)
			x.clr[0][0] = x.clr[0][1] = (u8)c;
		t = tg_draw(1, v);
		if (t)
		{
			CHECK_EQ((u32)(t->v[0].tex[0][0] * 1048576.0f), (u32)(((u64)c * 0x808081) >> 11));
			CHECK_EQ((u32)(t->v[0].tex[0][1] * 1048576.0f), (u32)(((u64)c * 0x808081) >> 11));
		}
	}
	for (auto& x : v)
		x.clr[0][0] = x.clr[0][1] = 255;
	xf_u(XF_NUM_COLORS, 2);
	//emboss : texgen 1 = texgen 0 + (l.b , l.t) , light 3 far along +x , b (0.5 0 0) , t (0 0 1)
	light(3, 0, { 1, 0, 0 }, { 1, 0, 0 }, { 1e5f, 0, 0 }, { 0, 0, 1 });
	for (auto& x : v)
	{
		x.bin[0] = 0.5f;
		x.tan[2] = 1;
	}
	xf_u(XF_TEXGEN, TG_ROW(0));
	xf_u(XF_TEXGEN + 1, TG_TYPE(1) | TG_EMB(0, 3));
	t = tg_draw(2, v);
	if (t)
	{
		//the 12 bit l.b / |l| : 0.5 (1 - 2^-12) , l.t : the vertex is 0.125 above the light , 1.2e-6
		CHECK_NEAR(t->v[0].tex[1][0], 1.25f + 0.5f * 4095 / 4096, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][1], 1.75f, 2e-6f);
		CHECK_NEAR(t->v[0].tex[1][2], 1, 0);
	}
	//a source w/ a q (1.875) : s t as they come , not divided , q is 1
	xf_u(XF_TEXGEN, TG_ROW(0) | TG_ABC1 | TG_STQ);
	t = tg_draw(2, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][2], 1.875f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][0], 1.25f + 0.5f * 4095 / 4096, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][1], 0.875f, 2e-6f);
		CHECK_NEAR(t->v[0].tex[1][2], 1, 0);
	}
	//an emboss before a regular texgen : the embosses come out in the last slots , the emboss's own slot is its row as a
	//2 row regular one (tex1 , matrix 30 : (1.75 7)) , slot 2's own regular path (pos , matrix 0) is gone (pin/xf on a wii)
	xf_u(XF_TEXGEN, TG_ROW(0));
	xf_u(XF_TEXGEN + 1, TG_TYPE(1) | TG_ROW(6) | TG_STQ | TG_EMB(0, 3));
	xf_u(XF_TEXGEN + 2, TG_ROW(0));
	t = tg_draw(3, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][0], 1.25f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][0], 1.75f, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][1], 7, 1e-5f);
		CHECK_NEAR(t->v[0].tex[1][2], 1, 0);
		CHECK_NEAR(t->v[0].tex[2][0], 1.25f + 0.5f * 4095 / 4096, 1e-6f);
		CHECK_NEAR(t->v[0].tex[2][1], 1.75f, 2e-6f);
		CHECK_NEAR(t->v[0].tex[2][2], 1, 0);
	}
	xf_u(XF_TEXGEN + 2, 0);
	//dual tex : post matrix 2 (rows at 0x508) s' = 0.5 s + 0.125 , t' = t + q , q' = 2 , optional normalize
	xf_u(XF_DUALTEX, 1);
	xf_f(XF_POST_MTX + 8, { 0.5f, 0, 0, 0.125f, 0, 1, 1, 0, 0, 0, 0, 2 });
	xf_u(XF_POST, 2);
	xf_u(XF_TEXGEN, TG_ROW(0));
	t = tg_draw(1, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][0], 0.75f / 2, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][1], 2.75f / 2, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][2], 2, 0);
	}
	//normalized first : (1.25 1.75 1) 1/sqrt(5.625) , 12 bits of it : 3454/8192
	xf_u(XF_POST, 2 | 0x100);
	t = tg_draw(1, v);
	if (t)
	{
		f32 l = 3454 / 8192.0f;
		CHECK_NEAR(t->v[0].tex[0][0], (0.5f * 1.25f * l + 0.125f) / 2, 1e-6f);
		CHECK_NEAR(t->v[0].tex[0][1], (1.75f + 1) * l / 2, 1e-6f);
	}
	//texgens past XF_NUM_TEXGENS are 0
	CHECK_NEAR(cap[0].v[0].tex[1][0], 0, 0);
	//emboss takes its source before the post transform
	xf_u(XF_POST, 2);
	t = tg_draw(2, v);
	if (t)
	{
		CHECK_NEAR(t->v[0].tex[0][0], 0.75f / 2, 1e-6f);
		CHECK_NEAR(t->v[0].tex[1][0], 1.25f + 0.5f * 4095 / 4096, 1e-6f);
	}
	//2 rows : one texgen , no color channel , no color or normal in the vertex : s t as they are , anything else :
	//times rcp(1) (pin/xf rcp r1 on a wii) . dual (q row 1) and the texcoord count don't matter
	xf_u(XF_DUALTEX, 0);
	xf_f(30 * 4, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 });
	v[0].tex[0][0] = 0.25f;
	v[0].tex[0][1] = 3;
	xf_u(XF_TEXGEN, TG_ROW(5));
	xf_u(XF_TEXGEN + 1, TG_ROW(5));
	xf_u(XF_NUM_COLORS, 0);
	xf_f(XF_POST_MTX, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 });
	for (u32 i = 0; i < 7; i++)
	{
		//1 : 2 texgens , 2 : 3 rows , 3 : a normal , 4 : a color channel , 5 : dual , 6 : 2 texcoords
		xf_u(XF_INVTXSPEC, i == 3 ? 0x14 : i == 6 ? 0x20
		                                          : 0x10);
		xf_u(XF_TEXGEN, TG_ROW(5) | (i == 2 ? TG_STQ | TG_ABC1 : 0));
		xf_u(XF_NUM_COLORS, i == 4);
		xf_u(XF_DUALTEX, i == 5);
		xf_u(XF_POST, 0);
		t = tg_draw(i == 1 ? 2 : 1, v);
		bool r = i >= 1 && i <= 4;
		if (t)
		{
			CHECK(t->v[0].tex[0][0] == (r ? 0.25f * (f32)RCP1 : 0.25f));
			CHECK(t->v[0].tex[0][1] == (r ? 3 - 1 / 4194304.0f : 3.0f));
		}
	}
	xf_u(XF_DUALTEX, 0);
	xf_u(XF_NUM_COLORS, 1);
	xf_u(XF_INVTXSPEC, 0);
}

static void t_line_point()
{
	base();
	//4 pixel wide (24/6) horizontal line ndc (-0.5 , 0) .. (0.5 , 0) : window 502 .. 822 (- 1/12) at y 582 , +-2 px in y
	gxt_bp(BP_LINE_PT, 24 | 5 << 16);
	gxt_bp(BP_TC_SCALE, 1 << 18);
	xf_u(XF_NUM_TEXGENS, 2);
	xf_u(XF_TEXGEN, TG_ROW(5));
	xf_u(XF_TEXGEN + 1, TG_ROW(5));
	xf_f(0, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 });
	gxt_flush();
	std::vector<gx_vtx> v = { vx(-0.5f, 0), vx(0.5f, 0) };
	draw(GX_PRIM_LINES, v);
	CHECK_EQ(cap.size(), 2);
	s32 ymin = 1 << 30, ymax = -ymin, xmin = ymin, xmax = ymax;
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
		{
			const gx_svtx& s = t.v[i];
			ymin = s.y < ymin ? s.y : ymin;
			ymax = s.y > ymax ? s.y : ymax;
			xmin = s.x < xmin ? s.x : xmin;
			xmax = s.x > xmax ? s.x : xmax;
			//texcoord 0 has the offset (1) on s on the + side (x major , dx > 0) , texcoord 1 doesn't , t never
			CHECK_NEAR(s.tex[0][0], s.y > 582 * 12 ? 1.0f : 0.0f, 0);
			CHECK_NEAR(s.tex[0][1], 0, 0);
			CHECK_NEAR(s.tex[1][0], 0, 0);
		}
	CHECK_EQ(ymin, 580 * 12);
	CHECK_EQ(ymax, 584 * 12);
	CHECK_EQ(xmin, 502 * 12);
	CHECK_EQ(xmax, 822 * 12 - 1);
	CHECK_NEAR((f32)area_sum(), 2.0f * (320 * 12 - 1) * 4 * 12, 0);
	//the other way : the - side ; y major , su dy < 0 (ndc y up) : the + side (x) , dy > 0 the - side
	struct
	{
		f32 x0, y0, x1, y1;
		bool ymaj, plus;
	} lc[3] = { { 0.5f, 0, -0.5f, 0, false, false }, { 0, 0.5f, 0, -0.5f, true, false }, { 0, -0.5f, 0, 0.5f, true, true } };
	for (u32 k = 0; k < 3; k++)
	{
		draw(GX_PRIM_LINES, { vx(lc[k].x0, lc[k].y0), vx(lc[k].x1, lc[k].y1) });
		CHECK_EQ(cap.size(), 2);
		for (auto& t : cap)
			for (u32 i = 0; i < 3; i++)
			{
				const gx_svtx& s = t.v[i];
				bool pl = lc[k].ymaj ? s.x > 662 * 12 : s.y > 582 * 12;
				CHECK_NEAR(s.tex[0][0], pl == lc[k].plus ? 1.0f : 0.0f, 0);
				CHECK_NEAR(s.tex[0][1], 0, 0);
			}
	}
	//sel 6 and 7 : 1 like 5
	gxt_bp(BP_LINE_PT, 24 | 7 << 16);
	gxt_flush();
	draw(GX_PRIM_LINES, v);
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
			CHECK_NEAR(t.v[i].tex[0][0], t.v[i].y > 582 * 12 ? 1.0f : 0.0f, 0);
	//field aspect : x major lines half as tall
	gxt_bp(BP_LINE_PT, 24 | 1 << 22);
	gxt_flush();
	draw(GX_PRIM_LINES, v);
	CHECK_NEAR((f32)area_sum(), 2.0f * (320 * 12 - 1) * 2 * 12, 0);
	//y major : widened in x , 1 pixel (6)
	gxt_bp(BP_LINE_PT, 6);
	gxt_flush();
	draw(GX_PRIM_LINES, { vx(0, -0.5f), vx(0.1f, 0.5f) });
	CHECK_EQ(cap.size(), 2);
	CHECK_NEAR((f32)area_sum(), 2.0f * (240 * 12 - 1) * 1 * 12, 0);
	//a line through the near plane is cut
	persp();
	gxt_flush();
	draw(GX_PRIM_LINES, { vx(0, 0, -2), vx(0, 0.5f, 0) });
	CHECK_EQ(cap.size(), 2);
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
			CHECK(t.v[i].w >= 1 - 1e-5f);
	ortho();
	//2 pixel point (12/6) at ndc (0 0) : [661 , 663]^2 , point offsets 1/2 (sel 4) on coord 1 only
	gxt_bp(BP_LINE_PT, 12 << 8 | 4 << 19);
	gxt_bp(BP_TC_SCALE + 2, 1 << 19);
	gxt_flush();
	gx_vtx p = vx(0, 0);
	p.tex[0][0] = p.tex[0][1] = 0.25f;
	draw(GX_PRIM_POINTS, { p });
	CHECK_EQ(cap.size(), 2);
	for (auto& t : cap)
		for (u32 i = 0; i < 3; i++)
		{
			const gx_svtx& s = t.v[i];
			CHECK(s.x == 661 * 12 || s.x == 663 * 12);
			CHECK(s.y == 581 * 12 || s.y == 583 * 12);
			CHECK_NEAR(s.tex[1][0], s.x > 662 * 12 ? 0.75f : 0.25f * (f32)RCP1, 0);
			CHECK_NEAR(s.tex[1][1], s.y > 582 * 12 ? 0.75f : 0.25f * (f32)RCP1, 0);
			CHECK_NEAR(s.tex[0][0], 0.25f * (f32)RCP1, 0);
		}
	CHECK_NEAR((f32)area_sum(), 2.0f * 24 * 24, 0);
	//as (top left , top right , bottom left) (top right , bottom left , bottom right)
	if (cap.size() == 2)
	{
		CHECK(cap[0].v[0].x == 661 * 12 && cap[0].v[0].y == 581 * 12);
		CHECK(cap[0].v[2].x == 661 * 12 && cap[0].v[2].y == 583 * 12);
		CHECK(cap[1].v[0].x == 663 * 12 && cap[1].v[0].y == 581 * 12);
		CHECK(cap[1].v[2].x == 663 * 12 && cap[1].v[2].y == 583 * 12);
	}
	//the field aspect does nothing to a point
	gxt_bp(BP_LINE_PT, 12 << 8 | 1 << 22);
	gxt_flush();
	draw(GX_PRIM_POINTS, { p });
	CHECK_NEAR((f32)area_sum(), 2.0f * 24 * 24, 0);
	//a point outside the near/far range is dropped
	draw(GX_PRIM_POINTS, { vx(0, 0, 2) });
	CHECK_EQ(cap.size(), 0);
}

//--xf-fast (neon on arm) vs the hw's arithmetic , random states : the same triangles , near the same values . what
//sits on a clip plane or has next to no area can go either way , a few draws
static u32 fr_ = 1;
static f32 fr(f32 lo, f32 hi)
{
	fr_ = fr_ * 1664525 + 1013904223;
	return lo + (hi - lo) * (f32)(fr_ >> 8) / 16777216.0f;
}
static u32 fn(u32 n)
{
	return (u32)fr(0, (f32)n - 0.001f);
}
//a random transform , lights and texgens
static void fast_state(u32* pnc, u32* pnt)
{
	base();
	bool pe = fn(3) != 0;
	if (pe)
		persp();
	u32 pn = fn(3) * 3, tn = 30 + fn(4) * 3;
	for (u32 r = 0; r < 3; r++)
	{
		xf_f((pn + r) * 4, { fr(-1, 1), fr(-1, 1), fr(-1, 1), r == 2 && pe ? fr(-3, -1.5f) : fr(-0.3f, 0.3f) });
		xf_f((tn + r) * 4, { fr(-2, 2), fr(-2, 2), fr(-2, 2), r == 2 ? fr(4, 6) : fr(-1, 1) });
		xf_f(XF_POST_MTX + (6 + r) * 4, { fr(-1, 1), fr(-1, 1), fr(-1, 1), r == 2 ? 9.0f : fr(-1, 1) });
		xf_f(XF_POST_MTX + (61 + r) * 4, { r == 0 ? 1.0f : 0, r == 1 ? 1.0f : 0, r == 2 ? 1.0f : 0, 0 });
		xf_f(XF_NRM_MTX + (pn + r) * 3, { fr(-1, 1), fr(-1, 1), fr(-1, 1) });
	}
	xf_u(XF_MATIDX_A, pn | tn << 6 | tn << 12 | tn << 18 | tn << 24);
	xf_u(XF_MATIDX_B, 0);
	for (u32 i = 0; i < 8; i++)
	{
		u32 b = XF_LIGHTS + i * 16;
		xf_u(b + 3, fn(65536) << 16 | fn(65536));
		xf_f(b + 4, { fr(-0.5f, 1), fr(-1, 2), fr(0, 2), fr(0.5f, 2), fr(0, 1), fr(0, 1) });
		xf_f(b + 10, { fr(-5, 5), fr(-5, 5), fr(-5, 5), fr(-1, 1), fr(-1, 1), fr(-1, 1) });
	}
	u32 nc = *pnc = fn(3), nt = *pnt = fn(5);
	xf_u(XF_NUM_COLORS, nc);
	for (u32 c = 0; c < 2; c++)
	{
		xf_u(XF_COLOR_CTRL0 + c, fn(0x8000));
		xf_u(XF_ALPHA_CTRL0 + c, fn(0x8000));
		xf_u(XF_AMBIENT0 + c, fn(65536) << 16 | fn(65536));
		xf_u(XF_MATERIAL0 + c, fn(65536) << 16 | fn(65536));
	}
	xf_u(XF_NUM_TEXGENS, nt);
	xf_u(XF_DUALTEX, fn(3) != 0);
	for (u32 i = 0; i < nt; i++)
	{
		u32 ty = fn(5), row = fn(13);
		xf_u(XF_TEXGEN + i, ty == 2 || ty == 3 ? ty << 4 | 2 << 7 : row << 7 | fn(4) << 1);
		xf_u(XF_POST + i, fn(2) ? 61 : 6 | fn(2) << 8);
	}
}

static void t_fast()
{
	u32 odd = 0, tris = 0, clipped = 0, badc = 0, bad[4] = {}, cv = 0, badv = 0;
	f32 worst[4] = {};
	bool was = gc_cfg.xf_fast;
	for (u32 n = 0; n < 1500; n++)
	{
		u32 nc, nt;
		fast_state(&nc, &nt);
		gxt_bp(BP_GENMODE, fn(3) << 14);
		gxt_flush();
		std::vector<gx_vtx> v;
		u32 nv = 3 + fn(21);
		for (u32 k = 0; k < nv; k++)
		{
			gx_vtx x = vx(fr(-0.5f, 0.5f), fr(-0.5f, 0.5f), fr(-0.3f, 0.3f));
			for (u32 j = 0; j < 3; j++)
			{
				x.nrm[j] = fr(-1, 1);
				x.bin[j] = fr(-1, 1);
				x.tan[j] = fr(-1, 1);
			}
			for (u32 j = 0; j < 8; j++)
			{
				x.clr[j >> 2][j & 3] = (u8)fn(256);
				x.tex[j][0] = fr(-2, 2);
				x.tex[j][1] = fr(-2, 2);
			}
			v.push_back(x);
		}
		u32 prim = fn(3) == 0 ? GX_PRIM_TRIS : fn(2) ? GX_PRIM_STRIP
		                                             : GX_PRIM_FAN;
		std::vector<gx_tri> r[2];
		u64 c0 = gx_stats.tris_clip;
		for (u32 f = 0; f < 2; f++)
		{
			xf_term();
			gc_cfg.xf_fast = f;
			xf_init();
			draw(prim, v);
			r[f] = cap;
		}
		if (r[0].size() != r[1].size())
		{
			odd++;
			continue;
		}
		//a clipped polygon can start at another vertex (one on a plane , by a rounding) : its area then
		if (gx_stats.tris_clip != c0)
		{
			f64 s[2] = {};
			for (u32 f = 0; f < 2; f++)
				for (const gx_tri& t : r[f])
					s[f] += (f64)std::abs(area(t));
			clipped++;
			badc += fabs(s[0] - s[1]) > 2000 + s[0] * 1e-3;
			//the vertices that are in the same place in both , old and new : their colors and texcoords
			for (u32 i = 0; i < r[0].size() * 3; i++)
			{
				const gx_svtx &a = r[0][i / 3].v[i % 3], &b = r[1][i / 3].v[i % 3];
				if (abs(a.x - b.x) > 1 || abs(a.y - b.y) > 1 || !(fabsf(a.w - b.w) <= a.w * 1e-3f))
					continue;
				bool ok = true;
				for (u32 j = 0; j < nc * 4; j++)
					ok = ok && fabsf(a.clr[j >> 2][j & 3] - b.clr[j >> 2][j & 3]) <= 8;
				for (u32 j = 0; j < nt * 3; j++)
				{
					f32 g = a.tex[j / 3][j % 3];
					ok = ok && fabsf(g - b.tex[j / 3][j % 3]) <= (fabsf(g) + 1) * 0.01f;
				}
				cv++;
				badv += !ok;
			}
			continue;
		}
		tris += (u32)r[0].size();
		for (u32 i = 0; i < r[0].size(); i++)
			for (u32 k = 0; k < 3; k++)
			{
				const gx_svtx &a = r[0][i].v[k], &b = r[1][i].v[k];
				f32 e[4] = { (f32)std::max(abs(a.x - b.x), abs(a.y - b.y)), 0, 0, fabsf(a.z - b.z) };
				for (u32 j = 0; j < nc * 4; j++)
					e[1] = std::max(e[1], fabsf(a.clr[j >> 2][j & 3] - b.clr[j >> 2][j & 3]));
				for (u32 j = 0; j < nt * 3; j++)
				{
					f32 g = a.tex[j / 3][j % 3], q = fabsf(g - b.tex[j / 3][j % 3]) / (fabsf(g) + 1);
					e[2] = std::max(e[2], q == q ? q : 1e9f);
				}
				static const f32 lim[4] = { 1, 6, 0.008f, 64 };//texcoords : the hw normalizes w/ a 12 bit table
				for (u32 j = 0; j < 4; j++)
				{
					worst[j] = std::max(worst[j], e[j]);
					bad[j] += !(e[j] <= lim[j]);
				}
			}
	}
	xf_term();
	gc_cfg.xf_fast = was;
	xf_init();
	printf("gx_xf fast : %u tris , %u draws w/ other counts , %u clipped (%u off , %u vertices , %u off) , over the limit : su %u color %u tex %u z %u , worst %g %g %g %g\n", tris, odd, clipped, badc, cv, badv, bad[0], bad[1], bad[2], bad[3], worst[0], worst[1], worst[2], worst[3]);
	CHECK(tris > 3000 && odd < 15 && clipped > 100 && badc < 10);
	CHECK(cv > 3000 && badv * 100 <= cv);
	for (u32 j = 0; j < 4; j++)
		CHECK(bad[j] * 500 <= tris);
}

#ifdef __ARM_NEON
//--xf-fast's records (xf_dir.h) of draws in a display list (the vertices in place) , the same through the pipe (loaded as
//they come) , and as triangles : the first two are the same words , the triangles' setup has the same edges and near the
//same colors and depths where they cover something
static std::vector<u32> rec;
static gx_rs rec_rs;
static gx_psink rec_s;
static u32 rec_w[21 + 24 + 8 * 18];
static void rec_put(gx_psink*, u32 nw, u32 p0, u32 p1)
{
	CHECK(rec_w[0] == p0 && rec_w[1] == p1 && nw <= sizeof(rec_w) / 4);
	rec.push_back(nw);
	rec.insert(rec.end(), rec_w, rec_w + nw);
	memset(rec_w, 0xEE, sizeof(rec_w));
}
static gx_psink* rec_begin(const gx_snap* st)
{
	gx_rs_setup(&rec_rs, st);
	rec_s = { &rec_rs, rec_w, 0x55, rec_put };
	return gx_rs_empty(&rec_rs) ? 0 : &rec_s;
}
static void rec_end()
{
}

static void t_dir()
{
	bool was = gc_cfg.xf_fast;
	xf_term();
	gc_cfg.xf_fast = true;
	xf_init();
	gx_backend *old = gx_be, be = be_cap;
	u32 raw = 0, prims = 0, diff = 0, miss = 0, bade = 0, badv = 0, pix = 0, tcs = 0, badt = 0;
	for (u32 n = 0; n < 1200; n++)
	{
		u32 nc, nt;
		fast_state(&nc, &nt);
		if (n & 1)
		{
			//what games mostly do : texcoords from the vertex
			for (u32 i = 0; i < nt; i++)
				xf_u(XF_TEXGEN + i, (5 + (i & 1)) << 7);
			xf_u(XF_COLOR_CTRL0 + 1, 0);
			xf_u(XF_ALPHA_CTRL0 + 1, 0);
		}
		//position , then normal , color 0 , texcoords 0 1 or not
		bool nr = fn(4), cl = fn(4);
		u32 tx = fn(3);
		gxt_cp(CPR_VCD_LO, 1 << 9 | (u32)nr << 11 | (u32)cl << 13);
		gxt_cp(CPR_VCD_HI, tx == 2 ? 5 : tx);
		gxt_cp(CPR_VAT_A + 1, 1 | 4 << 1 | 4 << 10 | 1 << 13 | 5 << 14 | 1 << 21 | 4 << 22 | 1u << 30);
		gxt_cp(CPR_VAT_B + 1, 1 | 4 << 1);
		gxt_bp(BP_SCISSOR_TL, 342 | 342 << 12);
		gxt_bp(BP_SCISSOR_BR, (342 + 527) | (342 + 639) << 12);
		gxt_bp(BP_SCISSOR_OFS, 171 | 171 << 10);
		for (u32 i = 0; i < 16; i++)
			gxt_bp(BP_TC_SCALE + i, 63);
		gxt_bp(BP_GENMODE, fn(3) << 14 | nt | nc << 4);
		gxt_flush();
		static const u32 pr[4] = { GX_PRIM_QUADS, GX_PRIM_TRIS, GX_PRIM_STRIP, GX_PRIM_FAN };
		u32 prim = pr[fn(4)], nv = fn(16) ? 3 + fn(21) : 90 + fn(200);
		std::vector<u32> w;
		for (u32 k = 0; k < nv; k++)
		{
			auto f = [&](f32 v) { u32 x; memcpy(&x, &v, 4); w.push_back(x); };
			f(fr(-0.5f, 0.5f));
			f(fr(-0.5f, 0.5f));
			f(fr(-0.3f, 0.3f));
			for (u32 j = 0; j < 3 && nr; j++)
				f(fr(-1, 1));
			if (cl)
				w.push_back(fn(65536) << 16 | fn(65536));
			for (u32 j = 0; j < tx * 2; j++)
				f(fr(-2, 2));
		}
		//the list
		const u32 dl = 0x00500000;
		u32 nb = 3 + (u32)w.size() * 4, pad = (nb + 31) & ~31u;
		g_w8(dl, (u8)(GXC_DRAW | prim << 3 | 1));
		g_w16(dl + 1, (u16)nv);
		for (u32 i = 0; i < w.size(); i++)
			g_w32(dl + 3 + i * 4, w[i]);
		for (u32 i = nb; i < pad; i++)
			g_w8(dl + i, 0);
		be.pbegin = rec_begin;
		be.pend = rec_end;
		gx_be = &be;
		rec.clear();
		cap.clear();
		u32 l0 = vtx_stats.raw;
		gxt_u8(GXC_CALL_DL);
		gxt_u32(dl);
		gxt_u32(pad);
		gxt_flush();
		gx_tri_flush();
		raw += vtx_stats.raw - l0;
		std::vector<u32> a = rec;
		rec.clear();
		gxt_draw(prim, 1, nv);
		for (u32 x : w)
			gxt_u32(x);
		gxt_flush();
		gx_tri_flush();
		diff += a != rec;
		//the same in pieces : some bytes at a time , raw or loaded
		rec.clear();
		xf_no_raw = fn(2);
		gxt_draw(prim, 1, nv);
		u32 left = 0;
		for (u32 x : w)
		{
			gxt_u32(x);
			if (!left--)
			{
				//(the bursts so far , no padding)
				left = fn(4) ? fn(30) : fn(700);
				gx_sync();
			}
		}
		gxt_flush();
		gx_tri_flush();
		xf_no_raw = false;
		diff += a != rec;
		CHECK_EQ(cap.size(), 0);
		be.pbegin = 0;
		gxt_u8(GXC_CALL_DL);
		gxt_u32(dl);
		gxt_u32(pad);
		gxt_flush();
		gx_tri_flush();
		gx_be = old;
		//each triangle's record , or no pixel
		size_t at = 0;
		for (const gx_tri& t : cap)
		{
			gx_prim p;
			if (!gx_prim_setup(&rec_rs, &t, &p))
				continue;
			const u32* q = at < a.size() ? &a[at + 1] : 0;
			if (q && q[0] == ((u32)p.x0 | (u32)p.y0 << 16) && q[1] == ((u32)p.x1 | (u32)p.y1 << 16) && !memcmp(q + 2, p.e, 9 * 4))
			{
				at += a[at] + 1;
				prims++;
				bade += q[11] >> 24 != p.bias || q[13] != 0x55 || (q[11] & 0x3F) != (p.flags & 0x3F);
				gx_prim o = p;
				memcpy(&o.z, q + 15, 6 * 4);
				memcpy(o.c, q + 21, nc * 48);
				memcpy(o.t, q + 21 + nc * 12, nt * 72);
				o.tk[0] = q[12];
				o.tk[1] = q[14];
				o.flags = q[11] & 0xFFFFFF;
				//a few pixels , not a sliver's (its planes are steep , a slope's last bit shows) . depths : what the weights'
				//cuts (2^-(ex + 10) units) make of each
				if (std::abs(area(t)) < 4000)
					continue;
				f64 zl = 4 + (fabs(t.v[1].z - t.v[0].z) + fabs(t.v[2].z - t.v[0].z)) * 12 * (p.x1 - p.x0 + p.y1 - p.y0 + 4) * ldexp(4, -ilogb((f64)std::abs(area(t))) - 10);
				for (u32 k = 0; k < 8; k++)
				{
					s32 x = p.x0 + (s32)fn((u32)(p.x1 - p.x0 + 1)), y = p.y0 + (s32)fn((u32)(p.y1 - p.y0 + 1)), e[3];
					gx_px_edges(&p, x, y, e);
					if (!gx_px_in(&p, e))
						continue;
					pix++;
					bool b = abs((s32)gx_px_z(&p, x, y) - (s32)gx_px_z(&o, x, y)) > zl;
					for (u32 j = 0; j < nc * 4; j++)
						b = b || abs(gx_px_color(&p, j >> 2, j & 3, x, y) - gx_px_color(&o, j >> 2, j & 3, x, y)) > 2;
					badv += b;
					//texcoords : 2 / 128 of a texel , more where they are large
					for (u32 j = 0; j < nt; j++)
					{
						s32 g[2], h[2];
						gx_px_tc(&p, j, x, y, g);
						gx_px_tc(&o, j, x, y, h);
						tcs++;
						badt += abs(g[0] - h[0]) > 2 + abs(g[0]) / 512 || abs(g[1] - h[1]) > 2 + abs(g[1]) / 512;
					}
				}
				continue;
			}
			for (s32 y = p.y0; y <= p.y1; y++)
				for (s32 x = p.x0; x <= p.x1; x++)
				{
					s32 e[3];
					gx_px_edges(&p, x, y, e);
					miss += gx_px_in(&p, e);
				}
		}
		bade += at != a.size();
	}
	xf_term();
	gc_cfg.xf_fast = was;
	xf_init();
	printf("gx_xf records : %u in place , %u prims , %u differ from the pipe's , %u pixels missed , %u bad words , %u of %u pixels off , %u of %u texcoords\n", raw, prims, diff, miss, bade, badv, pix, badt, tcs);
	CHECK(raw > 300 && prims > 5000 && pix > 5000);
	CHECK_EQ(diff, 0);
	CHECK_EQ(miss, 0);
	CHECK_EQ(bade, 0);
	CHECK_EQ(badv, 0);
	//(steep ones , a q that changes its sign)
	CHECK(tcs > 5000 && badt * 100 <= tcs);
}
#endif

static int gx_xf_tests()
{
	fails = 0;
	be_cap = gx_be_null;
	be_cap.name = "cap";
	be_cap.draw = cap_draw;
	t_ortho();
	t_persp();
	t_matidx();
	t_cull();
	t_assembly();
	t_clip();
	t_light();
	t_light_hw();
	t_light_zero();
	t_texgen();
	t_line_point();
	t_clip_dis();
	t_stale();
	t_xf_pairs();
	t_fast();
#ifdef __ARM_NEON
	t_dir();
#endif
	gxt_mode(true);
	return fails;
}
UNIT_TEST(gx_xf, gx_xf_tests);
