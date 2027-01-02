//textures : tmem , tmem loads (preload , tlut) , the texture cache , per renderer map state , sampling
//
//model
//  tmem : 1mb (tex_int.h) . BP_PRELOAD copies ram into it (nibble order by type) , BP_TLUT_LOAD palettes into the odd
//  half , one entry a 32 byte line .
//  a map either reads its texels from ram through the texture cache (BP_TX_IMAGE1 bit 21 clear) or from
//  what was preloaded (bit 21 set , tmem even/odd addresses from BP_TX_IMAGE1/2) . ci palettes always come
//  from tmem (BP_TX_TLUT)
//  cache : whole decoded textures (all the levels the map can reach) , keyed by source , format , size ,
//  levels , palette , cache regions . like the hw the cache is not coherent w/ ram writes : a ram texture stays as
//  first read until BP_TEX_INVAL (any value drops every ram texture) , efb copies over it too when it fits its
//  map's cache regions (tex_cache_bytes , measured : a wii keeps the cached texels) up to the next xfb copy (choice ,
//  the hw keeps them until other textures evict the lines) , else a copy drops it (tex_ram_written) . preloads and tlut loads (any tmem write) drop the tmem textures and the ci ones , so what
//  comes from tmem is always its current contents (the webgpu backend reads tmem at sample time)
//  unlike the hw it doesn't evict lines , only the whole cache past TEX_BUDGET (tex_int.h) , a game that
//  forgets to invalidate sees stale texels until then (the hw would see them until the lines got evicted)
//
//sampling (per 2x2 quad , tex_sample) , the lod and filter arithmetic as measured on a wii , rgba8 textures
//(docs/hw/GX_RASTER.md , not confirmed on a gamecube)
//  lod : from the quad's texel coords , edge mode (BP_TX_MODE0 bit 8 clear) the deltas p1-p0 , p2-p0 , diagonal mode
//  p3-p0 , p2-p1 . rho = the largest |s| or |t| of both (|d| = ~d below 0 , not a length , no 1/sqrt 2 in diagonal
//  mode) , lod = e + rho / 2^e - 1 , e = floor(log2(rho)) (a piecewise linear log2) , in 1/32ths , + bias (bits 9-16 ,
//  1/32ths)
//  filter : biased lod < 0 magnification , mag filter (bit 4) ; else min filter (bits 5-7) , bit 2 linear texels , bits
//  0-1 mip : 0 none (level 0) , 1 nearest level (rounded) , 2 linear between floor(lod) and the next , 5 bit weight ,
//  truncated (3 like 2 , not measured) . the lod is clamped to [min_lod , max_lod] (BP_TX_MODE1 , 1/16ths) for the
//  levels only
//  levels : sizes , pitches and where they start as tex_lvl_get (measured for ram I4 .. RGBA8) . the cache decodes up to
//  ceil(max_lod) or the 1x1 level (preloaded) / level 10 (ram) , whichever comes first (tex_nlev)
//  texels : coords are level 0 texels w/ GX_TC_FRAC bits , level n uses them >> n ; nearest : floor ,
//  linear : the 4 texels around (s-0.5 , t-0.5) , 6 bit weights , lerp in s then in t , each truncated to 8 bits .
//  mirrored + mip linear : the next level's position halves after the mirroring (rounds the other way there)
//  wrap (bits 0-1 s , 2-3 t) : 0 clamp to edge , 1 repeat , 2 mirror (3 : clamp) , at each level's size ,
//  power of 2 sizes like the hw needs for repeat/mirror , other sizes wrap by modulo
//  not modelled : anisotropy (bits 19-20) , lod bias clamp (bit 21) , the tmem cache regions
//  (BP_TX_IMAGE1/2 cache sizes) and its timing
#include "tex.h"
#include "tex_int.h"
#include "gc/gx/gx_cp.h"
#include "gc/mem/gmem.h"

u32 tex_tmem[TEX_TMEM_SIZE / 4];

#define TEX_LEVELS 11//1024 .. 1
#define TEX_HASH 256

//cache key words
enum
{
	K_SRC,//0 ram , 1 tmem
	K_A,
	K_B,
	K_FMT,
	K_WH,
	K_NLEV,
	K_TLUT,//tlut tmem address | fmt << 20 , ci only
	K_CACHE,//ram : tex_cache_bytes of the map's regions
	K_N
};

struct tex_img
{
	tex_img* next;
	u32 key[K_N];
	u32 lo, hi;//ram bytes read , [lo , hi)
	u32 nlev;
	u32 lw[TEX_LEVELS], lh[TEX_LEVELS], lofs[TEX_LEVELS];//level sizes , texel offsets in px
	u32 la[TEX_LEVELS], lb[TEX_LEVELS], lp[TEX_LEVELS];//level source addresses (tex_src a , b) , pitches in blocks
	u32 bytes, cost;//px bytes , tex_img_cost
	bool kept;//an efb copy wrote its bytes and it stayed (stale) , dropped at the next xfb copy
	u8* px;//r g b a
};

void (*tex_ram_read_hook)(u32 lo, u32 hi);

static tex_img* cache[TEX_HASH];
static u32 cache_bytes;
//bumped whenever an image is freed , maps re-resolve then
static u32 epoch;
//tex_hold : dropped images wait here (next) until tex_release
static bool hold;
static tex_img* grave;
static u32 grave_bytes;

//one texture map , decoded from the bp regs
struct tex_map
{
	u32 key[K_N];
	bool ok;
	u32 wrap_s, wrap_t;
	u32 mag, min;
	u32 diag;
	u32 field;//BP_FIELD_MODE bit 0 : the y difference of the lod halved
	s32 bias;//1/32
	s32 minlod, maxlod;//1/16
	mutable tex_img* img;
	mutable u32 epoch;
	//tex_copy : img is the map's image for good (no cache) ; priv : img is the copy's own (tex_private) , hit
	//set by a sample / touch
	bool frozen, priv;
	mutable u8 hit;
};

struct tex_ctx
{
	tex_map map[8];
};

static void img_del(tex_img* i)
{
	free(i->px);
	free(i);
}

static void img_free(tex_img* i)
{
	cache_bytes -= i->cost;
	if (hold)
	{
		i->next = grave;
		grave = i;
		grave_bytes += i->cost;
	}
	else
		img_del(i);
}

u32 tex_epoch()
{
	return epoch;
}

void tex_hold(bool on)
{
	hold = on;
}

void tex_release()
{
	while (grave)
	{
		tex_img* i = grave;
		grave = i->next;
		img_del(i);
	}
	grave_bytes = 0;
}

u32 tex_held()
{
	return grave_bytes;
}

//drops images : kind 0 ram ones , 1 tmem or ci ones , 3 all , 4 ram ones over [lo , hi) bigger than their cache
//regions (the others over it are marked kept) , 5 the kept ones
static void cache_drop(u32 kind, u32 lo = 0, u32 hi = 0)
{
	bool any = false;
	for (u32 h = 0; h < TEX_HASH; h++)
	{
		tex_img** pp = &cache[h];
		while (*pp)
		{
			tex_img* i = *pp;
			bool d;
			switch (kind)
			{
			case 0:
				d = i->key[K_SRC] == 0;
				break;
			case 1:
				d = i->key[K_SRC] == 1 || tex_fmt_ci(i->key[K_FMT]);
				break;
			case 4:
				d = i->key[K_SRC] == 0 && i->lo < hi && lo < i->hi;
				if (d && i->hi - i->lo <= i->key[K_CACHE])
					d = false, i->kept = true;
				break;
			case 5:
				d = i->kept;
				break;
			default:
				d = true;
				break;
			}
			if (d)
			{
				*pp = i->next;
				img_free(i);
				any = true;
			}
			else
				pp = &i->next;
		}
	}
	if (any)
		epoch++;
}

bool tex_init()
{
	memset(tex_tmem, 0, sizeof(tex_tmem));
	return true;
}

void tex_reset()
{
	cache_drop(3);
	epoch++;
	memset(tex_tmem, 0, sizeof(tex_tmem));
}

void tex_term()
{
	cache_drop(3);
	tex_release();
}

//ram -> tmem , n 32 byte lines , dst wraps at 1mb , each line w/ the nibble order of preload type t (tex_pre_nib)
static void tmem_load(u32 dst, u32 pa, u32 n, u32 t = 2)
{
	pa &= GX_PA_MASK;
	bool ok = gx_ram_ok(pa, n * 32);
	for (u32 l = 0; l < n; l++)
	{
		u32 r[8], d = ((dst >> 2) + l * 8) & (TEX_TMEM_MASK >> 2);
		for (u32 i = 0; i < 8; i++)
			r[i] = ok ? g_r32(pa + l * 32 + i * 4) : 0;
		for (u32 i = 0; i < 8; i++)
		{
			u32 v = r[i];
			if (t < 2)
			{
				v = 0;
				for (u32 j = 0; j < 8; j++)
				{
					u32 q = tex_pre_nib(t, i * 8 + j);
					v |= ((r[q >> 3] >> (28 - (q & 7) * 4)) & 15) << (28 - j * 4);
				}
			}
			tex_tmem[d + i] = v;
		}
	}
}

//BP_PRELOAD_ADDR : ram >> 5 , BP_PRELOAD_EVEN/ODD : tmem >> 5 , BP_PRELOAD : bits 0-14 count ,
//15-16 type . type 3 (rgba8) : each 64 bytes of ram go 32 to even , 32 to odd , count of those pairs ;
//else count 32 byte lines to even . the type picks the nibble order in a line (tmem_load , measured)
void tex_preload(const gx_snap* st)
{
	u32 pa = (st->bp[BP_PRELOAD_ADDR] & 0xFFFFFF) << 5;
	u32 even = (st->bp[BP_PRELOAD_EVEN] & 0x7FFF) << 5;
	u32 odd = (st->bp[BP_PRELOAD_ODD] & 0x7FFF) << 5;
	u32 v = st->bp[BP_PRELOAD];
	u32 n = v & 0x7FFF, t = (v >> 15) & 3;
	if (t == 3)
	{
		for (u32 i = 0; i < n; i++)
		{
			tmem_load(even + i * 32, pa + i * 64, 1);
			tmem_load(odd + i * 32, pa + i * 64 + 32, 1);
		}
	}
	else
		tmem_load(even, pa, n, t);
	cache_drop(1);
}

//BP_TLUT_ADDR : ram >> 5 , BP_TLUT_LOAD : bits 0-9 r , 10-20 n (measured) : n 0 loads nothing , else ((n - 1) & 0x3FF) + 1
//ram lines of 16 entries , entry e to tlut line (r * 16 + e) & 0x3FFF (tex_int.h) , 16 times
void tex_tlut_load(const gx_snap* st)
{
	u32 pa = ((st->bp[BP_TLUT_ADDR] & 0xFFFFFF) << 5) & GX_PA_MASK;
	u32 v = st->bp[BP_TLUT_LOAD];
	u32 n = (v >> 10) & 0x7FF;
	if (!n)
		return;
	n = ((n - 1) & 0x3FF) + 1;
	bool ok = gx_ram_ok(pa, n * 32);
	for (u32 e = 0; e < n * 16; e++)
	{
		u32 x = ok ? g_r32(pa + (e & ~1u) * 2) : 0;
		x = e & 1 ? x & 0xFFFF : x >> 16;
		u32* d = &tex_tmem[(TEX_TLUT_BASE + ((((v & 0x3FF) << 4) + e) & (TEX_TLUT_LINES - 1)) * 32) >> 2];
		for (u32 i = 0; i < 8; i++)
			d[i] = x << 16 | x;
	}
	cache_drop(1);
}

void tex_invalidate(const gx_snap* st)
{
	cache_drop(0);
}

//an efb copy doesn't touch the texture cache (measured , GX_PIXEL.md) : a cached texture keeps its old texels until
//BP_TEX_INVAL , when it fits its cache regions (tex_cache_bytes) . the wii's lines go when other textures evict them ,
//not modeled : nullGC keeps them to the next xfb copy (choice , tex_xfb_copied)
void tex_ram_written(u32 pa, u32 n)
{
	pa &= GX_PA_MASK;
	cache_drop(4, pa, pa + n);
}

void tex_xfb_copied()
{
	cache_drop(5);
}

static u32 key_hash(const u32* k)
{
	u32 h = 0x811C9DC5;
	for (u32 i = 0; i < K_N; i++)
		h = (h ^ k[i]) * 0x01000193;
	return (h ^ (h >> 16)) & (TEX_HASH - 1);
}

//decodes the image a key describes
static tex_img* img_make(const u32* k)
{
	u32 fmt = k[K_FMT];
	u32 w = k[K_WH] & 0xFFFF, h = k[K_WH] >> 16;
	tex_img* im = (tex_img*)calloc(1, sizeof(tex_img));
	if (!im)
		return 0;
	memcpy(im->key, k, sizeof(im->key));
	im->nlev = k[K_NLEV];
	u32 n = 0;
	tex_lvl lv[TEX_LEVELS];
	for (u32 l = 0; l < im->nlev; l++)
	{
		tex_lvl_get(fmt, w, h, l, k[K_SRC] != 0, &lv[l]);
		im->lw[l] = lv[l].w;
		im->lh[l] = lv[l].h;
		im->lofs[l] = n;
		n += im->lw[l] * im->lh[l];
	}
	im->bytes = n * 4;
	im->px = (u8*)malloc(im->bytes);
	if (!im->px)
	{
		free(im);
		return 0;
	}
	tex_src s;
	s.tmem = k[K_SRC] != 0;
	s.a = k[K_A];
	s.b = k[K_B];
	u32 tl = k[K_TLUT] & 0xFFFFF, tf = k[K_TLUT] >> 20;
	for (u32 l = 0; l < im->nlev; l++)
	{
		u32 sz = tex_level_bytes(fmt, im->lw[l], im->lh[l]);
		tex_src v = s;
		if (!s.tmem)
		{
			//ram levels : tex_lvl_get's blocks from the base , its pitch
			v.a = k[K_A] + lv[l].blk * (fmt == TF_RGBA8 ? 64 : 32);
		}
		im->la[l] = v.a;
		im->lb[l] = v.b;
		im->lp[l] = lv[l].pitch;
		tex_dec_level(fmt, &v, im->lw[l], im->lh[l], lv[l].pitch, tf, tl, im->px + im->lofs[l] * 4);
		if (!s.tmem)
			continue;
		if (fmt == TF_RGBA8)
		{
			//preloaded mips : rgba8 levels keep the ar/gb split , both halves move on
			s.a += sz / 2;
			s.b += sz / 2;
		}
		else
		{
			//other preloaded mips alternate , level 1 at odd , 2 after level 0 , 3 after 1 , ...
			u32 t = s.b;
			s.b = s.a + sz;
			s.a = t;
		}
	}
	tex_map_src ms;
	ms.fmt = fmt;
	ms.w = w;
	ms.h = h;
	ms.nlev = im->nlev;
	ms.tmem = k[K_SRC] != 0;
	ms.a = k[K_A];
	ms.b = k[K_B];
	ms.tlut = k[K_TLUT];
	tex_map_ram_span(&ms, &im->lo, &im->hi);
	if (tex_ram_read_hook && !s.tmem)
		tex_ram_read_hook(im->lo, im->hi);
	im->cost = tex_img_cost(fmt, w, h, im->nlev);
	return im;
}

static tex_img* img_get(const u32* k)
{
	u32 h = key_hash(k);
	for (tex_img* i = cache[h]; i; i = i->next)
		if (!memcmp(i->key, k, sizeof(i->key)))
			return i;
	if (cache_bytes > TEX_BUDGET)
		cache_drop(3);
	tex_img* i = img_make(k);
	if (i)
	{
		cache_bytes += i->cost;
		i->next = cache[h];
		cache[h] = i;
	}
	return i;
}

static tex_img* map_img(const tex_map* m)
{
	if (!m->ok)
		return 0;
	if (m->frozen)
	{
		if (m->priv)
			__atomic_store_n(&m->hit, 1, __ATOMIC_RELAXED);
		return m->img;
	}
	if (!m->img || m->epoch != epoch)
	{
		m->img = img_get(m->key);
		m->epoch = epoch;
	}
	return m->img;
}

tex_ctx* tex_create()
{
	return (tex_ctx*)calloc(1, sizeof(tex_ctx));
}

void tex_destroy(tex_ctx* t)
{
	free(t);
}

//map regs : BP_TX_MODE0 wrap/filter/lod bias , MODE1 min/max lod , IMAGE0 size/format , IMAGE1 tmem even +
//preloaded (bit 21) , IMAGE2 tmem odd , IMAGE3 ram >> 5 , TLUT palette tmem/format
//map n's key
static void map_key(const gx_snap* st, u32 n, u32 k[K_N])
{
	u32 m0 = st->bp[BP_TX(BP_TX_MODE0, n)];
	u32 m1 = st->bp[BP_TX(BP_TX_MODE1, n)];
	u32 i0 = st->bp[BP_TX(BP_TX_IMAGE0, n)];
	u32 i1 = st->bp[BP_TX(BP_TX_IMAGE1, n)];
	u32 i2 = st->bp[BP_TX(BP_TX_IMAGE2, n)];
	u32 i3 = st->bp[BP_TX(BP_TX_IMAGE3, n)];
	u32 tl = st->bp[BP_TX(BP_TX_TLUT, n)];
	u32 fmt = (i0 >> 20) & 15;
	u32 w = (i0 & 0x3FF) + 1, h = ((i0 >> 10) & 0x3FF) + 1;
	if ((i1 >> 21) & 1)
	{
		k[K_SRC] = 1;
		k[K_A] = (i1 & 0x7FFF) << 5;
		k[K_B] = (i2 & 0x7FFF) << 5;
	}
	else
	{
		k[K_SRC] = 0;
		k[K_A] = ((i3 & 0xFFFFFF) << 5) & GX_PA_MASK;
		k[K_B] = 0;
	}
	k[K_CACHE] = k[K_SRC] ? 0 : tex_cache_bytes(i1, i2);
	k[K_FMT] = fmt;
	k[K_WH] = w | h << 16;
	k[K_NLEV] = tex_nlev((m0 >> 5) & 7, (m1 >> 8) & 0xFF, w, h, (i1 >> 21) & 1);
	k[K_TLUT] = tex_fmt_ci(fmt) ? (TEX_TLUT_BASE + ((tl & 0x3FF) << 9)) | ((tl >> 10) & 3) << 20 : 0;
}

static void map_setup(tex_map* m, const gx_snap* st, u32 n)
{
	u32 m0 = st->bp[BP_TX(BP_TX_MODE0, n)];
	u32 m1 = st->bp[BP_TX(BP_TX_MODE1, n)];
	m->wrap_s = m0 & 3;
	m->wrap_t = (m0 >> 2) & 3;
	m->mag = (m0 >> 4) & 1;
	m->min = (m0 >> 5) & 7;
	m->diag = (m0 >> 8) & 1;
	m->field = st->bp[BP_FIELD_MODE] & 1;
	m->bias = (s32)(s8)((m0 >> 9) & 0xFF);
	m->minlod = m1 & 0xFF;
	m->maxlod = (m1 >> 8) & 0xFF;
	u32 k[K_N];
	map_key(st, n, k);
	m->ok = tex_fmt_ok(k[K_FMT]);
	if (memcmp(m->key, k, sizeof(k)))
	{
		memcpy(m->key, k, sizeof(k));
		m->img = 0;
	}
}

void tex_setup(tex_ctx* t, const gx_snap* st)
{
	for (u32 n = 0; n < 8; n++)
		map_setup(&t->map[n], st, n);
}

static INLINE u32 rho1(s32 a, s32 b)
{
	s32 d = a - b;
	return (u32)(d < 0 ? ~d : d);
}

//quad lod , 1/32 , biased (coordinates : +-2^24)
//BP_FIELD_MODE bit 0 halves the second difference (edge lod : pixel 2 - pixel 0 , the y one ; measured on a wii in
//edge mode , the diagonal one the same w/o a measurement) , bit 1 does nothing
static INLINE s32 quad_lod(const tex_map* m, const s32 st[4][2])
{
	u32 a = m->diag ? 3 : 1, b = m->diag ? 1 : 0, r = 0;
	for (u32 k = 0; k < 2; k++)
	{
		u32 d0 = rho1(st[a][k], st[0][k]), d1 = rho1(st[2][k], st[b][k]) >> m->field;
		r = d0 > r ? d0 : r;
		r = d1 > r ? d1 : r;
	}
	if (!r)
		return -0x10000;
	s32 e = 31 - __builtin_clz(r);
	return (e - GX_TC_FRAC - 1) * 32 + (s32)(((u64)r << 5) >> e) + m->bias;
}

static INLINE u32 wrap(s32 i, u32 n, u32 mode)
{
	if (mode == 1)
		return (u32)i & (n - 1);
	if (mode == 2)
		return ((u32)i & n ? ~(u32)i : (u32)i) & (n - 1);
	return i < 0 ? 0 : (u32)i >= n ? n - 1
	                               : (u32)i;
}

//the second texel of a linear pair , a = wrap(i , n , mode)
static INLINE u32 wrap1(s32 i, u32 a, u32 n, u32 mode)
{
	if (mode == 1)
		return a == n - 1 ? 0 : a + 1;
	if (mode == 2)
		return (u32)i & n ? (a ? a - 1 : 0) : a == n - 1 ? a
		                                                 : a + 1;
	return wrap(i + 1, n, mode);
}

//the levels and filter of a quad sample
struct lsel
{
	u32 l0, f;//level , weight of l0 + 1 (1/32ths)
	bool lin;
};

static INLINE void pick(const tex_map* m, const tex_img* im, const s32 st[4][2], lsel* o)
{
	//the filter from the biased lod , the level from the clamped one
	s32 lod = quad_lod(m, st);
	o->lin = lod < 0 ? m->mag != 0 : (m->min & 4) != 0;
	if (lod < m->minlod * 2)
		lod = m->minlod * 2;
	if (lod > m->maxlod * 2)
		lod = m->maxlod * 2;
	o->l0 = o->f = 0;
	u32 mip = m->min & 3;
	if (mip && lod > 0)
	{
		u32 top = im->nlev - 1;
		o->l0 = (u32)(mip == 1 ? lod + 16 : lod) >> 5;
		o->f = mip == 1 ? 0 : lod & 31;
		if (o->l0 >= top)
		{
			o->l0 = top;
			o->f = 0;
		}
	}
}

//a level 0 coordinate (GX_TC_FRAC bits) -> level l's first texel and the 6 bit weight of the second (linear)
static INLINE s32 lin_pos(s32 s, u32 l)
{
	return ((s >> l) - (1 << (GX_TC_FRAC - 1))) >> (GX_TC_FRAC - 6);
}
//the same at level l + 1 , blended w/ l : halved after the mirroring . n : level l's size
static INLINE s32 lin_next(s32 s, u32 l, u32 n, u32 mode)
{
	if (mode == 2 && (u32)(s >> (l + GX_TC_FRAC)) & n)
		return -((32 - lin_pos(s, l)) >> 1);
	return lin_pos(s, l + 1);
}

//the texels of a pixel at level l0 (k 0) or l0 + 1 (1) : columns x , rows y , weights of the second ones
struct taps
{
	u32 l, x[2], y[2], fu, fv;
};
static INLINE void level_pos(const tex_map* m, const tex_img* im, const lsel* ls, u32 k, const s32 st[2], taps* o)
{
	u32 l = ls->l0, w = im->lw[l + k], h = im->lh[l + k];
	o->l = l + k;
	if (!ls->lin)
	{
		o->x[0] = wrap(st[0] >> (l + k + GX_TC_FRAC), w, m->wrap_s);
		o->y[0] = wrap(st[1] >> (l + k + GX_TC_FRAC), h, m->wrap_t);
		return;
	}
	s32 u = k ? lin_next(st[0], l, im->lw[l], m->wrap_s) : lin_pos(st[0], l);
	s32 v = k ? lin_next(st[1], l, im->lh[l], m->wrap_t) : lin_pos(st[1], l);
	o->fu = u & 63;
	o->fv = v & 63;
	o->x[0] = wrap(u >> 6, w, m->wrap_s);
	o->x[1] = wrap1(u >> 6, o->x[0], w, m->wrap_s);
	o->y[0] = wrap(v >> 6, h, m->wrap_t);
	o->y[1] = wrap1(v >> 6, o->y[0], h, m->wrap_t);
}

//one filtered texel
static INLINE void texel(const tex_img* im, const taps* p, bool lin, u32 out[4])
{
	u32 w = im->lw[p->l];
	const u8* px = im->px + im->lofs[p->l] * 4;
	const u8* a = px + (p->y[0] * w + p->x[0]) * 4;
	if (!lin)
	{
		for (u32 c = 0; c < 4; c++)
			out[c] = a[c];
		return;
	}
	const u8* b = px + (p->y[0] * w + p->x[1]) * 4;
	const u8* c = px + (p->y[1] * w + p->x[0]) * 4;
	const u8* d = px + (p->y[1] * w + p->x[1]) * 4;
	u32 fu = p->fu, fv = p->fv;
	for (u32 i = 0; i < 4; i++)
	{
		u32 r0 = (a[i] * (64 - fu) + b[i] * fu) >> 6, r1 = (c[i] * (64 - fu) + d[i] * fu) >> 6;
		out[i] = (r0 * (64 - fv) + r1 * fv) >> 6;
	}
}

void tex_sample(const tex_ctx* t, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4])
{
	const tex_map* m = &t->map[map & 7];
	const tex_img* im = map_img(m);
	if (!im)
	{
		memset(out, 0, 16);
		return;
	}
	lsel ls;
	pick(m, im, st, &ls);
	for (u32 i = 0; i < 4; i++)
	{
		if (!(mask & (1 << i)))
			continue;
		u32 a[4];
		taps p;
		level_pos(m, im, &ls, 0, st[i], &p);
		texel(im, &p, ls.lin, a);
		if (ls.f)
		{
			u32 b[4];
			level_pos(m, im, &ls, 1, st[i], &p);
			texel(im, &p, ls.lin, b);
			for (u32 c = 0; c < 4; c++)
				a[c] = (a[c] * (32 - ls.f) + b[c] * ls.f) >> 5;
		}
		for (u32 c = 0; c < 4; c++)
			out[i][c] = (u8)a[c];
	}
}

void tex_touch(const tex_ctx* t, u32 map)
{
	map_img(&t->map[map & 7]);
}

bool tex_map_flat(const tex_ctx* t, u32 map)
{
	const tex_map* m = &t->map[map & 7];
	return !m->ok || (m->key[K_WH] == (1 | 1 << 16) && m->key[K_NLEV] == 1);
}

void tex_copy(tex_ctx* d, const tex_ctx* s)
{
	memcpy(d, s, sizeof(tex_ctx));
	for (u32 n = 0; n < 8; n++)
	{
		d->map[n].frozen = true;
		d->map[n].priv = false;
		d->map[n].hit = 0;
	}
}

static tex_img* img_find(const u32* k)
{
	for (tex_img* i = cache[key_hash(k)]; i; i = i->next)
		if (!memcmp(i->key, k, sizeof(i->key)))
			return i;
	return 0;
}

bool tex_resolve(const tex_ctx* t, u32 map)
{
	const tex_map* m = &t->map[map & 7];
	if (!m->ok || (m->img && m->epoch == epoch))
		return true;
	tex_img* i = img_find(m->key);
	if (!i)
		return false;
	m->img = i;
	m->epoch = epoch;
	return true;
}

u32 tex_miss_cost(const tex_ctx* t, u32 map)
{
	const tex_map* m = &t->map[map & 7];
	if (!m->ok || (m->img && m->epoch == epoch) || img_find(m->key))
		return 0;
	return tex_img_cost(m->key[K_FMT], m->key[K_WH] & 0xFFFF, m->key[K_WH] >> 16, m->key[K_NLEV]);
}

bool tex_room(u64 cost)
{
	return cache_bytes + cost <= TEX_BUDGET;
}

bool tex_private(tex_ctx* d, u32 map)
{
	tex_map* m = &d->map[map & 7];
	if (!m->ok || m->priv)
		return true;
	if (m->img && m->epoch == epoch)
		return true;
	tex_img* i = img_find(m->key);
	if (!i)
	{
		//another map of the copy w/ the same image
		for (u32 n = 0; n < 8 && !i; n++)
			if (d->map[n].priv && !memcmp(d->map[n].key, m->key, sizeof(m->key)))
				i = d->map[n].img;
		if (!i)
			i = img_make(m->key);
		if (!i)
			return false;
		m->priv = true;
	}
	m->img = i;
	m->epoch = epoch;
	return true;
}

bool tex_commit(tex_ctx* d)
{
	bool hit = false;
	for (u32 n = 0; n < 8; n++)
		hit = hit || (d->map[n].priv && __atomic_load_n(&d->map[n].hit, __ATOMIC_RELAXED));
	for (u32 n = 0; n < 8; n++)
	{
		tex_map* m = &d->map[n];
		if (!m->priv)
			continue;
		tex_img* i = m->img;
		//once per image (maps sharing it)
		for (u32 k = n; k < 8; k++)
			if (d->map[k].priv && d->map[k].img == i)
				d->map[k].priv = false;
		if (hit)
		{
			u32 h = key_hash(i->key);
			cache_bytes += i->cost;
			i->next = cache[h];
			cache[h] = i;
		}
		else
			img_del(i);
	}
	return hit;
}

//source byte of texel (x , y) of a level at base , bpr blocks a row
static u32 tap_addr(u32 fmt, bool tmem, u32 base, u32 bpr, u32 x, u32 y)
{
	u32 wl = tex_blk_wl(fmt), hl = tex_blk_hl(fmt);
	u32 blk = (y >> hl) * bpr + (x >> wl);
	u32 bx = x & ((1 << wl) - 1), by = y & ((1 << hl) - 1);
	u32 o;
	if (fmt == TF_CMPR)
		o = ((by >> 2) * 2 + (bx >> 2)) * 8 + 4 + (by & 3);
	else
	{
		u32 bpp = fmt == TF_I4 || fmt == TF_CI4 ? 4 : fmt == TF_I8 || fmt == TF_CI8 || fmt == TF_IA4 ? 8
		                                                                                             : 16;
		o = ((by << wl | bx) * bpp) >> 3;
	}
	//preloaded 4 bit formats : the byte of the texel's nibble (tex_nib4)
	if (tmem && tex_fmt_4b(fmt))
		o = tex_nib4(fmt == TF_CMPR ? o * 2 : (by << wl | bx)) >> 1;
	u32 a = base + blk * (fmt == TF_RGBA8 && !tmem ? 64 : 32) + o;
	return tmem ? a & TEX_TMEM_MASK : a & GX_PA_MASK;
}

//the taps of one pixel at level l0 + k , the same texels texel() reads
static void level_taps(const tex_map* m, const tex_img* im, const lsel* ls, u32 k, const s32 st[2], tex_taps* o)
{
	taps p;
	level_pos(m, im, ls, k, st, &p);
	for (u32 i = 0; i < (ls->lin ? 4u : 1u); i++)
		o->a[o->n++] = tap_addr(im->key[K_FMT], im->key[K_SRC] != 0, im->la[p.l], im->lp[p.l], p.x[i & 1], p.y[i >> 1]);
}

void tex_taps_get(const tex_ctx* t, u32 map, const s32 st[4][2], u32 mask, tex_taps* out)
{
	const tex_map* m = &t->map[map & 7];
	const tex_img* im = map_img(m);
	out->n = 0;
	out->l0 = 0;
	out->fmt = m->key[K_FMT];
	if (!im)
	{
		out->flags = TEX_TAP_NONE;
		return;
	}
	lsel ls;
	pick(m, im, st, &ls);
	out->flags = (ls.lin ? TEX_TAP_LIN : 0) | (ls.f ? TEX_TAP_TRI : 0) | (im->key[K_SRC] ? TEX_TAP_TMEM : 0);
	out->l0 = ls.l0;
	for (u32 i = 0; i < 4; i++)
	{
		if (!(mask & (1 << i)))
			continue;
		level_taps(m, im, &ls, 0, st[i], out);
		if (ls.f)
			level_taps(m, im, &ls, 1, st[i], out);
	}
}

static void key_src(const u32 k[K_N], tex_map_src* out)
{
	out->fmt = k[K_FMT];
	out->w = k[K_WH] & 0xFFFF;
	out->h = k[K_WH] >> 16;
	out->nlev = k[K_NLEV];
	out->tmem = k[K_SRC] != 0;
	out->a = k[K_A];
	out->b = k[K_B];
	out->tlut = k[K_TLUT];
}
bool tex_map_get(const tex_ctx* t, u32 map, tex_map_src* out)
{
	const tex_map* m = &t->map[map & 7];
	key_src(m->key, out);
	return m->ok;
}
bool tex_map_of(const gx_snap* st, u32 map, tex_map_src* out)
{
	u32 k[K_N];
	map_key(st, map & 7, k);
	key_src(k, out);
	return tex_fmt_ok(k[K_FMT]);
}

void tex_map_ram_span(const tex_map_src* s, u32* lo, u32* hi)
{
	u32 end = s->a;
	*lo = s->a & GX_PA_MASK;
	if (s->tmem)
	{
		*hi = *lo;
		return;
	}
	//ram levels : tex_lvl_get's blocks from the base , its pitch
	for (u32 l = 0; l < s->nlev; l++)
	{
		tex_lvl v;
		tex_lvl_get(s->fmt, s->w, s->h, l, false, &v);
		u32 a = s->a + v.blk * (s->fmt == TF_RGBA8 ? 64 : 32) + tex_lvl_span(s->fmt, &v);
		end = a > end ? a : end;
	}
	*hi = end & GX_PA_MASK;
}

void tex_decode_rgba(u32 fmt, u32 pa, u32 w, u32 h, u32 tlut_fmt, u32 tlut_tmem, u8* out)
{
	tex_src s;
	s.tmem = false;
	s.a = pa;
	s.b = 0;
	tex_dec_level(fmt, &s, w, h, 0, tlut_fmt, tlut_tmem, out);
}
