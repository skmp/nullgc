//--xf-fast on neon , to a backend that takes prim records (gx_backend pbegin) : the draw's vertices -> codes and window
//coordinates (su_fv) -> per triangle the view volume , cull and scissor tests , only then the attributes of its
//vertices , 4 at a time -> its record (setup_neon.h) . the same triangles as xf_assemble's , no gx_tri in between . lines
//and points go the old way . included by xf_fast.cpp
//a draw comes in pieces (what the fifo has of it) , each done in chunks that stay in the l1 : a window of vertices , the
//ones the next triangles need go to its start (dir_keep)
static su_fv* fv;//the window's vertices
static f32* fa;//their attributes , f_na floats each
static void* f_mem;
static const void* f_v;//gx_vtx , or rvtx (f_raw)
static bool f_raw;
static u32 f_n, f_na;
static f32 f_n8[8][2];//BP_TC_SCALE sizes
static su_draw f_d;
static gx_psink* f_ps;
static bool f_on, f_lim;//pbegin was called (this piece) ; the scissor limit can drop triangles
static bool f_put;//the draw has a record already
static u32 f_nw;
//the triangles left by the tests on the vertices alone , the record's work comes after a batch of them
struct f_tri
{
	u32 a, b, c;
	s32 area;//twice the su area , 0 : for the clipper
};
#define F_BATCH 64
static f_tri f_l[F_BATCH];
static u32 f_ln;
#define F_WIN (XF_CHUNK + 4)//+ the 3 kept , at most
static u32 f_kn;//kept at the window's start

static bool dir_init()
{
	size_t n = F_WIN * (sizeof(su_fv) + SU_ATTR_MAX * 4);
	f_mem = malloc(n + 32);
	fv = (su_fv*)(((uintptr_t)f_mem + 31) & ~(uintptr_t)31);
	fa = (f32*)(fv + F_WIN);
	return f_mem != 0;
}

static void dir_term()
{
	free(f_mem);
	f_mem = 0;
}

//an xf_vert's attributes -> o (texcoords times sc) , and back
static void at_put(const xf_vert* v, f32* o, bool sc)
{
	for (u32 c = 0; c < f_d.ncol; c++, o += 4)
	{
		int32x4_t t = vcvtq_s32_f32(vld1q_f32(&v->a[XV_C + c * 4]));
		vst1q_f32(o, vcvtq_f32_s32(vmaxq_s32(vminq_s32(t, vdupq_n_s32(255)), vdupq_n_s32(0))));
	}
	for (u32 i = 0; i < f_d.ntex; i++, o += 4)
	{
		if (i >= xf_st.ntex)
		{
			o[0] = o[1] = 0;
			o[2] = 1;
			continue;
		}
		const f32* t = &v->a[XV_T + i * 3];
		f32 z = fabsf(t[2]) * (1.0f / 2097152);
		o[0] = !sc ? t[0] : fabsf(t[0]) >= z ? t[0] * f_n8[i][0]
		                                     : 0;
		o[1] = !sc ? t[1] : fabsf(t[1]) >= z ? t[1] * f_n8[i][1]
		                                     : 0;
		o[2] = t[2];
	}
}
static void at_get(const f32* o, xf_vert* v)
{
	for (u32 c = 0; c < f_d.ncol; c++, o += 4)
		vst1q_f32(&v->a[XV_C + c * 4], vmulq_n_f32(vld1q_f32(o), 1.0f / 255.0f * 256));
	for (u32 i = 0; i < f_d.ntex; i++, o += 4)
		memcpy(&v->a[XV_T + i * 3], o, 12);
}
//position , codes and window
static void fv_put(const xf_vert* v, su_fv* o)
{
	memcpy(o->p, v->a, 16);
	o->code = v->oc | (u32)v->rj << SU_RJ_SH;
	o->xy = (u32)v->x | (u32)v->y << 16;
	o->z = v->z >= 16777215.0f ? 0xFFFFFF : v->z > 0 ? (s32)v->z
	                                                 : 0;
	o->iw = 1.0f / v->a[3];
}

//the attributes of vertex i , and of up to 3 of the next ones that may be needed too
template<class S>
static __attribute__((noinline)) void dir_attr4(u32 i)
{
	u32 ix[4] = { i, i, i, i }, e = i + 9 < f_n ? i + 9 : f_n, n = 1;
	fv[i].code &= ~SU_PEND;
	for (u32 k = i + 1; k < e; k++)
	{
		u32 c = fv[k].code;
		if (!(c & SU_PEND) || c >> SU_RJ_SH & 63)
			continue;
		fv[k].code = c & ~SU_PEND;
		ix[n++] = k;
		if (n == 4)
			break;
	}
	const S* s[4];
	f32* o[4];
	for (u32 k = 0; k < 4; k++)
	{
		s[k] = v_at((const S*)f_v, ix[k]);
		o[k] = fa + ix[k] * f_na;
	}
	vs4 lc[2][4];
	if (xf_st.ncol)
		colors4(s, lc);
	for (u32 c = 0; c < f_d.ncol; c++)
	{
		if (c >= xf_st.ncol)
			lc[c][0] = lc[c][1] = lc[c][2] = lc[c][3] = vdupq_n_s32(0);
		vf4 r = vcvtq_f32_s32(lc[c][0]), g = vcvtq_f32_s32(lc[c][1]), b = vcvtq_f32_s32(lc[c][2]), a = vcvtq_f32_s32(lc[c][3]);
		tr4(r, g, b, a);
		vst1q_f32(o[0], r);
		vst1q_f32(o[1], g);
		vst1q_f32(o[2], b);
		vst1q_f32(o[3], a);
		for (u32 k = 0; k < 4; k++)
			o[k] += 4;
	}
	for (u32 c = 0; c < f_d.ntex; c++)
	{
		v43 t = { vdupq_n_f32(0), vdupq_n_f32(0), vdupq_n_f32(1) };
		if (c < xf_st.ntex)
			t = texgen4(s, lc, c);
		t.x = su_tc(t.x, t.z, f_n8[c][0]);
		t.y = su_tc(t.y, t.z, f_n8[c][1]);
		vf4 w = t.z;
		tr4(t.x, t.y, t.z, w);
		vst1q_f32(o[0], t.x);
		vst1q_f32(o[1], t.y);
		vst1q_f32(o[2], t.z);
		vst1q_f32(o[3], w);
		for (u32 k = 0; k < 4; k++)
			o[k] += 4;
	}
}

static void dir_attr(u32 i)
{
	if (d.a4)
	{
		if (f_raw)
			dir_attr4<rvtx>(i);
		else
			dir_attr4<gx_vtx>(i);
		return;
	}
	xf_vert t;
	t.src = (const gx_vtx*)f_v + i;
	xf_attr(&t);
	at_put(&t, fa + i * f_na, true);
	fv[i].code &= ~SU_PEND;
}

//the backend's side of the draw , at its first triangle , false : nothing is drawn
static __attribute__((noinline)) bool dir_begin()
{
	f_on = true;
	gx_tri_flush();
	f_ps = gx_be->pbegin(&gx_bp);
	if (!f_ps)
		return false;
	f_ps->cont = f_put;
	const gx_rs* rs = f_ps->rs;
	f_d.rs = rs;
	f_lim = rs->by0 <= GX_SC_LIM && rs->by1 >= GX_SC_LIM;
	return true;
}

//twice the su area , 0 : culled
static INLINE s32 dir_area(u32 a, u32 b, u32 c)
{
	s32 xa = a & 0xFFFF, ya = a >> 16;
	s32 r = ((s32)(b & 0xFFFF) - xa) * ((s32)(c >> 16) - ya) - ((s32)(c & 0xFFFF) - xa) * ((s32)(b >> 16) - ya);
	return xf_st.cull == (r < 0 ? 1u : 2u) ? 0 : r;
}

//the integer half of a triangle , false : none (scissor , no sample , the limit)
static INLINE bool dir_box(const su_fv* a, const su_fv* b, const su_fv* c, s32 area, su_ent* o)
{
	su_box bx;
	if (!su_bbox(f_d.rs, a->xy, b->xy, c->xy, &bx))
		return false;
	if (__builtin_expect(f_lim, 0))
	{
		const s32 x[3] = { (s32)(a->xy & 0xFFFF), (s32)(b->xy & 0xFFFF), (s32)(c->xy & 0xFFFF) };
		const s32 y[3] = { (s32)(a->xy >> 16), (s32)(b->xy >> 16), (s32)(c->xy >> 16) };
		if (gx_su_lost(f_d.rs, x, y))
			return false;
	}
	return su_edges(&f_d, a, b, c, area, &bx, o);
}

//a record is done
static INLINE void dir_put(gx_psink* ps, const su_ent* e, u32 nw)
{
	f_put = true;
	ps->put(ps, nw, e->w[0], e->w[1]);
}

//through the clipper (xf_prim.cpp)
static __attribute__((noinline)) void dir_clip(u32 ia, u32 ib, u32 ic)
{
	gx_stats.tris_clip++;
	xf_vert pool[XF_CLIP_MAX], in[3];
	const xf_vert* l[XF_CLIP_MAX];
	const u32 ix[3] = { ia, ib, ic };
	for (u32 i = 0; i < 3; i++)
	{
		const su_fv* v = &fv[ix[i]];
		if (v->code & SU_PEND)
			dir_attr(ix[i]);
		xf_vert* o = &in[i];
		memcpy(o->a, v->p, 16);
		at_get(fa + ix[i] * f_na, o);
		o->oc = v->code & SU_OC;
		o->rj = v->code >> SU_RJ_SH & 63;
		o->x = v->xy & 0xFFFF;
		o->y = v->xy >> 16;
		o->z = (f32)v->z;
		o->src = 0;
		l[i] = o;
	}
	u32 n = clip(l, 3, pool);
	su_fv p[XF_CLIP_MAX];
	alignas(16) f32 at[XF_CLIP_MAX][SU_ATTR_MAX];
	for (u32 i = 0; i < n; i++)
	{
		fv_put(l[i], &p[i]);
		at_put(l[i], at[i], false);
	}
	bool out = n < 3;
	for (u32 i = 1; i + 1 < n; i++)
	{
		s32 ar = dir_area(p[0].xy, p[i].xy, p[i + 1].xy);
		if (!ar)
			continue;
		out = true;
		gx_stats.tris++;
		su_ent e;
		if ((!f_on && !dir_begin()) || !f_ps || !dir_box(&p[0], &p[i], &p[i + 1], ar, &e))
			continue;
		su_planes(&f_d, f_d.ncol, f_d.ntex, &e, at[0], at[i], at[i + 1], f_ps->hdr, f_ps->w);
		dir_put(f_ps, &e, f_nw);
	}
	gx_stats.tris_cull += !out;
}

//the records of n triangles in f_e , NC colors and NT texcoords , or < 0 : any
static su_ent f_e[F_BATCH];
template<s32 NC, s32 NT>
static __attribute__((noinline)) void dir_recs(u32 n)
{
	const su_fv* v = fv;
	const u32 na = f_na, nw = f_nw, nc = NC < 0 ? f_d.ncol : (u32)NC, nt = NT < 0 ? f_d.ntex : (u32)NT;
	gx_psink* ps = f_ps;
	for (const su_ent *t = f_e, *e = f_e + n; t < e; t++)
	{
		const su_fv *a = t->a, *b = t->b, *c = t->c;
		u32 ia = (u32)(a - v), ib = (u32)(b - v), ic = (u32)(c - v);
		if ((a->code | b->code | c->code) & SU_PEND)
		{
			if (a->code & SU_PEND)
				dir_attr(ia);
			if (b->code & SU_PEND)
				dir_attr(ib);
			if (c->code & SU_PEND)
				dir_attr(ic);
		}
		su_planes(&f_d, nc, nt, t, fa + ia * na, fa + ib * na, fa + ic * na, ps->hdr, ps->w);
		dir_put(ps, t, nw);
	}
}
static void (*f_recs)(u32 n);

//the triangles of f_l
static __attribute__((noinline)) void dir_flush()
{
	const su_fv* v = fv;
	u32 n = 0, l = f_ln;
	f_ln = 0;
	if ((!f_on && !dir_begin()) || !f_ps)
		return;
	for (const f_tri *t = f_l, *e = f_l + l; t < e; t++)
	{
		if (t->area)
		{
			n += dir_box(&v[t->a], &v[t->b], &v[t->c], t->area, &f_e[n]);
			continue;
		}
		if (n)
			f_recs(n);
		n = 0;
		dir_clip(t->a, t->b, t->c);
	}
	if (n)
		f_recs(n);
}

//what a triangle's vertices say : dropped , for the clipper , culled or drawn
struct f_cull
{
	u32 cd;//clip_dis()
	s32 neg, pos;//-1 : that sign of the area is culled
	u32 rej, cull, tris;
};
static INLINE void dir_tri(f_cull* q, u32 ia, u32 ib, u32 ic)
{
	const su_fv *a = &fv[ia], *b = &fv[ib], *c = &fv[ic];
	u32 ka = a->code, kb = b->code, kc = c->code;
	bool rj = (ka & kb & kc) >> SU_RJ_SH & 63;
	if (rj && !(q->cd & 2))
	{
		q->rej++;
		return;
	}
	s32 area = 0;
	if (!((ka | kb | kc) & SU_OC) || rj || (q->cd & 1))
	{
		u32 pa = a->xy, pb = b->xy, pc = c->xy;
		s32 xa = pa & 0xFFFF, ya = pa >> 16;
		area = ((s32)(pb & 0xFFFF) - xa) * ((s32)(pc >> 16) - ya) - ((s32)(pc & 0xFFFF) - xa) * ((s32)(pb >> 16) - ya);
		if (!area || ((area & q->neg) | (-area & q->pos)) < 0)
		{
			q->cull++;
			return;
		}
		q->tris++;
	}
	f_tri* t = &f_l[f_ln++];
	t->a = ia;
	t->b = ib;
	t->c = ic;
	t->area = area;
	if (f_ln == F_BATCH)
		dir_flush();
}

//a draw starts
static u32 f_prim;
static f_cull f_q;
static void dir_open(u32 prim)
{
	f_prim = prim;
	//the record's counts are the bp's , what the xf doesn't make of them is 0 (gx_rs_setup)
	u32 gm = gx_bp.bp[BP_GENMODE], nt = gm & 15, nc = gm >> 4 & 7;
	nt = nt < 8 ? nt : 8;
	nc = nc < 2 ? nc : 2;
	f_d.ntex = nt;
	f_d.ncol = nc;
	f_d.flags = nt | nc << GX_PF_NCOL_SH;
	f_d.aff = d.ortho;
	f_d.q1 = d.q1 | ~0u << xf_st.ntex;
	f_na = 4 * (nc + nt);
	f_nw = su_nw(&f_d);
	f_put = false;
	f_ln = 0;
	f_kn = 0;
	f_recs = nc == 1 && nt == 1 ? dir_recs<1, 1> : nc == 1 && nt == 0   ? dir_recs<1, 0>
	                                               : nc == 1 && nt == 2 ? dir_recs<1, 2>
	                                                                    : dir_recs<-1, -1>;
	for (u32 i = 0; i < nt; i++)
	{
		f_n8[i][0] = (f32)((gx_bp.bp[BP_TC_SCALE + i * 2] & 0xFFFF) + 1);
		f_n8[i][1] = (f32)((gx_bp.bp[BP_TC_SCALE + i * 2 + 1] & 0xFFFF) + 1);
	}
	f_q = { clip_dis(), xf_st.cull == 1 ? -1 : 0, xf_st.cull == 2 ? -1 : 0, 0, 0, 0 };
}

//the triangles that end in the window's new vertices (f_kn .. f_n) , last : the draw ends here . the first vertex the next
//ones need (a fan : the first one too)
static u32 dir_tris(bool last)
{
	u32 n = f_n, k = 0;
	if (xf_st.cull == 3)
	{
		//only their count
		f_cull q = f_q;
		u32 a = f_kn > 2 ? f_kn : 2;
		k = f_prim == GX_PRIM_TRIS ? n / 3 * 3 : f_prim == GX_PRIM_STRIP ? (n > 2 ? (n - 2) & ~1u : 0)
		                                         : f_prim == GX_PRIM_FAN ? (n ? n - 1 : 0)
		                                                                 : n & ~3u;
		q.rej += f_prim == GX_PRIM_TRIS ? n / 3 : f_prim == GX_PRIM_STRIP || f_prim == GX_PRIM_FAN ? (n > a ? n - a : 0)
		                                                                                           : n / 4 * 2 + (last && n % 4 == 3);
		f_q = q;
		return k;
	}
	f_cull q = f_q;
	switch (f_prim)
	{
	case GX_PRIM_QUADS:
	case GX_PRIM_QUADS2:
		for (; k + 3 < n; k += 4)
		{
			dir_tri(&q, k, k + 1, k + 2);
			dir_tri(&q, k, k + 2, k + 3);
		}
		if (last && n - k == 3)
			dir_tri(&q, k, k + 1, k + 2);
		break;
	case GX_PRIM_TRIS:
		for (; k + 2 < n; k += 3)
			dir_tri(&q, k, k + 1, k + 2);
		break;
	default: {
		//strips , fans : one loop . a strip's window starts at an even vertex
		u32 st = f_prim == GX_PRIM_STRIP;
		for (u32 i = f_kn > 2 ? f_kn : 2; i < n; i++)
			dir_tri(&q, st ? i - 2 + (i & 1) : 0, i - 1 - (i & st), i);
		k = st ? (n > 2 ? (n - 2) & ~1u : 0) : n ? n - 1
		                                         : 0;
		break;
	}
	}
	f_q = q;
	if (f_ln)
		dir_flush();
	return k;
}

//the vertices from k on go to the window's start . all : the piece ends , their source goes away
static void dir_keep(u32 k, bool all)
{
	u32 fan = f_prim == GX_PRIM_FAN && k;
	if (fan && fv[0].code & SU_PEND)
		dir_attr(0);
	for (u32 i = k; i < f_n && all; i++)
		if (fv[i].code & SU_PEND)
			dir_attr(i);
	u32 o = fan;
	f_kn = o + f_n - k;
	for (u32 i = k; i < f_n && k != fan; i++, o++)
	{
		fv[o] = fv[i];
		memcpy(fa + o * f_na, fa + i * f_na, f_na * 4);
	}
}

//positions , codes , window (the attributes : pending)
static INLINE void dir_xf(const rvtx* v, u32 n, su_fv* o)
{
	if (d.ortho)
		xf_vertex4<true>(v, n, o);
	else
		xf_vertex4<false>(v, n, o);
}
static void dir_xf(const gx_vtx* v, u32 n, su_fv* o)
{
	if (d.v4)
	{
		if (d.ortho)
			xf_vertex4<true>(v, n, o);
		else
			xf_vertex4<false>(v, n, o);
		return;
	}
	xf_vert x;
	for (u32 i = 0; i < n; i++)
	{
		xf_vertex(&v[i], &x);
		fv_put(&x, &o[i]);
		o[i].code |= SU_PEND;
	}
}

//the next n vertices , S : gx_vtx or rvtx
template<class S>
static void dir_piece(const S* v, u32 n, bool last)
{
	f_on = false;
	f_ps = 0;
	f_raw = sizeof(S) != sizeof(gx_vtx);
	do
	{
		u32 m = n < XF_CHUNK ? n : XF_CHUNK;
		n -= m;
		//window index i is f_v's i too (the kept ones came right before , a fan's first isn't looked at again)
		f_v = v_at(v, 0u - f_kn);
		f_n = f_kn + m;
		dir_xf(v, m, fv + f_kn);
		v = v_at(v, m);
		u32 k = dir_tris(last && !n);
		if (n || !last)
			dir_keep(k, !n);
	}
	while (n);
	if (f_ps)
		gx_be->pend();
	gx_stats.tris_rej += f_q.rej;
	gx_stats.tris_cull += f_q.cull;
	gx_stats.tris += f_q.tris;
	f_q.rej = f_q.cull = f_q.tris = 0;
}

//false : not one for here (the backend , lines , points)
static INLINE bool dir_ok(u32 prim)
{
	return gx_be->pbegin && prim < GX_PRIM_LINES && !gx_prf;
}
//xf_piece
static void dir_vtx(const gx_vtx* v, u32 n, bool last)
{
	if (n)
		stale_n(v, n);
	if (d.fill)
		stale_fill((gx_vtx*)v, n);
	dir_piece(v, n, last);
}
static bool dir_draw(u32 prim, const gx_vtx* v, u32 n)
{
	if (!dir_ok(prim) || !n)
		return false;
	dir_open(prim);
	dir_vtx(v, n, true);
	return true;
}

//xf_open
static u32 dir_begin_draw(u32 prim, const vtx_plan* p)
{
	if (!dir_ok(prim))
		return XF_WHOLE;
	decode();
	dir_open(prim);
	if (HOST_BIG_ENDIAN || xf_no_raw || p->load == vtx_load_generic || !d.a4 || d.fill || d.vclr & 2)
		return XF_LOADED;
	for (u32 i = 0; i < xf_st.ntex; i++)
		if (TG_ROW(d.tg[i]) == 3 || TG_ROW(d.tg[i]) == 4)
			return XF_LOADED;
	rv.sz = p->size;
	rv.nrm = p->w_nrm;
	rv.clr = p->w_clr;
	rv.tex = p->w_tex;
	rv.ntex = p->ntex;
	return XF_RAW;
}

//xf_piece_raw
static void dir_raw(const gx_stream* s, u32 n, bool last)
{
	const rvtx* v = (const rvtx*)s->p;
	//stale_n
	if (d.vin & 1)
	{
		for (u32 i = n > 16 ? n - 16 : 0; i < n; i++)
		{
			u32 c;
			memcpy(&c, v_at(v, i) - rv.clr * 4 - 4, 4);
			c = __builtin_bswap32(c);
			memcpy(sv.ring[(sv.wp + i) & 15], &c, 4);
		}
		sv.wp = (sv.wp + n) & 15;
	}
	const u8* l = &v_at(v, n - 1)->b;
	if (d.vin & 2)
		for (u32 i = 0; i < 3; i++)
			memcpy(&sv.nrm[i], l - (rv.nrm + i) * 4 - 4, 4);
	for (u32 i = 0; i < rv.ntex * 2; i++)
		memcpy(&sv.tex[i >> 1][i & 1], l - (rv.tex + i) * 4 - 4, 4);
	dir_piece(v, n, last);
}
