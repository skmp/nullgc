//isp : per prim of the tile's list (COMMANDS.md 6.2 - 6.4) : coverage (mdl_walk_* , 32 lanes a row , the tile x
//bbox rect) , field mask , depth in the isp (ISPZ prims , after the late z drain) , then by class : NOSHADE (z only) ,
//BATCH (winner tag per pixel , hidden surface removal inside the batch) , ordered (close the batch , spans of the
//surviving pixels in quad row order) . the cutter turns a closed batch into spans , one prim's rows at a time . the 4
//bit coverage of the pixel's quad goes w/ the tag , for the fog (one z a quad , setup/fog.h)
//
//spans go through the span queue (pixel credits) to the tsp ; the model runs each span through the tsp / pe as it
//is emitted , which is the order the hw retires them in (the queue is in order) , so the late z drain is exact by
//construction and only costs clocks
#include "mdl.h"

//a span into the queue : waits for pixel credits , then the tsp / pe run it
static void emit(mdl* m, mdl_span* sp, double* t)
{
	u32 px = (u32)__builtin_popcountll(sp->mask);
	double t0 = *t;
	auto& q = m->credit;
	while (!q.empty() && q.front().first <= *t)
	{
		m->credit_px -= q.front().second;
		q.erase(q.begin());
	}
	while (!q.empty() && m->credit_px + px > m->c.spanq_px)
	{
		if (q.front().first > *t)
			*t = q.front().first;
		m->credit_px -= q.front().second;
		q.erase(q.begin());
	}
	if (*t > t0)
		m->perf[P_ISP_STALL] += (u64)(*t - t0);
	sp->t = *t;
	//a bench that takes the spans itself (fpga/sim) : the tsp doesn't run
	if (m->hk && m->hk->span && m->hk->span(m, sp))
		return;
	double done = mdl_tsp_span(m, sp);
	q.push_back(std::make_pair(done, px));
	m->credit_px += px;
}

void mdl_isp_tile_begin(mdl* m)
{
	memset(m->valid, 0, sizeof(m->valid));
	m->batch.clear();
	m->at_prim = ~0u;
}

//the cutter : the winners of the open batch as spans , per prim then per quad row
static void close_batch(mdl* m)
{
	if (m->batch.empty())
		return;
	m->perf[P_BATCHES]++;
	double t = m->cut_t > m->isp_t ? m->cut_t : m->isp_t;
	u32 nb = (u32)m->batch.size();
	for (u32 b = 0; b < nb; b++)
	{
		for (u32 r = 0; r < 16; r++)
		{
			u64 mk = 0, fm = 0;
			for (u32 i = 0; i < 2; i++)
				for (u32 x = 0; x < 32; x++)
				{
					u32 k = (r * 2 + i) * 32 + x;
					if (m->valid[k] && m->tag[k] == b)
					{
						mk |= 1ull << (i * 32 + x);
						fm |= (u64)m->tfm[k] << (x >> 1) * 4;
					}
				}
			if (!mk)
				continue;
			mdl_span sp;
			sp.prim = m->batch[b];
			sp.row = r;
			sp.mask = mk;
			sp.fm = fm;
			sp.pez = false;
			sp.last_batch = false;
			sp.last_prim = false;
			t += m->c.cut_clk;
			emit(m, &sp, &t);
		}
	}
	m->cut_t = t;
	memset(m->valid, 0, sizeof(m->valid));
	m->batch.clear();
}

void mdl_isp_prim(mdl* m, u32 pi)
{
	const mdl_prim* pr = &m->prims[pi];
	const gx_prim* p = &pr->p;
	const mdl_state* s = pr->s;
	u32 isp = s->isp;
	s32 X0 = (s32)(m->tile % MDL_TX) * MDL_TS, Y0 = (s32)(m->tile / MDL_TX) * MDL_TS;
	s32 x0 = p->x0 > X0 ? p->x0 : X0, x1 = p->x1 < X0 + 31 ? p->x1 : X0 + 31;
	s32 y0 = p->y0 > Y0 ? p->y0 : Y0, y1 = p->y1 < Y0 + 31 ? p->y1 : Y0 + 31;
	m->perf[P_REFS]++;
	double t = m->isp_t + m->c.isp_prim_clk;
	if (x0 > x1 || y0 > y1)
	{
		m->perf[P_PRIM_EMPTY]++;
		m->isp_t = t;
		return;
	}
	bool ispz = isp & GV_ISP_ISPZ, z16 = isp & GV_ISP_Z16, zupd = isp & GV_ISP_ZUPD;
	u32 zfunc = (isp >> GV_ISP_ZFUNC_SH) & 7, lines = (isp >> GV_ISP_LINES_SH) & 3;
	//late z drain : the pe retires every earlier PEZ span of the tile before the isp touches z
	if (ispz && m->pez_t > t)
	{
		m->perf[P_LATEZ_DRAINS]++;
		m->perf[P_ISP_STALL] += (u64)(m->pez_t - t);
		t = m->pez_t;
	}
	//coverage + depth , one pixel row a lane set
	u64 rows[16] = {}, frows[16] = {};//frows : for the fog , covered , and through the depth test only w/ early z
	u32 npx = 0;
	mdl_walk w;
	mdl_walk_start(&w, p, X0, y0);
	for (s32 y = y0; y <= y1; y++, mdl_walk_next(&w))
	{
		u32 ly = (u32)(y - Y0);
		//field mask : bit 0 even rows , bit 1 odd rows . it masks the writes only , the fog sees every row (early z
		//tested there , not updated)
		bool on = lines >> (y & 1) & 1;
		u32 lz[32], in = mdl_walk_row(&w, lz);
		for (s32 x = x0; x <= x1; x++)
		{
			if (!(in >> (x - X0) & 1))
				continue;
			u32 k = ly * 32 + (u32)(x - X0);
			u64 pb = 1ull << ((ly & 1) * 32 + (u32)(x - X0));
			if (!(isp & GV_ISP_EARLY) || !ispz)
				frows[ly >> 1] |= pb;
			if (!on && !(ispz && isp & GV_ISP_EARLY))
				continue;
			if (ispz)
			{
				u32 z = lz[x - X0];
				u32 zz = z16 ? z & 0xFFFF00 : z;
				if (m->hk && on)
					m->hk->isp_z(m, k, z, zfunc, zupd, z16);
				bool pass;
				switch (zfunc)
				{
				case 0:
					pass = false;
					break;
				case 1:
					pass = zz < m->tb_z[k];
					break;
				case 2:
					pass = zz == m->tb_z[k];
					break;
				case 3:
					pass = zz <= m->tb_z[k];
					break;
				case 4:
					pass = zz > m->tb_z[k];
					break;
				case 5:
					pass = zz != m->tb_z[k];
					break;
				case 6:
					pass = zz >= m->tb_z[k];
					break;
				default:
					pass = true;
					break;
				}
				if (!pass)
					continue;
				if (isp & GV_ISP_EARLY)
					frows[ly >> 1] |= pb;
				if (!on)
					continue;
				if (zupd)
				{
					m->tb_z[k] = zz;
					m->tb_zw = true;
				}
			}
			rows[ly >> 1] |= pb;
			npx++;
		}
	}
	t += (double)(y1 - y0 + 1) * m->c.isp_row_clk;
	m->perf[P_ISP_PX] += npx;
	u64* cv = m->cov;
	cv[C_ISP_FIELD] += lines != 3;
	cv[C_ISP_EARLYZ] += ispz && !(s->isp & GV_ISP_ATRIV);
	cv[C_ISP_ATRIVZ] += ispz && (s->isp & GV_ISP_ATRIV);
	if (npx)
		cv[isp & GV_ISP_NOSHADE ? C_ISP_NOSHADE : isp & GV_ISP_BATCH ? C_ISP_BATCH
		                                                             : C_ISP_ORDERED]++;
	if (!npx)
		m->perf[P_PRIM_EMPTY]++;
	if ((isp & GV_ISP_NOSHADE) || !npx)
	{
		m->isp_t = t;
		return;
	}
	if (isp & GV_ISP_BATCH)
	{
		u32 fmt = (isp >> GV_ISP_FMT_SH) & 7;
		if (!m->batch.empty() && (m->bkey_fmt != fmt || m->bkey_wm != s->wmask || m->batch.size() >= m->c.batch_max))
		{
			m->isp_t = t;
			close_batch(m);
		}
		m->bkey_fmt = fmt;
		m->bkey_wm = s->wmask;
		u16 b = (u16)m->batch.size();
		m->batch.push_back(pi);
		for (u32 r = 0; r < 16; r++)
			for (u32 i = 0; i < 64; i++)
				if (rows[r] >> i & 1)
				{
					u32 k = (r * 2 + (i >> 5)) * 32 + (i & 31);
					m->tag[k] = b;
					m->tfm[k] = (u8)(frows[r] >> (i & 30) & 3) | (u8)((frows[r] >> (32 + (i & 30)) & 3) << 2);
					m->valid[k] = true;
				}
		m->perf[P_BATCH_PX] += npx;
		m->isp_t = t;
		return;
	}
	//ordered
	m->isp_t = t;
	close_batch(m);
	if (m->cut_t > t)
		t = m->cut_t;
	m->perf[P_ORDERED]++;
	for (u32 r = 0; r < 16; r++)
	{
		if (!rows[r])
			continue;
		mdl_span sp;
		sp.prim = pi;
		sp.row = r;
		sp.mask = rows[r];
		sp.fm = 0;
		for (u32 q = 0; q < 16; q++)
			sp.fm |= ((frows[r] >> (q * 2) & 3) | (frows[r] >> (32 + q * 2) & 3) << 2) << (q * 4);
		sp.pez = (isp & GV_ISP_PEZ) != 0;
		sp.last_batch = false;
		sp.last_prim = false;
		emit(m, &sp, &t);
	}
	m->isp_t = t;
}

void mdl_isp_flush(mdl* m)
{
	close_batch(m);
}

void mdl_isp_tile_end(mdl* m)
{
	close_batch(m);
	if (m->cut_t > m->isp_t)
		m->isp_t = m->cut_t;
}
