#pragma once
//which kernels a draw needs (xc.h) , built when something they were chosen from changes ; the draw
//
//texcoord i : a regular one or a color goes right to its words ; the q is 1 by what the matrices' rows hold , not only by the
//registers (a 3rd row of 0 0 0 1) , so most draws have no W . the values the choice looks at are watched (xs_rows) ;
//the matrices themselves are read when the kernels run
//
//three kinds of change : what a kernel is chosen by (the vertex's format , the counts , the channels' and texgens' controls ,
//what kind of matrix a row is) builds the list again ; matrix indices , colors , texture sizes only go into its steps
//(xc_fix) ; the scissor and the like only into the tests (xc_tests)

#define XC_STEPS 128
static xc_st xl_draw[XC_STEPS], xl_full[XC_STEPS], xl_pos_rd[4], xl_sc[4], xl_sa[32];
static u32 st_n;//steps in the list that's being built
static xc_st* st_l;
static bool xl_full_ok;
static const f32 xc_id[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
//a value for a whole draw (xf.cpp : stale) : color 0 , normal , texcoords
static u32 xc_sclr;
alignas(16) static f32 xc_sv[9][4];

//where an attribute is
struct xc_at_t
{
	const vtx_op* op;//0 : not in the vertex
	u32 ofs;//bytes from the vertex's start
};
static struct
{
	xc_at_t pos, nrm, clr[2], tex[8];
	u32 mofs[8];//texture matrix indices
} xa;
//arrays in use : the steps w/ their address in it , looked at again when a base or stride moves
struct xc_arr
{
	xc_st* st;
	u32 arr, sub, max, size;//max : the last index there can be
	bool ptr;//by xr_res
};
static xc_arr xr_l[80];
static u32 xr_n;

//steps w/ something of the state in them that doesn't choose a kernel
enum
{
	FX_TEX,//texcoord i's matrices and size
	FX_MAT,//channel i's material , the part that isn't the vertex's
	FX_AMB,//its ambient
	FX_LIGHT,//a light's color , i : the light | the color's (8) | the alpha's (16)
	FX_EYE,//the position matrix
	FX_NRM
};
struct xc_fix
{
	xc_st* st;
	u32 k, i;
};
static xc_fix fx_l[64];
static u32 fx_n;
static void fx_set(const xc_fix* f);
static void fx_add(xc_st* q, u32 k, u32 i)
{
	const xc_fix f = { q, k, i };
	fx_set(&f);
	//(the clipper's list is made again)
	if (st_l != xl_draw)
		return;
	verify(fx_n < sizeof(fx_l) / sizeof(fx_l[0]));
	fx_l[fx_n++] = f;
}

#define XO_BP 21//xc_bp_n
static struct
{
	//the key
	bool ok;
	const vtx_plan* p;
	u32 build, seq, gen, arr;
	u32 bp[XO_BP];
	u32 rg[21];//xf regs the kernels are chosen by
	u32 cd;//clip_dis()
	//the draw's
	u32 nt, nc, flags, cnt;
	xc_pos_fn* pos;
	bool rd;//positions through a reader
	u32 pm;//position index mode , for the skipped ones
	u32 pofs;
	u32 psz, ln;//bytes of the position in the vertex , a list's window (vertices)
	xc_find_fn* find;
	bool rec;//its triangles can be in records of 8 (xc_rec.h)
	u32 emb[8], nemb;//emboss texgens
	u32 nk;//texcoords in xt_k
	u32 xrn;//arrays before the clipper's
	bool c1;//at_ok of color 1 : the one that is in no list but the draw's steps
} xo;
static bool xs_new = true;//written (xf_changed) : something in xs_rows
static u64 xs_rows;//texture matrix rows whose values were looked at
static void x1_mem(u32 a, u32 n);//xc_one.h
//(xf_changed)
static void xc_mem(u32 addr, u32 n)
{
	x1_mem(addr, n);
	if (addr >= 0x100)
		return;
	u32 a = addr / 4, b = (addr + n + 3) / 4;
	b = b > 64 ? 64 : b;
	u64 m = (b - a >= 64 ? ~0ull : (1ull << (b - a)) - 1) << a;
	xs_new = xs_new || (m & xs_rows);
}

static xc_st* st_add(xc_fn* f)
{
	verify(st_n < XC_STEPS - 1);
	xc_st* q = &st_l[st_n++];
	memset(q, 0, sizeof(*q));
	q->fn = f;
	q->skip = 1;
	q->vb = xe.vb;
	q->tm = q->pm = xc_id;
	q->in = xb_pos;
	return q;
}

static bool arr_ok(const xc_arr* a)
{
	return (gx_cpr.array_base[a->arr] & GX_PA_MASK) + a->max * gx_cpr.array_stride[a->arr] + a->size <= RAM_SIZE;
}
//no index can take attribute t past the end of ram
static bool at_ok(const xc_at_t& t)
{
	const vtx_op* p = t.op;
	if (!p || p->mode == GX_VA_DIRECT)
		return true;
	//(rd_add's)
	const xc_arr a = { 0, p->arr, 0, p->mode == GX_VA_INDEX8 ? 0xFFu : 0xFFFFu, p->nidx == 3 ? 3u * p->csz : p->kind == VOP_CLR ? p->csz
	                                                                                                                            : (u32)p->cnt * p->csz,
	                   false };
	return arr_ok(&a);
}
static void arr_set(const xc_arr* a)
{
	u32 b = gx_cpr.array_base[a->arr], sd = gx_cpr.array_stride[a->arr];
	a->st->stride = sd;
	if (a->ptr)
		a->st->m = b + a->sub;
	else
		a->st->a = gptr(b & GX_PA_MASK, 0) - a->sub;
}
//a reader's array , bytes : of the element (from sub on)
static void arr_add(xc_st* q, const vtx_op* o, u32 sub, u32 bytes, bool ptr)
{
	verify(xr_n < sizeof(xr_l) / sizeof(xr_l[0]));
	xc_arr* a = &xr_l[xr_n++];
	*a = { q, o->arr, sub, o->mode == GX_VA_INDEX8 ? 0xFFu : 0xFFFFu, sub + bytes, ptr };
	arr_set(a);
}

//a reader of attribute t , vector v (nbt) , to out
static void rd_add(const xc_at_t& t, u32 v, void* out)
{
	const vtx_op* o = t.op;
	const bool clr = o->kind == VOP_CLR, idx3 = o->nidx == 3;
	const u32 n = clr ? 1 : o->cnt == 9 ? 3
	                                    : o->cnt,
	          sub = clr ? 0 : v * 3 * o->csz;
	u32 m = o->mode == GX_VA_DIRECT ? XM_DIR : o->mode == GX_VA_INDEX8 ? XM_I8
	                                                                   : XM_I16;
	u32 ofs = t.ofs + (m == XM_DIR ? sub : idx3 ? v * (m == XM_I8 ? 1 : 2)
	                                            : 0);
	if (m != XM_DIR)
	{
		xc_arr a = { 0, o->arr, 0, m == XM_I8 ? 0xFFu : 0xFFFFu, idx3 ? sub + 3u * o->csz : clr ? o->csz
		                                                                                        : (u32)o->cnt * o->csz,
		             false };
		if (!arr_ok(&a))
		{
			//some of it can be out of ram : a look at each one . (an nbt of one index is there as a whole or not at all)
			xc_st* q = st_add(xr_res);
			q->ofs = ofs;
			q->c = m == XM_I8 ? 1 : 2;
			q->wq = idx3 ? 3u * o->csz : a.size;
			arr_add(q, o, idx3 ? sub : 0, q->wq, true);
			xc_st* r = st_add(clr ? xt_clr[XM_PTR][o->fmt > 5 ? 5 : o->fmt] : xt_vec[XM_PTR][o->fmt > 4 ? 4 : o->fmt][n - 1]);
			r->sub = idx3 ? 0 : sub;
			r->k = o->scale;
			r->z = o->kind == VOP_TEX ? 1 : 0;
			r->out = out;
			return;
		}
	}
	xc_st* q = st_add(clr ? xt_clr[m][o->fmt > 5 ? 5 : o->fmt] : xt_vec[m][o->fmt > 4 ? 4 : o->fmt][n - 1]);
	q->ofs = ofs;
	q->k = o->scale;
	q->z = o->kind == VOP_TEX ? 1 : 0;
	q->out = out;
	if (m != XM_DIR)
		arr_add(q, o, sub, (u32)(clr ? o->csz : n * o->csz), false);
}
static void fill_add(const void* in, void* out, bool clr)
{
	xc_st* q = st_add(clr ? xr_fillc : xr_fill3);
	q->in = in;
	q->out = out;
}

//what is in the buffers by now
static struct
{
	u32 rd;//bit 0 pos , 1 nrm , 2 bin , 3 tan , 4 , 5 clr , 6 zero , 8 + i tex
	bool eye, n, bt;
	u32 lit;//xb_lit
	u32 cf;//bit c : xb_cf[c] from xb_lit[c]
	bool raw;//xb_cr
} xh;
alignas(16) static xc_v3 xb_zero[XC_BLK], xb_cr[XC_BLK];

static void need_pos()
{
	if (xh.rd & 1)
		return;
	xh.rd |= 1;
	if (xa.pos.op)
		rd_add(xa.pos, 0, xb_pos);
	else
		fill_add(xb_zero, xb_pos, false);
}
//v : 0 normal , 1 binormal , 2 tangent
static xc_v3* need_nbt(u32 v)
{
	xc_v3* o = v == 0 ? xb_nrm : v == 1 ? xb_bin
	                                    : xb_tan;
	if (xh.rd >> (1 + v) & 1)
		return o;
	xh.rd |= 2u << v;
	if (xa.nrm.op && (!v || xa.nrm.op->cnt == 9))
		rd_add(xa.nrm, v, o);
	else
		fill_add(v ? xb_zero[0][0] : xc_sv[8], o, false);
	return o;
}
static xc_v3* need_tex(u32 i)
{
	if (xh.rd >> (8 + i) & 1)
		return xb_tex[i];
	xh.rd |= 0x100u << i;
	if (xa.tex[i].op)
		rd_add(xa.tex[i], 0, xb_tex[i]);
	else
		fill_add(xc_sv[i], xb_tex[i], false);
	return xb_tex[i];
}
static u32* need_clr(u32 c)
{
	static const u32 none = 0;
	if (xh.rd >> (4 + c) & 1)
		return xb_clr[c];
	xh.rd |= 0x10u << c;
	if (xa.clr[c].op)
		rd_add(xa.clr[c], 0, xb_clr[c]);
	else
		fill_add(c ? &none : &xc_sclr, xb_clr[c], true);
	return xb_clr[c];
}

static const f32* xf_p(u32 a)
{
	return (const f32*)&gx_xf.mem[a];
}
static void need_eye()
{
	if (xh.eye)
		return;
	xh.eye = true;
	need_pos();
	xc_st* q = st_add(xt_lpos[VCD_PNMTXIDX(d.vcd_lo)]);
	fx_add(q, FX_EYE, 0);
	q->out = xb_eye;
}
static void nrm_add(xc_v3* in, xc_v3* out, bool len)
{
	xc_st* q = st_add(xt_lnrm[VCD_PNMTXIDX(d.vcd_lo)][len]);
	q->in = in;
	fx_add(q, FX_NRM, 0);
	q->out = out;
}
static void need_nbt_eye(bool bt)
{
	bool& h = bt ? xh.bt : xh.n;
	if (h)
		return;
	h = true;
	if (!bt)
	{
		nrm_add(need_nbt(0), xb_n, true);
		return;
	}
	nrm_add(need_nbt(1), xb_bt, false);
	nrm_add(need_nbt(2), xb_tt, false);
}

//a register color , r the low byte
static u32 rc(const u8* c)
{
	u32 v;
	memcpy(&v, c, 4);
	return v;
}
//channel c's material : which bits are the vertex's , the rest
static void mat_of(u32 c, u32* m, u32* k)
{
	*m = (d.cctl[c][0] & CC_MATSRC ? 0xFFFFFFu : 0) | (d.cctl[c][1] & CC_MATSRC ? 0xFF000000u : 0);
	*k = rc(d.mat[c]) & ~*m;
}
//its ambient , 255 for what isn't lit
static void amb_of(u32 c, u32* m, u32* k)
{
	*m = *k = 0;
	for (u32 i = 0; i < 2; i++)
	{
		const u32 ctl = d.cctl[c][i], b = i ? 0xFF000000u : 0xFFFFFFu;
		if (!(ctl & CC_LIGHT))
			*k |= b;
		else if (ctl & CC_AMBSRC)
			*m |= b;
		else
			*k |= rc(d.amb[c]) & b;
	}
}
//channel c to xb_lit
static void need_lit(u32 c)
{
	if (xh.lit >> c & 1)
		return;
	xh.lit |= 1u << c;
	const u32 ctl[2] = { d.cctl[c][0], d.cctl[c][1] };
	u32 m, k;
	mat_of(c, &m, &k);
	xc_st* q;
	if (!((ctl[0] | ctl[1]) & CC_LIGHT))
	{
		u32* in = m ? need_clr(c) : xb_clr[c];
		q = st_add(xc_mix);
		q->in = in;
		q->m = m;
		fx_add(q, FX_MAT, c);
		q->out = xb_lit[c];
		return;
	}
	u32 am, ak;
	amb_of(c, &am, &ak);
	bool eye = false, n = false;
	for (u32 i = 0; i < 2; i++)
	{
		if (!(ctl[i] & CC_LIGHT) || !CC_LMASK(ctl[i]))
			continue;
		eye = eye || (CC_DIFF(ctl[i]) || ctl[i] & CC_ATTN);
		n = n || CC_DIFF(ctl[i]) || ((ctl[i] & CC_ATTN) && !(ctl[i] & CC_SPOT));
	}
	if (am | m)
		need_clr(c);
	if (eye)
		need_eye();
	if (n)
		need_nbt_eye(false);
	q = st_add(xl_amb);
	q->in = xb_clr[c];
	q->m = am;
	fx_add(q, FX_AMB, c);
	u32 lm[2] = { ctl[0] & CC_LIGHT ? CC_LMASK(ctl[0]) : 0, ctl[1] & CC_LIGHT ? CC_LMASK(ctl[1]) : 0 };
	bool same = CC_FMODE(ctl[0]) == CC_FMODE(ctl[1]);
	for (u32 l = 0; l < 8; l++)
		for (u32 i = 0; i < 2; i++)
		{
			//the color's and the alpha's in one when it's the same factor
			bool rgb = i == 0, a = i == 1 && !(same && (lm[0] >> l & 1));
			if (!(lm[i] >> l & 1) || (i && !a))
				continue;
			a = a || (same && (lm[1] >> l & 1));
			u32 df = CC_DIFF(ctl[i]);
			q = st_add(xt_light[df == 3 ? 1 : df][ctl[i] >> 9 & 3]);
			q->lt = &d.lt[l];
			fx_add(q, FX_LIGHT, l | (u32)rgb << 3 | (u32)a << 4);
		}
	q = st_add(xl_mat);
	q->in = xb_clr[c];
	q->m = m;
	fx_add(q, FX_MAT, c);
	q->out = xb_lit[c];
}
static xc_v3* need_cf(u32 c)
{
	if (xh.cf >> c & 1)
		return xb_cf[c];
	xh.cf |= 1u << c;
	need_lit(c);
	xc_st* q = st_add(xc_cfl);
	q->in = xb_lit[c];
	q->out = xb_cf[c];
	return xb_cf[c];
}

//a regular texgen's way : its input , matrix
struct xc_tg
{
	const xc_v3* in;
	u32 row;//what it comes from (TG_ROW) , ~0u : zeros
	u32 IN;//xc_tgen's
	bool r3;
	const f32* tm;
	u32 mofs, zm;
	bool id;//s t q come out as a b 1
	bool q1;
};
static bool row_is(const f32* m, f32 a, f32 b, f32 c, f32 e)
{
	return m[0] == a && m[1] == b && m[2] == c && m[3] == e;
}
static void tg_reg(u32 i, u32 tg, xc_tg* t)
{
	u32 r = TG_ROW(tg), mi = (i < 4 ? d.midx_a >> (6 + i * 6) : d.midx_b >> ((i - 4) * 6)) & 63;
	bool abc = (tg & TG_ABC1) && r < 5;
	//past the last source : 0 0 , the 3rd is 1 or 0
	if (r > 12)
		abc = tg & TG_ABC1;
	t->row = r;
	t->IN = abc;
	t->zm = abc ? ~0u : 0;
	t->r3 = tg & TG_STQ;
	t->tm = xf_p(mi * 4);
	t->mofs = xa.mofs[i];
	t->id = false;
	t->q1 = !t->r3;
	if (VCD_TEXMTXIDX(d.vcd_lo, i))
	{
		t->IN = 2;
		return;
	}
	xs_rows |= 7ull << mi;
	if (t->r3 && row_is(t->tm + 8, 0, 0, 0, 1))
	{
		t->r3 = false;
		t->q1 = true;
	}
	t->id = t->q1 && row_is(t->tm, 1, 0, 0, 0) && row_is(t->tm + 4, 0, 1, 0, 0);
}
static const xc_v3* tg_in(const xc_tg* t)
{
	u32 r = t->row;
	if (r == 0)
	{
		need_pos();
		return xb_pos;
	}
	if (r == 1)
		return need_nbt(0);
	if (r == 3 || r == 4)
		return need_nbt(r - 2);
	if (r >= 5 && r <= 12)
		return need_tex(r - 5);
	if (r != 2)
		return xb_zero;
	//the vertex's color
	if (!xh.raw)
	{
		xh.raw = true;
		u32* in = need_clr(0);
		xc_st* q = st_add(xc_cfl);
		q->in = in;
		q->out = xb_cr;
	}
	return xb_cr;
}

//texcoord i : what it is
enum
{
	TK_ZERO,
	TK_CLR,
	TK_REG,
	TK_EMB
};
struct xc_tk
{
	u32 kind, clr;
	xc_tg t;
	u32 post;//P_*
	const f32* pm;
	const xf_light* lt;
	bool q1;
	//what its kernel is chosen by , but for the registers
	u32 kind_of() const
	{
		return post | (u32)q1 << 4 | (u32)t.r3 << 5 | (u32)t.id << 6;
	}
};
static xc_tk xt_k[8];
static void tk_get(u32 i)
{
	const u32 *emb = xo.emb, k = xo.nemb;
	xc_tk* o = &xt_k[i];
	memset(o, 0, sizeof(*o));
	o->kind = TK_ZERO;
	o->q1 = true;
	o->pm = xc_id;
	const u32 nx = xf_st.ntex;
	if (i >= nx)
		return;
	u32 s = i;
	if (i >= nx - k)
	{
		//emboss j shows here (xf.cpp : texgen)
		u32 j = i - (nx - k);
		o->kind = TK_EMB;
		o->lt = &d.lt[TG_EMB_LIGHT(d.tg[emb[0] + j])];
		s = TG_EMB_SRC(d.tg[emb[j]]);
	}
	u32 tg = d.tg[s], ty = TG_TYPE(tg);
	const bool e = o->kind == TK_EMB;
	if (ty == 1)
		tg &= ~(TG_STQ | TG_ABC1);
	if (e && s >= nx)
		tg = 31 << 7;//zeros
	if ((ty == 2 || ty == 3) && s < nx)
	{
		o->clr = ty - 2;
		o->t.id = true;
		o->t.tm = xc_id;
		//(a channel that isn't there is 0)
		o->t.row = o->clr < xf_st.ncol ? 32 + o->clr : ~0u;
		if (!e)
			o->kind = o->clr < xf_st.ncol ? TK_CLR : TK_ZERO;
		return;
	}
	if (e && s >= nx)
	{
		o->t.id = true;
		o->t.tm = xc_id;
		o->t.row = ~0u;
		return;
	}
	tg_reg(s, tg, &o->t);
	if (e)
		return;
	o->kind = TK_REG;
	o->q1 = o->t.q1;
	if (!d.dual || (d.post_id >> i & 1))
		return;
	const f32* pm = o->pm = xf_p(XF_POST_MTX + PT_MTX(d.post[i]) * 4);
	bool nm = d.post[i] & PT_NORM, q1 = row_is(pm + 8, 0, 0, 0, 1) || (!nm && o->t.q1 && pm[8] == 0 && pm[9] == 0 && pm[10] + pm[11] == 1);
	o->post = nm ? (q1 ? P_NQ1 : P_NQ) : (q1 ? P_Q1 : P_Q);
	o->q1 = q1;
	o->t.id = false;
}

static void tk_size(xc_st* q, u32 i)
{
	q->n[0] = (f32)((gx_bp.bp[BP_TC_SCALE + i * 2] & 0xFFFF) + 1);
	q->n[1] = (f32)((gx_bp.bp[BP_TC_SCALE + i * 2 + 1] & 0xFFFF) + 1);
}
//texcoord i's step , out : for the clipper
static void tk_add(u32 i, bool out, u32 tw)
{
	const xc_tk* k = &xt_k[i];
	const xc_v3* in = xb_zero;
	if (k->t.row >= 32 && k->t.row != ~0u)
		in = need_cf(k->t.row - 32);
	else if (k->kind != TK_ZERO && k->t.row != ~0u)
		in = tg_in(&k->t);
	if (k->kind == TK_EMB)
	{
		need_eye();
		need_nbt_eye(true);
	}
	xc_fn* f = k->kind == TK_ZERO ? xt_tzero[out] : k->kind == TK_EMB              ? xt_temb[k->t.IN][out]
	                                                : k->kind == TK_CLR || k->t.id ? xt_tid[out]
	                                                                               : xt_tgen[k->t.IN][k->t.r3][out][k->post];
	xc_st* q = st_add(f);
	q->in = in;
	q->wo = (tw + i * 2) * 4;
	q->wq = (tw + xo.nt * 2 + i) * 4;
	fx_add(q, FX_TEX, i);
	q->mofs = k->t.mofs;
	q->zm = k->t.zm;
	q->lt = k->lt;
	q->out = xb_out[i];
	if (out || !(xo.flags & SUC_QO) || !k->q1)
		return;
	q = st_add(xc_w1);
	q->wq = (tw + xo.nt * 2 + i) * 4;
}

static void fx_set(const xc_fix* f)
{
	xc_st* q = f->st;
	const u32 i = f->i;
	u32 m;
	switch (f->k)
	{
	case FX_TEX:
		q->tm = xt_k[i].t.tm ? xt_k[i].t.tm : xc_id;
		q->pm = xt_k[i].pm;
		tk_size(q, i);
		break;
	case FX_MAT:
		mat_of(i, &m, &q->c);
		break;
	case FX_AMB:
		amb_of(i, &m, &q->c);
		break;
	case FX_LIGHT: {
		const f32* c = d.lt[i & 7].c;
		for (u32 e = 0; e < 4; e++)
			q->lc[e] = i >> (e < 3 ? 3 : 4) & 1 ? c[e] : 0;
		break;
	}
	case FX_EYE:
		q->tm = xf_p(XF_POS_MTX + (d.midx_a & 63) * 4);
		break;
	case FX_NRM:
		q->tm = xf_p(XF_NRM_MTX + (d.midx_a & 31) * 3);
		break;
	}
}

//the most common draws in one kernel (xc_fuse)
static bool fuse()
{
	u32 nt = xo.nt;
	if (xo.nc != 1 || !xf_st.ncol || !nt || nt > 2 || xo.flags)
		return false;
	bool id = true, rt = true;
	for (u32 i = 0; i < nt; i++)
	{
		const xc_tk* k = &xt_k[i];
		if (k->kind != TK_REG || k->post || k->t.IN || !k->q1)
			return false;
		id = id && k->t.id;
		const vtx_op* o = k->t.row >= 5 && k->t.row <= 12 ? xa.tex[k->t.row - 5].op : 0;
		rt = rt && o && o->mode == GX_VA_DIRECT && o->fmt >= GX_F_F32 && o->cnt == 2;
	}
	u32 m, c;
	mat_of(0, &m, &c);
	bool lit = (d.cctl[0][0] | d.cctl[0][1]) & CC_LIGHT;
	const vtx_op* o = xa.clr[0].op;
	bool rcl = !lit && m && o && o->mode == GX_VA_DIRECT && o->fmt >= GX_C_RGBA8888;
	const u32* in = xb_clr[0];
	if (lit)
	{
		need_lit(0);
		in = xb_lit[0];
		m = ~0u;
	}
	else if (m && !rcl)
		need_clr(0);
	const xc_v3* ti[2] = { 0, 0 };
	for (u32 i = 0; i < nt && !rt; i++)
		ti[i] = tg_in(&xt_k[i].t);
	for (u32 i = 0; i < nt; i++)
	{
		const xc_tk* k = &xt_k[i];
		xc_st* q = st_add(xt_fuse[rcl][nt - 1][rt][id]);
		q->skip = nt;
		q->in = in;
		q->m = m;
		if (!lit)
			fx_add(q, FX_MAT, 0);
		q->sub = xa.clr[0].ofs;
		q->a = (const u8*)ti[i];
		q->ofs = rt ? xa.tex[k->t.row - 5].ofs : 0;
		fx_add(q, FX_TEX, i);
	}
	return true;
}

static void list_end()
{
	st_l[st_n].fn = 0;
}

//the draw's steps
static void draw_steps()
{
	st_l = xl_draw;
	st_n = 0;
	xh = {};
	const u32 nc = xo.nc, nt = xo.nt, tw = nc == 2 ? 6 : 4;
	if (fuse())
	{
		list_end();
		return;
	}
	for (u32 c = 0; c < nc; c++)
	{
		const u32 wo = c ? 16 : 8;
		u32 m = 0, k = 0;
		bool mat = false;
		const u32* in = xb_clr[c];
		if (c < xf_st.ncol)
		{
			if ((d.cctl[c][0] | d.cctl[c][1]) & CC_LIGHT)
			{
				need_lit(c);
				in = xb_lit[c];
				m = ~0u;
			}
			else
			{
				mat_of(c, &m, &k);
				mat = true;
				if (m)
					need_clr(c);
			}
		}
		xc_st* q = st_add(m ? xc_clr : xc_word);
		q->in = in;
		q->wo = wo;
		q->m = m;
		if (mat)
			fx_add(q, FX_MAT, c);
		if (c)
			st_add(xc_word)->wo = 20;
	}
	for (u32 i = 0; i < nt; i++)
		tk_add(i, false, tw);
	if (xo.flags & SUC_QO && nt & 1)
		st_add(xc_word)->wo = (tw + nt * 3) * 4;
	//(a vertex w/ nothing but its position has no steps)
	list_end();
}

//the clipper's : only when a triangle of the state is
static const xc_st* xc_fsteps()
{
	if (xl_full_ok)
		return xl_full;
	xl_full_ok = true;
	xr_n = xo.xrn;
	st_l = xl_full;
	st_n = 0;
	xh = {};
	for (u32 c = 0; c < xf_st.ncol; c++)
		need_lit(c);
	for (u32 i = 0; i < xf_st.ntex; i++)
		tk_add(i, true, 0);
	list_end();
	return xl_full;
}

//a reader alone
static void one_reader(xc_st* l, u32 n, const xc_at_t& t, u32 v, void* out)
{
	st_l = l;
	st_n = n;
	rd_add(t, v, out);
	list_end();
}

//the bp regs in the key : counts , the tests' , sizes
static u32 xc_bp_n(u32 i)
{
	static const u8 r[5] = { BP_GENMODE, BP_SCISSOR_TL, BP_SCISSOR_BR, BP_SCISSOR_OFS, BP_PE_CTRL };
	return i < 5 ? r[i] : BP_TC_SCALE + i - 5;
}

//texture sizes , for the clipped vertices
static void xc_sizes()
{
	for (u32 i = 0; i < 16; i++)
		xp.n[i / 4][i & 3] = (f32)((gx_bp.bp[BP_TC_SCALE + i] & 0xFFFF) + 1);
}
//what the triangles' tests take
static void xc_tests()
{
	gx_rs* rs = &xg.rs;
	gx_rs_setup(rs, &gx_bp);
	for (u32 i = 0; i < 4; i++)
	{
		u32 y = i & 1;
		s32 of = (y ? rs->ofs_y : rs->ofs_x) + 22, aa = rs->aa;
		xg.lo_b[i] = (s16)(of + aa);
		xg.hi_b[i] = (s16)(of - aa);
		xg.lo[i] = (s16)(y ? rs->sc_y0 : rs->sc_x0);
		xg.hi[i] = (s16)(y ? rs->sc_y1 : rs->sc_x1);
		xg.sh[i] = y ? GX_TILES_X : 1;
	}
	xg.rk = false;
	//(the core's box has no samples past the pixel ; above line 32 a prim is what stops an older core , COMMANDS.md 5.4.2)
	xo.rec = !rs->aa && rs->sc_y1 >= GX_TILE;
	xg.lim = rs->by0 <= GX_SC_LIM && rs->by1 >= GX_SC_LIM;
	u32 cd = xo.cd = clip_dis();
	xg.oc = cd & 1 ? 0 : XC_OC;
	xg.rj = cd & 2 ? 0 : ~0u;
}

//xf regs the kernels are chosen by (the vertex's format is the plan's)
static void xc_regs(u32 r[21])
{
	memcpy(r, d.cctl, 16);
	r[4] = xf_st.ncol | xf_st.ntex << 4 | (u32)d.dual << 8 | (u32)d.ortho << 9;
	memcpy(r + 5, d.tg, 32);
	memcpy(r + 13, d.post, 32);
}
//the xf's state changed : into the steps , false : other kernels
static bool xc_patch()
{
	u32 r[21];
	xc_regs(r);
	if (memcmp(r, xo.rg, sizeof(r)))
		return false;
	xs_new = false;
	xs_rows = 0;
	for (u32 i = 0; i < xo.nk; i++)
	{
		const u32 k = xt_k[i].kind_of();
		tk_get(i);
		if (xt_k[i].kind_of() != k)
			return false;
	}
	xl_full_ok = false;
	for (u32 i = 0; i < fx_n; i++)
		fx_set(&fx_l[i]);
	if (xo.cd != clip_dis())
		xc_tests();
	return true;
}

static __attribute__((noinline)) void xc_build(const vtx_plan* p)
{
	xo.p = p;
	xo.build = p->build;
	xo.arr = gx_cpr.arr_gen;
	xs_new = false;
	xs_rows = 0;
	xr_n = 0;
	fx_n = 0;
	xl_full_ok = false;
	xc_regs(xo.rg);
	//the vertex
	xa = {};
	u32 ofs = 0;
	for (u32 i = 0; i < p->nops; i++)
	{
		const vtx_op* o = &p->op[i];
		const xc_at_t t = { o, ofs };
		if (o->kind == VOP_TEXMTX)
			xa.mofs[o->slot] = ofs;
		else if (o->kind == VOP_POS)
			xa.pos = t;
		else if (o->kind == VOP_NRM)
			xa.nrm = t;
		else if (o->kind == VOP_CLR)
			xa.clr[o->slot] = t;
		else if (o->kind == VOP_TEX)
			xa.tex[o->slot] = t;
		ofs += vtx_op_size(o);
	}
	xe.sz = p->size;
	//the output
	u32 gm = gx_bp.bp[BP_GENMODE], nt = gm & 15, nc = gm >> 4 & 7;
	xo.nt = nt = nt < 8 ? nt : 8;
	xo.nc = nc = nc < 2 ? nc : 2;
	xo.nemb = 0;
	for (u32 i = 0; i < xf_st.ntex; i++)
		if (TG_TYPE(d.tg[i]) == 1)
			xo.emb[xo.nemb++] = i;
	xo.flags = 0;
	xo.nk = nt > xf_st.ntex ? nt : xf_st.ntex;
	for (u32 i = 0; i < xo.nk; i++)
	{
		tk_get(i);
		xo.flags |= i < nt && !xt_k[i].q1 ? SUC_QO : 0;
	}
	const suc_draw sd = { nc, nt, xo.flags, 0, 0 };
	xo.cnt = nt | nc << 4;
	xe.vw = suc_vwords(&sd);
	xe.vb = xe.vw * 4;
	xp.nc = nc;
	xp.nt = nt;
	xp.qo = xo.flags;
	xc_sizes();
	//(made when they're wanted : a draw through its own kernel has none)
	xc_steps = 0;
	//positions
	const vtx_op* o = xa.pos.op;
	xo.rd = !(o && o->mode == GX_VA_DIRECT && o->fmt >= GX_F_F32 && o->cnt == 3);
	xo.pos = xt_pos[d.ortho][VCD_PNMTXIDX(d.vcd_lo)][!xo.rd];
	xo.pofs = xa.pos.ofs;
	xo.pm = o ? o->mode : 0;
	//lists : what the prims and vertices of a window need must be there at once
	xo.psz = o ? vtx_op_size(o) : 0;
	u32 k = xo.psz == 12 ? XQ_F3 : xo.psz < 4 ? XQ_B
	                                          : XQ_W2;
	if (xo.pm > GX_VA_DIRECT)
		k = xo.pm == GX_VA_INDEX8 ? XQ_I8 : XQ_I16;
	else if (xo.psz == 12 && xe.sz == 36)
		k = XQ_K_N;
	xo.find = o ? xt_find[k] : 0;
	xo.ln = (GX_CS_ROOM - 4) / (xe.vw + 2);
	xo.ln = xo.ln < XQ_N ? xo.ln / 12 * 12 : XQ_N;
	if (xo.rd)
	{
		st_l = xl_pos_rd;
		st_n = 0;
		xh = {};
		need_pos();
		list_end();
	}
	//what later draws may want of the vertices
	xl_sc[0].fn = xl_sa[0].fn = 0;
	if (xa.clr[0].op)
		one_reader(xl_sc, 0, xa.clr[0], 0, xb_clr[0]);
	st_n = 0;
	if (xa.nrm.op)
		one_reader(xl_sa, 0, xa.nrm, 0, xb_nrm);
	for (u32 i = 0; i < 8; i++)
		if (xa.tex[i].op)
			one_reader(xl_sa, st_l == xl_sa ? st_n : 0, xa.tex[i], 0, xb_tex[i]);
	xo.xrn = xr_n;
	xo.c1 = at_ok(xa.clr[1]);
	xc_tests();
}
//the draw's steps , for the state as it is now (what changes later : fx_l , xr_l)
static __attribute__((noinline)) void xc_dbuild()
{
	xr_n = xo.xrn;
	draw_steps();
	xo.xrn = xr_n;
	//(its arrays were behind the ones there)
	xl_full_ok = false;
	xc_steps = xl_draw;
}
static const xc_st* xc_dsteps()
{
	if (__builtin_expect(!xc_steps, 0))
		xc_dbuild();
	return xc_steps;
}

#include "xc_one.h"
//the state of a draw
static void xc_state(const vtx_plan* p)
{
	const bool bp = xo.seq != gx_bp.seq || !xo.ok;
	if (bp || xf_new || lt_new || d.vcd_lo != gx_cpr.vcd[0] || d.vcd_hi != gx_cpr.vcd[1])
		decode();
	bool nw = !xo.ok || xo.p != p || xo.build != p->build;
	if (bp)
	{
		xo.seq = gx_bp.seq;
		u32 x[XO_BP], ts = 0, sz = 0;
		for (u32 i = 0; i < XO_BP; i++)
		{
			u32 v = gx_bp.bp[xc_bp_n(i)];
			x[i] = v ^ xo.bp[i];
			xo.bp[i] = v;
			(i < 5 ? ts : sz) |= x[i];
		}
		nw = nw || (x[0] & 0x7F);
		if (!nw && ts)
			xc_tests();
		if (!nw && sz)
		{
			xc_sizes();
			x1_dirty(X1_SIZE);
			x1.seen = 0;
			for (u32 i = 0; i < fx_n; i++)
				if (fx_l[i].k == FX_TEX)
					tk_size(fx_l[i].st, fx_l[i].i);
		}
	}
	if (!nw && (xs_new || xo.gen != d_gen))
	{
		xo.gen = d_gen;
		nw = !xc_patch();
	}
	if (!nw && xo.arr != gx_cpr.arr_gen)
	{
		xo.arr = gx_cpr.arr_gen;
		x1_dirty(X1_ARR);
		x1.seen = 0;
		nw = at_ok(xa.clr[1]) != xo.c1;
		for (u32 i = 0; i < xr_n && !nw; i++)
			nw = xr_l[i].ptr == arr_ok(&xr_l[i]);
		for (u32 i = 0; i < xr_n && !nw; i++)
			arr_set(&xr_l[i]);
	}
	if (nw)
	{
		xo.gen = d_gen;
		xo.ok = true;
		xc_build(p);
		x1.look = x1.kd = true;
		x1.pcd = X1_ALL;
		x1.seen = 0;
	}
	if (d.fill)
	{
		bool df = memcmp(&xc_sclr, sv.ring[sv.wp], 4) || memcmp(xc_sv[8], sv.nrm, 12);
		memcpy(&xc_sclr, sv.ring[sv.wp], 4);
		for (u32 i = 0; i < 8; i++)
		{
			df = df || memcmp(xc_sv[i], sv.tex[i], 8);
			memcpy(xc_sv[i], sv.tex[i], 8);
			xc_sv[i][2] = 1;
		}
		memcpy(xc_sv[8], sv.nrm, 12);
		x1_dirty(df ? X1_FILL : 0);
	}
}

//---- the draw
static struct
{
	u32 prim;
	u32 kn;//vertices kept
	u32 ks;//the set of xc_ks their bytes are in
	u32 odd;//a strip's next triangle is an odd one
	bool fan;//its first vertex is there
	xc_test_fn* test;
	xc_emit_fn* emit;
	xc_limit_fn* limit;
	xc_lp_fn* lp;
} xw_d;

static bool xc_begin()
{
	xs_on = true;
	gx_tri_flush();
	xs = gx_be->cbegin(&gx_bp, xo.cnt, xo.flags);
	if (!xs)
		return false;
	xs->cont = xs_put;
	xs_rs = xs->recs ? GV_REF_AT_SH - 2 : 0;
	xs_r1 = xs->recs ? GV_REF_PRIM(0) : 0;
	return true;
}

static void xc_reset()
{
	xo.ok = false;
}

//xf_open
//(--gx-profile is the sw backend's alone , it has no cbegin)
static bool xc_ok()
{
	return gx_be->cbegin && !xf_no_raw;
}
static u32 xc_open(u32 prim, const vtx_plan* p)
{
	xc_state(p);
	static const u8 tp[8] = { XT_QUADS, XT_QUADS, XT_TRIS, XT_STRIP, XT_FAN, 0, 1, 2 };
	xw_d.prim = prim;
	xw_d.kn = xw_d.odd = 0;
	xw_d.fan = false;
	xs_put = false;
	x1_whole = x1.pw = false;
	u32 t = tp[prim];
	xe.hash = prim != GX_PRIM_STRIP;
	if (prim < GX_PRIM_LINES)
	{
		xw_d.test = xf_st.cull == 3 ? 0 : xt_test[t][xf_st.cull];
		xw_d.emit = xt_emit[t];
		xw_d.limit = xg.lim ? xt_limit[t] : 0;
	}
	else
		xw_d.lp = xt_lp[t];
	return XF_RAW;
}

//one of the n has an all ones position index
static INLINE bool xc_skips(const u8* const* s, u32 n)
{
	const s32 of = -(s32)xo.pofs;
	u32 x = 0;
	if (xo.pm == GX_VA_INDEX8)
		for (u32 i = 0; i < n; i++)
			x |= (s[i][of - 1] + 1u) >> 8;
	else
		for (u32 i = 0; i < n; i++)
			x |= (xc_u16(s[i] + of - 2) + 1) >> 16;
	return x != 0;
}
//vertices w/ an all ones position index are out (vtx.h) : the rest of the n at s close up
static u32 xc_skip(const u8** s, u32 n)
{
	const s32 of = -(s32)xo.pofs;
	u32 o = 0;
	const bool i8 = xo.pm == GX_VA_INDEX8;
	//(there is none , mostly)
	if (!xc_skips(s, n))
		return n;
	for (u32 i = 0; i < n; i++)
	{
		const u8* p = s[i];
		s[o] = p;
		o += i8 ? p[of - 1] != 0xFF : xc_u16(p + of - 2) != 0xFFFF;
	}
	vtx_stats.skipped += n - o;
	return o;
}

//what later draws may see of the m new vertices at s (stale_n)
static INLINE void xc_stale(const u8* const* s, u32 m)
{
	if (xl_sc[0].fn)
	{
		u32 k = m < 16 ? m : 16;
		xc_run(xl_sc, s + m - k, (k + 3) & ~3u, 0);
		u32 w = sv.wp + m - k;
		for (u32 i = 0; i < k; i++)
			memcpy(sv.ring[(w + i) & 15], &xb_clr[0][i], 4);
		sv.wp = (sv.wp + m) & 15;
	}
	if (!xl_sa[0].fn)
		return;
	const u8* const l[4] = { s[m - 1], s[m - 1], s[m - 1], s[m - 1] };
	xc_run(xl_sa, l, 4, 0);
	if (xa.nrm.op)
		for (u32 i = 0; i < 3; i++)
			sv.nrm[i] = xb_nrm[0][i][0];
	for (u32 i = 0; i < 8; i++)
		if (xa.tex[i].op)
		{
			sv.tex[i][0] = xb_tex[i][0][0][0];
			sv.tex[i][1] = xb_tex[i][0][1][0];
		}
}

//window vertex a to place o
static INLINE void xc_move(u32 a, u32 o)
{
	vst1q_u32(xw.v[o], vld1q_u32(xw.v[a]));
	xw.code[o] = xw.code[a];
	xw.xy[o] = xw.xy[a];
	xw.s[o] = xw.s[a];
	xw.at[o] = xw.at[a];
	GXC(gxc_move(a, o));
	for (u32 k = 0; k < 4; k++)
		xw.p[o / 4][k][o & 3] = xw.p[a / 4][k][a & 3];
}

//positions today's way , n (a multiple of 4) to the window from i0 on
static INLINE void xc_posn(const u8* const* s, u32 n, u32 i0)
{
	if (xo.rd)
		xc_run(xl_pos_rd, s, n, 0);
	xc_pofs = xo.pofs;
	XC_MARK(xo.pos);
	xo.pos(s, n, xb_pos, i0);
}
//the window's m new vertices , from XC_FIRST on
static __attribute__((noinline)) void xc_in(u32 m)
{
	for (u32 i = m; i < m + 3; i++)
		xw.s[XC_FIRST + i] = xw.s[XC_FIRST + m - 1];
	if (xl_sc[0].fn || xl_sa[0].fn)
		xc_stale(&xw.s[XC_FIRST], m);
	const u8* const* s = &xw.s[XC_FIRST];
	const u32 r = (m + 3) & ~3u;
	if (x1.pw)
		x1_prun(s, m, XC_FIRST);
	else
		xc_posn(s, r, XC_FIRST);
	for (u32 i = 0; i < r; i += 4)
		vst1q_u32(&xw.at[XC_FIRST + i], vdupq_n_u32(XC_NONE));
	GXC(gxc_window(&xw.s[XC_FIRST], XC_FIRST, m, xe.vb));
}
//the triangles in nt places from vertex v on , nr of them real ones (XT_JOIN)
static __attribute__((noinline)) void xc_out(u32 v, u32 nt, u32 nr, u32 odd)
{
	if (!xw_d.test)
	{
		gx_stats.tris_rej += nr;
		return;
	}
	XC_MARK(xw_d.test);
	xw_d.test(xw.code + v, xw.xy + v, nt, odd);
	gx_stats.tris_rej += xk.rej;
	gx_stats.tris_cull += xk.cull;
	gx_stats.tris += nr - xk.rej - xk.cull - xk.nc;
	x1.few = xk.nd * 2 < nr;
	if (xw_d.limit)
	{
		XC_MARK(xw_d.limit);
		xw_d.limit(xw.xy, v, odd);
	}
	if (xk.nd | xk.nc)
	{
		XC_MARK(xw_d.emit);
		xs_why = x1.pw ? XR_FEW : XR_TODAY;
		xw_d.emit(v, odd);
		xs_why = XR_TODAY;
	}
}
//the tests of the window's n triangles from vertex v on (XT_TRIS , XT_QUADS : by ix ; idx : not one after the other) , nr real ones . why : as x1_put wants
//them , else for xc_emit
template<u32 T>
static INLINE void x1_tests(u32 why, u32 n, u32 nr, u32 v, u32 odd, const u8* ix, bool idx)
{
	const bool rec = why == XR_REC;
	if (rec && T != XT_FAN && !xw_d.limit)
	{
		const u32 *a = xw.xy + v, *c = xw.code + v;
		u32 st = 1, k = x1_out;
		if (!xg.rk)
			x1_tbk();
		if (T == XT_TRIS || T == XT_QUADS)
		{
			x1_gather<T>(a, x1_gx[0], ix, n);
			if (k)
				x1_gather<T>(c, x1_gc[0], ix, n);
			a = x1_gx[0];
			c = x1_gc[0];
			st = X1_GST;
		}
		else
			for (u32 i = v; i < XC_FIRST; i++)
				k |= xw.code[i];
		x1_tb_fn* const f = xt_tb[T == XT_JOIN][xf_st.cull][k != 0];
		XC_MARK(f);
		f(a, c, st, n, nr, T == XT_JOIN || T == XT_STRIP ? odd : X1_LIST);
		return;
	}
	const u32 *cp = xw.code + v, *xp = xw.xy + v, *xy = xw.xy;
	if (idx)
	{
		xc_gather(T == XT_TRIS ? n * 3 : n * 2);
		cp = xq.code;
		xy = xp = xq.xy;
		v = 0;
	}
	XC_MARK(xw_d.test);
	xw_d.test(cp, xp, n, odd);
	if (xw_d.limit)
		xw_d.limit(xy, v, odd);
	if (rec)
		x1_boxes<(T == XT_JOIN ? 4 : 8)>();
}
//a window's m new vertices and its triangles in one pass (xc_one.h) : np places from vertex v on , nt of them triangles (XT_JOIN) .
//false : nothing was done , xc_in and xc_out
template<u32 T>
static __attribute__((noinline)) bool x1_win(u32 m, u32 v, u32 np, u32 nt, u32 odd)
{
	const bool fan = T == XT_FAN, ctr = fan && v > XC_FIRST;//its first vertex is a new one
	if (!x1_open(m + XC_FIRST, np))
		return false;
	//the kept ones w/o a place are done again , all of them : 4 more . of triangles and quads always , theirs are in a row (x1_prims)
	u32 i0 = XC_FIRST;
	for (u32 i = v; i < XC_FIRST; i++)
		i0 = T == XT_TRIS || T == XT_QUADS || xw.at[i] == XC_NONE ? 0 : i0;
	if (fan && !ctr && xw.at[0] == XC_NONE)
		i0 = 0;
	if (!i0)
		for (u32 i = fan ? 1 : 0; i < v && i < XC_FIRST; i++)
			xw.s[i] = xw.s[v];
	for (u32 i = m; i < m + 3; i++)
		xw.s[XC_FIRST + i] = xw.s[XC_FIRST + m - 1];
	const bool rec = xs->recs && xo.rec, near = !fan || ctr || !i0 || (rec && x1_fan(v, m));
	const u32 e = XC_FIRST + m, nv = e - i0;
	x1_out = 0;
	x1_run(&xw.s[i0], nv, (u8*)xs->w, i0);
	if (T != XT_JOIN)
	{
		//what the next window can keep
		x1_places(nv, i0);
	}
	if (ctr)
		xc_move(XC_FIRST, 0);
	const u32 why = !rec                                                    ? XR_STATE
	                : T == XT_STRIP && xw.at[v + 1] != xw.at[v] + xe.vw / 2 ? XR_KEPT
	                  : !near                                               ? XR_FAN
	                    : (fan || T == XT_TRIS || T == XT_QUADS) && nt == 1 ? XR_ONE
	                                                                        : XR_REC;
	alignas(16) static const u8 ix[XC_WIN + 8] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63 };
	x1_tests<T>(why, np, nt, v, odd, ix, false);
	if (!x1_put<T>(nv, nt, i0, v, odd, ix, why))
	{
		if (why == XR_REC)
			x1_tests<T>(XR_N, np, nt, v, odd, ix, false);
		x1_count(nt);
		x1_rest(nv, i0);
		if (ctr)
			xc_move(XC_FIRST, 0);
		XC_MARK(xw_d.emit);
		xs_why = XR_CLIP;
		xw_d.emit(v, odd);
		xs_why = XR_TODAY;
	}
	else if (T != XT_JOIN && !xk.nd)
	{
		//(they weren't put)
		for (u32 i = 0; i < nv; i += 4)
			vst1q_u32(&xw.at[i0 + i], vdupq_n_u32(XC_NONE));
		if (ctr)
			xw.at[0] = XC_NONE;
	}
	if (xl_sc[0].fn || xl_sa[0].fn)
		xc_stale(&xw.s[XC_FIRST], m);
	return true;
}
//(what goes today's way stays out of it)
template<u32 T>
static INLINE bool x1_try(u32 m, u32 v, u32 np, u32 nt, u32 odd)
{
	x1.pw = false;
	return m && nt && xw_d.test && x1_on(m) && x1_win<T>(m, v, np, nt, odd);
}
static INLINE void xc_list_stale(const u8** s, u32 m)
{
	if (!xl_sc[0].fn && !xl_sa[0].fn)
		return;
	s[m] = s[m + 1] = s[m + 2] = s[m - 1];
	xc_stale(s, m);
}
//the n vertices of xq.s , nt triangles (xc_list.h) , num : all of them have a number in xq.id
static INLINE void xc_list_win(u32 n, u32 nt, bool num)
{
	xc_pofs = xo.pofs;
	xe.hash = false;
	u32 nv;
	if (num)
		nv = xc_findn(n, xe.sz);
	else
	{
		XC_MARK(xo.find);
		nv = xo.find(n, xe.sz, xo.psz);
	}
	const u8** s = xw.s;
	s[nv] = s[nv + 1] = s[nv + 2] = s[nv - 1];
	xc_coded = false;
	const bool tri = xw_d.prim == GX_PRIM_TRIS;
	if (x1_on(nv) && x1_open(nv, nt))
	{
		x1_out = 0;
		for (u32 i = 0; i < nv; i += XC_WIN)
			x1_run(s + i, nv - i < XC_WIN ? nv - i : XC_WIN, (u8*)xs->w + i * xe.vb, i);
		const u32 why = !xs->recs || !xo.rec ? XR_STATE : nt == 1 ? XR_ONE
		                                                          : XR_REC;
		tri ? x1_tests<XT_TRIS>(why, nt, nt, 0, 0, xq.ix, true) : x1_tests<XT_QUADS>(why, nt, nt, 0, 0, xq.ix, true);
		if (tri ? x1_put<XT_TRIS>(nv, nt, 0, 0, 0, xq.ix, why) : x1_put<XT_QUADS>(nv, nt, 0, 0, 0, xq.ix, why))
			return;
		if (why == XR_REC)
			tri ? x1_tests<XT_TRIS>(XR_N, nt, nt, 0, 0, xq.ix, true) : x1_tests<XT_QUADS>(XR_N, nt, nt, 0, 0, xq.ix, true);
		x1_count(nt);
		x1_rest(nv, 0);
		xq_ix = xq.ix;
		xq_nv = nv;
		xs_why = XR_CLIP;
		if (tri)
			xc_emit<(XT_TRIS | XT_LIST)>(0, 0);
		else
			xc_emit<(XT_QUADS | XT_LIST)>(0, 0);
		xs_why = XR_TODAY;
		return;
	}
	x1_today(nv);
	for (u32 i = 0; i < nv; i += XC_WIN)
	{
		const u32 m = nv - i < XC_WIN ? (nv - i + 3) & ~3u : XC_WIN;
		if (x1.pw)
			x1_prun(s + i, nv - i < XC_WIN ? nv - i : XC_WIN, i);
		else
			xc_posn(s + i, m, i);
	}
	xc_gather(n);
	XC_MARK(xw_d.test);
	xw_d.test(xq.code, xq.xy, nt, 0);
	gx_stats.tris_rej += xk.rej;
	gx_stats.tris_cull += xk.cull;
	gx_stats.tris += nt - xk.rej - xk.cull - xk.nc;
	x1.few = xk.nd * 2 < nt;
	if (xw_d.limit)
	{
		XC_MARK(xw_d.limit);
		xw_d.limit(xq.xy, 0, 0);
	}
	if (xk.nd | xk.nc)
	{
		xc_emitl_fn* f = xt_emitl[!tri];
		XC_MARK(f);
		xs_why = x1.pw ? XR_FEW : XR_TODAY;
		f(nv);
		xs_why = XR_TODAY;
	}
}
//xf_piece_raw , lists : what's kept from one window to the next are the vertices' places in the stream
static __attribute__((noinline)) void xc_list(const gx_stream* st, u32 n, bool last)
{
	const u8* p = st->p;
	const u32 sz = xe.sz;
	const bool tri = xw_d.prim == GX_PRIM_TRIS;
	const u8** s = xq.s;
	xs = 0;
	xs_on = false;
	u32 kn = xw_d.kn, key = gx_nt_key;
	do
	{
		u32 m = xo.ln - kn;
		m = n < m ? n : m;
		n -= m;
		for (u32 i = kn; i < kn + m; i++, p -= sz)
			s[i] = p;
		if (!kn)
		{
			xq.rest = 0;
			xq.kid = true;
		}
		const bool num = xo.pm <= GX_VA_DIRECT && key && gx_note_take(key, m, sz, xq.id + kn, &xq.rest) && xq.kid;
		key += key ? m * sz : 0;
		if (xo.pm > GX_VA_DIRECT)
			m = xc_skip(s + kn, m);
		if (m)
			xc_list_stale(s + kn, m);
		const bool end = last && !n;
		const u32 l = kn + m;
		u32 nt = tri ? l / 3 : l / 4 * 2;
		kn = tri ? l - nt * 3 : l & 3;
		u32 u = l - kn;
		if (end && !tri && kn == 3)
		{
			nt++;
			s[l] = s[l - 1];
			if (num)
				xq.id[l] = xq.id[l - 1];
			u = l + 1;
		}
		if (!xw_d.test)
			gx_stats.tris_rej += nt;
		else if (nt)
			xc_list_win(u, nt, num);
		if (end)
			break;
		for (u32 i = 0; i < kn; i++)
			s[i] = s[u + i];
		if (num)
			for (u32 i = 0; i < kn; i++)
				xq.id[i] = xq.id[u + i];
		xq.kid = num;
	}
	while (n);
	xw_d.kn = kn;
	if (!last)
	{
		//the stream goes away
		xw_d.ks ^= 1;
		for (u32 k = 0; k < kn; k++)
		{
			u8* b = xc_ks[xw_d.ks][k] + XC_SZ;
			memcpy(b - sz, s[k] - sz, sz);
			s[k] = b;
		}
	}
	if (xs)
		gx_be->pend();
}

//xf_piece_raw
static void xc_piece(const gx_stream* st, u32 n, bool last)
{
	const u8* p = st->p;
	const u32 sz = xe.sz, prim = xw_d.prim;
	xs = 0;
	xs_on = false;
	xe_ep++;
	GXC(gxc_empty(false));
	do
	{
		u32 m = n < XF_CHUNK ? n : XF_CHUNK, kn = xw_d.kn;
		n -= m;
		for (u32 i = 0; i < m; i++, p -= sz)
		{
			//(the stream comes from the other core)
			__builtin_prefetch(p - sz * 8);
			xw.s[XC_FIRST + i] = p;
		}
		if (xo.pm > GX_VA_DIRECT)
			m = xc_skip(&xw.s[XC_FIRST], m);
		const bool end = last && !n;
		//what there is : [v , e)
		u32 v = XC_FIRST - kn, e = XC_FIRST + m, nt = 0, keep = 0;
		if (prim >= GX_PRIM_LINES)
		{
			const u32 l = e - v;
			if (m)
			{
				xc_in(m);
				if (X1_ON)
					x1.non[X1N_PRIM] += m;
			}
			XC_MARK(xw_d.lp);
			xw_d.lp(v, l);
			keep = prim == GX_PRIM_LINES ? l & 1 : prim == GX_PRIM_LINESTRIP && l ? 1
			                                                                      : 0;
		}
		else
		{
			u32 l = e - v, odd = 0;
			bool ctr = false, one;
			if (prim == GX_PRIM_STRIP)
			{
				nt = l > 2 ? l - 2 : 0;
				keep = l < 2 ? l : 2;
				odd = xw_d.odd;
				xw_d.odd = (odd + nt) & 1;
				one = x1_try<XT_STRIP>(m, v, nt, nt, odd);
			}
			else if (prim == GX_PRIM_FAN)
			{
				ctr = !xw_d.fan && m;
				if (ctr)
				{
					xw_d.fan = true;
					v++;
				}
				l = e - v;
				nt = l > 1 ? l - 1 : 0;
				keep = l ? 1 : 0;
				one = x1_try<XT_FAN>(m, v, nt, nt, 0);
			}
			else if (prim == GX_PRIM_TRIS)
			{
				nt = l / 3;
				keep = l - nt * 3;
				one = x1_try<XT_TRIS>(m, v, nt, nt, 0);
			}
			else
			{
				nt = l / 4 * 2;
				keep = l & 3;
				nt += end && keep == 3;
				one = x1_try<XT_QUADS>(m, v, nt, nt, 0);
			}
			if (!one)
			{
				if (m)
				{
					xc_in(m);
					x1_today(m);
				}
				if (ctr)
					xc_move(XC_FIRST, 0);
				if (nt)
					xc_out(v, nt, nt, odd);
			}
		}
		if (end)
			break;
		for (u32 i = 0; i < keep; i++)
			xc_move(e - keep + i, XC_FIRST - keep + i);
		xw_d.kn = keep;
	}
	while (n);
	if (!last)
	{
		//the stream goes away
		xw_d.ks ^= 1;
		u32 i = XC_FIRST - xw_d.kn;
		for (u32 k = xw_d.fan ? 0 : i; k < XC_FIRST; k = k + 1 < i ? i : k + 1)
		{
			u8* b = xc_ks[xw_d.ks][k] + XC_SZ;
			memcpy(b - sz, xw.s[k] - sz, sz);
			xw.s[k] = b;
		}
	}
	if (xs)
		gx_be->pend();
}

//how many vertices a draw in a row w/ others can have : a window's , whole triangles and quads
static INLINE bool xc_jn(u32 prim, u32 n)
{
	return n <= XF_CHUNK && (prim == GX_PRIM_STRIP || n % (prim == GX_PRIM_TRIS ? 3 : 4) == 0);
}
//where n vertices in a row end , the first one at q (up to 3 places more are written)
static INLINE void xc_ends(const u8** s, const u8* q, u32 sz, u32 n)
{
#ifdef __arm__
	alignas(16) const u32 a[4] = { 0, sz, 2 * sz, 3 * sz };
	const vu4 d = vdupq_n_u32(4 * sz);
	vu4 at = vsubq_u32(vdupq_n_u32((u32)q), vld1q_u32(a));
	for (u32 i = 0; i < n; i += 4, at = vsubq_u32(at, d))
		vst1q_u32((u32*)(s + i), at);
#else
	for (u32 i = 0; i < n; i++, q -= sz)
		s[i] = q;
#endif
}
//xf_join : windows w/ whole draws in them , nothing is kept from one to the next
#define XC_JOIN 4096//no other window after that many bytes (the cpu waits for them to be free)
static u32 xc_join(const gx_stream* st, u32 n, xf_run* r)
{
	const u32 sz = xe.sz, prim = xw_d.prim, op = r->op, end = r->bytes;
	const u8* p = st->p;
	if (prim > GX_PRIM_STRIP || !sz || !xc_jn(prim, n) || n * sz + 3 > end)
		return 0;
	//another one behind it ?
	const u8* q = p - n * sz;
	if (q[-1] >> 6 != GXC_DRAW >> 6 || (q[-1] != op && xc_u16(q - 3)))
		return 0;
	//(triangles , quads : the same vertices are looked for in all of a window's draws)
	const bool strip = prim == GX_PRIM_STRIP, list = !strip && xo.find && !xf_no_reuse;
	const u8** const s0 = list ? xq.s : &xw.s[XC_FIRST];
	const u32 win = list ? xo.ln : XF_CHUNK;
	static const u32 alt[4] = { 1, XC_ODD, 1, XC_ODD };
	const vu4 tr = vld1q_u32(alt);
	xs = 0;
	xs_on = false;
	xe_ep++;
	r->draws = r->verts = r->empty = 0;
	//o : bytes done , p there ; the next draw : hd bytes of a command , n vertices
	u32 o = 0, hd = 0;
	const u32 key = gx_nt_key;
	bool more = true;
	while (more && o < XC_JOIN)
	{
		u32 m = 0, nt = 0, od = 0;
		x1_fl = 0xAAAAAAAAAAAAAAAAull;
		bool num = list && key && xo.pm <= GX_VA_DIRECT;
		xq.rest = 0;
		while (more && m + n <= win)
		{
			const u8** s = s0 + m;
			q = p - hd;
			xc_ends(s, q, sz, n);
			if (!list)
				for (u32 i = 0; i < n * sz; i += 32)
					__builtin_prefetch(q - sz * 8 - i);
			q -= n * sz;
			//(not w/ skipped ones)
			if (xo.pm > GX_VA_DIRECT && xc_skips(s, n))
			{
				more = false;
				break;
			}
			if (strip)
			{
				u32* t = &xw.tr[XC_FIRST + m];
				for (u32 i = 0; i < n; i += 4)
				{
					vst1q_u32(t + i, tr);
					memset(&xw.te[XC_FIRST + m + i], 255, 4);
				}
				//(they start on an even one mostly , all of them)
				if ((m ^ od) & 1)
				{
					x1_fl ^= ~0ull << m;
					od = m;
				}
				memset(&xw.te[XC_FIRST + m + n - 2], 0, 2);
				t[n - 1] = 0;
				if (n > 1)
				{
					t[n - 2] = 0;
					nt += n - 2;
				}
			}
			if (__builtin_expect(num, 0) || (NT_SPY && list && key))
				num = gx_note_take(key + o + hd, n, sz, xq.id + m, &xq.rest) && num;
			p = q;
			o += hd + n * sz;
			hd = 3;
			m += n;
			r->draws++;
			//the next command , past the empty draws
			for (more = false; o + 3 <= end && p[-1] >> 6 == GXC_DRAW >> 6; p -= 3, o += 3, r->empty++)
			{
				n = xc_u16(p - 3);
				if (!n)
					continue;
				more = p[-1] == op && xc_jn(prim, n) && o + 3 + n * sz <= end;
				break;
			}
		}
		if (!m)
			break;
		r->verts += m;
		if (list)
		{
			xc_list_stale(s0, m);
			nt = prim == GX_PRIM_TRIS ? m / 3 : m / 2;
			if (!xw_d.test)
				gx_stats.tris_rej += nt;
			else
				xc_list_win(m, nt, num);
			continue;
		}
		u32 np = m - 2;
		if (strip)
		{
			xw_d.test = xf_st.cull == 3 ? 0 : xt_test[XT_JOIN][xf_st.cull];
			xw_d.emit = xt_emit[XT_JOIN];
			xw_d.limit = xg.lim ? xt_limit[XT_JOIN] : 0;
			if (x1_try<XT_JOIN>(m, XC_FIRST, np, nt, 0))
				continue;
		}
		xc_in(m);
		x1_today(m);
		if (!strip)
			np = nt = prim == GX_PRIM_TRIS ? m / 3 : m / 2;
		if (nt)
			xc_out(XC_FIRST, np, nt, 0);
	}
	if (xs)
		gx_be->pend();
	return o;
}

//---- the test's side : all of the kernels , how many of them ran (xc_cov on)
struct xc_tab
{
	const char* g;
	void* const* t;
	u32 n;
};
static xc_fn* const xt_misc[] = { xr_fill3, xr_fillc, xr_res, xl_amb, xl_mat, xc_word, xc_clr, xc_mix, xc_cfl, xc_w1 };
#define XT(g, t) { g, (void* const*)(const void*)&t, sizeof(t) / sizeof(void*) }
static const xc_tab xc_tabs[] = {
	XT("read vec", xt_vec),
	XT("read clr", xt_clr),
	XT("pos", xt_pos),
	XT("test", xt_test),
	XT("emit", xt_emit),
	XT("limit", xt_limit),
	XT("emit list", xt_emitl),
	XT("find", xt_find),
	XT("line", xt_lp),
	XT("light", xt_light),
	XT("light pos", xt_lpos),
	XT("light nrm", xt_lnrm),
	XT("texgen", xt_tgen),
	XT("emboss", xt_temb),
	XT("tex id", xt_tid),
	XT("tex zero", xt_tzero),
	XT("fuse", xt_fuse),
	XT("one prims", xt_onep),
	XT("test and boxes", xt_tb),
	XT("misc", xt_misc),
};
#define XC_TABS (sizeof(xc_tabs) / sizeof(xc_tabs[0]))
static u32 xc_hits[XC_TABS][64];
static __attribute__((noinline)) void xc_mark(const void* f)
{
	for (u32 i = 0; i < XC_TABS; i++)
		for (u32 k = 0; k < xc_tabs[i].n; k++)
			xc_hits[i][k] += xc_tabs[i].t[k] == f;
}
u32 xc_cov_get(u32 g, const char** name, u32* n, const u32** hits)
{
	if (g >= XC_TABS)
		return 0;
	*name = xc_tabs[g].g;
	*n = xc_tabs[g].n;
	*hits = xc_hits[g];
	return 1;
}
