//the clipper backend w/o a core (gx/clipper/ , --clipper-io tape:) : one sequence of draws and bp ops (ram , ci and
//preloaded maps , tlut loads w/ and w/o a conflict , a texture changed w/o and w/ an invalidate , a copy to a texture then
//sampled , an xfb copy + clear w/ z (ZDEAD) , peek / poke , reset) through the sw backend w/ the recorder (sw_gold) and
//through the clipper backend's tape : the same commands and arenas (CMD , DDR) . then the tape's guest ram (MEM) : what
//a draw samples once an epoch , only the lines that changed , a tmem load's source , a copy's destination before it ,
//owned lines skipped , everything again after a reset . and the draws as records (pbegin) : the same tape
#include "unit.h"
#include "gx_util.h"
#include "gc/gc_config.h"
#include "gc/gx/gx.h"
#include "gc/gx/backend.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/sw/sw_gold.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"
#include "gold_read.h"
#include "mdl_suc.h"
#include <memory>
#include <unordered_map>
#include <math.h>
#include <stdio.h>
#include <unistd.h>
#include <vector>

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

#define TEX 0x00700000//rgb565 16x16
#define CI 0x00710000//ci8 16x16
#define PAL 0x00720000//ia8 palette
#define PRE 0x00730000//i8 16x16 , preloaded
#define CPY 0x00740000//efb copy to rgba8 32x32
#define XFB 0x00780000

static gx_backend* be;
static gx_snap S;
static u32 seqc = 0x60000000;
static bool via_rec;

static void bp(u32 r, u32 v)
{
	S.bp[r] = v & 0xFFFFFF;
	S.seq = ++seqc;
}

static void op(u32 r, u32 v)
{
	bp(r, v);
	be->op(&S, r);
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

//p as the record the xf writes , its words
static u32 rec_of(gx_psink* ps, const gx_prim& p)
{
	u32 *w = ps->w, nc = (p.flags >> GX_PF_NCOL_SH) & 3, nt = p.flags & GX_PF_NTEX;
	w[0] = (u32)p.x0 | (u32)p.y0 << 16;
	w[1] = (u32)p.x1 | (u32)p.y1 << 16;
	memcpy(w + 2, p.e, 9 * 4);
	w[11] = (p.flags & 0xFFFFFF) | p.bias << 24;
	w[12] = p.tk[0];
	w[13] = ps->hdr;
	w[14] = p.tk[1];
	memcpy(w + 15, &p.z, 6 * 4);
	memcpy(w + 21, p.c, nc * 48);
	memcpy(w + 21 + nc * 12, p.t, nt * 72);
	return 21 + nc * 12 + nt * 18;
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
	if (!via_rec)
	{
		be->draw(&S, t, 2);
		return;
	}
	//as the xf does (xf/xf_dir.h) , the same records
	gx_psink* ps = be->pbegin(&S);
	for (u32 i = 0; i < 2 && ps; i++)
	{
		gx_prim p;
		if (!gx_prim_setup(ps->rs, &t[i], &p))
			continue;
		ps->put(ps, rec_of(ps, p), (u32)p.x0 | (u32)p.y0 << 16, (u32)p.x1 | (u32)p.y1 << 16);
	}
	if (ps)
		be->pend();
}

static void map(u32 fmt, u32 w, u32 h, u32 pa, bool pre, u32 tl)
{
	bp(BP_TX(BP_TX_MODE0, 0), 0x10);
	bp(BP_TX(BP_TX_IMAGE0, 0), (w - 1) | (h - 1) << 10 | fmt << 20);
	bp(BP_TX(BP_TX_IMAGE1, 0), pre ? 1 << 21 | (pa >> 5) : 0);
	bp(BP_TX(BP_TX_IMAGE2, 0), 0);
	bp(BP_TX(BP_TX_IMAGE3, 0), pa >> 5);
	bp(BP_TX(BP_TX_TLUT, 0), (tl - 0x80000) >> 9);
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
	map(TF_RGB565, 16, 16, TEX, false, 0x80000);
}

static void fill()
{
	u32 rs = 0x7654321;
	for (u32 pa : { TEX, CI, PAL, PRE })
		for (u32 i = 0; i < 512; i += 4)
		{
			rs ^= rs << 13;
			rs ^= rs >> 17;
			rs ^= rs << 5;
			g_w32(pa + i, rs);
		}
}

static void xfb_clear(u32 h)
{
	bp(BP_COPY_SRC, 0);
	bp(BP_COPY_SIZE, 639 | (h - 1) << 10);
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

//the sequence , the same on both backends
static void run()
{
	fill();
	st_default();
	xfb_clear(528);
	rect(10, 10, 200, 150, 0.5f * 0xFFFFFF);
	rect(30, 20, 220, 160, 0.4f * 0xFFFFFF);
	//a texture stage , no texcoord : the record gets one
	bp(BP_GENMODE, S.bp[BP_GENMODE] & ~15u);
	rect(40, 30, 90, 80, 0.3f * 0xFFFFFF);
	bp(BP_GENMODE, S.bp[BP_GENMODE] | 1);
	bp(BP_TLUT_ADDR, PAL >> 5);
	op(BP_TLUT_LOAD, 0 | 16 << 10);
	map(TF_CI8, 16, 16, CI, false, 0x80000);
	rect(100, 100, 300, 250, 0.4f * 0xFFFFFF);
	g_w32(PAL, 0x12345678);
	op(BP_TLUT_LOAD, 0 | 16 << 10);
	rect(120, 90, 330, 260, 0.3f * 0xFFFFFF);
	map(TF_RGB565, 16, 16, TEX, false, 0x80000);
	g_w32(TEX + 64, 0xDEADBEEF);
	rect(0, 300, 100, 400, 0.2f * 0xFFFFFF);
	op(BP_TEX_INVAL, 0);
	rect(200, 300, 300, 400, 0.2f * 0xFFFFFF);
	bp(BP_PRELOAD_ADDR, PRE >> 5);
	bp(BP_PRELOAD_EVEN, 0x2000 >> 5);
	bp(BP_PRELOAD_ODD, 0);
	op(BP_PRELOAD, 8);
	map(TF_I8, 16, 16, 0x2000, true, 0x80000);
	rect(300, 50, 500, 200, 0.6f * 0xFFFFFF);
	be->sync();
	be->peek(60, 60, false);
	be->poke(61, 60, false, 0xFF102030);
	be->poke(61, 60, true, 0x123456);
	be->peek(61, 60, true);
	//copy to a texture , sampled
	bp(BP_COPY_SRC, 40 | 40 << 10);
	bp(BP_COPY_SIZE, 31 | 31 << 10);
	bp(BP_COPY_DST, CPY >> 5);
	bp(BP_COPY_STRIDE, (8 * 64) >> 5);
	op(BP_COPY, 6 << 4);
	st_default();
	map(TF_RGBA8, 32, 32, CPY, false, 0x80000);
	rect(400, 300, 600, 500, 0.05f * 0xFFFFFF);
	xfb_clear(480);
	rect(5, 5, 50, 50, 0.5f * 0xFFFFFF);
	be->sync();
	//reset , the ram texture again
	be->reset();
	st_default();
	rect(5, 5, 70, 70, 0.5f * 0xFFFFFF);
	be->sync();
}

struct cl_rec
{
	u32 type, op, a, n;//MEM : pa , bytes ; CMD : the op
	std::vector<u32> w;
};

static bool load(const char* f, std::vector<cl_rec>* v)
{
	gold_file g;
	if (!gold_open(&g, f))
		return false;
	gold_rec r;
	while (gold_next(&g, &r))
	{
		cl_rec c;
		c.type = r.type;
		c.op = r.type == GV_CMD ? r.w[0] >> 24 : 0;
		c.a = r.n >= 2 ? r.w[0] : 0;
		c.n = r.n >= 2 ? r.w[1] : 0;
		if (r.type == GV_CMD || r.type == GV_DDR)
			c.w.assign(r.w, r.w + r.n);
		if (r.type == GV_END || r.type == GV_SEGINFO)
			c.w.assign(r.w, r.w + r.n);
		v->push_back(c);
	}
	bool ok = !g.err;
	gold_close(&g);
	return ok;
}

//MEM records w/ a byte of [lo , hi) between records a and b
static u32 mems(const std::vector<cl_rec>& v, u32 lo, u32 hi, size_t a = 0, size_t b = ~(size_t)0)
{
	u32 n = 0;
	for (size_t i = a; i < v.size() && i < b; i++)
		n += v[i].type == GV_MEM && v[i].a < hi && lo < v[i].a + v[i].n;
	return n;
}

//the index of the k-th CMD op
static size_t cmd_at(const std::vector<cl_rec>& v, u32 op, u32 k)
{
	for (size_t i = 0; i < v.size(); i++)
		if (v[i].type == GV_CMD && v[i].op == op && !k--)
			return i;
	return v.size();
}

//a draw of more records than a segment holds : all but the last segment say SPLIT
static void t_split()
{
	char f[64], io[80];
	snprintf(f, sizeof(f), "gx_clipper_split_%d.ngv", (int)getpid());
	snprintf(io, sizeof(io), "tape:%s", f);
	const char* io0 = gc_cfg.clipper_io;
	gc_cfg.clipper_io = io;
	be = &gx_be_clipper;
	CHECK(be->init());
	st_default();
	S.seq = ++seqc;
	gx_psink* ps = be->pbegin(&S);
	const u32 N = 120000;
	CHECK(ps);
	gx_tri t;
	for (u32 k = 0; k < 3; k++)
		t.v[k] = V(100 + 8 * (k == 1), 100 + 8 * (k == 2), 0, 0, 0);
	t.flags = 0;
	gx_prim p;
	CHECK(ps && gx_prim_setup(ps->rs, &t, &p));
	for (u32 i = 0; i < N && ps; i++)
		ps->put(ps, rec_of(ps, p), (u32)p.x0 | (u32)p.y0 << 16, (u32)p.x1 | (u32)p.y1 << 16);
	be->pend();
	be->term();
	gc_cfg.clipper_io = io0;
	std::vector<cl_rec> r;
	CHECK(load(f, &r));
	remove(f);
	u32 nseg = 0, prims = 0, draws = 0, split = 0;
	for (const cl_rec& c : r)
		if (c.type == GV_SEGINFO)
		{
			nseg++;
			split += (c.w[1] & GV_SI_SPLIT) != 0;
			prims += c.w[2];
			draws += c.w[3];
		}
	if (nseg < 2 || split != nseg - 1)
		printf("split : %u segments , %u flagged\n", nseg, split);
	CHECK(nseg > 1 && split == nseg - 1);
	CHECK_EQ(prims, N);
	CHECK_EQ(draws, 1);
}

static void t_same(bool compact)
{
	gc_cfg.gx_compact = compact;
	char fg[64], ft[64], ftape[80];
	snprintf(fg, sizeof(fg), "gx_clipper_gold_%d.ngv", (int)getpid());
	snprintf(ft, sizeof(ft), "gx_clipper_tape_%d.ngv", (int)getpid());
	snprintf(ftape, sizeof(ftape), "tape:%s", ft);
	//the recorder
	be = &gx_be_sw;
	gx_be_sw.reset();
	sw_gold_open(fg, 0, 0);
	CHECK(sw_gold);
	run();
	sw_gold_close();
	gx_be_sw.reset();
	//the clipper backend , its tape (init leaves the core reset : no reset() first , as the recorder opened after one)
	const char* io0 = gc_cfg.clipper_io;
	gc_cfg.clipper_io = ftape;
	be = &gx_be_clipper;
	bool ok = gx_be_clipper.init();
	CHECK(ok);
	if (ok)
		run();
	gx_be_clipper.term();
	CHECK((gx_be_clipper.pbegin != 0) == !compact);
	CHECK((gx_be_clipper.cbegin != 0) == compact);
	//again , the draws as records (compact prims : as they are)
	char fr[64];
	snprintf(fr, sizeof(fr), "gx_clipper_rec_%d.ngv", (int)getpid());
	snprintf(ftape, sizeof(ftape), "tape:%s", fr);
	via_rec = !compact;
	ok = gx_be_clipper.init();
	CHECK(ok);
	if (ok)
		run();
	via_rec = false;
	gx_be_clipper.term();
	gc_cfg.clipper_io = io0;
	//an io it doesn't know : init says so
	gc_cfg.clipper_io = "usb";
	CHECK(!gx_be_clipper.init());
	gx_be_clipper.term();
	gc_cfg.clipper_io = io0;

	std::vector<cl_rec> g, t, rc;
	CHECK(load(fg, &g));
	CHECK(load(ft, &t));
	CHECK(load(fr, &rc));
	remove(fg);
	remove(ft);
	remove(fr);
	CHECK_EQ(rc.size(), t.size());
	for (size_t i = 0; i < rc.size() && i < t.size(); i++)
		CHECK(rc[i].type == t[i].type && rc[i].w == t[i].w);
	//the same commands and arenas
	std::vector<const cl_rec*> cg, ct;
	for (const cl_rec& r : g)
		if (r.type == GV_CMD || r.type == GV_DDR)
			cg.push_back(&r);
	for (const cl_rec& r : t)
		if (r.type == GV_CMD || r.type == GV_DDR)
			ct.push_back(&r);
	CHECK_EQ(cg.size(), ct.size());
	u32 nd = 0;
	for (size_t i = 0; i < cg.size() && i < ct.size(); i++)
		nd += cg[i]->type != ct[i]->type || cg[i]->w != ct[i]->w;
	CHECK_EQ(nd, 0);
	CHECK(cg.size() > 20);
	//the tape : END totals
	CHECK(!t.empty() && t.back().type == GV_END);
	if (t.empty() || t.back().type != GV_END)
		return;
	CHECK_EQ(t.back().w[GV_END_RECORDS], t.size());
	CHECK_EQ(t.back().w[GV_END_FRAMES], 2);
	//guest ram : the texture's 512 bytes before the first SEGMENT , once ; the line that changed after TEX_INVAL (the
	//draw before it , same epoch , none)
	size_t s0 = cmd_at(t, GV_OP_SEGMENT, 0), inv = cmd_at(t, GV_OP_TEX_INVAL, 0), pre = cmd_at(t, GV_OP_PRELOAD, 0);
	CHECK(s0 < t.size() && inv < t.size() && pre < t.size());
	CHECK_EQ(mems(t, TEX, TEX + 512, 0, s0), 1);
	CHECK_EQ(mems(t, TEX, TEX + 512, s0, inv), 0);
	CHECK_EQ(mems(t, TEX, TEX + 512, inv, pre), 1);
	for (size_t i = inv; i < pre; i++)
		if (t[i].type == GV_MEM && t[i].a < TEX + 512 && TEX < t[i].a + t[i].n)
		{
			CHECK_EQ(t[i].a, TEX + 64);
			CHECK_EQ(t[i].n, 32);
		}
	//the tlut source before each TLUT_LOAD : the 512 bytes , then the line that changed
	size_t tl0 = cmd_at(t, GV_OP_TLUT_LOAD, 0), tl1 = cmd_at(t, GV_OP_TLUT_LOAD, 1);
	CHECK_EQ(mems(t, PAL, PAL + 512, 0, tl0), 1);
	CHECK_EQ(mems(t, PAL, PAL + 512, tl0, tl1), 1);
	CHECK_EQ(mems(t, PRE, PRE + 256, 0, pre), 1);
	//the copy's destination before the COPY , not again when sampled (owned , then read back : the window has it)
	size_t cp = cmd_at(t, GV_OP_COPY, 1), rs = cmd_at(t, GV_OP_EFB_RESET, 0);
	CHECK(cp < rs && rs < t.size());
	CHECK_EQ(mems(t, CPY, CPY + 4096, 0, cp), 1);
	CHECK_EQ(mems(t, CPY, CPY + 4096, cp, rs), 0);
	//after the reset everything again
	CHECK_EQ(mems(t, TEX, TEX + 512, rs), 1);
	//every SEGMENT says which prims
	for (const cl_rec& r : t)
		if (r.type == GV_CMD && r.op == GV_OP_SEGMENT)
			CHECK_EQ((r.w[0] >> 16) & 0xFF, compact ? GV_SEG_COMPACT : 0u);
	gc_cfg.gx_compact = false;
}

//compact prims : draws of more triangles than a segment holds (shared vertices , whole ones , culled ones , two colors ,
//8 texcoords , w/ and w/o a q) : every prim read back from its segment's arena , through the setup unit's model , is
//gx_prim_setup's , in order ; a segment that closes in a draw says SPLIT and has every vertex its prims use ; a shared
//vertex is there once
static void t_compact_split()
{
	char f[64], io[80];
	snprintf(f, sizeof(f), "gx_clipper_csplit_%d.ngv", (int)getpid());
	snprintf(io, sizeof(io), "tape:%s", f);
	const char* io0 = gc_cfg.clipper_io;
	gc_cfg.clipper_io = io;
	gc_cfg.gx_compact = true;
	be = &gx_be_clipper;
	CHECK(be->init());
	st_default();
	bp(BP_GENMODE, 8 | 2 << 4);
	gx_rs rs;
	gx_rs_setup(&rs, &S);
	CHECK(rs.ntex == 8 && rs.ncol == 2);
	const u32 N[3] = { 130000, 400, 60000 };
	std::vector<gx_tri> t[3];
	std::vector<gx_prim> ex;
	u64 r = 0x9E3779B97F4A7C15ull;
	auto rnd = [&]() { r ^= r << 13; r ^= r >> 7; r ^= r << 17; return (u32)(r >> 20); };
	auto vtx = [&](bool q) {
		//tile 3 , 3
		gx_svtx v;
		memset(&v, 0, sizeof(v));
		v.x = (s32)((342 + 97) * 12 + rnd() % (29 * 12));
		v.y = (s32)((342 + 97) * 12 + rnd() % (29 * 12));
		v.z = (f32)(rnd() & 0xFFFFFF);
		v.w = 1.0f + (f32)(rnd() & 1023) / 64;
		for (u32 c = 0; c < 8; c++)
			v.clr[c >> 2][c & 3] = (f32)(rnd() % 1021) / 4;
		for (u32 i = 0; i < 8; i++)
		{
			v.tex[i][0] = (f32)(rnd() % 4096) / 64 - 32;
			v.tex[i][1] = (f32)(rnd() % 4096) / 64 - 32;
			v.tex[i][2] = q ? 1.0f + (f32)(rnd() & 255) / 128 : 1;
		}
		return v;
	};
	for (u32 d = 0; d < 3; d++)
	{
		//the second one w/ a q , the same state
		bool q = d == 1;
		t[d].resize(N[d]);
		gx_svtx s[3] = { vtx(q), vtx(q), vtx(q) };
		for (u32 i = 0; i < N[d]; i++)
		{
			gx_tri* p = &t[d][i];
			p->flags = 0;
			u32 k = rnd() % 8;
			if (k < 4)
			{
				//a strip
				s[0] = s[1], s[1] = s[2], s[2] = vtx(q);
			}
			else if (k < 7)
				for (gx_svtx& v : s)
					v = vtx(q);
			memcpy(p->v, s, sizeof(s));
			if (k == 7)
				p->v[2] = p->v[1];//no area
			gx_prim e;
			if (gx_prim_setup(&rs, p, &e))
			{
				suc_ref(&e);
				ex.push_back(e);
			}
		}
		be->draw(&S, t[d].data(), N[d]);
	}
	be->term();
	gc_cfg.clipper_io = io0;
	gc_cfg.gx_compact = false;
	gold_su = suc_setup;

	gold_file g;
	gold_rec rc;
	CHECK(gold_open(&g, f));
	std::unique_ptr<gold_ddr> dd(new gold_ddr);
	std::vector<u32> refs;
	u32 nseg = 0, split = 0, nx = 0, nbad = 0, draws = 0, last = 0;
	while (g.f && gold_next(&g, &rc))
	{
		if (rc.type == GV_DDR)
			gold_ddr_write(dd.get(), rc.w[0], rc.b + 8, rc.w[1]);
		if (rc.type == GV_SEGINFO)
		{
			last = rc.w[1] & GV_SI_SPLIT;
			split += last != 0;
			draws += rc.w[3];
		}
		if (rc.type != GV_CMD || rc.w[0] >> 24 != GV_OP_SEGMENT)
			continue;
		nseg++;
		gold_seg s;
		CHECK(gold_seg_parse(rc.w, rc.n, &s, rc.recs) && s.compact && s.ntiles == 1);
		gold_tile tl = gold_seg_tile(dd.get(), &s, 0);
		CHECK(gold_tile_tris(dd.get(), &s, &tl, &refs));
		//the vertices the prims use
		std::unordered_map<u32, u32> vs;
		for (u32 o : refs)
		{
			gx_prim p;
			if (nx >= ex.size() || !gold_prim(dd.get(), &s, o, &p))
			{
				nbad++;
				continue;
			}
			p.st = 0;
			ex[nx].st = 0;
			if (memcmp(&p, &ex[nx], sizeof(p)) && nbad++ < 4)
				printf("compact : segment %u , prim %u differs\n", nseg - 1, nx);
			nx++;
			u32 w[4] = {};
			suc_prim c;
			w[2] = gold_ddr_r32(dd.get(), s.prim_base + (o + 2) * 4), w[3] = gold_ddr_r32(dd.get(), s.prim_base + (o + 3) * 4);
			suc_unpack(w, &c);
			for (u32 v : c.v)
				vs[v]++;
		}
		u32 nw = (u32)refs.size() * 4 + (u32)vs.size() * 22;//(4 words a prim , a vertex 22 , 30 w/ a q)
		CHECK(s.prim_size / 4 >= nw && s.prim_size <= GV_PRIM_SIZE);
		//a strip's triangles 1 , whole ones 3
		CHECK(vs.size() < refs.size() * 2);
	}
	if (g.f)
		gold_close(&g);
	remove(f);
	CHECK_EQ(nbad, 0u);
	CHECK_EQ(nx, ex.size());
	CHECK_EQ(draws, 3u);
	CHECK(nseg >= 2 && split >= 1 && !last);
	if (nseg < 2 || !split)
		printf("compact split : %u segments , %u flagged\n", nseg, split);
}

//a draw's maps right from the regs : as from the contexts
static void t_tex_use()
{
	u64 r = 0x9E3779B97F4A7C15ull;
	auto rnd = [&]() { r ^= r << 13; r ^= r >> 7; r ^= r << 17; return (u32)(r >> 20); };
	std::unique_ptr<gx_snap> s(new gx_snap());
	tev_ctx* tev = tev_create();
	tex_ctx* tex = tex_create();
	u32 some = 0;
	for (u32 k = 0; k < 20000; k++)
	{
		const u32 m = k & 1 ? 0xFFFFFF : 0x1C7FFF;
		for (u32 i = 0x80; i < 0xC0; i++)
			s->bp[i] = rnd() & m;
		for (u32 i = 0x27; i < 0x30; i++)
			s->bp[i] = rnd() & 0xFFFFFF;
		s->bp[BP_GENMODE] = rnd() & 0xFFFFFF;
		s->seq++;
		tev_setup(tev, s.get());
		tex_setup(tex, s.get());
		u32 la[8], ha[8], lb[8], hb[8], na = 0, nb = 0;
		const u32 a = crl_tex_use(tev, tex, la, ha, 8, &na), b = crl_tex_use_of(s.get(), lb, hb, 8, &nb);
		CHECK_EQ(a, b);
		CHECK_EQ(na, nb);
		CHECK(na != nb || (!memcmp(la, lb, na * 4) && !memcmp(ha, hb, na * 4)));
		some += na;
	}
	CHECK(some > 20000);
	tex_destroy(tex);
	tev_destroy(tev);
}

static int t_clipper()
{
	fails = 0;
	t_tex_use();
	t_same(false);
	t_same(true);
	t_split();
	t_compact_split();
	return fails;
}
UNIT_TEST(gx_clipper, t_clipper);
