//vertex kernels in a file (xk.h , docs/dynarec/AOT-FILE.md 1.5)
#include "xk.h"
#include "platform/plat.h"
#include <stdarg.h>

static bool no(char* err, u32 cap, const char* fmt, ...) NGC_PRINTF(3, 4);
static bool no(char* err, u32 cap, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, cap, fmt, ap);
	va_end(ap);
	return false;
}
//where the code begins
static u32 code_at(u32 n, u32 npc)
{
	return (u32)(sizeof(xkf_head) + n * sizeof(xkf_rec) + npc * sizeof(xk_pc) + 63) & ~63u;
}

//fnv 1a . one byte that is another one is always seen
static u32 sum_of(u32 s, const void* p, u32 n)
{
	for (u32 i = 0; i < n; i++)
		s = (s ^ ((const u8*)p)[i]) * 16777619;
	return s;
}
static u32 sum_of(const xkf_rec* r, const xk_pc* pc, const u8* code)
{
	xkf_rec t;
	memcpy(&t, r, sizeof(t));
	t.sum = 0;
	return sum_of(sum_of(sum_of(2166136261u, &t, sizeof(t)), pc, r->np * (u32)sizeof(xk_pc)), code, r->len);
}

//---- the builder's
u32 xk_file_cap(u32 n)
{
	return code_at(n, n * XK_PCS) + XKF_CODE + XK_ROOM;
}
u32 xk_file_make(const xk_key* k, u32 n, u8* o, xk_said_fn* said, void* p, char* err, u32 cap)
{
	if (n > XKF_TYPES)
	{
		no(err, cap, "%u vertex types , %u at most", n, XKF_TYPES);
		return 0;
	}
	xk_mem* const m = xk_mem_new();
	if (!m)
	{
		no(err, cap, "no memory");
		return 0;
	}
	//the constants' lists are packed at the end , the code goes down behind them then
	const u32 c0 = code_at(n, n * XK_PCS);
	memset(o, 0, c0);
	xkf_head* const h = (xkf_head*)o;
	xkf_rec* const r = (xkf_rec*)(h + 1);
	xk_pc* const pc = (xk_pc*)(r + n);
	memcpy(h->id, "XKRN", 4);
	h->n = n;
	bool ok = true;
	static xk_ent e;
	for (u32 i = 0; i < n && ok; i++)
	{
		memset((void*)&e, 0, sizeof(e));
		e.key = k[i];
		e.file = true;
		const u64 t = plat_time_us();
		cbuf c;
		cb_init(c, o + c0 + h->code, XK_ROOM, 0);
		const bool made = xk_make_as(&e, c, &xk_par_file, m);
		e.us = (u32)(plat_time_us() - t);
		e.st = made ? XKS_OK : XKS_CANT;
		r[i].key = k[i];
		if (made)
		{
			e.bytes = c.len;
			r[i].at = h->code;
			r[i].len = c.len;
			r[i].pc = h->npc;
			r[i].np = (u16)e.np;
			r[i].kb = (u16)e.kb;
			r[i].cyc = e.r.cyc;
			r[i].ins = (u16)e.r.ins;
			r[i].spills = (u16)e.r.spills;
			memcpy(pc + h->npc, e.pc, e.np * sizeof(xk_pc));
			h->npc += e.np;
			while (c.len & 63)
				cb_u32(c, 0);
			h->code += c.len;
			ok = h->code <= XKF_CODE || no(err, cap, "more than %u bytes of vertex kernels", XKF_CODE);
		}
		r[i].sum = sum_of(&r[i], pc + r[i].pc, o + c0 + r[i].at);
		if (said)
			said(p, i, &e);
	}
	xk_mem_free(m);
	const u32 c1 = code_at(n, h->npc);
	memmove(o + c1, o + c0, h->code);
	return ok ? c1 + h->code : 0;
}

//---- the loader's
bool xk_file_check(const u8* p, u32 n, char* err, u32 cap)
{
	const xkf_head* h = (const xkf_head*)p;
	if (n < sizeof(*h) || memcmp(h->id, "XKRN", 4))
		return no(err, cap, "no vertex kernels where they should be");
	if (h->n > XKF_TYPES || h->npc > h->n * XK_PCS || h->code > XKF_CODE || code_at(h->n, h->npc) + h->code != n)
		return no(err, cap, "%u vertex types , %u constants , %u bytes of code in %u bytes", h->n, h->npc, h->code, n);
	const xkf_rec* r = (const xkf_rec*)(h + 1);
	const xk_pc* pc = (const xk_pc*)(r + h->n);
	const u32 c0 = code_at(h->n, h->npc);
	for (const u8* q = (const u8*)(pc + h->npc); q < p + c0; q++)
		if (*q)
			return no(err, cap, "something in front of the vertex kernels' code");
	u32 at = 0, np = 0;
	for (u32 i = 0; i < h->n; i++, r++)
	{
		char b[XK_NAME];
		const auto bad = [&](const char* w) { return no(err, cap, "vertex kernel %u : %s : %s", i, w, xk_name(&r->key, b)); };
		if (const char* const w = xk_bad(&r->key))
			return bad(w);
		for (u32 j = 1; j <= i; j++)
			if (!memcmp(&r->key, &r[-(s32)j].key, sizeof(xk_key)))
				return bad("a second one");
		if (!r->len)
		{
			if (r->at | r->pc | r->np | r->kb | (u32)r->cyc | r->ins | r->spills || r->sum != sum_of(r, pc, 0))
				return bad("something where nothing is");
			continue;
		}
		if (r->at != at || r->len & 3 || r->len > XK_ROOM || r->len > h->code - at)
			return bad("its code can't be there");
		//(what the draw's side fills has to be what it reads)
		xk_pc l[XK_PCS];
		u32 kb = 0;
		if (xk_cant(&r->key) || xk_consts(&r->key, l, &kb) != r->np || kb != r->kb || r->pc != np || r->np > h->npc - np || memcmp(l, pc + np, r->np * sizeof(xk_pc)))
			return bad("other constants than its key has");
		if (r->sum != sum_of(r, pc + np, p + c0 + at))
			return bad("it isn't the one that was made for this type");
		np += r->np;
		for (u32 q = r->len; q < ((r->len + 63) & ~63u) && at + q < h->code; q++)
			if (p[c0 + at + q])
				return bad("something behind its code");
		at += (r->len + 63) & ~63u;
	}
	return (at == h->code && np == h->npc) || no(err, cap, "more behind the last vertex kernel");
}
const u8* xk_file_get(const u8* p, u32 i, xk_ent* e)
{
	const xkf_head* h = (const xkf_head*)p;
	const xkf_rec* r = (const xkf_rec*)(h + 1) + i;
	memset((void*)e, 0, sizeof(*e));
	e->key = r->key;
	e->file = true;
	e->st = r->len ? XKS_OK : XKS_CANT;
	if (!r->len)
	{
		const char* const w = xk_cant(&e->key);
		e->why = w ? w : "none in the file , it can't be yet";
		return 0;
	}
	e->np = r->np;
	e->kb = r->kb;
	memcpy(e->pc, (const xk_pc*)((const xkf_rec*)(h + 1) + h->n) + r->pc, r->np * sizeof(xk_pc));
	e->bytes = r->len;
	e->r.cyc = r->cyc;
	e->r.ins = r->ins;
	e->r.spills = r->spills;
	return p + code_at(h->n, h->npc) + r->at;
}
