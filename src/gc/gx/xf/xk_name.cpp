//a key's text and back (xk_gen.h) : a line of a game's config , so nothing of the key may be missing in it
#include "xk_gen.h"
#include "gc/gx/gx_regs.h"
#include <stdarg.h>

//---- what a key is
static bool none(const void* p, u32 n)
{
	u8 r = 0;
	for (u32 i = 0; i < n; i++)
		r |= ((const u8*)p)[i];
	return !r;
}
static const char* bad_at(const xk_at& a, u32 id)
{
	const bool clr = id == XKA_CLR || id == XKA_CLR + 1;
	if (!a.mode)
		return none(&a, sizeof(a)) ? 0 : "something of an attribute that isn't there";
	if (a.mode > GX_VA_INDEX16)
		return "a mode there isn't";
	if (a.fmt > (clr ? GX_C_RGBA8888 : GX_F_F32))
		return "a format there isn't";
	if (clr ? a.cnt != 1 : (!a.cnt || a.cnt > 3) && !(id == XKA_NRM && a.cnt == 9))
		return "a count of components there isn't";
	return a.fb > (clr ? 0 : 31) ? "fraction bits there aren't" : 0;
}
static const char* bad_ch(const xk_ch& c)
{
	if (c.lit > 3 || c.msrc > 3 || c.asrc & ~c.lit || c.grey > 1 || (c.grey && !c.l[0]))
		return "a channel there isn't";
	for (u32 i = 0; i < 2; i++)
		if (c.df[i] > 2 || c.at[i] > 3 || (!(c.lit >> i & 1) && (c.df[i] | c.at[i])))
			return "lights' modes there aren't";
	for (u32 i = 0; i < 8; i++)
		if (c.l[i] & ~c.lit || (i && c.l[i] && !c.l[i - 1]))
			return "lights there aren't";
	return 0;
}
static const char* bad_tg(const xk_tg& t, bool on)
{
	if (!on)
		return none(&t, sizeof(t)) ? 0 : "a texgen past their count";
	if (t.kind > XG_REG)
		return "a texgen of another kind (emboss)";
	if (t.kind == XG_CLR ? t.row != 32 && t.row != 33 : t.row > (t.kind == XG_REG ? 13 : 0))
		return "a texgen's row there isn't";
	if (t.in > 3 || t.post > XG_PNQ1 || t.r3 > 1 || t.id > 1 || t.q1 > 1 || (t.kind != XG_REG && (t.in | t.post | t.r3)) || (t.in < 2 && t.mofs))
		return "a texgen form there isn't";
	return 0;
}
static u32 vb_of(const xk_key* k)
{
	return (4 + (k->nc == 2 ? 2 : 0) + k->nt * 2 + (k->qo ? (k->nt + 1) & ~1u : 0)) * 4;
}
void xk_pos_key(const xk_key* k, xk_key* o)
{
	memset(o, 0, sizeof(*o));
	o->kd = XKK_POS;
	o->ortho = k->ortho;
	o->pm = k->pm;
	o->pos = k->pos;
}
const char* xk_bad(const xk_key* k)
{
	if (k->kd > XKK_POS)
		return "a kernel of another kind";
	if (k->ortho > 1 || k->pm > 1 || k->qo > 1)
		return "a flag that is neither 0 nor 1";
	if (k->kd == XKK_POS)
	{
		xk_key o;
		xk_pos_key(k, &o);
		return memcmp(&o, k, sizeof(o)) ? "more than a position" : bad_at(k->pos, XKA_POS);
	}
	if (k->nc > 2 || k->nt > 8 || k->ncol > 2 || k->vb != vb_of(k))
		return "counts that don't fit together";
	const char* w = bad_at(k->pos, XKA_POS);
	w = w ? w : bad_at(k->nrm, XKA_NRM);
	for (u32 i = 0; i < 2 && !w; i++)
	{
		w = bad_at(k->clr[i], XKA_CLR + i);
		w = w ? w : bad_ch(k->ch[i]);
	}
	for (u32 i = 0; i < 8 && !w; i++)
	{
		w = bad_at(k->tex[i], XKA_TEX + i);
		w = w ? w : bad_tg(k->tg[i], i < k->nt);
	}
	return w;
}

//---- to text
struct nbuf
{
	char* p;
	u32 n;
};
static void put(nbuf& b, const char* fmt, ...) NGC_PRINTF(2, 3);
static void put(nbuf& b, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	b.n += (u32)vsnprintf(b.p + b.n, XK_NAME - b.n, fmt, ap);
	va_end(ap);
	//(no byte of a key makes one that long)
	verify(b.n < XK_NAME);
}
static void put_at(nbuf& b, const char* n, const xk_at& a)
{
	if (a.mode)
		put(b, ",%s:%u.%u.%u.%u+%u", n, a.mode, a.fmt, a.cnt, a.fb, a.ofs);
}
const char* xk_name(const xk_key* k, char buf[XK_NAME])
{
	nbuf b = { buf, 0 };
	if (k->kd == XKK_POS)
		put(b, "pos");
	else
		put(b, "vb%u,nt%u,nc%u/%u%s", k->vb, k->nt, k->nc, k->ncol, k->qo ? ",q" : "");
	put(b, "%s%s", k->ortho ? ",ortho" : "", k->pm ? ",pm" : "");
	put_at(b, "p", k->pos);
	put_at(b, "n", k->nrm);
	put_at(b, "c0", k->clr[0]);
	put_at(b, "c1", k->clr[1]);
	for (u32 i = 0; i < 8; i++)
	{
		const char t[3] = { 't', (char)('0' + i), 0 };
		put_at(b, t, k->tex[i]);
	}
	for (u32 i = 0; i < 2; i++)
	{
		const xk_ch& c = k->ch[i];
		if (i >= k->ncol && none(&c, sizeof(c)))
			continue;
		put(b, ",%c%u.m%u", c.lit ? 'L' : 'U', i, c.msrc);
		if (!c.lit)
			continue;
		put(b, ".on%u.a%u%s.d%u%u.at%u%u.l", c.lit, c.asrc, c.grey ? ".grey" : "", c.df[0], c.df[1], c.at[0], c.at[1]);
		for (u32 l = 0; l < 8 && c.l[l]; l++)
			put(b, "%u", c.l[l]);
	}
	for (u32 i = 0; i < k->nt && i < 8; i++)
	{
		const xk_tg& t = k->tg[i];
		put(b, ",g%u:%u.%u.%u.p%u%s%s%s", i, t.kind, t.row, t.in, t.post, t.r3 ? ".r3" : "", t.id ? ".id" : "", t.q1 ? ".q1" : "");
		if (t.mofs)
			put(b, ".m%u", t.mofs);
	}
	if (xk_bad(k))
		put(b, ",?");
	return buf;
}

//---- .. and back
struct rbuf
{
	const char* p;
	bool ok;
};
//w is next : past it
static bool is(rbuf& r, const char* w)
{
	const size_t n = strlen(w);
	if (strncmp(r.p, w, n))
		return false;
	r.p += n;
	return true;
}
static void want(rbuf& r, const char* w)
{
	r.ok = is(r, w) && r.ok;
}
//a number of at most n digits
static u8 num(rbuf& r, u32 n = 3)
{
	u32 v = 0, i = 0;
	for (; i < n && *r.p >= '0' && *r.p <= '9'; i++)
		v = v * 10 + (u32)(*r.p++ - '0');
	r.ok = r.ok && i && v < 256;
	return (u8)v;
}
static void get_at(rbuf& r, xk_at& a)
{
	want(r, ":");
	a.mode = num(r);
	want(r, ".");
	a.fmt = num(r);
	want(r, ".");
	a.cnt = num(r);
	want(r, ".");
	a.fb = num(r);
	want(r, "+");
	a.ofs = num(r);
}
static void get_ch(rbuf& r, xk_ch& c, bool lit)
{
	want(r, ".m");
	c.msrc = num(r, 1);
	if (!lit)
		return;
	want(r, ".on");
	c.lit = num(r, 1);
	want(r, ".a");
	c.asrc = num(r, 1);
	c.grey = is(r, ".grey");
	want(r, ".d");
	c.df[0] = num(r, 1);
	c.df[1] = num(r, 1);
	want(r, ".at");
	c.at[0] = num(r, 1);
	c.at[1] = num(r, 1);
	want(r, ".l");
	for (u32 i = 0; i < 8 && *r.p >= '0' && *r.p <= '9'; i++)
		c.l[i] = num(r, 1);
}
static void get_tg(rbuf& r, xk_tg& t)
{
	want(r, ":");
	t.kind = num(r);
	want(r, ".");
	t.row = num(r);
	want(r, ".");
	t.in = num(r);
	want(r, ".p");
	t.post = num(r);
	t.r3 = is(r, ".r3");
	t.id = is(r, ".id");
	t.q1 = is(r, ".q1");
	if (is(r, ".m"))
		t.mofs = num(r);
}
const char* xk_read(const char* s, xk_key* k)
{
	rbuf r = { s, true };
	memset(k, 0, sizeof(*k));
	if (is(r, "pos"))
		k->kd = XKK_POS;
	else
	{
		want(r, "vb");
		k->vb = num(r);
		want(r, ",nt");
		k->nt = num(r);
		want(r, ",nc");
		k->nc = num(r);
		want(r, "/");
		k->ncol = num(r);
	}
	while (r.ok && *r.p)
	{
		want(r, ",");
		const char* const w = r.p;
		const u32 i = w[0] && w[1] ? (u32)(w[1] - '0') : 8;
		if (is(r, "ortho"))
			k->ortho = 1;
		else if (is(r, "pm"))
			k->pm = 1;
		else if (is(r, "q"))
			k->qo = 1;
		else if (is(r, "p"))
			get_at(r, k->pos);
		else if (is(r, "n"))
			get_at(r, k->nrm);
		else if (i > 7 || (*w != 't' && *w != 'g' && i > 1))
			r.ok = false;
		else
		{
			r.p += 2;
			if (*w == 'c')
				get_at(r, k->clr[i]);
			else if (*w == 't')
				get_at(r, k->tex[i]);
			else if (*w == 'L' || *w == 'U')
				get_ch(r, k->ch[i], *w == 'L');
			else if (*w == 'g')
				get_tg(r, k->tg[i]);
			else
				r.ok = false;
		}
	}
	if (!r.ok)
		return "no vertex type's name";
	if (const char* const w = xk_bad(k))
		return w;
	//(another order , something twice , zeros in front : a type has one name)
	char b[XK_NAME];
	return strcmp(xk_name(k, b), s) ? "not as a vertex type's name is written" : 0;
}
