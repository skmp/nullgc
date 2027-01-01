//the encoder's scalar way (crl_enc_draw) w/ CRL_RECS : the same prims , their references and the headers of the new kind
//(COMMANDS.md 5.4.2) , triangle by triangle in every tile against CRL_COMPACT's . the xf's way : gx_xc_test.cpp , gx_xrec
#include "unit.h"
#include "gx_util.h"
#include "gc/gx/gx.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gx_recs.h"

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

static u32 rs_;
static u32 fn(u32 n)
{
	rs_ = rs_ * 1664525 + 1013904223;
	return (u32)((u64)(rs_ ^ rs_ >> 15) * n >> 32);
}
static std::vector<rc_seg> segs;
static std::vector<std::vector<u32>> scs;
static rc_seg cur;
static u32 set, prims;
static void s_seginfo(u32 id, u32 flags, u32 nprim, u32, u32 nref, u32)
{
	cur = rc_seg();
	cur.recs = flags & GV_SI_RECS;
	cur.nref = nref;
	prims += nprim;
	set = id & 1;
}
static void s_ddr(u32 phys, const u32* w, u32 n)
{
	const bool l = phys != GV_PRIM_BASE(set) && phys != GV_STATE_BASE(set);
	(l ? cur.list : phys == GV_PRIM_BASE(set) ? cur.prim
	                                          : cur.state)
	.assign(w, w + n);
	cur.lb = l ? phys : 0;
}
static void s_cmd(const u32* w, u32)
{
	if (w[0] >> 24 != GV_OP_SEGMENT)
		return;
	cur.nt = w[6] & 0xFFFF;
	segs.push_back(cur);
}
static const crl_sink sink = { s_seginfo, s_ddr, s_cmd, 0, 0, 0, 0, 0 };

//a few draws w/ a state each
static void draws(u32 kind, u32 seed, u32 lw)
{
	rs_ = seed;
	segs.clear();
	scs.clear();
	prims = 0;
	crl_enc_init(&sink, kind);
	crl_enc_limit(lw, 0);
	static gx_snap st;
	static u32 seq;
	memset(&st, 0, sizeof(st));
	for (u32 d = 0; d < 12; d++)
	{
		if (!d || fn(2))
		{
			const u32 x = fn(3) ? 0 : fn(500), y = fn(3) ? 0 : fn(400), nt = fn(9), nc = fn(3);
			st.seq = ++seq | 0x40000000;
			st.bp[BP_GENMODE] = nt | nc << 4 | (u32)!fn(4) << 9;
			st.bp[BP_PE_CTRL] = fn(4) ? 0 : 2;
			st.bp[BP_SCISSOR_TL] = (342 + y) | (342 + x) << 12;
			st.bp[BP_SCISSOR_BR] = (342 + y + fn(528)) | (342 + x + fn(640)) << 12;
			st.bp[BP_SCISSOR_OFS] = 171 | 171 << 10;
			st.bp[BP_BLEND] = fn(4);
		}
		gx_rs rs;
		gx_rs_setup(&rs, &st);
		scs.push_back({ (u32)rs.sc_x0, (u32)rs.sc_y0, (u32)rs.sc_x1, (u32)rs.sc_y1 });
		std::vector<gx_tri> t(1 + fn(40));
		const s32 sz = fn(3) ? 300 : 9000;
		for (gx_tri& a : t)
		{
			memset(&a, 0, sizeof(a));
			const s32 x = (s32)fn(9000) + 3800, y = (s32)fn(7000) + 3800;
			for (gx_svtx& v : a.v)
			{
				v.x = std::min(std::max(x + (s32)fn((u32)sz) - sz / 2, 0), 32000);
				v.y = std::min(std::max(y + (s32)fn((u32)sz) - sz / 2, 0), 32000);
				v.z = (f32)fn(1 << 24);
				v.w = 1 + (f32)fn(16);
				for (auto& c : v.clr)
					for (auto& e : c)
						e = (f32)fn(256);
				for (auto& c : v.tex)
				{
					c[0] = (f32)fn(1024) / 64;
					c[1] = (f32)fn(1024) / 64;
					c[2] = 1;
				}
			}
		}
		crl_enc_draw(&st, t.data(), (u32)t.size(), 0);
	}
	crl_enc_close(0);
	crl_enc_limit(0, 0);
	crl_enc_term();
}
static int gx_recs_tests()
{
	fails = 0;
	rs_ = 0x4567890;
	u64 tris = 0;
	u32 wrong = 0, ns = 0;
	for (u32 n = 0; n < 300; n++)
	{
		const u32 seed = rs_ + n * 991, lw = n % 3 ? 0 : 2400;
		static rc_tiles t[2];
		rc_states st;
		char why[160] = "";
		u32 np[2];
		for (u32 k = 0; k < 2; k++)
		{
			draws(k ? CRL_RECS : CRL_COMPACT, seed, lw);
			rc_open(&t[k], &st);
			for (const rc_seg& s : segs)
			{
				CHECK_EQ(s.recs, k);
				if (!rc_add(&t[k], &s, &scs))
					break;
			}
			np[k] = prims;
			ns += (u32)segs.size();
		}
		rs_ = seed;
		tris += t[1].tris;
		if (t[0].bad || t[1].bad || !rc_same(&t[0], &t[1], why) || np[0] != np[1] || t[1].kind[1] || t[1].kind[2])
			if (wrong++ < 8)
				printf("gx_recs : %u : %s %s %s\n", n, t[0].bad ? t[0].why : "", t[1].bad ? t[1].why : "", why);
	}
	printf("gx_recs : %llu triangles in tiles , %u segments , %u wrong\n", (unsigned long long)tris, ns, wrong);
	CHECK_EQ(wrong, 0);
	CHECK(tris > 10000 && ns > 700);
	return fails;
}
UNIT_TEST(gx_recs, gx_recs_tests);
