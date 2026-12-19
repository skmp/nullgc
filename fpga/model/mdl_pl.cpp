//plane evaluation : the isp's row walker (edges , z) and the tsp's attribute unit (z , colors , texcoords , the divide) .
//the bits of gx_px_edges / gx_px_z / gx_px_color / gx_px_tc (setup.h) , structured like the rtl : products only where a
//prim starts in a tile and in the divide , adders from there on (mdl_num.h counts) . the widths are the fewest that keep
//every covered pixel right (MDL_*W , COMMANDS.md 6.8) , the rest wraps . the lod needs the uncovered pixels of a quad too ,
//up to 60 bits on a sliver : a covered one + the difference of two pixel offsets
#include "mdl.h"
#include "gc/gx/setup/rcp.h"

mdl_mstat mdl_ms;

//a plane from the prim's first quad to quad (i , j) from it , mod 2^w . every step is a multiple of 24 , the 3 low bits of k
//never change : w - 3 bit adders , steps 3 S . 3 i fits 11 bits , signed (a tile can start left of the bbox)
static INLINE u64 cut(u64 v, u32 w)
{
	return v & ~(u64)0 >> (64 - w);
}
static void pl_start(mdl_pi* o, u32 unit, u64 k, u64 sx, u64 sy, s32 i, s32 j, u32 w)
{
	o->w = w;
	o->lo = k & 7;
	o->v = cut((k >> 3) + mulw(unit, sx, w - 3, i * 3, 11) + mulw(unit, sy, w - 3, j * 3, 11), w - 3);
	o->dx = cut(sx + (sx << 1), w - 3);
	o->dy = cut(sy + (sy << 1), w - 3);
}
//z , color : +-6 , the slopes cut to c bits
static void pl_ofs(mdl_pi* o, u64 sx, u64 sy, u32 c)
{
	u64 m = ~(u64)0 << c, x = sx & m, y = sy & m;
	x = (x + (x << 1)) << 1;
	y = (y + (y << 1)) << 1;
	for (u32 i = 0; i < 4; i++)
		o->o[i] = ((i & 1 ? x : 0 - x) + (i & 2 ? y : 0 - y)) & ~(u64)0x3FFF;
}
//texcoords : + 12 from the even pixel
static void pl_ofs_t(mdl_pi* o, u64 sx, u64 sy)
{
	u64 x = (sx + (sx << 1)) << 2, y = (sy + (sy << 1)) << 2;
	for (u32 i = 0; i < 4; i++)
		o->o[i] = ((i & 1 ? x : 0) + (i & 2 ? y : 0)) & ~(u64)0x3FFF;
}

static INLINE u64 u64_of(const u32 v[2])
{
	return (u64)v[1] << 32 | v[0];
}

void mdl_walk_start(mdl_walk* w, const gx_prim* p, s32 X0, s32 y)
{
	s32 ox = X0 - p->x0, oy = y - p->y0;
	//e >= bias is floor((e - bias) / 12) >= 0 , whose steps are the bare deltas : MDL_EW bits . the third edge is the
	//other two's rest , no product
	u32 r[3];
	for (u32 k = 0; k < 3; k++)
	{
		s64 e = (s64)p->e[k] - (p->bias >> k & 1);//64 bits : e - bias and 11 - e don't wrap at -2^31
		r[k] = (u32)(e >= 0 ? e / 12 : -((11 - e) / 12));
		w->dx[k] = (u32)(p->dx[k] / 12);
		w->dy[k] = (u32)(p->dy[k] / 12);
		w->e[k] = k < 2 ? (u32)mul(MU_ISP, p->dx[k] / 12, 16, ox, 11) + (u32)mul(MU_ISP, p->dy[k] / 12, 16, oy, 11) : 0 - w->e[0] - w->e[1];
	}
	for (u32 k = 0; k < 3; k++)
		w->e[k] += r[k];
	u64 sx = u64_of(p->z.sx), sy = u64_of(p->z.sy);
	pl_start(&w->z, MU_ISP, u64_of(p->z.k), sx, sy, (X0 >> 1) - (p->x0 >> 1), (y >> 1) - (p->y0 >> 1), MDL_ZW);
	pl_ofs(&w->z, sx, sy, GX_PL_Z);
	w->y = y;
}

u32 mdl_walk_row(const mdl_walk* w, u32 z[32])
{
	u32 e[3] = { w->e[0], w->e[1], w->e[2] }, m = 0;
	u64 v = w->z.v;
	for (u32 x = 0; x < 32; x++)
	{
		bool in = true;
		for (u32 k = 0; k < 3; k++)
		{
			in = in && !(e[k] >> (MDL_EW - 1) & 1);
			e[k] += w->dx[k];
		}
		m |= (u32)in << x;
		z[x] = gx_z_clamp(mdl_sx((v << 3) + w->z.o[(x & 1) | (w->y & 1) << 1], MDL_ZW));
		if (x & 1)
			v += w->z.dx;
	}
	return m;
}

void mdl_walk_next(mdl_walk* w)
{
	for (u32 k = 0; k < 3; k++)
		w->e[k] += w->dy[k];
	if (w->y & 1)
		w->z.v += w->z.dy;
	w->y++;
}

void mdl_att_start(mdl_att* a, const gx_prim* p, s32 X0, s32 Y0)
{
	s32 i = (X0 >> 1) - (p->x0 >> 1), j = (Y0 >> 1) - (p->y0 >> 1);
	a->ncol = (p->flags >> GX_PF_NCOL_SH) & 3;
	a->ntex = p->flags & GX_PF_NTEX;
	u64 sx = u64_of(p->z.sx), sy = u64_of(p->z.sy);
	pl_start(&a->z, MU_ATT, u64_of(p->z.k), sx, sy, i, j, MDL_ZW);
	pl_ofs(&a->z, sx, sy, GX_PL_Z);
	for (u32 c = 0; c < a->ncol; c++)
		for (u32 k = 0; k < 4; k++)
		{
			const gx_plc* l = &p->c[c][k];
			sx = (u64)(s64)l->sx;
			sy = (u64)(s64)l->sy;
			pl_start(&a->c[c][k], MU_ATT, (u64)(s64)l->k, sx, sy, i, j, MDL_CW);
			pl_ofs(&a->c[c][k], sx, sy, GX_PL_C);
		}
	for (u32 t = 0; t < a->ntex; t++)
	{
		if (p->flags & (GX_PF_TC0 << t))
			continue;
		for (u32 k = 0; k < (p->flags & (GX_PF_TCA << t) ? 2u : 3u); k++)
		{
			sx = u64_of(p->t[t][k].sx);
			sy = u64_of(p->t[t][k].sy);
			pl_start(&a->t[t][k], MU_ATT, u64_of(p->t[t][k].k), sx, sy, i, j, MDL_TW);
			pl_ofs_t(&a->t[t][k], sx, sy);
		}
	}
}

//v n , n 4 bits : 3 adders
static INLINE u64 mul4(u64 v, u32 n)
{
	return (n & 1 ? v : 0) + (n & 2 ? v << 1 : 0) + (n & 4 ? v << 2 : 0) + (n & 8 ? v << 3 : 0);
}
//the quad's value , w/o the pixel offsets
static INLINE u64 pl_quad(const mdl_pi* l, u32 qx, u32 qy)
{
	return l->v + mul4(l->dx, qx) + mul4(l->dy, qy);
}

//pixel i : right in the plane's width if it's covered
static INLINE s64 pl_px(const mdl_pi* l, u64 v, u32 i)
{
	return mdl_sx((v << 3 | l->lo) + l->o[i], l->w);
}
//c a covered one of the quad : any pixel , from c's value and the offsets
static INLINE s64 pl_px(const mdl_pi* l, u64 v, u32 c, u32 i)
{
	return mdl_sx((u64)pl_px(l, v, c) + l->o[i] - l->o[c], MDL_UW);
}

//gx_rcp_px : a 32 x 12 table (the 13th bit is always 1 , the slope is the difference of two entries , 4096 after the last) ,
//the guess g in a 8x7 , a newton step on the residual d (13 bits signed) in a 13x18 (the 3 low bits of q : 3 adders) and
//a 13x13 , so g 2^23 + g d instead of the long product
u32 mdl_rcp21(u32 q)
{
	u32 i = q >> 15 & 31, b = gx_rcp_px_tab[i][0], s = b - (i < 31 ? gx_rcp_px_tab[i + 1][0] : 4096);
	u32 g = (b * 128u - (u32)mul(MU_DIV, s, -8, q >> 8 & 127, -7)) >> 7;
	s64 qg = (mul(MU_DIV, q >> 3, -18, g, -13) << 3) + (q & 1 ? g : 0) + (q & 2 ? g << 1 : 0) + (q & 4 ? g << 2 : 0);
	s64 d = mdl_sx(~(u64)qg >> 11, 13);
	return (g << 8) + (u32)(s32)(mul(MU_DIV, d, 13, g, -13) >> 14);
}

//(s r) >> 19 , r 21 bits : one 27x27 . s of more than 27 bits (slivers) : a second pass through it , 26 low bits (the port
//stays signed) and 20 high ones
static INLINE s64 mul_sr(s64 s, u32 r, bool two)
{
	if (!two)
		return mul(MU_DIV, s, 27, r, -21) >> 19;
	return (s64)((u64)mul(MU_DIV, s >> 26, 20, r, -21) << 7) + (mul(MU_DIV, s & 0x3FFFFFF, 27, r, -21) >> 19);
}

u32 mdl_att_quad(const mdl_att* a, const gx_prim* p, u32 qx, u32 qy, u32 mask, gx_quad* q)
{
	u32 c0 = (u32)__builtin_ctz(mask), np2 = 0;
	u64 v = pl_quad(&a->z, qx, qy);
	for (u32 i = 0; i < 4; i++)
		q->z[i] = gx_z_clamp(pl_px(&a->z, v, i));
	gx_fz_set(q->zf, (s64)(v << 3 | a->z.lo), (const s64*)a->z.o);
	for (u32 c = 0; c < a->ncol; c++)
		for (u32 k = 0; k < 4; k++)
		{
			u64 cv = pl_quad(&a->c[c][k], qx, qy);
			for (u32 i = 0; i < 4; i++)
				q->clr[c][i][k] = gx_c_clamp((s32)pl_px(&a->c[c][k], cv, i));
		}
	for (u32 t = 0; t < a->ntex; t++)
	{
		if (p->flags & (GX_PF_TC0 << t))
		{
			memset(q->tc[t], 0, sizeof(q->tc[t]));
			continue;
		}
		bool aff = p->flags & (GX_PF_TCA << t);
		u64 b[3] = { pl_quad(&a->t[t][0], qx, qy), pl_quad(&a->t[t][1], qx, qy), aff ? 0 : pl_quad(&a->t[t][2], qx, qy) };
		for (u32 i = 0; i < 4; i++)
		{
			//1/2 units . covered : 33 bits , the rest of the quad 46
			bool cov = mask >> i & 1;
			s64 d = aff ? 0 : pl_px(&a->t[t][2], b[2], c0, i) >> 14;
			s64 s[2] = { pl_px(&a->t[t][0], b[0], c0, i), pl_px(&a->t[t][1], b[1], c0, i) };
			if (aff)
			{
				for (u32 j = 0; j < 2; j++)
					q->tc[t][i][j] = gx_tc_aff(s[j], p->tk[j] >> (t * 4) & 15);
				continue;
			}
			s[0] >>= 14;
			s[1] >>= 14;
			s32 w = cov ? 33 : 46;
			mdl_ms.wide += !mdl_fits(d, w) || !mdl_fits(s[0], w) || !mdl_fits(s[1], w);
			//|q| 's leading one , 21 bits from there , ones' complement . 0 : as 1
			u64 n = (u64)(d < 0 ? ~d : d);
			n = n ? n : 1;
			u32 e = 64 - (u32)__builtin_clzll(n), r = mdl_rcp21((u32)(n << (64 - e) >> 43));
			bool two = !mdl_fits(s[0], 27) || !mdl_fits(s[1], 27);
			mdl_ms.div[!cov][two]++;
			np2 += two;
			for (u32 j = 0; j < 2; j++)
			{
				s64 x = mul_sr(s[j], r, two);
				x = d < 0 ? ~x : x;
				s32 sh = (s32)((p->tk[j] >> (t * 4) & 15) + e) - 30;
				q->tc[t][i][j] = gx_tc_wrap(sh >= 0 ? (u64)(x >> sh) : (u64)x << -sh);
			}
		}
	}
	return np2;
}
