//crl_isp_hsr bench (docs/fpga/RTL.md 6.2) : the model's isp (mdl_isp_tile_begin , mdl_isp_prim , mdl_isp_tile_end) on
//a tile , its spans taken by the span hook (the tsp doesn't run) , and the dut fed the same prims as the blocks
//isp_raster would send (mdl_walk_* , the bbox cut , RTL.md 4.3) . every span is compared (prim , slot , tile , row ,
//mask , the fog bits of the quads w/ a mask bit , pez) in order , the flags by their rule (last_batch on a batch's
//last span , last_prim on an ordered prim's last , eot on the tile's last or on an empty span of its own) , and the
//z plane at the eot . the dut's z port is a c ram w/ ZR_LAT clocks of latency ; pez_busy covers the pez spans the
//bench took until it retires them (random delay) , and a z access while one is out fails (the late z drain) .
//random stalls on every stream : blocks come w/ gaps , spans w/ back pressure
//  hsr_tb [--iters n] [--seed s] [--stall p] [-v]   random rounds (states , tiles of up to 64 prims)
//  hsr_tb --gold file.ngv                           every tile of a golden vector (its prims and isp words)
#include "tb.h"
#include "mdl.h"
#include "Vcrl_isp_hsr.h"
#include "Vcrl_isp_hsr___024root.h"
#include <stdarg.h>
#include <deque>
#include <vector>

#define GV_ISP_MASK 0x3FFFF
#ifndef BATCH_MAX
#define BATCH_MAX 32
#endif

//a block , or a state slot load (st : isp , wm into slot , once s0 is empty)
struct word
{
	u32 prim, slot, tile, r, bx, m, z[8];
	bool first, last, eot, st;
	u32 isp, wm;
};
struct espan
{
	u32 prim, slot, row;
	u64 mask, fm;
	bool pez, lb, eot, lp;
};
struct rtile
{
	u32 tile;//index 0 .. 339
	u32 z0[1024], zf[1024];
	std::vector<word> w;
	std::vector<espan> exp;
	u32 got;
	bool done;
};

static tb_rng* R;
static u32 fails, n_spans, n_tiles, n_prims, n_blocks;
//coverage : batch closes at BATCH_MAX , last_batch , last_prim , eot on a span , eot alone , pez spans , ispz prims
//after a pez prim in a tile (late z drains) , z functions of ispz prims w/ pixels in the tile
enum
{
	CV_MAX,
	CV_LB,
	CV_LP,
	CV_EOT,
	CV_EOT0,
	CV_PEZ,
	CV_DRAIN,
	CV_N
};
static u64 cv[CV_N], cvz[8];
static bool verbose;

static void fail(const char* f, ...) __attribute__((format(printf, 1, 2)));
static void fail(const char* f, ...)
{
	fails++;
	if (fails > 20)
		return;
	va_list a;
	va_start(a, f);
	printf("hsr: ");
	vprintf(f, a);
	printf("\n");
	va_end(a);
}

//------------------------------------------------------------------------------------------------ the model's spans
struct mspan
{
	mdl_span s;
	u64 batch;//perf[P_BATCHES] when emitted : the close it came from
	bool end;//emitted by mdl_isp_tile_end
};
static std::vector<mspan> ms;
static bool in_end;
static void hk_isp_z(mdl*, u32, u32, u32, bool, bool)
{
}
static bool hk_span(mdl* m, const mdl_span* s)
{
	mspan e;
	e.s = *s;
	e.batch = m->perf[P_BATCHES];
	e.end = in_end;
	if (!ms.empty() && ms.back().batch != e.batch && m->batch.size() == m->c.batch_max)
		cv[CV_MAX]++;
	ms.push_back(e);
	return true;
}
static mdl_hooks hooks = { 0, hk_isp_z, 0, 0, hk_span };

//fog bits of the quads w/ a mask bit
static u64 qmask(u64 mask)
{
	u64 q = 0;
	for (u32 i = 0; i < 16; i++)
		if ((mask >> (i * 2) & 3) || (mask >> (32 + i * 2) & 3))
			q |= 0xFull << (i * 4);
	return q;
}

//runs the model's isp on t (m->prims set) , fills t->exp and t->zf . slots : the dut state slot of every prim
static void model_tile(mdl* m, rtile* t, const std::vector<u32>& slots)
{
	ms.clear();
	m->tile = t->tile;
	memcpy(m->tb_z, t->z0, sizeof(t->z0));
	mdl_isp_tile_begin(m);
	for (u32 i = 0; i < m->prims.size(); i++)
		mdl_isp_prim(m, i);
	in_end = true;
	mdl_isp_tile_end(m);
	in_end = false;
	memcpy(t->zf, m->tb_z, sizeof(t->zf));
	t->exp.clear();
	for (u32 i = 0; i < ms.size(); i++)
	{
		const mspan& e = ms[i];
		u32 isp = m->prims[e.s.prim].s->isp;
		bool ord = !(isp & GV_ISP_BATCH);
		espan x;
		x.prim = e.s.prim & 63;
		x.slot = slots[e.s.prim];
		x.row = e.s.row;
		x.mask = e.s.mask;
		x.fm = e.s.fm & qmask(e.s.mask);
		x.pez = e.s.pez;
		bool lastof = true;
		if (i + 1 < ms.size())
		{
			const mspan& n = ms[i + 1];
			bool nord = !(m->prims[n.s.prim].s->isp & GV_ISP_BATCH);
			lastof = nord != ord || n.batch != e.batch || (ord && n.s.prim != e.s.prim);
		}
		x.lb = !ord && lastof;
		x.lp = ord && lastof;
		x.eot = e.end && i + 1 == ms.size();
		t->exp.push_back(x);
		cv[CV_LB] += x.lb;
		cv[CV_LP] += x.lp;
		cv[CV_EOT] += x.eot;
		cv[CV_PEZ] += x.pez;
	}
	bool pez = false;
	for (u32 i = 0; i < m->prims.size(); i++)
	{
		u32 isp = m->prims[i].s->isp;
		bool px = false;
		for (const mspan& e : ms)
			px = px || e.s.prim == i;
		if ((isp & GV_ISP_ISPZ) && pez)
			cv[CV_DRAIN]++;
		if ((isp & GV_ISP_ISPZ) && px)
			cvz[(isp >> GV_ISP_ZFUNC_SH) & 7]++;
		pez = pez || (px && (isp & GV_ISP_PEZ) && !(isp & (GV_ISP_BATCH | GV_ISP_NOSHADE)));
	}
	if (ms.empty() || !ms.back().end)
	{
		espan x;
		memset(&x, 0, sizeof(x));
		x.eot = true;
		t->exp.push_back(x);
		cv[CV_EOT0]++;
	}
}

static void cov()
{
	printf("hsr_tb: coverage : %llu batches closed at BATCH_MAX , %llu last_batch , %llu last_prim , %llu eot on a span , %llu eot alone , %llu pez spans , %llu drains , zfunc",
	       (unsigned long long)cv[CV_MAX], (unsigned long long)cv[CV_LB], (unsigned long long)cv[CV_LP], (unsigned long long)cv[CV_EOT], (unsigned long long)cv[CV_EOT0],
	       (unsigned long long)cv[CV_PEZ], (unsigned long long)cv[CV_DRAIN]);
	for (u32 i = 0; i < 8; i++)
		printf(" %llu", (unsigned long long)cvz[i]);
	printf("\n");
}

//the block stream's tile (RTL.md 4.3) : tx bits 0-4 , ty bits 5-8 . ty 16 (efb lines 512 - 527) doesn't fit : the
//field wraps (an open point of the spec , docs/fpga/RTL.md 6.2)
static u32 tfield(u32 t)
{
	return ((t / MDL_TX) << 5 | (t % MDL_TX)) & 0x1FF;
}

//the blocks isp_raster sends for prim i (RTL.md 4.3) : blocks of the bbox x tile , m 0 ones skipped when skip
static void blocks(rtile* t, const gx_prim* p, u32 pi, u32 slot, bool skip)
{
	s32 X0 = (s32)(t->tile % MDL_TX) * 32, Y0 = (s32)(t->tile / MDL_TX) * 32;
	s32 x0 = p->x0 > X0 ? p->x0 : X0, x1 = p->x1 < X0 + 31 ? p->x1 : X0 + 31;
	s32 y0 = p->y0 > Y0 ? p->y0 : Y0, y1 = p->y1 < Y0 + 31 ? p->y1 : Y0 + 31;
	u32 tf = tfield(t->tile);
	n_prims++;
	word w;
	memset(&w, 0, sizeof(w));
	w.prim = pi & 63;
	w.slot = slot;
	w.tile = tf;
	if (x0 > x1 || y0 > y1)
	{
		w.first = w.last = true;
		t->w.push_back(w);
		return;
	}
	u32 in[32] = {}, z[32][32];
	for (u32 y = 0; y < 32; y++)
		for (u32 x = 0; x < 32; x++)
			z[y][x] = (u32)R->next() & 0xFFFFFF;
	mdl_walk wk;
	mdl_walk_start(&wk, p, X0, y0);
	for (s32 y = y0; y <= y1; y++, mdl_walk_next(&wk))
	{
		u32 ly = (u32)(y - Y0);
		in[ly] = mdl_walk_row(&wk, z[ly]);
		for (s32 x = 0; x < 32; x++)
			if (X0 + x < x0 || X0 + x > x1)
				in[ly] &= ~(1u << x);
	}
	size_t first = t->w.size();
	for (s32 r = (y0 - Y0) >> 1; r <= (y1 - Y0) >> 1; r++)
		for (s32 bx = (x0 - X0) >> 2; bx <= (x1 - X0) >> 2; bx++)
		{
			w.r = (u32)r;
			w.bx = (u32)bx;
			w.m = 0;
			for (u32 i = 0; i < 8; i++)
			{
				u32 x = (u32)bx * 4 + (i & 3), y = (u32)r * 2 + (i >> 2);
				w.m |= (in[y] >> x & 1) << i;
				w.z[i] = z[y][x];
			}
			if (skip && !w.m)
				continue;
			w.first = t->w.size() == first;
			t->w.push_back(w);
			n_blocks++;
		}
	if (t->w.size() == first)
	{
		w.r = (u32)(y0 - Y0) >> 1;
		w.bx = (u32)(x0 - X0) >> 2;
		w.m = 0;
		w.first = true;
		t->w.push_back(w);
	}
	t->w.back().last = true;
}

//------------------------------------------------------------------------------------------------ the dut
struct dut
{
	tb<Vcrl_isp_hsr>* t;
	u32 zr_lat;
	u32 zp[2][1024];//the z plane of either buffer
	std::deque<std::pair<u32, u32>> rq;//reads in flight : clocks left , address
	u32 zd[8];
	u32 kg;//tiles since reset (zb parity)
	u32 pez_out;
	std::deque<u64> pez_ret;//when each pez span retires
	u32 stall;
};

static void set192(VlWide<6>& w, const u32* z)
{
	for (u32 i = 0; i < 6; i++)
		w[i] = 0;
	for (u32 l = 0; l < 8; l++)
		for (u32 b = 0; b < 24; b++)
			if (z[l] >> b & 1)
				w[(l * 24 + b) / 32] |= 1u << ((l * 24 + b) % 32);
}
static u32 get24(const VlWide<6>& w, u32 l)
{
	u32 v = 0;
	for (u32 b = 0; b < 24; b++)
		v |= (w[(l * 24 + b) / 32] >> ((l * 24 + b) % 32) & 1) << b;
	return v;
}

//the 4 state slots through the state port (the dut idle)
static void states(dut* d, const u32* isp, const u32* wm)
{
	auto* v = d->t->v;
	for (u32 s = 0; s < 4; s++)
	{
		v->bp_v = 1;
		v->bp_h = 1;
		v->bp_slot = s;
		v->bp_d = 0;
		v->st_isp = isp[s];
		v->st_wmask = wm[s];
		d->t->tick();
	}
	v->bp_v = 0;
	v->bp_h = 0;
}

//runs tiles to their eot spans : tile k's blocks go once tile k - 2's eot span left (its z buffer is free) . false :
//no progress (a deadlock)
static bool drive(dut* d, std::vector<rtile>& ts)
{
	auto* v = d->t->v;
	size_t open = 0, wi = 0;//tiles offered , the next word of tile open - 1 ... in order
	size_t cur = 0;//the tile whose spans come out
	std::vector<u32> kgs(ts.size());
	bool hold = false;
	word hw;
	u64 idle = 0;
	size_t fed = 0;//tile of the word being offered
	for (size_t i = 0; i < ts.size(); i++)
	{
		ts[i].got = 0;
		ts[i].done = false;
	}
	while (cur < ts.size())
	{
		//open the next tile when the one two before it is done
		while (open < ts.size() && (open < cur + 2))
		{
			kgs[open] = d->kg + (u32)open;
			memcpy(d->zp[kgs[open] & 1], ts[open].z0, sizeof(ts[open].z0));
			open++;
		}
		//the next word ; a state load waits for s0 to empty (the words before it decoded their slots)
		v->bp_v = 0;
		v->bp_h = 0;
		if (!hold && fed < open && wi < ts[fed].w.size() && ts[fed].w[wi].st)
		{
			if (!d->t->v->rootp->crl_isp_hsr__DOT__s0_v)
			{
				const word& sw = ts[fed].w[wi++];
				v->bp_v = 1;
				v->bp_h = 1;
				v->bp_slot = sw.slot;
				v->bp_d = 0;
				v->st_isp = sw.isp;
				v->st_wmask = sw.wm;
			}
		}
		else if (!hold && fed < open && !R->pct(d->stall))
		{
			if (wi < ts[fed].w.size())
			{
				hw = ts[fed].w[wi++];
				hold = true;
			}
			if (wi == ts[fed].w.size())
			{
				//the eot word ends the tile's stream
				if (!hold)
				{
					memset(&hw, 0, sizeof(hw));
					hw.eot = true;
					hw.tile = tfield(ts[fed].tile);
					hold = true;
					fed++;
					wi = 0;
				}
			}
		}
		v->blk_v = hold;
		v->blk_prim = hw.prim;
		v->blk_slot = hw.slot;
		v->blk_tile = hw.tile;
		v->blk_r = hw.r;
		v->blk_bx = hw.bx;
		v->blk_m = hw.m;
		set192(v->blk_z, hw.z);
		v->blk_first = hw.first;
		v->blk_last = hw.last;
		v->blk_eot = hw.eot;
		v->sp_rdy = !R->pct(d->stall);
		v->pez_busy = d->pez_out > 0;
		set192(v->zr_d, d->zd);
		v->eval();
		bool in = hold && v->blk_rdy;
		bool out = v->sp_v && v->sp_rdy;
		//the z port , sampled before the edge
		bool zre = v->zr_re;
		u32 zra = v->zr_a, zb = v->zb, zwm = v->zw_m, zwa = v->zw_a, zw[8];
		for (u32 l = 0; l < 8; l++)
			zw[l] = get24(v->zw_d, l);
		if ((zre || zwm) && d->pez_out)
			fail("tile %zu : z access w/ %u pez spans out (late z drain)", cur, d->pez_out);
		espan g;
		memset(&g, 0, sizeof(g));
		u32 gtile = 0;
		if (out)
		{
			g.prim = v->sp_prim;
			g.slot = v->sp_slot;
			g.row = v->sp_row;
			g.mask = v->sp_mask;
			g.fm = v->sp_fm;
			g.pez = v->sp_pez;
			g.lb = v->sp_last_batch;
			g.eot = v->sp_eot;
			g.lp = v->sp_last_prim;
			gtile = v->sp_tile;
		}
		d->t->tick();
		//the ram : the read sees the plane before this edge's write
		if (zre)
			d->rq.push_back(std::make_pair(d->zr_lat, zra));
		for (auto& q : d->rq)
			q.first--;
		if (!d->rq.empty() && d->rq.front().first == 0)
		{
			u32 a = d->rq.front().second;
			for (u32 l = 0; l < 8; l++)
				d->zd[l] = d->zp[zb][((a >> 3) * 2 + (l >> 2)) * 32 + (a & 7) * 4 + (l & 3)];
			d->rq.pop_front();
		}
		for (u32 l = 0; l < 8; l++)
			if (zwm >> l & 1)
				d->zp[zb][((zwa >> 3) * 2 + (l >> 2)) * 32 + (zwa & 7) * 4 + (l & 3)] = zw[l];
		//pez spans retire
		while (!d->pez_ret.empty() && d->pez_ret.front() <= d->t->clk)
		{
			d->pez_ret.pop_front();
			d->pez_out--;
		}
		if (in)
		{
			hold = false;
			idle = 0;
		}
		if (out)
		{
			idle = 0;
			n_spans++;
			if (g.pez)
			{
				d->pez_out++;
				u64 at = d->t->clk + R->u32n(R->pct(50) ? 2 : 40);
				if (!d->pez_ret.empty() && d->pez_ret.back() > at)
					at = d->pez_ret.back();
				d->pez_ret.push_back(at);
			}
			rtile* t = &ts[cur];
			u32 tf = tfield(t->tile);
			if (t->got >= t->exp.size())
				fail("tile %zu (%u) : span %u past the %zu expected", cur, t->tile, t->got, t->exp.size());
			else
			{
				const espan& e = t->exp[t->got];
				bool ok = gtile == tf && g.eot == e.eot && g.mask == e.mask;
				if (e.mask || g.mask)
					ok = ok && g.prim == e.prim && g.slot == e.slot && g.row == e.row && (g.fm & qmask(g.mask)) == e.fm && g.pez == e.pez && g.lb == e.lb && g.lp == e.lp;
				else
					ok = ok && !g.lb && !g.lp && !g.pez;
				if (!ok || verbose)
					printf("%s tile %u span %u : prim %u slot %u row %u mask %016llx fm %016llx pez %u lb %u eot %u lp %u tile %03x | expected prim %u slot %u row %u mask %016llx fm %016llx pez %u lb %u eot %u lp %u\n",
					       ok ? "  " : "hsr: MISMATCH", t->tile, t->got, g.prim, g.slot, g.row, (unsigned long long)g.mask, (unsigned long long)(g.fm & qmask(g.mask)), g.pez, g.lb, g.eot, g.lp, gtile,
					       e.prim, e.slot, e.row, (unsigned long long)e.mask, (unsigned long long)e.fm, e.pez, e.lb, e.eot, e.lp);
				if (!ok)
					fail("tile %zu (%u) : span %u differs", cur, t->tile, t->got);
			}
			t->got++;
			if (g.eot)
			{
				if (t->got != t->exp.size())
					fail("tile %zu (%u) : eot after %u spans , %zu expected", cur, t->tile, t->got, t->exp.size());
				u32 bad = 0;
				for (u32 k = 0; k < 1024; k++)
					bad += d->zp[kgs[cur] & 1][k] != t->zf[k];
				if (bad)
					fail("tile %zu (%u) : %u z words differ", cur, t->tile, bad);
				t->done = true;
				n_tiles++;
				cur++;
			}
		}
		if (++idle > 20000)
		{
			fail("tile %zu : no progress for 20000 clocks (deadlock)", cur);
			return false;
		}
	}
	d->kg += (u32)ts.size();
	//pez spans out drain before the next round's state words
	while (d->pez_out)
	{
		v->blk_v = 0;
		v->pez_busy = 1;
		d->t->tick();
		while (!d->pez_ret.empty() && d->pez_ret.front() <= d->t->clk)
		{
			d->pez_ret.pop_front();
			d->pez_out--;
		}
	}
	v->pez_busy = 0;
	return true;
}

//------------------------------------------------------------------------------------------------ random rounds
static u32 rn(u32 n)
{
	return R->u32n(n);
}

//a random isp word : every z function , z16 , update , field masks , early , batch / noshade / pez mixes
static u32 risp()
{
	u32 cls = rn(10), isp = 0;
	bool ispz = rn(5) != 0;
	isp |= ispz ? GV_ISP_ISPZ | GV_ISP_ZEN : 0;
	isp |= rn(8) << GV_ISP_ZFUNC_SH;
	isp |= rn(3) ? GV_ISP_ZUPD : 0;
	isp |= !rn(6) ? GV_ISP_Z16 : 0;
	isp |= (rn(3) ? 3u : rn(4)) << GV_ISP_LINES_SH;
	isp |= (rn(3) ? 0u : rn(8)) << GV_ISP_FMT_SH;
	isp |= rn(3) ? 0 : GV_ISP_EARLY;
	if (cls < 5)
		isp |= GV_ISP_BATCH | GV_ISP_ATRIV;
	else if (cls < 6)
		isp |= GV_ISP_NOSHADE;
	else if (cls < 8)
		isp |= rn(2) ? GV_ISP_PEZ : 0;
	else
		isp |= rn(2) ? GV_ISP_PEZ | GV_ISP_BATCH : rn(2) ? GV_ISP_NOSHADE | GV_ISP_BATCH
		                                                 : 0;
	if (!rn(20))
		isp = (u32)R->next() & GV_ISP_MASK;
	return isp;
}

static u32 rz(u32 mode)
{
	switch (mode)
	{
	case 0:
		return rn(1 << 24);
	case 1:
		return rn(2) ? rn(256) : 0xFFFFFF - rn(256);
	default:
		return 0x800000 + rn(1 << 12);
	}
}

static gx_rs RS;
//a triangle that touches tile t . near : a small one on the last block of the prim before (the z forward : that
//block's write is still in flight when this prim's first block reads)
static void rprim(rtile* t, std::vector<gx_prim>& ps, gx_prim* p, bool near)
{
	s32 X0 = (s32)(t->tile % MDL_TX) * 32, Y0 = (s32)(t->tile / MDL_TX) * 32;
	s32 nx = 0, ny = 0;
	if (near && !ps.empty())
	{
		const gx_prim* q = &ps.back();
		s32 x1 = q->x1 < X0 + 31 ? q->x1 : X0 + 31, y1 = q->y1 < Y0 + 31 ? q->y1 : Y0 + 31;
		nx = X0 + ((x1 - X0) & ~3);
		ny = Y0 + ((y1 - Y0) & ~1);
	}
	else
		near = false;
	for (u32 tries = 0;; tries++)
	{
		u32 kind = near ? 3 : rn(20);
		if (!ps.empty() && kind == 0)
		{
			*p = ps[rn((u32)ps.size())];//the same triangle , equal z everywhere
			return;
		}
		gx_tri tr;
		memset(&tr, 0, sizeof(tr));
		s32 cx = X0 + 16, cy = Y0 + 16, sz = kind < 3 ? 400 : kind < 6 ? 6
		                                                               : 40;
		if (kind >= 3 && kind < 6)
		{
			cx = X0 + (s32)rn(32);
			cy = Y0 + (s32)rn(32);
		}
		if (near)
		{
			cx = nx + 2;
			cy = ny + 1;
			sz = 4;
		}
		u32 zm = rn(3);
		bool flat = rn(4) == 0;
		u32 zf = rz(zm);
		for (u32 k = 0; k < 3; k++)
		{
			gx_svtx* v = &tr.v[k];
			s32 px = cx + (s32)rn((u32)sz * 2) - sz, py = cy + (s32)rn((u32)sz * 2) - sz;
			v->x = mdl_clampi((px + GX_SU_BIAS) * GX_SU_ONE + (s32)rn(GX_SU_ONE), 0, GX_SU_MAX);
			v->y = mdl_clampi((py + GX_SU_BIAS) * GX_SU_ONE + (s32)rn(GX_SU_ONE), 0, GX_SU_MAX);
			v->z = (f32)(flat ? zf : rz(zm));
			v->w = 1.0f;
		}
		if (!mdl_su_prim(&RS, &tr, p))
			continue;
		if (p->x0 <= X0 + 31 && p->x1 >= X0 && p->y0 <= Y0 + 31 && p->y1 >= Y0)
			return;
		if (tries > 50)
			near = false;
	}
}

static void round_(dut* d, mdl* m, u32 nt)
{
	static mdl_state st[4];
	u32 isp[4], wm[4];
	static const u32 wms[] = { 0xFFFFFF, 0xFFFFFF, 0xFFFF00, 0x00FFFF };
	for (u32 s = 0; s < 4; s++)
	{
		isp[s] = risp();
		wm[s] = rn(4) ? wms[rn(4)] : (u32)R->next() & 0xFFFFFF;
		//now and then two slots w/ the same key : batches across slots
		if (s && !rn(3))
		{
			isp[s] = (isp[s] & ~(7u << GV_ISP_FMT_SH)) | (isp[s - 1] & 7u << GV_ISP_FMT_SH);
			wm[s] = wm[s - 1];
		}
		st[s].isp = isp[s];
		st[s].wmask = wm[s];
	}
	//dense rounds : slot 1 a NOSHADE z update , small prims on the last block of the one before (the z forwards)
	bool dense = !rn(5);
	if (dense)
	{
		isp[1] = GV_ISP_ZEN | GV_ISP_ISPZ | GV_ISP_NOSHADE | GV_ISP_ZUPD | (rn(2) ? 7u : 3u) << GV_ISP_ZFUNC_SH | 3u << GV_ISP_LINES_SH;
		st[1].isp = isp[1];
	}
	//batch heavy rounds : slot 0 a batch state whose prims mostly pass , most prims on it (BATCH_MAX closes)
	bool heavy = !dense && !rn(4);
	if (heavy)
	{
		isp[0] = GV_ISP_ZEN | GV_ISP_ISPZ | GV_ISP_BATCH | GV_ISP_ATRIV | (rn(2) ? 7u : 3u) << GV_ISP_ZFUNC_SH | (rn(2) ? GV_ISP_ZUPD : 0) | 3u << GV_ISP_LINES_SH;
		st[0].isp = isp[0];
	}
	states(d, isp, wm);
	std::vector<rtile> ts(nt);
	for (u32 k = 0; k < nt; k++)
	{
		rtile* t = &ts[k];
		t->tile = rn(MDL_TX) + MDL_TX * rn(16);
		u32 zk = rn(4), zc = rn(1 << 24);
		for (u32 i = 0; i < 1024; i++)
			t->z0[i] = zk == 0 ? 0xFFFFFF : zk == 1   ? zc
			                                : zk == 2 ? rn(1 << 24)
			                                          : (zc + i * 997) & 0xFFFFFF;
		u32 np = heavy ? 33 + rn(32) : 1 + (rn(4) ? rn(16) : rn(64));
		std::vector<gx_prim> ps;
		std::vector<u32> slots;
		m->prims.clear();
		bool skip = rn(2);
		for (u32 i = 0; i < np; i++)
		{
			mdl_prim pr;
			rprim(t, ps, &pr.p, dense && rn(3));
			ps.push_back(pr.p);
			u32 s = rn(4);
			//runs of one slot : batches
			if (i && rn(3))
				s = slots.back();
			if (heavy && rn(10))
				s = 0;
			if (dense)
				s = rn(2) ? 1 : rn(4);
			pr.s = &st[s];
			slots.push_back(s);
			m->prims.push_back(pr);
			blocks(t, &pr.p, i, s, skip);
		}
		model_tile(m, t, slots);
	}
	drive(d, ts);
}

//------------------------------------------------------------------------------------------------ golden vectors
static dut* GD;
static mdl* GM;//the isp run on its own (no state slot flush)
static u32 g_z0[1024], g_tiles, g_loads;
static void gk_tile_begin(mdl* m)
{
	memcpy(g_z0, m->tb_z, sizeof(g_z0));
}
static void gk_pe_px(mdl*, const mdl_state*, u32, u32, const u8*, u32, u32, bool)
{
}
//the tile's prims w/ their isp words and wmasks (from the state records) ; the 4 dut slots hold the most recent ones ,
//a new one loads the least recently used slot between two prims (mid tile , as the cp would when a slot frees)
static u32 gs_isp[4], gs_wm[4], gs_use[4], gs_clk;
static void gk_tile_end(mdl* m)
{
	static std::vector<mdl_state> st;
	std::vector<u32> slots;
	std::vector<rtile> ts(1);
	rtile* t = &ts[0];
	t->tile = m->tile;
	memcpy(t->z0, g_z0, sizeof(g_z0));
	GM->prims.clear();
	st.assign(m->prims.size() + 1, mdl_state());
	for (u32 i = 0; i < m->prims.size(); i++)
	{
		gold_state gs;
		if (gold_state_get(&m->ddr, &m->seg, m->prims[i].p.st, &gs))
		{
			fail("tile %u : state unreadable", m->tile);
			return;
		}
		u32 s = 0;
		while (s < 4 && (gs_isp[s] != gs.isp || gs_wm[s] != gs.wmask))
			s++;
		if (s == 4)
		{
			s = 0;
			for (u32 k = 1; k < 4; k++)
				if (gs_use[k] < gs_use[s])
					s = k;
			gs_isp[s] = gs.isp;
			gs_wm[s] = gs.wmask;
			word w;
			memset(&w, 0, sizeof(w));
			w.st = true;
			w.slot = s;
			w.isp = gs.isp;
			w.wm = gs.wmask;
			t->w.push_back(w);
			g_loads++;
		}
		gs_use[s] = ++gs_clk;
		st[i].isp = gs.isp;
		st[i].wmask = gs.wmask;
		slots.push_back(s);
		mdl_prim pr = m->prims[i];
		pr.s = &st[i];
		GM->prims.push_back(pr);
		blocks(t, &pr.p, i, s, (i & 1) != 0);
	}
	model_tile(GM, t, slots);
	drive(GD, ts);
	g_tiles++;
}

static int gold(const char* path, dut* d)
{
	gold_file g;
	if (!gold_open(&g, path))
	{
		gold_open_err(&g, "hsr_tb", path);
		return 2;
	}
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	cfg.state_slots = 64;
	mdl* m = new mdl;
	GM = new mdl;
	if (!mdl_init(m, &cfg, g.hdr[2]) || !mdl_init(GM, &cfg, 4096))
		return 2;
	static mdl_hooks gh = { gk_tile_begin, hk_isp_z, gk_pe_px, gk_tile_end, 0 };
	m->hk = &gh;
	GM->hk = &hooks;
	GD = d;
	memset(gs_isp, 0xFF, sizeof(gs_isp));
	gold_rec r;
	while (gold_next(&g, &r) && !m->err)
	{
		switch (r.type)
		{
		case GV_INIT:
			mdl_init_efb(m, r.w, gold_init_tmem(&r), gold_init_ring(&r));
			break;
		case GV_MEM:
			if (r.n >= 2 && r.w[0] + r.w[1] <= m->ram.size())
				memcpy(&m->ram[r.w[0]], r.b + 8, r.w[1]);
			break;
		case GV_DDR:
			gold_ddr_write(&m->ddr, r.w[0], r.b + 8, r.w[1]);
			break;
		case GV_CMD:
			mdl_cmd(m, r.w, r.n);
			break;
		default:
			break;
		}
	}
	gold_close(&g);
	if (m->err)
		fail("model error %u : %s", m->err, m->errs);
	cov();
	printf("hsr_tb gold: %s : %u tiles , %u state slot loads , %u spans : %u failures\n", path, g_tiles, g_loads, n_spans, fails);
	return fails != 0 || !g_tiles;
}

int main(int argc, char** argv)
{
	tb_args a;
	const char* gpath = 0;
	std::vector<char*> av;
	av.push_back(argv[0]);
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--gold") && i + 1 < argc)
			gpath = argv[++i];
		else
			av.push_back(argv[i]);
	}
	if (!tb_parse(&a, (int)av.size(), av.data()))
		return 2;
	verbose = a.verbose;
	tb_rng rng(a.seed);
	R = &rng;
	memset(&RS, 0, sizeof(RS));
	RS.ofs_x = RS.ofs_y = GX_SU_BIAS;
	RS.sc_x1 = MDL_EFB_W - 1;
	RS.sc_y1 = MDL_EFB_H - 1;
	RS.bx0 = RS.ofs_x;
	RS.by0 = RS.ofs_y;
	RS.bx1 = RS.sc_x1 + RS.ofs_x;
	RS.by1 = RS.sc_y1 + RS.ofs_y;
	dut d;
	memset(d.zp, 0, sizeof(d.zp));
	memset(d.zd, 0, sizeof(d.zd));
	d.t = new tb<Vcrl_isp_hsr>;
	d.zr_lat = ZR_LAT;
	d.kg = 0;
	d.pez_out = 0;
	d.stall = gpath ? 10 : a.stall;
	if (gpath)
	{
		int rc = gold(gpath, &d);
		delete d.t;
		return rc;
	}
	mdl_cfg cfg;
	mdl_cfg_default(&cfg);
	cfg.batch_max = BATCH_MAX;
	mdl* m = new mdl;
	if (!mdl_init(m, &cfg, 4096))
		return 2;
	m->hk = &hooks;
	for (u32 i = 0; i < a.iters && fails < 20; i++)
	{
		//some rounds w/o stalls : full rate
		d.stall = i % 4 == 3 ? 0 : a.stall;
		round_(&d, m, 1 + rn(6));
	}
	cov();
	printf("hsr_tb: %u rounds , %u tiles , %u prims , %u blocks , %u spans , %llu clocks : %u failures\n", a.iters, n_tiles, n_prims, n_blocks, n_spans, (unsigned long long)d.t->clk, fails);
	delete d.t;
	return fails != 0;
}
