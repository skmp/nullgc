//the values of the checker of finished code (aot_a32_chk.h) : made once each , what is known to come to the same is written one way :
//sums w/ their constant behind , compares w/ a constant as sums , fields as shifts and masks , a choice whose last way nobody takes w/o it
#include "aot_a32_chk.h"
#include "gc/gc_context.h"
#include "gc/jit/a32.h"
#include <algorithm>
#include <stdio.h>
#include <string.h>

struct node
{
	u8 op, x;
	u32 a, b, c;
	u32 kb;//bits that may be on
};
#define XH0 (1u << 15)//its places to begin with (a block w/ calls in all its ways may take far more)
struct hent
{
	u32 at, gen;
};
static struct
{
	avec<node> n;
	avec<hent> h;
	u32 gen, xh;//(xh : how many are looked at)
	u32 any;
} T;
u32 X_junk, X_base, X_sp;

static u32 bits_of(const node& n)
{
	const auto kb = [](u32 i) { return T.n[i].kb; };
	switch (n.op)
	{
	case X_K:
		return n.a;
	case X_AND:
		return kb(n.a) & kb(n.b);
	case X_OR:
	case X_XOR:
		return kb(n.a) | kb(n.b);
	case X_SEL:
		return kb(n.b) | kb(n.c);
	case X_SHR:
		return T.n[n.b].op == X_K && T.n[n.b].a < 32 ? kb(n.a) >> T.n[n.b].a : ~0u;
	case X_SHL:
		return T.n[n.b].op == X_K && T.n[n.b].a < 32 ? kb(n.a) << T.n[n.b].a : ~0u;
	case X_LD:
		return n.x == 1 ? 0xFF : n.x == 2 ? 0xFFFF
		                                  : ~0u;
	case X_Z:
	case X_CY:
	case X_OV:
	case X_SC:
		return 1;
	case X_FP:
		return n.x == XF_FLAG ? 1 : n.x == XF_NARROW ? ((n.c & 15) == 4 ? 0xFFFF : 0xFF)
		                                             : ~0u;
	}
	return ~0u;
}
static u32 slot(u32 op, u32 x, u32 a, u32 b, u32 c)//where it is , or goes
{
	u64 k = (a + 0x9E3779B97F4A7C15ull * (op + 1 + (x << 8))) * 0xBF58476D1CE4E5B9ull;
	k = (k ^ k >> 29 ^ b) * 0x94D049BB133111EBull;
	k = (k ^ k >> 31 ^ c) * 0x9E3779B97F4A7C15ull;
	u32 i = (u32)(k >> 32) & (T.xh - 1);
	for (; T.h[i].gen == T.gen; i = (i + 1) & (T.xh - 1))
		if (const node& n = T.n[T.h[i].at]; n.op == op && n.x == x && n.a == a && n.b == b && n.c == c)
			break;
	return i;
}
static void grow(u32 to)
{
	T.gen++;
	T.xh = to;
	while (T.h.n < to)
		av_add(T.h) = hent{ 0, 0 };
	for (u32 k = 1; k < T.n.n; k++)
	{
		const node& n = T.n[k];
		T.h[slot(n.op, n.x, n.a, n.b, n.c)] = { k, T.gen };
	}
}
u32 xmk(u32 op, u32 x, u32 a, u32 b, u32 c)
{
	u32 i = slot(op, x, a, b, c);
	if (T.h[i].gen == T.gen)
		return T.h[i].at;
	if (T.n.n >= T.xh / 2)
	{
		grow(2 * T.xh);
		i = slot(op, x, a, b, c);
	}
	node n = { (u8)op, (u8)x, a, b, c, 0 };
	n.kb = bits_of(n);
	av_add(T.n) = n;
	T.h[i] = { T.n.n - 1, T.gen };
	return T.n.n - 1;
}
void x_begin()
{
	T.n.n = 0;
	grow(XH0);
	av_add(T.n);//(0 : no value)
	T.any = 0;
	X_junk = xmk(X_JUNK, 0, 0);
	X_base = xmk(X_BASE, 0, 0);
	X_sp = xmk(X_SP, 0, 0);
}
u32 xk(u32 v)
{
	return xmk(X_K, 0, v);
}
u32 xd(u64 v)
{
	return xpr(xk((u32)v), xk((u32)(v >> 32)));
}
u32 xin(u32 loc)
{
	return xmk(X_IN, 0, loc);
}
u32 xany()
{
	return xmk(X_ANY, 0, ++T.any);
}
bool x_is_k(u32 x, u32* v)
{
	*v = T.n[x].a;
	return T.n[x].op == X_K;
}
static INLINE bool isk(u32 x)
{
	return T.n[x].op == X_K;
}
static INLINE u32 kof(u32 x)
{
	return T.n[x].a;
}
u32 xroot(u32 a, u32* k)
{
	const node& n = T.n[a];
	*k = n.op == X_ADD && isk(n.b) ? kof(n.b) : 0;
	return n.op == X_ADD && isk(n.b) ? n.a : a;
}
u32 xadd(u32 a, u32 b)
{
	if (a == X_junk || b == X_junk)
		return X_junk;
	if (isk(a))
		std::swap(a, b);
	if (isk(b))
	{
		u32 k;
		if (isk(a))
			return xk(kof(a) + kof(b));
		const u32 r = xroot(a, &k);
		k += kof(b);
		return k ? xmk(X_ADD, 0, r, xk(k)) : r;
	}
	//(their constants together)
	u32 i, j;
	const u32 p = xroot(a, &i), q = xroot(b, &j);
	if (i + j || i)
		return xadd(xadd(p, q), xk(i + j));
	if (T.n[p].op == X_NEG && T.n[p].a == q)
		return xk(0);
	if (T.n[q].op == X_NEG && T.n[q].a == p)
		return xk(0);
	return xmk(X_ADD, 0, std::min(p, q), std::max(p, q));
}
u32 xneg(u32 a)
{
	if (a == X_junk)
		return a;
	u32 k;
	const u32 r = xroot(a, &k);
	if (isk(a))
		return xk(0 - kof(a));
	if (k)
		return xadd(xneg(r), xk(0 - k));
	return T.n[a].op == X_NEG ? T.n[a].a : xmk(X_NEG, 0, a);
}
u32 xsub(u32 a, u32 b)
{
	return xadd(a, xneg(b));
}
u32 xand(u32 a, u32 b)
{
	if (a == X_junk || b == X_junk)
		return X_junk;
	if (isk(a))
		std::swap(a, b);
	if (isk(b))
	{
		const u32 k = kof(b);
		if (isk(a))
			return xk(kof(a) & k);
		if (!(T.n[a].kb & ~k))
			return a;
		if (!(T.n[a].kb & k))
			return xk(0);
		if (T.n[a].op == X_AND && isk(T.n[a].b))
			return xand(T.n[a].a, xk(kof(T.n[a].b) & k));
		//(nothing of one side is left)
		if (T.n[a].op == X_OR)
		{
			const u32 p = T.n[a].a, q = T.n[a].b;
			if (!(T.n[p].kb & k))
				return xand(q, b);
			if (!(T.n[q].kb & k))
				return xand(p, b);
		}
		//(a constant that says nothing more)
		return xmk(X_AND, 0, a, xk(k & T.n[a].kb));
	}
	return a == b ? a : xmk(X_AND, 0, std::min(a, b), std::max(a, b));
}
u32 xor_(u32 a, u32 b)
{
	if (a == X_junk || b == X_junk)
		return X_junk;
	if (isk(a))
		std::swap(a, b);
	if (isk(b))
	{
		if (isk(a))
			return xk(kof(a) | kof(b));
		if (!kof(b))
			return a;
		return xmk(X_OR, 0, a, b);
	}
	return a == b ? a : xmk(X_OR, 0, std::min(a, b), std::max(a, b));
}
u32 xeor(u32 a, u32 b)
{
	if (a == X_junk || b == X_junk)
		return X_junk;
	if (isk(a))
		std::swap(a, b);
	if (isk(b))
	{
		if (isk(a))
			return xk(kof(a) ^ kof(b));
		if (!kof(b))
			return a;
		if (T.n[a].op == X_XOR && isk(T.n[a].b))
			return xeor(T.n[a].a, xk(kof(T.n[a].b) ^ kof(b)));
		return xmk(X_XOR, 0, a, b);
	}
	return a == b ? xk(0) : xmk(X_XOR, 0, std::min(a, b), std::max(a, b));
}
u32 xnot(u32 a)
{
	return xeor(a, xk(~0u));
}
//no more than the lowest byte of the count is looked at
u32 xsh(u32 t, u32 a, u32 b)
{
	if (a == X_junk || b == X_junk)
		return X_junk;
	if (isk(b))
	{
		const u32 k = kof(b) & 0xFF;
		return t == AH_ROR ? xshk(t, a, k & 31) : xshk(t, a, std::min(k, 32u));
	}
	return xmk(X_SHL + t, 1, a, xand(b, xk(0xFF)));
}
u32 xshk(u32 t, u32 a, u32 k)
{
	if (a == X_junk || !k)
		return a;
	if (isk(a))
	{
		const u32 v = kof(a);
		return xk(t == AH_LSL ? (k < 32 ? v << k : 0) : t == AH_LSR   ? (k < 32 ? v >> k : 0)
		                                                : t == AH_ASR ? (u32)((s32)v >> std::min(k, 31u))
		                                                              : v >> k | v << (32 - k));
	}
	if (k == 32 && t != AH_ASR)
		return xk(0);
	//(two one after the other)
	const node& n = T.n[a];
	if (n.op == X_SHL + t && t != AH_ROR && isk(n.b))
		return t != AH_ASR && kof(n.b) + k > 31 ? xk(0) : xshk(t, n.a, std::min(kof(n.b) + k, 31u));
	return xmk(X_SHL + t, 0, a, xk(t == AH_ASR ? std::min(k, 31u) : k));
}
u32 xbf(u32 a, u32 l, u32 w, bool sx)
{
	if (!sx)
		return xand(xshk(AH_LSR, a, l), xk(w < 32 ? (1u << w) - 1 : ~0u));
	if (a == X_junk)
		return a;
	if (l + w == 32)
		return xshk(AH_ASR, a, l);
	if (isk(a))
		return xk((u32)((s32)(kof(a) << (32 - l - w)) >> (32 - w)));
	return xmk(X_SBF, w, a, l);
}
u32 xbfi(u32 a, u32 b, u32 l, u32 w)
{
	if (a == X_junk || b == X_junk)
		return X_junk;
	const u32 m = (w < 32 ? (1u << w) - 1 : ~0u) << l;
	b = xand(b, xk(m >> l));
	if (w == 32)
		return b;
	if (isk(a) && isk(b))
		return xk((kof(a) & ~m) | kof(b) << l);
	//(what was there before in the same place)
	while (T.n[a].op == X_BFI && T.n[a].c == l && T.n[a].x == w)
		a = T.n[a].a;
	return xmk(X_BFI, w, a, b, l);
}
u32 xz(u32 a)
{
	if (a == X_junk)
		return a;
	if (isk(a))
		return xk(!kof(a));
	//(a bit's other)
	return T.n[a].kb == 1 ? xeor(a, xk(1)) : xmk(X_Z, 0, a);
}
u32 xn(u32 a)
{
	return xshk(AH_LSR, a, 31);
}
u32 xcy(u32 a, u32 b, u32 c)
{
	if (a == X_junk || b == X_junk || c == X_junk)
		return X_junk;
	if (isk(a))
		std::swap(a, b);
	if (isk(a) && isk(c))
		return xk((u32)(((u64)kof(a) + kof(b) + kof(c)) >> 32));
	if (isk(b) && isk(c) && kof(c))
		return kof(b) == ~0u ? xk(1) : xcy(a, xk(kof(b) + 1), xk(0));
	if (isk(b) && isk(c) && !kof(b))
		return xk(0);
	if (!isk(b) && a > b)
		std::swap(a, b);
	return xmk(X_CY, 0, a, b, c);
}
u32 xov(u32 a, u32 b, u32 c)
{
	if (a == X_junk || b == X_junk || c == X_junk)
		return X_junk;
	if (isk(a))
		std::swap(a, b);
	if (isk(a) && isk(c))
	{
		const u32 s = kof(a) + kof(b) + kof(c);
		return xk(((s ^ kof(a)) & (s ^ kof(b))) >> 31);
	}
	if (isk(b) && isk(c) && kof(c) && kof(b) != 0x7FFFFFFF)
		return xov(a, xk(kof(b) + 1), xk(0));
	if (isk(b) && isk(c) && !kof(b) && !kof(c))
		return xk(0);
	if (!isk(b) && a > b)
		std::swap(a, b);
	return xmk(X_OV, 0, a, b, c);
}
//---- a choice ---- a condition w/ its bits as they are in m
#define ATOMS 6
static u32 atom(u32* at, u32* n, u32 x)
{
	for (u32 i = 0; i < *n; i++)
		if (at[i] == x)
			return i;
	if (*n < ATOMS)
		at[*n] = x;
	return (*n)++;
}
static u32 told(u32 x, u32* at, u32* n, u32 m)
{
	const node& k = T.n[x];
	if (k.op == X_K)
		return k.a & 1;
	if (k.kb == 1 && (k.op == X_AND || k.op == X_OR || k.op == X_XOR))
	{
		const u32 p = told(k.a, at, n, m), q = told(k.b, at, n, m);
		return k.op == X_AND ? p & q : k.op == X_OR ? p | q
		                                            : p ^ q;
	}
	const u32 i = atom(at, n, x);
	return i < ATOMS ? m >> i & 1 : 0;
}
//conditions that hold , or don't : can all of that be
struct cset
{
	u32 c[ATOMS];
	u8 on[ATOMS];
	u32 n;
};
static bool can(const cset& s)
{
	u32 at[ATOMS], n = 0;
	for (u32 m = 0; m == 0 || m < 1u << std::min(n, (u32)ATOMS); m++)
	{
		bool ok = true;
		for (u32 k = 0; k < s.n; k++)
			ok &= told(s.c[k], at, &n, m) == s.on[k];
		if (ok || n > ATOMS)
			return true;
	}
	return false;
}
//x where s holds , w/o what no way leads to then
static u32 prune(u32 x, cset& s)
{
	const node n = T.n[x];
	if (s.n < ATOMS && n.op != X_SEL && n.op != X_K && n.kb == 1)
	{
		//(a bit those say already)
		bool is[2];
		s.c[s.n++] = x;
		for (u32 k = 0; k < 2; k++)
		{
			s.on[s.n - 1] = (u8)k;
			is[k] = can(s);
		}
		s.n--;
		return is[0] == is[1] ? x : xk(is[1]);
	}
	if (n.op != X_SEL || s.n == ATOMS)
		return x;
	u32 v[2];
	bool is[2];
	s.c[s.n++] = n.a;
	for (u32 k = 0; k < 2; k++)
	{
		s.on[s.n - 1] = !k;
		is[k] = can(s);
		v[k] = is[k] ? prune(k ? n.c : n.b, s) : 0;
	}
	s.n--;
	if (!is[0] || !is[1])
		return is[0] ? v[0] : is[1] ? v[1]
		                            : x;
	return v[0] == n.b && v[1] == n.c ? x : xmk(X_SEL, 0, n.a, v[0], v[1]);
}
u32 xsel(u32 c, u32 a, u32 b)
{
	if (isk(c))
		return kof(c) ? a : b;
	if (a == b)
		return a;
	if (c == X_junk)
		return c;
	//(the other way round is the same)
	if (T.n[c].op == X_XOR && isk(T.n[c].b) && kof(T.n[c].b) == 1)
		return xsel(T.n[c].a, b, a);
	if (isk(a) && isk(b) && T.n[c].kb == 1 && kof(a) < 2 && kof(b) < 2)
		return xeor(c, b);
	cset s = { { c }, { 1 }, 1 };
	a = prune(a, s);
	s.on[0] = 0;
	b = prune(b, s);
	return xmk(X_SEL, 0, c, a, b);
}
u32 xwhen(u32 c, u32 x)
{
	if (T.n[x].op != X_SEL)
		return x;
	const u32 a = T.n[x].a, b = T.n[x].b, z = T.n[x].c;
	return a == c ? b : a == xeor(c, xk(1)) ? z
	                                        : x;
}

//---- doubles , what floats do ----
u32 xlo(u32 d)
{
	return d == X_junk ? d : T.n[d].op == X_PR ? T.n[d].a
	                                           : xmk(X_LO, 0, d);
}
u32 xhi(u32 d)
{
	return d == X_junk ? d : T.n[d].op == X_PR ? T.n[d].b
	                                           : xmk(X_HI, 0, d);
}
u32 xpr(u32 lo, u32 hi)
{
	if (T.n[lo].op == X_LO && T.n[hi].op == X_HI && T.n[lo].a == T.n[hi].a)
		return T.n[lo].a;
	return lo == X_junk && hi == X_junk ? lo : xmk(X_PR, 0, lo, hi);
}
u32 xfp(u32 op, u32 a, u32 b, u32 c)
{
	if (a == X_junk || b == X_junk || (c == X_junk && op != XF_IS))
		return X_junk;
	//(a sum and a product are the same the other way round but for whose nan it is : they are not turned)
	return xmk(X_FP, op, a, b, c);
}

//---- memory ----
u32 xld(u32 mem, u32 at, u32 n)
{
	if (at == X_junk)
		return at;
	return xmk(X_LD, n, at, mem);
}
u32 xst(u32 mem, u32 at, u32 v, u32 n)
{
	return xmk(X_ST, n, mem, at, n == 4 ? v : xand(v, xk(n == 1 ? 0xFF : 0xFFFF)));
}

//---- as text ----
u32 x_text(u32 x, char* t, u32 cap, u32 deep)
{
	static const char* const nm[] = { "-", "", "in", "saved", "base", "sp", "any", "junk", "after", "+", "neg", "&", "|", "^", "<<", ">>", "sar", "ror", "rrx", "*", "mulhs", "mulhu", "clz", "sbf", "bfi", "sat", "z", "cy", "ov", "sc", "?", "ld", "st", "lo", "hi", "pr", "fp" };
	const node& n = T.n[x];
	if (n.op == X_K)
		return (u32)std::max(0, snprintf(t, cap, "%X", n.a));
	if (n.op == X_IN)
	{
		const u32 l = n.a;
		return (u32)std::max(0, l < 16 ? snprintf(t, cap, "r%u'", l) : l < XL_N       ? snprintf(t, cap, "s%u'", l - 16)
		                                                               : l < XL_STK   ? snprintf(t, cap, "%s'", l == XL_MEM ? "mem" : "flag")
		                                                                 : l < XL_CTX ? snprintf(t, cap, "[sp%+d]'", 4 * ((s32)l - XL_STK - XL_SP0))
		                                                                              : snprintf(t, cap, "[ctx+%X]'", 4 * (l - XL_CTX)));
	}
	u32 o = (u32)std::max(0, snprintf(t, cap, "%s", nm[n.op]));
	const auto more = [&](const char* s) {
		if (o < cap)
			o += (u32)std::max(0, snprintf(t + o, cap - o, "%s", s));
	};
	if (n.x && o < cap)
		o += (u32)std::max(0, snprintf(t + o, cap - o, "%u", n.x));
	if (n.op <= X_AFTER)
	{
		if (o < cap && (n.op == X_SAVED || n.op == X_ANY || n.op == X_AFTER))
			o += (u32)std::max(0, snprintf(t + o, cap - o, "%u:%u", n.a, n.b));
		return std::min(o, cap);
	}
	more("(");
	const u32 k = n.op == X_ST || n.op == X_SEL || n.op == X_FP || n.op == X_CY || n.op == X_OV ? 3 : n.op == X_NEG || n.op == X_CLZ || n.op == X_Z || n.op == X_LO || n.op == X_HI ? 1
	                                                                                                                                                                                : 2;
	for (u32 i = 0; i < k && o < cap; i++)
	{
		const u32 y = i == 0 ? n.a : i == 1 ? n.b
		                                    : n.c;
		if (i && (y || i == 1))
			more(" , ");
		if (n.op == X_SBF && i)
			o += (u32)std::max(0, snprintf(t + o, cap - o, "%u", y));
		else if (y && deep && o < cap)
			o += x_text(y, t + o, cap - o, deep - 1);
		else if (y)
			more("..");
	}
	if (n.op == X_BFI && o < cap)
		o += (u32)std::max(0, snprintf(t + o, cap - o, " at %u", n.c));
	more(")");
	return std::min(o, cap);
}

//---- states ----
#define XL_MAX (XL_CTX + (u32)sizeof(gc_context) / 4 + 2)
void xs_init(xstate& s, const char* who)
{
	s.who = who;
	while (s.v.n < XL_MAX)
		av_add(s.v);
}
void xs_block(xstate& s)
{
	for (u32 i = 0; i < s.log.n; i += 2)
		s.v[s.log[i]] = 0;
	s.log.n = 0;
}
u32 xs_none(xstate& s, u32 loc)
{
	return loc >= XL_CTX && s.v[XL_EPO] ? xmk(X_AFTER, 0, s.v[XL_EPO], loc) : xin(loc);
}
u32 xs_get(xstate& s, u32 loc)
{
	const u32 x = s.v[loc];
	return x ? x : xs_none(s, loc);
}
void xs_set(xstate& s, u32 loc, u32 x)
{
	av_add(s.log) = loc;
	av_add(s.log) = s.v[loc];
	s.v[loc] = x;
}
u32 xs_d(xstate& s, u32 d)
{
	return xpr(xs_get(s, XL_S + 2 * d), xs_get(s, XL_S + 2 * d + 1));
}
void xs_setd(xstate& s, u32 d, u32 x)
{
	xs_set(s, XL_S + 2 * d, xlo(x));
	xs_set(s, XL_S + 2 * d + 1, xhi(x));
}
u32 xs_mark(const xstate& s)
{
	return s.log.n;
}
void xs_back(xstate& s, u32 mark)
{
	while (s.log.n > mark)
	{
		s.log.n -= 2;
		s.v[s.log[s.log.n]] = s.log[s.log.n + 1];
	}
}
u32 xs_cc(xstate& s, u32 cc)
{
	const u32 f[4] = { xs_get(s, XL_N), xs_get(s, XL_N + 1), xs_get(s, XL_N + 2), xs_get(s, XL_N + 3) };
	return x_cc(f, cc);
}
u32 x_cc(const u32* f, u32 cc)
{
	const auto g = [&](u32 k) { return f[k]; };
	u32 x;
	switch (cc >> 1)
	{
	case 0:
		x = g(1);
		break;
	case 1:
		x = g(2);
		break;
	case 2:
		x = g(0);
		break;
	case 3:
		x = g(3);
		break;
	case 4:
		x = xand(g(2), xeor(g(1), xk(1)));
		break;
	case 5:
		x = xeor(xeor(g(0), g(3)), xk(1));
		break;
	case 6:
		x = xand(xeor(g(1), xk(1)), xeor(xeor(g(0), g(3)), xk(1)));
		break;
	default:
		return xk(1);
	}
	return cc & 1 ? xeor(x, xk(1)) : x;
}
//a place in the host's stack or the context (0 : memory)
static u32 place(u32 at, u32* k)
{
	const u32 r = xroot(at, k);
	if (r == X_sp && (s32)*k >= -4 * XL_SP0 && (s32)*k < 4 * (XL_STKN - XL_SP0))
	{
		*k += 4 * XL_SP0;
		return XL_STK;
	}
	if (r == X_base && *k >= A32_CTX_OFS && *k < A32_CTX_OFS + sizeof(gc_context))
	{
		*k -= A32_CTX_OFS;
		return XL_CTX;
	}
	return 0;
}
u32 xs_load(xstate& s, u32 at, u32 n)
{
	u32 k;
	const u32 z = n & 15, sx = n & 16;
	if (const u32 p = place(at, &k); p)
	{
		if (k & (z - 1))
			return xany();
		u32 w = xs_get(s, p + k / 4);
		if (z == 4)
			return w;
		//(what was put there last)
		const u32 l = 8 * (k & 3);
		for (; T.n[w].op == X_BFI && T.n[w].x == 8 * z; w = T.n[w].a)
			if (T.n[w].c == l)
				return xbf(T.n[w].b, 0, 8 * z, sx);
		return xbf(w, l, 8 * z, sx);
	}
	return xld(xs_get(s, XL_MEM), at, n);
}
void xs_store(xstate& s, u32 at, u32 v, u32 n)
{
	u32 k;
	const u32 p = place(at, &k);
	if (!p)
		xs_set(s, XL_MEM, xst(xs_get(s, XL_MEM), at, v, n));
	else if (k & (n - 1))
		xs_set(s, p + k / 4, xany());
	else
		xs_set(s, p + k / 4, n == 4 ? v : xbfi(xs_get(s, p + k / 4), v, 8 * (k & 3), 8 * n));
}
void xs_called(xstate& s, u32 id)
{
	//(the context's words are its from here on)
	for (u32 i = 0, n = s.log.n; i < n; i += 2)
		if (s.log[i] >= XL_CTX && s.v[s.log[i]])
			xs_set(s, s.log[i], 0);
	xs_set(s, XL_MEM, xmk(X_AFTER, 0, id, XL_MEM));
	xs_set(s, XL_EPO, id);
}
