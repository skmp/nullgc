//tsp_att_tb : lockstep bench of fpga/rtl/tsp_att (crl_tsp_att) vs mdl_att_start + mdl_att_quad (fpga/model/mdl_pl.cpp)
//in mdl_tsp_span's quad walk . every quad word (z , fog z , colours , the control fields) and every coordinate word
//(the 4 pixels' s , t) is compared w/ the model's , in stream order
//  tsp_att_tb [--iters n] [--seed s] [--stall p] [-v] : random tiles of the setup fuzz's triangles (perspective , q != 1 ,
//    slivers that take the divide's second pass , TC0 , TCA , 0-2 colours , 0-8 coordinates) , their spans from the
//    coverage walk or random masks , interleaved , w/ last_prim (and its setup slot rewritten) , last_batch , eot ,
//    more prims than contexts , random stalls on every stream
//  +verilator+rand+reset+2 +verilator+seed+n : random initial registers (the _xr variant , --x-initial unique)
//  tsp_att_tb --ngv file.ngv : golden vectors (docs/fpga/GOLDEN.md) through the model , every span it walks (the span
//    hook) through the dut too
#include "tb.h"
#include "Vcrl_tsp_att.h"
#include "gold_read.h"
#include "mdl_num.h"
#include "mdl_tsp_att.h"
#include <deque>

typedef Vcrl_tsp_att V;

//the dut's setup store latency (its PR_LAT , the variant's -G) and tile y bits (TYW)
#ifndef TSP_PRLAT
#define TSP_PRLAT 2
#endif
#ifndef TSP_TYW
#define TSP_TYW 5
#endif
//DIV , NCOL : for the issue's clocks a quad (max(entries , coordinates x PER) , crl_tsp_att_tc)
#ifndef TSP_DIV
#define TSP_DIV 2
#endif
#ifndef TSP_NCOL
#define TSP_NCOL 1
#endif
static const u32 NG = 4 / TSP_DIV, NF = (3 + NG - 1) / NG, P = (3 + NF - 1) / NF;
static const u32 PER = NG > P + NG - 2 ? (NG > P ? NG : P) : (P + NG - 2 > P ? P + NG - 2 : P);

struct sp_in
{
	u32 prim, r, slot, tile;
	u64 mask, fm;
	bool pez, lastb, eot, lastp;
};
struct x_quad
{
	sp_in s;
	u32 qx, m, fm, sm;
	bool empty, eot, lastp;
	gx_quad q;
	u32 ncol;
};
struct x_crd
{
	s32 tc[4][2];
	u32 idx, prim, slot, sm;
	bool last;
};

static tb<V>* T;
static tb_rng* R;
static tb_args A;
static u32 fails, shown;
static u64 n_quads, n_crds, n_spans, n_two, n_r16, n_slots;
static u32 store[64][256];
static gx_prim rec[64];
static bool fog_on[4], z_tex[4];
static std::deque<sp_in> in;
static std::deque<x_quad> xq;
static std::deque<x_crd> xc;
static struct
{
	bool v;
	u32 slot, q;
} hist[8];

static void fail(const char* what)
{
	fails++;
	if (shown++ < 20)
		printf("tsp_att_tb: %s\n", what);
}

static u32 bits(const u32* w, u32 lo, u32 n)
{
	u64 v = w[lo / 32] >> (lo % 32);
	if (lo % 32 + n > 32)
		v |= (u64)w[lo / 32 + 1] << (32 - lo % 32);
	return (u32)(v & ((1ull << n) - 1));
}

//the expected words of a span (mdl_tsp_span's walk : the quads w/ a mask bit , qx order)
static void expect(const sp_in& s)
{
	const gx_prim* p = &rec[s.prim];
	s32 X0 = (s32)(s.tile & 31) * 32, Y0 = (s32)(s.tile >> 5) * 32;
	mdl_att a;
	bool st = s.mask != 0;
	if (st)
		mdl_att_start(&a, p, X0, Y0);
	u32 last = 0;
	for (u32 qx = 0; qx < 16; qx++)
		if ((s.mask >> (qx * 2) & 3) || (s.mask >> (32 + qx * 2) & 3))
			last = qx;
	for (u32 qx = 0; qx < 16; qx++)
	{
		u32 m = (u32)(s.mask >> (qx * 2) & 3) | (u32)(s.mask >> (32 + qx * 2) & 3) << 2;
		if (st && !m)
			continue;
		x_quad e;
		memset(&e, 0, sizeof(e));
		e.s = s;
		e.qx = qx;
		e.m = m;
		e.fm = (u32)(s.fm >> (qx * 4)) & 15;
		e.sm = fog_on[s.slot] && z_tex[s.slot] ? e.fm : m;
		e.empty = !st;
		e.eot = s.eot && qx == last;
		e.lastp = s.lastp && qx == last;
		if (st)
		{
			n_two += mdl_att_quad(&a, p, qx, s.r, m, &e.q);
			e.ncol = a.ncol;
			u32 ne = TSP_NCOL == 1 && a.ncol == 2 ? 2 : 1;
			n_slots += ne > a.ntex * PER ? ne : a.ntex * PER;
			for (u32 t = 0; t < a.ntex; t++)
			{
				x_crd c;
				memcpy(c.tc, e.q.tc[t], sizeof(c.tc));
				c.idx = t;
				c.last = t == a.ntex - 1;
				c.prim = s.prim;
				c.slot = s.slot;
				c.sm = e.sm;
				xc.push_back(c);
			}
		}
		xq.push_back(e);
		if (!st)
			break;
	}
}

static void check_quad()
{
	V* v = T->v;
	n_quads++;
	if (A.verbose)
		printf("%8llu quad prim %u qx %u r %u m %X eot %u\n", (unsigned long long)T->clk, v->q_prim, v->q_qx, v->q_r, v->q_m, v->q_eot);
	if (xq.empty())
	{
		fail("a quad word w/o a span");
		return;
	}
	x_quad e = xq.front();
	xq.pop_front();
	char b[256];
	u32 got[6] = { v->q_prim, v->q_slot, v->q_qx, v->q_r, v->q_tile, v->q_m };
	u32 exp[6] = { e.s.prim, e.s.slot, e.qx, e.s.r, e.s.tile, e.m };
	for (u32 i = 0; i < 6; i++)
		if (got[i] != exp[i])
		{
			snprintf(b, sizeof(b), "quad %llu : field %u : %X , model %X (prim %u tile %u r %u qx %u)", (unsigned long long)n_quads, i, got[i],
			         exp[i], e.s.prim, e.s.tile, e.s.r, e.qx);
			fail(b);
			return;
		}
	if (v->q_fm != e.fm || v->q_sm != e.sm || v->q_pez != e.s.pez || v->q_eot != e.eot || v->q_lastp != e.lastp)
	{
		snprintf(b, sizeof(b), "quad %llu : fm %X sm %X pez %u eot %u lastp %u , model %X %X %u %u %u", (unsigned long long)n_quads, v->q_fm,
		         v->q_sm, v->q_pez, v->q_eot, v->q_lastp, e.fm, e.sm, e.s.pez, e.eot, e.lastp);
		fail(b);
		return;
	}
	if (e.empty)
		return;
	for (u32 i = 0; i < 4; i++)
		if (bits(v->q_z.data(), i * 24, 24) != e.q.z[i])
		{
			snprintf(b, sizeof(b), "quad %llu (prim %u tile %u r %u qx %u) : z[%u] %06X , model %06X", (unsigned long long)n_quads, e.s.prim,
			         e.s.tile, e.s.r, e.qx, i, bits(v->q_z.data(), i * 24, 24), e.q.z[i]);
			fail(b);
			return;
		}
	for (u32 i = 0; i < 6; i++)
		if (bits(v->q_zf.data(), i * 24, 24) != e.q.zf[i])
		{
			snprintf(b, sizeof(b), "quad %llu (prim %u tile %u r %u qx %u) : zf[%u] %06X , model %06X", (unsigned long long)n_quads, e.s.prim,
			         e.s.tile, e.s.r, e.qx, i, bits(v->q_zf.data(), i * 24, 24), e.q.zf[i]);
			fail(b);
			return;
		}
	for (u32 c = 0; c < 2; c++)
		for (u32 i = 0; i < 4; i++)
			for (u32 k = 0; k < 4; k++)
			{
				u32 g = bits(v->q_clr.data(), ((c * 4 + i) * 4 + k) * 8, 8), x = c < e.ncol ? e.q.clr[c][i][k] : 0;
				if (g != x)
				{
					snprintf(b, sizeof(b), "quad %llu (prim %u tile %u r %u qx %u) : clr[%u][%u][%u] %02X , model %02X", (unsigned long long)n_quads,
					         e.s.prim, e.s.tile, e.s.r, e.qx, c, i, k, g, x);
					fail(b);
					return;
				}
			}
}

static void check_crd()
{
	V* v = T->v;
	n_crds++;
	if (A.verbose)
		printf("%8llu coord prim %u idx %u last %u\n", (unsigned long long)T->clk, v->c_prim, v->c_idx, v->c_last);
	if (xc.empty())
	{
		fail("a coordinate word w/o a quad");
		return;
	}
	x_crd e = xc.front();
	xc.pop_front();
	char b[256];
	if (v->c_idx != e.idx || v->c_last != e.last || v->c_prim != e.prim || v->c_slot != e.slot || v->c_sm != e.sm)
	{
		snprintf(b, sizeof(b), "coord %llu : idx %u last %u prim %u slot %u sm %X , model %u %u %u %u %X", (unsigned long long)n_crds, v->c_idx,
		         v->c_last, v->c_prim, v->c_slot, v->c_sm, e.idx, e.last, e.prim, e.slot, e.sm);
		fail(b);
		return;
	}
	for (u32 i = 0; i < 4; i++)
		for (u32 j = 0; j < 2; j++)
		{
			s32 g = (s32)(bits(v->c_tc.data(), (i * 2 + j) * 25, 25) << 7) >> 7;
			if (g != e.tc[i][j])
			{
				const gx_prim* p = &rec[e.prim];
				snprintf(b, sizeof(b), "coord %llu (prim %u t %u flags %X) : tc[%u][%u] %08X , model %08X", (unsigned long long)n_crds, e.prim,
				         e.idx, p->flags, i, j, (u32)g, (u32)e.tc[i][j]);
				fail(b);
				return;
			}
		}
}

//one clock : inputs w/ random stalls , the outputs taken , the setup store read port
static void step()
{
	V* v = T->v;
	bool sv = !in.empty() && !R->pct(A.stall / 2);
	v->sp_v = sv;
	if (sv)
	{
		const sp_in& s = in.front();
		v->sp_prim = s.prim;
		v->sp_r = s.r;
		v->sp_mask = s.mask;
		v->sp_pez = s.pez;
		v->sp_lastb = s.lastb;
		v->sp_eot = s.eot;
		v->sp_lastp = s.lastp;
		v->sp_fm = s.fm;
		v->sp_slot = s.slot;
		v->sp_tile = s.tile;
	}
	v->q_rdy = !R->pct(A.stall);
	v->c_rdy = !R->pct(A.stall);
	u64 c = T->clk;
	const auto& h = hist[(c + 8 - TSP_PRLAT) & 7];
	for (u32 i = 0; i < 4; i++)
		v->pr_d[i] = h.v ? store[h.slot][h.q * 4 + i] : (u32)R->next();
	v->eval();
	if (v->q_v && v->q_rdy)
		check_quad();
	if (v->c_v && v->c_rdy)
		check_crd();
	if (sv && v->sp_rdy)
	{
		if (A.verbose)
			printf("%8llu span prim %u tile %u r %u mask %016llX lastb %u eot %u lastp %u\n", (unsigned long long)T->clk, in.front().prim,
			       in.front().tile, in.front().r, (unsigned long long)in.front().mask, in.front().lastb, in.front().eot, in.front().lastp);
		expect(in.front());
		n_r16 += in.front().tile >> 5 >= 16;
		in.pop_front();
		n_spans++;
	}
	hist[c & 7].v = v->pr_re;
	hist[c & 7].slot = v->pr_slot;
	hist[c & 7].q = v->pr_q;
	T->tick();
	v->bp_v = 0;
}

static bool drain()
{
	u64 t0 = T->clk;
	while (!in.empty() || !xq.empty() || !xc.empty())
	{
		step();
		if (T->clk - t0 > 2000000)
		{
			char b[128];
			snprintf(b, sizeof(b), "stuck : %zu spans , %zu quads , %zu coordinates left", in.size(), xq.size(), xc.size());
			fail(b);
			in.clear();
			xq.clear();
			xc.clear();
			return false;
		}
	}
	for (u32 i = 0; i < 40; i++)
		step();
	return true;
}

static void set_rec(u32 i, const gx_prim* p)
{
	rec[i] = *p;
	memset(store[i], 0, sizeof(store[i]));
	memcpy(store[i], p, sizeof(*p));
}

static void set_state(u32 slot, bool fog, bool zt)
{
	V* v = T->v;
	fog_on[slot] = fog;
	z_tex[slot] = zt;
	v->bp_v = 1;
	v->bp_slot = slot;
	v->bp_d = 0xF1000000u | (fog ? (1u + R->u32n(7)) << 21 : 0) | (R->u32n(1 << 21));
	T->tick();
	v->bp_d = 0xF5000000u | (zt ? 1u + R->u32n(3) : 0) << 2 | (R->u32n(4));
	T->tick();
	v->bp_v = 0;
}

//------------------------------------------------------------------------------------------------ fuzz
static u32 rq(u32 n)
{
	return R->u32n(n);
}

//a triangle w/ a tile of its box ; false : none
static bool fz_prim(gx_prim* p, u32* tile, gx_tri* t)
{
	gx_rs rs;
	for (u32 k = 0; k < 50; k++)
	{
		mdl_fz_tri(t, &rs);
		memset(p, 0, sizeof(*p));
		if (!mdl_su_prim(&rs, t, p))
			continue;
		if (tile)
		{
			s32 X0 = (p->x0 + (s32)rq((u32)(p->x1 - p->x0 + 1))) & ~31, Y0 = (p->y0 + (s32)rq((u32)(p->y1 - p->y0 + 1))) & ~31;
			if (Y0 >> 5 >= (TSP_TYW > 4 ? 17 : 16))
				continue;
			*tile = (u32)(X0 / 32) | (u32)(Y0 / 32) << 5;
		}
		return true;
	}
	return false;
}

//the spans of prim p in tile : the walk's coverage , or random masks
static void fz_spans(u32 pi, u32 tile, std::vector<sp_in>* out)
{
	const gx_prim* p = &rec[pi];
	s32 X0 = (s32)(tile & 31) * 32, Y0 = (s32)(tile >> 5) * 32;
	u32 cov[32] = {};
	bool rnd = rq(3) == 0;
	if (!rnd && p->y1 >= Y0 && p->y0 <= Y0 + 31 && p->x1 >= X0 && p->x0 <= X0 + 31)
	{
		s32 y0 = p->y0 > Y0 ? p->y0 : Y0, y1 = p->y1 < Y0 + 31 ? p->y1 : Y0 + 31;
		u32 bx = 0;
		for (s32 x = 0; x < 32; x++)
			bx |= (u32)(X0 + x >= p->x0 && X0 + x <= p->x1) << x;
		mdl_walk w;
		mdl_walk_start(&w, p, X0, y0);
		for (s32 y = y0; y <= y1; y++, mdl_walk_next(&w))
		{
			u32 lz[32];
			cov[y & 31] = mdl_walk_row(&w, lz) & bx;
		}
	}
	else
	{
		u32 n = 1 + rq(rq(4) ? 4 : 16);
		for (u32 k = 0; k < n; k++)
		{
			u32 r = rq(32);
			cov[r] |= (u32)R->next() & (u32)R->next() & (rq(4) ? 0xFFFFFFFFu : (u32)R->next());
		}
	}
	u32 slot = rq(4);
	bool pez = rq(2);
	for (u32 r = 0; r < 16; r++)
	{
		u64 m = cov[r * 2] | (u64)cov[r * 2 + 1] << 32;
		if (!m)
			continue;
		sp_in s;
		memset(&s, 0, sizeof(s));
		s.prim = pi;
		s.r = r;
		s.mask = m;
		s.slot = slot;
		s.tile = tile;
		s.pez = pez;
		for (u32 q = 0; q < 16; q++)
		{
			u32 qm = (u32)(m >> (q * 2) & 3) | (u32)(m >> (32 + q * 2) & 3) << 2;
			if (qm)
				s.fm |= (u64)(qm | (rq(4) ? 0 : rq(16))) << (q * 4);
		}
		out->push_back(s);
	}
}

static void fuzz()
{
	mdl_fz_seed(A.seed * 0x2545F4914F6CDD1Dull + 7);
	u32 tiles = 0, phases = 0;
	for (u32 it = 0; it < A.iters && fails == 0; it++)
	{
		if (rq(8) == 0)
			for (u32 s = 0; s < 4; s++)
				set_state(s, rq(2), rq(2));
		//a tile : a few phases of interleaved prims , drained between (a setup slot is rewritten then only)
		gx_prim p;
		gx_tri t;
		u32 tile;
		if (!fz_prim(&p, &tile, &t))
			continue;
		tiles++;
		bool live[64] = {}, dead[64] = {};
		u32 np = 1 + rq(rq(4) ? 6 : 24), nph = 1 + rq(3);
		if (getenv("TSP_NP"))
			np = (u32)atoi(getenv("TSP_NP")), nph = 1;
		std::vector<std::vector<sp_in>> sp(64);
		u32 first = rq(64);
		set_rec(first, &p);
		live[first] = true;
		fz_spans(first, tile, &sp[first]);
		for (u32 ph = 0; ph < nph; ph++)
		{
			phases++;
			//new prims : a free index , or one whose last_prim went
			for (u32 k = ph ? 0 : 1; k < (ph ? np / 2 + 1 : np); k++)
			{
				u32 i = rq(64);
				if (live[i] && !dead[i])
					continue;
				gx_prim q;
				if (!fz_prim(&q, 0, &t))
					continue;
				set_rec(i, &q);
				live[i] = true;
				dead[i] = false;
				sp[i].clear();
				fz_spans(i, tile, &sp[i]);
			}
			//interleave : each prim's spans in order , some prims end (last_prim) in this phase
			std::vector<u32> act;
			for (u32 i = 0; i < 64; i++)
				if (live[i] && !dead[i] && !sp[i].empty())
					act.push_back(i);
			std::vector<u32> take(64, 0);
			for (u32 i : act)
				take[i] = ph == nph - 1 || rq(2) ? (u32)sp[i].size() : rq((u32)sp[i].size() + 1);
			std::vector<u32> pos(64, 0);
			for (;;)
			{
				std::vector<u32> c;
				for (u32 i : act)
					if (pos[i] < take[i])
						c.push_back(i);
				if (c.empty())
					break;
				u32 i = c[rq((u32)c.size())];
				sp_in s = sp[i][pos[i]++];
				if (pos[i] == sp[i].size() && rq(2))
				{
					s.lastp = true;
					dead[i] = true;
				}
				if (!rq(200))
					s.lastb = true;
				in.push_back(s);
			}
			//a prim w/ all its spans out but no last_prim keeps its index (and context) to the tile's end
			for (u32 i : act)
				sp[i].erase(sp[i].begin(), sp[i].begin() + pos[i]);
			//a lone empty span w/ last_batch now and then
			if (!rq(10))
			{
				sp_in s;
				memset(&s, 0, sizeof(s));
				s.prim = rq(64);
				s.tile = tile;
				s.slot = rq(4);
				s.lastb = true;
				s.fm = R->next();
				in.push_back(s);
			}
			if (ph == nph - 1)
			{
				//eot : its own empty span , or on the last span
				if (rq(3) || in.empty())
				{
					sp_in s;
					memset(&s, 0, sizeof(s));
					s.prim = rq(64);
					s.tile = tile;
					s.slot = rq(4);
					s.eot = true;
					s.pez = rq(2);
					s.fm = R->next();
					in.push_back(s);
				}
				else
					in.back().eot = true;
			}
			if (!drain())
				return;
		}
	}
	printf("tsp_att_tb: seed %u : %u tiles , %u phases , %llu spans (%llu in tile row 16) , %llu quads (%llu px w/ mul_sr's two passes) , "
	       "%llu coordinates , %llu clocks (%llu the quads' issue slots) : %u failures\n",
	       A.seed, tiles, phases, (unsigned long long)n_spans, (unsigned long long)n_r16, (unsigned long long)n_quads, (unsigned long long)n_two,
	       (unsigned long long)n_crds, (unsigned long long)T->clk, (unsigned long long)n_slots, fails);
}

//------------------------------------------------------------------------------------------------ golden
static u32 g_tile = ~0u, g_skip, g_remap, g_rr;
static u32 g_own[64];//the model's prim index a setup slot holds , ~0 : none
static bool g_loaded[64];

static void g_end_tile()
{
	if (g_tile == ~0u)
		return;
	sp_in s;
	memset(&s, 0, sizeof(s));
	s.tile = g_tile;
	s.eot = true;
	in.push_back(s);
	drain();
	g_tile = ~0u;
}

//the model's prim indices (the tile's , any number) onto the 64 setup slots : a slot is taken over after a last_batch
//(the dut's contexts all go) , as the isp would after the prim's last_prim
static bool hk_span(mdl* m, const mdl_span* sp)
{
	u32 ty = m->tile / MDL_TX, tx = m->tile % MDL_TX;
	if (ty >> TSP_TYW)
	{
		g_skip++;
		return false;
	}
	u32 tile = tx | ty << 5;
	if (tile != g_tile)
	{
		g_end_tile();
		g_tile = tile;
		for (u32 i = 0; i < 64; i++)
			g_own[i] = ~0u;
	}
	const mdl_prim* pr = &m->prims[sp->prim];
	u32 slot = 64;
	for (u32 i = 0; i < 64; i++)
		if (g_own[i] == sp->prim)
			slot = i;
	if (slot == 64 || memcmp(&rec[slot], &pr->p, sizeof(gx_prim)))
	{
		if (slot == 64)
		{
			slot = g_rr++ & 63;
			g_remap += g_own[slot] != ~0u;
		}
		//the slot's old record : its contexts go w/ a last_batch
		if (g_loaded[slot])
		{
			sp_in s;
			memset(&s, 0, sizeof(s));
			s.tile = tile;
			s.lastb = true;
			in.push_back(s);
		}
		drain();
		set_rec(slot, &pr->p);
		g_loaded[slot] = true;
		g_own[slot] = sp->prim;
	}
	sp_in s;
	memset(&s, 0, sizeof(s));
	s.prim = slot;
	s.r = sp->row;
	s.mask = sp->mask;
	s.fm = sp->fm;
	s.pez = sp->pez;
	bool zt = pr->s->zop == 1 || pr->s->zop == 2;
	s.slot = pr->s->fog.type && zt ? 1 : 0;
	s.tile = tile;
	in.push_back(s);
	while (in.size() > 4)
		step();
	return false;
}
static void hk_tile_begin(mdl*)
{
}
static void hk_isp_z(mdl*, u32, u32, u32, bool, bool)
{
}
static void hk_pe_px(mdl*, const mdl_state*, u32, u32, const u8*, u32, u32, bool)
{
}
static void hk_tile_end(mdl*)
{
}
static mdl_hooks hooks = { hk_tile_begin, hk_isp_z, hk_pe_px, hk_tile_end, hk_span };

static int golden(const char* path)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "tsp_att_tb", path);
		return 2;
	}
	if (g.hdr[3] != MDL_EFB_W || g.hdr[4] != MDL_EFB_H || g.hdr[5] != MDL_TS || g.hdr[2] > 0x4000000 || (g.hdr[2] & 31))
	{
		printf("tsp_att_tb: unexpected header\n");
		return 2;
	}
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	mdl* m = new mdl;
	if (!mdl_init(m, &cfg, g.hdr[2]))
	{
		printf("tsp_att_tb: init failed\n");
		return 2;
	}
	m->hk = &hooks;
	set_state(0, false, false);
	set_state(1, true, true);
	gold_rec r;
	while (gold_next(&g, &r) && !m->err)
		switch (r.type)
		{
		case GV_INIT:
			if (r.n == GV_TILES * 2048 + MDL_TMEM / 4 + GV_RING_BYTES / 4)
				mdl_init_efb(m, r.w, gold_init_tmem(&r), gold_init_ring(&r));
			break;
		case GV_MEM:
			if (!(r.w[0] & 31) && !(r.w[1] & 31) && mdl_ram_ok(m, r.w[0], r.w[1]) && r.n >= 2 + r.w[1] / 4)
				memcpy(&m->ram[r.w[0]], r.b + 8, r.w[1]);
			break;
		case GV_DDR:
			if (r.n >= 2 + r.w[1] / 4)
				gold_ddr_write(&m->ddr, r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_CMD:
			mdl_cmd(m, r.w, r.n, r.recs);
			break;
		default:
			break;
		}
	g_end_tile();
	drain();
	gold_close(&g);
	printf("tsp_att_tb: %s : %llu spans (%llu in tile row 16 , %u skipped , %u setup slots taken over) , %llu quads (%llu px w/ mul_sr's two passes) , "
	       "%llu coordinates , %llu clocks (%llu the quads' issue slots) : %u failures\n",
	       path, (unsigned long long)n_spans, (unsigned long long)n_r16, g_skip, g_remap, (unsigned long long)n_quads, (unsigned long long)n_two, (unsigned long long)n_crds,
	       (unsigned long long)T->clk, (unsigned long long)n_slots, fails);
	u32 err = m->err;
	mdl_term(m);
	delete m;
	return fails || err ? 1 : 0;
}

int main(int argc, char** argv)
{
	const char* ngv = 0;
	int n = 1;
	char* av[16];
	av[0] = argv[0];
	for (int i = 1; i < argc; i++)
		if (i + 1 < argc && !strcmp(argv[i], "--ngv"))
			ngv = argv[++i];
		else if (!strncmp(argv[i], "+verilator+", 11))
			continue;
		else if (n < 16)
			av[n++] = argv[i];
	if (!tb_parse(&A, n, av))
		return 2;
	Verilated::commandArgs(argc, argv);
	tb_argc = argc;
	tb_argv = argv;
	//(no span , no state word in the reset : random inputs in the x random variant)
	T = new tb<V>([](V* v) {
		v->sp_v = 0;
		v->bp_v = 0;
	});
	R = new tb_rng(A.seed);
	//the state slots from the reset (fog off , no z texture) : the x random variant's registers start random
	if (ngv)
	{
		A.stall = A.stall > 10 ? 10 : A.stall;
		return golden(ngv);
	}
	fuzz();
	delete T;
	return fails ? 1 : 0;
}
