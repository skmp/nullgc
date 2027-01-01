//key -> nir (xk_gen.h)
#include "xk_gen.h"
#include "xk.h"
#include "xk_poll.h"
#include "gc/gx/gx_regs.h"
#include "gc/gx/gx_types.h"
#include "gc/jit/nir_vec.h"

//---- what a key needs
struct xk_use
{
	bool ch[2];//a channel somebody reads
	bool clr[2], core[2];//the vertex's color as a vector ; right from the stream or the array to its place by the core
	bool eye, nrm, neye;//the eye space position ; the normal as it is ; through its matrix
	bool tex[8];
	bool mem;
	bool rq;//a square root
};
//CC_DIFF , ATTN , SPOT of color or alpha i in one
static u32 fmode(const xk_ch& c, u32 i)
{
	return c.df[i] | (u32)c.at[i] << 2;
}
#define FM_DF 3
#define FM_ATTN 4
#define FM_SPOT 8
static bool fm_l(u32 m)
{
	return m & (FM_DF | FM_ATTN);
}
static bool fm_n(u32 m)
{
	return m & FM_DF || (m & (FM_ATTN | FM_SPOT)) == FM_ATTN;
}
//what light x is on for , as the channel's lit has it
static u32 l_on(const xk_ch& c, u32 x)
{
	return x < 8 ? c.l[x] & c.lit : 0;
}
//a light can take something away : the sums are clamped after each one
static bool l_neg(const xk_ch& c)
{
	bool r = false;
	for (u32 x = 0; x < 8 && c.l[x]; x++)
		for (u32 i = 0; i < 2; i++)
			r = r || (l_on(c, x) >> i & 1 && (fmode(c, i) & FM_ATTN || c.df[i] == 1));
	return r;
}
static bool tg_q(const xk_tg& t)
{
	return t.kind == XG_REG && (t.post ? t.post == XG_PQ || t.post == XG_PNQ : t.r3 != 0);
}
static void use_of(const xk_key* k, xk_use* u)
{
	*u = {};
	bool cw[2] = {};//the vertex's color , by somebody who wants it in a vector
	for (u32 i = 0; i < k->nt; i++)
	{
		const xk_tg& t = k->tg[i];
		if (t.kind == XG_CLR && t.row - 32u < k->ncol)
		{
			u->ch[t.row - 32] = true;
			cw[t.row - 32] = cw[t.row - 32] || k->ch[t.row - 32].msrc;
		}
		if (t.kind != XG_REG)
			continue;
		u->nrm = u->nrm || t.row == 1;
		cw[0] = cw[0] || t.row == 2;
		if (t.row >= 5 && t.row <= 12)
			u->tex[t.row - 5] = true;
		u->mem = u->mem || t.in >= 2;
		u->rq = u->rq || t.post >= XG_PNQ;
	}
	for (u32 c = 0; c < 2; c++)
	{
		const xk_ch& h = k->ch[c];
		u->ch[c] = u->ch[c] || (c < k->nc && c < k->ncol);
		if (!u->ch[c])
			continue;
		if (h.lit)
			cw[c] = cw[c] || h.msrc || h.asrc & h.lit;
		else if (h.msrc == 3 && k->clr[c].mode && k->clr[c].fmt >= GX_C_RGBA8888 && !cw[c])
			u->core[c] = true;
		else
			cw[c] = cw[c] || h.msrc;
		for (u32 x = 0; x < 8 && h.l[x]; x++)
			for (u32 i = 0; i < 2; i++)
				if (l_on(h, x) >> i & 1)
				{
					u->eye = u->eye || fm_l(fmode(h, i));
					u->neye = u->neye || fm_n(fmode(h, i));
				}
	}
	u->clr[0] = cw[0];
	u->clr[1] = cw[1];
	u->nrm = u->nrm || u->neye;
	u->mem = u->mem || k->pm;
}

//---- the constants
static u32 pc_size(u32 k)
{
	static const u8 n[XKC_N] = { 48, 16, 8, 8, 8, 8, 8, 40, 8, 8, 16, 16, 16, 16, 16, 16, 32, 48, 32, 48, 8, 8, 16, 8 };
	return n[k];
}
//the pieces in the order the kernel reads them ; more than XK_PCS are only counted
u32 xk_consts(const xk_key* k, xk_pc* l, u32* bytes)
{
	u32 n = 0, at = 0;
	auto put = [&](u32 p, u32 i) {
		if (n < XK_PCS)
			l[n] = { (u8)p, (u8)i, (u16)at };
		n++;
		at += pc_size(p);
	};
	xk_use u;
	use_of(k, &u);
	if (!k->pm)
		put(XKC_POSM, 0);
	put(XKC_PROJ, 0);
	put(XKC_PROJZ, 0);
	put(XKC_VPXY, 0);
	if (k->kd != XKK_POS)
		put(XKC_VPZ, 0);
	put(XKC_VPO, 0);
	put(XKC_K12, 0);
	for (u32 i = 0; i < k->nt; i++)
		if (k->tg[i].kind != XG_ZERO)
			put(XKC_TSIZE, i);
	if (u.neye)
		put(XKC_NRMM, 0);
	for (u32 c = 0; c < 2; c++)
	{
		const xk_ch& h = k->ch[c];
		if (!u.ch[c])
			continue;
		for (u32 x = 0; x < 8 && h.l[x]; x++)
		{
			const u32 on = l_on(h, x), i = c << 3 | x;
			if (!on)
				continue;
			const u32 m = (on & XK_LC ? fmode(h, 0) : 0) | (on & XK_LA ? fmode(h, 1) : 0);
			if (h.grey)
				put(XKC_LGREY, i);
			else
			{
				if (fm_l(m))
					put(XKC_LPOS, i);
				put(XKC_LCOL, i);
			}
			if (!(m & FM_ATTN))
				continue;
			put(XKC_LDIR, i);
			put(XKC_LATT, i);
			put(XKC_LK, i);
		}
		if (h.msrc != 3)
			put(XKC_MAT, c);
		if (h.lit && (h.asrc & h.lit) != 3)
			put(XKC_AMB, c);
	}
	for (u32 i = 0; i < k->nt; i++)
	{
		const xk_tg& t = k->tg[i];
		if (t.kind != XG_REG)
			continue;
		if (t.in < 2 && !t.id)
			put(t.r3 ? XKC_TEXM3 : XKC_TEXM2, i);
		if (t.post)
			put(tg_q(t) ? XKC_POST3 : XKC_POST2, i);
	}
	for (u32 a = 0; a < XKA_TEX + 8; a++)
	{
		const bool on = a == XKA_POS ? true : a == XKA_NRM  ? u.nrm
		                                      : a < XKA_TEX ? u.clr[a - XKA_CLR] || u.core[a - XKA_CLR]
		                                                    : u.tex[a - XKA_TEX];
		const xk_at& t = a == XKA_POS ? k->pos : a == XKA_NRM  ? k->nrm
		                                         : a < XKA_TEX ? k->clr[a - XKA_CLR]
		                                                       : k->tex[a - XKA_TEX];
		if (on && t.mode != GX_VA_DIRECT)
			put(t.mode ? XKC_ARR : XKC_FILL, a);
	}
	if (u.mem)
		put(XKC_MEM, 0);
	*bytes = at;
	return n;
}

//---- what can't be yet
static const char* cant_at(const xk_at& a, bool clr)
{
	if (!a.mode)
		return 0;
	if (a.mode > GX_VA_INDEX16)
		return "a mode there isn't";
	if (!clr && (!a.cnt || a.cnt > 3))
		return "a count of components there isn't";
	return a.fb > 31 ? "more than 31 fraction bits" : 0;
}
const char* xk_cant(const xk_key* k)
{
	if (k->kd == XKK_POS)
		return cant_at(k->pos, false);
	if (k->nc > 2 || k->nt > 8 || k->ncol > 2 || k->vb != (4 + (k->nc == 2 ? 2 : 0) + k->nt * 2 + (k->qo ? (k->nt + 1) & ~1 : 0)) * 4)
		return "counts that don't fit together";
	xk_use u;
	use_of(k, &u);
	const char* w = cant_at(k->pos, false);
	if (!w && u.nrm)
	{
		xk_at n = k->nrm;
		n.cnt = n.cnt == 9 ? 3 : n.cnt;
		w = n.mode && n.cnt != 3 ? "a normal w/o 3 components" : cant_at(n, false);
	}
	for (u32 i = 0; i < 2 && !w; i++)
		if (u.clr[i] || u.core[i])
			w = cant_at(k->clr[i], true);
	for (u32 i = 0; i < 8 && !w; i++)
		if (u.tex[i])
			w = cant_at(k->tex[i], false);
	for (u32 i = 0; i < k->nt && !w; i++)
	{
		const xk_tg& t = k->tg[i];
		if (t.kind > XG_REG)
			w = "a texgen of another kind (emboss)";
		else if (t.kind == XG_REG && (t.row == 3 || t.row == 4))
			w = "a texgen from the binormal or tangent";
		else if (t.kind == XG_REG && (t.in > 3 || t.post > XG_PNQ1))
			w = "a texgen form there isn't";
		else if (t.kind == XG_CLR && t.row - 32u > 1)
			w = "a color texgen of no channel";
		else if (tg_q(t) && !k->qo)
			w = "a q and no place for it";
	}
	if (w)
		return w;
	xk_pc l[XK_PCS];
	u32 b;
	const u32 n = xk_consts(k, l, &b);
	return n > XK_PCS || b > XK_KB ? "too many constants" : 0;
}

//---- the kernel
//the types by what's done w/ them
#define VF T_V4F32
#define VI T_V4I32
#define VH T_V8I16
#define VB T_V16I8
#define DH T_D4I16
#define DB T_D8I8
struct k3
{
	opnd x, y, z;
};
//where 4 elements end : p + o
struct k_el
{
	opnd p[4];
	s32 o;
};
//a light for the eye positions of the round , what was made of it so far
struct k_lt
{
	k3 l;
	opnd nl, l2, rl;
};
#define K_GRPS 16//xk_sched's QS_GRPS : lists and vldms
//the arguments of what makes a node : in braces they are done from the left to the right , in a call as the compiler likes (gcc for arm not as
//gcc for x86-64) , and the file's kernels have to be the same bytes everywhere . so v( mul( .. are macros here
struct k_ar
{
	opnd a, b, c;
};
struct k_vr
{
	u32 op, ty;
	opnd a, b, c;
	u32 aux;
};
struct kgen
{
	nfn& f;
	const xk_key& k;
	xk_use u;
	xk_pc pc[XK_PCS];
	u32 np = 0, ngrp = 0, nx = 0;
	opnd s[4] = {}, ao = 0, args[5] = {};
	opnd kd[XK_KB / 8] = {};//the constants that are in registers , by 8 bytes
	k3 pos, nrm, tex[8], eye, n, cf[2], raw;
	opnd rn = 0, iw = 0, clr[2] = {}, lit[2] = {};
	bool rd_p = false, rd_n = false, rd_t[8] = {}, rd_cf[2] = {}, rd_raw = false;
	struct
	{
		opnd c136, c134, c7, c1, z, eps;
	} tc = {};

	kgen(nfn& f_, const xk_key* k_)
	    : f(f_), k(*k_)
	{
	}
	//---- nodes
	opnd v_(const k_vr& r)
	{
		if (!(f.nn & 7))
			xk_poll();
		return mk_val(nb_add(f, (u16)r.op, (u8)r.ty, r.a, r.b, r.c, r.aux, NIR_NOGI), 0);
	}
#define v(...) v_(k_vr{ __VA_ARGS__ })
	//both results of a vtrn , vzip , vuzp , vswp
	void v2(u32 op, u32 ty, opnd& a, opnd& b)
	{
		const opnd r = v(op, ty, a, b);
		a = r;
		b = mk_val(val_id(r), 1);
	}
	opnd mul_(const k_ar& r)
	{
		return v(OP_a32_vmul, VF, r.a, r.b);
	}
#define mul(...) mul_(k_ar{ __VA_ARGS__ })
	opnd mla_(const k_ar& r)
	{
		return v(OP_a32_vmla, VF, r.a, r.b, r.c);
	}
#define mla(...) mla_(k_ar{ __VA_ARGS__ })
	opnd add_(const k_ar& r)
	{
		return v(OP_a32_vadd, VF, r.a, r.b);
	}
#define add(...) add_(k_ar{ __VA_ARGS__ })
	opnd fmax_(const k_ar& r)
	{
		return v(OP_a32_vmax, VF, r.a, r.b);
	}
#define fmax(...) fmax_(k_ar{ __VA_ARGS__ })
	opnd land_(const k_ar& r)
	{
		return v(OP_a32_vand, VI, r.a, r.b);
	}
#define land(...) land_(k_ar{ __VA_ARGS__ })
	opnd lor_(const k_ar& r)
	{
		return v(OP_a32_vorr, VI, r.a, r.b);
	}
#define lor(...) lor_(k_ar{ __VA_ARGS__ })
	opnd shl(opnd a, u32 n, u32 ty = VI)
	{
		return n ? v(OP_a32_vshl, ty, a, 0, 0, n) : a;
	}
	opnd shr(opnd a, u32 n, bool sg = false, u32 ty = VI)
	{
		return v(OP_a32_vshr, ty, a, 0, 0, n | (sg ? 0 : XVA_U));
	}
	opnd imm(u32 x, u32 ty = VI)
	{
		return v(OP_a32_vimm, ty, 0, 0, 0, x);
	}
	opnd dup(opnd l, u32 ty = VF)
	{
		return v(OP_a32_vdup, ty, l);
	}
	opnd one()
	{
		return imm(0x3F800000, VF);
	}
	k3 mul3(const k3& a, opnd b)
	{
		return { mul(a.x, b), mul(a.y, b), mul(a.z, b) };
	}
	opnd dot(const k3& a, const k3& b)
	{
		return mla(mla(mul(a.x, b.x), a.y, b.y), a.z, b.z);
	}
	//a nan is 0
	opnd nnan(opnd x)
	{
		return land(x, v(OP_a32_vcmp, VI, x, x, 0, XVC_EQ));
	}

	//---- constants
	u32 at(u32 p, u32 i) const
	{
		for (u32 j = 0; j < np; j++)
			if (pc[j].k == p && pc[j].i == i)
				return pc[j].ofs;
		xk_die(&f, "xk_gen : piece %u of %u isn't in the constants", p, i);
	}
	bool has(u32 p, u32 i) const
	{
		for (u32 j = 0; j < np; j++)
			if (pc[j].k == p && pc[j].i == i)
				return true;
		return false;
	}
	//nd ds from o on , one vldm while there are groups left
	void ldm(u32 o, u32 nd)
	{
		const bool g = nd > 1 && ngrp < K_GRPS;
		ngrp += g;
		nx += g;
		for (u32 i = 0; i < nd; i++)
			kd[o / 8 + i] = v(OP_a32_vldc, T_D2F32, 0, 0, 0, XVM((s32)(o + i * 8), g ? nx : 0));
	}
	//word w of piece p , a lane
	opnd c(u32 p, u32 i, u32 w)
	{
		const u32 o = at(p, i) + w * 4;
		if (!kd[o / 8])
			ldm(o & ~7u, 1);
		return mk_lane(kd[o / 8], o >> 2 & 1);
	}
	opnd cw(u32 p, u32 i, u32 w, u32 ty)
	{
		return v(OP_a32_xldc, ty, 0, 0, 0, at(p, i) + w * 4);
	}

	//---- readers
	//where the 4 vertices end . who makes other pointers from them has them for the last time (last) , the next one reads them again :
	//both don't fit in the core's registers w/ the arguments , a base and a stride
	void src(opnd p[4], bool last)
	{
		if (!s[0])
		{
			nx++;
			for (u32 i = 0; i < 4; i++)
				s[i] = v(OP_a32_xld, T_PTR, arg(XK_AS, 16), 0, 0, XVM((s32)i * 4, nx));
		}
		memcpy(p, s, sizeof(s));
		if (last)
			s[0] = 0;
	}
	k_el el(const xk_at& a, u32 id)
	{
		k_el e;
		e.o = -(s32)a.ofs;
		src(e.p, a.mode != GX_VA_DIRECT);
		if (a.mode == GX_VA_DIRECT)
			return e;
		const opnd b = cw(XKC_ARR, id, 0, T_PTR), sd = cw(XKC_ARR, id, 1, T_I32);
		const bool i8 = a.mode == GX_VA_INDEX8;
		for (u32 i = 0; i < 4; i++)
			e.p[i] = v(OP_a32_xmla, T_PTR, b, v(i8 ? OP_a32_xldb : OP_a32_xldh, T_I32, e.p[i], 0, 0, XVM(e.o - (i8 ? 1 : 2), 0)), sd);
		e.o = 0;
		return e;
	}
	//the word at the last n bytes of each (what's above them is somebody else's)
	opnd words(const k_el& e, u32 n)
	{
		opnd r = 0;
		for (u32 i = 0; i < 4; i++)
			r = v(OP_a32_vldl, VI, r, e.p[i], 0, XVM(e.o - (s32)n, i));
		return r;
	}
	//bits [lo , lo + w) of each word , w/ fb fraction bits
	opnd fix(opnd x, u32 lo, u32 w, bool sg, u32 fb)
	{
		if (!lo && fb + 32 - w <= 32)
		{
			x = shl(x, 32 - w);
			fb += 32 - w;
		}
		else
			x = shr(shl(x, 32 - lo - w), 32 - w, sg);
		return v(OP_a32_vcvtf, VF, x, 0, 0, fb | (sg ? 0 : XVA_U));
	}
	//the color behind an f32 x y z in the vertex goes along w/ it , -1 : none there
	s32 behind(const xk_at& a)
	{
		if (a.mode != GX_VA_DIRECT || a.fmt < GX_F_F32 || a.cnt != 3)
			return -1;
		for (s32 i = 0; i < 2; i++)
		{
			const xk_at& t = k.clr[i];
			if (u.clr[i] && !clr[i] && t.mode == GX_VA_DIRECT && (t.fmt >= GX_C_RGBA8888 || t.fmt == GX_C_RGB888X) && t.ofs == a.ofs + 12)
				return i;
		}
		return -1;
	}
	//z of 2 components : 0 , a texcoord's 1
	k3 vec(const xk_at& a, u32 id)
	{
		const bool tx = id >= XKA_TEX;
		if (!a.mode)
			return { dup(c(XKC_FILL, id, 0)), dup(c(XKC_FILL, id, 1)), dup(c(XKC_FILL, id, 2)) };
		const u32 n = a.cnt == 9 ? 3 : a.cnt;
		const bool sg = a.fmt == GX_F_S8 || a.fmt == GX_F_S16;
		const s32 cb = behind(a);
		const k_el e = el(a, id);
		if (a.fmt >= GX_F_F32 && n == 3)
		{
			//z y x and the word above them , or the color and z y x
			opnd r[4];
			for (u32 i = 0; i < 4; i++)
				r[i] = v(OP_a32_vld1, VF, e.p[i], 0, 0, XVM(e.o - (cb >= 0 ? 16 : 12), 0));
			v2(OP_a32_vtrn, VF, r[0], r[1]);
			v2(OP_a32_vtrn, VF, r[2], r[3]);
			v2(OP_a32_vswp, VF, r[0], r[2]);
			if (cb < 0)
				return { r[2], v(OP_a32_vins, VF, r[1], mk_sel(r[3], XS_LO), 0, 1), r[0] };
			v2(OP_a32_vswp, VF, r[1], r[3]);
			color(cb, r[0]);
			return { r[3], r[2], r[1] };
		}
		k3 o;
		o.z = n == 3 ? 0 : tx ? one()
		                      : imm(0, VF);
		if (a.fmt >= GX_F_F32 && n == 2)
		{
			opnd q[2];
			for (u32 i = 0; i < 4; i++)
				q[i / 2] = v(OP_a32_vldh, VF, i & 1 ? q[i / 2] : 0, e.p[i], 0, XVM(e.o - 8, i & 1));
			v2(OP_a32_vuzp, VF, q[0], q[1]);
			o.x = q[1];
			o.y = q[0];
			return o;
		}
		if (n == 1)
		{
			o.y = imm(0, VF);
			o.x = words(e, a.fmt >= GX_F_F32 ? 4 : a.fmt >= GX_F_U16 ? 2
			                                                         : 1);
			if (a.fmt < GX_F_F32)
				o.x = fix(o.x, 0, a.fmt >= GX_F_U16 ? 16 : 8, sg, a.fb);
			return o;
		}
		if (a.fmt >= GX_F_U16 && n == 3)
		{
			//z y , x and what's above it
			opnd q[2] = {};
			for (u32 h = 0; h < 2; h++)
				for (u32 i = 0; i < 2; i++)
					q[i] = v(OP_a32_vldh, VI, q[i], e.p[h * 2 + i], 0, XVM(e.o - 6, h));
			v2(OP_a32_vtrn, VI, q[0], q[1]);
			return { fix(q[1], 0, 16, sg, a.fb), fix(q[0], 16, 16, sg, a.fb), fix(q[0], 0, 16, sg, a.fb) };
		}
		const u32 w = a.fmt >= GX_F_U16 ? 16 : 8;
		const opnd x = words(e, n * w / 8);
		o.x = fix(x, (n - 1) * w, w, sg, a.fb);
		o.y = fix(x, (n - 2) * w, w, sg, a.fb);
		if (n == 3)
			o.z = fix(x, 0, w, sg, a.fb);
		return o;
	}
	//words of a 4 byte color , a in the low byte , to r g b a from it on
	void color(u32 i, opnd w)
	{
		w = v(OP_a32_vrev, VB, w, 0, 0, 32);
		clr[i] = k.clr[i].fmt == GX_C_RGB888X ? v(OP_a32_vorri, VI, w, 0, 0, 0xFF000000) : w;
	}
	//bits [lo , lo + 8) of x
	opnd byte(opnd x, u32 lo)
	{
		return shr(shl(x, 24 - lo), 24);
	}
	//x from bit from[i][0] on goes to bit from[i][1] and up , one over the other from below : what's above a field is the next one's
	opnd fields(opnd x, const u8 (*from)[2], u32 n)
	{
		opnd r = shr(x, from[0][0]);
		for (u32 i = 1; i < n; i++)
			r = v(OP_a32_vsli, VI, r, from[i][0] ? shr(x, from[i][0]) : x, 0, from[i][1]);
		return r;
	}
	opnd need_clr(u32 i)
	{
		const xk_at& a = k.clr[i];
		if (clr[i])
			return clr[i];
		if (!a.mode)
			return clr[i] = dup(c(XKC_FILL, XKA_CLR + i, 0), VI);
		const k_el e = el(a, XKA_CLR + i);
		opnd r;
		switch (a.fmt)
		{
		case GX_C_RGB565: {
			//a field , its high bits below it again
			static const u8 b[6][2] = { { 13, 0 }, { 11, 3 }, { 9, 8 }, { 5, 10 }, { 2, 16 }, { 0, 19 } };
			r = v(OP_a32_vorri, VI, fields(words(e, 2), b, 6), 0, 0, 0xFF000000);
			break;
		}
		case GX_C_RGB888:
			r = v(OP_a32_vrev, VB, words(e, 3), 0, 0, 32);
			r = v(OP_a32_vorri, VI, shr(r, 8), 0, 0, 0xFF000000);
			break;
		case GX_C_RGBA4444: {
			static const u8 b[8][2] = { { 12, 0 }, { 12, 4 }, { 8, 8 }, { 8, 12 }, { 4, 16 }, { 4, 20 }, { 0, 24 }, { 0, 28 } };
			r = fields(words(e, 2), b, 8);
			break;
		}
		case GX_C_RGBA6666: {
			static const u8 b[8][2] = { { 22, 0 }, { 18, 2 }, { 16, 8 }, { 12, 10 }, { 10, 16 }, { 6, 18 }, { 4, 24 }, { 0, 26 } };
			r = fields(words(e, 3), b, 8);
			break;
		}
		default:
			color(i, words(e, 4));
			return clr[i];
		}
		return clr[i] = r;
	}
	const k3& need_pos()
	{
		if (!rd_p)
			pos = vec(k.pos, XKA_POS);
		rd_p = true;
		return pos;
	}
	const k3& need_nrm()
	{
		if (!rd_n)
			nrm = vec(k.nrm, XKA_NRM);
		rd_n = true;
		return nrm;
	}
	const k3& need_tex(u32 i)
	{
		if (!rd_t[i])
			tex[i] = vec(k.tex[i], XKA_TEX + i);
		rd_t[i] = true;
		return tex[i];
	}

	//---- matrices
	//(x*m0 + y*m1) + (m3 + z*m2) , z1 : z is 1
	opnd row(u32 p, u32 i, u32 r, const k3& a, bool z1)
	{
		const opnd x = mla(mul(a.x, c(p, i, r * 4)), a.y, c(p, i, r * 4 + 1)), t = dup(c(p, i, r * 4 + 3)), z = c(p, i, r * 4 + 2);
		return add(x, z1 ? add(t, dup(z)) : mla(t, a.z, z));
	}
	//.. of row r of the matrices at m
	opnd prow(const opnd m[4], u32 r, const k3& a, bool z1)
	{
		opnd q[4];
		for (u32 i = 0; i < 4; i++)
			q[i] = v(OP_a32_vld1, VF, m[i], 0, 0, XVM((s32)r * 16, 0));
		tr4(q);
		return add(mla(mul(a.x, q[0]), a.y, q[1]), z1 ? add(q[3], q[2]) : mla(q[3], a.z, q[2]));
	}
	void tr4(opnd q[4])
	{
		v2(OP_a32_vtrn, VF, q[0], q[1]);
		v2(OP_a32_vtrn, VF, q[2], q[3]);
		v2(OP_a32_vswp, VF, q[0], q[2]);
		v2(OP_a32_vswp, VF, q[1], q[3]);
	}
	//the matrices by the index in the byte o bytes from the vertex's start
	void midx(u32 o, opnd m[4])
	{
		src(m, true);
		const opnd b = cw(XKC_MEM, 0, 0, T_PTR);
		for (u32 i = 0; i < 4; i++)
		{
			const opnd x = v(OP_a32_xldb, T_I32, m[i], 0, 0, XVM(-(s32)o - 1, 0));
			m[i] = v(OP_a32_xadd, T_PTR, b, v(OP_a32_xand, T_I32, x, 0, 0, 63), 0, 4);
		}
	}

	//---- positions
	void vst(opnd x, u32 a, s32 step, s32 o)
	{
		v(OP_a32_vst1, T_NONE, x, arg(a, step), 0, XVM(o, 0));
	}
	opnd arg(u32 a, s32 step)
	{
		if (!args[a])
			args[a] = v(OP_a32_xarg, T_PTR, 0, 0, 0, XVM(step, a));
		return args[a];
	}
	opnd rcp(opnd x)
	{
		opnd r = v(OP_a32_vrecpe, VF, x);
		r = mul(r, v(OP_a32_vrecps, VF, x, r));
		return mul(r, v(OP_a32_vrecps, VF, x, r));
	}
	//xc_pos . leaves xy , z (a position kernel : neither z nor 1 / w)
	void position(opnd* oxy, opnd* oz)
	{
		const k3& p = need_pos();
		const bool all = k.kd != XKK_POS;
		if (k.pm)
		{
			opnd mp[4];
			midx(0, mp);
			eye = { prow(mp, 0, p, false), prow(mp, 1, p, false), prow(mp, 2, p, false) };
		}
		else
		{
			ldm(at(XKC_POSM, 0), 6);
			eye = { row(XKC_POSM, 0, 0, p, false), row(XKC_POSM, 0, 1, p, false), row(XKC_POSM, 0, 2, p, false) };
		}
		ldm(at(XKC_PROJ, 0), 3);
		//(.. and the first texcoord's size)
		ldm(at(XKC_VPXY, 0), !all ? 3 : pc[7 - k.pm].k == XKC_TSIZE && np > 7u - k.pm ? 5
		                                                                              : 4);
		const u32 pj = XKC_PROJ;
		opnd x, y, w, z = add(mul(eye.z, c(XKC_PROJZ, 0, 0)), dup(c(XKC_PROJZ, 0, 1))), nw;
		if (k.ortho)
		{
			x = add(mul(eye.x, c(pj, 0, 0)), dup(c(pj, 0, 1)));
			y = add(mul(eye.y, c(pj, 0, 2)), dup(c(pj, 0, 3)));
			w = one();
			nw = imm(0xBF800000, VF);
		}
		else
		{
			x = mla(mul(eye.x, c(pj, 0, 0)), eye.z, c(pj, 0, 1));
			y = mla(mul(eye.y, c(pj, 0, 2)), eye.z, c(pj, 0, 3));
			w = v(OP_a32_vneg, VF, eye.z);
			nw = eye.z;
		}
		vst(x, XK_AP, 64, 0);
		vst(y, XK_AP, 64, 16);
		vst(z, XK_AP, 64, 32);
		vst(w, XK_AP, 64, 48);
		const opnd ix = land(v(OP_a32_vcabs, VI, w, x, 0, XVC_GE), v(OP_a32_vcabs, VI, w, y, 0, XVC_GE));
		const opnd iz = land(v(OP_a32_vcmpz, VI, z, 0, 0, XVC_LT), v(OP_a32_vcmp, VI, z, nw, 0, XVC_GE));
		vst(v(OP_a32_vmovn, DH, land(ix, iz)), XK_AINS, 8, 0);
		if (k.ortho && all)
			iw = dup(c(XKC_K12, 0, 1), VI);
		else if (!k.ortho)
		{
			const opnd r = rcp(w);
			x = mul(x, r);
			y = mul(y, r);
			if (all)
			{
				z = mul(z, r);
				iw = nnan(mul(r, c(XKC_K12, 0, 1)));
			}
		}
		x = add(mul(x, c(XKC_VPXY, 0, 0)), dup(c(XKC_VPO, 0, 0)));
		y = add(mul(y, c(XKC_VPXY, 0, 1)), dup(c(XKC_VPO, 0, 1)));
		if (all)
			z = add(mul(z, c(XKC_VPZ, 0, 0)), dup(c(XKC_VPZ, 0, 1)));
		//(below 0 and a nan are 0)
		x = v(OP_a32_vcvti, VI, mul(x, c(XKC_K12, 0, 0)), 0, 0, XVA_U);
		y = v(OP_a32_vcvti, VI, mul(y, c(XKC_K12, 0, 0)), 0, 0, XVA_U);
		if (all)
			z = v(OP_a32_vcvti, VI, z, 0, 0, XVA_U);
		const opnd lim = imm(GX_SU_MAX);
		x = v(OP_a32_vmin, VI, x, lim, 0, XVA_U);
		y = v(OP_a32_vmin, VI, y, lim, 0, XVA_U);
		if (all)
			z = v(OP_a32_vmin, VI, z, imm(0xFFFFFF), 0, XVA_U);
		*oxy = v(OP_a32_vsli, VI, x, y, 0, 16);
		if (all)
			*oz = shl(z, 1);
		vst(*oxy, XK_AXY, 16, 0);
	}

	//---- lights
	//1 / the root of x (not below 0 , or ab) , 0 and inf as the ends of the range
	opnd rsq(opnd x, bool ab = false)
	{
		if (ab)
			x = v(OP_a32_vabs, VF, x);
		const opnd mx = has(XKC_NRMM, 0) ? dup(c(XKC_NRMM, 0, 9)) : v(OP_a32_vbici, VI, imm(0x7FFFFFFF), 0, 0, 0x00800000);
		x = v(OP_a32_vmin, VF, fmax(x, imm(0x00800000, VF)), mx);
		opnd r = v(OP_a32_vrsqrte, VF, x);
		r = mul(r, v(OP_a32_vrsqrts, VF, mul(x, r), r));
		return mul(r, v(OP_a32_vrsqrts, VF, mul(x, r), r));
	}
	void need_n()
	{
		if (rn)
			return;
		const k3& a = need_nrm();
		const u32 p = XKC_NRMM;
		if (k.pm)
		{
			//rows of 3
			opnd m[4], q[9] = {};
			src(m, true);
			const opnd b = cw(XKC_MEM, 0, 1, T_PTR);
			for (u32 i = 0; i < 4; i++)
			{
				const opnd x = v(OP_a32_xand, T_I32, v(OP_a32_xldb, T_I32, m[i], 0, 0, XVM(-1, 0)), 0, 0, 31);
				m[i] = v(OP_a32_xadd, T_PTR, v(OP_a32_xadd, T_PTR, b, x, 0, 3), x, 0, 2);
			}
			for (u32 r = 0; r < 8; r += 4)
			{
				for (u32 i = 0; i < 4; i++)
					q[r + i] = v(OP_a32_vld1, VF, m[i], 0, 0, XVM((s32)r * 4, 0));
				tr4(q + r);
			}
			for (u32 i = 0; i < 4; i++)
				q[8] = v(OP_a32_vldl, VF, q[8], m[i], 0, XVM(32, i));
			n = { dot(a, { q[0], q[1], q[2] }), dot(a, { q[3], q[4], q[5] }), dot(a, { q[6], q[7], q[8] }) };
		}
		else
		{
			ldm(at(p, 0), 5);
			n.x = mla(mla(mul(a.x, c(p, 0, 0)), a.y, c(p, 0, 1)), a.z, c(p, 0, 2));
			n.y = mla(mla(mul(a.x, c(p, 0, 3)), a.y, c(p, 0, 4)), a.z, c(p, 0, 5));
			n.z = mla(mla(mul(a.x, c(p, 0, 6)), a.y, c(p, 0, 7)), a.z, c(p, 0, 8));
		}
		rn = rsq(dot(n, n));
	}
	opnd neg_free(opnd x)
	{
		return fmax(x, imm(0, VF));
	}
	//light i's factor (xl_light) , 0 : it's 1
	opnd factor(k_lt& t, u32 i, u32 m, bool grey)
	{
		const bool spot = m & FM_SPOT, attn = m & FM_ATTN;
		opnd f0 = 0;
		if (!fm_l(m))
			return 0;
		if (!t.l.x)
		{
			const u32 p = grey ? XKC_LGREY : XKC_LPOS;
			t.l = { v(OP_a32_vsub, VF, dup(c(p, i, 0)), eye.x), v(OP_a32_vsub, VF, dup(c(p, i, 1)), eye.y), v(OP_a32_vsub, VF, dup(c(p, i, 2)), eye.z) };
		}
		if (fm_n(m))
		{
			need_n();
			if (!t.nl)
				t.nl = dot(n, t.l);
		}
		if (spot && !t.rl)
		{
			t.l2 = dot(t.l, t.l);
			t.rl = rsq(t.l2);
		}
		if (m & FM_DF)
		{
			f0 = mul(mul(t.nl, rn), spot ? t.rl : rsq(t.nl, true));
			if ((m & FM_DF) == 2)
				f0 = neg_free(f0);
		}
		if (!attn)
			return f0;
		const k3& w = spot ? t.l : n;
		opnd p = mla(mla(mul(w.x, c(XKC_LDIR, i, 0)), w.y, c(XKC_LDIR, i, 1)), w.z, c(XKC_LDIR, i, 2));
		opnd on = v(OP_a32_vcmpz, VI, p, 0, 0, XVC_GT);
		if (!spot)
			on = v(OP_a32_vbic, VI, on, v(OP_a32_vcmpz, VI, t.nl, 0, 0, XVC_LT));
		p = mul(land(p, on), spot ? t.rl : rn);
		const opnd p2 = mul(p, p);
		opnd nu = mla(mla(dup(c(XKC_LATT, i, 0)), p, c(XKC_LATT, i, 1)), p2, c(XKC_LATT, i, 2)), de = dup(c(XKC_LK, i, 0));
		if (spot)
			de = mla(mla(de, t.l2, c(XKC_LK, i, 2)), mul(t.l2, t.rl), c(XKC_LK, i, 1));
		else
			de = mla(mla(de, p, c(XKC_LK, i, 1)), p2, c(XKC_LK, i, 2));
		nu = neg_free(nu);
		return mul(f0 ? mul(f0, nu) : nu, rcp(de));
	}
	//f times a word of the light , to an int (a nan adds nothing)
	opnd share_(const k_ar& r)
	{
		return v(OP_a32_vcvti, VI, r.a ? mul(r.a, r.b) : dup(r.b));
	}
#define share(...) share_(k_ar{ __VA_ARGS__ })
	//(v & m) | c , m from the 2 bits
	opnd mix(u32 m, u32 i, u32 p)
	{
		if (!m)
			return dup(c(p, i, 1), VI);
		const opnd x = need_clr(i);
		if (m == 3)
			return x;
		return lor(m == 1 ? v(OP_a32_vbici, VI, x, 0, 0, 0xFF000000) : land(x, imm(0xFF000000)), dup(c(p, i, 1), VI));
	}
	//times the material : a * m + (a > 127 ? m : 0) >> 8 for each byte , a in halves
	opnd times(const opnd a[2], opnd m)
	{
		opnd q[2];
		for (u32 h = 0; h < 2; h++)
		{
			const opnd mh = mk_sel(m, XS_LO + h);
			const opnd t = v(OP_a32_vand, DB, shr(a[h], 7, true, DB), mh);
			q[h] = v(OP_a32_vaddw, VH, v(OP_a32_vmull, VH, a[h], mh, 0, XVA_U), t, 0, XVA_U);
		}
		v2(OP_a32_vuzp, VB, q[0], q[1]);
		return q[1];
	}
	//.. a in one
	opnd timesq_(const k_ar& r)
	{
		const opnd a = r.a, m = r.b;
		const opnd t = v(OP_a32_vand, VB, shr(a, 7, true, VB), m);
		opnd q[2];
		for (u32 h = 0; h < 2; h++)
			q[h] = v(OP_a32_vaddw, VH, v(OP_a32_vmull, VH, mk_sel(a, XS_LO + h), mk_sel(m, XS_LO + h), 0, XVA_U), mk_sel(t, XS_LO + h), 0, XVA_U);
		v2(OP_a32_vuzp, VB, q[0], q[1]);
		return q[1];
	}
#define timesq(...) timesq_(k_ar{ __VA_ARGS__ })
	//what light x adds : 4 components , 0 : nothing
	void adds(u32 ch, u32 x, opnd o[4])
	{
		const xk_ch& h = k.ch[ch];
		const u32 on = l_on(h, x), i = ch << 3 | x;
		k_lt t = {};
		opnd fp = 0;
		for (u32 q = 0; q < 2; q++)
		{
			if (!(on >> q & 1))
				continue;
			const bool same = q && on & XK_LC && fmode(h, 0) == fmode(h, 1);
			if (!same)
				fp = factor(t, i, fmode(h, q), h.grey);
			if (h.grey && same)
				o[3] = o[0];
			else if (h.grey)
				o[q * 3] = share(fp, c(XKC_LGREY, i, 3));
			else
				for (u32 e = q ? 3 : 0; e < (q ? 4u : 3u); e++)
					o[e] = share(fp, c(XKC_LCOL, i, e));
		}
		if (h.grey && on & XK_LC)
			o[1] = o[2] = o[0];
	}
	//no light takes anything away , all of them grey : the sums as ints , to 255 , then the ambient on top
	opnd sum_grey(u32 ch)
	{
		const xk_ch& h = k.ch[ch];
		opnd a[2] = {};
		bool all = true;
		for (u32 x = 0; x < 8 && h.l[x]; x++)
			all = all && (!l_on(h, x) || (l_on(h, x) == 3 && fmode(h, 0) == fmode(h, 1)));
		for (u32 x = 0; x < 8 && h.l[x]; x++)
		{
			opnd o[4] = {};
			adds(ch, x, o);
			for (u32 q = 0; q < (all ? 1u : 2u); q++)
				if (o[q * 3])
					a[q] = a[q] ? v(OP_a32_vqadd, VI, a[q], o[q * 3]) : o[q * 3];
		}
		const opnd m = imm(255);
		for (u32 q = 0; q < 2; q++)
			a[q] = a[q] ? v(OP_a32_vmin, VI, a[q], m) : 0;
		opnd r = 0;
		if (a[0])
		{
			r = v(OP_a32_vsli, VI, a[0], a[0], 0, 8);
			r = v(OP_a32_vsli, VI, r, all ? r : a[0], 0, 16);
		}
		if (a[1])
			r = r ? v(OP_a32_vsli, VI, r, a[1], 0, 24) : shl(a[1], 24);
		return r;
	}
	//.. other colors : a sum for each component
	void sum_clr(u32 ch, opnd o[2])
	{
		const xk_ch& h = k.ch[ch];
		opnd a[4] = {};
		for (u32 x = 0; x < 8 && h.l[x]; x++)
		{
			opnd q[4] = {};
			adds(ch, x, q);
			for (u32 e = 0; e < 4; e++)
				if (q[e])
				{
					q[e] = v(OP_a32_vqmovn, DH, q[e]);
					a[e] = a[e] ? v(OP_a32_vqadd, DH, a[e], q[e]) : q[e];
				}
		}
		const opnd m = shr(imm(~0u, DH), 8, false, DH);
		for (u32 e = 0; e < 4; e++)
			a[e] = a[e] ? v(OP_a32_vmin, DH, a[e], m) : 0;
		for (u32 e = 0; e < 4; e += 2)
		{
			opnd& r = o[e / 2];
			if (a[e])
				r = a[e + 1] ? v(OP_a32_vsli, DH, a[e], a[e + 1], 0, 8) : a[e];
			else
				r = a[e + 1] ? shl(a[e + 1], 8, DH) : imm(0, DH);
		}
		v2(OP_a32_vzip, DH, o[0], o[1]);
	}
	//held to -256 .. 255 after every light , from the ambient on : r r r r g g g g , b b b b a a a a
	void sum_neg(u32 ch, opnd am, opnd o[2])
	{
		const xk_ch& h = k.ch[ch];
		opnd b[2] = { v(OP_a32_vmov, DB, mk_sel(am, XS_LO)), v(OP_a32_vmov, DB, mk_sel(am, XS_HI)) };
		v2(OP_a32_vuzp, DB, b[0], b[1]);
		v2(OP_a32_vuzp, DB, b[0], b[1]);
		opnd a[2] = { v(OP_a32_vmovl, VH, b[0], 0, 0, XVA_U), v(OP_a32_vmovl, VH, b[1], 0, 0, XVA_U) };
		//255 , -255 , -256
		const opnd ones = imm(~0u, VH), hi = shr(ones, 8, false, VH), lo = v(OP_a32_vneg, VH, hi), l1 = shl(ones, 8, VH);
		for (u32 x = 0; x < 8 && h.l[x]; x++)
		{
			opnd w[4] = {}, q[4] = {}, pr = 0;
			adds(ch, x, w);
			for (u32 e = 0; e < 4; e++)
				if (w[e])
					q[e] = e && w[e] == w[0] ? q[0] : v(OP_a32_vqmovn, DH, w[e]);
			for (u32 e = 0; e < 4; e += 2)
			{
				if (!q[e] && !q[e + 1])
					continue;
				//(two pairs of one factor are one)
				if (!e || !pr || q[2] != q[0] || q[3] != q[1])
				{
					pr = v(OP_a32_vins, VH, q[e] ? 0 : imm(0, VH), q[e] ? q[e] : q[e + 1], 0, q[e] ? 0u : 1u);
					if (q[e])
						pr = v(OP_a32_vins, VH, pr, q[e + 1] ? q[e + 1] : imm(0, DH), 0, 1);
					pr = v(OP_a32_vmax, VH, v(OP_a32_vmin, VH, pr, hi), lo);
				}
				opnd& r = a[e / 2];
				r = v(OP_a32_vadd, VH, r, pr);
				r = v(OP_a32_vmax, VH, v(OP_a32_vmin, VH, r, hi), l1);
			}
		}
		o[0] = v(OP_a32_vqmovn, DB, a[0], 0, 0, XVA_SU);
		o[1] = v(OP_a32_vqmovn, DB, a[1], 0, 0, XVA_SU);
		v2(OP_a32_vzip, DB, o[0], o[1]);
		v2(OP_a32_vzip, DB, o[0], o[1]);
	}
	//channel ch's words , r the low byte
	opnd need_lit(u32 ch)
	{
		if (lit[ch])
			return lit[ch];
		const xk_ch& h = k.ch[ch];
		if (!h.lit)
			return lit[ch] = mix(h.msrc, ch, XKC_MAT);
		bool on = false;
		for (u32 x = 0; x < 8 && h.l[x]; x++)
			on = on || l_on(h, x);
		opnd r;
		if (!on)
			r = timesq(mix(h.asrc & h.lit, ch, XKC_AMB), mix(h.msrc, ch, XKC_MAT));
		else if (l_neg(h))
		{
			opnd o[2];
			sum_neg(ch, mix(h.asrc & h.lit, ch, XKC_AMB), o);
			r = times(o, mix(h.msrc, ch, XKC_MAT));
		}
		else if (h.grey)
		{
			const opnd q = sum_grey(ch), a = mix(h.asrc & h.lit, ch, XKC_AMB);
			r = timesq(v(OP_a32_vqadd, VB, a, q, 0, XVA_U), mix(h.msrc, ch, XKC_MAT));
		}
		else
		{
			opnd o[2];
			sum_clr(ch, o);
			const opnd a = mix(h.asrc & h.lit, ch, XKC_AMB);
			o[0] = v(OP_a32_vqadd, DB, o[0], mk_sel(a, XS_LO), 0, XVA_U);
			o[1] = v(OP_a32_vqadd, DB, o[1], mk_sel(a, XS_HI), 0, XVA_U);
			r = times(o, mix(h.msrc, ch, XKC_MAT));
		}
		return lit[ch] = r;
	}

	//---- texcoords
	//r g b / 255
	k3 floats(opnd w)
	{
		opnd q = imm(0x3B000000);
		q = v(OP_a32_vorri, VI, q, 0, 0, 0x00800000);
		q = v(OP_a32_vorri, VI, q, 0, 0, 0x00008000);
		q = v(OP_a32_vorri, VI, q, 0, 0, 0x00000081);
		k3 o;
		o.x = mul(v(OP_a32_vcvtf, VF, byte(w, 0), 0, 0, XVA_U), q);
		o.y = mul(v(OP_a32_vcvtf, VF, byte(w, 8), 0, 0, XVA_U), q);
		o.z = mul(v(OP_a32_vcvtf, VF, byte(w, 16), 0, 0, XVA_U), q);
		return o;
	}
	k3 input(u32 r)
	{
		if (r >= 32)
		{
			if (r - 32 >= k.ncol)
				return { imm(0, VF), imm(0, VF), one() };
			if (!rd_cf[r - 32])
				cf[r - 32] = floats(need_lit(r - 32));
			rd_cf[r - 32] = true;
			return cf[r - 32];
		}
		if (!r)
			return need_pos();
		if (r == 1)
			return need_nrm();
		if (r >= 5 && r <= 12)
			return need_tex(r - 5);
		if (r != 2)
			return { imm(0, VF), imm(0, VF), imm(0, VF) };
		if (!rd_raw)
			raw = floats(need_clr(0));
		rd_raw = true;
		return raw;
	}
	//xc_tcv
	opnd tcw(opnd x, opnd l)
	{
		const opnd p = mul(x, l), nz = v(OP_a32_vcabs, VI, x, tc.eps, 0, XVC_GE), sg = shr(p, 31, true);
		opnd e = shr(shl(p, 1), 24);
		//the mantissa , ones' complement for a negative one
		opnd m = v(OP_a32_vorri, VI, v(OP_a32_vbici, VI, p, 0, 0, 0xFF000000), 0, 0, 0x00800000);
		m = v(OP_a32_veor, VI, m, sg);
		const opnd g = v(OP_a32_vmin, VI, v(OP_a32_vmax, VI, v(OP_a32_vsub, VI, e, tc.c136), tc.z), tc.c7);
		e = v(OP_a32_vsub, VI, v(OP_a32_vsub, VI, e, tc.c134), v(OP_a32_vmax, VI, g, tc.c1));
		m = v(OP_a32_vbici, VI, v(OP_a32_vshlv, VI, m, e), 0, 0, 0xF8000000);
		return land(v(OP_a32_vsli, VI, m, g, 0, 28), nz);
	}
	//texcoord i's words , its W
	void texgen(u32 i, opnd* os, opnd* ot, opnd* ow)
	{
		const xk_tg& t = k.tg[i];
		*ow = 0;
		if (t.kind == XG_ZERO || (t.kind == XG_CLR && t.row - 32u >= k.ncol))
		{
			*os = imm(0);
			*ot = imm(0);
			return;
		}
		k3 a = input(t.row);
		if (t.kind == XG_REG && !t.id)
		{
			const bool z1 = !(t.in & 1);
			const u32 nr = t.r3 ? 3 : 2;
			opnd r[3] = {}, m[4];
			if (t.in >= 2)
				midx(t.mofs, m);
			const u32 p = t.r3 ? XKC_TEXM3 : XKC_TEXM2;
			if (t.in < 2)
				ldm(at(p, i), nr * 2);
			for (u32 j = 0; j < nr; j++)
				r[j] = t.in >= 2 ? prow(m, j, a, z1) : row(p, i, j, a, z1);
			a = { r[0], r[1], r[2] };
		}
		bool z1 = t.kind == XG_CLR || t.id || !t.r3;
		if (t.kind == XG_REG && t.post)
		{
			if (t.post >= XG_PNQ)
			{
				if (z1)
				{
					const opnd r = rsq(add(mla(mul(a.x, a.x), a.y, a.y), one()));
					a = { mul(a.x, r), mul(a.y, r), r };
				}
				else
					a = mul3(a, rsq(dot(a, a)));
				z1 = false;
			}
			const bool q = tg_q(t);
			const u32 p = q ? XKC_POST3 : XKC_POST2;
			ldm(at(p, i), q ? 6 : 4);
			a = { row(p, i, 0, a, z1), row(p, i, 1, a, z1), q ? row(p, i, 2, a, z1) : 0 };
			z1 = !q;
		}
		if (!z1)
		{
			const opnd r = rcp(a.z);
			*ow = nnan(mul(iw, a.z));
			a.x = mul(a.x, r);
			a.y = mul(a.y, r);
		}
		//(more than two : not in registers all the time)
		if (!tc.z || k.nt > 2)
			tc = { imm(136), imm(134), imm(7), imm(1), imm(0), imm(0x35000000, VF) };
		*os = tcw(a.x, c(XKC_TSIZE, i, 0));
		*ot = tcw(a.y, c(XKC_TSIZE, i, 1));
	}

	//---- the packed vertices
	//n words of each from byte o on
	void put(const opnd* x, u32 n, u32 o)
	{
		const opnd l = mk_pool(nir_list(f, x, n));
		for (u32 i = 0; i < 4; i++)
			v(OP_a32_vstl, VI, l, ao, 0, XVM((s32)(i * k.vb + o), i));
	}
	void put_core(u32 i, u32 o)
	{
		const k_el e = el(k.clr[i], XKA_CLR + i);
		for (u32 j = 0; j < 4; j++)
			v(OP_a32_xst, T_NONE, v(OP_a32_xrev, T_I32, v(OP_a32_xld, T_I32, e.p[j], 0, 0, XVM(e.o - 4, 0))), ao, 0, XVM((s32)(j * k.vb + o), 0));
	}
	void all()
	{
		u32 bytes;
		np = xk_consts(&k, pc, &bytes);
		use_of(&k, &u);
		const u32 nt = k.nt, tw = k.nc == 2 ? 24 : 16;
		//the lists that are to come : xy z , color iw s t , the second color , the other texcoords and Ws
		ngrp = 2 + (k.nc == 2) + (k.qo ? (nt + 3) / 4 : 0) + (nt > 4 ? (nt + 1) / 2 : nt);
		arg(XK_AS, 16);
		opnd l[4], c1 = 0, xy, z;
		if (k.kd == XKK_POS)
		{
			ngrp = 0;
			position(&xy, &z);
			return;
		}
		ao = arg(XK_AO, 4 * k.vb);
		position(&xy, &z);
		l[0] = xy;
		l[1] = z;
		put(l, 2, 0);
		opnd c0 = 0;
		for (u32 i = 0; i < k.nc; i++)
		{
			opnd& o = i ? c1 : c0;
			if (i < k.ncol && u.core[i])
				put_core(i, i ? 16 : 8);
			else
				o = i < k.ncol ? need_lit(i) : imm(0);
		}
		if (!k.nc)
			c0 = imm(0);
		opnd st[16], w[8];
		for (u32 i = 0; i < nt; i++)
			texgen(i, &st[i * 2], &st[i * 2 + 1], &w[i]);
		//the words from 8 on : the color (or not) , 1/w , and the first texcoord if it's right behind them
		u32 n = 0, i0 = 0;
		if (c0)
			l[n++] = c0;
		l[n++] = iw;
		if (nt && k.nc < 2)
		{
			l[n++] = st[0];
			l[n++] = st[1];
			i0 = 1;
		}
		put(l, n, c0 ? 8 : 12);
		if (k.nc == 2)
		{
			n = 0;
			if (c1)
				l[n++] = c1;
			l[n++] = imm(0);
			put(l, n, c1 ? 16 : 20);
		}
		for (u32 i = i0; i < nt; i += n)
		{
			//(pairs , unless there are many)
			n = nt > 4 && i + 1 < nt ? 2 : 1;
			put(st + i * 2, n * 2, tw + i * 8);
		}
		if (!k.qo)
			return;
		opnd q[8];
		for (u32 i = 0; i < nt; i++)
			q[i] = w[i] ? w[i] : v(OP_a32_vmov, VI, iw);
		if (nt & 1)
			q[nt] = imm(0);
		for (u32 i = 0; i < nt; i += 4)
			put(q + i, nt - i >= 3 ? 4 : 2, tw + nt * 8 + i * 4);
	}
};

#undef v
#undef mul
#undef add
#undef fmax
#undef land
#undef lor
#undef mla
#undef share
#undef timesq

//what nothing uses goes (a z nobody reads) . a vldm stays whole
static void sweep(nfn& f)
{
	u8* use = (u8*)nir_scratch(f);
	xk_fill(use, 0, f.nn);
	auto look = [&](opnd o) {
		if (okind(o) == K_VAL)
			use[val_id(o)] = 1;
	};
	for (u32 i = f.nseq; i-- > 0;)
	{
		if (!(i & 15))
			xk_poll();
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		if (kOps[n.op].fl & OF_SIDE)
			use[id] = 1;
		//(a group is one behind the other : its last one is seen first)
		const u32 x = xvm_x(f.aux[id]);
		if (n.op == OP_a32_vldc && x && !use[id])
			for (u32 j = i; j-- > 0 && f.n[f.seq[j]].op == OP_a32_vldc && xvm_x(f.aux[f.seq[j]]) == x;)
				use[id] |= use[f.seq[j]];
		if (!use[id])
			continue;
		if (n.op == OP_a32_vldc && x && i && f.n[f.seq[i - 1]].op == OP_a32_vldc && xvm_x(f.aux[f.seq[i - 1]]) == x)
			use[f.seq[i - 1]] = 1;
		for (u32 k = 0; k < 3; k++)
			if (okind(n.a[k]) == K_POOL)
				for (u32 j = 0; j < list_len(f, pool_idx(n.a[k])); j++)
					look(list_at(f, pool_idx(n.a[k]), j));
			else if (n.a[k])
				look(n.a[k]);
	}
	u32 o = 0;
	for (u32 i = 0; i < f.nseq; i++)
	{
		if (!(i & 127))
			xk_poll();
		if (use[f.seq[i]])
			f.seq[o++] = f.seq[i];
	}
	f.nseq = f.b[0].seq_len = (u16)o;
}

void xk_gen(nfn& f, nir_arena* ar, const xk_key* k)
{
	xv_begin(f, ar);
	kgen g(f, k);
	g.all();
	nb_end(f);
	sweep(f);
}
