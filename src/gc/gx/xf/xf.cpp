//transform unit (module xf/) : position/normal transform , projection , lighting , texgen , post transform
//register layouts from the public xf register descriptions (yagcd) , the lighting/texgen model as the gx
//api documents it (channel ctrl , attenuation , diffuse fn , texgen kinds) . our own choices are marked
//math : the hw's two truncating float units , as measured on a wii (docs/hw/GX_RASTER.md) : 24 bits for positions ,
//projection , viewport , clipper and texgens (xf_fp.h) , 12 bits for normals and lighting (xf_lu.h) . same bits on every
//host
#ifndef XF_FAST_TU
#define XF_FAST_TU 0//xf_fast.cpp includes this file w/ 1
#endif
#include "xf.h"
#include "xf_int.h"
#include "xf_fp.h"
#include "xf_lu.h"
#include "gc/gx/backend.h"
#include "gc/gx/prof/prf.h"
#include "gc/gx/meas/gx_rec.h"
#include "gc/gx/gx_cp.h"
#include <stdlib.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define XF_MAX_VTX 65536

xf_state xf_st;
static xf_vert* xbuf;
static u32 xn;//vertices of the draw in it

//channel ctrl (XF_COLOR_CTRL0/XF_ALPHA_CTRL0 + chan)
#define CC_MATSRC 0x1//material from the vertex color (else the material reg)
#define CC_LIGHT 0x2//lighting on
#define CC_AMBSRC 0x40//ambient from the vertex color (else the ambient reg)
#define CC_DIFF(c) (((c) >> 7) & 3)//diffuse fn : 0 none 1 sign 2 clamp 3 sign too
#define CC_ATTN 0x200//attenuation on
#define CC_SPOT 0x400//attenuation : 0 specular , 1 spot (distance + angle)
#define CC_LMASK(c) ((((c) >> 2) & 15) | (((c) >> 7) & 0xF0))//lights 0-3 (bits 2-5) , 4-7 (bits 11-14)

//texgen ctrl (XF_TEXGEN + coord)
#define TG_STQ 0x2//3 row matrix (else 2 rows , q = 1)
#define TG_ABC1 0x4//input (a b c 1) , else (a b 1 1)
#define TG_TYPE(t) (((t) >> 4) & 7)//0 regular 1 emboss 2 color0 3 color1
#define TG_ROW(t) (((t) >> 7) & 31)//source : 0 pos 1 nrm 2 colors 3 binormal 4 tangent 5-12 tex0-7
#define TG_EMB_SRC(t) (((t) >> 12) & 7)
#define TG_EMB_LIGHT(t) (((t) >> 15) & 7)
//post transform (XF_POST + coord)
#define PT_MTX(p) ((p) & 63)//rows of XF_POST_MTX
#define PT_NORM 0x100//normalize (s t q) first

#define CC_FMODE(c) (((c) >> 7) & 15)//what the factor depends on : CC_DIFF , ATTN , SPOT

//light , 16 words at XF_LIGHTS : 0-2 unused , 3 color rgba , 4-6 cos atten a0-a2 , 7-9 dist atten k0-k2 ,
//10-12 position , 13-15 direction (spot) / half angle (specular) , all in eye space . 12 bit floats here
struct xf_light
{
	f32 c[4];//256 c / 255 , so 255 is 256
	f32 a[3], k[3];
	f32 pos[3], dir[3];
};

//the per draw decode
static struct
{
	u32 vcd_lo;
	u32 vin;//attributes the vertices carry : bit 0 color 0 , 1 normal , 8 + i texcoord i
	u32 fill;//same bits , the ones missing that the xf reads (stale() fills them)
	u32 midx_a, midx_b;
	f32 proj[6];
	bool ortho;
	u32 cctl[2][2];//[chan][color , alpha]
	u8 amb[2][4], mat[2][4];
	u32 tg[8], post[8];
	bool dual;
	bool lit, emb;//a channel w/ lighting , an emboss texgen
	xf_light lt[8];
	u32 post_id;//bit i : texgen i's post matrix is the identity , not normalized
	bool a4;//the 4 vertex code does the attributes (xf_neon.h)
	u32 vclr;//bit c : channel c uses the vertex's color
	u32 q1;//bit i : q of texgen i is 1 everywhere
	u32 vcd_hi;
} d;
//written since they were decoded (xf_changed) : the light words , anything else decode() reads
static bool lt_new, xf_new;
static u32 d_gen;//decodes of it
#if XF_FAST_TU && defined(__ARM_NEON)
#define XF_XC 1//the kernels of xc.h
static void xc_mem(u32 addr, u32 n);
static void xc_reset();
#else
#define XF_XC 0
#endif

static INLINE f32 xmem(u32 a)
{
	return gx_xf_f32(a & (XF_MEM_SIZE - 1));
}

static void rgba(u32 v, u8* o)
{
	for (u32 i = 0; i < 4; i++)
		o[i] = (u8)(v >> (24 - i * 8));
}

//s t of a 2 row texgen (q = 1) go out as they are when there is one texgen , regular w/o the q row , and no color
//channel and no color or normal in the vertex (XF_INVTXSPEC bits 0-3 , XF_NUM_COLORS) , else they get multiplied by
//rcp(1) = 1 - 2^-24 like any other (fit on a wii , not held out) . the vertex's texcoord count , matrix indices and the
//dual tex post (w/ a q row of 1) don't matter . emboss doesn't
static u32 tc_rcp1()
{
	//rcp(1) is 1 there
	if (XF_FAST_TU)
		return 0;
	u32 tg = d.tg[0];
	bool plain = gx_xf_reg(XF_NUM_TEXGENS) == 1 && TG_TYPE(tg) == 0 && !(tg & TG_STQ) && !(gx_xf_reg(XF_INVTXSPEC) & 15) && gx_xf_reg(XF_NUM_COLORS) == 0;
	u32 m = 0, nt = xf_st.ntex, k = 0;
	for (u32 i = 0; i < nt; i++)
		k += TG_TYPE(d.tg[i]) == 1;
	//slots below nt - k show regular paths (an emboss slot's own too) , the last k the embosses (texgen())
	for (u32 i = 0; i < 8 && !plain; i++)
		m |= (u32)(i >= nt || (i < nt - k && TG_TYPE(d.tg[i]) <= 1)) << i;
	return m;
}

static void decode()
{
	u32 gm = gx_bp.bp[BP_GENMODE];
	xf_st.cull = (gm >> 14) & 3;
	xf_st.line_pt = gx_bp.bp[BP_LINE_PT];
	//texcoord offsets for lines/points , per coord in the s scale reg (bit 18 lines , 19 points)
	xf_st.tc_ofs = 0;
	for (u32 i = 0; i < 8; i++)
	{
		u32 s = gx_bp.bp[BP_TC_SCALE + i * 2];
		xf_st.tc_ofs |= ((s >> 18) & 1) << i | ((s >> 19) & 1) << (8 + i);
	}
	//the rest is the xf's and the vcd
	if (!xf_new && !lt_new && d.vcd_lo == gx_cpr.vcd[0] && d.vcd_hi == gx_cpr.vcd[1])
		return;
	xf_new = false;
	d_gen++;
	d.vcd_lo = gx_cpr.vcd[0];
	d.vcd_hi = gx_cpr.vcd[1];
	d.vin = (u32)(VCD_CLR0(d.vcd_lo) != 0) | (u32)(VCD_NRM(d.vcd_lo) != 0) << 1;
	for (u32 i = 0; i < 8; i++)
		d.vin |= (u32)(VCD_TEX(gx_cpr.vcd[1], i) != 0) << (8 + i);
	d.midx_a = gx_xf_reg(XF_MATIDX_A);
	d.midx_b = gx_xf_reg(XF_MATIDX_B);
	for (u32 i = 0; i < 6; i++)
	{
		d.proj[i] = gx_xf_f32(XF_PROJ + i);
		xf_st.vp[i] = gx_xf_f32(XF_VIEWPORT + i);
	}
	d.ortho = gx_xf_reg(XF_PROJ_TYPE) & 1;
	xf_st.ncol = gx_xf_reg(XF_NUM_COLORS) & 3;
	if (xf_st.ncol > 2)
		xf_st.ncol = 2;
	xf_st.ntex = gx_xf_reg(XF_NUM_TEXGENS) & 15;
	if (xf_st.ntex > 8)
		xf_st.ntex = 8;
	d.lit = d.emb = false;
	d.vclr = 0;
	for (u32 c = 0; c < 2; c++)
	{
		d.cctl[c][0] = gx_xf_reg(XF_COLOR_CTRL0 + c);
		d.cctl[c][1] = gx_xf_reg(XF_ALPHA_CTRL0 + c);
		rgba(gx_xf_reg(XF_AMBIENT0 + c), d.amb[c]);
		rgba(gx_xf_reg(XF_MATERIAL0 + c), d.mat[c]);
		if (c < xf_st.ncol && (d.cctl[c][0] | d.cctl[c][1]) & (CC_MATSRC | CC_AMBSRC))
			d.vclr |= 1u << c;
		d.lit = d.lit || (c < xf_st.ncol && (d.cctl[c][0] | d.cctl[c][1]) & CC_LIGHT);
	}
	d.dual = gx_xf_reg(XF_DUALTEX) & 1;
	for (u32 i = 0; i < 8; i++)
	{
		d.tg[i] = gx_xf_reg(XF_TEXGEN + i);
		d.post[i] = gx_xf_reg(XF_POST + i);
		d.emb = d.emb || (i < xf_st.ntex && TG_TYPE(d.tg[i]) == 1);
	}
	for (u32 i = 0; i < 8 && lt_new; i++)
	{
		xf_light* l = &d.lt[i];
		u32 b = XF_LIGHTS + i * 16;
		for (u32 k = 0; k < 4; k++)
			l->c[k] = xl_cut((f32)((gx_xf.mem[b + 3] >> (24 - k * 8) & 0xFF) * 256) / 255.0f);
		for (u32 k = 0; k < 3; k++)
		{
			l->a[k] = xl_cut(xmem(b + 4 + k));
			l->k[k] = xl_cut(xmem(b + 7 + k));
			l->pos[k] = xl_cut(xmem(b + 10 + k));
			l->dir[k] = xl_cut(xmem(b + 13 + k));
		}
	}
	lt_new = false;
	//color 0 : a channel or a texgen source ; the normal : lighting or a texgen source ; texcoords : texgen sources
	u32 use = (xf_st.ncol ? 1 : 0) | (d.lit ? 2 : 0);
	for (u32 i = 0; i < xf_st.ntex; i++)
	{
		u32 r = TG_ROW(d.tg[i]);
		if (r == 1)
			use |= 2;
		else if (r == 2)
			use |= 1;
		else if (r >= 5 && r <= 12)
			use |= 1u << (r + 3);
	}
	d.fill = use & ~d.vin;
#ifdef __ARM_NEON
	if (XF_FAST_TU)
	{
		d.a4 = !d.emb && !(d.vcd_lo & 0x1FF);
		d.post_id = d.q1 = 0;
		for (u32 i = 0; i < xf_st.ntex; i++)
		{
			static const f32 id[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
			d.a4 = d.a4 && TG_ROW(d.tg[i]) <= 12 && TG_TYPE(d.tg[i]) <= 3;
			d.post_id |= (u32)(d.dual && !(d.post[i] & PT_NORM) && !memcmp(&gx_xf.mem[XF_POST_MTX + PT_MTX(d.post[i]) * 4], id, sizeof(id))) << i;
			u32 ty = TG_TYPE(d.tg[i]);
			d.q1 |= (u32)(!d.emb && (ty == 2 || ty == 3 || (!(d.tg[i] & TG_STQ) && (!d.dual || (d.post_id >> i & 1))))) << i;
		}
	}
#endif
	xf_st.tq = tc_rcp1();
}

//row r of a 4 column matrix at xf word a , times (x y z 1) , the hw's order
static INLINE f32 row4(u32 a, const f32* v)
{
	return xf_add(xf_add(xf_mul(v[0], xmem(a)), xf_mul(v[1], xmem(a + 1))), xf_add(xf_mul(v[2], xmem(a + 2)), xmem(a + 3)));
}

//3x3 normal matrix at a times v , 12 bits . the result isn't normalized , the length goes into the light's factor
static void nrm_xf(u32 a, const f32* v, f32* o)
{
	f32 n[3] = { xl_cut(v[0]), xl_cut(v[1]), xl_cut(v[2]) };
	for (u32 r = 0; r < 3; r++)
	{
		f32 m[3] = { xl_cut(xmem(a + r * 3)), xl_cut(xmem(a + r * 3 + 1)), xl_cut(xmem(a + r * 3 + 2)) };
		o[r] = xl_dot(n, m);
	}
}

//eye space of one vertex , 12 bits
struct xf_eye
{
	f32 pos[3], n[3];
	f32 n2, rn;//n.n , 1/sqrt
	u32 fk[8];//factors of this vertex's lights so far : CC_FMODE + 16 , 0 : none
	f32 f[8];
};

//light position - eye position
static INLINE void ldir(const xf_light* lt, const f32* eye, f32* o)
{
	for (u32 i = 0; i < 3; i++)
		o[i] = xl_add(lt->pos[i], -eye[i]);
}

//a light's factor , its color goes on top . spot (v the light direction) : p = l.dir , specular (v the normal) : p = n.dir ,
//0 when n.l < 0 (at 0 it's kept) , c = p / |v|
//  diffuse n.l / |n| / |l| ; w/o the spot bit the last one is 1/sqrt(|n.l|) , the hw's , not a typo
//  a0 + a1 c + a2 c^2 over k0 + k1 |l| + k2 l.l (spot) or k0 + k1 c + k2 c^2 ; c^2 is p p / v.v
static f32 lfactor(u32 ctl, const xf_light* lt, const xf_eye* e)
{
	f32 l[3], f = 1;
	u32 df = CC_DIFF(ctl);
	ldir(lt, e->pos, l);
	bool spot = ctl & CC_SPOT;
	f32 nl = xl_dot(e->n, l), l2 = xl_dot(l, l), rl = xl_rsq(l2);
	if (df)
	{
		f = xl_mul(xl_mul(nl, e->rn), spot ? rl : xl_rsq(nl));
		if (df == 2 && f < 0)
			f = 0;
	}
	if (!(ctl & CC_ATTN))
		return f;
	f32 p = xl_dot(spot ? l : e->n, lt->dir), v2 = spot ? l2 : e->n2;
	if (!(p > 0) || (!spot && nl < 0))
		p = 0;
	f32 c = xl_mul(p, spot ? rl : e->rn), p2 = xl_mul(p, p);
	f64 r = xl_rcp(v2);
	const f32 *a = lt->a, *k = lt->k;
	f32 num = xl_add(xl_add(a[0], xl_mul(a[1], c)), xl_mulw(xl_mul(a[2], p2), r)), den;
	if (spot)
		den = xl_add(xl_add(k[0], xl_mul(k[2], l2)), xl_mul(k[1], xl_mul(l2, rl)));
	else
		den = xl_add(xl_add(k[0], xl_mul(k[1], c)), xl_mulw(xl_mul(k[2], p2), r));
	if (num < 0)
		num = 0;
	return xl_mulw(xl_mul(f, num), xl_rcp(den));
}

//one lighting channel , components [c0 , c1) (rgb : 0-3 , alpha : 3-4) , 8 bits in and out
//the sum starts as the ambient , each light (0 - 7) adds an integer , +-255 , the sum is held to -256 .. 255 after every
//one , a negative one is 0 in the end ; out = material * sum . our choice : a factor that isn't a number (inf - inf) adds
//nothing
static void light(u32 ctl, u32 ch, const u8* vc, xf_eye* e, u32 c0, u32 c1, u8* out)
{
	const u8 *mat = ctl & CC_MATSRC ? vc : d.mat[ch], *amb = ctl & CC_AMBSRC ? vc : d.amb[ch];
	if (!(ctl & CC_LIGHT))
	{
		for (u32 c = c0; c < c1; c++)
			out[c] = mat[c];
		return;
	}
	s32 s[4];
	for (u32 c = 0; c < 4; c++)
		s[c] = amb[c];
	u32 key = CC_FMODE(ctl) | 16;
	for (u32 m = CC_LMASK(ctl), i = 0; m; m >>= 1, i++)
	{
		if (!(m & 1))
			continue;
		if (e->fk[i] != key)
		{
			e->fk[i] = key;
			e->f[i] = lfactor(ctl, &d.lt[i], e);
		}
#ifdef __ARM_NEON
		if (XF_FAST_TU)
		{
			//the loop below on 4 lanes : a nan is 0 in vcvt , the cut to +-255 before or after it is the same
			int32x4_t t = vcvtq_s32_f32(vmulq_n_f32(vld1q_f32(d.lt[i].c), e->f[i]));
			t = vmaxq_s32(vminq_s32(t, vdupq_n_s32(255)), vdupq_n_s32(-255));
			int32x4_t r = vaddq_s32(vld1q_s32(s), t);
			vst1q_s32(s, vmaxq_s32(vminq_s32(r, vdupq_n_s32(255)), vdupq_n_s32(-256)));
			continue;
		}
#endif
		for (u32 c = c0; c < c1; c++)
		{
			f32 t = xl_mul(e->f[i], d.lt[i].c[c]);
			s[c] += t >= 255 ? 255 : t <= -255 ? -255
			                         : t == t  ? (s32)t
			                                   : 0;
			s[c] = s[c] > 255 ? 255 : s[c] < -256 ? -256
			                                      : s[c];
		}
	}
	for (u32 c = c0; c < c1; c++)
	{
		u32 v = s[c] < 0 ? 0 : (u32)s[c];
		out[c] = (u8)((v + (v >> 7)) * mat[c] >> 8);
	}
}

//matrix index (rows of XF_POS_MTX) of texgen i : the vertex's when the vcd has it , else the xf reg
static INLINE u32 tex_midx(const gx_vtx* v, u32 i)
{
	if (VCD_TEXMTXIDX(d.vcd_lo, i))
		return v->texmtx[i] & 63;
	return i < 4 ? (d.midx_a >> (6 + i * 6)) & 63 : (d.midx_b >> ((i - 4) * 6)) & 63;
}

//v scaled to unit length , a zero vector stays zero : the 12 bit table , so it's good to 12 bits
static void norm3(f32* v)
{
	f32 r = xl_rsq(xf_add(xf_add(xf_mul(v[0], v[0]), xf_mul(v[2], v[2])), xf_mul(v[1], v[1])));
	for (u32 i = 0; i < 3; i++)
		v[i] = xf_mul(v[i], r);
}

//texgens , after lighting (color texgens use the lit channels)
//regular : source row through the texture matrix (2 or 3 rows) , then the dual tex post matrix (3 rows ,
//optionally on the normalized (s t q)) when XF_DUALTEX is on
//color : (r g) times f32(1 / 255) , cut to 24 bits , q = 1 , no post transform
//emboss : the k embosses (slot order) come out in the last k slots , every other slot shows its regular path . an
//emboss slot's own path is its row as a 2 row regular one w/ (a b 1 1) . emboss j : the regular path (before the post)
//of its source slot , even when that slot shows an emboss , + the eye space light direction dotted w/ the
//transformed binormal (s) and tangent (t) , q = 1 , no post . its light is the light field of texgen E[0] + j (measured ,
//docs/hw/GX_PIXEL.md) . not solved : a source that is an emboss's own slot ending up in the last k , nt 8 w/ a
//regular texgen in slot 7
static void texgen(const gx_vtx* v, const xf_eye* e, const f32* bt, const f32* tt, const u8 clr[2][4], xf_vert* o)
{
	f32* oc = &o->a[XV_T];
	//before the post transforms , only the embosses read it . oc past ntex isn't read (svtx , cross)
	f32 pre[8 * 3];
	u32 nt = xf_st.ntex, emb[8], k = 0;
	if (d.emb)
		memset(pre, 0, sizeof(pre));
	for (u32 i = 0; i < nt; i++)
	{
		u32 tg = d.tg[i];
		f32* t = &oc[i * 3];
		u32 ty = TG_TYPE(tg);
		if (ty == 1)
		{
			emb[k++] = i;
			tg &= ~(TG_STQ | TG_ABC1);
		}
		if (ty == 2 || ty == 3)
		{
			t[0] = xf_mul((f32)clr[ty - 2][0], 1.0f / 255.0f);
			t[1] = xf_mul((f32)clr[ty - 2][1], 1.0f / 255.0f);
			t[2] = 1.0f;
			memcpy(&pre[i * 3], t, 12);
			continue;
		}
		f32 in[4] = { 0, 0, 0, 1.0f };
		u32 row = TG_ROW(tg);
		switch (row)
		{
		case 0:
			memcpy(in, v->pos, 12);
			break;
		case 1:
			memcpy(in, v->nrm, 12);
			break;
		case 2:
			for (u32 c = 0; c < 3; c++)
				in[c] = (f32)v->clr[0][c] / 255.0f;
			break;
		case 3:
			memcpy(in, v->bin, 12);
			break;
		case 4:
			memcpy(in, v->tan, 12);
			break;
		default:
			if (row <= 12)
			{
				in[0] = v->tex[row - 5][0];
				in[1] = v->tex[row - 5][1];
				in[2] = 1.0f;
			}
			break;
		}
		if (!(tg & TG_ABC1))
			in[2] = 1.0f;
		u32 m = tex_midx(v, i) * 4;
		t[0] = row4(m, in);
		t[1] = row4(m + 4, in);
		t[2] = (tg & TG_STQ) ? row4(m + 8, in) : 1.0f;
		memcpy(&pre[i * 3], t, 12);
		if (d.dual)
		{
			u32 p = d.post[i];
			f32 q[4] = { t[0], t[1], t[2], 1.0f };
			if (p & PT_NORM)
				norm3(q);
			u32 pm = XF_POST_MTX + PT_MTX(p) * 4;
			t[0] = row4(pm, q);
			t[1] = row4(pm + 4, q);
			t[2] = row4(pm + 8, q);
		}
	}
	for (u32 j = 0; j < k; j++)
	{
		f32* t = &oc[(nt - k + j) * 3];
		f32 ld[3];
		ldir(&d.lt[TG_EMB_LIGHT(d.tg[emb[0] + j])], e->pos, ld);
		f32 r = xl_rsq(xl_dot(ld, ld));
		const f32* s = &pre[TG_EMB_SRC(d.tg[emb[j]]) * 3];
		t[0] = xf_add(s[0], xl_mul(xl_dot(ld, bt), r));
		t[1] = xf_add(s[1], xl_mul(xl_dot(ld, tt), r));
		t[2] = 1;
	}
}

//what a vertex w/o an attribute (by the vcd) gets , measured on a wii (r3) :
//  color 0 : a ring of 16 , every vertex w/ color 0 writes ring[wp] , wp + 1 (mod 16) , drawn or not ; one w/o reads
//    ring[wp] (the 16th colored vertex back) and leaves wp . the fifo reset (PI 0x3018) sets wp to 0 , the entries stay
//    (measured : r g b , w/ the vcd and XF_INVTXSPEC agreeing . the alpha too : our choice)
//  normal , texcoord i : the last one loaded , as a texgen source (measured) ; the normal for the lighting too (r3
//    p34 nrm frames : 0 of 10240 px off w/ it , 5120 w/ a 0 normal)
//not measured , left 0 : color 1 alone (a stale constant on the wii) , binormal / tangent
static struct
{
	u8 ring[16][4];
	u32 wp;
	f32 nrm[3], tex[8][2];
} sv;

#if !(XF_FAST_TU && defined(__ARM_NEON))
static const gx_vtx* stale(const gx_vtx* v, gx_vtx* t)
{
	u32 in = d.vin, tc = in >> 8;
	bool c0 = in & 1, n = in & 2;
	if (c0)
	{
		memcpy(sv.ring[sv.wp], v->clr[0], 4);
		sv.wp = (sv.wp + 1) & 15;
	}
	if (n)
		memcpy(sv.nrm, v->nrm, 12);
	for (u32 i = 0; i < 8; i++)
		if (tc >> i & 1)
			memcpy(sv.tex[i], v->tex[i], 8);
	u32 f = d.fill;
	if (!f)
		return v;
	*t = *v;
	if (f & 1)
		memcpy(t->clr[0], sv.ring[sv.wp], 4);
	if (f & 2)
		memcpy(t->nrm, sv.nrm, 12);
	for (u32 i = 0; i < 8; i++)
		if (f >> (8 + i) & 1)
			memcpy(t->tex[i], sv.tex[i], 8);
	return t;
}
#endif

//stale() of n vertices that have all they need : only what's kept
static void stale_n(const gx_vtx* v, u32 n)
{
	if (d.vin & 1)
	{
		for (u32 i = n > 16 ? n - 16 : 0; i < n; i++)
			memcpy(sv.ring[(sv.wp + i) & 15], v[i].clr[0], 4);
		sv.wp = (sv.wp + n) & 15;
	}
	if (d.vin & 2)
		memcpy(sv.nrm, v[n - 1].nrm, 12);
	for (u32 i = 0; i < 8; i++)
		if (d.vin >> (8 + i) & 1)
			memcpy(sv.tex[i], v[n - 1].tex[i], 8);
}

#if XF_FAST_TU && defined(__ARM_NEON)
//what's missing into the vertices themselves (the cp's buffer , done w/ after the draw) . the same for all of a draw :
//what it has it doesn't take from here
static void stale_fill(gx_vtx* v, u32 n)
{
	u32 f = d.fill;
	for (u32 i = 0; i < n; i++)
	{
		if (f & 1)
			memcpy(v[i].clr[0], sv.ring[sv.wp], 4);
		if (f & 2)
			memcpy(v[i].nrm, sv.nrm, 12);
		for (u32 t = f >> 8, k = 0; t; t >>= 1, k++)
			if (t & 1)
				memcpy(v[i].tex[k], sv.tex[k], 8);
	}
}

#include "gc/gx/setup/setup_neon.h"
#include "xf_neon.h"
static bool dir_draw(u32 prim, const gx_vtx* v, u32 n);//xf_dir.h
#endif

#if !(XF_FAST_TU && defined(__ARM_NEON))
static void xf_vertex(const gx_vtx* v, xf_vert* o)
{
	u32 pn = VCD_PNMTXIDX(d.vcd_lo) ? v->pnmtx & 63 : d.midx_a & 63;
	u32 pm = XF_POS_MTX + pn * 4;
	f32 pe[3];
	for (u32 r = 0; r < 3; r++)
		pe[r] = row4(pm + r * 4, v->pos);
	//projection , clip space z is -w (near) .. 0 (far)
	f32* c = &o->a[XV_P];
	const f32* pj = d.proj;
	if (d.ortho)
	{
		c[0] = xf_add(xf_mul(pj[0], pe[0]), pj[1]);
		c[1] = xf_add(xf_mul(pj[2], pe[1]), pj[3]);
		c[3] = 1.0f;
	}
	else
	{
		c[0] = xf_add(xf_mul(pj[0], pe[0]), xf_mul(pj[1], pe[2]));
		c[1] = xf_add(xf_mul(pj[2], pe[1]), xf_mul(pj[3], pe[2]));
		c[3] = -pe[2];
	}
	c[2] = xf_add(xf_mul(pj[4], pe[2]), pj[5]);
	o->src = v;
	xf_codes(o);
}
#endif

void xf_attr(xf_vert* o)
{
#if XF_FAST_TU && defined(__ARM_NEON)
	if (d.a4)
	{
		xf_attr4(o);
		return;
	}
#endif
	const gx_vtx* v = o->src;
	o->src = 0;
	u32 pn = VCD_PNMTXIDX(d.vcd_lo) ? v->pnmtx & 63 : d.midx_a & 63;
	//normal (+ binormal/tangent) to eye space , normal matrix (pn & 31)
	u32 nm = XF_NRM_MTX + (pn & 31) * 3;
	f32 bt[3], tt[3];
	xf_eye e;
	if (d.lit || d.emb)
		for (u32 i = 0; i < 3; i++)
			e.pos[i] = xl_cut(row4(XF_POS_MTX + (pn + i) * 4, v->pos));
	if (d.lit)
	{
		nrm_xf(nm, v->nrm, e.n);
		e.n2 = xl_dot(e.n, e.n);
		e.rn = xl_rsq(e.n2);
		memset(e.fk, 0, sizeof(e.fk));
	}
	if (d.emb)
	{
		nrm_xf(nm, v->bin, bt);
		nrm_xf(nm, v->tan, tt);
	}
	//colors
	u8 lc[2][4] = {};
	for (u32 ch = 0; ch < 2; ch++)
	{
		f32* oc = &o->a[XV_C + ch * 4];
		if (ch >= xf_st.ncol)
		{
			oc[0] = oc[1] = oc[2] = oc[3] = 0;
			continue;
		}
		light(d.cctl[ch][0], ch, v->clr[ch], &e, 0, 3, lc[ch]);
		light(d.cctl[ch][1], ch, v->clr[ch], &e, 3, 4, lc[ch]);
		for (u32 k = 0; k < 4; k++)
			oc[k] = xf_mul((f32)lc[ch][k], 1.0f / 255.0f) * 256;
	}
	texgen(v, &e, bt, tt, lc, o);
}

bool XFN(init)()
{
	xbuf = (xf_vert*)malloc(XF_MAX_VTX * sizeof(xf_vert));
	return xbuf != 0;
}

void XFN(reset)()
{
	memset(&d, 0, sizeof(d));
	memset(&xf_st, 0, sizeof(xf_st));
	memset(&sv, 0, sizeof(sv));
	lt_new = xf_new = true;
#if XF_XC
	xc_reset();
#endif
}

#if NGC_GX_REC
void XFN(save)(u8 o[160])
{
	static_assert(sizeof(sv) <= 160, "gxr_state's");
	memcpy(o, &sv, sizeof(sv));
}
void XFN(load)(const u8 o[160])
{
	memcpy(&sv, o, sizeof(sv));
}
#endif

void XFN(fifo_reset)()
{
	sv.wp = 0;
}

void XFN(changed)(u32 addr, u32 n)
{
	addr &= 0xFFFF;
#if XF_XC
	xc_mem(addr, n);
#endif
	lt_new = lt_new || (addr < XF_LIGHTS + 0x80 && addr + n > XF_LIGHTS);
	xf_new = xf_new || addr + n > XF_REG_BASE || (addr < XF_POST_MTX + 0x100 && addr + n > XF_POST_MTX);
}

void XFN(term)()
{
	free(xbuf);
	xbuf = 0;
}

void XFN(draw)(u32 prim, const gx_vtx* v, u32 n)
{
	if (n > XF_MAX_VTX)
		n = XF_MAX_VTX;
	if (!n)
		return;
	decode();
	xn = n;
#if XF_FAST_TU && defined(__ARM_NEON)
	if (dir_draw(prim, v, n))
		return;
	stale_n(v, n);
	if (d.fill)
		stale_fill((gx_vtx*)v, n);
	xf_vertices(v, n, xbuf);
	xf_assemble(prim, xbuf, n);
#else
	gx_vtx t;
	if (!d.fill)
	{
		stale_n(v, n);
		for (u32 i = 0; i < n; i++)
			xf_vertex(&v[i], &xbuf[i]);
		xf_assemble(prim, xbuf, n);
		return;
	}
	for (u32 i = 0; i < n; i++)
	{
		const gx_vtx* s = stale(&v[i], &t);
		xf_vertex(s, &xbuf[i]);
		//its attributes filled in t , gone at the next one
		if (s == &t)
			xf_attr(&xbuf[i]);
	}
	xf_assemble(prim, xbuf, n);
#endif
}
