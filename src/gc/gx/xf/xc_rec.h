#pragma once
//records of 8 triangles (COMMANDS.md 5.4.2) and the boxes of 4 or 8 of their triangles at once , for xc_one.h's one pass . what isn't
//drawn is in them too : what is drawn is in the references . the tests before it : xt_testb (xk.b : the tiles as bytes)
//  x1_srec  strips' , x1_lrec  all others' (3 places in the window a triangle)
//  x1_gbin  their references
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
	u8 c[4], r[4];
};
#define G4(r) (r) << GV_REF_AT_SH, (r) << GV_REF_AT_SH | 4
static const u32 x1_g4[16] = { G4(0), G4(1), G4(2), G4(3), G4(4), G4(5), G4(6), G4(7) };//the low bits : the first place's
#define G8(r) (r) << GV_REF_AT_SH
static const u32 x1_g8[8] = { G8(0), G8(1), G8(2), G8(3), G8(4), G8(5), G8(6), G8(7) };
#define GL(r) (r) << (GV_REF_AT_SH + 1) | GV_REF_LIST
//(lists' : 32 bytes a record)
static const u32 x1_g8l[(XC_TRI + 7) / 8] = { GL(0), GL(1), GL(2), GL(3), GL(4), GL(5), GL(6), GL(7), GL(8), GL(9) };
//o : the first record's word , rb : a group's record and place in it : x1_g4 (strips , G 4) , x1_g8 (strips) , x1_g8l (lists)
template<u32 G>
static __attribute__((noinline)) u32 x1_gbin(u32 o, const u32* rb)
{
	alignas(16) static x1_gb gb[XC_TRI / 4 + 4];
	const u32 nt = xk.n;
	//(a last half group)
	xk.k[(nt + 3) / 4] = 0;
	{
		static const u8 bt[8] = { 1, 2, 4, 8, G == 4 ? 1 : 16, G == 4 ? 2 : 32, G == 4 ? 4 : 64, G == 4 ? 8 : 128 };
		static const u8 ixx[8] = { 0, 0, 0, 0, G == 4, G == 4, G == 4, G == 4 }, ixy[8] = { G == 4 ? 2 : 1, G == 4 ? 2 : 1, G == 4 ? 2 : 1, G == 4 ? 2 : 1, G == 4 ? 3 : 1, G == 4 ? 3 : 1, G == 4 ? 3 : 1, G == 4 ? 3 : 1 };
		const uint8x8_t bits = vld1_u8(bt), tx = vld1_u8(ixx), ty = vld1_u8(ixy), one = vdup_n_u8(1), two = vdup_n_u8(2), three = vdup_n_u8(3);
		const u8* bp = (const u8*)xk.b;
		const u8* k = (const u8*)xk.k;
		x1_gb* g = gb;
		for (u32 i = 0; i < nt; i += 8, bp += 32, k += 8)
		{
			//x0 x1 y0 y1 ; one that isn't drawn : 255 , 0
			uint8x8x4_t b = vld4_u8(bp);
			const uint8x8_t m = vtst_u8(vld1_u8(k), one);
			b.val[0] = vorn_u8(b.val[0], m);
			b.val[1] = vand_u8(b.val[1], m);
			b.val[2] = vorn_u8(b.val[2], m);
			b.val[3] = vand_u8(b.val[3], m);
			uint8x8_t lo = vpmin_u8(b.val[0], b.val[2]), hi = vpmax_u8(b.val[1], b.val[3]);
			lo = vpmin_u8(lo, lo);
			hi = vpmax_u8(hi, hi);
			if (G == 8)
			{
				lo = vpmin_u8(lo, lo);
				hi = vpmax_u8(hi, hi);
			}
			const uint8x8_t wh = vsub_u8(hi, lo), lx = vtbl1_u8(lo, tx), ly = vtbl1_u8(lo, ty), bm = vand_u8(bits, m);
			//from its first column , row on : those that start at n or before and don't end before n
			const uint8x8_t xa = vsub_u8(b.val[0], lx), xb = vsub_u8(b.val[1], lx), ya = vsub_u8(b.val[2], ly), yb = vsub_u8(b.val[3], ly);
			const uint8x8_t zero = vdup_n_u8(0);
			const uint8x8_t c0 = vand_u8(vceq_u8(xa, zero), bm), c1 = vand_u8(vand_u8(vcge_u8(one, xa), vcge_u8(xb, one)), bm);
			const uint8x8_t c2 = vand_u8(vand_u8(vcge_u8(two, xa), vcge_u8(xb, two)), bm), c3 = vand_u8(vand_u8(vcge_u8(three, xa), vcge_u8(xb, three)), bm);
			const uint8x8_t r0 = vand_u8(vceq_u8(ya, zero), bm), r1 = vand_u8(vand_u8(vcge_u8(one, ya), vcge_u8(yb, one)), bm);
			const uint8x8_t r2 = vand_u8(vand_u8(vcge_u8(two, ya), vcge_u8(yb, two)), bm), r3 = vand_u8(vand_u8(vcge_u8(three, ya), vcge_u8(yb, three)), bm);
			const uint8x8_t c = vpadd_u8(vpadd_u8(c0, c1), vpadd_u8(c2, c3)), r = vpadd_u8(vpadd_u8(r0, r1), vpadd_u8(r2, r3));
			if (G == 8)
			{
				vst1_lane_u16((u16*)&g->x, vreinterpret_u16_u8(lo), 0);
				vst1_lane_u16((u16*)&g->w, vreinterpret_u16_u8(wh), 0);
				vst1_u8(g->c, vpadd_u8(c, r));
				g++;
			}
			else
			{
				const uint8x8x2_t cu = vuzp_u8(c, r);
				static const u8 pt[8] = { 0, 2, 8, 10, 1, 3, 9, 11 };
				const uint8x8x2_t lw = { { lo, wh } };
				const uint8x8_t p = vtbl2_u8(lw, vld1_u8(pt));
				vst1_lane_u32((u32*)&g[0].x, vreinterpret_u32_u8(p), 0);
				vst1_lane_u32((u32*)&g[1].x, vreinterpret_u32_u8(p), 1);
				vst1_u8(g[0].c, cu.val[0]);
				vst1_u8(g[1].c, cu.val[1]);
				g += 2;
			}
		}
	}
	gx_csink* const s = xs;
	const u8* bp = (const u8*)xk.b;
	const u8* k = (const u8*)xk.k;
	u32 nr = 0;
	o = o / 4 << GV_REF_AT_SH;
	for (u32 i = 0, n = (nt + G - 1) / G; i < n; i++)
	{
		const x1_gb* g = &gb[i];
		u32 c, bx;
		memcpy(&c, g->c, 4);
		if (!c)
			continue;
		memcpy(&bx, g, 4);
		const u32 x = o + (rb[i] & ~15u), sh = rb[i] & 15;
		u32 t = (bx & 255) + (bx >> 8 & 255) * GX_TILES_X;
		if (bx < 0x10000)
		{
			gx_cs_ref(s, t, x | (c & g->r[0]) << sh);
			nr++;
			continue;
		}
		const u32 w = bx >> 16 & 255, h = bx >> 24;
		if (__builtin_expect(w > 3 || h > 3, 0))
		{
			//far apart : each alone
			for (u32 j = i * G; j < (i + 1) * G && j < nt; j++)
				if (k[j] & 1)
				{
					const u8* q = bp + j * 4;
					nr += x1_far(s, q[0] + q[2] * GX_TILES_X, (u32)(q[1] - q[0]) | (u32)(q[3] - q[2]) << 16, x | 1u << (sh + j % G));
				}
			continue;
		}
		for (u32 y = 0; y <= h; y++, t += GX_TILES_X)
		{
			const u32 r = g->r[y];
			for (u32 a = 0; a <= w; a++)
			{
				const u32 m = g->c[a] & r;
				if (m)
				{
					gx_cs_ref(s, t + a, x | m << sh);
					nr++;
				}
			}
		}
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

typedef u32 xc1g_fn(u32 o, const u32* rb);
static xc1g_fn* const xt_gbin[] = { x1_gbin<4>, x1_gbin<8> };

//the most references there can be : a triangle's tiles
static __attribute__((noinline)) u32 x1_grefs()
{
	const u8 *q = (const u8*)xk.b, *k = (const u8*)xk.k;
	u32 r = 0;
	for (u32 i = 0; i < xk.n; i++, q += 4)
		r += k[i] & 1 ? (u32)(q[1] - q[0] + 1) * (u32)(q[3] - q[2] + 1) : 0;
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
		XC_MARK(x1_gbin<G>);
		*nr = x1_gbin<G>(o, T == XT_JOIN ? x1_g4 : x1_g8);
		return n * GV_REC_STRIP_WORDS;
	}
	const u32 a = xw.at[0], n = T == XT_FAN ? x1_lrec<T>(p, a, ix, (xw.at[v] - a) / vs, (xw.at[v + 1] - a) / vs) : x1_lrec<T>(p, base, ix, 0, 0);
	XC_MARK(x1_gbin<8>);
	*nr = x1_gbin<8>(o, x1_g8l);
	return n * GV_REC_LIST_WORDS;
}
