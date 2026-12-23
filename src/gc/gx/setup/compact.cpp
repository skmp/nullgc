//the arm's side of compact prims (compact.h) : the vertices , the box and what culls
#include "compact.h"
#include "gc/gx/xf/xf_fp.h"

static INLINE u32 bits(f32 v)
{
	u32 b;
	memcpy(&b, &v, 4);
	return b;
}

void suc_draw_get(const gx_rs* rs, const gx_tri* t, u32 n, suc_draw* d)
{
	d->ncol = rs->ncol, d->ntex = rs->ntex, d->flags = 0;
	d->ofs_x = rs->ofs_x, d->ofs_y = rs->ofs_y;
	for (u32 i = 0; i < n * 3; i++)
		for (u32 k = 0; k < rs->ntex; k++)
			if (bits(t[i / 3].v[i % 3].tex[k][2]) != 0x3F800000)
				d->flags |= SUC_QO;
}

//the low n bits , signed
static INLINE s64 sx(u64 v, u32 n)
{
	return (s64)(v << (64 - n)) >> (64 - n);
}

static INLINE u32 qint(f32 v, s32 m)
{
	return v >= (f32)m ? (u32)m : v > 0 ? (u32)(s32)v
	                                    : 0;
}

//an f32 the unit takes : 0 for what setup.cpp's fdec says is 0
static INLINE u32 fcan(f32 v)
{
	u32 b = bits(v), x = b >> 23 & 0xFF;
	return !x || (x == 255 && b << 9) ? 0 : b;
}

//s or t (texels / n) : setup.cpp's tc_fix and tc_st up to the triangle's K
static INLINE u32 tcoord(f32 v, u32 n)
{
	u32 b = fcan(v);
	s32 k = (s32)(b >> 23 & 0xFF) - 130;
	if (!b || k < -24 || k >= 36)
		return 0;
	s64 a = (b & 0x7FFFFF) | 0x800000;
	a = b >> 31 ? ~a : a;
	a = sx(k < 0 ? (u64)(a >> -k) : (u64)a << k, 36);
	a = sx((u64)a * n, 38);
	u64 m = (u64)(a ^ a >> 63) >> 30;
	u32 g = m ? 64 - (u32)__builtin_clzll(m) : 0;
	g = g > 7 ? 7 : g;
	return ((u32)(a >> (g > 1 ? 4 + g : 5)) & 0x7FFFFFF) | g << 28;
}

void suc_vtx(const gx_rs* rs, const suc_draw* d, const gx_svtx* v, u32* w)
{
	u32 n = 4;
	f32 iw = xf_rcp(v->w);
	w[0] = ((u32)v->x & 0xFFFF) | (u32)v->y << 16;
	w[1] = qint(v->z, 0xFFFFFF) << 1;
	w[2] = 0;
	w[3] = fcan(iw);
	for (u32 c = 0; c < d->ncol; c++)
	{
		u32 q = 0;
		for (u32 j = 0; j < 4; j++)
			q |= qint(v->clr[c][j], 255) << (j * 8);
		w[c ? 4 : 2] = q;
		if (c)
			w[5] = 0, n = 6;
	}
	for (u32 i = 0; i < d->ntex; i++)
		for (u32 j = 0; j < 2; j++)
			w[n++] = tcoord(v->tex[i][j], rs->tcs[i][j]);
	if (d->flags & SUC_QO)
	{
		for (u32 i = 0; i < d->ntex; i++)
			w[n++] = bits(v->tex[i][2]) == 0x3F800000 ? w[3] : fcan(xf_mul(iw, v->tex[i][2]));
		if (n & 1)
			w[n] = 0;
	}
}

static INLINE s32 fdiv12(s32 v)
{
	return (s32)((u32)(v + 12 * 1024) / 12) - 1024;
}

bool suc_box(const gx_rs* rs, const gx_tri* t, suc_prim* p)
{
	const gx_svtx* v = t->v;
	s32 x[3] = { v[0].x, v[1].x, v[2].x }, y[3] = { v[0].y, v[1].y, v[2].y };
	if (!((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) || gx_su_lost(rs, x, y))
		return false;
	s32 l[2], h[2];
	for (u32 a = 0; a < 2; a++)
	{
		const s32* c = a ? y : x;
		l[a] = c[0] < c[1] ? c[0] : c[1], l[a] = c[2] < l[a] ? c[2] : l[a];
		h[a] = c[0] > c[1] ? c[0] : c[1], h[a] = c[2] > h[a] ? c[2] : h[a];
		l[a] = fdiv12(l[a] + 5) - (a ? rs->ofs_y : rs->ofs_x) - rs->aa;
		h[a] = fdiv12(h[a] - 6) - (a ? rs->ofs_y : rs->ofs_x) + rs->aa;
	}
	l[0] = l[0] > rs->sc_x0 ? l[0] : rs->sc_x0;
	l[1] = l[1] > rs->sc_y0 ? l[1] : rs->sc_y0;
	h[0] = h[0] < rs->sc_x1 ? h[0] : rs->sc_x1;
	h[1] = h[1] < rs->sc_y1 ? h[1] : rs->sc_y1;
	if (l[0] > h[0] || l[1] > h[1])
		return false;
	p->x0 = (u32)l[0], p->y0 = (u32)l[1], p->x1 = (u32)h[0], p->y1 = (u32)h[1];
	return true;
}
