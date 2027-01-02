#pragma once
//records of 8 triangles (COMMANDS.md 5.4.2) and the boxes of 4 or 8 of their triangles at once , for xc_one.h's one pass . what isn't
//drawn is in them too : what is drawn is in the references
//  x1_srec  strips' , x1_lrec  all others' (3 places in the window a triangle)
//  x1_tb    the tests and the boxes , x1_boxes  the boxes after xc_test's (fans , the scissor limit) , x1_refs  the references
//a list record costs what two prims do , one triangle alone stays a prim
#include "gc/gx/setup/compact.h"

static u64 x1_fl;//the odd ones of the window (XT_JOIN)

//lists : 8 triangles in a row of the window , 3 places in it each , base : place 0 , ix : XT_TRIS , XT_QUADS (0 1 2 , 0 2 3) ; XT_FAN :
//place 0 , a (the first one's alone) and b on
template<u32 T>
static INLINE u32 x1_lrec(u32* p, u32 base, const u8* ix, u32 a, u32 b)
{
	const u32 n = (xk.n + GV_REC_TRIS - 1) / GV_REC_TRIS, st = xs->st | GV_REC_LIST;
	alignas(8) static const u8 q[3][8] = { { 0, 1, 2, 0, 2, 3, 4, 5 }, { 6, 4, 6, 7, 8, 9, 10, 8 }, { 10, 11, 12, 13, 14, 12, 14, 15 } }, up[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
	uint8x8x3_t f = { { vdup_n_u8(0), vadd_u8(vld1_u8(up), vdup_n_u8((u8)(b - 1))), vadd_u8(vld1_u8(up), vdup_n_u8((u8)b)) } };
	const uint8x8_t f1 = f.val[1];
	f.val[1] = vset_lane_u8((u8)a, f1, 0);
	for (u32 i = 0; i < n; i++, p += GV_REC_LIST_WORDS)
	{
		p[0] = base;
		p[1] = st;
		u8* const o = (u8*)(p + 2);
		if (T == XT_TRIS)
		{
			vst1_u8(o, vld1_u8(ix));
			vst1q_u8(o + 8, vld1q_u8(ix + 8));
			ix += 24;
		}
		else if (T == XT_QUADS)
		{
			const uint8x8x2_t t = { { vld1_u8(ix), vld1_u8(ix + 8) } };
			for (u32 k = 0; k < 3; k++)
				vst1_u8(o + k * 8, vtbl2_u8(t, vld1_u8(q[k])));
			ix += 16;
		}
		else
		{
			vst3_u8(o, f);
			f.val[1] = vadd_u8(i ? f.val[1] : f1, vdup_n_u8(8));
			f.val[2] = vadd_u8(f.val[2], vdup_n_u8(8));
		}
	}
	return n;
}

//triangle x (a reference of its bit alone) in tile l's list
static __attribute__((noinline)) u32 x1_sref_new(gx_csink* s, gx_tlist* l, u32 x)
{
	//(an empty list is at an end too)
	if (l->p != l->w && (l->p[-1] ^ x) < (1u << GV_REF_AT_SH))
	{
		l->p[-1] |= x;
		return 0;
	}
	s->chunk(s, l);
	*l->p++ = x;
	return 1;
}
static INLINE u32 x1_sref(gx_csink* s, gx_tlist* l, u32 x)
{
	u32* p = l->p;
	if (__builtin_expect(p == l->e, 0))
		return x1_sref_new(s, l, x);
	if ((p[-1] ^ x) < (1u << GV_REF_AT_SH))
	{
		p[-1] |= x;
		return 0;
	}
	*p = x;
	l->p = p + 1;
	return 1;
}
//a triangle's tiles , each one's last reference looked at
static INLINE u32 x1_far(gx_csink* s, u32 t, u32 d, u32 x)
{
	u32 nr = 0;
	for (u32 y = 0; y <= d >> 16; y++, t += GX_TILES_X)
		for (u32 a = 0; a <= (d & 0xFFFF); a++)
			nr += x1_sref(s, &s->tl[t + a], x);
	return nr;
}
//G places in a row at once (4 or 8 , a record's or a part of one's) : the box around their tiles , for each column and each row of it
//which of them are there , so a tile's bits are an and of the two and no reference is looked at again
struct x1_gb
{
	u8 x, y, w, h;//(w , h : less one)
	u8 c[4], r[4];//(a strips' record has two of 4 : the second one's from bit 4 on)
};
alignas(16) static x1_gb x1_g[XC_TRI / 4 + 4];
alignas(16) static u8 x1_tl[XC_TRI / 8 + 2][4][8];//each triangle's tiles , 8 of x0 , y0 , x1 , y1 . not drawn : x0 is 255
//the tests of a window's triangles and their groups' boxes in one loop , 8 at a time , x and y apart : what xc_test finds , but a triangle
//for the clipper is only noticed (nc : the caller asks xc_test then) . a : the first vertices' x | y << 16 , the second ones' st words
//further , the third ones' 2 st ; c : their codes . nt places , nr triangles
//J : strips in a row (xw.tr , groups of 4) , C : xc_test's , K : there are codes that aren't 0
#define X1_LIST 10//odd : none of them is
//its constants , when the first window after a state change wants them
static __attribute__((noinline)) void x1_tbk()
{
	for (u32 i = 0; i < 2; i++)
	{
		//(records : aa is 0)
		const s16 of = (s16)((xg.lo_b[i] - 22) * 12), v[4] = { (s16)(5 - of), (s16)(-6 - of), xg.lo[i], xg.hi[i] };
		for (u32 k = 0; k < 4; k++)
			vst1q_s16(xg.r[k][i], vdupq_n_s16(v[k]));
	}
	xg.rk = true;
}
template<bool J, u32 C, bool K>
XC_FN x1_tb(const u32* a, const u32* c, u32 st, u32 nt, u32 nr, u32 odd)
{
	static const u16 alt[X1_LIST + 8] = { 0, 0xFFFF, 0, 0xFFFF, 0, 0xFFFF, 0, 0xFFFF, 0 };
	static const u8 full[16] = { 255, 255, 255, 255, 255, 255, 255, 255 };
	alignas(16) static const u8 bt[16] = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };
	alignas(8) static const u8 ix[8] = { 0, 0, 0, 0, J, J, J, J }, iy[8] = { 1 + J, 1 + J, 1 + J, 1 + J, 1 + 2 * J, 1 + 2 * J, 1 + 2 * J, 1 + 2 * J }, pt[8] = { 0, 2, 8, 10, 1, 3, 9, 11 };
	const uint16x8_t flip = vld1q_u16(alt + odd);
	const uint8x16_t bits = vld1q_u8(bt);
	const int16x4_t d12 = vdup_n_s16(2731);
	const u32* jp = xw.tr + XC_FIRST;
	const u8* ep = xw.te + XC_FIRST;
	u8* tl = x1_tl[0][0];
	x1_gb* g = x1_g;
	uint8x8_t nok = vdup_n_u8(0), nrj = nok, ncl = nok, nd = nok;
	//(nothing past the last one)
	if (J)
		vst1_u8(xw.te + XC_FIRST + nt, vdup_n_u8(0));
	for (s32 n = (s32)nt; n > 0; n -= 8)
	{
		const int16x8x2_t p0 = vld2q_s16((const s16*)a), p1 = vld2q_s16((const s16*)(a + st)), p2 = vld2q_s16((const s16*)(a + 2 * st));
		a += 8;
		uint8x8_t tr;
		uint16x8_t fl = flip;
		if (J)
		{
			tr = vld1_u8(ep);
			ep += 8;
			if (C)
				fl = vreinterpretq_u16_s16(vshrq_n_s16(vreinterpretq_s16_u16(vld2q_u16((const u16*)jp).val[1]), 15));
			jp += 8;
		}
		else
			tr = vld1_u8(full + (n < 8 ? 8 - n : 0));
		//twice the area
		const int16x8_t x1 = vsubq_s16(p1.val[0], p0.val[0]), y1 = vsubq_s16(p1.val[1], p0.val[1]), x2 = vsubq_s16(p2.val[0], p0.val[0]), y2 = vsubq_s16(p2.val[1], p0.val[1]);
		const vs4 al = vmlsl_s16(vmull_s16(vget_low_s16(x1), vget_low_s16(y2)), vget_low_s16(y1), vget_low_s16(x2));
		const vs4 ah = vmlsl_s16(vmull_s16(vget_high_s16(x1), vget_high_s16(y2)), vget_high_s16(y1), vget_high_s16(x2));
		uint16x8_t ok;
		if (!C)
			ok = vcombine_u16(vmovn_u32(vtstq_s32(al, al)), vmovn_u32(vtstq_s32(ah, ah)));
		else
		{
			const vs4 z = vdupq_n_s32(0);
			const uint16x8_t p = vcombine_u16(vmovn_u32(vcgtq_s32(al, z)), vmovn_u32(vcgtq_s32(ah, z)));
			const uint16x8_t m = vcombine_u16(vmovn_u32(vcltq_s32(al, z)), vmovn_u32(vcltq_s32(ah, z)));
			ok = C == 1 ? vbslq_u16(fl, m, p) : vbslq_u16(fl, p, m);
		}
		if (K)
		{
			const uint16x8_t c0 = vld2q_u16((const u16*)c).val[0], c1 = vld2q_u16((const u16*)(c + st)).val[0], c2 = vld2q_u16((const u16*)(c + 2 * st)).val[0];
			c += 8;
			const uint16x8_t rj = vtstq_u16(vandq_u16(vandq_u16(c0, c1), c2), vdupq_n_u16(XC_RJ));
			const uint16x8_t cl = vbicq_u16(vtstq_u16(vorrq_u16(vorrq_u16(c0, c1), c2), vdupq_n_u16((u16)xg.oc)), rj);
			const uint16x8_t dr = vandq_u16(rj, vdupq_n_u16((u16)xg.rj));
			ncl = vorr_u8(ncl, vand_u8(vmovn_u16(cl), tr));
			nrj = vsub_u8(nrj, vand_u8(vmovn_u16(dr), tr));
			ok = vbicq_u16(ok, dr);
		}
		const uint8x8_t o = vand_u8(vmovn_u16(ok), tr);
		nok = vsub_u8(nok, o);
		//the box as xc_test's , a 12th at once : * 2731 / 32768 is exact to 8190 (682 pixels) , what is more or under 0 the scissor has
#define X1_B(f, g, p, k) g(vqdmulhq_lane_s16(vaddq_s16(f(f(p0.val[p], p1.val[p]), p2.val[p]), vld1q_s16(xg.r[k][p])), d12, 0), vld1q_s16(xg.r[k + 2][p]))
		const int16x8_t lx = X1_B(vminq_s16, vmaxq_s16, 0, 0), ly = X1_B(vminq_s16, vmaxq_s16, 1, 0);
		const int16x8_t hx = X1_B(vmaxq_s16, vminq_s16, 0, 1), hy = X1_B(vmaxq_s16, vminq_s16, 1, 1);
#undef X1_B
		const uint16x8_t em = vorrq_u16(vcgtq_s16(lx, hx), vcgtq_s16(ly, hy));
		const uint8x8_t m = vbic_u8(o, vmovn_u16(em));
		nd = vsub_u8(nd, m);
		const uint8x16_t mm = vcombine_u8(m, m);
		//x then y
		const uint8x16_t t0 = vornq_u8(vreinterpretq_u8_s8(vcombine_s8(vshrn_n_s16(lx, 5), vshrn_n_s16(ly, 5))), mm);
		const uint8x16_t t1 = vandq_u8(vreinterpretq_u8_s8(vcombine_s8(vshrn_n_s16(hx, 5), vshrn_n_s16(hy, 5))), mm);
		vst1q_u8(tl, t0);
		vst1q_u8(tl + 16, t1);
		tl += 32;
		uint8x8_t lo = vpmin_u8(vget_low_u8(t0), vget_high_u8(t0)), hi = vpmax_u8(vget_low_u8(t1), vget_high_u8(t1));
		lo = vpmin_u8(lo, lo);
		hi = vpmax_u8(hi, hi);
		if (!J)
		{
			lo = vpmin_u8(lo, lo);
			hi = vpmax_u8(hi, hi);
		}
		//from the group's first column and row on : those that start at n or before and don't end before n
		const uint8x16_t l = vcombine_u8(vtbl1_u8(lo, vld1_u8(ix)), vtbl1_u8(lo, vld1_u8(iy)));
		const uint8x16_t s = vsubq_u8(t0, l), e = vsubq_u8(t1, l), bm = vandq_u8(bits, mm);
#define X1_C(i) vandq_u8(vandq_u8(vcgeq_u8(vdupq_n_u8(i), s), vcgeq_u8(e, vdupq_n_u8(i))), bm)
		const uint8x16_t n0 = vandq_u8(vceqq_u8(s, vdupq_n_u8(0)), bm), n1 = X1_C(1), n2 = X1_C(2), n3 = X1_C(3);
#undef X1_C
		const uint8x8_t cs = vpadd_u8(vpadd_u8(vget_low_u8(n0), vget_low_u8(n1)), vpadd_u8(vget_low_u8(n2), vget_low_u8(n3)));
		const uint8x8_t rs = vpadd_u8(vpadd_u8(vget_high_u8(n0), vget_high_u8(n1)), vpadd_u8(vget_high_u8(n2), vget_high_u8(n3)));
		const uint8x8_t wh = vsub_u8(hi, lo);
		if (J)
		{
			const uint8x8x2_t lw = { { lo, wh } }, q = vuzp_u8(cs, rs);
			const uint8x8_t p = vtbl2_u8(lw, vld1_u8(pt));
			vst1_lane_u32((u32*)&g[0].x, vreinterpret_u32_u8(p), 0);
			vst1_lane_u32((u32*)&g[1].x, vreinterpret_u32_u8(p), 1);
			vst1_u8(g[0].c, q.val[0]);
			vst1_u8(g[1].c, q.val[1]);
			g += 2;
		}
		else
		{
			vst1_lane_u16((u16*)&g->x, vreinterpret_u16_u8(lo), 0);
			vst1_lane_u16((u16*)&g->w, vreinterpret_u16_u8(wh), 0);
			vst1_u8(g->c, vpadd_u8(cs, rs));
			g++;
		}
	}
	//rejected , not culled ; drawn , for the clipper
	alignas(8) u16 s[4];
	vst1_u16(s, vpadd_u16(vpadd_u16(vpaddl_u8(nrj), vpaddl_u8(nok)), vpadd_u16(vpaddl_u8(nd), vpaddl_u8(ncl))));
	xk.n = nt;
	xk.rej = s[0];
	xk.cull = nr - s[0] - s[1];
	xk.nd = s[2];
	xk.nc = s[3];
}
typedef void x1_tb_fn(const u32* a, const u32* c, u32 st, u32 nt, u32 nr, u32 odd);
#define XT_B(J, C) { x1_tb<J, C, false>, x1_tb<J, C, true> }
static x1_tb_fn* const xt_tb[2][3][2] = { { XT_B(false, 0), XT_B(false, 1), XT_B(false, 2) }, { XT_B(true, 0), XT_B(true, 1), XT_B(true, 2) } };
//lists for it : v of the n triangles' vertices , the first ones' , second ones' , third ones'
#define X1_GST (XC_TRI + 6)
alignas(16) static u32 x1_gx[3][X1_GST], x1_gc[3][X1_GST];
template<u32 T>
static __attribute__((noinline)) void x1_gather(const u32* v, u32* o, const u8* ix, u32 n)
{
	for (u32 i = 0; i < n; i += 2, o += 2)
	{
		const u32 a = v[ix[0]], b = v[ix[1]], c = v[ix[2]], d = v[ix[3]];
		o[0] = a;
		o[X1_GST] = b;
		o[X1_GST * 2] = c;
		if (T == XT_TRIS)
		{
			const u32 e = v[ix[4]], f = v[ix[5]];
			o[1] = d;
			o[X1_GST + 1] = e;
			o[X1_GST * 2 + 1] = f;
			ix += 6;
		}
		else
		{
			//0 1 2 , 0 2 3
			o[1] = a;
			o[X1_GST + 1] = c;
			o[X1_GST * 2 + 1] = d;
			ix += 4;
		}
	}
}
//the same boxes from what xc_test left (fans , the scissor limit)
template<u32 G>
static __attribute__((noinline)) void x1_boxes()
{
	const u8* k = (const u8*)xk.k;
	for (u32 i = 0; i < xk.n; i += G)
	{
		x1_gb* g = &x1_g[i / G];
		u32 x0 = 255, y0 = 255, x1 = 0, y1 = 0;
		memset(g, 0, sizeof(*g));
		for (u32 p = 0; p < 2; p++)
			for (u32 j = i; j < i + G && j < xk.n; j++)
			{
				u8* q = &x1_tl[j / 8][0][j & 7];
				if (!p)
				{
					q[0] = 255;
					if (!(k[j] & 1))
						continue;
					q[0] = (u8)(xk.t[j] % GX_TILES_X);
					q[8] = (u8)(xk.t[j] / GX_TILES_X);
					q[16] = (u8)(q[0] + (xk.d[j] & 255));
					q[24] = (u8)(q[8] + (xk.d[j] >> 16));
					x0 = q[0] < x0 ? q[0] : x0;
					y0 = q[8] < y0 ? q[8] : y0;
					x1 = q[16] > x1 ? q[16] : x1;
					y1 = q[24] > y1 ? q[24] : y1;
					continue;
				}
				for (u32 a = 0; a < 4 && q[0] != 255; a++)
				{
					g->c[a] |= (u8)((a + x0 >= q[0] && a + x0 <= q[16]) << (j & 7));
					g->r[a] |= (u8)((a + y0 >= q[8] && a + y0 <= q[24]) << (j & 7));
				}
			}
		if (x0 == 255)
			continue;
		g->x = (u8)x0;
		g->y = (u8)y0;
		g->w = (u8)(x1 - x0);
		g->h = (u8)(y1 - y0);
	}
}
//each triangle of group i whose tiles are far apart alone , x : its record's reference
template<u32 G>
static __attribute__((noinline)) u32 x1_apart(u32 i, u32 x)
{
	u32 nr = 0;
	for (u32 j = i * G; j < (i + 1) * G && j < xk.n; j++)
	{
		const u8* q = &x1_tl[j / 8][0][j & 7];
		if (q[0] != 255)
			nr += x1_far(xs, q[0] + q[8] * GX_TILES_X, (u32)(q[16] - q[0]) | (u32)(q[24] - q[8]) << 16, x | 1u << (j & 7));
	}
	return nr;
}
//the references of the groups' triangles . o : the first record's word
//G 4 : strips in a row , two groups a record , 8 : a record each , L : lists' , 32 bytes each
template<u32 G, bool L>
static __attribute__((noinline)) u32 x1_refs(u32 o)
{
	gx_tlist* const tl = xs->tl;
	u32 nr = 0, x = o / 4 << GV_REF_AT_SH | (L ? GV_REF_LIST : 0), st = G == 4 ? 0 : (L ? 2 : 1) << GV_REF_AT_SH;
	const x1_gb *g = x1_g, *const ge = g + (xk.n + G - 1) / G;
	for (; g < ge; g++)
	{
		u32 c, r, bx;
		memcpy(&c, g->c, 4);
		if (c)
		{
			memcpy(&bx, g, 4);
			memcpy(&r, g->r, 4);
			if (__builtin_expect((bx & 0xFCFC0000) != 0, 0))
			{
				nr += x1_apart<G>((u32)(g - x1_g), x);
				r = 0;
			}
			//(the box ends where there is nothing any more)
			for (gx_tlist* l = tl + (bx & 255) + (bx >> 8 & 255) * GX_TILES_X; r; r >>= 8, l += GX_TILES_X)
			{
				gx_tlist* t = l;
				u32 cs = c;
				do
				{
					const u32 m = cs & r & 255;
					u32* q = t->p;
					if (__builtin_expect(q == t->e, 0))
					{
						if (!m)
							continue;
						xs->chunk(xs, t);
						q = t->p;
					}
					//(no branch on m : its word is the next one's then)
					*q = x | m;
					if (m)
					{
						q++;
						nr++;
					}
					t->p = q;
				}
				while (t++, cs >>= 8);
			}
		}
		x += st;
		if (G == 4)
			st ^= 1 << GV_REF_AT_SH;
	}
	return nr;
}
//the records to p , how many . a , b : the first one's places , at : the second one's
static INLINE u32 x1_srec(u32* p, u32 a, u32 b, u32 at, u64 fl)
{
	const u32 n = (xk.n + GV_REC_TRIS - 1) / GV_REC_TRIS, st = xs->st | GV_REC_STRIP;
	for (u32 i = 0; i < n; i++, p += 4)
	{
		p[0] = (u32)fl & ((1u << GV_REC_TRIS) - 1);
		p[1] = st;
		p[2] = a | b << 21;
		p[3] = b >> 11;
		fl >>= GV_REC_TRIS;
		a = at;
		b = at + xe.vw;
		at += GV_REC_TRIS * (xe.vw / 2);
	}
	return n;
}
//a fan goes on in the next window , m new vertices : its first vertex and the last window's last one have to be whole vertices away from
//these (a few words of nothing) and near . false : they can't
static __attribute__((noinline)) bool x1_fan(u32 v, u32 m)
{
	const u32 vs = xe.vw / 2, at = xs->at / 2, a = xw.at[0], r = (at - a) % vs, pad = r ? vs - r : 0;
	if ((at + pad - a) / vs + m > 256 || (v < XC_FIRST && (xw.at[v] < a || (xw.at[v] - a) % vs)))
		return false;
	if (pad)
	{
		//(x1_open's room has 4 vertices more than such a window)
		memset(xs->w, 0, pad * 8);
		xs->put(xs, pad * 2, 0, 0);
	}
	return true;
}

//the most references there can be : a triangle's tiles
static __attribute__((noinline)) u32 x1_grefs()
{
	u32 r = 0;
	for (u32 i = 0; i < xk.n; i++)
	{
		const u8* q = &x1_tl[i / 8][0][i & 7];
		r += q[0] != 255 ? (u32)(q[16] - q[0] + 1) * (u32)(q[24] - q[8] + 1) : 0;
	}
	return r;
}

//the window's records to p (word o of the arena) and their references (*nr) , how many words . base , v , odd , ix : x1_prims'
template<u32 T>
static INLINE u32 x1_recs(u32* p, u32 o, u32 base, u32 v, u32 odd, const u8* ix, u32* nr)
{
	const u32 vs = xe.vw / 2;
	if (T == XT_STRIP || T == XT_JOIN)
	{
		//(joined ones are 4 vertices mostly)
		const u32 G = T == XT_JOIN ? 4 : 8;
		const u32 n = T == XT_JOIN ? x1_srec(p, base, base + 2 * vs, base + GV_REC_TRIS * vs, x1_fl) : x1_srec(p, xw.at[v], xw.at[v + 2], base + GV_REC_TRIS * vs, odd ? 0x5555555555555555ull : 0xAAAAAAAAAAAAAAAAull);
		*nr = x1_refs<G, false>(o);
		return n * GV_REC_STRIP_WORDS;
	}
	const u32 a = xw.at[0], n = T == XT_FAN ? x1_lrec<T>(p, a, ix, (xw.at[v] - a) / vs, (xw.at[v + 1] - a) / vs) : x1_lrec<T>(p, base, ix, 0, 0);
	*nr = x1_refs<8, true>(o);
	return n * GV_REC_LIST_WORDS;
}
