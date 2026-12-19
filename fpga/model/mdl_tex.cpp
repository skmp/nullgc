//texture unit : map state (TEX group) , quad lod , level / filter choice , wrap , texel -> (line , byte) , the line
//cache (tags + data , set associative lru , 32 byte lines) , per texel decode , palettes from tmem ; and the queue
//timing (polly2 tex_fetch4_ob style : whole requests queued , misses issued when a request enters the queue ,
//hits served behind misses , results in request order)
//
//bit exact w/ tex.cpp's tex_sample (the spec : COMMANDS.md 10) , but the data path is the hw's : a texel is read
//out of its 32 byte line (guest order) and decoded on its own , nothing is decoded per image
//ram lines are tagged by guest pa , tmem lines by tmem offset (space bit 31)
//the widths are the fewest that keep every texel (COMMANDS.md 6.9)
#include "mdl.h"
#include "mdl_unit.h"

//texture formats , tlut formats
enum
{
	TF_I4 = 0,
	TF_I8 = 1,
	TF_IA4 = 2,
	TF_IA8 = 3,
	TF_RGB565 = 4,
	TF_RGB5A3 = 5,
	TF_RGBA8 = 6,
	TF_CI4 = 8,
	TF_CI8 = 9,
	TF_CI14X2 = 10,
	TF_CMPR = 14
};

static bool fmt_ok(u32 f)
{
	return f <= TF_RGBA8 || (f >= TF_CI4 && f <= TF_CI14X2) || f == TF_CMPR;
}

static bool fmt_ci(u32 f)
{
	return f >= TF_CI4 && f <= TF_CI14X2;
}

//block log2 width / height in texels
static u32 blk_wl(u32 f)
{
	return f == TF_I4 || f == TF_CI4 || f == TF_I8 || f == TF_CI8 || f == TF_IA4 || f == TF_CMPR ? 3 : 2;
}

static u32 blk_hl(u32 f)
{
	return f == TF_I4 || f == TF_CI4 || f == TF_CMPR ? 3 : 2;
}

static u32 level_bytes(u32 f, u32 w, u32 h)
{
	u32 wl = blk_wl(f), hl = blk_hl(f);
	return ((w + (1 << wl) - 1) >> wl) * ((h + (1 << hl) - 1) >> hl) * (f == TF_RGBA8 ? 64 : 32);
}

static u32 ilog2(u32 v)
{
	u32 r = 0;
	while (v >>= 1)
		r++;
	return r;
}

void mdl_tex_setup(mdl_map* mp, const gx_snap* st, u32 n, const mdl* m)
{
	u32 m0 = st->bp[BP_TX(BP_TX_MODE0, n)], m1 = st->bp[BP_TX(BP_TX_MODE1, n)];
	u32 i0 = st->bp[BP_TX(BP_TX_IMAGE0, n)], i1 = st->bp[BP_TX(BP_TX_IMAGE1, n)];
	u32 i2 = st->bp[BP_TX(BP_TX_IMAGE2, n)], i3 = st->bp[BP_TX(BP_TX_IMAGE3, n)];
	u32 tl = st->bp[BP_TX(BP_TX_TLUT, n)];
	memset(mp, 0, sizeof(*mp));
	mp->wrap_s = m0 & 3;
	mp->wrap_t = (m0 >> 2) & 3;
	mp->mag = (m0 >> 4) & 1;
	mp->min = (m0 >> 5) & 7;
	mp->diag = (m0 >> 8) & 1;
	mp->field = st->bp[BP_FIELD_MODE] & 1;
	mp->bias = (s32)(s8)((m0 >> 9) & 0xFF);
	mp->minlod = m1 & 0xFF;
	mp->maxlod = (m1 >> 8) & 0xFF;
	mp->fmt = (i0 >> 20) & 15;
	u32 w = (i0 & 0x3FF) + 1, h = ((i0 >> 10) & 0x3FF) + 1;
	mp->tmem = (i1 >> 21) & 1;
	//levels : to ceil(max lod) , preloaded to the 1x1 one (top) , ram to level 10 (past top : 1x1 levels , tex_nlev)
	u32 top = ilog2(w > h ? w : h);
	mp->nlev = 1;
	if (mp->min & 3)
	{
		u32 ml = ((u32)mp->maxlod + 15) >> 4, last = mp->tmem ? top : MDL_LEVELS - 1;
		mp->nlev = (ml < last ? ml : last) + 1;
	}
	mp->ok = fmt_ok(mp->fmt);
	if (fmt_ci(mp->fmt))
	{
		mp->tlut = 0x80000 + ((tl & 0x3FF) << 9);
		mp->tlut_fmt = (tl >> 10) & 3;
	}
	//level walk as img_make + tex_lvl_get . ram I4 .. RGBA8 (measured) : bw , bh = w , h in blocks , level l is
	//((w - 1) >> l) + 1 texels w/ rows max(bw >> l , 1) blocks apart , sum over k < l of max(lsb(bw) >> k , 1)
	//max(lsb(bh) >> k , 1) blocks from the base , at the base past top' + 1 and 3 (top' = log2(4 max(lsb(bw) , lsb(bh)))) .
	//ram ci / cmpr : levels follow each other (at the base past top + 1 and 3) . preloaded rgba8 keeps the ar / gb split ,
	//other preloaded levels alternate even / odd
	u32 a = mp->tmem ? (i1 & 0x7FFF) << 5 : ((i3 & 0xFFFFFF) << 5) & MDL_PA_MASK, a0 = a;
	u32 b = mp->tmem ? (i2 & 0x7FFF) << 5 : 0;
	u32 wl = blk_wl(mp->fmt), hl = blk_hl(mp->fmt), bsz = mp->fmt == TF_RGBA8 ? 64 : 32;
	u32 bw = (w + (1 << wl) - 1) >> wl, bh = (h + (1 << hl) - 1) >> hl, lw = bw & (0 - bw), lh = bh & (0 - bh);
	bool chain = !mp->tmem && mp->fmt <= TF_RGBA8;
	u32 top2 = ilog2(4 * (lw > lh ? lw : lh)), end = 0;
	for (u32 l = 0; l < mp->nlev; l++)
	{
		mdl_lvl* v = &mp->l[l];
		if (chain)
		{
			v->w = ((w - 1) >> l) + 1;
			v->h = ((h - 1) >> l) + 1;
			v->p = bw >> l ? bw >> l : 1;
			v->a = (l > top2 + 1 && l > 3 ? a0 : a) & MDL_PA_MASK;
			u32 nbx = (v->w + (1 << wl) - 1) >> wl, nby = (v->h + (1 << hl) - 1) >> hl;
			u32 e = v->a - a0 + ((nby - 1) * v->p + nbx) * bsz;
			v->ok = mdl_ram_ok(m, v->a, e - (v->a - a0));
			end = e > end ? e : end;
			a += (lw >> l ? lw >> l : 1) * (lh >> l ? lh >> l : 1) * bsz;
			continue;
		}
		v->w = w >> l ? w >> l : 1;
		v->h = h >> l ? h >> l : 1;
		v->p = (v->w + (1 << wl) - 1) >> wl;
		u32 sz = level_bytes(mp->fmt, v->w, v->h);
		if (!mp->tmem)
		{
			u32 e = (l > top + 1 && l > 3 ? 0 : a - a0) + sz;
			v->a = (a0 + e - sz) & MDL_PA_MASK;
			v->ok = mdl_ram_ok(m, v->a, sz);
			end = e > end ? e : end;
			a += sz;
		}
		else
		{
			v->a = a;
			v->b = b;
			v->ok = true;
			if (mp->fmt == TF_RGBA8)
			{
				a += sz / 2;
				b += sz / 2;
			}
			else
			{
				u32 t = b;
				b = a + sz;
				a = t;
			}
		}
	}
	//efb copies keep the lines of a ram map whose levels fit its cache regions (bits 15-17 : 3 32 kb , 4 128 kb , 5 512 kb ,
	//even + odd , tex_int.h tex_cache_bytes)
	u32 ce = (i1 >> 15) & 7, co = (i2 >> 15) & 7;
	u32 cap = (ce >= 3 && ce <= 5 ? 0x8000u << (ce - 3) * 2 : 0) + (co >= 3 && co <= 5 ? 0x8000u << (co - 3) * 2 : 0);
	mp->keep = !mp->tmem && end <= cap;
}

//line cache

void mdl_tc_drop(mdl* m, u32 kind, u32 lo, u32 hi)
{
	if (m->hk && m->hk->tc_drop)
		m->hk->tc_drop(m, kind, lo, hi);
	for (mdl_line& l : m->tc)
	{
		if (l.tag == ~0u)
			continue;
		bool tm = l.tag >> 31;
		u32 a = (l.tag & 0x7FFFFFFF) << 5;
		bool d;
		if (kind == 0)
			d = !tm;
		else if (kind == 1)
			d = tm;
		else if (kind == 2)
			d = true;
		else if (kind == 4)
			d = l.stale;
		else
		{
			d = !tm && a < hi && lo < a + 32;
			if (d && l.keep)
				d = false, l.stale = true;
		}
		if (d)
			l.tag = ~0u;
	}
	if (kind != 3)
		m->infl.clear();
}

//the 32 bytes of a line , through the cache (fill on a miss) ; records the line in the current request
static void line_rd(mdl* m, bool tm, u32 a, u8 out[32], bool keep = false)
{
	u32 tag = (tm ? 0x80000000u : 0) | a >> 5;
	m->perf[P_TEX_LINES]++;
	mdl_req* r = m->cur_req;
	bool seen = false;
	if (r)
		for (u32 i = 0; i < r->n; i++)
			if (r->line[i] == tag)
			{
				seen = true;
				break;
			}
	u32 set = (a >> 5) % m->tc_sets;
	mdl_line* ln = &m->tc[set * m->c.tex_ways];
	mdl_line* hit = 0;
	mdl_line* vic = ln;
	for (u32 i = 0; i < m->c.tex_ways; i++)
	{
		if (ln[i].tag == tag)
		{
			hit = &ln[i];
			break;
		}
		if (ln[i].tag == ~0u || (vic->tag != ~0u && ln[i].use < vic->use))
			vic = &ln[i];
	}
	if (!hit)
	{
		hit = vic;
		hit->tag = tag;
		hit->stale = false;
		//the tmem image is in ddr3 too (TMEM_BASE default)
		if (tm)
			memcpy(hit->d, m->tmem + (a & MDL_TMEM_MASK & ~31u), 32);
		else
			memcpy(hit->d, &m->ram[a & ~31u], 32);
		m->perf[P_TEX_BYTES] += 32;
		m->perf[P_DDR_RD] += 32;
		m->perf[P_TEX_MISS]++;
		if (r && !seen && r->n < MDL_REQ_LINES)
		{
			r->line[r->n++] = tag;
			r->nmiss++;
			//misses first in the list : line[0 .. nmiss) , reordered below
			u32 t = r->line[r->n - 1];
			r->line[r->n - 1] = r->line[r->nmiss - 1];
			r->line[r->nmiss - 1] = t;
		}
	}
	else if (r && !seen && r->n < MDL_REQ_LINES)
		r->line[r->n++] = tag;
	hit->use = ++m->tc_use;
	hit->keep = keep;
	memcpy(out, hit->d, 32);
}

//texel decode (tex_dec.cpp's formats) , out of guest order line bytes

static INLINE void put(u8* o, u32 r, u32 g, u32 b, u32 a)
{
	o[0] = (u8)r;
	o[1] = (u8)g;
	o[2] = (u8)b;
	o[3] = (u8)a;
}

static INLINE u32 x4(u32 v)
{
	return v * 17;
}
static INLINE u32 x5(u32 v)
{
	return (v << 3) | (v >> 2);
}
static INLINE u32 x6(u32 v)
{
	return (v << 2) | (v >> 4);
}
static INLINE u32 x3(u32 v)
{
	return (v << 5) | (v << 2) | (v >> 1);
}

static INLINE void c565(u8* o, u32 v)
{
	put(o, x5(v >> 11), x6((v >> 5) & 63), x5(v & 31), 255);
}

static INLINE void c5a3(u8* o, u32 v)
{
	if (v & 0x8000)
		put(o, x5((v >> 10) & 31), x5((v >> 5) & 31), x5(v & 31), 255);
	else
		put(o, x4((v >> 8) & 15), x4((v >> 4) & 15), x4(v & 15), x3((v >> 12) & 7));
}

//palette entry idx of texel x , y (palette ram : tmem at fill time ; tmem doesn't change inside a segment) : the odd
//half as 16384 lines of 32 bytes , line ((tlut line) | idx) & 0x3FFF , 16 bit word (x & 1) * 3 + (y & 1) * 12 (a tlut load
//writes an entry 16 times) . tlut format 3 : a part of the entry by x , y as I4 (ci4) / I8 (ci8) / IA4 (ci14x2)
static void ctlut(const mdl* m, u8* o, u32 cf, u32 fmt, u32 tlut, u32 idx, u32 x, u32 y)
{
	u32 a = 0x80000 + ((((tlut - 0x80000) >> 5) | idx) & 0x3FFF) * 32 + ((x & 1) * 3 + (y & 1) * 12) * 2;
	u32 v = (u32)m->tmem[a] << 8 | m->tmem[a + 1];
	if (fmt == 1)
		c565(o, v);
	else if (fmt == 2)
		c5a3(o, v);
	else if (fmt == 0)
		put(o, v & 255, v & 255, v & 255, v >> 8);
	else if (cf == TF_CI4)
	{
		u32 i = x4((v >> (12 - ((x & 1) * 2 + (y & 1)) * 4)) & 15);
		put(o, i, i, i, i);
	}
	else
	{
		u32 b = (v >> ((x & 1) ? 0 : 8)) & 255;
		if (cf == TF_CI8)
			put(o, b, b, b, b);
		else
			put(o, x4(b & 15), x4(b & 15), x4(b & 15), x4(b >> 4));
	}
}

//a preloaded line as 4 bit formats read it : in each 8 bytes , the high nibbles of bytes 0-7 then the low ones (the
//preload types put ram nibbles there , mdl_cmd.cpp)
static void line_4b(u8 d[32])
{
	u8 t[32];
	for (u32 g = 0; g < 32; g += 8)
		for (u32 k = 0; k < 8; k++)
		{
			u32 n0 = k * 2, n1 = k * 2 + 1;
			u32 h = n0 < 8 ? d[g + n0] >> 4 : d[g + n0 - 8] & 15;
			u32 l = n1 < 8 ? d[g + n1] >> 4 : d[g + n1 - 8] & 15;
			t[g + k] = (u8)(h << 4 | l);
		}
	memcpy(d, t, 32);
}

static INLINE u32 hw16(const u8* d, u32 n)
{
	return (u32)d[n * 2] << 8 | d[n * 2 + 1];
}

//texel (x , y) of level l (in range) -> its line(s) and its place in the block (the rtl's tex_addr)
void mdl_tex_addr(const mdl_map* mp, u32 l, u32 x, u32 y, mdl_taddr* o)
{
	const mdl_lvl* v = &mp->l[l];
	memset(o, 0, sizeof(*o));
	o->ok = v->ok;
	if (!v->ok)
		return;
	u32 f = mp->fmt, wl = blk_wl(f), hl = blk_hl(f);
	//x y 10 bits , 16 bit block index , 23 bit offset in the texture . a 2^n size needs a shift , no product
	x = cutu(x, 10);
	y = cutu(y, 10);
	u32 bpr = v->p;
	u32 blk = cutu((bpr & (bpr - 1) ? (u32)mul(MU_TEX, y >> hl, -8, bpr, -9) : (y >> hl) * bpr) + (x >> wl), 16);
	o->bx = x & ((1 << wl) - 1);
	o->by = y & ((1 << hl) - 1);
	o->n = o->by << wl | o->bx;
	o->tm = mp->tmem;
	o->two = f == TF_RGBA8;
	if (!mp->tmem)
	{
		o->a = (v->a + blk * (f == TF_RGBA8 ? 64 : 32)) & MDL_PA_MASK;
		o->a2 = o->a + 32;
	}
	else
	{
		o->a = (v->a + blk * 32) & MDL_TMEM_MASK;
		o->a2 = (v->b + blk * 32) & MDL_TMEM_MASK;
	}
}

//texel (x , y) out of its line bytes d (and rgba8's second line d2) , guest order -> r g b a (the rtl's tex_filt
//decode) . palettes from m->tmem
void mdl_tex_dec(const mdl* m, const mdl_map* mp, const mdl_taddr* ta, u32 x, u32 y, const u8* line, const u8* d2, u8 o[4])
{
	u32 f = mp->fmt, n = ta->n, bx = ta->bx, by = ta->by;
	u8 d[32];
	memcpy(d, line, 32);
	if (mp->tmem && (f == TF_I4 || f == TF_CI4 || f == TF_CMPR))
		line_4b(d);
	u32 t;
	switch (f)
	{
	case TF_I4:
		t = x4((d[n >> 1] >> ((n & 1) ? 0 : 4)) & 15);
		put(o, t, t, t, t);
		break;
	case TF_I8:
		t = d[n];
		put(o, t, t, t, t);
		break;
	case TF_IA4:
		t = d[n];
		put(o, x4(t & 15), x4(t & 15), x4(t & 15), x4(t >> 4));
		break;
	case TF_IA8:
		t = hw16(d, n);
		put(o, t & 255, t & 255, t & 255, t >> 8);
		break;
	case TF_RGB565:
		c565(o, hw16(d, n));
		break;
	case TF_RGB5A3:
		c5a3(o, hw16(d, n));
		break;
	case TF_RGBA8: {
		u32 ar = hw16(d, n), gb = hw16(d2, n);
		put(o, ar & 255, gb >> 8, gb & 255, ar >> 8);
		break;
	}
	case TF_CI4:
		ctlut(m, o, f, mp->tlut_fmt, mp->tlut, (d[n >> 1] >> ((n & 1) ? 0 : 4)) & 15, x, y);
		break;
	case TF_CI8:
		ctlut(m, o, f, mp->tlut_fmt, mp->tlut, d[n], x, y);
		break;
	case TF_CI14X2:
		ctlut(m, o, f, mp->tlut_fmt, mp->tlut, hw16(d, n) & 0x3FFF, x, y);
		break;
	case TF_CMPR: {
		//sub block (tl tr bl br) of 8 bytes : 2 rgb565 colours , a row byte per texel row
		const u8* s = d + ((by >> 2) * 2 + (bx >> 2)) * 8;
		u32 c0 = (u32)s[0] << 8 | s[1], c1 = (u32)s[2] << 8 | s[3];
		u32 idx = (s[4 + (by & 3)] >> (6 - (bx & 3) * 2)) & 3;
		u8 p0[4], p1[4];
		c565(p0, c0);
		c565(p1, c1);
		if (idx < 2)
		{
			memcpy(o, idx ? p1 : p0, 4);
			break;
		}
		for (u32 c = 0; c < 3; c++)
		{
			u32 a = p0[c], b = p1[c];
			if (c0 > c1)
				o[c] = (u8)(idx == 2 ? (5 * a + 3 * b) >> 3 : (3 * a + 5 * b) >> 3);
			else
				o[c] = (u8)((a + b) / 2);
		}
		o[3] = idx == 2 || c0 > c1 ? 255 : 0;
		break;
	}
	default:
		put(o, 0, 0, 0, 0);
		break;
	}
}

//texel (x , y) of level l (in range) -> r g b a , through the line cache
static void fetch(mdl* m, const mdl_map* mp, u32 l, u32 x, u32 y, u8 o[4])
{
	mdl_taddr ta;
	mdl_tex_addr(mp, l, x, y, &ta);
	if (!ta.ok)
	{
		put(o, 0, 0, 0, 0);
		return;
	}
	u8 d[32], d2[32] = {};
	line_rd(m, ta.tm, ta.a, d, !ta.tm && mp->keep);
	if (ta.two)
		line_rd(m, ta.tm, ta.a2, d2, !ta.tm && mp->keep);
	mdl_tex_dec(m, mp, &ta, x, y, d, d2, o);
}

//lod (tex.cpp quad_lod) , 1/32 , biased : the largest |ds| / |dt| , its leading one and the 5 bits under it (a priority
//encoder and a shift , no multiplier) . differences 26 bits signed , rho saturated at 2^21 (past every level w/ any bias) ,
//the biased lod saturated to -1 .. 320 , 10 bits signed (a 0 rho is as a 1 : under 0 w/ any bias) . BP_FIELD_MODE
//bit 0 : the second difference >> 1
static INLINE u32 rho1(s32 a, s32 b, u32 sh = 0)
{
	s32 d = cuts(a - b, 26);
	u32 r = (u32)(d < 0 ? ~d : d) >> sh;
	return r >> 21 ? 1 << 21 : r;
}

static s32 quad_lod(const mdl_map* mp, const s32 st[4][2])
{
	u32 a = mp->diag ? 3 : 1, b = mp->diag ? 1 : 0, r = 0;
	for (u32 k = 0; k < 2; k++)
	{
		u32 d0 = rho1(st[a][k], st[0][k]), d1 = rho1(st[2][k], st[b][k], mp->field);
		r = d0 > r ? d0 : r;
		r = d1 > r ? d1 : r;
	}
	r = r ? r : 1;
	s32 e = 31 - __builtin_clz(r);
	return mdl_clampi((e - GX_TC_FRAC - 1) * 32 + (s32)(((u64)r << 5) >> e) + mp->bias, -1, 320);
}

//a texel index , 11 bits : signed and saturated to clamp , and w/ n - 1 (any size , measured) for repeat and mirror
//(mirror : flipped when i & n)
static INLINE u32 wrap(s32 i, u32 n, u32 mode)
{
	u32 u = cutu((u32)i, 11);
	if (mode == 1)
		return u & (n - 1);
	if (mode == 2)
		return (u & n ? ~u : u) & (n - 1);
	i = mdl_clampi(i, -1024, 1023);
	return i < 0 ? 0 : (u32)i >= n ? n - 1
	                               : (u32)i;
}

//the second texel of a linear pair from the first (a = wrap(i , n , mode)) : + 1 , 0 after n - 1 (repeat) , - 1 down to
//0 where mirror flipped , n - 1 stays (mirror , our choice) ; clamp : i + 1 before the saturation
static INLINE u32 wrap1(s32 i, u32 a, u32 n, u32 mode)
{
	if (mode == 1)
		return a == n - 1 ? 0 : a + 1;
	if (mode == 2)
		return cutu((u32)i, 11) & n ? (a ? a - 1 : 0) : a == n - 1 ? a
		                                                           : a + 1;
	return wrap(i + 1, n, mode);
}

//linear : level 0 coordinate (s17.6 , 24 bits signed , the filter doesn't see the lowest bit of s17.7) -> level l's first
//texel , 6 bit weight of the second ; the same at l + 1 blended w/ l (mirrored halves : halved after the mirroring)
#define TX_FRAC (GX_TC_FRAC - 1)
static INLINE s32 lin_pos(s32 s, u32 l)
{
	return (s >> l) - 32;
}
static INLINE s32 lin_next(s32 s, u32 l, u32 n, u32 mode)
{
	s32 i = s >> (l + TX_FRAC);
	if (mode == 2 && cutu((u32)i, 11) & n)
		return -((32 - lin_pos(s, l)) >> 1);
	return lin_pos(s, l + 1);
}

//a + ((b - a) f >> n) , f n bits : one 9x6 product , 8 bit adder
static INLINE u32 lerp(u32 a, u32 b, u32 f, u32 n)
{
	return cutu(a + (u32)(cuts((s32)mul(MU_TEX, (s32)(b - a), 9, f, -(s32)n), n + 8) >> n), 8);
}

//the texels of a pixel at level l0 + k (s , t level 0 coords , s17.6) : x[0] y[0] and , linear , x[1] y[1] and the
//weights (nearest : x[1] = x[0] , y[1] = y[0] , weights 0)
static INLINE void taps(const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 x[2], u32 y[2], u32* fu, u32* fv)
{
	u32 l = l0 + k, w = mp->l[l].w, h = mp->l[l].h;
	if (!lin)
	{
		x[0] = x[1] = wrap(s >> (l + TX_FRAC), w, mp->wrap_s);
		y[0] = y[1] = wrap(t >> (l + TX_FRAC), h, mp->wrap_t);
		*fu = *fv = 0;
		return;
	}
	s32 u = k ? lin_next(s, l0, mp->l[l0].w, mp->wrap_s) : lin_pos(s, l);
	s32 v = k ? lin_next(t, l0, mp->l[l0].h, mp->wrap_t) : lin_pos(t, l);
	*fu = u & 63;
	*fv = v & 63;
	x[0] = wrap(u >> 6, w, mp->wrap_s);
	x[1] = wrap1(u >> 6, x[0], w, mp->wrap_s);
	y[0] = wrap(v >> 6, h, mp->wrap_t);
	y[1] = wrap1(v >> 6, y[0], h, mp->wrap_t);
}

//one filtered texel at level l0 + k (s , t level 0 coords , s17.6)
static void texel(mdl* m, const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 out[4])
{
	u32 l = l0 + k, x[2], y[2], fu, fv;
	u8 p[4][4];
	taps(mp, l0, k, s, t, lin, x, y, &fu, &fv);
	if (!lin)
	{
		fetch(m, mp, l, x[0], y[0], p[0]);
		for (u32 c = 0; c < 4; c++)
			out[c] = p[0][c];
		return;
	}
	fetch(m, mp, l, x[0], y[0], p[0]);
	fetch(m, mp, l, x[1], y[0], p[1]);
	fetch(m, mp, l, x[0], y[1], p[2]);
	fetch(m, mp, l, x[1], y[1], p[3]);
	for (u32 c = 0; c < 4; c++)
		out[c] = lerp(lerp(p[0][c], p[1][c], fu, 6), lerp(p[2][c], p[3][c], fu, 6), fv, 6);
}

//filter from the biased lod , levels from the clamped one (tex.cpp pick) : linear or not , the level , the next one
//and the mip fraction (5 bits , 0 : no blend)
bool mdl_tex_pick(const mdl_map* mp, const s32 st[4][2], u32* pl0, u32* pl1, u32* pf)
{
	s32 lod = quad_lod(mp, st);
	bool lin = lod < 0 ? mp->mag != 0 : (mp->min & 4) != 0;
	//min then max (max wins when min > max)
	if (lod < mp->minlod * 2)
		lod = mp->minlod * 2;
	if (lod > mp->maxlod * 2)
		lod = mp->maxlod * 2;
	u32 l0 = 0, l1 = 0, f = 0, mip = mp->min & 3, top = mp->nlev - 1;
	if (mip && lod > 0)
	{
		if (mip == 1)
		{
			l0 = (u32)(lod + 16) >> 5;
			if (l0 > top)
				l0 = top;
		}
		else
		{
			l0 = (u32)lod >> 5;
			f = lod & 31;
			if (l0 >= top)
			{
				l0 = top;
				f = 0;
			}
			l1 = l0 + 1;
		}
	}
	*pl0 = l0;
	*pl1 = l1;
	*pf = f;
	return lin;
}

//the unit's pieces for the rtl benches (mdl_unit.h)
s32 mdl_tex_lod(const mdl_map* mp, const s32 st[4][2])
{
	return quad_lod(mp, st);
}
u32 mdl_tex_wrap(s32 i, u32 n, u32 mode)
{
	return wrap(i, n, mode);
}
u32 mdl_tex_wrap1(s32 i, u32 a, u32 n, u32 mode)
{
	return wrap1(i, a, n, mode);
}
s32 mdl_tex_lin_pos(s32 s, u32 l)
{
	return lin_pos(s, l);
}
s32 mdl_tex_lin_next(s32 s, u32 l, u32 n, u32 mode)
{
	return lin_next(s, l, n, mode);
}
u32 mdl_tex_lerp(u32 a, u32 b, u32 f, u32 n)
{
	return lerp(a, b, f, n);
}
void mdl_tex_taps(const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 x[2], u32 y[2], u32* fu, u32* fv)
{
	taps(mp, l0, k, s, t, lin, x, y, fu, fv);
}
void mdl_tex_texel(mdl* m, const mdl_map* mp, u32 l0, u32 k, s32 s, s32 t, bool lin, u32 out[4])
{
	texel(m, mp, l0, k, s, t, lin, out);
}

void mdl_tex_sample(mdl* m, const mdl_map* mp, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	m->perf[P_TEX_REQ]++;
	if (!mp->ok)
	{
		m->cov[C_TEX_BADFMT]++;
		memset(out, 0, 16);
		return;
	}
	u32 l0, l1, f;
	bool lin = mdl_tex_pick(mp, st, &l0, &l1, &f);
	u64* cv = m->cov;
	cv[C_TFMT + mp->fmt]++;
	cv[mp->tmem ? C_TEX_TMEM : C_TEX_RAM]++;
	cv[lin ? C_TEX_LIN : C_TEX_NEAR]++;
	cv[C_TEX_TRI] += f != 0;
	cv[C_TEX_MIPN] += (mp->min & 3) == 1 && l0 > 0;
	for (u32 k = 0; k < 2; k++)
	{
		u32 wm = k ? mp->wrap_t : mp->wrap_s, sz = k ? mp->l[0].h : mp->l[0].w;
		cv[wm == 1 ? C_TEX_REPEAT : wm == 2 ? C_TEX_MIRROR
		                                    : C_TEX_CLAMP]++;
		cv[C_TEX_NPOT] += (wm == 1 || wm == 2) && (sz & (sz - 1));
	}
	if (fmt_ci(mp->fmt))
		cv[C_TLUT + (mp->tlut_fmt < 3 ? mp->tlut_fmt : 2)]++;
	cv[C_TEX_BADLVL] += !mp->l[l0].ok || (f && !mp->l[l1].ok);
	for (u32 i = 0; i < 4; i++)
	{
		if (!(mask & (1 << i)))
			continue;
		u32 a[4];
		texel(m, mp, l0, 0, st[i][0] >> 1, st[i][1] >> 1, lin, a);
		if (f)
		{
			u32 b[4];
			texel(m, mp, l0, 1, st[i][0] >> 1, st[i][1] >> 1, lin, b);
			for (u32 c = 0; c < 4; c++)
				a[c] = lerp(a[c], b[c], f, 5);
		}
		for (u32 c = 0; c < 4; c++)
			out[i][c] = (u8)a[c];
	}
}

//queue timing for the requests of one quad (m->qreq , in tev call order) . t_front : when the tsp front end has the
//quad's coordinates . a request takes a queue slot (free when the request D back was consumed) , its missing
//lines go to memory at once (the lookahead walker sees the whole queue) through tex_out fill slots and the port ;
//dependent requests (indirect offsets) wait for the quad's indirect texels . returns when all texels are there
double mdl_tex_time(mdl* m, double t_front, double* t_issue)
{
	double ready = t_front + m->c.tex_hit, t = t_front, ind = t_front;
	m->rq_last.clear();
	u32 D = (u32)m->rq_c.size();
	for (mdl_req& r : m->qreq)
	{
		//queue slot
		double slot = m->rq_c[m->rq_i];
		if (slot > t)
			t = slot;
		double tr = t;
		if (r.dep && ind > tr)
		{
			tr = ind;
			m->perf[P_TEX_DEP]++;
		}
		double rr = tr + m->c.tex_hit;
		for (u32 i = 0; i < r.n; i++)
		{
			u32 ln = r.line[i];
			double lr = -1;
			for (auto& f : m->infl)
				if (f.first == ln)
				{
					lr = f.second;
					break;
				}
			if (i < r.nmiss && lr < 0)
			{
				//a fill : the earliest free slot , then the port
				u32 k = 0;
				for (u32 j = 1; j < m->out_t.size(); j++)
					if (m->out_t[j] < m->out_t[k])
						k = j;
				double is = tr > m->out_t[k] ? tr : m->out_t[k];
				if (is > tr + 1)
					m->perf[P_TEX_PREFETCH]++;
				double dn = is + m->c.ddr_lat;
				if (dn < m->port_t)
					dn = m->port_t;
				dn += m->c.ddr_line;
				m->port_t = dn;
				m->out_t[k] = dn;
				lr = dn;
				if (m->infl.size() > 256)
					m->infl.erase(m->infl.begin(), m->infl.begin() + 128);
				m->infl.push_back(std::make_pair(ln, dn));
			}
			if (lr > rr)
				rr = lr;
		}
		if (r.ind && rr > ind)
			ind = rr;
		if (rr > ready)
			ready = rr;
		m->rq_last.push_back(m->rq_i);//its consume time is set by the tsp
		m->rq_i = (m->rq_i + 1) % D;
	}
	*t_issue = t;
	return ready;
}

//tex_l1 exports (docs/fpga/RTL.md 6.5) : a line through the model's cache , as a texel fetch reads it
void mdl_tex_line(mdl* m, bool tm, u32 a, u8 out[32], bool keep)
{
	line_rd(m, tm, a, out, keep);
}
