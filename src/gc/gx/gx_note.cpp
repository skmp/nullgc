//notes of the guest's copy loops for the gx thread (gx_note.h)
#include "gx_note.h"
#include "gx.h"
#include "gx_fifo.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/cp/cp.h"
#include "gc/pi/pi.h"
#include "gc/mem/gpipe.h"

#undef spr

gx_notes gx_nt;
u32 gx_nt_key;
#if NGC_GX_REC
void (*gx_note_spy)(u32 key, u32 n, u32 sz);
#endif
#define nt gx_nt

static INLINE gx_note* nt_at(u32 p)
{
	return (gx_note*)(nt.b + (p & (NT_SIZE - 1)));
}
static INLINE u16* nt_ix(gx_note* h)
{
	return (u16*)(h + 1);
}
static INLINE u32 nt_bytes(u32 max)
{
	return (u32)sizeof(gx_note) + ((max * 2 + 15) & ~15u);
}
static_assert(sizeof(gx_note) + NT_MAX * 2 <= NT_SIZE / 2, "the largest one fits behind what is skipped for it");

//---- the cpu thread
//bytes from key a to key b , < 0 : b is before a . a lap's keys end w/ the ring , the next one's start a lap on
static s32 nt_dist(u32 a, u32 b)
{
	const s32 laps = (s32)((b & (0 - (1u << NT_LAP))) - (a & (0 - (1u << NT_LAP)))) >> NT_LAP;
	return (s32)(b - a - (u32)laps * ((1u << NT_LAP) - gc_ctx()->gx.size));
}
u16* gx_note_open(u32 fill, u32 passes, u32 pass, u32 rest)
{
	nt.last = 0;
	if (!nt.on || passes < NT_MIN || passes > NT_MAX || pass - 4 > NT_PASS - 4)
		return 0;
	const u32 n = nt_bytes(passes), to = NT_SIZE - (nt.w & (NT_SIZE - 1)), skip = n > to ? to : 0;
	u32 w = nt.w;
	if (w + skip + n - __atomic_load_n(&nt.r, __ATOMIC_ACQUIRE) > NT_SIZE)
		return 0;
	if (skip)
	{
		nt_at(w)->pass = 0;
		w += skip;
	}
	gx_note* h = nt_at(w);
	h->key = fill + nt.k;
	h->rest = rest;
	h->n = h->max = (u16)passes;
	h->pass = (u16)pass;
	h->rsvd = 0;
	memset(nt_ix(h), 0xFF, n - sizeof(gx_note));
	__atomic_store_n(&nt.w, w + n, __ATOMIC_RELEASE);
	nt.last = h;
	nt.tkey = h->key;
	nt.tlen = passes * pass;
	nt.made++;
	return nt_ix(h);
}

void gx_note_end(u32 fill)
{
	gx_note* h = nt.last;
	if (!h)
		return;
	const s32 d = nt_dist(h->key, fill + nt.k);
	if (d < h->n * h->pass)
	{
		const u32 n = d > 0 ? (u32)d / h->pass : 0;
		__atomic_store_n(&h->n, (u16)n, __ATOMIC_RELAXED);
		nt.tlen = n * h->pass;
	}
	nt.last = 0;
	gc_ctx()->NT_CTX = 0;
}

//(a pointer , or its place in the ring : there is a header in front of it)
static INLINE u32 nt_ref(u16* x)
{
	return !x ? 0 : sizeof(x) == 4 ? (u32)(uintptr_t)x
	                               : (u32)((u8*)x - nt.b);
}
void gx_note_loop(u32 fill, u32 passes, u32 pass, u32 rest)
{
	gc_context* c = gc_ctx();
	//(gp_lim 0 : what is written now is joined w/ the rest later , gpipe.h)
	c->NT_CTX = c->gp_lim ? nt_ref(gx_note_open(fill, passes, pass, rest)) : 0;
}
void gx_note_put(u16 x)
{
	gc_context* c = gc_ctx();
	const u32 p = c->NT_CTX;
	if (!p)
		return;
	const gx_note* h = nt.last;
	const u32 k = h ? (p - nt_ref(nt_ix(nt.last))) / 2 : 0;
	verify(h && k < h->max);
	nt_ix(nt.last)[k] = x;
	c->NT_CTX = p + 2;
}

//(rare : a loop's last vertices are seldom in the pipe when the guest moves it)
bool gx_note_unsent()
{
	return nt_dist(nt.tkey, nt.k) < (s32)nt.tlen;
}

void gx_note_pos()
{
	const gc_context* c = gc_ctx();
	const gx_shared* g = &c->gx;
	const u32 w = c->pi.fifo_wptr & PI_FIFO_ADDR;
	nt.on = gc_cfg.gx_relaxed && !gx_is_inline() && (g->cr & CP_CR_LINK) && g->size >= RING_MIN_BLOCK && w == g->wptr && c->pi.fifo_base == g->base && c->pi.fifo_end == g->end;
	nt.k = nt.lap + (gp_in_ring(c) ? 0 - GP_RING : w);
}

void gx_note_reset()
{
	const gx_shared* g = &gc_ctx()->gx;
	nt.on = 0;
	nt.last = 0;
	gc_ctx()->NT_CTX = 0;
	//(what is there already may go round the end)
	nt.lap = g->wptr < g->xrd ? 1u << NT_LAP : 0;
	nt.rlap = 0;
	nt.tkey = nt.lap;
	nt.tlen = 0;
	nt.r = nt.wr = nt.w;
	nt.cur = 0;
}

//---- the gx thread
static INLINE void nt_free(u32 r)
{
	__atomic_store_n(&nt.r, r, __ATOMIC_RELEASE);
}

//the note that starts at key , those before it are done w/
static gx_note* nt_find(u32 key)
{
	u32 r = nt.r;
	gx_note* f = 0;
	for (;;)
	{
		if (r == nt.wr)
		{
			//(none , mostly : no barrier then)
			if (__atomic_load_n(&nt.w, __ATOMIC_RELAXED) == r)
				break;
			nt.wr = __atomic_load_n(&nt.w, __ATOMIC_ACQUIRE);
		}
		gx_note* h = nt_at(r);
		if (!h->pass)
		{
			r += NT_SIZE - (r & (NT_SIZE - 1));
			continue;
		}
		const s32 d = (s32)(key - h->key);
		if (d <= 0)
		{
			f = d ? 0 : h;
			break;
		}
		r += nt_bytes(h->max);
	}
	if (r != nt.r)
		nt_free(r);
	return f;
}

bool gx_note_take(u32 key, u32 n, u32 sz, u32* o, u32* rest)
{
#if NGC_GX_REC
	if (gx_note_spy)
		gx_note_spy(key, n, sz);
#endif
	while (n)
	{
		if (!nt.cur || key != nt.next)
		{
			nt.cur = nt_find(key);
			if (!nt.cur)
				return false;
			nt.at = 0;
			nt.next = key;
			nt.salt += 0x10000;
		}
		gx_note* h = nt.cur;
		const u32 e = __atomic_load_n(&h->n, __ATOMIC_RELAXED);
		u32 k = e > nt.at ? e - nt.at : 0;
		k = k < n ? k : n;
		if (h->pass != sz || !k)
		{
			//(the next one may start here)
			const bool on = nt.at && h->pass == sz;
			nt.cur = 0;
			if (on)
				continue;
			return false;
		}
		const u16* x = nt_ix(h) + nt.at;
		const u32 s = nt.salt;
		u32 none = 0;
		for (u32 i = 0; i < k; i++)
		{
			none |= (u32)x[i] + 1;
			o[i] = x[i] | s;
		}
		if (none >> 16)
			return false;
		*rest |= h->rest;
		nt.at += k;
		nt.next = key = key + k * sz;
		nt.used += k;
		o += k;
		n -= k;
	}
	return true;
}

void gx_note_lap()
{
	nt.rlap += 1u << NT_LAP;
	nt_find(nt.rlap);
	//(a draw's first vertices may be in the new one already)
	if (nt.cur && (s32)(nt.cur->key - nt.rlap) < 0)
		nt.cur = 0;
}
