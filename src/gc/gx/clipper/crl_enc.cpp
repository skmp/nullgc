//the ring / arena encoder (crl_enc.h) : moved out of sw/sw_gold.cpp , the recorder's .ngv byte for byte what it was
//
//every draw is set up again here (gx_prim_setup , the same bits the renderer uses) , packed into the open segment's
//prim arena , binned into per tile chunk chains ; state headers / groups go to the state arena (a group only when
//its words changed) . barriers close the segment : COPY (w/ the ZDEAD hint when it clears z) , sync (FENCE) ,
//peek/poke (FENCE) , a TMEM load when the segment sampled a preloaded or ci map (the conservative rule of
//COMMANDS.md 7.4) ; TEX_INVAL and other TMEM loads are hoisted (written at once , ahead of the open segment) ; a draw
//that doesn't fit the arenas closes the segment first
#include "crl_enc.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/setup/compact.h"
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"
#include "gc/gx/backend.h"
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

static const crl_sink* k;
static crl_tot e_tot;
static bool e_unfenced;

//growable word arrays
struct e_words
{
	u32* w;
	u32 n, cap;
};
static void w_need(e_words* a, u32 n)
{
	if (a->n + n <= a->cap)
		return;
	u32 c = (a->n + n) * 2 + 1024;
	u32* m = (u32*)realloc(a->w, c * 4);
	if (!m)
	{
		EMUWARN("gx clipper: out of memory");
		abort();
	}
	a->w = m;
	a->cap = c;
}

//the open segment
static e_words s_prim, s_state;
//a tile's references
static gx_tlist s_list[GV_TILES];
//the prim arena written as the draws come (crl_sink map) , or 0 : s_prim . s_prim.n words are in it , the last line's
//in s_stage until it's full ; a record is made in s_stage (from where the last one ended in its line on) and goes over in
//32 byte lines
static u32* s_map;
static bool p_rs_ok;//the raster state of p_rs_seq (gx_snap seq) is set up
static u32 p_rs_seq;
static bool s_opened;
alignas(32) static u32 s_stage[8 + GX_CS_ROOM + 8];
static u32 s_segn;//segments so far (gx_csink seg)
static u32 s_lw = GV_PRIM_SIZE / 4, s_lc = (GV_LIST_SIZE - GV_TT_SIZE) / 64;//words , chunks a segment takes (crl_enc_limit)
static u32 s_set, s_id, s_flags, s_nprim, s_ndraw, s_nref, s_nchunk, s_nstate;
//state dedup in the state arena : the last header (st->seq) and the last group of each kind
static bool s_hdr_ok;
static u32 s_hdr_seq, s_hdr_ofs, s_hdr_qo;
static u32 s_grp[4][GV_TEVC_WORDS];//the largest group
static u32 s_grp_ofs[4];
static bool s_grp_ok[4];
static bool s_live, isp_ok;//the last header was of gx_bp
static u32 s_fence;
static gx_prim* e_tmp;
static u32 e_ntmp;
//compact prims : the draw's triangles that aren't culled (which one , its box)
static bool e_compact;
static bool e_recs;//CRL_RECS
static u32 e_rs, e_r1;//a prim's reference : its word << e_rs | e_r1
struct e_ctri
{
	u32 t;
	suc_prim p;
};
static e_ctri* e_ctmp;
static u32 e_ncap;

static void cmd(const u32* w, u32 n)
{
	e_unfenced = w[0] >> 24 != GV_OP_FENCE;
	k->cmd(w, n);
}

static INLINE u32 raw(u32 a, u32 v)
{
	return a == GV_PAD ? 0xFF000000 : a << 24 | (v & 0xFFFFFF);
}

//room for a record , its place
static u32* pr_room()
{
	if (!s_opened)
	{
		s_map = k->map ? k->map(GV_PRIM_BASE(s_set), GV_PRIM_SIZE) : 0;
		s_opened = true;
	}
	if (s_map)
		return s_stage + (s_prim.n & 7);
	w_need(&s_prim, 192);
	return s_prim.w + s_prim.n;
}

//n lines
static INLINE void lines(u32* d, const u32* s, u32 n)
{
#ifdef __ARM_NEON
	for (; n; n--, d += 8, s += 8)
	{
		uint32x4_t a = vld1q_u32(s), b = vld1q_u32(s + 4);
		vst1q_u32((u32*)__builtin_assume_aligned(d, 32), a);
		vst1q_u32((u32*)__builtin_assume_aligned(d + 4, 16), b);
	}
#else
	memcpy(d, s, n * 32);
#endif
}

//the record of n words is there
static INLINE void pr_put(u32 n)
{
	if (s_map)
	{
		u32 o = s_prim.n & 7, l = (o + n) >> 3;
		lines(s_map + (s_prim.n - o), s_stage, l);
		if (l)
			lines(s_stage, s_stage + l * 8, 1);
	}
	s_prim.n += n;
}

//the prims at the close
static void pr_close()
{
	u32 pa = GV_PRIM_BASE(s_set);
	if (!s_map)
	{
		k->ddr(pa, s_prim.w, s_prim.n);
		return;
	}
	if (s_prim.n & 7)
		lines(s_map + (s_prim.n & ~7u), s_stage, 1);
	if (k->mapped)
		k->mapped(pa, s_prim.n);
}

static void seg_clear()
{
	s_opened = p_rs_ok = false;
	s_segn++;
	s_prim.n = s_state.n = 0;
	for (u32 t = 0; t < GV_TILES; t++)
		s_list[t].p = s_list[t].e = s_list[t].w;
	s_flags = s_nprim = s_ndraw = s_nref = s_nchunk = s_nstate = 0;
	s_hdr_ok = false;
	memset(s_grp_ok, 0, sizeof(s_grp_ok));
	if (k->cleared)
		k->cleared();
}

//the bp regs of each group , a bit each
static u32 g_regs[4][8];
static void g_init()
{
	memset(g_regs, 0, sizeof(g_regs));
	for (u32 g = 0; g < 4; g++)
		for (u32 i = 0; i < (g == 0 ? GV_PE_WORDS : g == 1   ? GV_TEVC_WORDS
		                                            : g == 2 ? GV_TEVK_WORDS
		                                                     : GV_TEX_WORDS);
		     i++)
		{
			u32 a = g == 0 ? gv_pe_regs[i] : g == 1   ? gv_tevc_reg(i)
			                                 : g == 2 ? gv_tevk_reg(i)
			                                          : gv_tex_reg(i);
			if (a != GV_PAD)
				g_regs[g][a >> 5] |= 1u << (a & 31);
		}
}

void crl_enc_init(const crl_sink* s, u32 kind)
{
	k = s;
	verify(kind <= CRL_RECS);
	e_compact = kind != CRL_RECORDS;
	e_recs = kind == CRL_RECS;
	e_rs = e_recs ? GV_REF_AT_SH - 2 : 0;
	e_r1 = e_recs ? GV_REF_PRIM(0) : 0;
	g_init();
	s_live = false;
	s_set = s_id = s_fence = 0;
	e_unfenced = false;
	memset(&e_tot, 0, sizeof(e_tot));
	seg_clear();
}

void crl_enc_limit(u32 w, u32 c)
{
	s_lw = w ? w : GV_PRIM_SIZE / 4;
	s_lc = c ? c : (GV_LIST_SIZE - GV_TT_SIZE) / 64;
}

void crl_enc_term()
{
	free(e_tmp);
	free(e_ctmp);
	e_ctmp = 0;
	e_ncap = 0;
	free(s_prim.w);
	free(s_state.w);
	for (u32 t = 0; t < GV_TILES; t++)
		free(s_list[t].w);
	e_tmp = 0;
	e_ntmp = 0;
	s_map = 0;
	s_opened = false;
	memset(&s_prim, 0, sizeof(s_prim));
	memset(&s_state, 0, sizeof(s_state));
	memset(s_list, 0, sizeof(s_list));
}

void crl_enc_drop()
{
	seg_clear();
}

u32 crl_enc_prims()
{
	return s_nprim;
}

u32 crl_enc_flags()
{
	return s_flags;
}

void crl_enc_flag(u32 f)
{
	s_flags |= f;
}

const crl_tot* crl_enc_tot()
{
	return &e_tot;
}

bool crl_enc_unfenced()
{
	return e_unfenced;
}

//closes the open segment : SEGMENT (+ its arenas) , then closed (the recorder's expected tiles)
void crl_enc_close(const s32* zr)
{
	if (!s_nprim)
	{
		seg_clear();
		return;
	}
	if (k->close_flags)
		s_flags |= k->close_flags();
	//tile table + chunk chains
	u32 lb = GV_LIST_BASE(s_set);
	static e_words lst;
	lst.n = 0;
	w_need(&lst, GV_TT_SIZE / 4 + s_nchunk * 16);
	memset(lst.w, 0, GV_TT_SIZE);
	lst.n = GV_TT_SIZE / 4;
	static u16 tl[GV_TILES];
	static u8 tf[GV_TILES];
	u32 nt = 0;
	for (u32 t = 0; t < GV_TILES; t++)
	{
		const gx_tlist* l = &s_list[t];
		u32 n = (u32)(l->p - l->w);
		if (!n)
			continue;
		u32* e = lst.w + nt * 4;
		e[0] = t;
		e[1] = lb + lst.n * 4;
		e[2] = n;
		for (u32 i = 0; i < n; i += GV_CHUNK_REFS)
		{
			u32* c = lst.w + lst.n;
			lst.n += 16;
			//(16 : c[15] is the link)
			if (i + 16 <= n)
				memcpy(c, l->w + i, 64);
			else
				for (u32 j = 0; j < GV_CHUNK_REFS; j++)
					c[j] = i + j < n ? l->w[i + j] : 0;
			c[15] = i + GV_CHUNK_REFS < n ? lb + lst.n * 4 : 0;
		}
		tl[nt] = (u16)t;
		tf[nt] = 0;
		if (zr)
		{
			s32 x0 = (s32)(t % GV_TILES_X) * 32, y0 = (s32)(t / GV_TILES_X) * 32;
			s32 x1 = x0 + 31, y1 = y0 + 31 < SW_EFB_H - 1 ? y0 + 31 : SW_EFB_H - 1;
			if (x0 >= zr[0] && y0 >= zr[1] && x1 <= zr[2] && y1 <= zr[3])
				tf[nt] = GV_CT_ZDEAD;
		}
		nt++;
	}
	k->seginfo(s_id, s_flags | (e_recs ? GV_SI_RECS : 0), s_nprim, s_ndraw, s_nref, s_nstate);
	pr_close();
	k->ddr(GV_STATE_BASE(s_set), s_state.w, s_state.n);
	k->ddr(lb, lst.w, lst.n);
	u32 w[9] = { GV_CMD_HDR(GV_OP_SEGMENT, e_compact ? GV_SEG_COMPACT : 0, 8), GV_PRIM_BASE(s_set), s_prim.n * 4, GV_STATE_BASE(s_set), s_state.n * 4, lb,
	             nt | (s_id & 0xFFFF) << 16, 0, 0 };
	if (zr)
	{
		w[7] = (u32)zr[0] | (u32)zr[1] << 10 | 1u << 31;
		w[8] = (u32)zr[2] | (u32)zr[3] << 10;
	}
	cmd(w, 9);
	if (k->closed)
		k->closed(tl, tf, nt);
	e_tot.segments++;
	e_tot.prims += s_nprim;
	e_tot.refs += s_nref;
	if (s_flags & (GV_SI_INEXACT | GV_SI_SPLIT))
		e_tot.inexact++;
	s_id++;
	s_set ^= 1;
	seg_clear();
}

//state arena , 8 word aligned
static u32 state_put(const u32* w, u32 n)
{
	u32 ofs = s_state.n / 8;
	w_need(&s_state, n);
	memcpy(s_state.w + s_state.n, w, n * 4);
	s_state.n += n;
	return ofs;
}

static u32 group(u32 g, const u32* w, u32 n)
{
	if (s_grp_ok[g] && !memcmp(s_grp[g], w, n * 4))
		return s_grp_ofs[g];
	memcpy(s_grp[g], w, n * 4);
	s_grp_ok[g] = true;
	s_grp_ofs[g] = state_put(w, n);
	s_nstate++;
	return s_grp_ofs[g];
}

//the state header of st in the open segment's arena , d : what a draw's compact prims have in common (words 6 , 7) , 0 :
//records
static u32 state_hdr(const gx_snap* st, const suc_draw* d = 0)
{
	u32 qo = d ? d->flags : 0;
	if (s_hdr_ok && s_hdr_seq == st->seq && s_hdr_qo == qo)
		return s_hdr_ofs;
	//the live regs : the groups w/o a write that changed something since the last header are what they were
	u32 same = 0;
	if (st == &gx_bp)
	{
		for (u32 g = 0; g < 4; g++)
		{
			u32 c = 0;
			for (u32 i = 0; i < 8; i++)
				c |= gx_bp_chg[i] & g_regs[g][i];
			same |= (u32)(!c && s_grp_ok[g] && s_live) << g;
		}
		memset(gx_bp_chg, 0, sizeof(gx_bp_chg));
	}
	s_live = st == &gx_bp;
	u32 w[GV_TEVC_WORDS], h[8];
	const u32* bp = st->bp;
	if (same & 1)
		h[2] = s_grp_ofs[0];
	else
	{
		for (u32 i = 0; i < GV_PE_WORDS; i++)
			w[i] = raw(gv_pe_regs[i], bp[gv_pe_regs[i] & 0xFF]);
		h[2] = group(0, w, GV_PE_WORDS);
	}
	if (same & 2)
		h[3] = s_grp_ofs[1];
	else
	{
		for (u32 i = 0; i < GV_TEVC_WORDS; i++)
			w[i] = raw(gv_tevc_reg(i), bp[gv_tevc_reg(i) & 0xFF]);
		h[3] = group(1, w, GV_TEVC_WORDS);
	}
	if (same & 4)
		h[4] = s_grp_ofs[2];
	else
	{
		for (u32 i = 0; i < GV_TEVK_WORDS; i++)
			w[i] = raw(gv_tevk_reg(i), i < 16 ? st->tevreg[i >> 3][i & 7] : bp[gv_tevk_reg(i) & 0xFF]);
		//the core tells a konst write from a color one by bit 23 : a konst reg the game never wrote is 0 , w/o it it would
		//clear the color reg
		for (u32 i = 8; i < 16; i++)
			w[i] |= 0x800000;
		h[4] = group(2, w, GV_TEVK_WORDS);
	}
	if (same & 8)
		h[5] = s_grp_ofs[3];
	else
	{
		for (u32 i = 0; i < GV_TEX_WORDS; i++)
			w[i] = raw(gv_tex_reg(i), bp[gv_tex_reg(i) & 0xFF]);
		h[5] = group(3, w, GV_TEX_WORDS);
	}
	//tests of all 256 alphas : made again only when its regs changed
	static u32 isp_k[6], isp;
	const u32 ik[6] = { bp[BP_ZMODE], bp[BP_BLEND], bp[BP_PE_CTRL], bp[0x44], bp[0xF3], bp[0xF5] };
	if (memcmp(isp_k, ik, sizeof(ik)) || !isp_ok)
	{
		memcpy(isp_k, ik, sizeof(ik));
		isp = gv_isp_word(bp);
		isp_ok = true;
	}
	h[0] = isp;
	h[1] = gv_wmask(bp[BP_PE_CTRL], bp[BP_BLEND]);
	h[6] = h[7] = 0;
	if (d)
		suc_hdr(d, h + 6);
	if (e_recs)
	{
		gx_rs rs;
		gx_rs_setup(&rs, st);
		//(an empty one : nothing is drawn w/ it)
		const u32 sc[4] = { (u32)rs.sc_x0 & 1023, (u32)rs.sc_y0 & 1023, (u32)rs.sc_x1 & 1023, (u32)rs.sc_y1 & 1023 };
		suc_sc_put(sc, h);
	}
	//a new header only when it differs from the last one
	u32 lh = s_hdr_ok ? s_hdr_ofs * 8 : 0;
	if (!s_hdr_ok || memcmp(s_state.w + lh, h, sizeof(h)))
	{
		s_hdr_ofs = state_put(h, 8);
		s_nstate++;
	}
	s_hdr_ok = true;
	s_hdr_seq = st->seq;
	s_hdr_qo = qo;
	return s_hdr_ofs;
}

static INLINE u32 prim_words(const gx_prim* p)
{
	return 21 + 12 * ((p->flags >> GX_PF_NCOL_SH) & 3) + 18 * (p->flags & GX_PF_NTEX);
}

static INLINE u32 prim_tiles(const gx_prim* p)
{
	return (u32)(p->x1 / GX_TILE - p->x0 / GX_TILE + 1) * (u32)(p->y1 / GX_TILE - p->y0 / GX_TILE + 1);
}

//room for w more prim words , r more references (each may start a chunk) , a state
static bool fits(u32 w, u32 r)
{
	return s_prim.n + w <= s_lw && s_nchunk + r <= s_lc && s_state.n + 8 + GV_PE_WORDS + GV_TEVC_WORDS + GV_TEVK_WORDS + GV_TEX_WORDS <= GV_STATE_SIZE / 4;
}

//a new chunk for a list that is at the end of its last one
static __attribute__((noinline)) void chunk_new(gx_tlist* l)
{
	u32 n = (u32)(l->p - l->w);
	if (n == l->cap)
	{
		u32 c = l->cap * 2 + 8 * GV_CHUNK_REFS;
		u32* m = (u32*)realloc(l->w, c * 4);
		if (!m)
		{
			EMUWARN("gx clipper: out of memory");
			abort();
		}
		l->w = m;
		l->cap = c;
		l->p = m + n;
	}
	l->e = l->p + GV_CHUNK_REFS;
	s_nchunk++;
}

//a reference to the record at word o in tile t's list
static INLINE void tile_ref(u32 t, u32 o)
{
	gx_tlist* l = &s_list[t];
	if (l->p == l->e)
		chunk_new(l);
	*l->p++ = o;
}

//the record at word o in the lists of the tiles its box touches
static INLINE void bin(u32 o, u32 x0, u32 y0, u32 x1, u32 y1)
{
	x0 /= GX_TILE;
	x1 /= GX_TILE;
	y0 = y0 / GX_TILE * GX_TILES_X;
	y1 = y1 / GX_TILE * GX_TILES_X;
	o = o << e_rs | e_r1;
	for (u32 y = y0; y <= y1; y += GX_TILES_X)
		for (u32 x = x0; x <= x1; x++)
		{
			tile_ref(y + x, o);
			s_nref++;
		}
	s_nprim++;
}

//the state has texture requests , its prims no texcoord : the core starts a quad's requests w/ its last coordinate , w/o any
//it would wait forever (the tev for the texels) . such a record gets one that is 0 everywhere , which is what a missing one
//reads as
static bool tex_no_tc(const gx_snap* st)
{
	u32 g = st->bp[BP_GENMODE], e = (g >> 16) & 7;
	if (g & 15)
		return false;
	for (u32 i = 0; i <= ((g >> 10) & 15); i++)
		e |= (st->bp[BP_TEV_ORDER + i / 2] >> (i & 1 ? 18 : 6)) & 1;
	return e != 0;
}
#define TC0_WORDS 18
static INLINE u32 tc0_put(u32* w, u32 n)
{
	w[11] |= 1 | GX_PF_TC0;
	memset(w + n, 0, TC0_WORDS * 4);
	return n + TC0_WORDS;
}

static void prim_put(const gx_prim* p, u32 hdr, bool tc0)
{
	u32 ncol = (p->flags >> GX_PF_NCOL_SH) & 3, ntex = p->flags & GX_PF_NTEX;
	u32 *w = pr_room(), o = s_prim.n;
	w[0] = (u32)p->x0 | (u32)p->y0 << 16;
	w[1] = (u32)p->x1 | (u32)p->y1 << 16;
	for (u32 i = 0; i < 3; i++)
	{
		w[2 + i] = (u32)p->e[i];
		w[5 + i] = (u32)p->dx[i];
		w[8 + i] = (u32)p->dy[i];
	}
	w[11] = (p->flags & 0xFFFFFF) | (p->bias & 7) << 24;
	w[12] = p->tk[0];
	w[13] = hdr;
	w[14] = p->tk[1];
	//the planes , all u32 words , in struct order
	memcpy(w + 15, &p->z, 6 * 4);
	u32 i = 21;
	memcpy(w + i, p->c, ncol * 12 * 4);
	i += ncol * 12;
	memcpy(w + i, p->t, ntex * 18 * 4);
	i += ntex * 18;
	if (tc0)
		i = tc0_put(w, i);
	pr_put(i);
	bin(o, (u32)p->x0, (u32)p->y0, (u32)p->x1, (u32)p->y1);
}

u32 crl_tex_use(const tev_ctx* tev, const tex_ctx* tex, u32* lo, u32* hi, u32 n, u32* nr)
{
	tev_fetch pl[TEV_FETCH_MAX];
	u32 np = tev_fetch_plan(tev, pl), f = 0, m = 0;
	for (u32 i = 0; i < np; i++)
	{
		tex_map_src s;
		if (!tex_map_get(tex, pl[i].map, &s))
			continue;
		f |= s.tmem || tex_fmt_ci(s.fmt) ? GV_SI_TMEMTEX : 0;
		f |= s.tmem ? 0 : GV_SI_RAMTEX;
		if (s.tmem || m >= n)
			continue;
		u32 a, b;
		tex_map_ram_span(&s, &a, &b);
		bool dup = false;
		for (u32 j = 0; j < m && !dup; j++)
			dup = lo[j] == a && hi[j] == b;
		if (!dup)
		{
			lo[m] = a;
			hi[m] = b;
			m++;
		}
	}
	if (nr)
		*nr = m;
	return f;
}

u32 crl_tex_use_of(const gx_snap* st, u32* lo, u32* hi, u32 n, u32* nr)
{
	//tev_fetch_plan's maps , in its order , each once
	u8 pl[TEV_FETCH_MAX];
	const u32 g = st->bp[BP_GENMODE], ref = st->bp[BP_IND_REF], ni = (g >> 16) & 7;
	u32 np = 0, had = 0, f = 0, m = 0;
	const auto add = [&](u32 i) {
		pl[np] = (u8)i;
		np += ~had >> i & 1;
		had |= 1u << i;
	};
	for (u32 k = 0; k < (ni < 4 ? ni : 4); k++)
		add((ref >> (k * 6)) & 7);
	for (u32 i = 0; i <= ((g >> 10) & 15); i++)
	{
		const u32 o = st->bp[BP_TEV_ORDER + i / 2] >> ((i & 1) * 12);
		if (o >> 6 & 1)
			add(o & 7);
	}
	for (u32 i = 0; i < np; i++)
	{
		tex_map_src s;
		if (!tex_map_of(st, pl[i], &s))
			continue;
		f |= s.tmem || tex_fmt_ci(s.fmt) ? GV_SI_TMEMTEX : 0;
		f |= s.tmem ? 0 : GV_SI_RAMTEX;
		if (s.tmem || m >= n)
			continue;
		tex_map_ram_span(&s, &lo[m], &hi[m]);
		bool dup = false;
		for (u32 j = 0; j < m && !dup; j++)
			dup = lo[j] == lo[m] && hi[j] == hi[m];
		m += !dup;
	}
	*nr = m;
	return f;
}

//---- compact prims . a draw's vertices are written as they come , its prims wait (C_PEND at most) and follow them , on 16
//bytes : a prim's vertices are in the arena before it , and the arena is still written in order . a vertex is written
//once in a draw and segment , the triangles share it (C_VH places by its bits' hash , the last one in each)
#define C_PEND 64
#define C_VH 64
struct c_vh
{
	const gx_svtx* v;
	u32 at;//8 byte units from PRIM_BASE
};
static c_vh c_v[C_VH];
static suc_prim c_p[C_PEND];
static u32 c_n, c_refs;

static INLINE u32 f_bits(f32 v)
{
	u32 b;
	memcpy(&b, &v, 4);
	return b;
}

static INLINE bool c_same(const gx_svtx* a, const gx_svtx* b, const suc_draw* d)
{
	u32 x = (u32)(a->x ^ b->x) | (u32)(a->y ^ b->y) | (f_bits(a->z) ^ f_bits(b->z)) | (f_bits(a->w) ^ f_bits(b->w));
	return !x && !memcmp(a->clr, b->clr, d->ncol * sizeof(a->clr[0])) && !memcmp(a->tex, b->tex, d->ntex * sizeof(a->tex[0]));
}

//the vertex's place in the arena
static INLINE u32 c_vtx(const gx_rs* rs, const suc_draw* d, const gx_svtx* v)
{
	u32 h = ((u32)v->x * 0x9E3779B1u) ^ ((u32)v->y * 0x85EBCA77u) ^ (f_bits(v->z) * 0xC2B2AE3Du);
	c_vh* e = &c_v[h >> 26];
	if (e->v && (e->v == v || c_same(e->v, v, d)))
		return e->at;
	e->v = v;
	e->at = s_prim.n / 2;
	suc_vtx(rs, d, v, pr_room());
	pr_put(suc_vwords(d));
	return e->at;
}

//the prims that wait
static void c_flush()
{
	if (!c_n)
		return;
	if (s_prim.n & 3)
	{
		//(vertices are pairs of words)
		u32* w = pr_room();
		w[0] = w[1] = 0;
		pr_put(2);
	}
	for (u32 i = 0; i < c_n; i++)
	{
		const suc_prim* p = &c_p[i];
		u32 o = s_prim.n;
		suc_pack(p, pr_room());
		pr_put(4);
		bin(o, p->x0, p->y0, p->x1, p->y1);
	}
	c_n = c_refs = 0;
}

static INLINE u32 box_tiles(const suc_prim* p)
{
	return (p->x1 / GX_TILE - p->x0 / GX_TILE + 1) * (p->y1 / GX_TILE - p->y0 / GX_TILE + 1);
}

static void c_draw(const gx_rs* rs, const gx_snap* st, const gx_tri* t, u32 n, u32 tu)
{
	if (n > e_ncap)
	{
		e_ctri* m = (e_ctri*)realloc(e_ctmp, n * sizeof(e_ctri));
		if (!m)
			return;
		e_ctmp = m;
		e_ncap = n;
	}
	u32 m = 0, r = 0;
	for (u32 i = 0; i < n; i++)
		if (suc_box(rs, &t[i], &e_ctmp[m].p))
		{
			e_ctmp[m].t = i;
			r += box_tiles(&e_ctmp[m].p);
			m++;
		}
	if (!m)
		return;
	suc_draw d;
	suc_draw_get(rs, t, n, &d);
	//the whole draw in one segment if it fits one w/o a shared vertex (2 : c_flush's padding)
	u32 vw = suc_vwords(&d);
	u64 w = (u64)m * (4 + 3 * vw) + (m / C_PEND + 1) * 2;
	if (w > s_lw || !fits((u32)w, r))
		crl_enc_close(0);
	memset(c_v, 0, sizeof(c_v));
	for (u32 i = 0; i < m; i++)
	{
		suc_prim* p = &e_ctmp[i].p;
		u32 nr = box_tiles(p);
		if (c_n == C_PEND || !fits((c_n + 1) * 4 + 3 * vw + 2, c_refs + nr))
		{
			c_flush();
			if (!fits(4 + 3 * vw + 2, nr))
			{
				s_flags |= GV_SI_SPLIT;
				crl_enc_close(0);
				//the next segment has none of the vertices
				memset(c_v, 0, sizeof(c_v));
			}
		}
		p->st = state_hdr(st, &d);
		for (u32 j = 0; j < 3; j++)
			p->v[j] = c_vtx(rs, &d, &t[e_ctmp[i].t].v[j]);
		c_p[c_n++] = *p;
		c_refs += nr;
		s_flags |= tu;
	}
	c_flush();
	s_ndraw++;
}

void crl_enc_draw(const gx_snap* st, const gx_tri* t, u32 n, u32 tu)
{
	gx_rs rs;
	gx_rs_setup(&rs, st);
	if (gx_rs_empty(&rs))
		return;
	if (e_compact)
	{
		c_draw(&rs, st, t, n, tu);
		return;
	}
	if (n > e_ntmp)
	{
		gx_prim* m = (gx_prim*)realloc(e_tmp, n * sizeof(gx_prim));
		if (!m)
			return;
		e_tmp = m;
		e_ntmp = n;
	}
	bool tc0 = tex_no_tc(st);
	u32 m = 0, w = 0, r = 0, x = tc0 ? TC0_WORDS : 0;
	for (u32 i = 0; i < n; i++)
		if (gx_prim_setup(&rs, &t[i], &e_tmp[m], false))
		{
			w += prim_words(&e_tmp[m]) + x;
			r += prim_tiles(&e_tmp[m]);
			m++;
		}
	if (!m)
		return;
	//the whole draw in one segment if it fits one
	if (!fits(w, r))
		crl_enc_close(0);
	for (u32 i = 0; i < m; i++)
	{
		if (!fits(prim_words(&e_tmp[i]) + x, prim_tiles(&e_tmp[i])))
		{
			s_flags |= GV_SI_SPLIT;
			crl_enc_close(0);
		}
		u32 h = state_hdr(st);
		prim_put(&e_tmp[i], h, tc0);
		s_flags |= tu;
	}
	s_ndraw++;
}

//records from the xf . a draw goes on in the next segment when this one is full
static gx_rs p_rs;
static gx_psink p_sink;
static const gx_snap* p_st;
static u32 p_tu, p_n;
static bool p_tc0;

static void p_put(gx_psink* ps, u32 nw, u32 p0, u32 p1)
{
	u32 o = s_prim.n;
	if (p_tc0)
		nw = tc0_put(ps->w, nw);
	pr_put(nw);
	bin(o, p0 & 0xFFFF, p0 >> 16, p1 & 0xFFFF, p1 >> 16);
	s_flags |= p_tu;
	p_n++;
	//every tile may start a chunk
	if (!fits(192, GV_TILES))
	{
		//(or this one was the draw's last : nothing says so here , the flag only makes a tile check soft)
		s_flags |= GV_SI_SPLIT;
		crl_enc_close(0);
		ps->hdr = state_hdr(p_st);
	}
	ps->w = pr_room();
}

gx_psink* crl_enc_pbegin(const gx_snap* st, u32 tu)
{
	if (e_compact)
		return 0;
	if (!p_rs_ok || p_rs_seq != st->seq)
	{
		gx_rs_setup(&p_rs, st);
		p_rs_ok = true;
		p_rs_seq = st->seq;
	}
	if (gx_rs_empty(&p_rs))
		return 0;
	if (!fits(192, GV_TILES))
		crl_enc_close(0);
	p_st = st;
	p_tu = tu;
	p_n = 0;
	p_tc0 = tex_no_tc(st);
	p_sink.rs = &p_rs;
	p_sink.put = p_put;
	p_sink.hdr = state_hdr(st);
	p_sink.w = pr_room();
	p_sink.cont = false;
	return &p_sink;
}

//compact prims from the xf (xf/xc.h) , the same way
static gx_csink q_sink;
static suc_draw q_d;

static u32* q_place()
{
	if (!s_opened)
		pr_room();
	return s_stage + (s_prim.n & 7);
}

static void q_put(gx_csink* q, u32 n, u32 np, u32 nr)
{
	u32 o = s_prim.n & 7, l = (o + n) >> 3;
	if (!s_map)
	{
		w_need(&s_prim, n);
		memcpy(s_prim.w + s_prim.n, q->w, n * 4);
	}
	else
		lines(s_map + (s_prim.n - o), s_stage, l);
	if (l)
		lines(s_stage, s_stage + l * 8, 1);
	s_prim.n += n;
	q->at = s_prim.n;
	q->w = s_stage + (s_prim.n & 7);
	s_nprim += np;
	s_nref += nr;
	p_n += np;
	s_flags |= p_tu;
}

static void q_room(gx_csink* q, u32 n, u32 r)
{
	if (s_prim.n + n <= s_lw && s_nchunk + r <= s_lc)
		return;
	if (p_n || q->cont)
		s_flags |= GV_SI_SPLIT;
	crl_enc_close(0);
	q->st = state_hdr(p_st, &q_d) << 8;
	q->at = 0;
	q->cl = s_lc;
	q->seg = s_segn;
	q->w = q_place();
}

static void q_chunk(gx_csink* q, gx_tlist* l)
{
	chunk_new(l);
	q->cl = s_lc - s_nchunk;
}

gx_csink* crl_enc_cbegin(const gx_snap* st, u32 cnt, u32 flags, u32 tu)
{
	if (!e_compact)
		return 0;
	//(a state w/ its groups must fit too)
	if (!fits(8, 0))
		crl_enc_close(0);
	q_d.ntex = cnt & 15;
	q_d.ncol = cnt >> 4;
	q_d.flags = flags;
	q_d.ofs_x = (s32)(st->bp[BP_SCISSOR_OFS] & 0x3FF) * 2;
	q_d.ofs_y = (s32)(st->bp[BP_SCISSOR_OFS] >> 10 & 0x3FF) * 2;
	p_st = st;
	p_tu = tu;
	p_n = 0;
	gx_csink* q = &q_sink;
	q->st = state_hdr(st, &q_d) << 8;
	q->at = s_prim.n;
	q->w = q_place();
	q->tl = s_list;
	q->atm = s_lw;
	q->cl = s_lc - s_nchunk;
	q->seg = s_segn;
	q->room = q_room;
	q->put = q_put;
	q->chunk = q_chunk;
	q->cont = false;
	q->recs = e_recs;
	return q;
}

void crl_enc_pend()
{
	s_ndraw += p_n && !(e_compact ? q_sink.cont : p_sink.cont);
}

bool crl_copy_range(const gx_snap* st, u32* lo, u32* hi, u32* rows, u32* rb, u32* stride)
{
	const u32* bp = st->bp;
	u32 ctrl = bp[BP_COPY];
	u32 w = (bp[BP_COPY_SIZE] & 0x3FF) + 1, h = ((bp[BP_COPY_SIZE] >> 10) & 0x3FF) + 1;
	u32 dst = (bp[BP_COPY_DST] << 5) & GX_PA_MASK;
	u32 sd = (bp[BP_COPY_STRIDE] & 0x3FF) << 5;
	u32 nr, nb;
	if ((ctrl >> 14) & 1)
	{
		u32 s = (ctrl >> 10) & 1 ? bp[BP_COPY_YSCALE] & 0x1FF : 256;
		if (!s)
			s = 256;
		u32 oh = (h - 1) * 256 / s + 1, fm = (ctrl >> 12) & 3;
		//field mode : 1 none , 2 / 3 every other line
		oh = fm == 1 ? 0 : fm ? (oh + 3 - fm) >> 1
		                      : oh;
		if (!oh)
			return false;
		nr = oh;
		nb = ((w + 15) & ~15u) * 2;
	}
	else
	{
		//copy_tex's blocks : bits 4-6 only (bit 3 picks r for y , the tiling stays ; crl_copy's tf too)
		u32 tf = (ctrl >> 4) & 7;
		u32 bw = 4, bh = 4, bsz = tf == 6 ? 64 : 32;
		if (tf == 0)
			bw = 8, bh = 8;
		else if (tf <= 2 || tf == 7)
			bw = 8, bh = 4;
		bool half = (ctrl >> 9) & 1;
		u32 ow = half ? (w + 1) >> 1 : w, oh = half ? (h + 1) >> 1 : h;
		u32 nbx = (ow + bw - 1) / bw, nby = (oh + bh - 1) / bh;
		nr = nby;
		nb = nbx * bsz;
	}
	u64 end = dst + (u64)(nr - 1) * sd + nb;
	*lo = dst;
	*hi = end > RAM_SIZE ? RAM_SIZE : (u32)end;
	if (rows)
	{
		*rows = nr;
		*rb = nb;
		*stride = sd;
	}
	return *lo < *hi;
}

//ZDEAD : the copy clears z w/o reading it (copy_clear : from x & ~1 , a multiple of 4 columns , the rows it clears
//whole , z test always and update)
bool crl_enc_zdead(const gx_snap* st, s32 zr[4])
{
	const u32* bp = st->bp;
	u32 ctrl = bp[BP_COPY];
	bool zd = (ctrl >> 11) & 1 && (bp[BP_ZMODE] & 0x1F) == 0x1F && sw_fmt(st) != SW_PF_Z24;
	s32 x0 = (s32)(bp[BP_COPY_SRC] & 0x3FE), y0 = (s32)((bp[BP_COPY_SRC] >> 10) & 0x3FF);
	u32 fr = sw_clear_full(((bp[BP_COPY_SIZE] >> 10) & 0x3FF) + 1, (ctrl >> 1) & 1, y0 & 1);
	s32 x1 = x0 + (s32)((bp[BP_COPY_SIZE] & 0x3FF) | 3), y1 = y0 + (s32)fr - 1;
	zd = zd && fr;
	zr[0] = x0 < SW_EFB_W - 1 ? x0 : SW_EFB_W - 1;
	zr[1] = y0 < SW_EFB_H - 1 ? y0 : SW_EFB_H - 1;
	zr[2] = x1 < SW_EFB_W - 1 ? x1 : SW_EFB_W - 1;
	zr[3] = y1 < SW_EFB_H - 1 ? y1 : SW_EFB_H - 1;
	return zd;
}

void crl_enc_copy(const gx_snap* st)
{
	static const u8 r[14] = { BP_COPY_SRC, BP_COPY_SIZE, BP_COPY_DST, BP_COPY_STRIDE, BP_COPY_YSCALE, BP_CLEAR_AR,
	                          BP_CLEAR_GB, BP_CLEAR_Z, BP_COPY_FILTER0, BP_COPY_FILTER1, BP_PE_CTRL, BP_BLEND, BP_ZMODE, BP_COPY };
	u32 w[15];
	w[0] = GV_CMD_HDR(GV_OP_COPY, 0, 14);
	for (u32 i = 0; i < 14; i++)
		w[i + 1] = raw(r[i], st->bp[r[i]]);
	cmd(w, 15);
	e_tot.copies++;
}

bool crl_tmem_src(const gx_snap* st, u32 reg, u32* lo, u32* hi)
{
	const u32* bp = st->bp;
	bool pre = reg == BP_PRELOAD;
	u32 pa = ((bp[pre ? BP_PRELOAD_ADDR : BP_TLUT_ADDR] & 0xFFFFFF) << 5) & GX_PA_MASK;
	u32 v = bp[reg];
	u32 n = pre ? ((((v >> 15) & 3) == 3 ? 64 : 32) * (v & 0x7FFF)) : 32 * ((v >> 10) & 0x7FF);
	if (pa >= RAM_SIZE)
		return false;
	*lo = pa;
	*hi = pa + n > RAM_SIZE ? RAM_SIZE : pa + n;
	return true;
}

//conservative conflict rule (COMMANDS.md 7.4) : the open segment sampled a preloaded or ci map
void crl_enc_tmem_close()
{
	if (s_flags & GV_SI_TMEMTEX)
		crl_enc_close(0);
}

void crl_enc_tmem(const gx_snap* st, u32 reg)
{
	const u32* bp = st->bp;
	u32 v = bp[reg];
	if (reg == BP_PRELOAD)
	{
		u32 w[5] = { GV_CMD_HDR(GV_OP_PRELOAD, 0, 4), raw(BP_PRELOAD_ADDR, bp[BP_PRELOAD_ADDR]),
		             raw(BP_PRELOAD_EVEN, bp[BP_PRELOAD_EVEN]), raw(BP_PRELOAD_ODD, bp[BP_PRELOAD_ODD]), raw(BP_PRELOAD, v) };
		cmd(w, 5);
	}
	else
	{
		u32 w[3] = { GV_CMD_HDR(GV_OP_TLUT_LOAD, 0, 2), raw(BP_TLUT_ADDR, bp[BP_TLUT_ADDR]), raw(BP_TLUT_LOAD, v) };
		cmd(w, 3);
	}
}

void crl_enc_tex_inval(const gx_snap* st)
{
	u32 w[2] = { GV_CMD_HDR(GV_OP_TEX_INVAL, 0, 1), raw(BP_TEX_INVAL, st->bp[BP_TEX_INVAL]) };
	cmd(w, 2);
}

u32 crl_enc_fence_raw(bool irq)
{
	u32 w[2] = { GV_CMD_HDR(GV_OP_FENCE, irq ? 1 : 0, 1), ++s_fence };
	cmd(w, 2);
	e_tot.fences++;
	return s_fence;
}

u32 crl_enc_fence(bool irq)
{
	crl_enc_close(0);
	return crl_enc_fence_raw(irq);
}

u32 crl_enc_fence_last()
{
	return s_fence;
}

void crl_enc_fence_from(u32 v)
{
	s_fence = v;
}

void crl_enc_at(u32* id, u32* set, bool load)
{
	if (load)
	{
		s_id = *id;
		s_set = *set;
		return;
	}
	*id = s_id;
	*set = s_set;
}

void crl_enc_mark_eof(u32 v)
{
	u32 w[2] = { GV_CMD_HDR(GV_OP_MARK, GV_MARK_EOF, 1), v };
	cmd(w, 2);
}

void crl_enc_efb_reset()
{
	seg_clear();
	u32 w = GV_CMD_HDR(GV_OP_EFB_RESET, 0, 0);
	cmd(&w, 1);
}
