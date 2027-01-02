//the linked image (aot_a32_valid.h av_image) : where the branches of the functions go , the tables' words , and between two conventions
//or to a function that isn't there the thunk is walked : whatever the caller has somewhere the callee finds where it looks , and
//its results come back . each way in goes where a function , a side block or its recipe says , each place the code can be left at has
//one . p , at : the bytes and where they are , of a file's too once they are relocated
#include "aot_a32_valid.h"
#include "aot_a32_dec.h"
#include "aot_a32_chk.h"
#include "aot_late.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/a32.h"
#include <algorithm>
#include <stdarg.h>

static struct
{
	const an_mod* m;
	const u8* p;
	u64 at;
	char* err;
	u32 cap;
	bool bad;
} L;
static bool no(const char* fmt, ...) NGC_PRINTF(1, 2);
static bool no(const char* fmt, ...)
{
	if (!L.bad && L.cap)
	{
		va_list a;
		va_start(a, fmt);
		vsnprintf(L.err, L.cap, fmt, a);
		va_end(a);
	}
	L.bad = true;
	return false;
}
static bool word(u32 at, u32* w)
{
	if ((at & 3) || at >= L.m->c.len)
		return no("+%X: that isn't in the code", at);
	memcpy(w, L.p + at, 4);
	return true;
}
static bool insn(u32 at, ad_insn* i)
{
	u32 w = 0;
	return word(at, &w) && (ad_decode(w, i) || no("+%X: %08X , nobody knows it", at, w));
}

//---- a thunk ----
//what is in a register or the context : somebody's value of a slot by a number , 0 : nothing anybody asks for
enum : u32
{
	TK_REG = 1u << 16,//the register as it was at the start
	TK_CTX = 2u << 16,//the slot's , in the context there
	TK_PL = 3u << 16,//.. that the caller has in a register
	TK_OUT = 4u << 16,//.. that the callee gives back in one
	TK_BACK = 5u << 16,//.. it left in the context
	TK_K = 6u << 16,//a constant , k[]
	TK_RET = 7u << 16,
	TK_JUNK = 8u << 16//(aot_junk) nobody reads that slot
};
struct walk
{
	u32 r[16], d[32], c[S_GUEST_END], k[256], nk;
	u32 st[4], sp;//pushed : words
	bool late;//f0-f13 in the context are f64s
	u32 mark;//.. fN is , by its byte
	u8 word[64];//the words of a double that are junk , by slot off S_PS0
	u32 half;//(movw's register + 1)
};
static walk T;
static u32 tk(u32 v)
{
	for (u32 i = 0; i < T.nk; i++)
		if (T.k[i] == v)
			return TK_K + i;
	if (T.nk == 256)
		return 0;
	T.k[T.nk] = v;
	return TK_K + T.nk++;
}
static u32* reg(u32 h)
{
	return hr_cls(h) == A32C_G ? &T.r[hr_reg(h)] : &T.d[hr_reg(h)];
}
//the context's slot at [r11 , ofs] , its width
static s32 slot_at(s32 ofs, u32 n)
{
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (a32_cofs(slot_inf(s).ofs) == ofs && (n == 8) == (slot_inf(s).ty == T_F64))
			return (s32)s;
	return -1;
}
static bool odd(u32 at, const ad_insn& i)
{
	char t[128];
	ad_text(i, at, t, sizeof(t));
	return no("+%X: %s , that has no business between two conventions", at, t);
}
//junk for a slot (0x7FF8BAD0 + its number , a double's words both) , or the byte that says fN is two f64s
static bool junk(const ad_insn& i)
{
	const s32 o = i.am & AU_UP ? (s32)i.imm : -(s32)i.imm;
	const u32 v = T.r[i.d], r = (u32)(o - a32_cofs(CTX_OFS(AN_LATE)));
	if (T.r[A32_BASE] != TK_REG + A32_BASE || i.sh != AH_IMM || i.am != (AU_PRE | (i.am & AU_UP)))
		return false;
	if (i.x == 1 && r < LT_N && v == tk(0))
	{
		T.mark |= 1u << r;
		return true;
	}
	const u32 k = v >= TK_K && v < TK_RET ? T.k[v - TK_K] - 0x7FF8BAD0 : S_GUEST_END;
	if (i.x != 4 || k >= S_GUEST_END)
		return false;
	const s32 at = a32_cofs(slot_inf(k).ofs);
	if (slot_inf(k).ty != T_F64)
	{
		T.c[k] = o == at ? TK_JUNK + k : T.c[k];
		return o == at;
	}
	if (o != at && o != at + 4)
		return false;
	//(while an f32 may be there the whole is both lanes')
	if ((k & 31) < LT_N && !T.late && !(T.mark >> (k & 31) & 1))
		return false;
	T.word[k - S_PS0] |= o == at ? 1 : 2;
	T.c[k] = T.word[k - S_PS0] == 3 ? TK_JUNK + k : 0;
	return true;
}
//runs to a jump : its insn , where it is
static bool run(u32* at, ad_insn* i)
{
	for (u32 n = 0; n < 512; n++, *at += 4)
	{
		if (!insn(*at, i))
			return false;
		const bool st = i->op == AI_STR || i->op == AI_VSTR;
		if (i->cc != 14)
			return no("+%X: a condition between two conventions", *at);
		if (T.half && (i->op != AI_MOVT || i->d + 1u != T.half) && i->op != AI_MOVW)
			T.half = 0;
		switch (i->op)
		{
		case AI_B:
		case AI_BL:
			*at += 4;
			return true;
		case AI_MOVW:
			T.r[i->d] = tk(i->imm);
			T.half = i->d + 1u;
			break;
		case AI_MOVT:
			if (T.half != i->d + 1u || T.r[i->d] < TK_K || T.r[i->d] >= TK_RET)
				return no("+%X: half a constant", *at);
			T.r[i->d] = tk((T.k[T.r[i->d] - TK_K] & 0xFFFF) | i->imm << 16);
			break;
		case AI_DP: {
			//mov , mvn of a constant
			if ((i->x != 13 && i->x != 15) || i->s || i->sh != AH_IMM)
				return odd(*at, *i);
			T.r[i->d] = tk(i->x == 15 ? ~i->imm : i->imm);
			break;
		}
		case AI_STR:
		case AI_LDR:
			//lr over a call
			if (i->n == A_SP)
			{
				if (i->d != A_LR || i->x != 4 || i->sh != AH_IMM || i->imm != 8 || i->am != (st ? AU_PRE | AU_WB : AU_UP | AU_WB) || (st ? T.sp > 2 : T.sp < 2))
					return odd(*at, *i);
				T.sp -= st ? 0 : 2;
				if (st)
				{
					T.st[T.sp] = T.r[A_LR];
					T.st[T.sp + 1] = 0;
				}
				else
					T.r[A_LR] = T.st[T.sp];
				T.sp += st ? 2 : 0;
				break;
			}
			[[fallthrough]];
		case AI_VSTR:
		case AI_VLDR: {
			const bool f = i->op == AI_VSTR || i->op == AI_VLDR;
			if (st && !f && i->n == A32_BASE && junk(*i))
				break;
			if (i->n != A32_BASE || T.r[A32_BASE] != TK_REG + A32_BASE || (f ? !i->f64 : i->x != 4 || i->sh != AH_IMM || i->am != (AU_PRE | (i->am & AU_UP))))
				return odd(*at, *i);
			const s32 s = slot_at(i->am & AU_UP ? (s32)i->imm : -(s32)i->imm, f ? 8 : 4);
			if (s < 0 || (f && !T.late && (u32)(s - S_PS0) % 32 < LT_N && !(T.mark >> (s - S_PS0) % 32 & 1)))
				return no(s < 0 ? "+%X: no slot of the context" : "+%X: that float may be an f32 still", *at);
			u32& x = f ? T.d[i->d] : T.r[i->d];
			(st ? T.c[s] : x) = st ? x : T.c[s];
			break;
		}
		case AI_STM:
			if (i->n != A_SP || i->regs != (1u << A32_BASE | 1u << A_LR) || i->am != (AU_PRE | AU_WB) || T.sp > 2)
				return odd(*at, *i);
			T.st[T.sp++] = T.r[A_LR];
			T.st[T.sp++] = T.r[A32_BASE];
			break;
		case AI_LDM:
			if (i->n != A_SP || i->regs != (1u << A32_BASE | 1u << A_PC) || i->am != (AU_UP | AU_WB) || T.sp != 2)
				return odd(*at, *i);
			T.r[A32_BASE] = T.st[1];
			T.r[A_PC] = T.st[0];
			T.sp = 0;
			*at += 4;
			return true;
		default:
			return odd(*at, *i);
		}
	}
	return no("+%X: it doesn't end", *at);
}
//.. , the context's floats on the way
static bool walk_to(u32* at, ad_insn* i)
{
	while (run(at, i))
	{
		if (i->op != AI_BL || *at - 4 + i->imm != L.m->stub[ANT_LATE])
			return true;
		//(it keeps all but lr : that is on the stack)
		T.late = true;
		T.r[A_LR] = 0;
	}
	return false;
}
static u32 value(const nir_conv& a, u32 s)//what the caller has in s
{
	for (u32 k = 0; k < a.ni; k++)
		if (a.in[k].slot == s && !(a.in[k].fl & CVF_TOLD))
			return a.in[k].fl & CVF_KNOWN ? tk(a.in[k].k) : TK_PL + s;
	return TK_CTX + s;
}
static bool stays(u32 from, bool lr)//what no call may change
{
	bool ok = !lr || T.r[A_LR] == TK_REG + A_LR;
	for (u32 r = 4; r < 12; r++)
		ok &= T.r[r] == TK_REG + r;
	for (u32 d = 8; d < 16; d++)
		ok &= T.d[d] == TK_REG + 16 + d;
	return ok || no("+%X: a register of somebody's is gone", from);
}
//the way from a caller by a to function k (its body) , or to nobody (k < 0 : ip has pc , + 1 if the lr is told) . std : from outside , junk may be on it
static bool way(const nir_conv& a, s32 k, u32 pc, u32 from, bool std = false)
{
	const an_mod& m = *L.m;
	char t[16];
	memset(&T, 0, sizeof(T));
	for (u32 r = 0; r < 16; r++)
		T.r[r] = TK_REG + r;
	for (u32 d = 0; d < 32; d++)
		T.d[d] = TK_REG + 16 + d;
	for (u32 s = 0; s < S_GUEST_END; s++)
		T.c[s] = TK_CTX + s;
	bool told = false;
	for (u32 i = 0; i < a.ni; i++)
	{
		const cv_pl& p = a.in[i];
		told |= (p.fl & CVF_TOLD) != 0;
		if (p.hr != HR_NONE)
			*reg(p.hr) = TK_PL + p.slot;
		//(what only a register has : nobody may look for it in the context)
		if (!(p.fl & CVF_TOLD))
			T.c[p.slot] = p.fl & CVF_BOTH ? value(a, p.slot) : 0;
	}
	u32 at = from;
	ad_insn i;
	if (!walk_to(&at, &i))
		return false;
	if (i.op != AI_B && i.op != AI_BL)
		return no("+%X: it goes nowhere", at - 4);
	const u32 to = at - 4 + i.imm;
	const auto lost = [&](const sset an_fn::* j, u32 s, u32 v) { return std && k >= 0 && v == TK_JUNK + s && ss_has(m.fn[(u32)k].*j, s); };
	static const nir_conv none = {};
	const nir_conv& b = k < 0 ? none : m.fn[(u32)k].fr.cv;
	if (k < 0)
	{
		ad_insn q;
		if (i.op != AI_B || T.r[A32_IP] != tk(pc | (u32)told) || !insn(to, &q) || q.op != AI_B || to + q.imm != m.stub[ANT_C])
			return no("+%X: nobody is told that %08X isn't here", from, pc);
	}
	else if (to != m.fn[(u32)k].at)
		return no("+%X: it goes to +%X , function %08X.%u is at +%X", from, to, m.fn[(u32)k].pc, m.fn[(u32)k].var, m.fn[(u32)k].at);
	bool ltold = false;
	for (u32 q = 0; q < b.ni; q++)
	{
		const cv_pl& p = b.in[q];
		ltold |= (p.fl & CVF_TOLD) != 0;
		if (p.hr != HR_NONE && *reg(p.hr) != value(a, p.slot))
			return no("+%X: %s isn't where function %08X.%u looks for it", from, slot_name(p.slot, t), m.fn[(u32)k].pc, m.fn[(u32)k].var);
		if (const u32 v = value(a, p.slot); (p.fl & CVF_KNOWN) && v >= TK_K && v != tk(p.k))
			return no("+%X: function %08X.%u takes %s for something else", from, m.fn[(u32)k].pc, m.fn[(u32)k].var, slot_name(p.slot, t));
		if ((p.fl & CVF_BOTH) && T.c[p.slot] != value(a, p.slot))
			return no("+%X: %s isn't in the context too", from, slot_name(p.slot, t));
	}
	if (told && !ltold && k >= 0)
		return no("+%X: nobody tells the lr", from);
	for (u32 s = 0; s < S_GUEST_END; s++)
	{
		bool in = false;
		for (u32 q = 0; q < b.ni; q++)
			in |= b.in[q].slot == s && b.in[q].hr != HR_NONE;
		if (!in && T.c[s] != value(a, s) && !lost(&an_fn::jin, s, T.c[s]))
			return no("+%X: %s isn't in the context", from, slot_name(s, t));
	}
	if (i.op == AI_B)
	{
		if (T.sp || (k >= 0 && (a.no || b.no)))
			return no("+%X: nobody brings the results", from);
		return stays(from, true);
	}
	//.. a frame of its own , a record for who comes through it
	if (T.sp != 2 || T.st[0] != TK_REG + A_LR || T.st[1] != TK_REG + A32_BASE)
		return no("+%X: its frame", from);
	const an_site* s = 0;
	for (u32 lo = 0, hi = m.site.n; lo < hi && !s;)
	{
		const u32 x = (lo + hi) / 2;
		s = m.site[x].at == at ? &m.site[x] : 0;
		m.site[x].at < at ? (void)(lo = x + 1) : (void)(hi = x);
	}
	if (!s || s->kind != ANS_CALL || s->fr != 1 || s->sm != AOT_NONE || s->hs != AOT_NONE)
		return no("+%X: no record of its call , or another one", from);
	const an_fn& y = m.fn[s->fn];
	if (y.pc != AOT_NONE || y.fr.g != (1u << A32_BASE | 1u << A_LR) || y.fr.nd || y.fr.slots || y.at != from)
		return no("+%X: its record says another frame", from);
	if (!stays(from, false))
		return false;
	for (u32 r = 0; r < 16; r++)
		T.r[r] = r < 4 || r == A32_IP || r == A_LR ? 0 : T.r[r];
	for (u32 d = 0; d < 32; d++)
		T.d[d] = d >= 8 && d < 16 ? T.d[d] : 0;
	for (u32 q = 0; q < S_GUEST_END; q++)
		T.c[q] = TK_BACK + q;
	for (u32 q = 0; q < b.no; q++)
	{
		*reg(b.out[q].hr) = TK_OUT + b.out[q].slot;
		T.c[b.out[q].slot] = 0;
	}
	T.late = false;
	T.mark = 0;
	memset(T.word, 0, sizeof(T.word));
	if (!walk_to(&at, &i))
		return false;
	if (i.op != AI_LDM || T.r[A_PC] != TK_REG + A_LR)
		return no("+%X: it doesn't go back", from);
	const auto is = [&](u32 q) {
		for (u32 x = 0; x < b.no; x++)
			if (b.out[x].slot == q)
				return TK_OUT + q;
		return TK_BACK + q;
	};
	for (u32 q = 0; q < a.no; q++)
		if (*reg(a.out[q].hr) != is(a.out[q].slot))
			return no("+%X: the result %s isn't where the caller looks for it", from, slot_name(a.out[q].slot, t));
	for (u32 q = 0; q < S_GUEST_END; q++)
	{
		bool in = false;
		for (u32 x = 0; x < a.no; x++)
			in |= a.out[x].slot == q;
		if (!in && T.c[q] != is(q) && !lost(&an_fn::jout, q, T.c[q]))
			return no("+%X: the result %s isn't in the context", from, slot_name(q, t));
	}
	return stays(from, false);
}

//---- the image ----
static bool alike(const cv_pl* a, u32 na, const cv_pl* b, u32 nb)
{
	bool ok = na == nb;
	for (u32 i = 0; i < na && ok; i++)
		ok = a[i].slot == b[i].slot && a[i].hr == b[i].hr && a[i].fl == b[i].fl && a[i].k == b[i].k;
	return ok;
}
static bool alike(const nir_conv& a, const nir_conv& b)
{
	return alike(a.in, a.ni, b.in, b.ni) && alike(a.out, a.no, b.out, b.no);
}
static bool table(const an_rel& r)
{
	const an_mod& m = *L.m;
	ad_insn lo, hi;
	if (!insn(r.at, &lo) || !insn(r.at + 4, &hi))
		return false;
	if (lo.op != AI_MOVW || hi.op != AI_MOVT || lo.d != r.var || hi.d != r.var || lo.cc != 14 || hi.cc != 14)
		return no("+%X: that isn't a table's address", r.at);
	const an_tab& t = m.tab[r.to];
	const u32 a = (lo.imm | hi.imm << 16) + t.lo - (u32)L.at;
	for (u32 k = 0; k < t.n; k++)
	{
		u32 w = 0;
		const u32 is = m.tw[t.w0 + k];
		if (!word(a + 4 * k, &w))
			return false;
		if (w != (is ? (u32)L.at + is : 0u))
			return no("+%X: the table's word for %08X is %X , not +%X", r.at, t.lo + 4 * k, w, is);
	}
	return true;
}
struct key//a function by pc and variant
{
	u32 pc, var, i;
};
struct went//a way that isn't to a body : from a convention to function k (-1 : none , pc isn't here)
{
	u32 to, cv, pc;
	s32 k;
};
static bool operator<(const key& a, const key& b)
{
	return a.pc != b.pc ? a.pc < b.pc : a.var < b.var;
}
static bool operator<(const went& a, const went& b)
{
	return a.to != b.to ? a.to < b.to : a.cv != b.cv   ? a.cv < b.cv
	                                    : a.pc != b.pc ? a.pc < b.pc
	                                                   : a.k < b.k;
}
static s32 find(const avec<key>& fn, u32 pc, u32 var)
{
	const key k = { pc, var, 0 };
	const key* x = std::lower_bound(fn.p, fn.p + fn.n, k);
	return x != fn.p + fn.n && !(k < *x) ? (s32)x->i : -1;
}
static const an_ent* in_at(u32 pc)
{
	const avec<an_ent>& e = L.m->ent;
	const an_ent* x = std::lower_bound((const an_ent*)e.p, (const an_ent*)e.p + e.n, pc, [](const an_ent& a, u32 v) { return a.gpc < v; });
	return x != e.p + e.n && x->gpc == pc ? x : 0;
}
//a side block goes on : into a way in , before a function's own the word at sp is the guest's lr first , as the dispatcher has it
static bool onward(const an_rel& r, u32 to)
{
	const an_ent* const e = in_at(r.to);
	if (!e)
		return no("+%X: it goes on at %08X , there is no way in", r.at, r.to);
	if (!(e->fl & AFE_STD))
		return to == e->at || no("+%X: it goes to +%X , the way in at %08X is at +%X", r.at, to, r.to, e->at);
	ad_insn a, b, c, d;
	if (!insn(to, &a) || !insn(to + 4, &b) || !insn(to + 8, &c) || !insn(to + 12, &d))
		return false;
	const auto w = [](const ad_insn& i, u32 op, u32 n, s32 o) { return i.op == op && i.cc == 14 && i.x == 4 && i.d == A32_IP && i.n == n && i.sh == AH_IMM && i.am == (AU_PRE | (o < 0 ? 0 : AU_UP)) && i.imm == (u32)std::abs(o); };
	const bool ok = w(a, AI_LDR, A32_BASE, a32_cofs(slot_inf(S_LR).ofs)) && b.op == AI_DP && b.cc == 14 && b.x == 14 && !b.s && b.d == A32_IP && b.n == A32_IP && b.sh == AH_IMM && b.imm == 3 && w(c, AI_STR, A_SP, 0);
	return (ok && d.op == AI_B && d.cc == 14 && to + 12 + d.imm == e->at) || no("+%X: that isn't the way to function %08X from a side block", to, r.to);
}
static bool branch(const an_rel& r, const avec<key>& fn, avec<went>& go)
{
	const an_mod& m = *L.m;
	ad_insn b;
	if (!insn(r.at, &b))
		return false;
	if (b.op != AI_B && b.op != AI_BL)
		return no("+%X: no branch", r.at);
	const u32 to = r.at + b.imm;
	if (r.kind == ANR_ENT)
		return onward(r, to);
	if (r.kind == ANR_STUB)
		return to == m.stub[r.to] || no("+%X: it goes to +%X , stub %u is at +%X", r.at, to, r.to, m.stub[r.to]);
	//(a variant that isn't there : the function itself)
	s32 k = find(fn, r.to, r.var);
	k = k < 0 ? find(fn, r.to, 0) : k;
	const nir_conv& a = m.cv[r.cv];
	//(nobody knows its r1 , or it wants an lr the caller only has in its map : no native call)
	if (k >= 0 && (m.fn[(u32)k].nosp || (an_told(a) && !an_told(m.fn[(u32)k].fr.cv))))
		k = -1;
	if (k < 0 || to != m.fn[(u32)k].at)
		av_add(go) = went{ to, r.cv, r.to, k };
	else if (!alike(a, m.fn[(u32)k].fr.cv))
		return no("+%X: function %08X.%u has another convention", r.at, m.fn[(u32)k].pc, m.fn[(u32)k].var);
	return true;
}
//where C goes on when it is done , or somebody who has left there
static u32 goes_on(const an_site& s)
{
	return s.kind == ANS_CALL || s.kind == ANS_TIME || s.kind == ANS_BACK || s.kind == ANS_EXIT ? s.gpc : s.kind == ANS_INTERP ? s.gpc + 4
	                                                                                                                           : AOT_NONE;
}
//the ways in : each address once , to its function , its side block or by its recipe . no place without one
static bool ways(const avec<key>& fn)
{
	const an_mod& m = *L.m;
	avec<key> part = { 0, 0, 0 }, res = { 0, 0, 0 };
	for (u32 i = 0; i < m.part.n; i++)
		av_add(part) = key{ m.part[i].pc, 0, i };
	for (u32 i = 0; i < m.res.n; i++)
		if (!m.res[i].out)
			av_add(res) = key{ m.res[i].gpc, 0, i };
	std::sort(part.p, part.p + part.n);
	std::sort(res.p, res.p + res.n);
	//(a side block is where its code begins)
	for (u32 i = 0, q = 0; i < m.part.n && !L.bad; i++)
	{
		while (q < m.fn.n && m.fn[q].at < m.part[i].at)
			q++;
		if (q == m.fn.n || m.fn[q].at != m.part[i].at || !m.fn[q].fr.side || m.fn[q].pc0 != m.part[i].pc)
			no("the side block at %08X: there is none at +%X", m.part[i].pc, m.part[i].at);
	}
	for (u32 i = 0; i < m.ent.n && !L.bad; i++)
	{
		const an_ent& e = m.ent[i];
		const s32 k = find(fn, e.gpc, 0), b = find(part, e.gpc, 0), r = find(res, e.gpc, 0);
		char t[1300];
		if (i && m.ent[i - 1].gpc >= e.gpc)
			no("entry %08X: twice , or not in order", e.gpc);
		else if (e.fl & AFE_STD)
		{
			if (k < 0 || m.fn[(u32)k].part || e.at != m.fn[(u32)k].std || (m.fn[(u32)k].nosp && !(e.fl & AFE_NOCALL)))
				no("entry %08X: it isn't a function's", e.gpc);
		}
		else if (r >= 0)
		{
			//(nobody to go on when a test says no : only by hand)
			const an_res& x = m.res[(u32)r];
			bool ram = false, tst = false;
			for (u32 q = x.t0; q < x.t0 + x.nt; q++)
				(m.tst[q].ram && an_noram ? ram : tst) = true;
			if (tst && b < 0 && m.part.n)
				no("entry %08X: it has a test and no side block", e.gpc);
			else if (ram && !(e.fl & AFE_TEST))
				no("entry %08X: a test is left out , nobody says so", e.gpc);
			else if (!av_res(m, L.p, L.at, (u32)r, e.at, b >= 0 ? m.part[(u32)b].at : m.unone, t, sizeof(t)))
			{
				char q[600];
				no("entry %08X: %s : %s", e.gpc, t, an_way_str(m.x.p + x.x0, m.to.p + x.o0, x.no, m.tst.p + x.t0, x.nt, x.ret, q, sizeof(q)));
			}
		}
		else if (b < 0 || e.at != m.part[(u32)b].at)
			no("entry %08X: nobody's", e.gpc);
	}
	const auto there = [&](u32 pc) { return in_at(pc) || std::binary_search((const u32*)m.away.p, (const u32*)m.away.p + m.away.n, pc); };
	for (u32 i = 0; i < m.site.n && !L.bad && (m.place.n || m.part.n); i++)
		if (const u32 pc = goes_on(m.site[i]); pc != AOT_NONE && !there(pc) && m.site[i].gpc)
			no("+%X: it can be left at %08X , there is no way in", m.site[i].at, pc);
	av_free(part);
	av_free(res);
	return !L.bad;
}
//---- the cold area ---- a piece each , in order , all of it . it may be anywhere else on its own then : nothing in it asks where it is but for
//its own constants , a branch goes out of it to what is there from the start or to where another one begins . nobody but the dispatcher
//gets to one from outside
static u32 piece(u32 a)
{
	const af_wait *const w = L.m->wait.p, *const e = w + L.m->wait.n, *x = std::upper_bound(w, e, a, [](u32 v, const af_wait& k) { return v < k.at; });
	return x == w ? AOT_NONE : (u32)(x - w) - 1;
}
static const an_reloc* relo(u32 a)//the first one there or behind
{
	const avec<an_reloc>& r = L.m->relo;
	return std::lower_bound((const an_reloc*)r.p, (const an_reloc*)r.p + r.n, a, [](const an_reloc& x, u32 v) { return x.at < v; });
}
//code [lo , hi) : what it loads off pc is in there and no code (told : AFR_POOL says so , and of nothing else) , its branches as said
static void stretch(u32 lo, u32 hi, bool told)
{
	const an_mod& m = *L.m;
	const an_reloc *r = relo(lo), *const re = m.relo.p + m.relo.n;
	avec<u32> k = { 0, 0, 0 };
	u32 k0 = 0, pool = lo;
	for (u32 a = lo; a < hi && !L.bad; a += 4)
	{
		while (r != re && r->at < a)
			r++;
		const an_reloc* const x = r != re && r->at == a ? r : 0;
		pool = x && x->kind == AFR_POOL ? a + 4 * x->v : pool;
		if (pool > hi)
			no("+%X: constants up to +%X , its piece ends at +%X", a, pool, hi);
		//(they go up nearly in order)
		while (k0 < k.n && k[k0] + 4096 < a)
			k0++;
		const bool data = std::find(k.p + k0, k.p + k.n, a) != k.p + k.n;
		if (told && data != (a < pool))
			no("+%X: a constant nobody says is one , or the other way round", a);
		if (data)
			continue;
		ad_insn i;
		u32 w = 0;
		//(the stubs have some nobody else needs)
		if (!told && word(a, &w) && !ad_decode(w, &i))
			continue;
		if (!insn(a, &i))
			break;
		if (i.op == AI_B || i.op == AI_BL)
		{
			//(a call of C has no address yet , or the loader's)
			if (x && x->kind == AFR_CALL)
				continue;
			const u32 to = a + i.imm, q = piece(to);
			if (!told ? to >= m.cold : (to < lo || to >= hi) && to >= m.cold && (q == AOT_NONE || to >= m.c.len || m.wait[q].at != to || i.op == AI_BL))
				no(told ? "+%X: it goes into the middle of a piece , +%X" : "+%X: it goes to +%X , that isn't there at the start", a, to);
			continue;
		}
		if ((i.op == AI_LDR || i.op == AI_VLDR) && i.n == A_PC)
		{
			const u32 at = i.am & AU_UP ? a + 8 + i.imm : a + 8 - i.imm, n = i.op == AI_VLDR && i.f64 ? 2 : 1;
			if ((i.op == AI_LDR && i.sh != AH_IMM) || (at & 3) || at <= a || at + 4 * n > hi)
				no("+%X: it loads +%X , that isn't its own", a, at);
			for (u32 j = 0; j < n; j++)
				av_add(k) = at + 4 * j;
		}
		else if (told && ((i.n == A_PC && (i.op == AI_LDR || i.op == AI_STR || i.op == AI_VSTR || i.op == AI_LDM || i.op == AI_STM)) || (i.op == AI_DP && ((i.n == A_PC && i.x != 13 && i.x != 15) || (i.sh != AH_IMM && i.m == A_PC)))))
			no("+%X: it goes by where it is", a);
	}
	av_free(k);
}
static bool pieces()
{
	const an_mod& m = *L.m;
	const avec<af_wait>& w = m.wait;
	if (!m.cold || (w.n && w[0].at != m.cold) || (m.cold & 31))
		return no("the cold area is at +%X , its first piece at +%X", m.cold, w.n ? w[0].at : m.c.len);
	u32 waits = 0;
	for (u32 i = 0; i < m.ent.n && !L.bad; i++)
	{
		const an_ent& e = m.ent[i];
		const u32 k = piece(e.at);
		waits += !(e.fl & AFE_STD);
		if (e.fl & AFE_STD ? e.at >= m.cold : k == AOT_NONE || w[k].at != e.at || w[k].pc != e.gpc)
			no("entry %08X: no piece begins at +%X , or it has to be there from the start", e.gpc, e.at);
	}
	for (u32 k = 0; k < w.n && !L.bad; k++)
	{
		const u32 hi = k + 1 < w.n ? w[k + 1].at : m.c.len;
		waits -= w[k].pc != 0;
		w[k].at < hi ? stretch(w[k].at, hi, true) : (void)no("the piece at +%X is empty", w[k].at);
	}
	if (waits && !L.bad)
		no("%u pieces nobody has an entry for , or the other way round", waits);
	if (!L.bad)
		stretch(0, m.data, false);
	for (u32 i = 0; i < m.tw.n && !L.bad; i++)
		if (m.tw[i] >= m.cold)
			no("a table's word is +%X , that isn't there at the start", m.tw[i]);
	return !L.bad;
}
bool av_image(const an_mod& m, const u8* p, u64 at, char* err, u32 errcap)
{
	const av_clock clock;
	L = { &m, p, at, err, errcap, false };
	static const nir_conv none = {};
	avec<key> fn = { 0, 0, 0 };
	avec<went> go = { 0, 0, 0 };
	for (u32 i = 0; i < m.fn.n; i++)
		if (m.fn[i].pc != AOT_NONE)
			av_add(fn) = key{ m.fn[i].pc, m.fn[i].var, i };
	std::sort(fn.p, fn.p + fn.n);
	for (u32 i = 0; i < m.rel.n && !L.bad; i++)
		m.rel[i].kind == ANR_TABLE ? table(m.rel[i]) : branch(m.rel[i], fn, go);
	std::sort(go.p, go.p + go.n);
	for (u32 i = 0; i < go.n && !L.bad; i++)
		if (!i || go[i - 1] < go[i])
			way(m.cv[go[i].cv], go[i].k, go[i].pc, go[i].to);
	//everything in the context
	for (u32 i = 0; i < fn.n && !L.bad; i++)
	{
		const an_fn& f = m.fn[fn[i].i];
		if (f.var)
			continue;
		if (f.std != f.at)
			way(none, (s32)fn[i].i, f.pc, f.std, true);
		else if (!alike(f.fr.cv, none) || ss_any(f.jin) || ss_any(f.jout))
			no("+%X: the way in from outside has its arguments in the context", f.at);
	}
	if (!L.bad)
		ways(fn);
	if (!L.bad)
		pieces();
	if (char t[1300]; !L.bad && !av_on(m, p, t, sizeof(t)))
		no("the way on : %s", t);
	av_free(fn);
	av_free(go);
	const bool ok = !L.bad;
	if (ok && av_tap.image)
		av_tap.image(m);
	return ok;
}
