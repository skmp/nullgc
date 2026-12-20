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
#include "gc/gx/sw/sw_int.h"
#include "gc/gx/tex/tex_int.h"
#include "gc/mem/gmem.h"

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
static INLINE void w_put(e_words* a, u32 v)
{
	w_need(a, 1);
	a->w[a->n++] = v;
}

//the open segment
static e_words s_prim, s_state, s_list[GV_TILES];
static u32 s_set, s_id, s_flags, s_nprim, s_ndraw, s_nref, s_nchunk, s_nstate;
//state dedup in the state arena : the last header (st->seq) and the last group of each kind
static bool s_hdr_ok;
static u32 s_hdr_seq, s_hdr_ofs;
static u32 s_grp[4][GV_TEVC_WORDS];//the largest group
static u32 s_grp_ofs[4];
static bool s_grp_ok[4];
static u32 s_fence;
static gx_prim* e_tmp;
static u32 e_ntmp;

static void cmd(const u32* w, u32 n)
{
	e_unfenced = w[0] >> 24 != GV_OP_FENCE;
	k->cmd(w, n);
}

static INLINE u32 raw(u32 a, u32 v)
{
	return a == GV_PAD ? 0xFF000000 : a << 24 | (v & 0xFFFFFF);
}

static void seg_clear()
{
	s_prim.n = s_state.n = 0;
	for (u32 t = 0; t < GV_TILES; t++)
		s_list[t].n = 0;
	s_flags = s_nprim = s_ndraw = s_nref = s_nchunk = s_nstate = 0;
	s_hdr_ok = false;
	memset(s_grp_ok, 0, sizeof(s_grp_ok));
	if (k->cleared)
		k->cleared();
}

void crl_enc_init(const crl_sink* s)
{
	k = s;
	s_set = s_id = s_fence = 0;
	e_unfenced = false;
	memset(&e_tot, 0, sizeof(e_tot));
	seg_clear();
}

void crl_enc_term()
{
	free(e_tmp);
	free(s_prim.w);
	free(s_state.w);
	for (u32 t = 0; t < GV_TILES; t++)
		free(s_list[t].w);
	e_tmp = 0;
	e_ntmp = 0;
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
		const e_words* l = &s_list[t];
		if (!l->n)
			continue;
		u32* e = lst.w + nt * 4;
		e[0] = t;
		e[1] = lb + lst.n * 4;
		e[2] = l->n;
		for (u32 i = 0; i < l->n; i += GV_CHUNK_REFS)
		{
			u32* c = lst.w + lst.n;
			lst.n += 16;
			for (u32 j = 0; j < GV_CHUNK_REFS; j++)
				c[j] = i + j < l->n ? l->w[i + j] : 0;
			c[15] = i + GV_CHUNK_REFS < l->n ? lb + lst.n * 4 : 0;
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
	k->seginfo(s_id, s_flags, s_nprim, s_ndraw, s_nref, s_nstate);
	k->ddr(GV_PRIM_BASE(s_set), s_prim.w, s_prim.n);
	k->ddr(GV_STATE_BASE(s_set), s_state.w, s_state.n);
	k->ddr(lb, lst.w, lst.n);
	u32 w[9] = { GV_CMD_HDR(GV_OP_SEGMENT, 0, 8), GV_PRIM_BASE(s_set), s_prim.n * 4, GV_STATE_BASE(s_set), s_state.n * 4, lb,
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

//the state header of st in the open segment's arena
static u32 state_hdr(const gx_snap* st)
{
	if (s_hdr_ok && s_hdr_seq == st->seq)
		return s_hdr_ofs;
	u32 w[GV_TEVC_WORDS], h[8];
	const u32* bp = st->bp;
	for (u32 i = 0; i < GV_PE_WORDS; i++)
		w[i] = raw(gv_pe_regs[i], bp[gv_pe_regs[i] & 0xFF]);
	h[2] = group(0, w, GV_PE_WORDS);
	for (u32 i = 0; i < GV_TEVC_WORDS; i++)
		w[i] = raw(gv_tevc_reg(i), bp[gv_tevc_reg(i) & 0xFF]);
	h[3] = group(1, w, GV_TEVC_WORDS);
	for (u32 i = 0; i < GV_TEVK_WORDS; i++)
		w[i] = raw(gv_tevk_reg(i), i < 16 ? st->tevreg[i >> 3][i & 7] : bp[gv_tevk_reg(i) & 0xFF]);
	h[4] = group(2, w, GV_TEVK_WORDS);
	for (u32 i = 0; i < GV_TEX_WORDS; i++)
		w[i] = raw(gv_tex_reg(i), bp[gv_tex_reg(i) & 0xFF]);
	h[5] = group(3, w, GV_TEX_WORDS);
	h[0] = gv_isp_word(bp);
	h[1] = gv_wmask(bp[BP_PE_CTRL], bp[BP_BLEND]);
	h[6] = h[7] = 0;
	//a new header only when it differs from the last one
	u32 lh = s_hdr_ok ? s_hdr_ofs * 8 : 0;
	if (!s_hdr_ok || memcmp(s_state.w + lh, h, sizeof(h)))
	{
		s_hdr_ofs = state_put(h, 8);
		s_nstate++;
	}
	s_hdr_ok = true;
	s_hdr_seq = st->seq;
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
	return s_prim.n + w <= GV_PRIM_SIZE / 4 && s_nchunk + r <= (GV_LIST_SIZE - GV_TT_SIZE) / 64 && s_state.n + 8 + GV_PE_WORDS + GV_TEVC_WORDS + GV_TEVK_WORDS + GV_TEX_WORDS <= GV_STATE_SIZE / 4;
}

static void prim_put(const gx_prim* p, u32 hdr)
{
	u32 o = s_prim.n;
	u32 ncol = (p->flags >> GX_PF_NCOL_SH) & 3, ntex = p->flags & GX_PF_NTEX;
	w_need(&s_prim, prim_words(p));
	u32* w = s_prim.w + o;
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
	s_prim.n += i;
	for (s32 ty = p->y0 / GX_TILE; ty <= p->y1 / GX_TILE; ty++)
		for (s32 tx = p->x0 / GX_TILE; tx <= p->x1 / GX_TILE; tx++)
		{
			e_words* l = &s_list[ty * GX_TILES_X + tx];
			if (l->n % GV_CHUNK_REFS == 0)
				s_nchunk++;
			w_put(l, o);
			s_nref++;
		}
	s_nprim++;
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

void crl_enc_draw(const gx_snap* st, const gx_tri* t, u32 n, u32 tu)
{
	gx_rs rs;
	gx_rs_setup(&rs, st);
	if (gx_rs_empty(&rs))
		return;
	if (n > e_ntmp)
	{
		gx_prim* m = (gx_prim*)realloc(e_tmp, n * sizeof(gx_prim));
		if (!m)
			return;
		e_tmp = m;
		e_ntmp = n;
	}
	u32 m = 0, w = 0, r = 0;
	for (u32 i = 0; i < n; i++)
		if (gx_prim_setup(&rs, &t[i], &e_tmp[m]))
		{
			w += prim_words(&e_tmp[m]);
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
		if (!fits(prim_words(&e_tmp[i]), prim_tiles(&e_tmp[i])))
		{
			s_flags |= GV_SI_SPLIT;
			crl_enc_close(0);
		}
		u32 h = state_hdr(st);
		prim_put(&e_tmp[i], h);
		s_flags |= tu;
	}
	s_ndraw++;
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
		u32 tf = ((ctrl >> 4) & 7) | ((ctrl >> 3) & 1) << 3;
		u32 bw, bh, bsz = 32;
		if (tf == 0)
			bw = 8, bh = 8;
		else if (tf <= 2 || (tf >= 7 && tf <= 10))
			bw = 8, bh = 4;
		else if (tf <= 12)
		{
			bw = 4, bh = 4;
			if (tf == 6)
				bsz = 64;
		}
		else
			return false;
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

u32 crl_enc_fence()
{
	crl_enc_close(0);
	u32 w[2] = { GV_CMD_HDR(GV_OP_FENCE, 0, 1), ++s_fence };
	cmd(w, 2);
	e_tot.fences++;
	return s_fence;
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
