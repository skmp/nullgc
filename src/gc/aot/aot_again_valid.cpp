//does a call come back by a context it saved ? for the checker (aot_enter_valid.cpp) , not by aot_again.cpp's states : each place the
//lr of entry gets to is followed insn by insn until it is written over
#include "aot_flow.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include <set>
#include <tuple>

using namespace gisa;

#define L_LR 32u
#define L_AT 0x100u//+ the offset in the frame / 4 , from r1 at entry
#define OFF_ANY 0x10000//r1 is somewhere
typedef std::tuple<u32, u32, s32> spot;//pc , where , r1

static const aot_blk* block(const aot_prog& p, const aot_fn& f, u32 pc)
{
	for (u32 b = 0; b < f.nb; b++)
		if (pc - p.blk[f.b0 + b].pc < 4u * p.blk[f.b0 + b].ng)
			return &p.blk[f.b0 + b];
	return 0;
}
static u32 gpr_def(u32 w)
{
	const u32 g = decode(w);
	return g >= GOP_INVALID ? 0 : ud(g, w).def.gprs;
}
//w makes an address of another one , in which register
static bool made_of(u32 w, u32* from)
{
	const u32 g = decode(w);
	*from = g == GOP_orx ? w >> 21 & 31 : w >> 16 & 31;
	if (g == GOP_rlwinmx)
		*from = w >> 21 & 31;
	return g == GOP_orx || g == GOP_rlwinmx || ((g == GOP_addi || g == GOP_lwz) && *from) || g == GOP_addx || g == GOP_subfic;
}
//is r an address in the stack in front of pc ?
static bool in_stack(const aot_prog& p, const aot_fn& f, const aot_blk& k, u32 pc, u32 r)
{
	if (r == 1)
		return true;
	u32 from;
	for (u32 a = pc; a > k.pc;)
	{
		const u32 w = g_fetch32(a -= 4);
		if (!(gpr_def(w) >> r & 1))
			continue;
		return made_of(w, &from) && (from == r ? a > k.pc && in_stack(p, f, k, a, r) : in_stack(p, f, k, a, from));
	}
	//(a frame pointer)
	for (u32 b = 0; b < f.nb; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
			if (const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j); (gpr_def(w) >> r & 1) && made_of(w, &from) && from == 1 && decode(w) != GOP_lwz)
				return true;
	return false;
}
//(a store in its frame is a save)
static bool reads_it(const aot_prog& p, const aot_fn& f, u32 r)
{
	for (u32 j = 0; f.nb && j < p.blk[f.b0].ng; j++)
	{
		const u32 w = g_fetch32(p.blk[f.b0].pc + 4 * j), g = decode(w), a = w >> 16 & 31;
		if (g >= GOP_INVALID)
			return true;
		if ((ud(g, w).use.gprs >> r & 1) && !((desc(g).flags & F_STORE) && a != r && in_stack(p, f, p.blk[f.b0], p.blk[f.b0].pc + 4 * j, a)))
			return true;
		if (gpr_def(w) >> r & 1)
			return false;
	}
	return false;
}
//(every place , w/ every r1 , at every insn once : a function has some thousand . more than SPOTS and it isn't followed to the end ,
//which is no proof : ~0)
#define SPOTS 0x80000
static u32 given_by(const aot_prog& p, u32 fn, std::set<u32>& done)
{
	if (!done.insert(fn).second)
		return 0;
	const aot_fn& f = p.fn[fn];
	std::set<spot> seen;
	avec<u32> pcs = { 0, 0, 0 }, where = { 0, 0, 0 };
	avec<s32> r1 = { 0, 0, 0 };
	u32 r = 0;
	const auto go = [&](u32 pc, u32 l, s32 o) {
		//(r1 by a loop)
		if (o > 0x8000 || o < -0x8000)
			o = OFF_ANY;
		if (seen.size() >= SPOTS)
			r = ~0u;
		else if (seen.insert(spot(pc, l, o)).second)
			av_add(pcs) = pc, av_add(where) = l, av_add(r1) = o;
	};
	if (f.nb)
		go(f.pc, L_LR, 0);
	while (pcs.n && !r)
	{
		const u32 pc = pcs[--pcs.n], l = where[--where.n];
		s32 o = r1[--r1.n];
		const aot_blk* const k = block(p, f, pc);
		if (!k)
			continue;
		const u32 w = g_fetch32(pc), g = decode(w), d = w >> 21 & 31, a = w >> 16 & 31;
		const s32 i = (s16)w;
		if (g >= GOP_INVALID)
			continue;
		const bool x = (desc(g).mem & MF_X) != 0, word = g == GOP_stw || g == GOP_stwu || g == GOP_stwx || g == GOP_stwux, load = g == GOP_lwz || g == GOP_lwzu;
		const auto slot = [&](s32 q) { return L_AT + (u32)(q / 4 + 0x1000000); };
		bool gone = l < 32 && (gpr_def(w) >> l & 1);
		if (l < 32 && ((word && d == l) || (g == GOP_stmw && d <= l)))
		{
			const bool st = (a && in_stack(p, f, *k, pc, a)) || (x && in_stack(p, f, *k, pc, w >> 11 & 31));
			if (!st)
				r = pc;
			else if (a == 1 && !x)
				go(pc + 4, slot(o + i + (g == GOP_stmw ? 4 * (s32)(l - d) : 0)), g == GOP_stwu ? o + i : o);
		}
		if (l >= L_AT && a == 1)
		{
			if (load && slot(o + i) == l)
				go(pc + 4, d, g == GOP_lwzu ? o + i : o);
			if (g == GOP_lmw && l - slot(o + i) < 32 - d)
				go(pc + 4, d + l - slot(o + i), o);
			gone |= (word || g == GOP_stmw) && !x && l - slot(o + i) < (g == GOP_stmw ? 32 - d : 1);
		}
		if (l == L_LR && g == GOP_mfspr && spr_num(w) == 8)
			go(pc + 4, d, o);
		if (l < 32 && g == GOP_mtspr && spr_num(w) == 8 && d == l)
			go(pc + 4, L_LR, o);
		if (l < 32 && g == GOP_orx && d == l && (w >> 11 & 31) == d)
			go(pc + 4, a, o);
		if (l < 32 && ((g == GOP_addi && a == l && a) || (g == GOP_ori && d == l)) && !(w & 0xFFFF))
			go(pc + 4, g == GOP_ori ? a : d, o);
		gone |= l == L_LR && g == GOP_mtspr && spr_num(w) == 8;
		if ((gpr_def(w) & 2) && !(o == OFF_ANY && !(g == GOP_lwz && a == 1 && !i)))
			o = (g == GOP_stwu || g == GOP_addi) && a == 1 ? o + i : g == GOP_lwz && a == 1 && !i ? 0
			                                                                                      : OFF_ANY;
		const bool end = pc == k->pc + 4 * k->ng - 4;
		if (end && k->site != AOT_NONE)
		{
			const aot_site& s = p.site[k->site];
			const bool tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
			for (u32 t = 0; t < s.nt && !r && s.all; t++)
			{
				if (l < 32 && l != 1 && reads_it(p, p.fn[p.tgt[s.t0 + t]], l))
					r = pc;
				//(it goes on in another one : that one's caller is who called this one)
				if (tail && l == L_LR && !r)
					r = given_by(p, p.tgt[s.t0 + t], done);
			}
			if (!s.all && l > 2 && l < 11)
				r = pc;
			if (s.cond && k->fall != AOT_NONE)
				go(p.blk[f.b0 + k->fall].pc, l, o);
			if (tail)
				continue;
			gone |= l < 14 || l == L_LR;
		}
		if (gone)
			continue;
		if (!end)
		{
			go(pc + 4, l, o);
			continue;
		}
		const auto to = [&](u32 b) {
			if (b != AOT_NONE)
				go(p.blk[f.b0 + b].pc, l, o);
		};
		to(k->taken);
		to(k->fall);
		for (u32 j = 0; k->jt != AOT_NONE && j < p.jt[k->jt].nt; j++)
			to(p.tgt[p.jt[k->jt].t0 + j]);
	}
	av_free(pcs);
	av_free(where);
	av_free(r1);
	return r;
}
//code at pc that takes a frame down it hasn't put up , and goes back (r1 from r1 : one that loads it from elsewhere , longjmp , goes to
//whoever saved that)
static bool half(const aot_prog& p, u32 pc)
{
	bool up = false, lr = false;
	u32 st = 2;
	for (u32 n = 0; n < 128 && aot_text(p, pc); n++, pc += 4)
	{
		const u32 w = g_fetch32(pc), g = decode(w);
		if (g >= GOP_INVALID || g == GOP_rfi || g == GOP_stwu || g == GOP_stwux || (g == GOP_mfspr && spr_num(w) == 8))
			return false;
		const u32 from = g == GOP_orx ? w >> 21 & 31 : w >> 16 & 31;
		const bool of = (g == GOP_addi || g == GOP_orx || g == GOP_lwz) && from && (st >> from & 1);
		up |= (gpr_def(w) & 2) && of && !(g == GOP_addi && (w & 0x8000));
		st = (st & ~gpr_def(w)) | (of && (g != GOP_lwz || !(w & 0xFFFF)) ? gpr_def(w) : 0);
		lr |= g == GOP_mtspr && spr_num(w) == 8;
		if (g == GOP_bx && !(w & 1))
			pc += (u32)((s32)(w << 6) >> 6 & ~3) - 4;
		if (g == GOP_bclrx && (w >> 21 & 20) == 20)
			return up && lr;
	}
	return false;
}
//fn makes the address of such
static u32 half_of(const aot_prog& p, u32 fn)
{
	const aot_fn& f = p.fn[fn];
	for (u32 b = 0; b < f.nb; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		for (u32 j = 1; j < k.ng; j++)
		{
			const u32 w = g_fetch32(k.pc + 4 * j), g = decode(w), a = g == GOP_ori ? w >> 21 & 31 : w >> 16 & 31;
			for (u32 i = j; (g == GOP_addi || g == GOP_ori) && a && i-- > 0;)
				if (const u32 v = g_fetch32(k.pc + 4 * i); gpr_def(v) >> a & 1)
				{
					const u32 t = (v << 16) + (g == GOP_ori ? w & 0xFFFF : (u32)(s32)(s16)w);
					if (decode(v) == GOP_addis && !(v >> 16 & 31) && aot_text(p, t) && !block(p, f, t) && half(p, t))
						return k.pc + 4 * j;
					break;
				}
		}
	}
	return 0;
}
//fn has no frame of its own yet and keeps where its caller goes back to
static bool one_up(const aot_prog& p, u32 fn)
{
	const aot_fn& f = p.fn[fn];
	u32 bc = 0, up = 0;
	for (u32 j = 0; f.nb && j < p.blk[f.b0].ng; j++)
	{
		const u32 w = g_fetch32(p.blk[f.b0].pc + 4 * j), g = decode(w), d = w >> 21 & 31, a = w >> 16 & 31;
		if (g >= GOP_INVALID || (gpr_def(w) & 2))
			return false;
		if (g == GOP_stw && (up >> d & 1) && a != 1)
			return true;
		const u32 b1 = g == GOP_lwz && a == 1 && !(w & 0xFFFF) ? 1u << d : 0, u1 = g == GOP_lwz && (bc >> a & 1) && (w & 0xFFFF) == 4 ? 1u << d : 0;
		bc = (bc & ~gpr_def(w)) | b1;
		up = (up & ~gpr_def(w)) | u1;
	}
	return false;
}
//the insn by which fn , that never returns , has its caller go on all the same , 0 : none
u32 aot_again_by(const aot_prog& p, u32 fn)
{
	std::set<u32> done;
	u32 r = given_by(p, fn, done);
	r = r ? r : half_of(p, fn);
	const aot_fn& f = p.fn[fn];
	for (u32 k = 0; k < f.ns && !r; k++)
		for (u32 t = 0; t < p.site[f.s0 + k].nt; t++)
			r = one_up(p, p.tgt[p.site[f.s0 + k].t0 + t]) ? p.site[f.s0 + k].pc : r;
	return r;
}
//r1 goes out of the stack , in fn or in who it calls
static bool sp_out(const aot_prog& p, u32 fn, std::set<u32>& done)
{
	if (!done.insert(fn).second)
		return false;
	const aot_fn& f = p.fn[fn];
	for (u32 b = 0; b < f.nb; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 pc = p.blk[f.b0 + b].pc + 4 * j, w = g_fetch32(pc), g = decode(w), d = w >> 21 & 31, a = w >> 16 & 31;
			if (((g == GOP_stw && d == 1) || (g == GOP_stmw && d < 2)) && a != 1 && !in_stack(p, f, p.blk[f.b0 + b], pc, a))
				return true;
		}
	for (u32 k = 0; k < f.ns; k++)
		for (u32 t = 0; t < p.site[f.s0 + k].nt; t++)
			if (sp_out(p, p.tgt[p.site[f.s0 + k].t0 + t], done))
				return true;
	return false;
}
//.. fn , that has returned , once more : r1 goes there too
u32 aot_twice_by(const aot_prog& p, u32 fn)
{
	std::set<u32> a, b;
	const u32 r = given_by(p, fn, a);
	return r && sp_out(p, fn, b) ? r : 0;
}
