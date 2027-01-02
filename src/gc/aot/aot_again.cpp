//who may come back once more (docs/dynarec/AOT.md , passes 1) : a function that leaves the address its caller goes on at somewhere but
//in its frame has saved a context . whoever loads that goes on behind the call : of one that never returns by itself too (a thread
//waits : its caller's lr as the pc , then the scheduler for good) , of one that has returned already (setjmp : r1 goes there as well .
//the lr alone is somebody's log) . or it leaves the address of code that takes its frame down
//by its insns : where the lr and r1 it was entered w/ may be , over its blocks . calls leave them in r14-r31 . w/ the frame before its
//own (lwz rN , 0(r1)) it has its caller's too
#include "aot_flow.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include <algorithm>

using namespace gisa;

#define AG_LR (1ull << 32)
#define AG_OFF 0x40000000//(at) + what : off r1 , nobody knows where that is
enum : u8
{
	AGF_LR = 1,//its caller's address is stored , not in a frame , or handed on to who it calls
	AGF_SP = 2,//r1 is stored so , by who it calls too
	AGF_UP = 4,//the address its caller itself goes back to is
	AGF_IN = 8,//(it goes on in a frame that is there already , and takes it down)
	AGF_PC = 16//the address of such code is stored or handed on
};
struct agst
{
	u64 lr;//gprs , AG_LR : may be the lr at entry
	u32 sp, far;//r1 at entry + d , + nobody knows what
	s32 d[32];
	u32 bc, up;//the frame under its caller's , the lr in there
	u32 k, v[32], hi;//constants , those w/ a top half only
	bool on;
};
static avec<agst> A;
static avec<s32> at;//where in the frames the lr is , from r1 at entry on
static bool any_;//.. or anywhere
static avec<u32> to_;//constants it gives away

static bool join(agst& a, const agst& b)
{
	if (!a.on)
	{
		a = b;
		return a.on = true;
	}
	agst o = a;
	a.lr |= b.lr;
	a.far |= b.far;
	for (u32 r = 0; r < 32; r++)
		if ((a.sp >> r & 1) != (b.sp >> r & 1) || ((a.sp >> r & 1) && a.d[r] != b.d[r]))
			a.far |= 1u << r;
	a.sp = a.sp & b.sp & ~a.far;
	a.far &= ~a.sp;
	a.bc |= b.bc;
	a.up |= b.up;
	for (u32 r = 0; r < 32; r++)
		if ((b.k >> r & 1) && a.v[r] != b.v[r])
			a.k &= ~(1u << r);
	a.k &= b.k;
	a.hi |= b.hi;
	return o.lr != a.lr || o.sp != a.sp || o.far != a.far || o.bc != a.bc || o.up != a.up || o.k != a.k;
}
//one insn , what of AGF_* it does
static u32 insn(agst& s, u32 w, u32 g)
{
	u32 r = 0;
	if (g >= GOP_INVALID)
		return 0;
	const op_desc& o = desc(g);
	const u32 d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31;
	const s32 i = (s16)w;
	const bool x = (o.mem & MF_X) != 0;
	const defuse u = ud(g, w);
	agst n = s;
	n.lr &= ~(u64)u.def.gprs;
	n.sp &= ~u.def.gprs;
	n.far &= ~u.def.gprs;
	n.bc &= ~u.def.gprs;
	n.up &= ~u.def.gprs;
	n.k &= ~u.def.gprs;
	const auto like = [&](u32 to, u32 from) {
		n.lr |= (u64)(s.lr >> from & 1) << to;
		n.bc |= (s.bc >> from & 1) << to;
		n.up |= (s.up >> from & 1) << to;
	};
	const auto is = [&](u32 to, u32 v) {
		n.k |= 1u << to;
		n.v[to] = v;
		n.hi = (n.hi & ~(1u << to)) | (u32)(g == GOP_addis) << to;
	};
	const auto ptr = [&](u32 to, u32 from, bool kn, s32 by) {
		if ((s.sp >> from & 1) && kn)
			n.sp |= 1u << to, n.d[to] = s.d[from] + by;
		else if ((s.sp | s.far) >> from & 1)
			n.far |= 1u << to;
	};
	if (o.flags & F_STORE)
	{
		const bool st = (a && ((s.sp | s.far) >> a & 1)) || (x && ((s.sp | s.far) >> b & 1));
		const bool kn = a && !x && ((s.sp >> a & 1) || a == 1);
		const s32 q0 = a && (s.sp >> a & 1) ? s.d[a] + i : AG_OFF + i;
		const u32 k0 = d, k1 = g == GOP_stmw ? 31 : d;
		if (g == GOP_stw || g == GOP_stwu || g == GOP_stwx || g == GOP_stwux || g == GOP_stmw)
			for (u32 k = k0; k <= k1; k++)
			{
				if (s.lr >> k & 1)
				{
					if (!st)
						r |= AGF_LR;
					else if (!kn)
						any_ = true;
					else if (const s32 q = q0 + 4 * (s32)(k - k0); std::find(at.p, at.p + at.n, q) == at.p + at.n)
						av_add(at) = q;
				}
				if (!st && (s.up >> k & 1))
					r |= AGF_UP;
				if (!st && ((s.k & ~s.hi) >> k & 1))
					av_add(to_) = s.v[k];
				//(the address of a local isn't the stack)
				if (!st && (k == 1 || (s.bc >> k & 1) || ((s.sp >> k & 1) && (!s.d[k] || ((s.sp & 2) && s.d[k] == s.d[1])))))
					r |= AGF_SP;
			}
		if (o.mem & MF_UPD)
			ptr(a, a, !x, i);
	}
	else if (g == GOP_lwz || g == GOP_lwzu || g == GOP_lwzx || g == GOP_lwzux || g == GOP_lmw)
	{
		const bool st = (a && ((s.sp | s.far) >> a & 1)) || (x && ((s.sp | s.far) >> b & 1)), kn = a && !x && ((s.sp >> a & 1) || a == 1);
		const s32 q0 = a && (s.sp >> a & 1) ? s.d[a] + i : AG_OFF + i;
		for (u32 k = d; k <= (g == GOP_lmw ? 31 : d) && st; k++)
			if (any_ || (kn && std::find(at.p, at.p + at.n, q0 + 4 * (s32)(k - d)) != at.p + at.n))
				n.lr |= 1ull << k;
		//(the frames before)
		if (g == GOP_lwz && st && !i && a == 1)
			if (!(s.sp & 2))
				n.far |= 1u << d;
			else if (s.d[1])
				n.sp |= 1u << d, n.d[d] = 0;
			else
				n.bc |= 1u << d;
		else if (g == GOP_lwz && kn && !q0)
			n.bc |= 1u << d;
		else if (g == GOP_lwz && a && (s.bc >> a & 1) && i == 4)
			n.up |= 1u << d;
		if (o.mem & MF_UPD)
			ptr(a, a, !x, i);
	}
	else if (g == GOP_addi && a)
	{
		ptr(d, a, true, i);
		if (!i)
			like(d, a);
		if (s.k >> a & 1)
			is(d, s.v[a] + i);
	}
	else if (g == GOP_addis && (!a || (s.k >> a & 1)))
		is(d, (a ? s.v[a] : 0) + ((u32)i << 16));
	else if (g == GOP_ori)
	{
		if (!(w & 0xFFFF))
			ptr(a, d, true, 0), like(a, d);
		if (s.k >> d & 1)
			is(a, s.v[d] | (w & 0xFFFF));
	}
	else if (g == GOP_orx && d == b)
	{
		ptr(a, d, true, 0), like(a, d);
		if (s.k >> d & 1)
			is(a, s.v[d]);
	}
	else if (g == GOP_rlwinmx)
		like(a, d), ptr(a, d, false, 0);//(an address w/o its top or low bits)
	else if (g == GOP_mfspr && spr_num(w) == 8)
		n.lr |= (u64)(s.lr >> 32 & 1) << d;
	else if (g == GOP_mtspr && spr_num(w) == 8)
		n.lr = (n.lr & ~AG_LR) | (s.lr >> d & 1) << 32;
	else
		for (u32 k = 0; k < 32; k++)
			if ((u.def.gprs >> k & 1) && (u.use.gprs & (s.sp | s.far)))
				n.far |= 1u << k;
	s = n;
	return r;
}
//a register who it calls gets and looks at
static bool takes(const aot_prog& p, const aot_site& s, u32 m)
{
	if (!s.nt || !s.all)
		return (m & 0x7F8) != 0;
	for (u32 i = 0; i < s.nt; i++)
	{
		const aot_fn& f = p.fn[p.tgt[s.t0 + i]];
		u32 q = m;
		for (u32 k = 0; f.nb && k < p.blk[f.b0].ng && q; k++)
		{
			const u32 w = g_fetch32(p.blk[f.b0].pc + 4 * k), g = decode(w), a = w >> 16 & 31;
			if (g >= GOP_INVALID)
				break;
			const defuse u = ud(g, w);
			//(saved in its frame)
			if ((u.use.gprs & q) && !((desc(g).flags & F_STORE) && (a == 1 || a == 11 || a == 12) && !(u.use.gprs & q & (1u << a))))
				return true;
			q &= ~u.def.gprs;
		}
	}
	return false;
}
static agst entry()
{
	agst e;
	memset(&e, 0, sizeof(e));
	e.on = true;
	e.lr = AG_LR;
	e.sp = 2;
	return e;
}
static void called(agst& s)
{
	s.lr &= 0xFFFFC000;
	s.sp &= 0xFFFFC002;
	s.far &= 0xFFFFC002;
	s.bc &= 0xFFFFC000;
	s.up &= 0xFFFFC000;
	s.k &= 0xFFFFC000;
}
//a return to what it had there , not where it was called from , and not w/ r1 where it was
static bool goes_in(const agst& s)
{
	//(r1 from elsewhere : longjmp , it goes to whoever saved that)
	return !(s.lr & AG_LR) && ((s.sp | s.far) & 2) && !((s.sp & 2) && s.d[1] <= 0);
}
static u32 look(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	u32 r = 0;
	at.n = to_.n = A.n = 0;
	any_ = false;
	for (u32 b = 0; b < f.nb; b++)
		av_add(A).on = false;
	if (!f.nb)
		return 0;
	join(A[0], entry());
	for (bool ch = true; ch;)
	{
		ch = false;
		const u32 n0 = at.n + any_;
		to_.n = 0;
		for (u32 b = 0; b < f.nb; b++)
		{
			if (!A[b].on)
				continue;
			const aot_blk& k = p.blk[f.b0 + b];
			agst s = A[b];
			for (u32 j = 0; j < k.ng; j++)
			{
				const u32 w = g_fetch32(k.pc + 4 * j);
				r |= insn(s, w, decode(w));
			}
			const auto to = [&](u32 t, const agst& x) {
				if (t != AOT_NONE)
					ch |= join(A[t], x);
			};
			if ((k.fl & (AB_RET | AB_LEAVE)) && decode(g_fetch32(k.pc + 4 * k.ng - 4)) == GOP_bclrx && goes_in(s))
				r |= AGF_IN;
			to(k.taken, s);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				to(p.tgt[p.jt[k.jt].t0 + j], s);
			if (k.site != AOT_NONE)
			{
				const aot_site& t = p.site[k.site];
				if (t.cond)
					to(k.fall, s);
				if (const u32 m = (u32)s.lr & ~2u; m && takes(p, t, m))
					r |= AGF_LR;
				for (u32 j = 3; j < 11; j++)
					if ((s.k & ~s.hi) >> j & 1)
						av_add(to_) = s.v[j];
				if (t.kind == LE_TAIL || t.kind == LE_ITAIL)
					continue;
				called(s);
			}
			to(k.fall, s);
		}
		ch |= n0 != at.n + any_;
	}
	return r;
}

//the code at pc , no function starts there
static bool ends_in(const aot_prog& p, u32 pc)
{
	agst s = entry();
	at.n = 0;
	any_ = false;
	for (u32 n = 0; n < 128 && aot_text(p, pc); n++)
	{
		const u32 w = g_fetch32(pc), g = decode(w);
		if (g >= GOP_INVALID)
			return false;
		if (g == GOP_bclrx && (w >> 21 & 20) == 20)
			return goes_in(s);
		if (g == GOP_rfi || (g == GOP_bcctrx && !(w & 1)))
			return false;
		const bool b = g == GOP_bx && !(w & 1);
		insn(s, w, g);
		if (w & 1 && (desc(g).flags & F_BRANCH))
			called(s);
		pc = b ? (w & 2 ? 0 : pc) + (u32)((s32)(w << 6) >> 6 & ~3) : pc + 4;
	}
	return false;
}
//f gets to pc by itself
static bool within(const aot_prog& p, const aot_fn& f, u32 pc)
{
	for (u32 b = 0; b < f.nb; b++)
		if (pc - p.blk[f.b0 + b].pc < 4u * p.blk[f.b0 + b].ng)
			return true;
	return false;
}
//AFN_AGAIN , for those of may (what comes back by itself) that don't : they do . true : there was one
bool aot_again(aot_prog& p, u8* may)
{
	if (aot_reads_plant & ARP_AGAIN)
		return false;
	static avec<u32> c;
	bool any = false;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_cfn* const q = aot_config_fn(*p.cfg, p.fn[i].pc);
		//(the program's start has nobody to come back to)
		if (may[i] || p.fn[i].pc == p.entry || (q && (q->fl & (ACF_NORET | ACF_ONCE))))
			continue;
		u32 r = (look(p, i) & AGF_LR) | (q && (q->fl & ACF_CTXSW));//(the config says it does)
		c.n = 0;
		for (u32 k = 0; k < to_.n; k++)
			av_add(c) = to_[k];
		std::sort(c.p, c.p + c.n);
		c.n = (u32)(std::unique(c.p, c.p + c.n) - c.p);
		for (u32 k = 0; k < c.n && !r; k++)
			if (aot_text(p, c[k]) && !within(p, p.fn[i], c[k]))
				if (const u32 t = aot_fn_at(p, c[k]); t == AOT_NONE ? ends_in(p, c[k]) : (look(p, t) & AGF_IN) != 0)
					r = AGF_PC;
		for (u32 k = 0; k < p.fn[i].ns && !r; k++)
			for (u32 j = 0; j < p.site[p.fn[i].s0 + k].nt && !r; j++)
				r = look(p, p.tgt[p.site[p.fn[i].s0 + k].t0 + j]) & AGF_UP;
		if (r)
		{
			p.fn[i].fl |= AFN_AGAIN;
			any = true;
		}
	}
	//who goes on for it , for good too , has its registers
	for (bool ch = any; ch;)
	{
		ch = false;
		for (u32 i = 0; i < p.fn.n; i++)
			for (u32 k = 0; k < p.fn[i].ns && (p.fn[i].fl & AFN_AGAIN) && !may[i]; k++)
				for (u32 j = 0; j < p.site[p.fn[i].s0 + k].nt; j++)
				{
					const u32 t = p.tgt[p.site[p.fn[i].s0 + k].t0 + j];
					const aot_cfn* const q = aot_config_fn(*p.cfg, p.fn[t].pc);
					if (!may[t] && !(p.fn[t].fl & AFN_AGAIN) && !(q && (q->fl & (ACF_NORET | ACF_ONCE))))
						p.fn[t].fl |= AFN_AGAIN, ch = true;
				}
	}
	for (u32 i = 0; i < p.fn.n; i++)
		may[i] |= (p.fn[i].fl & AFN_AGAIN) != 0;
	return any;
}
//.. and those that have come back
void aot_again_ret(aot_prog& p)
{
	static avec<u8> m;
	m.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
		av_add(m) = aot_reads_plant & ARP_AGAIN ? (u8)0 : (u8)look(p, i);
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 i = 0; i < p.site.n; i++)
			for (u32 k = 0; k < p.site[i].nt; k++)
			{
				const u8 t = m[p.tgt[p.site[i].t0 + k]];
				u8& x = m[p.site[i].fn];
				//(a jump hands on the lr it was called w/)
				const bool j = p.site[i].kind == LE_TAIL || p.site[i].kind == LE_ITAIL;
				const u8 y = x | (t & (j ? AGF_SP | AGF_LR : AGF_SP)) | (t & AGF_UP ? AGF_LR : 0);
				ch |= x != y;
				x = y;
			}
	}
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_cfn* const q = aot_config_fn(*p.cfg, p.fn[i].pc);
		if ((m[i] & (AGF_LR | AGF_SP)) == (AGF_LR | AGF_SP) && !(p.fn[i].fl & AFN_NORET) && !(q && (q->fl & ACF_ONCE)))
			p.fn[i].fl |= AFN_AGAIN;
	}
}
