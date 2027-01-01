//command processor and tile sequencer : ring commands (COMMANDS.md 4) , SEGMENT -> tiles in table order (load or
//synthesise from a pending clear , run the list , store what changed , ZDEAD) , state slots , TMEM loads ,
//invalidates , EFB_RESET , the efb as the copy unit and the aperture see it (sdram + pending state , 9.2)
//
//timing : one sdram timeline for tile loads / stores , ping-pong tile buffers (tile k + 1 loads while k renders ,
//into the buffer tile k - 1 stored from) , the isp starts a tile once its load is in
#include "mdl.h"
#include "mdl_suc.h"

const char* mdl_perf_name[P_N] = {
	"busy clocks", "segments", "tiles run", "prim refs", "prims w/o pixels", "batches", "ordered prims", "spans",
	"quads shaded", "pixels written", "isp stall clocks", "tsp stall clocks", "pe stall clocks", "late z drains",
	"texture requests", "texture line misses", "texture lines prefetched", "sdram bytes read", "sdram bytes written",
	"ddr3 bytes read", "ddr3 bytes written", "tile colour loads skipped", "tile z loads skipped", "tile colour stores",
	"tile z stores", "z stores elided", "copies", "tmem loads", "texture line lookups", "prim record bytes",
	"state bytes", "texture fill bytes", "isp pixels", "shaded pixels", "batch pixels (pre hsr)",
	"dependent texture requests", "tsp texture wait clocks", "tile list references"
};

const char* mdl_cov_name(u32 i, char* b, u32 n)
{
	static const char* tf[16] = { "I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "RGBA8", "fmt 7", "CI4", "CI8", "CI14X2", "fmt 11",
	                              "fmt 12", "fmt 13", "CMPR", "fmt 15" };
	static const char* nm[C_N] = {};
	if (!nm[C_TEX_TMEM])
	{
		nm[C_TEX_TMEM] = "tex : preloaded (tmem) map";
		nm[C_TEX_RAM] = "tex : ram map";
		nm[C_TEX_LIN] = "tex : bilinear";
		nm[C_TEX_NEAR] = "tex : nearest";
		nm[C_TEX_TRI] = "tex : linear mip blend";
		nm[C_TEX_MIPN] = "tex : nearest mip , level > 0";
		nm[C_TEX_CLAMP] = "tex : wrap clamp (per axis)";
		nm[C_TEX_REPEAT] = "tex : wrap repeat (per axis)";
		nm[C_TEX_MIRROR] = "tex : wrap mirror (per axis)";
		nm[C_TEX_NPOT] = "tex : repeat / mirror non power of 2";
		nm[C_TLUT + 0] = "tex : tlut IA8";
		nm[C_TLUT + 1] = "tex : tlut RGB565";
		nm[C_TLUT + 2] = "tex : tlut RGB5A3";
		nm[C_TEX_BADLVL] = "tex : level outside ram (0 texels)";
		nm[C_TEX_BADFMT] = "tex : unknown format (0 texels)";
		nm[C_PE_BLEND] = "pe : blend";
		nm[C_PE_LOGIC] = "pe : logic op (not copy)";
		nm[C_PE_DITHER] = "pe : dither";
		nm[C_PE_DSTA] = "pe : dst alpha";
		nm[C_PE_FOG] = "pe : fog";
		nm[C_PE_LATEZ] = "pe : late z (PEZ)";
		nm[C_PE_FMT + 0] = "pe : efb RGB8_Z24";
		nm[C_PE_FMT + 1] = "pe : efb RGBA6_Z24";
		nm[C_PE_FMT + 2] = "pe : efb RGB565_Z16";
		nm[C_PE_FMT + 3] = "pe : efb Z24 (or other) format draw";
		nm[C_PE_WMASK] = "pe : colour or alpha update off";
		nm[C_PE_Z16] = "pe : z16 compare";
		nm[C_TEV_IND] = "tev : indirect stages";
		nm[C_TEV_ZTEX] = "tev : z texture";
		nm[C_TEV_AKILL] = "tev : alpha test can kill";
		nm[C_TEV_GT4] = "tev : more than 4 stages";
		nm[C_TEV_DEP] = "tev : dependent texture requests";
		nm[C_ISP_BATCH] = "isp : batch prims";
		nm[C_ISP_ORDERED] = "isp : ordered prims";
		nm[C_ISP_NOSHADE] = "isp : z only prims (NOSHADE)";
		nm[C_ISP_FIELD] = "isp : field mask";
		nm[C_ISP_EARLYZ] = "isp : early z , alpha test can kill";
		nm[C_ISP_ATRIVZ] = "isp : z in the isp , trivial alpha test";
		nm[C_CP_XFB] = "copy : xfb";
		nm[C_CP_GAMMA] = "copy : gamma";
		nm[C_CP_YSCALE] = "copy : xfb y scale";
		nm[C_CP_ZSRC] = "copy : z source";
		nm[C_CP_BOX] = "copy : box filter";
		nm[C_CP_FILT] = "copy : vertical filter not identity";
		nm[C_CP_INTEN] = "copy : texture , y";
		nm[C_CP_CLAMP] = "copy : filter clamp top / bottom";
		nm[C_CP_RING] = "copy : grid pixels from the ring";
		nm[C_CP_FIELD] = "copy : xfb field mode";
		nm[C_CL_FULL] = "clear : whole tiles (pending)";
		nm[C_CL_PART] = "clear : partial tiles (sdram)";
		nm[C_CL_Z] = "clear : z written (tiles)";
		nm[C_ZDEAD] = "ZDEAD : z stores elided";
		nm[C_PEEK] = "aperture : peek";
		nm[C_POKE] = "aperture : poke";
		nm[C_PRELOAD] = "PRELOAD";
		nm[C_TLUTLOAD] = "TLUT_LOAD";
		nm[C_TEXINVAL] = "TEX_INVAL";
		nm[C_EFBRESET] = "EFB_RESET";
	}
	if (i < C_TFMT + 16)
		snprintf(b, n, "tex : format %s", tf[i - C_TFMT]);
	else if (i >= C_CP_TF && i < C_CP_TF + 16)
		snprintf(b, n, "copy : texture format %u", i - C_CP_TF);
	else
		snprintf(b, n, "%s", nm[i] ? nm[i] : "");
	return b;
}

void mdl_cfg_default(mdl_cfg* c)
{
	c->core_mhz = 100;
	c->batch_max = 32;
	c->state_slots = 4;
	c->spanq_px = 512;
	c->isp_prim_clk = 4;
	c->isp_row_clk = 1;
	c->cut_clk = 1;
	c->tev_par = 4;
	c->tsp_pipe = 8;
	c->pe_lat = 6;
	c->tex_kb = 32;
	c->tex_ways = 1;
	c->tex_q = 32;
	c->tex_out = 4;
	c->tex_hit = 2;
	c->ddr_lat = 40;
	c->ddr_line = 4;
	c->sdram_bpc = 1.5;
}

bool mdl_init(mdl* m, const mdl_cfg* c, u32 ram_bytes)
{
	m->c = *c;
	m->hk = 0;
	gold_su = suc_setup;
	if (m->c.tex_ways < 1)
		m->c.tex_ways = 1;
	if (m->c.batch_max < 1)
		m->c.batch_max = 1;
	if (m->c.tev_par < 1)
		m->c.tev_par = 1;
	if (m->c.state_slots < 1)
		m->c.state_slots = 1;
	m->ram.assign(ram_bytes, 0);
	memset(m->tmem, 0, sizeof(m->tmem));
	memset(m->sd_c, 0, sizeof(m->sd_c));
	memset(m->sd_z, 0, sizeof(m->sd_z));
	memset(m->ts, 0, sizeof(m->ts));
	u32 lines = m->c.tex_kb * 1024 / 32;
	m->tc_sets = lines / m->c.tex_ways ? lines / m->c.tex_ways : 1;
	mdl_line e;
	memset(&e, 0, sizeof(e));
	e.tag = ~0u;
	m->tc.assign(m->tc_sets * m->c.tex_ways, e);
	m->tc_use = 0;
	m->cur_req = 0;
	m->qreq.reserve(TEV_FETCH_MAX + 4);
	m->st.resize(m->c.state_slots);
	for (mdl_state& s : m->st)
	{
		memset(&s, 0, sizeof(s));
		s.hdr = ~0u;
		s.tev = tev_create();
		if (!s.tev)
			return false;
	}
	m->st_use = 0;
	m->isp_t = m->cut_t = m->tsp_f = m->tsp_b = m->pe_t = m->pez_t = m->ind_t = 0;
	m->sd_t = m->port_t = m->seg_t0 = m->now = 0;
	m->out_t.assign(m->c.tex_out ? m->c.tex_out : 1, 0);
	m->rq_c.assign(m->c.tex_q ? m->c.tex_q : 1, 0);
	m->rq_i = 0;
	m->credit.clear();
	m->credit_px = 0;
	m->zd_pend = false;
	memset(m->perf, 0, sizeof(m->perf));
	memset(m->cov, 0, sizeof(m->cov));
	m->err = m->err_d = 0;
	m->errs[0] = 0;
	return true;
}

void mdl_term(mdl* m)
{
	for (mdl_state& s : m->st)
		if (s.tev)
			tev_destroy(s.tev);
	m->st.clear();
}

void mdl_error(mdl* m, u32 code, const char* what, u32 data)
{
	if (m->err)
		return;
	m->err = code;
	m->err_d = data;
	snprintf(m->errs, sizeof(m->errs), "error 0x%02X : %s", code, what);
}

//efb , pending state applied

static INLINE u32 tile_of(u32 x, u32 y)
{
	return (y >> 5) * MDL_TX + (x >> 5);
}

u32 mdl_efb_rd(const mdl* m, u32 x, u32 y, bool z)
{
	u32 t = tile_of(x, y), i = (y & 31) * 32 + (x & 31);
	const mdl_tst* s = &m->ts[t];
	if (z)
		return s->zpend ? s->zval : m->sd_z[t][i];
	return s->cpend ? (m->sd_c[t][i] & ~s->cmask) | (s->cval & s->cmask) : m->sd_c[t][i];
}

void mdl_tile_flush(mdl* m, u32 t)
{
	mdl_tst* s = &m->ts[t];
	if (s->cpend)
	{
		for (u32 i = 0; i < 1024; i++)
			m->sd_c[t][i] = (m->sd_c[t][i] & ~s->cmask) | (s->cval & s->cmask);
		if (s->cmask != 0xFFFFFF)
			m->perf[P_SD_RD] += 4096;
		m->perf[P_SD_WR] += 4096;
		s->cpend = false;
	}
	if (s->zpend)
	{
		for (u32 i = 0; i < 1024; i++)
			m->sd_z[t][i] = s->zval;
		m->perf[P_SD_WR] += 4096;
		s->zpend = false;
	}
}

void mdl_efb_wr(mdl* m, u32 x, u32 y, bool z, u32 v)
{
	u32 t = tile_of(x, y), i = (y & 31) * 32 + (x & 31);
	mdl_tile_flush(m, t);
	(z ? m->sd_z : m->sd_c)[t][i] = v & 0xFFFFFF;
	m->perf[P_SD_WR] += 4;
}

void mdl_tile_get(const mdl* m, u32 t, u32* c, u32* z)
{
	const mdl_tst* s = &m->ts[t];
	for (u32 i = 0; i < 1024; i++)
	{
		c[i] = s->cpend ? (m->sd_c[t][i] & ~s->cmask) | (s->cval & s->cmask) : m->sd_c[t][i];
		z[i] = s->zpend ? s->zval : m->sd_z[t][i];
	}
}

void mdl_tile_set(mdl* m, u32 t, const u32* c, const u32* z)
{
	memcpy(m->sd_c[t], c, 4096);
	if (z)
	{
		memcpy(m->sd_z[t], z, 4096);
		m->ts[t].zpend = false;
	}
	m->ts[t].cpend = false;
}

void mdl_init_efb(mdl* m, const u32* tiles, const u8* tmem, const u8* ring)
{
	memcpy(m->cring, ring, sizeof(m->cring));
	for (u32 t = 0; t < MDL_TILES; t++)
	{
		memcpy(m->sd_c[t], tiles + t * 2048, 4096);
		memcpy(m->sd_z[t], tiles + t * 2048 + 1024, 4096);
		memset(&m->ts[t], 0, sizeof(m->ts[t]));
	}
	memcpy(m->tmem, tmem, MDL_TMEM);
	mdl_tc_drop(m, 2);
}

//state slots : decoded states keyed by header offset , lru ; a slot an open batch prim uses is pinned (the isp
//closes the batch when every slot is pinned)
static bool pinned(const mdl* m, const mdl_state* s)
{
	for (u32 b : m->batch)
		if (m->prims[b].s == s)
			return true;
	return false;
}

static mdl_state* state_get(mdl* m, u32 hdr)
{
	for (mdl_state& s : m->st)
		if (s.hdr == hdr)
		{
			s.use = ++m->st_use;
			return &s;
		}
	mdl_state* v = 0;
	mdl_state* last = 0;
	for (mdl_state& s : m->st)
	{
		if (!last || s.use > last->use)
			last = s.hdr != ~0u ? &s : last;
		if (pinned(m, &s))
			continue;
		if (!v || s.use < v->use)
			v = &s;
	}
	if (!v)
	{
		mdl_isp_flush(m);
		for (mdl_state& s : m->st)
			if (!v || s.use < v->use)
				v = &s;
	}
	gold_state gs;
	const char* e = gold_state_get(&m->ddr, &m->seg, hdr, &gs);
	if (e)
	{
		mdl_error(m, strstr(e, "address") ? 0x03 : 0x04, e);
		return 0;
	}
	//fetch : the header , the groups that differ from the most recent slot's
	static const u32 gw[4] = { GV_PE_WORDS, GV_TEVC_WORDS, GV_TEVK_WORDS, GV_TEX_WORDS };
	u32 by = 32;
	for (u32 k = 0; k < 4; k++)
		if (!last || last->grp[k] != gs.grp[k])
			by += gw[k] * 4;
	m->perf[P_STATE_BYTES] += by;
	m->perf[P_DDR_RD] += by;
	tev_ctx* tv = v->tev;
	v->hdr = hdr;
	v->isp = gs.isp;
	v->wmask = gs.wmask;
	memcpy(v->grp, gs.grp, sizeof(v->grp));
	gs.snap.seq = (u32)(m->st_use + 1);
	tev_setup(tv, &gs.snap);
	mdl_tsp_state(v);
	mdl_tev_setup(&v->tv, &gs.snap);
	for (u32 n = 0; n < 8; n++)
		mdl_tex_setup(&v->map[n], &gs.snap, n, m);
	mdl_pe_setup(v, &gs.snap);
	v->nstages = ((gs.snap.bp[BP_GENMODE] >> 10) & 15) + 1;
	v->nind = (gs.snap.bp[BP_GENMODE] >> 16) & 7;
	v->zop = v->tv.zop;
	v->use = ++m->st_use;
	return v;
}

//sdram timeline : a transfer of n bytes that may start at t0 , returns when it ends
static double sd_xfer(mdl* m, double t0, u32 n)
{
	double s = m->sd_t > t0 ? m->sd_t : t0;
	m->sd_t = s + n / m->c.sdram_bpc;
	return m->sd_t;
}

static u32 tile_load_bytes(mdl* m, u32 t, bool count)
{
	const mdl_tst* s = &m->ts[t];
	u32 n = 0;
	if (s->cpend && s->cmask == 0xFFFFFF)
	{
		if (count)
			m->perf[P_C_LOAD_SKIP]++;
	}
	else
		n += 4096;
	if (s->zpend)
	{
		if (count)
			m->perf[P_Z_LOAD_SKIP]++;
	}
	else
		n += 4096;
	return n;
}

//its box is the core's to make : a triangle outside its tile is another error , w/ other data
static INLINE bool c_own(const gold_seg* s, const gold_cprim* c, u32 e)
{
	return s->recs && (e == GV_ERR_TILE || (!e && c->own));
}

static void run_segment(mdl* m, const u32* w, u32 n, bool recs)
{
	gold_seg* sg = &m->seg;
	if (!gold_seg_parse(w, n, sg, recs))
	{
		mdl_error(m, 0x04, "bad SEGMENT payload");
		return;
	}
	m->perf[P_SEGS]++;
	m->seg_t0 = m->now > m->sd_t ? m->now : m->sd_t;
	double t0 = m->seg_t0;
	m->isp_t = m->cut_t = m->tsp_f = m->tsp_b = m->pe_t = m->pez_t = t0;
	m->now = t0;
	for (mdl_state& s : m->st)
		s.hdr = ~0u;
	bool seen[MDL_TILES] = {};
	std::vector<gold_tile> tl(sg->ntiles);
	for (u32 i = 0; i < sg->ntiles; i++)
	{
		tl[i] = gold_seg_tile(&m->ddr, sg, i);
		if (tl[i].t >= MDL_TILES || seen[tl[i].t])
		{
			mdl_error(m, 0x06, "tile index out of range or listed twice");
			return;
		}
		seen[tl[i].t] = true;
	}
	m->perf[P_DDR_RD] += sg->ntiles * 16;
	std::vector<double> ld(sg->ntiles + 1, t0), stdone(sg->ntiles + 1, t0);
	if (sg->ntiles)
	{
		u32 b = tile_load_bytes(m, tl[0].t, false);
		ld[0] = sd_xfer(m, t0, b);
	}
	std::vector<u32> refs;
	const u32 VS = 16;//(crl_su's)
	u32 vc[VS], vn = 0;//compact prims : the unit's vertex cache , in ring order (crl_su_vc)
	memset(vc, 0xFF, sizeof(vc));
	for (u32 k = 0; k < sg->ntiles && !m->err; k++)
	{
		u32 t = tl[k].t;
		//prefetch the next tile's load into the buffer tile k - 1 used
		if (k + 1 < sg->ntiles)
			ld[k + 1] = sd_xfer(m, k ? stdone[k - 1] : t0, tile_load_bytes(m, tl[k + 1].t, false));
		u32 lb = tile_load_bytes(m, t, true);
		m->perf[P_SD_RD] += lb;
		if (!gold_tile_refs(&m->ddr, sg, &tl[k], &refs))
		{
			mdl_error(m, 0x04, "bad tile list chunk chain");
			return;
		}
		m->perf[P_DDR_RD] += ((tl[k].n + GV_CHUNK_REFS - 1) / GV_CHUNK_REFS) * 64;
		m->perf[P_TILES]++;
		m->perf[P_LREFS] += refs.size();
		//load (or synthesise) into the tile buffer
		m->tile = t;
		mdl_tile_get(m, t, m->tb_c, m->tb_z);
		m->tb_cw = m->tb_zw = false;
		if (m->hk)
			m->hk->tile_begin(m);
		if (m->isp_t < ld[k])
			m->isp_t = ld[k];
		m->prims.clear();
		m->prims.reserve(refs.size());
		mdl_isp_tile_begin(m);
		s32 tx = (s32)(t % MDL_TX), ty = (s32)(t / MDL_TX);
		for (u32 r : refs)
		{
			//its triangles , lowest first (a prim's reference w/o s->recs : one)
			u32 left = sg->recs ? r & GV_REF_TRIS : 1;
			//a record : read once , w/ the first
			u32 pb = !sg->compact ? 21 * 4 : sg->recs && (r & GV_REF_LIST) ? GV_REC_LIST_WORDS * 4
			                                                               : 4 * 4;
			do
			{
				mdl_prim pr;
				gold_cprim c;
				u32 e = 0;
				if (sg->compact)
					e = gold_tri(&m->ddr, sg, r, left ? (u32)__builtin_ctz(left) : 0, &c);
				const u32 rx = c_own(sg, &c, e) ? c.p.st << 10 | (u32)ty << 5 | (u32)tx : r;
				left &= left - 1;
				if (e == GV_ERR_TILE)
				{
					mdl_error(m, e, "a record's triangle w/ an empty box", rx);
					return;
				}
				if (sg->compact && !e)
				{
					const u32* v[3] = { c.v[0], c.v[1], c.v[2] };
					suc_setup(&c.d, &c.p, v, &pr.p);
				}
				if (e || (!sg->compact && !gold_prim(&m->ddr, sg, r, &pr.p)))
				{
					mdl_error(m, 0x04, sg->recs ? "a bad reference or record" : "prim reference outside the arena", r);
					return;
				}
				if (tx < pr.p.x0 / 32 || tx > pr.p.x1 / 32 || ty < pr.p.y0 / 32 || ty > pr.p.y1 / 32)
				{
					mdl_error(m, rx == r ? 0x04 : GV_ERR_TILE, "prim listed in a tile its bbox doesn't touch", rx);
					return;
				}
				u32 ncol = (pr.p.flags >> GX_PF_NCOL_SH) & 3, ntex = pr.p.flags & GX_PF_NTEX;
				for (u32 i = 0; i < 3 && sg->compact; i++)
				{
					u32 j = 0;
					while (j < VS && vc[j] != c.p.v[i])
						j++;
					if (j < VS)
						continue;
					vc[vn++ % VS] = c.p.v[i];
					//whole 16 byte beats
					pb += ((c.p.v[i] * 8 + suc_vwords(&c.d) * 4 + 15) & ~15u) - ((c.p.v[i] * 8) & ~15u);
				}
				m->perf[P_PRIM_BYTES] += pb;
				pr.s = state_get(m, pr.p.st);
				if (!pr.s)
					return;
				m->prims.push_back(pr);
				u64 a0 = m->perf[P_ISP_PX];
				mdl_isp_prim(m, (u32)m->prims.size() - 1);
				//a record's attributes are fetched only for prims w/ pixels through the isp
				if (m->perf[P_ISP_PX] > a0 && !sg->compact)
				{
					m->perf[P_PRIM_BYTES] += (12 * ncol + 18 * ntex) * 4;
					m->perf[P_DDR_RD] += (12 * ncol + 18 * ntex) * 4;
				}
				m->perf[P_DDR_RD] += pb;
				pb = 0;
			}
			while (left);
		}
		mdl_isp_tile_end(m);
		double end = m->now > m->isp_t ? m->now : m->isp_t;
		if (m->hk)
			m->hk->tile_end(m);
		//store what changed ; ZDEAD : no z store for tiles fully inside the rect
		u32 sb = 0;
		if (m->tb_cw)
		{
			memcpy(m->sd_c[t], m->tb_c, 4096);
			m->ts[t].cpend = false;
			m->perf[P_C_STORE]++;
			sb += 4096;
		}
		if (m->tb_zw)
		{
			u32 x0 = (u32)tx * 32, y0 = (u32)ty * 32, y1 = y0 + 31 < MDL_EFB_H - 1 ? y0 + 31 : MDL_EFB_H - 1;
			bool dead = sg->zdead && x0 >= sg->zx0 && x0 + 31 <= sg->zx1 && y0 >= sg->zy0 && y1 <= sg->zy1;
			if (dead)
			{
				m->perf[P_Z_ELIDED]++;
				m->cov[C_ZDEAD]++;
			}
			else
			{
				memcpy(m->sd_z[t], m->tb_z, 4096);
				m->ts[t].zpend = false;
				m->perf[P_Z_STORE]++;
				sb += 4096;
			}
		}
		m->perf[P_SD_WR] += sb;
		stdone[k] = sb ? sd_xfer(m, end, sb) : end;
		m->credit.clear();
		m->credit_px = 0;
	}
	double e = m->now > m->sd_t ? m->now : m->sd_t;
	if (m->isp_t > e)
		e = m->isp_t;
	m->now = e;
	m->perf[P_BUSY] += (u64)(e - t0);
	if (sg->zdead)
	{
		m->zd_pend = true;
		m->zd_seg = *sg;
	}
}

//tmem_load : n 32 byte lines from guest ram , 0 when not in ram , dst wraps at 1mb . preload type t puts ram nibble
//pre_nib(t , s) at nibble s of a line : type 1 nibble bits 0-3 rotated right , type 0 bits (0 1 2 3 4 5) -> (0 1 4 2 5 3) ,
//types 2 3 ram order (measured)
static u32 pre_nib(u32 t, u32 s)
{
	if (t == 1)
		return (s & 0x30) | (s >> 1 & 7) | (s & 1) << 3;
	if (t == 0)
		return (s & 3) | (s >> 3 & 1) << 2 | (s >> 5 & 1) << 3 | (s >> 2 & 1) << 4 | (s >> 4 & 1) << 5;
	return s;
}

static void tmem_load(mdl* m, u32 dst, u32 pa, u32 n, u32 t = 2)
{
	pa &= MDL_PA_MASK;
	bool ok = mdl_ram_ok(m, pa, n * 32);
	for (u32 l = 0; l < n; l++)
		for (u32 b = 0; b < 32; b++)
		{
			u8 v = 0;
			if (ok)
			{
				u32 q0 = pre_nib(t, b * 2), q1 = pre_nib(t, b * 2 + 1);
				const u8* r = &m->ram[pa + l * 32];
				v = (u8)(((r[q0 >> 1] >> (q0 & 1 ? 0 : 4)) & 15) << 4 | ((r[q1 >> 1] >> (q1 & 1 ? 0 : 4)) & 15));
			}
			m->tmem[(dst + l * 32 + b) & MDL_TMEM_MASK] = v;
		}
	m->perf[P_DDR_RD] += n * 32;
	m->perf[P_DDR_WR] += n * 32;
	m->now += n * 8;
}

//tlut_load : r = v & 0x3FF , n = (v >> 10) & 0x7FF : n 0 loads nothing , else ((n - 1) & 0x3FF) + 1 ram lines , entry e
//(16 bit) to the 32 byte odd tmem line (r * 16 + e) & 0x3FFF , 16 times (measured)
static void tlut_load(mdl* m, u32 pa, u32 v)
{
	u32 n = (v >> 10) & 0x7FF;
	if (!n)
		return;
	n = ((n - 1) & 0x3FF) + 1;
	pa &= MDL_PA_MASK;
	bool ok = mdl_ram_ok(m, pa, n * 32);
	for (u32 e = 0; e < n * 16; e++)
	{
		u8* d = &m->tmem[0x80000 + ((((v & 0x3FF) << 4) + e) & 0x3FFF) * 32];
		for (u32 i = 0; i < 16; i++)
		{
			d[i * 2] = ok ? m->ram[pa + e * 2] : 0;
			d[i * 2 + 1] = ok ? m->ram[pa + e * 2 + 1] : 0;
		}
	}
	m->perf[P_DDR_RD] += n * 32;
	m->perf[P_DDR_WR] += n * 512;
	m->now += n * 8;
}

void mdl_cmd(mdl* m, const u32* w, u32 n, bool recs)
{
	if (m->err)
		return;
	u32 op = w[0] >> 24, nw = w[0] & 0xFFFF;
	if (nw + 1 != n)
	{
		mdl_error(m, 0x02, "NW doesn't match the command");
		return;
	}
	gx_snap st;
	memset(&st, 0, sizeof(st));
	if (m->zd_pend)
	{
		//ZDEAD : the next command is a COPY that clears , writes z and doesn't read z
		bool ok = false;
		if (op == GV_OP_COPY && nw == 14)
		{
			u32 pc = w[11] & 0xFFFFFF, zm = w[13] & 0xFFFFFF, cp = w[14] & 0xFFFFFF;
			ok = (cp >> 11 & 1) && (zm >> 4 & 1) && (pc & 7) != 3;
		}
		m->zd_pend = false;
		if (!ok)
		{
			mdl_error(m, 0x05, "ZDEAD set but the next command is not a matching COPY");
			return;
		}
	}
	m->perf[P_DDR_RD] += n * 4;
	switch (op)
	{
	case GV_OP_NOP:
	case GV_OP_JUMP:
	case GV_OP_FENCE:
	case GV_OP_MARK:
		if ((op == GV_OP_JUMP || op == GV_OP_FENCE || op == GV_OP_MARK) && nw != 1)
			mdl_error(m, 0x02, "NW wrong for the OP");
		break;
	case GV_OP_SEGMENT:
		if (nw != 8)
			mdl_error(m, 0x02, "NW wrong for the OP");
		else
			run_segment(m, w, n, recs);
		break;
	case GV_OP_COPY: {
		static const u8 cr[14] = { BP_COPY_SRC, BP_COPY_SIZE, BP_COPY_DST, BP_COPY_STRIDE, BP_COPY_YSCALE, BP_CLEAR_AR,
		                           BP_CLEAR_GB, BP_CLEAR_Z, BP_COPY_FILTER0, BP_COPY_FILTER1, BP_PE_CTRL, BP_BLEND, BP_ZMODE, BP_COPY };
		if (nw != 14)
			mdl_error(m, 0x02, "NW wrong for the OP");
		else if (!gold_bp(w + 1, cr, 14, &st))
			mdl_error(m, 0x03, "COPY : unexpected bp address byte");
		else
			mdl_copy(m, &st);
		break;
	}
	case GV_OP_PRELOAD: {
		static const u8 pr[4] = { BP_PRELOAD_ADDR, BP_PRELOAD_EVEN, BP_PRELOAD_ODD, BP_PRELOAD };
		if (nw != 4)
		{
			mdl_error(m, 0x02, "NW wrong for the OP");
			break;
		}
		if (!gold_bp(w + 1, pr, 4, &st))
		{
			mdl_error(m, 0x03, "PRELOAD : unexpected bp address byte");
			break;
		}
		u32 pa = (st.bp[BP_PRELOAD_ADDR] & 0xFFFFFF) << 5;
		u32 even = (st.bp[BP_PRELOAD_EVEN] & 0x7FFF) << 5, odd = (st.bp[BP_PRELOAD_ODD] & 0x7FFF) << 5;
		u32 v = st.bp[BP_PRELOAD], cnt = v & 0x7FFF;
		if (((v >> 15) & 3) == 3)
			for (u32 i = 0; i < cnt; i++)
			{
				tmem_load(m, even + i * 32, pa + i * 64, 1);
				tmem_load(m, odd + i * 32, pa + i * 64 + 32, 1);
			}
		else
			tmem_load(m, even, pa, cnt, (v >> 15) & 3);
		mdl_tc_drop(m, 1);
		m->perf[P_TMEM_LOADS]++;
		m->cov[C_PRELOAD]++;
		break;
	}
	case GV_OP_TLUT_LOAD: {
		static const u8 tr[2] = { BP_TLUT_ADDR, BP_TLUT_LOAD };
		if (nw != 2)
		{
			mdl_error(m, 0x02, "NW wrong for the OP");
			break;
		}
		if (!gold_bp(w + 1, tr, 2, &st))
		{
			mdl_error(m, 0x03, "TLUT_LOAD : unexpected bp address byte");
			break;
		}
		u32 pa = (st.bp[BP_TLUT_ADDR] & 0xFFFFFF) << 5, v = st.bp[BP_TLUT_LOAD];
		tlut_load(m, pa, v);
		mdl_tc_drop(m, 1);
		m->perf[P_TMEM_LOADS]++;
		m->cov[C_TLUTLOAD]++;
		break;
	}
	case GV_OP_TEX_INVAL:
		if (nw != 1)
			mdl_error(m, 0x02, "NW wrong for the OP");
		else if (w[1] >> 24 != BP_TEX_INVAL)
			mdl_error(m, 0x03, "TEX_INVAL : unexpected bp address byte");
		else
		{
			mdl_tc_drop(m, 0);
			m->cov[C_TEXINVAL]++;
		}
		break;
	case GV_OP_EFB_RESET:
		if (nw)
		{
			mdl_error(m, 0x02, "NW wrong for the OP");
			break;
		}
		for (u32 t = 0; t < MDL_TILES; t++)
		{
			mdl_tst* s = &m->ts[t];
			s->cpend = s->zpend = true;
			s->cmask = 0xFFFFFF;
			s->cval = s->zval = 0;
		}
		memset(m->tmem, 0, sizeof(m->tmem));
		mdl_tc_drop(m, 2);
		m->cov[C_EFBRESET]++;
		break;
	default:
		mdl_error(m, 0x01, "unknown OP");
		break;
	}
}
