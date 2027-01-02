//functions , blocks , call sites , jump tables , calls that never return , the call graph
//functions : from the entry by direct calls and branches out (AF_ENTRY AF_CALL AF_TAIL) , then what is left of the text
//between them (AF_PTR if its address is in the data or built in code , else AF_GAP) , again until nothing is new . where a
//function ends depends on what the others are and on which calls come back , so all of it is repeated until that stands
//none of the guesses here can make the ir wrong , only bigger or smaller : a branch to another function is a call and a
//return , code two functions reach is in both , a jump table's compares leave when no case fits . which branches are to another
//function is said at parts
#include "aot_flow.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/region.h"
#include <algorithm>

//per word of ram
enum : u16
{
	MK_SEEN = 1 << 0,//an insn of the function at hand
	MK_HEAD = 1 << 1,//a block starts there
	MK_FN = 1 << 2,//a function does
	MK_TAIL = 1 << 3,//one that is to be : a branch out of the function at hand goes there
	MK_NR = 1 << 4,//(w/ MK_FN) it never returns
	MK_COV = 1 << 5,//in a function
	MK_NO = 1 << 6,//tried , no function starts there
	MK_JT = 1 << 7,//(data) in a jump table
	MK_IN = 1 << 8,//no function whoever branches there , w/ a frame or not : a part of who does (parts)
	MK_CFG = 1 << 9,//the config names it : a function if anybody branches there
	MK_CUT = 1 << 10//.. as are those too large functions are cut at
};
static u16* mk;
#define FN_PAGE 0x1000u
static u32 mk_fns[RAM_SIZE / FN_PAGE];//functions that start in a page
static u16& mark(u32 pc)
{
	if (!mk)
	{
		mk = (u16*)calloc(RAM_SIZE / 4, 2);
		verify(mk != 0);
	}
	return mk[mem_ram_pa(pc, 4) / 4];
}
bool aot_text(const aot_prog& p, u32 pc)
{
	const aot_sect* s = (pc & 3) ? 0 : aot_sect_at(p, pc);
	return s && s->kind == AX_TEXT && pc + 4 - s->addr <= s->size && mem_ram_pa(pc, 4) != 0xFFFFFFFF;
}

u32 aot_fn_at(const aot_prog& p, u32 pc)
{
	u32 lo = 0, hi = p.nbase ? p.nbase : p.fn.n;
	while (lo < hi)
	{
		u32 m = (lo + hi) / 2;
		if (p.fn[m].pc < pc)
			lo = m + 1;
		else
			hi = m;
	}
	return lo < p.fn.n && p.fn[lo].pc == pc ? lo : AOT_NONE;
}

//where the block ending insn w at a goes
struct bend
{
	u32 taken, fall;//0 : nowhere
	u8 kind;//LE_* + 1 , 0 : no site
	u32 target;//of LE_CALL / LE_TAIL
	u8 fl;//AB_*
	bool cond;
};
static bend blk_end(const aot_prog& p, u32 entry, u32 a, u32 w)
{
	bend e;
	memset(&e, 0, sizeof(e));
	const u32 g = gisa::decode(w);
	const bool lk = w & 1;
	const bool br = g == gisa::GOP_bx || g == gisa::GOP_bcx || g == gisa::GOP_bclrx || g == gisa::GOP_bcctrx;
	e.cond = br && g != gisa::GOP_bx && (w >> 21 & 0x14) != 0x14;
	e.fall = !br || lk || e.cond ? a + 4 : 0;
	if (g == gisa::GOP_bx || g == gisa::GOP_bcx)
	{
		u32 t = rgn_br_target(g, w, a);
		if (lk && t == a + 4 && (g == gisa::GOP_bx || (w >> 21 & 4)))
			;//the pc into lr , no call
		else if (lk || (t != entry && (!aot_text(p, t) || (mark(t) & (MK_FN | MK_TAIL)))))
		{
			e.kind = 1 + (lk ? LE_CALL : LE_TAIL);
			e.target = t;
			if (lk && !e.cond && aot_text(p, t) && (mark(t) & MK_NR))
			{
				e.fall = 0;
				e.fl = AB_NORET;
			}
		}
		else
			e.taken = t;
	}
	else if (g == gisa::GOP_bclrx || g == gisa::GOP_bcctrx)
	{
		if (lk)
			e.kind = 1 + LE_IND;
		else
			e.fl = g == gisa::GOP_bclrx ? AB_RET : AB_LEAVE;
	}
	else if (g == gisa::GOP_rfi)
	{
		e.fall = 0;
		e.fl = AB_LEAVE;
	}
	if (e.kind)
		e.fl |= AB_CALL;
	return e;
}

static u32 blk_find(const aot_prog& p, const aot_fn& f, u32 pc)
{
	if (!pc)
		return AOT_NONE;
	if (p.blk[f.b0].pc == pc)
		return 0;
	u32 lo = 1, hi = f.nb;
	while (lo < hi)
	{
		u32 m = (lo + hi) / 2;
		if (p.blk[f.b0 + m].pc < pc)
			lo = m + 1;
		else
			hi = m;
	}
	return lo < f.nb && p.blk[f.b0 + lo].pc == pc ? lo : AOT_NONE;
}

//---- one function ----
#define AF_MAXT (4 * AOT_MAXI)//followed so far , AFN_BIG and w/ its blocks (nobody makes ir of it) ; over that w/o them
struct arr//somebody gets to a function other than by a call
{
	u32 fn, pc;
	bool up;//w/ a frame
};
struct bjt
{
	u32 pc;
	ajt t;
};
static struct
{
	u32 seen[AF_MAXT];
	u32 ns;
	bool over;
	avec<u32> work, dep;//pcs , how much stack is taken there
	avec<u32> tail;//functions to be
	avec<arr> to;//.. and those there are that it goes on in
	avec<u32> cut;//those that would be , were they no parts
	bool into;//it goes on in the middle of one there is
	avec<bjt> jt;
	u32 fl;
	u32 next;//the first function after it
	u32 end;//of the ram it is in
	aot_fn fn;//try_fn's
} T;

//r1 , roughly : is the frame there when it branches out ?
static u32 depth(u32 d, u32 w, u32 g)
{
	const u32 rd = w >> 21 & 31, ra = w >> 16 & 31, i = (u32)(s32)(s16)w;
	if (g == gisa::GOP_stwu && ra == 1)
		return d - i;
	if (g == gisa::GOP_stwux && ra == 1)
		return d + 0x10000;
	if (g == gisa::GOP_addi && rd == 1)
		return ra == 1 ? d - i : 0;
	if ((g == gisa::GOP_lwz && rd == 1) || (g == gisa::GOP_orx && ra == 1))
		return 0;
	return d;
}
static void go(u32 pc, u32 d)
{
	u16& m = mark(pc);
	if (!(m & (MK_SEEN | MK_HEAD)))
	{
		av_add(T.work) = pc;
		av_add(T.dep) = d;
	}
	m |= MK_HEAD;
}
//the first function from pc on , before end
static u32 next_fn(u32 pc, u32 end)
{
	while (pc < end && !(mark(pc) & MK_FN))
		pc += (pc & (FN_PAGE - 1)) || mk_fns[mem_ram_pa(pc, 4) / FN_PAGE] ? 4 : FN_PAGE;
	return std::min(pc, end);
}
//is the start of a function between the two , entry's or another one's ?
static bool over(u32 entry, u32 a, u32 t)
{
	const u32 lo = std::min(a, t), hi = std::max(a, t);
	if (lo >= entry && hi < T.next)
		return false;
	return (entry > lo && entry <= hi) || next_fn(lo + 4, hi + 4) <= hi;
}
static void trace(aot_prog& p, u32 entry)
{
	T.to.n = T.cut.n = 0;
	T.into = false;
	T.ns = 0;
	T.fl = 0;
	T.over = false;
	T.work.n = T.dep.n = 0;
	go(entry, 0);
	while (T.work.n && !(T.fl & AFN_BAD) && !T.over)
	{
		u32 d = T.dep[--T.dep.n];
		bool call = false;
		for (u32 a = T.work[--T.work.n];; a += 4)
		{
			const bool txt = aot_text(p, a);
			const u32 w = txt ? g_fetch32(a) : 0, g = gisa::decode(w);
			if (!txt || g >= gisa::GOP_INVALID)
			{
				T.fl |= a == entry ? AFN_BAD : call ? AFN_CUT
				                                    : AFN_ILL;
				if (txt)
					mark(a) &= (u16)~MK_HEAD;//(unmark goes by the insns)
				break;
			}
			u16& m = mark(a);
			if (a != entry && (m & MK_FN))
			{
				//into the next one : after a call , that didn't come back . else it has several entries
				av_add(T.to) = arr{ 0, a, d != 0 && !call };
				if (call)
				{
					T.fl |= AFN_CUT;
					break;
				}
				T.fl |= AFN_DUP;
			}
			if (m & MK_SEEN)
			{
				m |= MK_HEAD;
				break;
			}
			if (T.ns == AF_MAXT)
			{
				T.over = true;
				break;
			}
			if (m & MK_COV)
				T.fl |= AFN_DUP;
			m |= MK_SEEN;
			T.seen[T.ns++] = a;
			d = depth(d, w, g);
			call = false;
			if (!gisa::ends_block(g, w))
				continue;
			bend e = blk_end(p, entry, a, w);
			if (e.kind == 1 + LE_TAIL)
				av_add(T.to) = arr{ 0, e.target, d != 0 };
			const u32 mt = e.taken && e.taken != entry ? mark(e.taken) : 0u;
			const bool far = e.taken && e.taken != entry && !d && over(entry, a, e.taken);
			if (far && (mt & MK_IN))
				av_add(T.cut) = e.taken;
			if ((mt & MK_CFG) || (far && !(mt & MK_IN)))
			{
				//over another function's start , w/o a frame : a call in the place of a return
				const u32 tw = g_fetch32(e.taken);
				if (gisa::decode(tw) < gisa::GOP_INVALID)
				{
					T.into |= (mark(e.taken) & MK_COV) != 0;
					mark(e.taken) |= MK_TAIL;
					av_add(T.tail) = e.taken;
					e.taken = 0;
				}
			}
			if (e.taken)
				go(e.taken, d);
			if (g == gisa::GOP_bcctrx && !(w & 1))
				for (u32 i = 0; i < T.jt.n; i++)
					if (T.jt[i].pc == a)
						for (u32 k = 0; k < T.jt[i].t.count; k++)
							go(g_fetch32(T.jt[i].t.table + 4 * k) + T.jt[i].t.rel, d);
			if (!e.fall)
				break;
			if (aot_text(p, e.fall))
				mark(e.fall) |= MK_HEAD;
			call = e.kind == 1 + LE_CALL || e.kind == 1 + LE_IND;
		}
	}
	T.fl |= T.ns > AOT_MAXI || T.over ? AFN_BIG : 0;
	std::sort(T.seen, T.seen + T.ns);
}
static void build(aot_prog& p, u32 fi)
{
	aot_fn& f = p.fn[fi];
	f.b0 = p.blk.n;
	f.s0 = p.site.n;
	f.nb = f.ns = 0;
	f.ni = T.ns;
	f.end = T.ns ? T.seen[T.ns - 1] + 4 : f.pc;
	f.fl = (f.fl & ~(u32)(AFN_BAD | AFN_BIG | AFN_ILL | AFN_DUP | AFN_CUT | AFN_JTX)) | T.fl;
	if ((T.fl & AFN_BAD) || T.over)
		return;
	for (u32 i = 0; i < T.ns; i++)
	{
		const u32 a = T.seen[i];
		aot_blk* b = f.nb ? &p.blk[p.blk.n - 1] : 0;
		if (!b || (mark(a) & MK_HEAD) || b->ng == GISA_BLK_CAP || b->pc + 4 * b->ng != a)
		{
			b = &av_add(p.blk);
			b->pc = a;
			b->taken = b->fall = b->site = b->jt = AOT_NONE;
			f.nb++;
		}
		b->ng++;
	}
	//the entry's first
	for (u32 i = 1; i < f.nb; i++)
		if (p.blk[f.b0 + i].pc == f.pc)
			std::rotate(&p.blk[f.b0], &p.blk[f.b0 + i], &p.blk[f.b0 + i] + 1);
	for (u32 i = 0; i < f.nb; i++)
	{
		aot_blk& b = p.blk[f.b0 + i];
		const u32 a = b.pc + 4 * (b.ng - 1), w = g_fetch32(a);
		if (!gisa::ends_block(gisa::decode(w), w))
		{
			b.fall = blk_find(p, f, a + 4);
			continue;
		}
		bend e = blk_end(p, f.pc, a, w);
		b.fl = e.fl;
		b.taken = blk_find(p, f, e.taken);
		b.fall = blk_find(p, f, e.fall);
		//(a function started where a call that didn't come back ends , and it is in here by another way)
		if (b.fall != AOT_NONE && e.kind && e.kind - 1 != LE_TAIL && (mark(e.fall) & MK_FN) && e.fall != f.pc)
			b.fall = AOT_NONE;
		for (u32 k = 0; k < T.jt.n && gisa::decode(w) == gisa::GOP_bcctrx; k++)
		{
			if (T.jt[k].pc != a)
				continue;
			const ajt& t = T.jt[k].t;
			if (!t.count)
			{
				f.fl |= t.like ? (u32)AFN_JTX : 0u;
				continue;
			}
			b.fl &= (u16)~AB_LEAVE;
			b.jt = p.jt.n;
			aot_jt& j = av_add(p.jt);
			j.pc = a;
			j.table = t.table;
			j.count = t.count;
			j.all = t.all;
			j.t0 = p.tgt.n;
			for (u32 q = 0; q < t.count; q++)
				av_add(p.tgt) = blk_find(p, f, g_fetch32(t.table + 4 * q) + t.rel);
			u32* v = p.tgt.p + j.t0;
			std::sort(v, v + t.count);
			j.nt = (u32)(std::unique(v, v + t.count) - v);
			p.tgt.n = j.t0 + j.nt;
		}
		if ((b.fl & AB_LEAVE) && gisa::decode(w) == gisa::GOP_bcctrx && !(f.fl & AFN_JTX))
			e.kind = 1 + LE_ITAIL;//through a pointer , in the place of a return
		if (!e.kind)
			continue;
		if (e.kind == 1 + LE_ITAIL)
			b.fl = (b.fl & ~AB_LEAVE) | AB_CALL;
		b.site = p.site.n;
		aot_site& s = av_add(p.site);
		s.pc = a;
		s.fn = fi;
		s.kind = e.kind - 1;
		s.cond = e.cond;
		s.t0 = p.tgt.n;
		if (e.target)
		{
			s.nt = 1;
			s.all = true;
			av_add(p.tgt) = e.target;//(a pc , aot_find makes it the function's number)
		}
		f.ns++;
	}
}
static void unmark(const aot_prog& p)
{
	for (u32 i = 0; i < T.ns; i++)
	{
		mark(T.seen[i]) &= (u16) ~(MK_SEEN | MK_HEAD);
		if (aot_text(p, T.seen[i] + 4))
			mark(T.seen[i] + 4) &= (u16)~MK_HEAD;//(heads past the last insn seen)
	}
	for (u32 i = 0; i < T.work.n; i++)
		mark(T.work[i]) &= (u16)~MK_HEAD;
}
//the table of the bctr at a , the last insn of block i : where its labels may be , if nothing else says how many there are
static bool table(const aot_prog& p, aflow& fl, u32 i, u32 entry, u32 a, ajt* t)
{
	u32 lo = entry, hi = T.next;
	if (a < entry || a >= T.next)
	{
		//(in a part : from its start on)
		for (lo = a; !(mark(lo) & (MK_IN | MK_FN)) && aot_text(p, lo - 4);)
			lo -= 4;
		hi = next_fn(a + 4, T.end);
	}
	return aflow_table(fl, i, lo, hi, t);
}
bool aot_blocks(aot_prog& p, u32 fi)
{
	const u32 entry = p.fn[fi].pc;
	const u32 b0 = p.blk.n, s0 = p.site.n, t0 = p.tgt.n, j0 = p.jt.n;
	T.tail.n = T.jt.n = 0;
	T.end = entry - mem_ram_pa(entry, 4) + RAM_SIZE;
	T.next = next_fn(entry + 4, T.end);
	//(each round finds tables behind the ones before)
	for (u32 round = 0;; round++)
	{
		p.blk.n = b0;
		p.site.n = s0;
		p.tgt.n = t0;
		p.jt.n = j0;
		trace(p, entry);
		build(p, fi);
		bool again = false;
		u32 nb = 0;
		if (p.fn[fi].nb && round < 16)
		{
			static aflow fl;
			for (u32 i = 0; i < p.fn[fi].nb; i++)
			{
				const aot_blk& b = p.blk[p.fn[fi].b0 + i];
				const u32 a = b.pc + 4 * (b.ng - 1), w = g_fetch32(a);
				if (gisa::decode(w) != gisa::GOP_bcctrx || (w & 1))
					continue;
				if (!nb++)
				{
					//(its address kept in the frame : a pointer into the frame may be to there , for a guess it isn't)
					const u32 as = p.cfg->assume;
					p.cfg->assume |= AA_STACK_PRIVATE | AA_LOCAL_BOUNDS;
					aflow_run(fl, p, fi, AFC_ABI);
					p.cfg->assume = as;
				}
				ajt t;
				table(p, fl, i, entry, a, &t);
				u32 k = 0;
				while (k < T.jt.n && T.jt[k].pc != a)
					k++;
				if (k == T.jt.n)
					av_add(T.jt).pc = a;
				else if ((T.jt[k].t.count == t.count && T.jt[k].t.table == t.table && T.jt[k].t.all == t.all && T.jt[k].t.like == t.like) || (T.jt[k].t.count && !t.count))
					continue;//(found before its cases were in it : they are now , and what they do hides it)
				T.jt[k].t = t;
				again = true;
			}
		}
		unmark(p);
		if (!again)
			break;
	}
	//(what is closed w/o the abi's word)
	static aflow fn_;
	bool ran = false;
	for (u32 i = 0; i < p.fn[fi].nb; i++)
	{
		const u32 k = p.blk[p.fn[fi].b0 + i].jt;
		if (k == AOT_NONE || !p.jt[k].all)
			continue;
		if (!ran)
			aflow_run(fn_, p, fi, AFC_NONE);
		ran = true;
		ajt t;
		p.jt[k].sure = table(p, fn_, i, entry, p.jt[k].pc, &t) && t.all && t.table == p.jt[k].table && t.count == p.jt[k].count;
	}
	for (u32 i = 0; i < T.tail.n; i++)
		mark(T.tail[i]) &= (u16)~MK_TAIL;
	return !(T.fl & (AFN_BAD | AFN_BIG));
}

//---- all of them ----
static bool fn_add(aot_prog& p, u32 pc, u8 how)
{
	if (!aot_text(p, pc) || (mark(pc) & MK_FN))
		return false;
	mark(pc) = (u16)((mark(pc) & ~MK_IN) | MK_FN);
	mk_fns[mem_ram_pa(pc, 4) / FN_PAGE]++;
	aot_fn& f = av_add(p.fn);
	f.pc = pc;
	f.found = how;
	return true;
}
static void clr_ir(aot_prog& p)
{
	p.blk.n = p.site.n = p.tgt.n = p.jt.n = 0;
}
static void uncover()
{
	for (u32 i = 0; i < RAM_SIZE / 4; i++)
		mk[i] &= (u16) ~(MK_COV | MK_JT);
}
static void cover(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	for (u32 b = 0; b < f.nb; b++)
		for (u32 k = 0; k < p.blk[f.b0 + b].ng; k++)
			mark(p.blk[f.b0 + b].pc + 4 * k) |= MK_COV;
}
static avec<arr> tos;//all of them's T.to
//every function again (their starts changed) , w/ what they call and branch out to , until there are no new ones
static void close1(aot_prog& p)
{
	for (u32 n = ~0u; n != p.fn.n;)
	{
		n = p.fn.n;
		tos.n = 0;
		clr_ir(p);
		uncover();
		for (u32 i = 0; i < p.fn.n; i++)
		{
			aot_blocks(p, i);
			cover(p, i);
			for (u32 k = 0; k < T.tail.n; k++)
				fn_add(p, T.tail[k], AF_TAIL);
			for (u32 k = 0; k < T.to.n; k++)
				av_add(tos) = arr{ i, T.to[k].pc, T.to[k].up };
			for (u32 k = 0; k < p.fn[i].ns; k++)
			{
				const aot_site& s = p.site[p.fn[i].s0 + k];
				if (s.kind == LE_CALL)
					fn_add(p, p.tgt[s.t0], AF_CALL);
			}
		}
	}
}

//---- what is one function ----
//a branch over another function's start w/o a frame looks like a call in the place of a return , so there is a function there at
//first . it stays one if somebody calls it , has its address or names it , or if more than one of the others goes there , all of
//them w/o a frame , and none of them is gone back to (a piece of a loop) . else it is a part (MK_IN) , a branch there is one inside
//a function : of the one all ways to it go through , or , where there is none , each that gets there has a copy (PART_COPY)
//as most of them do
static bool starts(u32 pc)
{
	const u32 w = g_fetch32(pc);
	return w >> 16 == 0x9421 || w == 0x7C0802A6;//stwu r1 , mflr r0
}
//the places of functions in p.fn by address
static u32 fn_ix(const avec<arr>& at, u32 pc)
{
	const arr* x = std::lower_bound(at.p, at.p + at.n, pc, [](const arr& a, u32 v) { return a.pc < v; });
	return x < at.p + at.n && x->pc == pc ? x->fn : AOT_NONE;
}
#define PART_COPY 1024//insns , a part of more than one function is copied up to that
enum : u8
{
	PF_ROOT = 1 << 0,//somebody gets there nobody sees
	PF_WEAK = 1 << 1,//only branches do
	PF_SEEN = 1 << 2,
	PF_PART = 1 << 3
};
static bool parts(aot_prog& p)
{
	const u32 n = p.fn.n;
	avec<arr> at = { 0, 0, 0 };
	for (u32 i = 0; i < n; i++)
		av_add(at) = arr{ i, p.fn[i].pc, false };
	std::sort(at.p, at.p + n, [](const arr& a, const arr& b) { return a.pc < b.pc; });
	//who gets to whom (pc : who that is) , each pair once , by both
	avec<arr> in = { 0, 0, 0 }, out = { 0, 0, 0 };
	for (u32 i = 0; i < tos.n; i++)
		if (const u32 t = fn_ix(at, tos[i].pc); t != AOT_NONE && t != tos[i].fn)
			av_add(in) = arr{ tos[i].fn, t, tos[i].up };
	std::sort(in.p, in.p + in.n, [](const arr& a, const arr& b) {
		if (a.pc != b.pc || a.fn != b.fn)
			return a.pc != b.pc ? a.pc < b.pc : a.fn < b.fn;
		return a.up > b.up;
	});
	in.n = (u32)(std::unique(in.p, in.p + in.n, [](const arr& a, const arr& b) { return a.pc == b.pc && a.fn == b.fn; }) - in.p);
	for (u32 i = 0; i < in.n; i++)
		av_add(out) = in[i];
	std::sort(out.p, out.p + out.n, [](const arr& a, const arr& b) { return a.fn != b.fn ? a.fn < b.fn : a.pc < b.pc; });
	u32* const w = (u32*)calloc(8 * (n + 1), 4);
	u8* const fl = (u8*)calloc(n + 1, 1);
	verify(w != 0 && fl != 0);
	u32 *i0 = w, *o0 = w + (n + 1), *k = w + 2 * (n + 1), *num = w + 3 * (n + 1), *ord = w + 4 * (n + 1), *dom = w + 5 * (n + 1), *own = w + 6 * (n + 1), *st = w + 7 * (n + 1);
	for (u32 i = 0; i < in.n; i++)
	{
		i0[in[i].pc + 1]++;
		o0[out[i].fn + 1]++;
	}
	for (u32 i = 0; i < n; i++)
	{
		i0[i + 1] += i0[i];
		o0[i + 1] += o0[i];
		k[i] = o0[i];
		fl[i] = (p.fn[i].found == AF_TAIL || (p.fn[i].found == AF_GAP && !starts(p.fn[i].pc))) && !(mark(p.fn[i].pc) & (MK_CFG | MK_CUT)) ? PF_WEAK : PF_ROOT;
	}
	for (u32 i = 0; i < p.site.n; i++)
		if (p.site[i].kind == LE_CALL)
			if (const u32 t = fn_ix(at, p.tgt[p.site[i].t0]); t != AOT_NONE)
				fl[t] = PF_ROOT;
	//ord : in the order the ways from the roots go . (nobody gets to it that is known , or only those it gets to itself : a root)
	u32 c = n;
	for (u32 r = 0; r < 3 * n; r++)
	{
		const u32 v0 = r % n;
		if ((fl[v0] & PF_SEEN) || !(r >= 2 * n || (r < n ? fl[v0] & PF_ROOT : i0[v0] == i0[v0 + 1])))
			continue;
		fl[v0] |= PF_ROOT | PF_SEEN;
		st[0] = v0;
		for (u32 q = 1; q;)
		{
			const u32 v = st[q - 1];
			if (k[v] == o0[v + 1])
			{
				ord[--c] = v;
				q--;
			}
			else if (const u32 t = out[k[v]++].pc; !(fl[t] & PF_SEEN))
			{
				fl[t] |= PF_SEEN;
				st[q++] = t;
			}
		}
	}
	//dom , by num (from 1) : the last one all ways to it go through , 0 there is none . own : the first of them
	for (u32 i = 0; i < n; i++)
	{
		num[ord[i]] = i + 1;
		dom[i + 1] = AOT_NONE;
	}
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 i = 0; i < n; i++)
		{
			const u32 v = ord[i];
			u32 d = fl[v] & PF_ROOT ? 0 : AOT_NONE;
			for (u32 e = i0[v]; e < i0[v + 1] && d; e++)
			{
				u32 a = num[in[e].fn];
				if (dom[a] == AOT_NONE)
					continue;//(not looked at yet)
				for (d = d == AOT_NONE ? a : d; a != d;)
					(a > d ? a : d) = dom[a > d ? a : d];
			}
			ch |= dom[i + 1] != d;
			dom[i + 1] = d;
		}
	}
	bool any = false;
	for (u32 i = 0; i < n; i++)
	{
		const u32 v = ord[i];
		own[v] = dom[i + 1] ? own[ord[dom[i + 1] - 1]] : v;
		//(or nobody goes there any more)
		if (own[v] != v || ((fl[v] & PF_WEAK) && p.fn[v].found == AF_TAIL && i0[v] == i0[v + 1]))
			fl[v] |= PF_PART, any = true;
	}
	//(those first : who gets where changes w/ them)
	if (!any)
	{
		memset(own, 0xFF, 4 * n);
		for (u32 i = 0; i < n; i++)
		{
			//a ring : ord's first of it , then the ways in
			if (own[ord[i]] != AOT_NONE)
				continue;
			u32 q = 1, big = 0, ways = 0;
			own[ord[i]] = i;
			st[0] = ord[i];
			for (u32 m = 0; m < q; m++)
			{
				big = std::max(big, p.fn[st[m]].ni);
				for (u32 e = i0[st[m]]; e < i0[st[m] + 1]; e++)
					if (own[in[e].fn] == AOT_NONE)
					{
						own[in[e].fn] = i;
						st[q++] = in[e].fn;
					}
			}
			for (u32 m = 0; m < q; m++)
				for (u32 e = i0[st[m]]; e < i0[st[m] + 1]; e++)
					ways += own[in[e].fn] != i || (fl[in[e].fn] & PF_ROOT);
			for (u32 m = 0; m < q; m++)
			{
				const u32 v = st[m], nw = i0[v + 1] - i0[v];
				bool up = false;
				for (u32 e = i0[v]; e < i0[v + 1]; e++)
					up |= in[e].up;
				if ((fl[v] & PF_WEAK) && ((q > 1 && ways * big <= PART_COPY) || (up && nw * p.fn[v].ni <= PART_COPY)))
					fl[v] |= PF_PART, any = true;
			}
		}
	}
	u32 m = 0;
	for (u32 i = 0; i < n; i++)
	{
		if (!(fl[i] & PF_PART))
		{
			p.fn[m++] = p.fn[i];
			continue;
		}
		u16& x = mark(p.fn[i].pc);
		x = (u16)((x & ~MK_FN) | MK_IN);
		mk_fns[mem_ram_pa(p.fn[i].pc, 4) / FN_PAGE]--;
	}
	p.fn.n = m;
	free(fl);
	free(w);
	av_free(at);
	av_free(in);
	av_free(out);
	return any;
}
//one that got too large w/ its parts is cut where it goes on w/o a frame : the most that is still a function there
static bool cut(aot_prog& p)
{
	for (u32 i = 0, n = p.fn.n; i < n; i++)
	{
		if (!(p.fn[i].fl & AFN_BIG))
			continue;
		avec<u32> c = { 0, 0, 0 };
		aot_blocks(p, i);
		std::sort(T.cut.p, T.cut.p + T.cut.n);
		for (u32 q = 0; q < T.cut.n; q++)
			if (!q || T.cut[q] != T.cut[q - 1])
				av_add(c) = T.cut[q];
		u32 best = 0, at = 0;
		for (u32 q = 0; q < c.n; q++)
		{
			av_add(p.fn).pc = c[q];
			if (aot_blocks(p, n) && T.ns > best)
			{
				best = T.ns;
				at = c[q];
			}
			p.fn.n = n;
		}
		av_free(c);
		if (!at)
			continue;
		printf("aot: %08X : over %u insns w/ its parts , cut at %08X (%u of them)\n", p.fn[i].pc, AOT_MAXI, at, best);
		mark(at) |= MK_CUT;
		fn_add(p, at, AF_TAIL);
		return true;
	}
	return false;
}
static void close(aot_prog& p)
{
	do
		close1(p);
	while (parts(p) || cut(p));
	for (u32 i = 0; i < p.jt.n; i++)
		for (u32 k = 0; k < p.jt[i].count; k++)
			mark(p.jt[i].table + 4 * k) |= MK_JT;
}

//does the insn before pc go on to it ?
static bool runs_on(const aot_prog& p, u32 pc)
{
	if (!aot_text(p, pc - 4))
		return false;
	const u32 w = g_fetch32(pc - 4), g = gisa::decode(w);
	if (g >= gisa::GOP_INVALID)
		return false;
	return gisa::ends_block(g, w) ? blk_end(p, pc - 4, pc - 4, w).fall != 0 : w != 0x60000000;
}
//would it do as a function : all of it is code , it comes back or goes on elsewhere
static bool try_fn(aot_prog& p, u32 pc)
{
	if (mark(pc) & MK_NO)
		return false;
	const u32 n = p.fn.n, b0 = p.blk.n, s0 = p.site.n, t0 = p.tgt.n, j0 = p.jt.n;
	av_add(p.fn).pc = pc;
	bool ok = (aot_blocks(p, n) || (p.fn[n].nb && starts(pc))) && !(p.fn[n].fl & AFN_ILL), out = T.ns >= 8;//(or it loops for ever)
	for (u32 i = 0; i < p.fn[n].nb; i++)
	{
		const aot_blk& b = p.blk[p.fn[n].b0 + i];
		out |= (b.fl & (AB_RET | AB_LEAVE | AB_NORET)) != 0;
		if (b.site != AOT_NONE)
		{
			const aot_site& s = p.site[b.site];
			out |= s.kind == LE_TAIL || s.kind == LE_ITAIL;
			//(calls go to code)
			ok &= (s.kind != LE_CALL && s.kind != LE_TAIL) || (aot_text(p, p.tgt[s.t0]) && gisa::decode(g_fetch32(p.tgt[s.t0])) < gisa::GOP_INVALID);
		}
	}
	T.fn = p.fn[n];
	p.fn.n = n;
	p.blk.n = b0;
	p.site.n = s0;
	p.tgt.n = t0;
	p.jt.n = j0;
	if (!ok || !out)
		mark(pc) |= MK_NO;
	return ok && out;
}
//the function pc lies in the body of (not that of one w/ a part behind other functions)
static u32 around(const aot_prog& p, u32 pc)
{
	u32 at = AOT_NONE;
	for (u32 i = 0; i < p.fn.n; i++)
		if (pc > p.fn[i].pc && (at == AOT_NONE || p.fn[i].pc > p.fn[at].pc))
			at = i;
	return at != AOT_NONE && pc < p.fn[at].end ? at : AOT_NONE;
}
//.. w/ a bctr nothing is known of : it is one of its cases more likely
static bool in_open(const aot_prog& p, u32 pc)
{
	const u32 i = around(p, pc);
	return i != AOT_NONE && (p.fn[i].fl & AFN_JTX);
}
//an exception table's rows (a function , its size , a pointer into the data) name every function , that takes no address
static bool eh_row(const aot_prog& p, u32 a)
{
	const aot_sect* s = aot_sect_at(p, a);
	if (!s || a + 12 - s->addr > s->size)
		return false;
	const u32 f = g_fetch32(a), n = g_fetch32(a + 4) & ~1u, d = g_fetch32(a + 8);
	const aot_sect* t = aot_sect_at(p, d);
	return aot_text(p, f) && n && !(n & 3) && n < 0x100000 && aot_text(p, f + n - 4) && t && t->kind != AX_TEXT;
}
static bool eh_word(const aot_prog& p, u32 a)
{
	//(two rows in a row , the functions go up)
	if (!eh_row(p, a))
		return false;
	return (eh_row(p, a + 12) && g_fetch32(a + 12) > g_fetch32(a)) || (aot_sect_at(p, a - 12) && eh_row(p, a - 12) && g_fetch32(a - 12) < g_fetch32(a));
}
//(a function has it already : only if it looks like the start of another one , else it is some case's label)
static bool ptr_ok(aot_prog& p, u32 t)
{
	return aot_text(p, t) && !(mark(t) & (MK_FN | MK_NO)) && (!(mark(t) & MK_COV) || starts(t)) && !runs_on(p, t) && !in_open(p, t) && try_fn(p, t);
}
//addresses in the data , built in code
static bool find_ptrs(aot_prog& p)
{
	bool any = false;
	for (u32 i = 0; i < p.sect.n; i++)
	{
		const aot_sect s = p.sect[i];
		for (u32 a = (s.addr + 3) & ~3u; s.kind == AX_DATA && a + 4 - s.addr <= s.size; a += 4)
		{
			const u32 t = g_fetch32(a);
			if (ptr_ok(p, t) && !(mark(a) & MK_JT))
				any |= fn_add(p, t, AF_PTR);
		}
	}
	static aflow fl;
	for (u32 i = 0, n = p.fn.n; i < n; i++)
	{
		if (!p.fn[i].nb)
			continue;
		avec<u32> c = { 0, 0, 0 };
		aflow_run(fl, p, i, AFC_ABI);
		for (u32 b = 0; b < p.fn[i].nb; b++)
		{
			if (!fl.in[b].on)
				continue;
			static ast s;
			s = fl.in[b];
			for (u32 k = 0; k < p.blk[p.fn[i].b0 + b].ng; k++)
			{
				const u32 a = p.blk[p.fn[i].b0 + b].pc + 4 * k, w = g_fetch32(a), g = gisa::decode(w);
				aflow_insn(fl, s, a, w, g);
				if (g != gisa::GOP_addi && g != gisa::GOP_ori && g != gisa::GOP_addic && g != gisa::GOP_addis && g != gisa::GOP_oris)
					continue;
				const aval& v = s.r[g == gisa::GOP_ori || g == gisa::GOP_oris ? w >> 16 & 31 : w >> 21 & 31];
				if (v.k == AV_CONST && aot_text(p, v.v))
					av_add(c) = v.v;
			}
		}
		//(ptr_ok runs the flow again)
		for (u32 k = 0; k < c.n; k++)
			if (ptr_ok(p, c[k]))
				any |= fn_add(p, c[k], AF_PTR);
		av_free(c);
	}
	return any;
}
//code nobody gets to that isn't a function (try_fn's T) : it goes on in the body around it , or it takes a frame down that it
//didn't make
static bool dead_code(const aot_prog& p, u32 pc)
{
	if ((T.fl & AFN_DUP) || T.into)
	{
		const u32 g = aot_text(p, pc - 4) ? gisa::decode(g_fetch32(pc - 4)) : (u32)gisa::GOP_INVALID;
		if ((g == gisa::GOP_bx || g == gisa::GOP_bcx) && (g_fetch32(pc - 4) & 1))
			return true;//(after a call that doesn't return)
		if (around(p, pc) != AOT_NONE)
			return true;
	}
	for (u32 a = pc; aot_text(p, a); a += 4)
	{
		const u32 w = g_fetch32(a), g = gisa::decode(w), rd = w >> 21 & 31, ra = w >> 16 & 31;
		if (g >= gisa::GOP_INVALID || gisa::ends_block(g, w) || ((g == gisa::GOP_stwu || g == gisa::GOP_stwux) && ra == 1))
			return false;
		if ((g == gisa::GOP_addi && rd == 1 && !(w & 0x8000)) || (g == gisa::GOP_orx && ra == 1))
			return true;
	}
	return false;
}
//what no function has
static bool find_gaps(aot_prog& p)
{
	bool any = false;
	for (u32 i = 0; i < p.sect.n; i++)
	{
		const aot_sect s = p.sect[i];
		if (s.kind != AX_TEXT)
			continue;
		for (u32 a = s.addr; a + 4 - s.addr <= s.size; a += 4)
		{
			const u32 w = g_fetch32(a);
			if ((mark(a) & (MK_COV | MK_FN)) || !w || w == 0x60000000 || gisa::decode(w) >= gisa::GOP_INVALID || runs_on(p, a) || in_open(p, a) || !try_fn(p, a))
				continue;
			//(one that makes a frame is a function , whoever has what it goes on to : else its insides are taken for some later)
			if (!starts(a) && dead_code(p, a))
			{
				mark(a) |= MK_NO;
				continue;
			}
			any |= fn_add(p, a, AF_GAP);
			p.fn[p.fn.n - 1].fl = T.fn.fl;//(in_open)
			p.fn[p.fn.n - 1].end = T.fn.end;
			for (u32 k = 0; k < T.ns; k++)
				mark(T.seen[k]) |= MK_COV;
		}
	}
	return any;
}

//---- calls that never return ----
//a function returns if a way from its entry gets to a return , over calls of functions that do . the least set of those ;
//the rest doesn't , whatever happens in it
static bool find_noret(aot_prog& p)
{
	const u32 n = p.fn.n;
	u8* may = (u8*)calloc(n + 1, 1);
	avec<u32> st = { 0, 0, 0 };
	u8* on = (u8*)malloc(p.blk.n + 1);
	for (u32 i = 0; i < n; i++)
		p.fn[i].fl &= ~(u32)AFN_AGAIN;
	//(aot_again : by a context it has saved)
	for (bool ch = true; ch || aot_again(p, may);)
	{
		ch = false;
		for (u32 i = 0; i < n; i++)
		{
			const aot_fn& f = p.fn[i];
			const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
			if (may[i] || (c && (c->fl & ACF_NORET)))
				continue;
			bool r = !f.nb;
			memset(on, 0, f.nb);
			st.n = 0;
			if (f.nb)
			{
				av_add(st) = 0;
				on[0] = 1;
			}
			while (st.n && !r)
			{
				const aot_blk& b = p.blk[f.b0 + st[--st.n]];
				bool fall = true;
				r |= (b.fl & (AB_RET | AB_LEAVE)) != 0;
				if (b.jt != AOT_NONE)
				{
					const aot_jt& t = p.jt[b.jt];
					r |= !t.sure;
					for (u32 k = 0; k < t.nt; k++)
						if (!on[p.tgt[t.t0 + k]])
						{
							on[p.tgt[t.t0 + k]] = 1;
							av_add(st) = p.tgt[t.t0 + k];
						}
					fall = (g_fetch32(b.pc + 4 * (b.ng - 1)) >> 21 & 0x14) != 0x14;
				}
				if (b.site != AOT_NONE)
				{
					const aot_site& s = p.site[b.site];
					bool back = !s.nt || !s.all;
					for (u32 k = 0; k < s.nt; k++)
						back |= may[p.tgt[s.t0 + k]] != 0;
					if (s.kind == LE_TAIL || s.kind == LE_ITAIL)
					{
						r |= back;
						fall = s.cond;
					}
					else
						fall = s.cond || back;
				}
				//(running out of the function counts as may)
				if (fall && b.fall == AOT_NONE)
				{
					const u32 w = g_fetch32(b.pc + 4 * (b.ng - 1)), g = gisa::decode(w);
					r |= b.site != AOT_NONE || !(g == gisa::GOP_bx || (g == gisa::GOP_bcx && (w >> 21 & 0x14) == 0x14));
				}
				const u32 t[2] = { b.taken, fall ? b.fall : AOT_NONE };
				for (u32 k = 0; k < 2; k++)
					if (t[k] != AOT_NONE && !on[t[k]])
					{
						on[t[k]] = 1;
						av_add(st) = t[k];
					}
			}
			if (r)
				may[i] = 1;
			ch |= r;
		}
	}
	bool any = false;
	for (u32 i = 0; i < n; i++)
	{
		p.fn[i].fl = may[i] ? p.fn[i].fl & ~(u32)AFN_NORET : p.fn[i].fl | AFN_NORET;
		if (!may[i] && !(mark(p.fn[i].pc) & MK_NR))
		{
			mark(p.fn[i].pc) |= MK_NR;
			any = true;
		}
	}
	free(may);
	free(on);
	av_free(st);
	return any;
}

//a blr to an address the function was given , loaded (not off the stack) or made : no return , nobody knows where to . one
//loaded from its frame is taken for the caller's (lr_paired)
static void lr_gone(aot_prog& p, u32 i)
{
	aot_fn& f = p.fn[i];
	f.fl &= ~(u32)AFN_LRX;
	bool wr = false;
	for (u32 b = 0; b < f.nb && !wr; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j);
			wr |= gisa::decode(w) == gisa::GOP_mtspr && gisa::spr_num(w) == 8;
		}
	if (!wr || aot_is_helper(p, f))
		return;
	static aflow fl;
	aflow_run(fl, p, i, AFC_ABI);
	for (u32 b = 0; b < f.nb; b++)
	{
		aot_blk& k = p.blk[f.b0 + b];
		if (!fl.in[b].on || !(k.fl & AB_RET))
			continue;
		static ast s;
		s = fl.in[b];
		for (u32 j = 0; j + 1 < k.ng; j++)
		{
			const u32 w = g_fetch32(k.pc + 4 * j);
			aflow_insn(fl, s, k.pc + 4 * j, w, gisa::decode(w));
		}
		const aval& v = s.r[32];
		//(out of a saved register nobody set here : asm that shares its end , a branch comes here w/ the lr in it)
		if ((v.k == AV_ENTRY && v.r >= 14 && v.r <= 32) || ((v.k == AV_ANY || v.k == AV_SPX) && (s.ry[32] == AY_STACK || s.ry[32] == AY_IND)))
			continue;
		k.fl = (u16)((k.fl & ~AB_RET) | AB_LEAVE);
		f.fl |= AFN_LRX;
	}
}

//sites' targets : functions from here on , the config's and constant ones of indirect calls too
static void link(aot_prog& p)
{
	std::sort(p.fn.p, p.fn.p + p.fn.n, [](const aot_fn& a, const aot_fn& b) { return a.pc < b.pc; });
	clr_ir(p);
	p.skipped = 0;
	uncover();
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_blocks(p, i);
		lr_gone(p, i);
		cover(p, i);
		p.skipped += (p.fn[i].fl & AFN_BIG) != 0;
	}
	static aflow fl;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_fn& f = p.fn[i];
		bool ran = false;
		for (u32 b = 0; b < f.nb; b++)
		{
			const u32 si = p.blk[f.b0 + b].site;
			if (si == AOT_NONE)
				continue;
			aot_site& s = p.site[si];
			const aot_csite* c = aot_config_site(*p.cfg, s.pc);
			s.abi = c && c->abi;
			if (s.kind == LE_CALL || s.kind == LE_TAIL)
				continue;
			s.t0 = p.tgt.n;
			if (c && c->nt)
			{
				for (u32 k = 0; k < c->nt; k++)
					av_add(p.tgt) = p.cfg->tgt[c->t0 + k];
				s.nt = c->nt;
				s.all = true;
				s.assumed = AA_CONFIG;
				continue;
			}
			if (!ran)
				aflow_run(fl, p, i, AFC_NONE);//(what is constant is so , whatever the calls do)
			ran = true;
			if (!fl.in[b].on)
				continue;
			static ast t;
			t = fl.in[b];
			for (u32 k = 0; k + 1 < p.blk[f.b0 + b].ng; k++)
			{
				const u32 a = p.blk[f.b0 + b].pc + 4 * k, w = g_fetch32(a);
				aflow_insn(fl, t, a, w, gisa::decode(w));
			}
			const aval& v = t.r[gisa::decode(g_fetch32(s.pc)) == gisa::GOP_bcctrx ? 33 : 32];
			if (v.k == AV_CONST && aot_text(p, v.v & ~3u))
			{
				s.nt = 1;
				s.all = true;
				av_add(p.tgt) = v.v & ~3u;
			}
		}
	}
	for (u32 i = 0; i < p.site.n; i++)
	{
		aot_site& s = p.site[i];
		for (u32 k = 0; k < s.nt; k++)
		{
			u32& t = p.tgt[s.t0 + k];
			t = aot_fn_at(p, t);
			if (t == AOT_NONE)
				s.all = false;
		}
		if (!s.all)
			s.nt = 0;
	}
}

//whose address is where a call nobody sees may come from
static void taken(aot_prog& p, u32 pc)
{
	if (!aot_text(p, pc) || !(mark(pc) & MK_FN))
		return;
	const u32 i = aot_fn_at(p, pc);
	if (i != AOT_NONE)
		p.fn[i].fl |= AFN_TAKEN;
}
struct halves//lis and addi / ori : any lis alone and any two of a function that make an address do , however they get together
{
	avec<u32> hi, lo;
};
static void hl_add(halves& h, u32 w, u32 g)
{
	const u32 a = w >> 16 & 31;
	if ((g == gisa::GOP_addis && !a) || g == gisa::GOP_oris)
		av_add(h.hi) = w << 16;
	else if ((g == gisa::GOP_addi || g == gisa::GOP_addic) && a && a != 1)
		av_add(h.lo) = (u32)(s32)(s16)w;
	else if (g == gisa::GOP_ori)
		av_add(h.lo) = w & 0xFFFF;
}
static void hl_end(aot_prog& p, halves& h)
{
	std::sort(h.hi.p, h.hi.p + h.hi.n);
	h.hi.n = (u32)(std::unique(h.hi.p, h.hi.p + h.hi.n) - h.hi.p);
	std::sort(h.lo.p, h.lo.p + h.lo.n);
	h.lo.n = (u32)(std::unique(h.lo.p, h.lo.p + h.lo.n) - h.lo.p);
	for (u32 i = 0; i < h.hi.n; i++)
	{
		bool txt = false;//(is any of the text near ?)
		for (u32 k = 0; k < p.sect.n; k++)
			txt |= p.sect[k].kind == AX_TEXT && h.hi[i] + 0x10000 > p.sect[k].addr && h.hi[i] < p.sect[k].addr + p.sect[k].size + 0x8000;
		if (txt)
			taken(p, h.hi[i]);//(alone , a low half of 0)
		for (u32 k = 0; txt && k < h.lo.n; k++)
			taken(p, h.hi[i] + h.lo[k]);
	}
	h.hi.n = h.lo.n = 0;
}
static void find_taken(aot_prog& p)
{
	for (u32 i = 0; i < p.fn.n; i++)
		p.fn[i].fl &= ~(u32)(AFN_TAKEN | AFN_CALLERS);
	halves h;
	memset((void*)&h, 0, sizeof(h));
	for (u32 i = 0; i < p.sect.n; i++)
	{
		const aot_sect& s = p.sect[i];
		u32 eh = 0;
		for (u32 a = (s.addr + 3) & ~3u; s.kind == AX_DATA && a + 4 - s.addr <= s.size; a += 4)
		{
			if (a < eh)
				continue;
			if (eh_word(p, a))
				eh = a + 12;
			else
				taken(p, g_fetch32(a));
		}
	}
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_fn& f = p.fn[i];
		for (u32 b = 0; b < f.nb; b++)
			for (u32 k = 0; k < p.blk[f.b0 + b].ng; k++)
			{
				const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * k);
				hl_add(h, w, gisa::decode(w));
			}
		hl_end(p, h);
	}
	//the words in no function : code nobody gets to , as far as is known
	p.left = p.pad = p.text = 0;
	for (u32 i = 0; i < p.sect.n; i++)
	{
		const aot_sect& s = p.sect[i];
		for (u32 a = s.addr; s.kind == AX_TEXT && a + 4 - s.addr <= s.size; a += 4)
		{
			p.text++;
			if (mark(a) & MK_COV)
			{
				if (h.hi.n)
					hl_end(p, h);
				h.lo.n = 0;
				continue;
			}
			const u32 w = g_fetch32(a), g = gisa::decode(w);
			(w ? p.left : p.pad)++;
			taken(p, w);
			if (g == gisa::GOP_bx || g == gisa::GOP_bcx)
				taken(p, rgn_br_target(g, w, a));
			hl_add(h, w, g);
		}
		hl_end(p, h);
	}
	av_free(h.hi);
	av_free(h.lo);
	//(how it was found is by now who has it)
	u8* by = (u8*)calloc(p.fn.n + 1, 1);
	for (u32 i = 0; i < p.site.n; i++)
	{
		const aot_site& x = p.site[i];
		for (u32 k = 0; k < x.nt; k++)
			if (p.tgt[x.t0 + k] != x.fn)
				by[p.tgt[x.t0 + k]] |= x.kind == LE_TAIL || x.kind == LE_ITAIL ? 2 : 1;
	}
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_fn& f = p.fn[i];
		if (f.found != AF_ENTRY)
			f.found = (by[i] & 1) ? AF_CALL : by[i]                ? AF_TAIL
			                                  : (f.fl & AFN_TAKEN) ? AF_PTR
			                                                       : AF_GAP;
		if (!(f.fl & AFN_TAKEN) && (f.found == AF_CALL || f.found == AF_TAIL))
			f.fl |= AFN_CALLERS;
	}
	free(by);
}

static void seeds(aot_prog& p)
{
	p.fn.n = 0;
	for (u32 i = 0; i < RAM_SIZE / 4; i++)
		mk[i] &= MK_NR | MK_CFG | MK_CUT;
	memset(mk_fns, 0, sizeof(mk_fns));
	fn_add(p, p.entry, AF_ENTRY);
	for (u32 i = 0; i < p.cfg->tgt.n; i++)
		fn_add(p, p.cfg->tgt[i], AF_PTR);
}
//the config's lines that name nothing
static void cfg_check(aot_prog& p)
{
	p.cfg_bad = false;
	for (u32 i = 0; i < p.cfg->fn.n; i++)
		if (aot_fn_at(p, p.cfg->fn[i].pc) == AOT_NONE)
		{
			//(a profile has the loop's address : whose it is)
			u32 in = 0;
			for (u32 f = 0; f < p.fn.n && !in; f++)
				for (u32 k = p.fn[f].b0; k < p.fn[f].b0 + p.fn[f].nb; k++)
					if (p.cfg->fn[i].pc - p.blk[k].pc < 4u * p.blk[k].ng)
						in = p.fn[f].pc;
			printf("aot: config : no function starts at %08X", p.cfg->fn[i].pc);
			if (in)
				printf(" , it is in the one at %08X", in);
			printf("\n");
			p.cfg_bad = true;
		}
	for (u32 i = 0; i < p.cfg->site.n; i++)
	{
		const aot_csite& c = p.cfg->site[i];
		bool is = false;
		for (u32 k = 0; k < p.site.n; k++)
			is |= p.site[k].pc == c.pc && p.site[k].kind != LE_CALL && p.site[k].kind != LE_TAIL;
		if (!is)
			printf("aot: config : no indirect call at %08X\n", c.pc);
		p.cfg_bad |= !is;
		for (u32 k = 0; k < c.nt; k++)
			if (aot_fn_at(p, p.cfg->tgt[c.t0 + k]) == AOT_NONE)
			{
				printf("aot: config : site %08X : no function starts at %08X\n", c.pc, p.cfg->tgt[c.t0 + k]);
				p.cfg_bad = true;
			}
	}
}
void aot_find(aot_prog& p)
{
	mark(0x80000000);
	memset(mk, 0, RAM_SIZE / 4 * sizeof(mk[0]));
	p.sda_ok[0] = p.sda_ok[1] = false;
	for (u32 i = 0; i < p.cfg->fn.n; i++)
		if (p.cfg->fn[i].start && aot_text(p, p.cfg->fn[i].pc))
			mark(p.cfg->fn[i].pc) |= p.cfg->fn[i].fl & ACF_NORET ? MK_CFG | MK_NR : MK_CFG;
	for (u32 round = 0; round < 32; round++)
	{
		seeds(p);
		close(p);
		//(what is left in the order it lies there , first : the labels of a function's tables are in the data too , and by the time
		//they are looked at it is known)
		while (find_gaps(p) || find_ptrs(p))
			close(p);
		link(p);
		if (!find_noret(p))
			break;
	}
	//(link's blocks , the marks are close's : the same functions)
	aot_again_ret(p);
	find_taken(p);
	cfg_check(p);
}

//---- the call graph ----
void aot_graph(aot_prog& p)
{
	const u32 n = p.fn.n;
	//callers , counted then placed
	p.csite.n = p.order.n = 0;
	for (u32 i = 0; i < n; i++)
		p.fn[i].nc = 0;
	for (u32 i = 0; i < p.site.n; i++)
		for (u32 k = 0; k < p.site[i].nt; k++)
			p.fn[p.tgt[p.site[i].t0 + k]].nc++;
	for (u32 i = 0; i < n; i++)
	{
		p.fn[i].c0 = p.csite.n;
		for (u32 k = 0; k < p.fn[i].nc; k++)
			av_add(p.csite);
		p.fn[i].nc = 0;
	}
	for (u32 i = 0; i < p.site.n; i++)
		for (u32 k = 0; k < p.site[i].nt; k++)
		{
			aot_fn& f = p.fn[p.tgt[p.site[i].t0 + k]];
			p.csite[f.c0 + f.nc++] = i;
		}
	//tarjan's components , they come out callees first . no recursion : the stack is ours
	struct ent
	{
		u32 f, s, k;
	};
	u32* ix = (u32*)calloc(n + 1, 4);
	u32* low = (u32*)calloc(n + 1, 4);
	u8* on = (u8*)calloc(n + 1, 1);
	avec<ent> st = { 0, 0, 0 };
	avec<u32> open = { 0, 0, 0 };
	u32 t = 0, nscc = 0;
	for (u32 r = 0; r < n; r++)
	{
		if (ix[r])
			continue;
		av_add(st).f = r;
		while (st.n)
		{
			ent& e = st[st.n - 1];
			const u32 v = e.f;
			if (!ix[v])
			{
				ix[v] = low[v] = ++t;
				av_add(open) = v;
				on[v] = 1;
			}
			const aot_fn& f = p.fn[v];
			u32 w = AOT_NONE;
			while (e.s < f.ns && w == AOT_NONE)
			{
				const aot_site& s = p.site[f.s0 + e.s];
				if (e.k == s.nt)
				{
					e.s++;
					e.k = 0;
				}
				else
					w = p.tgt[s.t0 + e.k++];
			}
			if (w != AOT_NONE)
			{
				if (w == v)
					p.fn[v].fl |= AFN_REC;
				if (!ix[w])
					av_add(st).f = w;//(e is stale)
				else if (on[w] && ix[w] < low[v])
					low[v] = ix[w];
				continue;
			}
			st.n--;
			if (st.n && low[v] < low[st[st.n - 1].f])
				low[st[st.n - 1].f] = low[v];
			if (low[v] != ix[v])
				continue;
			const bool many = open[open.n - 1] != v;
			u32 x;
			do
			{
				x = open[--open.n];
				on[x] = 0;
				p.fn[x].scc = nscc;
				p.fn[x].order = p.order.n;
				if (many)
					p.fn[x].fl |= AFN_REC;
				av_add(p.order) = x;
			}
			while (x != v);
			nscc++;
		}
	}
	av_free(st);
	av_free(open);
	free(ix);
	free(low);
	free(on);
}
