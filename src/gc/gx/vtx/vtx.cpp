//vertex loader : (vcd , vat) -> a decoded plan (cached) , the generic loader runs it , see vtx.h
#include "vtx.h"
#include "gc/gx/gx_cp.h"
#include <stddef.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

vtx_stats_t vtx_stats;

//plan cache , direct mapped on a hash of the key , cur[vat] is the plan of the last draw w/ that vat
#define VTX_CACHE 64
static vtx_plan* cache;
static vtx_plan* cur[8];
//absent matrix indices , from the cp matidx regs at vtx_begin
static gx_vtx dflt;
static u32 dflt_a, dflt_b;//the regs it was made from
//the caller's vertex buffer (vtx_buf) : what b_plan leaves at its default is there already in [0 , b_n)
static gx_vtx* b_buf;
static u32 b_cap, b_n;
static const vtx_plan* b_plan;
static bool dfl = true;//the loader writes the defaults
//out of ram array reads come from here
static u8 zeros[64];

static const u8 comp_bytes[8] = { 1, 1, 2, 2, 4, 4, 4, 4 };
static const u8 clr_bytes[8] = { 2, 3, 4, 2, 3, 4, 4, 4 };

static INLINE u32 idx_bytes(u32 mode)
{
	return mode == GX_VA_INDEX16 ? 2 : mode == GX_VA_INDEX8 ? 1
	                                                        : 0;
}

static f32 frac_scale(u32 bits)
{
	f32 s = 1;
	while (bits--)
		s *= 0.5f;
	return s;
}

//pos/tex scale : f32 (and undefined 5-7) as is , 8 bit ones only w/ byte dequant
static f32 pt_scale(u32 fmt, u32 shift, bool deq)
{
	if (fmt >= GX_F_F32 || (fmt <= GX_F_S8 && !deq))
		return 1;
	return frac_scale(shift);
}

static vtx_op* add(vtx_plan* p, u32 kind, u32 mode, u32 slot)
{
	vtx_op* o = &p->op[p->nops++];
	memset(o, 0, sizeof(*o));
	o->kind = (u8)kind;
	o->mode = (u8)mode;
	o->slot = (u8)slot;
	o->nidx = 1;
	o->scale = 1;
	return o;
}

u32 vtx_op_size(const vtx_op* o)
{
	if (o->kind == VOP_PNMTX || o->kind == VOP_TEXMTX)
		return 1;
	if (o->mode == GX_VA_DIRECT)
		return o->kind == VOP_CLR ? o->csz : o->cnt * o->csz;
	return idx_bytes(o->mode) * o->nidx;
}

void vtx_plan_build(vtx_plan* p, const u32* key)
{
	if (b_plan == p)
		b_plan = 0;
	memcpy(p->key, key, sizeof(p->key));
	static u32 builds;
	p->valid = true;
	p->build = ++builds;
	p->nops = 0;
	u32 lo = key[0], hi = key[1];
	const u32* v = key + 2;
	bool deq = VAT_BYTE_DEQUANT(v[0]) != 0;
	if (VCD_PNMTXIDX(lo))
		add(p, VOP_PNMTX, GX_VA_DIRECT, 0);
	for (u32 i = 0; i < 8; i++)
		if (VCD_TEXMTXIDX(lo, i))
			add(p, VOP_TEXMTX, GX_VA_DIRECT, i);
	u32 m = VCD_POS(lo);
	if (m)
	{
		vtx_op* o = add(p, VOP_POS, m, 0);
		o->fmt = (u8)VAT_POS_FMT(v[0]);
		o->cnt = VAT_POS_CNT(v[0]) ? 3 : 2;
		o->csz = comp_bytes[o->fmt];
		o->arr = GX_ARR_POS;
		o->scale = pt_scale(o->fmt, VAT_POS_SHIFT(v[0]), deq);
	}
	m = VCD_NRM(lo);
	if (m)
	{
		vtx_op* o = add(p, VOP_NRM, m, 0);
		o->fmt = (u8)VAT_NRM_FMT(v[0]);
		o->cnt = VAT_NRM_CNT(v[0]) ? 9 : 3;
		o->csz = comp_bytes[o->fmt];
		o->arr = GX_ARR_NRM;
		//s8 / s16 : 6 / 14 fraction bits , u8 / u16 : the integer as is (measured)
		o->scale = o->fmt == GX_F_S8 ? frac_scale(6) : o->fmt == GX_F_S16 ? frac_scale(14)
		                                                                  : 1;
		if (o->cnt == 9 && VAT_NRM_IDX3(v[0]) && m != GX_VA_DIRECT)
			o->nidx = 3;
	}
	for (u32 c = 0; c < 2; c++)
	{
		m = c ? VCD_CLR1(lo) : VCD_CLR0(lo);
		if (!m)
			continue;
		vtx_op* o = add(p, VOP_CLR, m, c);
		o->fmt = (u8)VAT_CLR_FMT(v[0], c);
		o->cnt = 1;
		o->csz = clr_bytes[o->fmt];
		o->arr = (u8)(GX_ARR_CLR0 + c);
	}
	for (u32 i = 0; i < 8; i++)
	{
		m = VCD_TEX(hi, i);
		if (!m)
			continue;
		vtx_op* o = add(p, VOP_TEX, m, i);
		o->fmt = (u8)vat_tex_fmt(v, i);
		o->cnt = vat_tex_cnt(v, i) ? 2 : 1;
		o->csz = comp_bytes[o->fmt];
		o->arr = (u8)(GX_ARR_TEX0 + i);
		o->scale = pt_scale(o->fmt, vat_tex_shift(v, i), deq);
	}
	p->size = 0;
	for (u32 i = 0; i < p->nops; i++)
		p->size += vtx_op_size(&p->op[i]);
	p->load = vtx_load_pick(p);
	p->w_nrm = p->w_clr = p->w_tex = p->ntex = 0;
	if (p->load == vtx_load_generic)
		return;
	u32 w = 0;
	for (u32 i = 0; i < p->nops; i++)
	{
		const vtx_op* o = &p->op[i];
		if (o->kind == VOP_NRM)
			p->w_nrm = (u8)w;
		else if (o->kind == VOP_CLR)
			p->w_clr = (u8)w;
		else if (o->kind == VOP_TEX && !p->ntex++)
			p->w_tex = (u8)w;
		w += vtx_op_size(o) / 4;
	}
}

//cnt components of fmt
static void rd_comps(gx_stream* s, const vtx_op* o, u32 cnt, f32* d)
{
	for (u32 i = 0; i < cnt; i++)
	{
		s32 x;
		switch (o->fmt)
		{
		case GX_F_U8:
			x = s->r8();
			break;
		case GX_F_S8:
			x = (s8)s->r8();
			break;
		case GX_F_U16:
			x = s->r16();
			break;
		case GX_F_S16:
			x = (s16)s->r16();
			break;
		default: {
			//bits as they are , never through an fpu register
			u32 w = s->r32();
			memcpy(&d[i], &w, 4);
			continue;
		}
		}
		d[i] = (f32)x * o->scale;
	}
}

//n bit field -> 8 bit , the top bits repeated below
static INLINE u8 ex4(u32 x)
{
	return (u8)(x << 4 | x);
}
static INLINE u8 ex5(u32 x)
{
	return (u8)(x << 3 | x >> 2);
}
static INLINE u8 ex6(u32 x)
{
	return (u8)(x << 2 | x >> 4);
}

static void rd_clr(gx_stream* s, u32 fmt, u8* d)
{
	switch (fmt)
	{
	case GX_C_RGB565: {
		u32 x = s->r16();
		d[0] = ex5(x >> 11);
		d[1] = ex6((x >> 5) & 63);
		d[2] = ex5(x & 31);
		d[3] = 255;
		break;
	}
	case GX_C_RGB888:
	case GX_C_RGB888X:
		d[0] = s->r8();
		d[1] = s->r8();
		d[2] = s->r8();
		d[3] = 255;
		if (fmt == GX_C_RGB888X)
			s->skip(1);
		break;
	case GX_C_RGBA4444: {
		u32 x = s->r16();
		d[0] = ex4(x >> 12);
		d[1] = ex4((x >> 8) & 15);
		d[2] = ex4((x >> 4) & 15);
		d[3] = ex4(x & 15);
		break;
	}
	case GX_C_RGBA6666: {
		u32 x = s->r8() << 16;
		x |= s->r8() << 8;
		x |= s->r8();
		d[0] = ex6(x >> 18);
		d[1] = ex6((x >> 12) & 63);
		d[2] = ex6((x >> 6) & 63);
		d[3] = ex6(x & 63);
		break;
	}
	default://rgba8888 (+ undefined 6/7)
		d[0] = s->r8();
		d[1] = s->r8();
		d[2] = s->r8();
		d[3] = s->r8();
		break;
	}
}

//an indexed read : n bytes at array[idx] + ofs , zeros outside ram
static void arr_stream(gx_stream* a, u32 arr, u32 idx, u32 ofs, u32 n)
{
	u32 pa = (gx_cpr.array_base[arr] + idx * gx_cpr.array_stride[arr] + ofs) & GX_PA_MASK;
	if (gx_ram_ok(pa, n))
		a->init_ram(pa, n);
	else
		a->init_host(zeros, n);
}

static INLINE u32 rd_idx(gx_stream* s, u32 mode)
{
	return mode == GX_VA_INDEX8 ? s->r8() : s->r16();
}

//*v = dflt , inline (gcc calls memcpy for it on arm)
static INLINE void vtx_dflt(gx_vtx* v)
{
#ifdef __ARM_NEON
	static_assert(GX_VTX_USED % 16 == 4 && offsetof(gx_vtx, pad) + 2 == GX_VTX_USED, "the last word");
	const u32* s = (const u32*)&dflt;
	u32* o = (u32*)v;
	for (u32 i = 0; i < GX_VTX_USED / 16; i++, s += 4, o += 4)
		vst1q_u32(o, vld1q_u32(s));
	*o = *s;
#else
	*v = dflt;
#endif
}

void vtx_load_generic(const vtx_plan* p, gx_stream* s, u32 n, gx_vtx* out)
{
	for (u32 k = 0; k < n; k++)
	{
		gx_vtx* v = &out[k];
		if (dfl)
			vtx_dflt(v);
		for (u32 i = 0; i < p->nops; i++)
		{
			const vtx_op* o = &p->op[i];
			gx_stream a;
			gx_stream* d = s;
			switch (o->kind)
			{
			case VOP_PNMTX:
				v->pnmtx = s->r8() & 63;
				continue;
			case VOP_TEXMTX:
				v->texmtx[o->slot] = s->r8() & 63;
				continue;
			case VOP_NRM:
				if (o->nidx == 3)
				{
					//nbt3 : the indices first , then a vector from each
					u32 ix[3];
					for (u32 j = 0; j < 3; j++)
						ix[j] = rd_idx(s, o->mode);
					f32* dst[3] = { v->nrm, v->bin, v->tan };
					for (u32 j = 0; j < 3; j++)
					{
						arr_stream(&a, o->arr, ix[j], j * 3 * o->csz, 3 * o->csz);
						rd_comps(&a, o, 3, dst[j]);
					}
					continue;
				}
				break;
			}
			if (o->mode != GX_VA_DIRECT)
			{
				u32 ix = rd_idx(s, o->mode);
				//a position index of all ones (0xFF , 0xFFFF) skips the vertex (measured)
				if (o->kind == VOP_POS)
					v->skip = 0;
				if (o->kind == VOP_POS && ix == (o->mode == GX_VA_INDEX8 ? 0xFFu : 0xFFFFu))
				{
					v->skip = 1;
					vtx_stats.skipped++;
				}
				arr_stream(&a, o->arr, ix, 0, o->kind == VOP_CLR ? o->csz : o->cnt * o->csz);
				d = &a;
			}
			switch (o->kind)
			{
			case VOP_POS:
				rd_comps(d, o, o->cnt, v->pos);
				break;
			case VOP_NRM: {
				f32 t[9];
				rd_comps(d, o, o->cnt, t);
				memcpy(v->nrm, t, 12);
				if (o->cnt == 9)
				{
					memcpy(v->bin, t + 3, 12);
					memcpy(v->tan, t + 6, 12);
				}
				break;
			}
			case VOP_CLR:
				rd_clr(d, o->fmt, v->clr[o->slot]);
				break;
			case VOP_TEX:
				rd_comps(d, o, o->cnt, v->tex[o->slot]);
				break;
			}
		}
	}
}

//word i of the vertex at p in the stream (guest order)
static INLINE u32 fw(const u8* p, u32 i)
{
	u32 v;
#if HOST_BIG_ENDIAN
	memcpy(&v, p + i * 4, 4);
#else
	memcpy(&v, p - i * 4 - 4, 4);
#endif
	return v;
}

//one loop for the whole vertex , NRM , CLR : there or not , NT texcoords (0 , 1 .. in order)
template<u32 NRM, u32 CLR, u32 NT>
static void vtx_load_fused(const vtx_plan* p, gx_stream* s, u32 n, gx_vtx* out)
{
	const u32 sz = 3 + NRM * 3 + CLR + NT * 2;
	const u8* q = s->p;
	for (u32 k = 0; k < n; k++)
	{
		gx_vtx* v = &out[k];
		if (dfl)
			vtx_dflt(v);
		u32 t[6];
		for (u32 i = 0; i < 3 + NRM * 3; i++)
			t[i] = fw(q, i);
		memcpy(v->pos, t, 12);
		if (NRM)
			memcpy(v->nrm, t + 3, 12);
		if (CLR)
		{
			u32 c = fw(q, 3 + NRM * 3);
#if !HOST_BIG_ENDIAN
			c = __builtin_bswap32(c);
#endif
			memcpy(v->clr[0], &c, 4);
		}
		u32 x[4];
		for (u32 i = 0; i < NT * 2; i++)
			x[i] = fw(q, 3 + NRM * 3 + CLR + i);
		memcpy(v->tex, x, NT * 8);
#if HOST_BIG_ENDIAN
		q += sz * 4;
#else
		q -= sz * 4;
#endif
	}
	s->skip(n * sz * 4);
}

vtx_load_fn* vtx_load_pick(const vtx_plan* p)
{
	static vtx_load_fn* const f[2][2][3] = {
		{ { vtx_load_fused<0, 0, 0>, vtx_load_fused<0, 0, 1>, vtx_load_fused<0, 0, 2> }, { vtx_load_fused<0, 1, 0>, vtx_load_fused<0, 1, 1>, vtx_load_fused<0, 1, 2> } },
		{ { vtx_load_fused<1, 0, 0>, vtx_load_fused<1, 0, 1>, vtx_load_fused<1, 0, 2> }, { vtx_load_fused<1, 1, 0>, vtx_load_fused<1, 1, 1>, vtx_load_fused<1, 1, 2> } }
	};
	u32 pos = 0, nrm = 0, clr = 0, nt = 0;
	for (u32 i = 0; i < p->nops; i++)
	{
		const vtx_op* o = &p->op[i];
		if (o->mode != GX_VA_DIRECT)
			return vtx_load_generic;
		if (o->kind == VOP_POS && o->fmt >= GX_F_F32 && o->cnt == 3)
			pos = 1;
		else if (o->kind == VOP_NRM && o->fmt >= GX_F_F32 && o->cnt == 3)
			nrm = 1;
		else if (o->kind == VOP_CLR && o->slot == 0 && o->fmt >= GX_C_RGBA8888)
			clr = 1;
		else if (o->kind == VOP_TEX && o->slot == nt && nt < 2 && o->fmt >= GX_F_F32 && o->cnt == 2)
			nt++;
		else
			return vtx_load_generic;
	}
	return pos ? f[nrm][clr][nt] : vtx_load_generic;
}

static u32 key_hash(const u32* k)
{
	u32 h = 0x811C9DC5;
	for (u32 i = 0; i < 5; i++)
		h = (h ^ k[i]) * 0x01000193;
	return (h ^ h >> 15) & (VTX_CACHE - 1);
}

static vtx_plan* plan_get(u32 vat)
{
	const u32* va = gx_cpr.vat[vat];
	vtx_plan* p = cur[vat];
	if (p && p->valid && !((p->key[0] ^ gx_cpr.vcd[0]) | (p->key[1] ^ gx_cpr.vcd[1]) | (p->key[2] ^ va[0]) | (p->key[3] ^ va[1]) | (p->key[4] ^ va[2])))
		return p;
	u32 key[5] = { gx_cpr.vcd[0], gx_cpr.vcd[1], va[0], va[1], va[2] };
	p = &cache[key_hash(key)];
	if (!p->valid || memcmp(p->key, key, sizeof(key)))
	{
		vtx_plan_build(p, key);
		vtx_stats.builds++;
	}
	cur[vat] = p;
	return p;
}

bool vtx_init()
{
	cache = (vtx_plan*)calloc(VTX_CACHE, sizeof(vtx_plan));
	return cache != 0;
}

void vtx_reset()
{
	memset(cache, 0, VTX_CACHE * sizeof(vtx_plan));
	memset(cur, 0, sizeof(cur));
	memset(&dflt, 0, sizeof(dflt));
	dflt_a = dflt_b = 0;
	b_plan = 0;
	memset(&vtx_stats, 0, sizeof(vtx_stats));
}

void vtx_term()
{
	free(cache);
	cache = 0;
}

const vtx_plan* vtx_plan_of(u32 vat)
{
	return plan_get(vat & 7);
}

void vtx_buf(gx_vtx* b, u32 n)
{
	b_buf = b;
	b_cap = b ? n : 0;
	b_plan = 0;
}

void vtx_cp_changed(u32 reg)
{
	//the plan of a vat is looked up again at its next draw (cur[] is a hint , keys are compared anyway)
	switch (reg & 0xF0)
	{
	case CPR_VCD_LO:
	case CPR_VCD_HI:
		memset(cur, 0, sizeof(cur));
		break;
	case CPR_VAT_A:
	case CPR_VAT_B:
	case CPR_VAT_C:
		cur[reg & 7] = 0;
		break;
	}
}

void vtx_inval()
{
	vtx_stats.invals++;
}

void vtx_begin(u32 vat)
{
	plan_get(vat & 7);
	u32 a = gx_cpr.matidx[0], b = gx_cpr.matidx[1];
	if (a == dflt_a && b == dflt_b)
		return;
	dflt_a = a;
	dflt_b = b;
	b_plan = 0;
	dflt.pnmtx = a & 63;
	for (u32 i = 0; i < 4; i++)
		dflt.texmtx[i] = (a >> (6 + 6 * i)) & 63;
	for (u32 i = 0; i < 4; i++)
		dflt.texmtx[4 + i] = (b >> (6 * i)) & 63;
}

void vtx_load(u32 vat, gx_stream* s, u32 n, gx_vtx* out)
{
	vtx_plan* p = plan_get(vat & 7);
	u32 o = (u32)(out - b_buf);
	if (out < b_buf || o + n > b_cap)
	{
		p->load(p, s, n, out);
		return;
	}
	if (b_plan != p)
	{
		b_plan = p;
		b_n = 0;
	}
	//the ones w/ the defaults , then the new ones
	u32 k = o >= b_n ? 0 : o + n <= b_n ? n
	                                    : b_n - o;
	if (k)
	{
		dfl = false;
		p->load(p, s, k, out);
		dfl = true;
	}
	if (k == n)
		return;
	p->load(p, s, n - k, out + k);
	b_n = o <= b_n ? o + n : b_n;
}
