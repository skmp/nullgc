//the counters (gx_count.h) , all on the gx thread
//a draw's vertices are kept (as in the stream) till its end , each gets the number of the first one in the draw w/ the same bytes
//(cid) : what a table finds is a compare of these . the models run then , over all of the draw's vertices (what a lookup before the
//transform sees) and over the ones xc_new was asked for (after it)
#include "gx_count.h"
#if NGC_GX_COUNT
#include "gc/gx/gx_cp.h"
#include "gc/gx/gx_stream.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/sw/sw_gold_fmt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

const char* gxc_file;
u32 gxc_keep = 4;
bool gxc_on;

#define V_MAX 65536
#define V_SZ 144
#define N_MAX (V_MAX * 4)

//---- a draw's vertices
static u8* vm;//V_MAX * V_SZ , vertex i's bytes end at ve(i) as in the stream
static u32 *cid, *pid, *wid;//the first w/ the same bytes , the same position ; its window
static u32 *nq, *ne;//what xc_new was asked for , in order : the vertex , bit 31 : found ; the table's epoch
static u8* need;
static struct
{
	bool on;
	u32 prim, n, vn, sz;
	u32 pofs, psz, pmode;//position : bytes from the vertex's start , how many , GX_VA_*
	bool f3;//3 floats
	bool idx;//something is indexed
	u32 nn, xvb;
	const u8* pp;//the piece's first vertex
	u32 pb;//its number
	u32 ep;
} v;
static u32 wn;//windows
static u32 xi[80];//window place -> vertex

static INLINE const u8* ve(u32 i)
{
	return vm + V_MAX * V_SZ - i * v.sz;
}
static INLINE u32 rd32(const u8* p)
{
	u32 w;
	memcpy(&w, p, 4);
	return w;
}
//the raw position : 3 words of floats , else its bytes , 0 behind them
static INLINE void posw(const u8* e, u32 ofs, u32 psz, u32 w[3])
{
	const u8* p = e - ofs;
	if (psz == 12)
	{
		w[0] = rd32(p - 4);
		w[1] = rd32(p - 8);
		w[2] = rd32(p - 12);
		return;
	}
	w[0] = w[1] = w[2] = 0;
	for (u32 i = 0; i < psz && i < 12; i++)
		w[i / 4] = w[i / 4] << 8 | p[-1 - (s32)i];
}
static u64 hash(const u8* p, u32 n)
{
	u64 h = 0x9E3779B97F4A7C15ull ^ n;
	for (; n >= 4; n -= 4, p += 4)
	{
		h = (h ^ rd32(p)) * 0xD6E8FEB86659FD93ull;
		h ^= h >> 32;
	}
	for (; n; n--)
		h = (h ^ *p++) * 0xD6E8FEB86659FD93ull;
	return h ^ h >> 29;
}

//the first one w/ these bytes : a table of 2^17 , cleared by its generation
#define T_N 131072
struct t_ent
{
	u32 gen, i;
};
static t_ent *t_c, *t_p;
static u32 t_gen;
static u32 first_of(t_ent* t, const u8* p, u32 n, u32 ofs, u32 i)
{
	for (u32 k = (u32)hash(p, n) & (T_N - 1);; k = (k + 1) & (T_N - 1))
	{
		if (t[k].gen != t_gen)
		{
			t[k] = { t_gen, i };
			return i;
		}
		if (!memcmp(ve(t[k].i) - ofs - n, p, n))
			return t[k].i;
	}
}

//what this frame's earlier draws had , by a 64 bit hash (not compared) : the last draw , the state's number then
#define F_N 524288
struct f_ent
{
	u64 h;
	u32 gen, draw, st;
};
static f_ent* fr;
static u32 fr_gen, fr_n, dn, sn;//frame , entries , draw , state (of what a packed vertex is made from)

//---- totals
#define PR_N 8
#define SZ_N 10
static const u32 sz_hi[SZ_N] = { 3, 4, 8, 16, 32, 60, 128, 256, 1024, ~0u };
#define RL_N 8
static const u32 rl_hi[RL_N] = { 1, 2, 4, 8, 16, 32, 64, ~0u };
//what a write is about
enum
{
	W_POS,
	W_NRM,
	W_POST,
	W_IDX,
	W_LIGHT,
	W_CHAN,
	W_TEXGEN,
	W_VIEW,
	W_XFO,
	W_VFMT,
	W_ARR,
	W_TEX,
	W_TEV,
	W_TEVC,
	W_PE,
	W_SCIS,
	W_OP,
	W_BPO,
	W_N
};
static const char* const w_name[W_N] = { "pos/tex matrices", "normal matrices", "post matrices", "matrix indices", "lights", "channels", "texgens",
                                         "viewport/projection", "xf other", "vertex format", "arrays", "textures", "tev", "tev colors", "blend/z/fog", "scissor/lines", "copy/sync/tmem ops", "bp other" };
#define W_MTX (1u << W_POS | 1u << W_NRM | 1u << W_POST | 1u << W_IDX)
#define W_XF (W_MTX | 1u << W_LIGHT | 1u << W_CHAN | 1u << W_TEXGEN | 1u << W_VIEW | 1u << W_XFO)
#define W_VERT (W_XF | 1u << W_VFMT)
#define MD_N 14
//a model's : vertices asked , found w/ the table emptied as now , found w/ it kept for all of the draw ; first words and whole vertices
//compared
struct mdl
{
	u64 n, hit, hit_d, cmp, full;
};
static struct
{
	u64 frames, draws, verts, bytes, pieces, windows, need, ask, hit, vbytes, hbytes;
	u64 m_new, m_evict, m_empty, m_earlier, m_earlier_st;//what the misses were
	u64 d_all, d_pos;//distinct in a draw : bytes , position
	u64 f_all, f_st;//of the distinct ones : in an earlier draw of the frame , w/ the same state
	u64 nd_all;//distinct among the needed
	u64 dist[5], dist_w[5];//all vertices : how far back the last one w/ the same bytes is , the same window's
	u64 ndist[5], ndist_w[5];//the ones xc_new found
	u64 put_w, put_p, put_r, puts;
	u64 odd;//found , but not asked for since the table was emptied : the counters are wrong
	u64 idx_draws, idx_verts;
	u64 ad_ask, ad_hit, ad_same;//by address , the table never emptied
	mdl a[MD_N], q[MD_N];
	u64 hist[PR_N][SZ_N], hv[PR_N][SZ_N];
	u64 pr[PR_N][4];//by primitive : vertices , again in the draw , asked for , found
	u64 cls[10];
	u64 net[W_N], wr[W_N];
	u64 run[3][RL_N], rund[3][RL_N];
} c;

//---- the models
enum
{
	K_IDEAL,
	K_MUL,//the raw position times two odd numbers , as xc_new does w/ the packed one
	K_ADD,//(x + 2 y + 4 z) >> 13
	K_XOR,//x ^ y >> 5 ^ z >> 10 , folded
	K_X,//x >> 12
	K_IDX,//the position's index
	K_LAST
};
struct mk
{
	const char* name;
	u32 kind, n;
};
static const mk mds[MD_N] = {
	{ "every vertex of the draw (no limit)", K_IDEAL, 0 },
	{ "multiplied position , 256", K_MUL, 256 },
	{ "multiplied position , 64", K_MUL, 64 },
	{ "cheap bits : (x + 2y + 4z) >> 13 , 256", K_ADD, 256 },
	{ "cheap bits : (x + 2y + 4z) >> 13 , 64", K_ADD, 64 },
	{ "cheap bits : x ^ y>>5 ^ z>>10 folded , 256", K_XOR, 256 },
	{ "cheap bits : x ^ y>>5 ^ z>>10 folded , 64", K_XOR, 64 },
	{ "cheap bits : x >> 12 , 256", K_X, 256 },
	{ "array index (indexed draws only) , 256", K_IDX, 256 },
	{ "array index (indexed draws only) , 64", K_IDX, 64 },
	{ "the last 2 that weren't found", K_LAST, 2 },
	{ "the last 4 that weren't found", K_LAST, 4 },
	{ "the last 8 that weren't found", K_LAST, 8 },
	{ "the last 16 that weren't found", K_LAST, 16 },
};
template<u32 K>
static INLINE u32 key(const u32 w[3])
{
	if (K == K_MUL)
		return (w[0] * 0x9E3779B1u ^ w[1] * 0x85EBCA77u ^ w[2] * 0xC2B2AE3Du) >> 24;
	if (K == K_ADD)
		return (w[0] + (w[1] << 1) + (w[2] << 2)) >> 13;
	if (K == K_XOR)
	{
		u32 t = w[0] ^ w[1] >> 5 ^ w[2] >> 10;
		return t ^ t >> 15;
	}
	return w[0] >> 12;
}
static u32 key_of(u32 kind, const u32 w[3])
{
	return kind == K_MUL ? key<K_MUL>(w) : kind == K_ADD   ? key<K_ADD>(w)
	                                       : kind == K_XOR ? key<K_XOR>(w)
	                                         : kind == K_X ? key<K_X>(w)
	                                                       : w[0];
}
//n vertices : seq (0 : all of them) , their epochs (0 : their pieces' : ep_of)
static u32* pe_;//a vertex's piece
static void model(u32 m, mdl* o, const u32* seq, const u32* ep, u32 n, bool keep)
{
	const mk* k = &mds[m];
	if (k->kind == K_IDX && v.pmode < GX_VA_INDEX8)
		return;
	static u32 tab[256];
	static u8 seen[V_MAX];
	u32 last[16], nl = 0, e0 = ~0u;
	memset(tab, 0xFF, sizeof(tab));
	memset(last, 0xFF, sizeof(last));
	if (k->kind == K_IDEAL)
		memset(seen, 0, v.vn);
	u64 hit = 0, cmp = 0, full = 0;
	for (u32 i = 0; i < n; i++)
	{
		const u32 x = seq ? seq[i] & 0x7FFFFFFF : i, e = ep ? ep[i] : pe_[i], id = cid[x];
		if (e != e0 && !keep)
		{
			memset(tab, 0xFF, sizeof(tab));
			memset(last, 0xFF, sizeof(last));
			if (k->kind == K_IDEAL)
				memset(seen, 0, v.vn);
		}
		e0 = e;
		if (k->kind == K_IDEAL)
		{
			hit += seen[id];
			seen[id] = 1;
			continue;
		}
		if (k->kind == K_LAST)
		{
			bool h = false;
			for (u32 j = 0; j < k->n && !h; j++)
			{
				const u32 l = last[(nl - 1 - j) & 15];
				if (l == ~0u)
					break;
				cmp++;
				full += pid[l] == pid[x];
				h = l == id;
			}
			hit += h;
			if (!h)
				last[nl++ & 15] = id;
			continue;
		}
		u32 w[3];
		posw(ve(x), v.pofs, v.psz, w);
		u32* t = &tab[key_of(k->kind, w) & (k->n - 1)];
		if (*t != ~0u)
		{
			cmp++;
			full += pid[*t] == pid[x];
		}
		if (*t == id)
			hit++;
		else
			*t = id;
	}
	if (keep)
	{
		o->hit_d += hit;
		return;
	}
	o->n += n;
	o->hit += hit;
	o->cmp += cmp;
	o->full += full;
}

//by the vertex's address in the ring , 256 places , never emptied
struct ad_ent
{
	const u8* a;
	u64 h;
};
static ad_ent adt[256];
static void by_addr(const u8* p, u32 n)
{
	for (u32 i = 0; i < n; i++, p -= v.sz)
	{
		ad_ent* e = &adt[((uintptr_t)p >> 2) & 255];
		const u64 h = hash(p - v.sz, v.sz);
		c.ad_ask++;
		if (e->a == p)
		{
			c.ad_hit++;
			c.ad_same += e->h == h;
		}
		*e = { p, h };
	}
}

//---- kept for the bench
struct kd
{
	u32 sz, pofs, psz, n, nn;
	u8* b;//n * sz , as in the stream
	u32 *q, *p;//asked for ; the pieces
};
static kd* k_l;
static u32 k_n, k_cap;
static void keep_draw()
{
	if (c.frames >= gxc_keep || !v.vn || !v.sz)
		return;
	if (k_n == k_cap)
	{
		const u32 nc = k_cap * 2 + 1024;
		kd* m = (kd*)realloc(k_l, nc * sizeof(kd));
		if (!m)
			return;
		k_l = m;
		k_cap = nc;
	}
	kd d = { v.sz, v.pofs, v.psz, v.vn, v.nn, (u8*)malloc(v.vn * v.sz + 16), (u32*)malloc(v.nn * 4 + 4), (u32*)malloc(v.vn * 4) };
	if (!d.b || !d.q || !d.p)
		return;
	memcpy(d.b + 16, ve(v.vn), v.vn * v.sz);
	for (u32 i = 0; i < v.nn; i++)
		d.q[i] = nq[i] & 0x7FFFFFFF;
	memcpy(d.p, pe_, v.vn * 4);
	k_l[k_n++] = d;
}

//---- draws : what changed since the last one
static u32 wr_any;//written , W_*
static gx_cp_regs o_cp;
static gx_xf_regs o_xf;
static gx_snap o_bp;
static bool o_ok, r_brk;
static u32 o_vat, o_prim;
static u32 rl[3];//the runs so far
#define CB_N 256
static struct
{
	u32 m;
	u64 n;
} cb[CB_N];
static u32 cbn;

static u32 xf_what(u32 a)
{
	if (a < 0x100)
		return W_POS;
	if (a >= XF_NRM_MTX && a < 0x460)
		return W_NRM;
	if (a >= XF_POST_MTX && a < 0x600)
		return W_POST;
	if (a >= XF_LIGHTS && a < 0x680)
		return W_LIGHT;
	if (a == XF_MATIDX_A || a == XF_MATIDX_B)
		return W_IDX;
	if (a >= XF_NUM_COLORS && a < XF_DUALTEX)
		return W_CHAN;
	if (a == XF_DUALTEX || (a >= XF_NUM_TEXGENS && a < XF_POST + 8))
		return W_TEXGEN;
	if (a >= XF_VIEWPORT && a <= XF_PROJ_TYPE)
		return W_VIEW;
	return W_XFO;
}
static u32 cp_what(u32 r)
{
	r &= 0xF0;
	return r == CPR_MATIDX_A || r == CPR_MATIDX_B ? W_IDX : r >= CPR_ARRAY_BASE ? W_ARR
	                                                                            : W_VFMT;
}
static u32 bp_what(u32 r)
{
	if ((r >= 0x80 && r < 0xC0) || (r >= BP_TC_SCALE && r < BP_TC_SCALE + 16))
		return W_TEX;
	if ((r & 0xF8) == BP_TEV_REG_LO)
		return W_TEVC;
	if (r == BP_GENMODE || (r >= BP_IND_MTX && r < 0x20) || (r >= 0x25 && r < 0x30) || (r >= 0xC0 && r < 0xE0) || (r >= 0xF6 && r < 0xFE))
		return W_TEV;
	if ((r >= BP_ZMODE && r <= BP_FIELD_MASK) || (r >= BP_FOG_RANGE && r < 0xF6))
		return W_PE;
	if ((r >= BP_SCISSOR_TL && r <= BP_LINE_PT) || r == BP_SCISSOR_OFS)
		return W_SCIS;
	if ((r >= BP_DRAW_DONE && r <= BP_COPY_FILTER1) || (r >= BP_PRELOAD_ADDR && r <= BP_TEX_INVAL))
		return W_OP;
	return W_BPO;
}

void gxc_cp(u32 reg)
{
	wr_any |= 1u << cp_what(reg);
}
void gxc_xf(u32 a, u32 n)
{
	for (u32 i = 0; i < n; i++)
		wr_any |= 1u << xf_what(a + i);
}
void gxc_bp(u32 reg)
{
	if (reg == BP_MASK)
		return;
	const u32 w = bp_what(reg);
	wr_any |= 1u << w;
	//a copy , a draw done .. between two draws : not one
	r_brk = r_brk || reg == BP_DRAW_DONE || reg == BP_TOKEN || reg == BP_TOKEN_INT || reg == BP_COPY || reg == BP_PRELOAD || reg == BP_TLUT_LOAD || reg == BP_TEX_INVAL;
}

static u32 net_change(u32 vat)
{
	u32 r = 0;
	if (!o_ok)
		return ~0u >> (32 - W_N);
	for (u32 i = 0; i < 2; i++)
		r |= (u32)(o_cp.matidx[i] != gx_cpr.matidx[i]) << W_IDX | (u32)(o_cp.vcd[i] != gx_cpr.vcd[i]) << W_VFMT;
	r |= (u32)(memcmp(o_cp.vat[o_vat], gx_cpr.vat[vat], sizeof(o_cp.vat[0])) != 0) << W_VFMT;
	r |= (u32)(memcmp(o_cp.array_base, gx_cpr.array_base, 48) || memcmp(o_cp.array_stride, gx_cpr.array_stride, 48)) << W_ARR;
	if (wr_any & W_XF)
	{
		for (u32 i = 0; i < XF_MEM_SIZE; i++)
			r |= (u32)(o_xf.mem[i] != gx_xf.mem[i]) << xf_what(i);
		for (u32 i = 0; i < XF_REG_SIZE; i++)
			r |= (u32)(o_xf.reg[i] != gx_xf.reg[i]) << xf_what(XF_REG_BASE + i);
	}
	if (wr_any & ~W_VERT)
	{
		for (u32 i = 0; i < GX_BP_REGS; i++)
			r |= (u32)(i != BP_MASK && o_bp.bp[i] != gx_bp.bp[i]) << bp_what(i);
		r |= (u32)(memcmp(o_bp.tevreg, gx_bp.tevreg, sizeof(o_bp.tevreg)) != 0) << W_TEVC;
	}
	return r;
}

static u32 bucket(const u32* hi, u32 x)
{
	u32 i = 0;
	while (x > hi[i])
		i++;
	return i;
}
static void run_end(u32 k)
{
	if (!rl[k])
		return;
	const u32 b = bucket(rl_hi, rl[k]);
	c.run[k][b]++;
	c.rund[k][b] += rl[k];
	rl[k] = 0;
}

void gxc_draw(u32 prim, u32 vat, u32 count, const vtx_plan* p)
{
	const u32 nw = net_change(vat);
	for (u32 i = 0; i < W_N; i++)
	{
		c.net[i] += nw >> i & 1;
		c.wr[i] += wr_any >> i & 1;
	}
	const u32 ops = r_brk ? 1u << W_OP : 0, x = (nw & ~(1u << W_OP)) | ops;
	const u32 tev = 1u << W_TEV | 1u << W_TEVC | 1u << W_PE;
	u32 k = !wr_any && !x ? 0 : !x                                  ? 1
	                            : !(x & ~W_MTX)                     ? 2
	                              : x == 1u << W_TEX                ? 3
	                                : !(x & ~tev)                   ? 4
	                                  : !(x & ~(tev | 1u << W_TEX)) ? 5
	                                    : x == 1u << W_VFMT         ? 6
	                                      : !(x & ~W_XF)            ? 7
	                                        : !(x & ~W_VERT)        ? 8
	                                                                : 9;
	c.cls[k]++;
	u32 i = 0;
	while (i < cbn && cb[i].m != x)
		i++;
	if (i == cbn && cbn < CB_N)
		cb[cbn++].m = x;
	if (i < cbn)
		cb[i].n++;
	//could be one w/ the draw before : the same state and a primitive whose vertices just go on ; .. any triangles (as a list of
	//indices) ; the same bp state (the core's draw goes on , the vertices are other ones)
	const bool list = prim == o_prim && (prim <= GX_PRIM_TRIS || prim == GX_PRIM_LINES || prim == GX_PRIM_POINTS), tri = prim < GX_PRIM_LINES && o_prim < GX_PRIM_LINES;
	const bool j[3] = { !x && list, !x && tri, !(x & ~(W_VERT | 1u << W_ARR)) && tri };
	for (u32 q = 0; q < 3; q++)
	{
		if (!j[q])
			run_end(q);
		rl[q]++;
	}
	if ((nw & (W_VERT | 1u << W_ARR | 1u << W_TEX)))
		sn++;
	if (wr_any || !o_ok || o_vat != vat)
	{
		o_cp = gx_cpr;
		o_xf = gx_xf;
		o_bp = gx_bp;
	}
	o_ok = true;
	o_vat = vat;
	o_prim = prim;
	wr_any = 0;
	r_brk = false;

	const u32 b = bucket(sz_hi, count);
	c.hist[prim][b]++;
	c.hv[prim][b] += count;
	memset((void*)&v, 0, sizeof(v));
	v.on = true;
	v.prim = prim;
	v.n = count;
	v.sz = p->size;
	u32 ofs = 0;
	for (u32 q = 0; q < p->nops; q++)
	{
		const vtx_op* o = &p->op[q];
		v.idx = v.idx || o->mode >= GX_VA_INDEX8;
		if (o->kind == VOP_POS)
		{
			v.pofs = ofs;
			v.psz = vtx_op_size(o);
			v.pmode = o->mode;
		}
		ofs += vtx_op_size(o);
	}
	t_gen++;
	dn++;
}

void gxc_piece(const gx_stream* s, u32 n)
{
	if (!v.on || !v.sz)
		return;
	v.pp = s->p;
	v.pb = v.vn;
	c.pieces++;
	memcpy(vm + V_MAX * V_SZ - (v.vn + n) * v.sz, s->p - n * v.sz, n * v.sz);
	for (u32 i = 0; i < n; i++)
	{
		const u32 x = v.vn + i;
		const u8* e = ve(x);
		cid[x] = first_of(t_c, e - v.sz, v.sz, 0, x);
		pid[x] = v.psz ? first_of(t_p, e - v.pofs - v.psz, v.psz, v.pofs, x) : 0;
		pe_[x] = c.pieces;
		wid[x] = wn + 1 + i / 60;
		need[x] = 0;
	}
	if (!v.idx)
		by_addr(s->p, n);
	v.vn += n;
}

void gxc_window(const u8* const* s, u32 i0, u32 m, u32 vb)
{
	wn++;
	c.windows++;
	v.xvb = vb;
	for (u32 i = 0; i < m; i++)
	{
		const u32 x = v.sz ? v.pb + (u32)(v.pp - s[i]) / v.sz : 0;
		xi[i0 + i] = x;
		wid[x] = wn;
	}
}
void gxc_move(u32 a, u32 o)
{
	xi[o] = xi[a];
}
void gxc_new(u32 i, bool hit)
{
	if (v.nn >= N_MAX)
		return;
	need[xi[i]] = 1;
	nq[v.nn] = xi[i] | (u32)hit << 31;
	ne[v.nn++] = v.ep;
}
void gxc_empty(bool)
{
	v.ep++;
}
void gxc_put(u32 n, u32 np, u32 nr)
{
	c.puts++;
	c.put_w += n;
	c.put_p += np;
	c.put_r += nr;
}

static u32 far(u32 n)
{
	return n <= 8 ? 0 : n <= 16      ? 1
	                    : n <= 64    ? 2
	                      : n <= 256 ? 3
	                                 : 4;
}

void gxc_draw_end()
{
	if (!v.on)
		return;
	v.on = false;
	c.draws++;
	c.verts += v.vn;
	c.bytes += (u64)v.vn * v.sz;
	if (v.idx)
	{
		c.idx_draws++;
		c.idx_verts += v.vn;
	}
	static u32 *lst, *em;//the last one w/ these bytes ; the epoch it was placed in (+ 1)
	if (!lst)
	{
		lst = (u32*)malloc(V_MAX * 4);
		em = (u32*)malloc(V_MAX * 4);
	}
	if (!lst || !em)
		return;
	c.pr[v.prim][0] += v.vn;
	for (u32 i = 0; i < v.vn; i++)
	{
		c.pr[v.prim][1] += cid[i] != i;
		c.need += need[i];
		c.d_pos += pid[i] == i;
		em[i] = 0;
		if (cid[i] == i)
			c.d_all++;
		else
		{
			const u32 b = far(i - lst[cid[i]]);
			c.dist[b]++;
			c.dist_w[b] += wid[lst[cid[i]]] == wid[i];
		}
		lst[cid[i]] = i;
	}
	//earlier draws : 0 none , 1 there , 2 there w/ the state as it is
	static u8* ear;
	if (!ear)
		ear = (u8*)malloc(V_MAX);
	if (!ear)
		return;
	for (u32 i = 0; i < v.vn; i++)
	{
		if (cid[i] != i)
			continue;
		const u64 h = hash(ve(i) - v.sz, v.sz);
		u32 k = (u32)(h >> 20) & (F_N - 1);
		while (fr[k].gen == fr_gen && fr[k].h != h)
			k = (k + 1) & (F_N - 1);
		f_ent* e = &fr[k];
		const bool was = e->gen == fr_gen;
		ear[i] = !was ? 0 : e->st == sn ? 2
		                                : 1;
		c.f_all += was;
		c.f_st += ear[i] == 2;
		if (!was && fr_n >= F_N / 4 * 3)
			continue;
		fr_n += !was;
		*e = { h, fr_gen, dn, sn };
	}
	//what xc_new found and didn't
	c.ask += v.nn;
	u32 nh = 0;
	for (u32 i = 0; i < v.nn; i++)
	{
		const u32 x = nq[i] & 0x7FFFFFFF, id = cid[x];
		if (nq[i] >> 31)
		{
			nh++;
			c.odd += em[id] != ne[i] + 1;
			const u32 b = far(x > lst[id] ? x - lst[id] : 0);
			c.ndist[b]++;
			c.ndist_w[b] += wid[lst[id]] == wid[x];
		}
		else if (!em[id])
		{
			c.nd_all++;
			if (ear[id])
				(ear[id] == 2 ? c.m_earlier_st : c.m_earlier)++;
			else
				c.m_new++;
		}
		else if (em[id] == ne[i] + 1)
			c.m_evict++;
		else
			c.m_empty++;
		em[id] = ne[i] + 1;
		lst[id] = x;
	}
	c.hit += nh;
	c.pr[v.prim][2] += v.nn;
	c.pr[v.prim][3] += nh;
	c.vbytes += (u64)(v.nn - nh) * v.xvb;
	c.hbytes += (u64)nh * v.xvb;
	for (u32 m = 0; m < MD_N; m++)
	{
		model(m, &c.a[m], 0, 0, v.vn, false);
		model(m, &c.a[m], 0, 0, v.vn, true);
		if (!v.nn)
			continue;
		model(m, &c.q[m], nq, ne, v.nn, false);
		model(m, &c.q[m], nq, ne, v.nn, true);
	}
	keep_draw();
}

void gxc_frame()
{
	c.frames++;
	fr_gen++;
	fr_n = 0;
}

static bool o_nj, o_nr;
void gxc_open()
{
	vm = (u8*)malloc(V_MAX * V_SZ + 16) + 16;
	cid = (u32*)malloc(V_MAX * 4);
	pid = (u32*)malloc(V_MAX * 4);
	wid = (u32*)malloc(V_MAX * 4);
	pe_ = (u32*)malloc(V_MAX * 4);
	need = (u8*)malloc(V_MAX);
	nq = (u32*)malloc(N_MAX * 4);
	ne = (u32*)malloc(N_MAX * 4);
	t_c = (t_ent*)calloc(T_N, sizeof(t_ent));
	t_p = (t_ent*)calloc(T_N, sizeof(t_ent));
	fr = (f_ent*)calloc(F_N, sizeof(f_ent));
	fr_gen = t_gen = 1;
	gxc_on = cid && pid && wid && pe_ && need && nq && ne && t_c && t_p && fr;
	if (!gxc_on)
		printf("gx count: no memory\n");
	//(each draw is looked at alone , all of its vertices asked for)
	o_nj = xf_no_join;
	o_nr = xf_no_reuse;
	if (gxc_on)
		xf_no_join = xf_no_reuse = true;
}

static f64 pc(u64 a, u64 b)
{
	return b ? 100.0 * (f64)a / (f64)b : 0;
}

//---- how long the tables take here
static u64 ns()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000000000ull + t.tv_nsec;
}
static INLINE bool same(const u8* a, const u8* b, u32 sz)
{
	a -= sz;
	b -= sz;
	for (; sz >= 4; sz -= 4, a += 4, b += 4)
		if (rd32(a) != rd32(b))
			return false;
	for (; sz; sz--)
		if (*a++ != *b++)
			return false;
	return true;
}
struct b_ent
{
	u32 ep;
	const u8* s;
	u32 h, at;
};
static b_ent b_t[256];
static u32 b_ep, b_sink;
#define B_TOUCH 100
#define B_ADDR 101
//which vertices of d
enum
{
	B_ALL,
	B_ASK,//the ones xc_new was asked for
	B_3x2//0 1 2 0 1 2 3 4 5 3 .. : each second three are found , 3 back
};
static INLINE u32 b_count(const kd* d, u32 l)
{
	return l == B_ALL ? d->n : l == B_ASK ? d->nn
	                                      : d->n / 3 * 6;
}
template<u32 K, u32 N>
static __attribute__((noinline)) u32 b_run(const kd* d, u32 l)
{
	const u8* e = d->b + 16 + d->n * d->sz;
	const u32 n = b_count(d, l), sz = d->sz, ofs = d->pofs, psz = d->psz;
	u32 at = 0, r = 0, nl = 0, p = ~0u;
	const u8* last[16];
	u32 la[16];
	for (u32 i = 0; i < n; i++)
	{
		const u32 x = l == B_ALL ? i : l == B_ASK ? d->q[i]
		                                          : i / 6 * 3 + i % 3;
		const u8* s = e - x * sz;
		if (d->p[x] != p)
		{
			p = d->p[x];
			b_ep++;
			nl = 0;
		}
		u32 w[3];
		posw(s, ofs, psz, w);
		if (K == B_TOUCH)
		{
			r += w[0] ^ w[1] ^ w[2];
			continue;
		}
		if (K == K_LAST)
		{
			const u32 m = nl < N ? nl : N;
			u32 j = 1;
			for (; j <= m; j++)
				if (rd32(last[(nl - j) & 15] - ofs - 4) == w[0] && same(last[(nl - j) & 15], s, sz))
					break;
			if (j <= m)
			{
				r += la[(nl - j) & 15];
				continue;
			}
			last[nl & 15] = s;
			la[nl++ & 15] = at;
			r += at++;
			continue;
		}
		const u32 k = K == B_ADDR ? (u32)((uintptr_t)s >> 2) : key<K>(w);
		b_ent* t = &b_t[k & (N - 1)];
		if (t->ep == b_ep && (K == B_ADDR ? t->s == s : t->h == w[0] && same(t->s, s, sz)))
		{
			r += t->at;
			continue;
		}
		t->ep = b_ep;
		t->s = s;
		t->h = w[0];
		t->at = at;
		r += at++;
	}
	return r;
}
typedef u32 b_fn(const kd* d, u32 l);
//ns a vertex over all kept draws . warm : a draw again and again , the first time not counted , as xc_new has it : xc_pos has just read
//the vertices . else each draw once , after all the others : from ram
static f64 b_time(b_fn* fn, u32 l, bool warm, f64 clk)
{
	f64 t = 0, m = 0;
	for (u32 i = 0; i < k_n; i++)
	{
		const kd* d = &k_l[i];
		const u32 n = b_count(d, l), k = !warm ? 1 : n < 128 ? 1024 / (n + 1) + 1
		                                                     : 8;
		if (!n)
			continue;
		if (warm)
			b_sink += fn(d, l);
		const u64 t0 = ns();
		for (u32 r = 0; r < k; r++)
			b_sink += fn(d, l);
		t += ((f64)(ns() - t0) - clk) / k;
		m += n;
	}
	return m ? t / m : 0;
}
static void bench(FILE* f)
{
	static const struct
	{
		const char* name;
		b_fn* fn;
	} l[] = {
		{ "the position read , nothing looked up", b_run<B_TOUCH, 0> },
		{ "by address , 256", b_run<B_ADDR, 256> },
		{ "multiplied position , 256", b_run<K_MUL, 256> },
		{ "multiplied position , 64", b_run<K_MUL, 64> },
		{ "(x + 2y + 4z) >> 13 , 256", b_run<K_ADD, 256> },
		{ "(x + 2y + 4z) >> 13 , 64", b_run<K_ADD, 64> },
		{ "x ^ y>>5 ^ z>>10 folded , 256", b_run<K_XOR, 256> },
		{ "x ^ y>>5 ^ z>>10 folded , 64", b_run<K_XOR, 64> },
		{ "the last 2", b_run<K_LAST, 2> },
		{ "the last 4", b_run<K_LAST, 4> },
		{ "the last 8", b_run<K_LAST, 8> },
	};
	const u32 kf = c.frames < gxc_keep ? (u32)c.frames : gxc_keep;
	u64 nn = 0, big = 0, na = 0;
	for (u32 i = 0; i < k_n; i++)
	{
		na += k_l[i].n;
		nn += k_l[i].nn;
		big += k_l[i].n * k_l[i].sz > 24576 ? k_l[i].n : 0;
	}
	if (!na || !kf)
		return;
	f64 clk = 1e30;
	for (u32 i = 0; i < 1000; i++)
	{
		const u64 t = ns();
		const f64 d = (f64)(ns() - t);
		clk = d < clk ? d : clk;
	}
	fprintf(f, "\ntime of a lookup on this host , ns a vertex (the best of 5 , the vertices of the first %u frames ; the first line is in all of them ; the entries\n"
	           "kept , the compares , the vertex's number incl. ; loops of these alone) . in the caches : each draw again and again , as xc_new has it , the\n"
	           "transform has just read the vertices (%.0f %% of them are of draws w/ more than 24 KB) . each 3 twice : 0 1 2 0 1 2 3 4 5 3 .. of the same\n"
	           "draws , half is found , 3 back (not by the last 2) . from ram : each draw once , that's the memory's time more than the table's\n",
	        kf, pc(big, na));
	fprintf(f, "  %-42s %14s %14s %14s %14s\n", "", "all vertices", nn ? "what's asked" : "-", "each 3 twice", "all , from ram");
	for (const auto& b : l)
	{
		static const u32 li[4] = { B_ALL, B_ASK, B_3x2, B_ALL };
		fprintf(f, "  %-42s", b.name);
		for (u32 k = 0; k < 4; k++)
		{
			f64 t = 1e30;
			for (u32 r = 0; r < 5; r++)
			{
				const f64 x = b_time(b.fn, li[k], k < 3, clk);
				t = x < t ? x : t;
			}
			fprintf(f, " %14.1f", t);
		}
		fprintf(f, "\n");
	}
	fprintf(f, "  (%u)\n", b_sink & 1);
}

//---- the report
static FILE* rf;
static f64 nfr;
static void line(const char* n, u64 x, u64 of = 0)
{
	fprintf(rf, "  %-62s %12.1f %14llu", n, (f64)x / nfr, (unsigned long long)x);
	if (of)
		fprintf(rf, " %7.2f %%", pc(x, of));
	fprintf(rf, "\n");
}
static void models(const mdl* l, const char* what)
{
	fprintf(rf, "\nother tables , %s\n  %-46s %9s %9s %9s %9s\n", what, "", "found %", "kept %", "compares", "whole");
	for (u32 m = 0; m < MD_N; m++)
		if (l[m].n)
			fprintf(rf, "  %-46s %9.2f %9.2f %9.2f %9.2f\n", mds[m].name, pc(l[m].hit, l[m].n), pc(l[m].hit_d, l[m].n), (f64)l[m].cmp / (f64)l[m].n,
			        (f64)l[m].full / (f64)l[m].n);
		else
			fprintf(rf, "  %-46s %9s\n", mds[m].name, "-");
}

static void report()
{
	static const char* const pn[PR_N] = { "quads", "quads2", "triangles", "strip", "fan", "lines", "line strip", "points" };
	static const char* const dn_[5] = { "1 .. 8 back", "9 .. 16", "17 .. 64", "65 .. 256", "more" };
	nfr = c.frames ? (f64)c.frames : 1;
	fprintf(rf, "gx count : %llu frames (from an xfb copy to the next)%*s a frame          total\n", (unsigned long long)c.frames, 14, "");
	line("draws", c.draws);
	line("  w/ something indexed", c.idx_draws, c.draws);
	line("vertices", c.verts);
	line("  of draws w/ something indexed", c.idx_verts, c.verts);
	line("  their bytes in the stream", c.bytes);
	line("pieces (what the fifo had of a draw , or up to the ring's end)", c.pieces);
	line("windows (up to 60 vertices)", c.windows);
	fprintf(rf, "\nthe same vertex again\n");
	line("different ones in their draw , by all of their bytes", c.d_all, c.verts);
	line("  by the position's bytes", c.d_pos, c.verts);
	line("of the different ones : in an earlier draw of the frame too", c.f_all, c.d_all);
	line("  and no xf state , format or texture size changed since", c.f_st, c.d_all);
	u64 dt = 0, dw = 0;
	for (u32 i = 0; i < 5; i++)
	{
		dt += c.dist[i];
		dw += c.dist_w[i];
	}
	line("again in the draw", dt, c.verts);
	for (u32 i = 0; i < 5; i++)
	{
		char b[64];
		snprintf(b, sizeof(b), "  the last one %s", dn_[i]);
		line(b, c.dist[i], dt);
	}
	line("  in the same window", dw, dt);
	if (!c.windows)
		fprintf(rf, "\nxc_new : not here (32 bit arm , --xf-fast , --gx-prims compact)\n");
	else
	{
		fprintf(rf, "\nxc_new (after the triangles' tests)\n");
		line("vertices no drawn triangle needs (or only a clipped one)", c.verts - c.need, c.verts);
		line("asked for", c.ask);
		line("  found", c.hit, c.ask);
		u64 nd = 0, nw = 0;
		for (u32 i = 0; i < 5; i++)
		{
			nd += c.ndist[i];
			nw += c.ndist_w[i];
		}
		for (u32 i = 0; i < 5; i++)
		{
			char b[64];
			snprintf(b, sizeof(b), "    the last one %s", dn_[i]);
			line(b, c.ndist[i], nd);
		}
		line("    in the same window", nw, nd);
		line("  not found", c.ask - c.hit, c.ask);
		line("    not in the draw or an earlier one of the frame", c.m_new, c.ask);
		line("    in an earlier draw , the state is another one", c.m_earlier, c.ask);
		line("    in an earlier draw , w/ the same state", c.m_earlier_st, c.ask);
		line("    was in the table , another one took its place", c.m_evict, c.ask);
		line("    was in it before it was emptied (a piece , a segment)", c.m_empty, c.ask);
		fprintf(rf, "\nto the core\n");
		line("prims", c.put_p);
		line("references (a prim in a tile's list)", c.put_r);
		line("prim arena , bytes (prims + vertices)", c.put_w * 4);
		line("  vertices written (w/o the clipper's)", c.ask - c.hit);
		line("  their bytes", c.vbytes, c.put_w * 4);
		line("w/o any reuse : vertices more", c.hit);
		line("  bytes more", c.hbytes, c.put_w * 4);
		fprintf(rf, "  (the prim arena of a segment has %u bytes)\n", GV_PRIM_SIZE);
	}
	fprintf(rf, "\nby primitive , a frame       vertices   again in the draw     asked for            found\n");
	for (u32 i = 0; i < PR_N; i++)
	{
		const u64* x = c.pr[i];
		if (x[0])
			fprintf(rf, "  %-20s %14.1f %10.1f %6.2f %% %12.1f %10.1f %6.2f %%\n", pn[i], (f64)x[0] / nfr, (f64)x[1] / nfr, pc(x[1], x[0]), (f64)x[2] / nfr, (f64)x[3] / nfr, pc(x[3], x[2]));
	}
	fprintf(rf, "\nby the vertex's address in the ring (direct vertices , 256 places , never emptied)\n");
	line("asked", c.ad_ask);
	line("  the address was there", c.ad_hit, c.ad_ask);
	line("  .. w/ the same bytes still", c.ad_same, c.ad_ask);
	fprintf(rf, "\n(found : the table emptied where it is now , a piece's or segment's start ; kept : for all of a draw ; compares : a vertex looked at , "
	            "a lookup ;\nwhole : of them w/ the same position , so all of it is compared)");
	models(c.a, "looked up before the transform (all vertices)");
	if (c.windows)
		models(c.q, "looked up where it is now (what xc_new is asked for)");
	bench(rf);
	if (c.odd)
		fprintf(rf, "\nTHE COUNTERS ARE WRONG : %llu found that weren't asked for before\n", (unsigned long long)c.odd);

	fprintf(rf, "\ndraws a frame by vertices (and the vertices in them)\n  %-11s", "");
	for (u32 i = 0; i < SZ_N; i++)
		if (i + 1 < SZ_N)
			fprintf(rf, "    <= %-5u", sz_hi[i]);
		else
			fprintf(rf, "    more");
	fprintf(rf, "\n");
	for (u32 p = 0; p < PR_N; p++)
	{
		u64 t = 0;
		for (u32 i = 0; i < SZ_N; i++)
			t += c.hist[p][i];
		if (!t)
			continue;
		fprintf(rf, "  %-11s", pn[p]);
		for (u32 i = 0; i < SZ_N; i++)
			fprintf(rf, " %5.0f %5.0f", (f64)c.hist[p][i] / nfr, (f64)c.hv[p][i] / nfr);
		fprintf(rf, "\n");
	}
	static const char* const cn[10] = { "nothing", "only values that were there already", "only matrices , their indices", "only textures",
	                                    "only tev , blend , z , fog", "textures and tev , blend , z , fog", "only the vertex format", "other xf state , no bp , cp", "xf state and the vertex format",
	                                    "more than one of these , other bp" };
	fprintf(rf, "\nwritten since the draw before\n");
	for (u32 i = 0; i < 10; i++)
		line(cn[i], c.cls[i], c.draws);
	fprintf(rf, "\nkind by kind , draws before which it was .. %22s written a frame , changed a frame\n", "");
	for (u32 i = 0; i < W_N; i++)
		fprintf(rf, "  %-30s %34s %15.1f %17.1f\n", w_name[i], "", (f64)c.wr[i] / nfr, (f64)c.net[i] / nfr);
	fprintf(rf, "\nwhat changed together , the most common\n");
	for (u32 k = 0; k < 20; k++)
	{
		u32 b = 0;
		for (u32 i = 1; i < cbn; i++)
			b = cb[i].n > cb[b].n ? i : b;
		if (!cbn || !cb[b].n)
			break;
		fprintf(rf, "  %10.1f %6.2f %% ", (f64)cb[b].n / nfr, pc(cb[b].n, c.draws));
		bool any = false;
		for (u32 i = 0; i < W_N; i++)
			if (cb[b].m >> i & 1)
			{
				fprintf(rf, "%s%s", any ? " + " : " ", w_name[i]);
				any = true;
			}
		fprintf(rf, "%s\n", any ? "" : " nothing");
		cb[b].n = 0;
	}
	static const char* const rn[3] = { "the same state and primitive , its vertices just go on", "the same state , any triangles (as an index list)",
	                                   "the same bp state , any triangles (matrices .. may change : one draw for the core)" };
	fprintf(rf, "\ndraws in a row that could be one : runs a frame by length (and the draws in them)\n");
	for (u32 k = 0; k < 3; k++)
	{
		u64 r = 0;
		for (u32 i = 0; i < RL_N; i++)
			r += c.run[k][i];
		fprintf(rf, "  %s : %.1f instead of %.1f\n   ", rn[k], (f64)r / nfr, (f64)c.draws / nfr);
		for (u32 i = 0; i < RL_N; i++)
		{
			char b[16];
			if (i + 1 < RL_N)
				snprintf(b, sizeof(b), "<= %u", rl_hi[i]);
			else
				snprintf(b, sizeof(b), "more");
			fprintf(rf, " %s: %.1f (%.0f)", b, (f64)c.run[k][i] / nfr, (f64)c.rund[k][i] / nfr);
		}
		fprintf(rf, "\n");
	}
}

void gxc_close()
{
	if (!gxc_on)
		return;
	gxc_on = false;
	xf_no_join = o_nj;
	xf_no_reuse = o_nr;
	for (u32 k = 0; k < 3; k++)
		run_end(k);
	rf = !gxc_file || !strcmp(gxc_file, "-") ? stdout : fopen(gxc_file, "w");
	if (!rf)
	{
		printf("gx count: can't write %s\n", gxc_file);
		return;
	}
	report();
	if (rf != stdout)
		fclose(rf);
}
#endif
