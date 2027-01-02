//does the checker of finished code (gc/aot/aot_a32_valid.h) see what is wrong : code , records , rows and images it has found right are
//broken , one thing at a time , and it has to say no . NGC_AV_N : programs of each kind , _BASE , NGC_AV_ALL=1 : every place there is ,
//not one of each sort a function , NGC_AV_SAY=1 : each that gets by
#include "unit.h"
#if NGC_AOT
#include "aot_fuzz.h"
#include "jit_fuzz.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gekko/mtag.h"
#include "gc/mem/gmem.h"
#include "gc/jit/passes.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot_a32_chk.h"
#include "gc/aot/aot_a32_valid.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_run.h"
#include <map>
#include <string>
#include <vector>

struct tally
{
	u32 n, by;//done , got by
	std::string eg;
};
static std::map<std::string, tally> T;
static bool all_, say_;
static u32 lot_;
static char err[1200];
static u32 pick(u32 n)
{
	lot_ = lot_ * 1664525u + 1013904223u;
	return n ? (lot_ >> 8) % n : 0;
}
static void done(const char* sort, bool by, const std::string& what)
{
	tally& t = T[sort];
	t.n++;
	t.by += by;
	if (by && (t.eg.empty() || say_))
		t.eg = what;
	if (by && say_)
		printf("  %s : %s\n", sort, what.c_str());
}
static void with_taps(bool on);

//---- the code ----
struct mut
{
	const char* sort;
	u32 at;
	u32 w, at2, w2;//(two words : at2 not 0)
};
static u32 word(const u8* p, u32 at)
{
	u32 w;
	memcpy(&w, p + at, 4);
	return w;
}
//what may be wrong w/ the word at at
static void muts(const nfn& f, const av_code& c, u32 at, std::vector<mut>* o)
{
	const u32 w = word(c.p, at), nop = 0xE320F000;
	ad_insn i;
	if (!ad_decode(w, &i))
		return;
	const auto is = [&](const char* s, u32 x) {
		ad_insn q;
		if (x != w && ad_decode(x, &q))
			o->push_back({ s, at, x, 0, 0 });
	};
	const auto reg = [&](const char* s, u32 lo) {
		u32 r = pick(13);
		r = r == (w >> lo & 15) ? (r + 1) % 13 : r;
		is(s, (w & ~(15u << lo)) | r << lo);
	};
	if (i.cc != 14 && i.op != AI_B && i.op != AI_BL)
	{
		is("a condition the other way round", w ^ 1u << 28);
		is("a condition gone", (w & 0x0FFFFFFF) | 14u << 28);
	}
	switch (i.op)
	{
	case AI_DP:
		if (i.n == 13 && i.d == 13)
		{
			is("sp by 8 more", w ^ 2);
			return;
		}
		if (i.d == A_R10 && i.n == A_R10)
		{
			is("cycles charged , another number", w ^ 1);
			is("a charge gone", nop);
			return;
		}
		if (i.x < 8 || i.x > 11)
			reg("another register written", 12);
		if (i.x != 13 && i.x != 15)
			reg("another first operand", 16);
		if (i.sh != AH_IMM)
			reg("another second operand", 0);
		else
			is("an immediate , a bit of it", w ^ 1);
		if (i.sh < AH_RSR && (w >> 4 & 0xFF))
			is("a shift by one more", w ^ 0x80);
		if (i.x == 13 && i.sh != AH_IMM && !i.imm && i.sh == 0)
			is("a move that is missing", nop);
		if (i.x == 4 || i.x == 2)
			is("a sum for a difference", w ^ (4u ^ 2u) << 21);
		if (i.x == 12)
			is("exclusive or for or", (w & ~(15u << 21)) | 1u << 21);
		if (i.x == 10)
			is("cmn for cmp", (w & ~(15u << 21)) | 11u << 21);
		if (i.x < 8 || i.x > 11)
			is(i.s ? "flags that aren't set" : "flags set in between", w ^ 1u << 20);
		return;
	case AI_MOVW:
	case AI_MOVT:
		is("a constant , a bit of it", w ^ 1u << pick(12));
		reg("another register written", 12);
		is(i.op == AI_MOVT ? "a constant's upper half gone" : "a constant's lower half gone", nop);
		return;
	case AI_BFX:
	case AI_BFI:
		is("a field , one bit further", w ^ 1u << 7);
		is("a field , one bit longer or shorter", w ^ 1u << 16);
		return;
	case AI_EXT:
		is("sign for zero", w ^ 1u << 22);
		return;
	case AI_SAT:
	case AI_CLZ:
	case AI_MUL:
	case AI_MLA:
	case AI_UMULL:
	case AI_SMULL:
		reg("another operand of a product", 0);
		is("signed for unsigned", i.op == AI_UMULL || i.op == AI_SMULL ? w ^ 1u << 22 : w);
		return;
	case AI_LDR:
	case AI_STR: {
		const bool st = i.op == AI_STR;
		if (i.n == 13 && (i.am & AU_WB))
		{
			is("lr that isn't kept over a call", nop);
			return;
		}
		if (i.sh == AH_IMM)
			is(i.n == 13 ? "another slot of the frame" : i.n == 11 ? "another word of the context"
			                                                       : "another address",
			   w ^ (i.x == 4 || i.x == 1 ? 1u << 2 : 4u));
		is(st ? "another register stored" : "another register loaded", (w & ~(15u << 12)) | ((i.d + (i.x == 8 ? 2u : 1u)) % 12) << 12);
		is(st ? "a store gone" : "a load gone", nop);
		if (i.x == 4 && i.sh == AH_IMM && i.imm < 4096)
			is("a byte for a word", w ^ 1u << 22);
		if (i.n == 11 && i.sh != AH_IMM)
			is("up for down", w ^ 1u << 23);
		return;
	}
	case AI_PLD:
		is("another line asked for", w ^ 1u << 5);
		is("a pld gone", nop);
		return;
	case AI_LDM:
	case AI_STM:
		if (i.n == 13)
		{
			for (u32 r = 4; r < 10; r++)
				if (i.regs >> r & 1)
				{
					is(i.op == AI_LDM ? "a saved register not restored" : "a register not saved", (w & ~(1u << r)) | (i.regs & 1 ? 0u : 1u));
					is(i.op == AI_LDM ? "one register less taken off the stack" : "one register less on the stack", w & ~(1u << r));
					break;
				}
			if (i.op == AI_LDM && (i.regs >> A_PC & 1))
				is("a return that isn't one", w ^ (1u << A_PC | 1u << A_LR));
		}
		return;
	case AI_B:
	case AI_BL: {
		const u32 t = w & 0x00FFFFFF;
		is("a branch one insn off", (w & 0xFF000000) | ((t + 1) & 0x00FFFFFF));
		is("a branch one insn short", (w & 0xFF000000) | ((t - 1) & 0x00FFFFFF));
		if (i.cc != 14)
		{
			is("a branch on the opposite", w ^ 1u << 28);
			is("a branch gone", nop);
			is("a branch on another condition", w ^ 2u << 28);
		}
		return;
	}
	case AI_BX:
		is("a return gone", nop);
		reg("a return to another register", 0);
		return;
	case AI_MRS:
	case AI_MSR:
		is("flags not kept over a call", nop);
		return;
	case AI_VMRS:
		is("a float compare's flags not fetched", nop);
		return;
	case AI_VLDR:
	case AI_VSTR:
		is(i.op == AI_VSTR ? "a float stored somewhere else" : "a float loaded from somewhere else", w ^ (i.f64 ? 2u : 1u));
		is(i.op == AI_VSTR ? "a float's store gone" : "a float's load gone", nop);
		is("another float register", w ^ 1u << 12);
		return;
	case AI_VLDM:
	case AI_VSTM:
		is("a float register less saved or restored", w - 2);
		return;
	case AI_V3:
		is("another float operation", w ^ 1u << 6);
		is("another float operand", w ^ 1u);
		is("another float operand (the first)", w ^ 1u << 16);
		return;
	case AI_V2:
		is("another float operand", w ^ 1u);
		is(i.x == AW_MOV ? "a float's move that is missing" : "abs or neg missing", nop);
		return;
	case AI_VCMP:
		is("another float compared", w ^ 1u << 12);
		return;
	case AI_VCVTF:
	case AI_VCVTI:
	case AI_VCVTR:
	case AI_VCVTX:
		is("a conversion of another float", w ^ (i.op == AI_VCVTX ? 1u << 5 : 1u));
		is("a conversion gone", nop);
		return;
	case AI_VCORE1:
	case AI_VCORE2:
		is("a float from or to another register", (w & ~(15u << 12)) | ((w >> 12 & 15) + 1) % 12 << 12);
		return;
	case AI_N3:
	case AI_NX:
	case AI_N2:
	case AI_NDUP:
	case AI_NEXT:
	case AI_NSLI:
	case AI_NSRI:
	case AI_NCVT:
		is("another lane or pair", w ^ 1u);
		is("a pair's operation gone", nop);
		return;
	case AI_NIMM:
		is("another constant in a pair", w ^ 1u);
		return;
	case AI_NLD:
	case AI_NST:
	case AI_NST1:
	case AI_NLD1:
	case AI_NLDD:
		is("a pair to or from elsewhere", w ^ 1u << 12);
		is("a pair's access gone", nop);
		return;
	}
}
static void swaps(const av_code& c, u32 at, std::vector<mut>* o)
{
	//neighbours that both store , or of which one makes what the other takes
	const u32 a = word(c.p, at), b = word(c.p, at + 4);
	ad_insn i, j;
	if (a == b || !ad_decode(a, &i) || !ad_decode(b, &j))
		return;
	const auto st = [](const ad_insn& x) { return (x.op == AI_STR || x.op == AI_VSTR) && x.n != 13 && x.n != 11; };
	if (st(i) && st(j))
		o->push_back({ "two stores the other way round", at, b, at + 4, a });
	if (i.op == AI_DP && (i.x < 8 || i.x > 11) && j.op == AI_DP && ((j.n == i.d && j.x != 13 && j.x != 15) || (j.sh != AH_IMM && j.m == i.d)))
		o->push_back({ "a value taken before it is made", at, b, at + 4, a });
}
static std::string told(const nfn& f, const av_code& c, u32 at, const std::string& t)
{
	u32 row = f.nn, b = 0;
	for (u32 k = 0; k < f.nb; k++)
		for (u32 i = blk_beg(f, k); i < blk_lim(f, k); i++)
			if (const u32 e = c.rend[f.seq[i]]; f.rpoi[k] != NIR_NOBLK && e > at && (row == f.nn || e < c.rend[row]) && c.boff[k] <= at)
				row = f.seq[i], b = k;
	char s[128];
	snprintf(s, sizeof(s), "+%X b%u %%%u %s : ", at - c.at, b, row, row < f.nn ? op_name(f.n[row].op) : "cold");
	return s + t;
}
static std::string text(u32 w, u32 at)
{
	ad_insn i;
	char t[160] = "?";
	if (ad_decode(w, &i))
		ad_text(i, at, t, sizeof(t));
	return t;
}
template<typename F>
static void once(std::map<std::string, u32>& k, const char* sort, const F& fn)
{
	//(one in a few , so that it isn't always the first)
	u32& n = k[sort];
	if (!all_ && (n >= 1 || pick(4)))
		return;
	n++;
	fn();
}
//what got by has to do the same then : on ARM the programs run w/ it
struct lefts
{
	u32 nth;//function of the program
	u32 was, was2;//what is there in the code
	mut m;
	std::string t;
};
static std::vector<lefts> left;
static u32 nth;
#if NGC_JIT_A32
static const lefts* put_;
static bool there_;
static void put_in(const nfn&, const av_code& c)
{
	if (nth++ != put_->nth)
		return;
	u8* const p = const_cast<u8*>(c.p);
	there_ = put_->m.at >= c.at && put_->m.at < c.at + c.len && word(p, put_->m.at) == put_->was && (!put_->m.at2 || word(p, put_->m.at2) == put_->was2);
	memcpy(p + put_->m.at, &put_->m.w, 4);
	if (put_->m.at2)
		memcpy(p + put_->m.at2, &put_->m.w2, 4);
}
#endif
static void on_code(const nfn& f, const av_code& c)
{
	with_taps(false);
	std::vector<u8> p(c.p + c.at, c.p + c.at + c.len);
	av_code x = c;
	x.p = p.data() - c.at;
	const av_stat keep = av_st;
	std::map<std::string, u32> k;
	std::vector<mut> m;
	const auto fits = [&](const av_code& y) { return av_check(f, y, err, sizeof(err)); };
	const u32 n = c.len / 4, from = all_ ? 0 : pick(n);
	for (u32 q = 0; q < n; q++)
	{
		const u32 at = c.at + 4 * ((from + q) % n);
		m.clear();
		muts(f, c, at, &m);
		if (at + 8 <= c.at + c.len)
			swaps(c, at, &m);
		bool rel = false;
		for (u32 r = 0; r < c.nr; r++)
			rel |= c.rel[r].at == at || (c.rel[r].kind == ANR_TABLE && c.rel[r].at + 4 == at);
		for (const mut& y : m)
			once(k, y.sort, [&]() {
				//(where a branch to somebody else goes is the image's)
				if (rel && (strstr(y.sort, "one insn") || strstr(y.sort, "a constant")))
					return;
				const u32 a = word(p.data(), y.at - c.at), b = y.at2 ? word(p.data(), y.at2 - c.at) : 0;
				memcpy(&p[y.at - c.at], &y.w, 4);
				if (y.at2)
					memcpy(&p[y.at2 - c.at], &y.w2, 4);
				const bool by = fits(x);
				const std::string t = told(f, c, y.at, text(a, y.at) + " -> " + text(y.w, y.at));
				done(y.sort, by, t);
				if (by)
					left.push_back({ nth, a, b, y, y.sort + (" : " + t) });
				memcpy(&p[y.at - c.at], &a, 4);
				if (y.at2)
					memcpy(&p[y.at2 - c.at], &b, 4);
			});
	}
	//what C knows of its calls
	std::vector<an_site> s(c.site, c.site + c.ns);
	x.site = s.data();
	for (u32 q = 0; q < c.ns; q++)
	{
		const an_site was = s[q];
		const auto rec = [&](const char* sort) {
			once(k, sort, [&]() { done(sort, fits(x), told(f, c, was.at - 4, "record " + std::to_string(q) + " kind " + std::to_string(was.kind))); });
			s[q] = was;
		};
		s[q].rem++;
		rec("a record : a cycle more");
		s[q].at += 4;
		rec("a record : of another place");
		if (was.kind != ANS_NPC && was.kind != ANS_IND)
		{
			s[q].gpc += 4;
			rec("a record : another guest address");
		}
		s[q].fr ^= 1;
		rec("a record : the frame is there , or not");
		s[q].fr ^= 2;
		rec("a record : lr is on the stack , or not");
		if (was.kind == ANS_TIME)
		{
			s[q].n++;
			rec("a record : what the head charged");
		}
		if (was.kind == ANS_IND)
		{
			s[q].ha ^= 1;
			rec("a record : another register for C");
		}
		s[q].kind = was.kind == ANS_EXIT ? (u8)ANS_NPC : (u8)ANS_EXIT;
		rec("a record : of another kind");
		if (was.sm == AOT_NONE)
			continue;
		//its map
		const u64* const e = c.sm + was.sm;
		std::vector<u64> l(e, e + 1 + e[0]);
		x.sm = l.data();
		s[q].sm = 0;
		//(the others' aren't in there)
		std::vector<an_site> s1(s);
		std::vector<u64> all(1);
		for (u32 j = 0; j < c.ns; j++)
			if (c.site[j].sm != AOT_NONE)
			{
				s1[j].sm = (u32)all.size();
				all.insert(all.end(), c.sm + c.site[j].sm, c.sm + c.site[j].sm + 1 + c.sm[c.site[j].sm]);
			}
		x.sm = all.data();
		x.site = s1.data();
		u64* const g = &all[s1[q].sm];
		for (u32 j = 1; j <= g[0]; j += sm_words(sm_kind(g[j])))
		{
			const u64 v = g[j];
			const auto ent = [&](const char* sort, u64 to) {
				g[j] = to;
				once(k, sort, [&]() { done(sort, fits(x), told(f, c, was.at - 4, "record " + std::to_string(q) + " entry " + std::to_string(j))); });
				g[j] = v;
			};
			ent("a map : another slot", v ^ 1ull << 32);
			if (sm_kind(v) == SMK_REG || sm_kind(v) == SMK_SPILL)
				ent("a map : another place", v ^ 1);
			if (sm_kind(v) == SMK_REG)
				ent("a map : a word for a value", v ^ (u64)(SMK_REG ^ SMK_WORD) << 16);
			if (sm_words(sm_kind(v)) == 2 && sm_kind(v) != SMK_CMP)
			{
				const u64 h = g[j + 1];
				g[j + 1]++;
				once(k, "a map : another constant", [&]() { done("a map : another constant", fits(x), told(f, c, was.at - 4, "record " + std::to_string(q) + " entry " + std::to_string(j))); });
				g[j + 1] = h;
			}
		}
		if (g[0])
		{
			//(one less , as a list w/ what isn't in the frame)
			const u64 v = g[1];
			g[1] = (v & 0xFFFFFFFFull) | (u64)(S_XERBC) << 32;
			if (v != g[1])
				once(k, "a map : a slot missing", [&]() { done("a map : a slot missing", fits(x), told(f, c, was.at - 4, "record " + std::to_string(q))); });
			g[1] = v;
		}
		x.sm = c.sm;
		x.site = s.data();
		s[q] = was;
	}
	x.site = c.site;
	x.sm = c.sm;
	//ways in , tables , what an_link is told
	std::vector<av_code::entry> t(c.ent, c.ent + c.ne);
	x.ent = t.data();
	for (u32 q = 0; q < c.ne; q++)
	{
		t[q].at += 4;
		once(k, "a way in , one insn off", [&]() { done("a way in , one insn off", fits(x), told(f, c, c.ent[q].at, "")); });
		t[q].at -= 4;
	}
	x.ent = c.ent;
	std::vector<an_rel> r(c.rel, c.rel + c.nr);
	x.rel = r.data();
	//C's functions by their numbers , the accesses that may fault
	for (u32 q = 0; q < c.nrelo; q++)
	{
		const u32 at = c.relo[q].at, w = word(p.data(), at - c.at);
		std::vector<an_reloc> l(c.relo, c.relo + c.nrelo);
		x.relo = l.data();
		//(the word too : who puts them in goes by the record , it has to be the same)
		l[q].v = (l[q].v + 1) % ACF_COUNT;
		once(k, "a call of C : its word says another", [&]() { done("a call of C : its word says another", fits(x), told(f, c, at, an_cfns[l[q].v].name)); });
		const u32 y = ANB_CALL | l[q].v;
		memcpy(&p[at - c.at], &y, 4);
		once(k, "a call of C : another function", [&]() { done("a call of C : another function", fits(x), told(f, c, at, an_cfns[l[q].v].name)); });
		memcpy(&p[at - c.at], &w, 4);
	}
	x.relo = c.relo;
	std::vector<an_flt> fl(c.flt, c.flt + c.nflt);
	x.flt = fl.data();
	for (u32 q = 0; q < c.nflt; q++)
	{
		const an_flt was = fl[q];
		const auto rec = [&](const char* sort) {
			once(k, sort, [&]() { done(sort, fits(x), told(f, c, was.at, "access " + std::to_string(q))); });
			fl[q] = was;
		};
		fl[q].at += 4;
		rec("an access : its record is another insn's");
		fl[q].gpc += 4;
		rec("an access : another guest address");
		fl[q].rem++;
		rec("an access : a cycle more");
		fl[q].pos ^= 1;
		rec("an access : the pipe is somewhere else");
		fl[q].go += 4;
		rec("an access : more in the pipe");
		fl[q].ord[1] ^= 1;
		rec("an access : a copy's words in another order");
	}
	x.flt = c.flt;
	for (u32 q = 0; q < c.nr; q++)
	{
		const an_rel was = r[q];
		const char* const sort = was.kind == ANR_BODY ? "another function called" : was.kind == ANR_STUB  ? "another stub called"
		                                                                            : was.kind == ANR_ENT ? "a side block goes on at another place"
		                                                                                                  : "another table";
		was.kind == ANR_BODY || was.kind == ANR_ENT ? r[q].to += 4 : was.kind == ANR_STUB ? r[q].to ^= 1
		                                                                                  : r[q].var ^= 1;
		once(k, sort, [&]() { done(sort, fits(x), told(f, c, was.at, "")); });
		r[q] = was;
		if (was.kind == ANR_BODY)
		{
			r[q].var ^= 1;
			once(k, "another variant called", [&]() { done("another variant called", fits(x), told(f, c, was.at, "")); });
			r[q] = was;
		}
		if (was.kind == ANR_TABLE && c.tab[was.to].n)
		{
			const an_tab& b = c.tab[was.to];
			std::vector<u32> tw(c.tw, c.tw + b.w0 + b.n);
			x.tw = tw.data();
			u32& w = tw[b.w0 + pick(b.n)];
			w += 4;
			once(k, "a table's word", [&]() { done("a table's word", fits(x), told(f, c, was.at, "")); });
			x.tw = c.tw;
		}
	}
	nth++;
	av_st = keep;
	with_taps(true);
}

//---- the rows ----
static void on_rows(const nfn& was, const nfn& f0)
{
	with_taps(false);
	nfn& f = const_cast<nfn&>(f0);
	std::map<std::string, u32> k;
	const auto look = [&](const char* sort, u32 id) {
		once(k, sort, [&]() { done(sort, av_rows(was, f, err, sizeof(err)), "%" + std::to_string(id) + " " + op_name(f.n[id].op)); });
	};
	const u32 from = all_ ? 0 : pick(f.nseq);
	for (u32 q = 0; q < f.nseq; q++)
	{
		const u32 i = (from + q) % f.nseq, id = f.seq[i];
		u32 b = 0;
		while (b < f.nb && !(i >= blk_beg(f, b) && i < blk_lim(f, b)))
			b++;
		if (b == f.nb || f.rpoi[b] == NIR_NOBLK)
			continue;
		irn& n = f.n[id];
		const irn n0 = n;
		if (i + 2 < blk_lim(f, b) && f.n[f.seq[i + 1]].op != OP_h_phi)
		{
			std::swap(f.seq[i], f.seq[i + 1]);
			look("rows : two the other way round", id);
			std::swap(f.seq[i], f.seq[i + 1]);
			f.seq[i] = f.seq[i + 1];
			look("rows : one twice , one gone", id);
			f.seq[i] = (u16)id;
		}
		if (id >= was.nn)
			continue;
		if (f.hreg[id][0] != HR_NONE)
		{
			f.hreg[id][0] ^= 1;
			look("rows : another register", id);
			f.hreg[id][0] ^= 1;
		}
		for (u32 a = 0; a < kOps[n.op].na; a++)
			if (okind(n.a[a]) == K_VAL && val_id(n.a[a]) > 1)
			{
				n.a[a] = mk_val(val_id(n.a[a]) - 1, 0);
				look("rows : another operand", id);
				n = n0;
			}
			else if (okind(n.a[a]) == K_IMM && n.op != OP_a32_gblk && n.op != OP_a32_gchg)
			{
				n.a[a] = mk_imm(imm_val(n.a[a]) ^ 1);
				look("rows : another immediate", id);
				n = n0;
			}
		if (n.op != OP_a32_fret)
		{
			f.aux[id] ^= 1;
			look("rows : another aux", id);
			f.aux[id] ^= 1;
		}
		if (n.op == OP_a32_gblk && f.smap[id] != NIR_NOSMAP)
		{
			const auto m = f.smap[id];
			f.smap[id] = NIR_NOSMAP;
			look("rows : a map gone", id);
			f.smap[id] = m;
		}
		if (n.op == OP_a32_gblk)
		{
			n.op = OP_a32_gchg;
			//(where it need not look that is the same)
			if (f.b[b].npred > 1)
				look("rows : a loop that never looks at the time", id);
			n = n0;
		}
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		irn& n = f.n[id];
		if (n.op == OP_a32_tail || n.op == OP_a32_taili)
		{
			ir_eff& e = f.eff[opay(n.a[n.op == OP_a32_taili]) & 0xFFFF];
			const ir_eff e0 = e;
			ss_has(e.in, S_GPR + 3) ? ss_del(e.in, S_GPR + 3) : ss_add(e.in, S_GPR + 3);
			look("rows : a tail call that needs something else", id);
			e = e0;
		}
		if (n.op == OP_a32_sw)
		{
			const opnd a = n.a[1];
			n.a[1] = n.a[2];
			look("rows : a table's case to another block", id);
			n.a[1] = a;
		}
	}
	with_taps(true);
}

//---- the image ----
static void on_image(const an_mod& m)
{
	with_taps(false);
	std::vector<u8> p(m.c.p, m.c.p + m.c.len);
	std::map<std::string, u32> k;
	const auto look = [&](const char* sort, u32 at) {
		once(k, sort, [&]() { char t[32]; snprintf(t, sizeof(t), "+%X", at); done(sort, av_image(m, p.data(), 0, err, sizeof(err)), t + (" " + text(word(m.c.p, at), at)) + " -> " + text(word(p.data(), at), at)); });
	};
	const auto put = [&](u32 at, u32 w) { memcpy(&p[at], &w, 4); };
	for (u32 i = 0; i < m.rel.n; i++)
	{
		const u32 at = m.rel[i].at, w = word(p.data(), at);
		put(at, m.rel[i].kind == ANR_TABLE ? w ^ 4 : (w & 0xFF000000) | ((w + 1) & 0x00FFFFFF));
		look(m.rel[i].kind == ANR_TABLE ? "image : a table's address" : m.rel[i].kind == ANR_STUB  ? "image : a stub , one insn off"
		                                                                : m.rel[i].kind == ANR_ENT ? "image : a way in from a side block , one insn off"
		                                                                                           : "image : a function , one insn off",
		     at);
		put(at, w);
		//(a function's own : what is in front of it)
		ad_insn q;
		const an_ent* const e = m.rel[i].kind == ANR_ENT ? an_entry(m, m.rel[i].to) : 0;
		if (e && (e->fl & AFE_STD) && ad_decode(w, &q))
			for (u32 a = at + q.imm, k = 0; k < 4; k++, a += 4)
			{
				const u32 v = word(p.data(), a);
				put(a, 0xE320F000);
				look("image : from a side block to a function , an insn gone", a);
				put(a, v);
			}
	}
	//(the ways in : their code , their recipes , that there is one)
	nfn none;
	std::vector<mut> o;
	av_code c;
	memset((void*)&c, 0, sizeof(c));
	c.p = m.c.p;
	an_mod& mm = const_cast<an_mod&>(m);
	for (u32 i = 0; i < m.res.n; i++)
	{
		const an_res r = m.res[i];
		const an_ent* const e = r.out ? 0 : an_entry(m, r.gpc);
		if (!e || (e->fl & AFE_STD))
			continue;
		ad_insn q = {};
		for (u32 at = e->at; q.op != AI_B || q.cc != 14; at += 4)
		{
			const u32 w = word(p.data(), at);
			ad_decode(w, &q);
			o.clear();
			muts(none, c, at, &o);
			for (const mut& y : o)
			{
				put(at, y.w);
				look((std::string("a way in : ") + y.sort).c_str(), at);
				put(at, w);
			}
		}
		mm.res[i].clk++;
		look("a way in : its recipe has another clock", e->at);
		mm.res[i] = r;
		for (u32 k = r.o0; k < r.o0 + r.no; k++)
		{
			mm.to[k].n ^= 1;
			look("a way in : its recipe has another place", e->at);
			mm.to[k].n ^= 1;
		}
		for (u32 k = r.x0; k < r.x0 + r.nx; k++)
			if (const u8 op = m.x[k].op; op == ANX_MEM || op == ANX_ADD || op == ANX_K || op == ANX_GP)
			{
				mm.x[k].k += 4;
				look("a way in : its recipe has another constant", e->at);
				mm.x[k].k -= 4;
			}
		if (r.nt)
		{
			mm.res[i].nt--;
			look("a way in : a test nobody asked for", e->at);
			mm.res[i] = r;
		}
	}
	//(who goes on without the dispatcher . its first insn is where a return has r12 already : it does nothing then)
	for (u32 at = m.back + 4; at < m.goj + 12; at += 4)
	{
		const u32 w = word(p.data(), at);
		o.clear();
		muts(none, c, at, &o);
		for (const mut& y : o)
		{
			put(at, y.w);
			look((std::string("the way on : ") + y.sort).c_str(), at);
			put(at, w);
		}
		put(at, 0xE320F000);
		look("the way on : an insn gone", at);
		put(at, w);
	}
	for (u32 i = 0; i < m.site.n && m.part.n; i++)
		if (const an_ent* const e = m.site[i].kind == ANS_EXIT || m.site[i].kind == ANS_TIME ? an_entry(m, m.site[i].gpc) : 0)
		{
			const u32 k = (u32)(e - m.ent.p);
			const std::vector<an_ent> l(m.ent.p, m.ent.p + m.ent.n);
			mm.ent.n--;
			std::copy(l.begin() + k + 1, l.end(), mm.ent.p + k);
			look("image : a place w/o a way in", m.site[i].at - 4);
			mm.ent.n++;
			std::copy(l.begin(), l.end(), mm.ent.p);
			mm.ent[k].at += 4;
			look("image : an entry , one insn off", m.site[i].at - 4);
			mm.ent[k].at -= 4;
		}
	//(the thunks , the table for pointers and what is behind it)
	for (u32 i = 0; i < m.fn.n; i++)
	{
		const an_fn& x = m.fn[i];
		if (x.fr.side)
			continue;
		if (x.pc == AOT_NONE)
			for (u32 at = x.at; at < x.at + x.len; at += 4)
			{
				const u32 w = word(p.data(), at);
				ad_insn q;
				put(at, 0xE320F000);
				look("image : an insn of a thunk gone", at);
				if (ad_decode(w, &q) && (q.op == AI_LDR || q.op == AI_STR) && q.n == 11)
				{
					put(at, w ^ 4);
					look("image : a thunk's argument , another slot", at);
					put(at, w ^ 1u << 12);
					look("image : a thunk's argument , another register", at);
				}
				put(at, w);
			}
	}
	once(k, "image : not where it was linked for", [&]() {
		bool tab = false;
		for (u32 i = 0; i < m.rel.n; i++)
			tab |= m.rel[i].kind == ANR_TABLE;
		if (tab)
			done("image : not where it was linked for", av_image(m, p.data(), 0x1000, err, sizeof(err)), "");
	});
	with_taps(true);
}

//---- a way in ---- by hand : r1's test , the return address , the frame , words , a sum , a shift , a word off the guest's stack , a double , a
//spill slot
static void way_want(void*, xstate& s, xway& w)
{
	const auto ctx = [&](u32 slot) { return xs_load(s, xadd(X_base, xk((u32)a32_cofs(slot_inf(slot).ofs))), 4); };
	const auto put = [&](u32 l, u32 v) { av_add(w.at) = l, av_add(w.v) = v; };
	const u32 r1 = ctx(S_GPR + 1), at = xeor(r1, xk(0x80000000)), sp0 = XL_STK + XL_SP0;
	const u32 k = xk(RAM_SIZE), n = xnot(k), lo = xadd(at, xk(8)), hi = xadd(at, xk(0x24));
	av_add(w.no) = xcy(lo, n, xk(1));
	av_add(w.no) = xcy(hi, n, xk(1));
	const auto guest = [&](u32 o) { return xs_load(s, xadd(xsub(X_base, xand(r1, xk(0x7FFFFFFF))), xk(0 - o)), 4); };
	put(sp0 + 8, guest(0x24));
	for (u32 r = 4; r < 8; r++)
		put(sp0 + r, xs_get(s, r));
	put(sp0 + 2, xs_get(s, XL_S + 18));
	put(sp0 + 3, xs_get(s, XL_S + 19));
	put(4, ctx(S_GPR + 31));
	put(5, xadd(ctx(S_GPR + 30), xk(24)));
	put(6, guest(8));
	put(7, xsh(AH_LSL, ctx(S_GPR + 3), xand(ctx(S_GPR + 4), xk(63))));
	put(sp0, ctx(S_GPR + 5));
	put(XL_S + 18, xs_load(s, xadd(X_base, xk((u32)a32_cofs(slot_inf(S_PS0 + 1).ofs))), 4));
	put(XL_S + 19, xs_load(s, xadd(X_base, xk((u32)a32_cofs(slot_inf(S_PS0 + 1).ofs) + 4)), 4));
}
static bool t_way()
{
	static u8 mem[512];
	cbuf b;
	cb_init(b, mem, sizeof(mem), 0);
	const auto ctx = [](u32 slot) { return a32_cofs(slot_inf(slot).ofs); };
	const u32 out = 0x1000, to = 0x2000;
	a_ldr(b, 0, A32_BASE, ctx(S_GPR + 1));
	a_eor(b, 0, 0, a_imm(0x80000000));
	a_add(b, A32_IP, 0, a_imm(8));
	a_cmp(b, A32_IP, a_imm(RAM_SIZE));
	a_b(b, b.at + out, AC_HS);
	a_add(b, A32_IP, 0, a_imm(0x24));
	a_cmp(b, A32_IP, a_imm(RAM_SIZE));
	a_b(b, b.at + out, AC_HS);
	a_ldr(b, 1, A32_BASE, ctx(S_GPR + 1));
	a_bic(b, 1, 1, a_imm(0x80000000));
	a_sub(b, 1, A32_BASE, a_reg(1));
	a_ldr(b, 0, 1, -0x24);
	a_str(b, 0, A_SP, 0);
	a_push(b, 0xF0);
	a_vpush(b, 9, 1);
	a_sub(b, A_SP, A_SP, a_imm(8));
	a_ldr(b, 0, A32_BASE, ctx(S_GPR + 5));
	a_str(b, 0, A_SP, 0);
	a_vldr(b, 9, A32_BASE, ctx(S_PS0 + 1));
	a_ldr(b, 6, 1, -8);
	a_ldr(b, 7, A32_BASE, ctx(S_GPR + 3));
	a_ldr(b, A32_IP, A32_BASE, ctx(S_GPR + 4));
	a_and(b, A32_IP, A32_IP, a_imm(63));
	a_shiftr(b, 7, 7, AS_LSL, A32_IP);
	a_ldr(b, 4, A32_BASE, ctx(S_GPR + 31));
	a_ldr(b, 5, A32_BASE, ctx(S_GPR + 30));
	a_add(b, 5, 5, a_imm(24));
	a_b(b, b.at + to);
	nfn f;
	av_code c;
	memset(&c, 0, sizeof(c));
	c.p = mem;
	c.len = b.len;
	const auto fits = [&]() { return av_way(c, out, to, 32, 0x3000, way_want, 0, err, sizeof(err)); };
	if (!fits())
	{
		printf("  aot_a32_valid : the way in : %s\n", err);
		return false;
	}
	std::vector<mut> m;
	for (u32 at = 0; at < c.len; at += 4)
	{
		m.clear();
		muts(f, c, at, &m);
		for (const mut& y : m)
		{
			const u32 w = word(mem, at);
			memcpy(mem + at, &y.w, 4);
			done("a way in", fits(), std::string(y.sort) + " : " + text(w, at) + " -> " + text(y.w, at));
			memcpy(mem + at, &w, 4);
		}
	}
	return true;
}
//more spill slots than a map's register byte has names for : C's map says the number itself
static u32 far_;
static void far_slot(const nfn& f, const av_code&)
{
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 m = f.smap[f.seq[i]]; m != NIR_NOSMAP)
			for (u32 k = 0; k < f.pool[m]; k += sm_words(sm_kind(f.pool[m + 1 + k])))
				far_ += sm_kind(f.pool[m + 1 + k]) == SMK_SPILL && sm_loc(f.pool[m + 1 + k]) >= SM_NSPILL;
}
static bool t_far()
{
	static u8 mem[1 << 16];
	const auto v = [](u32 k) { return "%" + std::to_string(k); };
	char w[64];
	//r14 .. r31 : powers of r3 . on one way n more values are there besides , in a loop . sync
	const u32 n = 120, p = 500;
	std::string t = "rgn @80004000 mtag=0x0 props=0xA\n", vm;
	for (u32 k = 14; k <= 34; k++)
	{
		static const u32 end[] = { 0x41820008, 0x41820000, 0x7C0004AC };
		const u32 op = k < 32 ? 0x7C0019D6 | k << 21 | (k == 14 ? 3 : k - 1) << 16 : end[k - 32];
		snprintf(w, sizeof(w), "gi %u @%08X %08X +%u\n", k - 14, 0x80004000 + 4 * (k - 14), op, k < 33 ? k - 14 : 0);
		t += w;
	}
	t += "b0 @80004000 succ=b2,b1 g=0+19\n  %600 = gblk aux=0x80004000 gi=0\n  %0:i32 = ld_slot r3\n  %601:i32 = ld_slot r5\n";
	for (u32 k = 14; k < 32; k++)
	{
		t += "  " + v(n + k) + ":i32 = mul " + v(k == 14 ? 0 : n + k - 1) + ", %0 gi=" + std::to_string(k - 14) + "\n";
		vm += (vm.empty() ? "r" : " r") + std::to_string(k) + ":val:" + v(n + k);
	}
	//(the ones around a loop get their slots first)
	t += "  %602:i1 = cmpeq %601, #0\n  %603 = cbr %602, b2, b1 gi=18\nb1 @8000404C succ=b1,b2 g=19+1\n";
	for (u32 k = 1; k <= n; k++)
		t += "  " + v(k) + ":i32 = phi [%0, " + v(300 + k) + "]\n";
	t += "  %604 = gblk aux=0x8000404C gi=19 vm=[" + vm + "]\n";
	for (u32 k = 1; k <= n; k++)
		t += "  " + v(300 + k) + ":i32 = mul " + v(k) + ", " + v(k % n + 1) + "\n";
	t += "  %610 = gp_w32 %301\n  %608:i32 = ld_slot r5\n  %609:i1 = cmpeq %608, #0\n  %605 = cbr %609, b1, b2 gi=19\nb2 @80004050 succ=-,- g=20+1\n  %606 = gblk aux=0x80004050 gi=20 vm=[" + vm + "]\n";
	t += "  " + v(p) + " = interp aux=0x7C0004AC gi=20 vm=[" + vm + "]\n";
	for (u32 k = 14; k < 32; k++)
		t += "  " + v(p + k) + ":i32 = st_slot r" + std::to_string(k) + ", " + v(n + k) + "\n";
	t += "  %607 = ret _, <*>\n";
	nir_arena* const ar = nir_arena_new();
	nfn f;
	nfn_init(f, ar);
	an_mod m;
	an_init(m, mem, sizeof(mem), (u64)(uintptr_t)mem);
	far_ = 0;
	av_tap = { 0, far_slot, 0 };
	const bool ok = nir_parse(f, t.c_str(), err, sizeof(err)) && aot_ir_final(f, err, sizeof(err), 0) && an_add(m, f, 0);
	av_tap = { 0, 0, 0 };
	printf("  aot_a32_valid : %u far spill slots%s\n", far_, ok ? "" : (f.fail ? nir_fail_msg(f) : err));
	an_free(m);
	nir_arena_free(ar);
	return ok && far_;
}
static void with_taps(bool on)
{
	av_tap = on ? av_taps{ on_rows, on_code, on_image } : av_taps{ 0, 0, 0 };
}

static int t_valid()
{
	int fails = 0;
	const gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	jit_board = true;
	rt_fm_on = 1;
	jit_debug.validate = true;
	const char *en = getenv("NGC_AV_N"), *eb = getenv("NGC_AV_BASE"), *ek = getenv("NGC_AV_KIND");
	all_ = getenv("NGC_AV_ALL") != 0;
	say_ = getenv("NGC_AV_SAY") != 0;
	const u32 n = en ? (u32)atoi(en) : 5, from = eb ? (u32)atoi(eb) : 0;
	T.clear();
	lot_ = 1;
	fails += !t_way();
	fails += !t_far();
	af_init();
	af_low(true);
	with_taps(true);
	u32 bad = 0, ran = 0, holes = 0;
	for (u32 k = 0; k < 8; k++)
		for (u32 i = from + 1; i <= from + n && (!ek || k == (u32)atoi(ek)); i++)
		{
			af_prog a;
			gc_ctx()->msr |= 0x2000;
			fz_state();
			gc_ctx()->fpscr = 0;
			mtag_update();
			af_exc(i % 3 != 0);
			af_gen(a, k, i);
			af_sums(a);
			af_own(a, AA_DEFAULT | AA_PS1_SINGLE);
			a.c.nopass = i % 5 ? 0 : a.c.nopass;
			const u32 way = AW_SUMS | AW_LR | AW_FINAL | AW_NATIVE;
			left.clear();
			nth = 0;
#if NGC_JIT_A32
			const gc_context was = *gc_ctx();
#endif
			af_seed(i * 64);
			bad += af_run(a, way, bad < 6) != 0;
#if NGC_JIT_A32
			for (const lefts& l : left)
			{
				put_ = &l;
				nth = 0;
				*gc_ctx() = was;
				there_ = false;
				av_tap = { 0, put_in, 0 };
				af_seed(i * 64);
				ran++;
				const bool other = af_run(a, way, false);
				if (!there_)
					printf("  aot_a32_valid : program %u (%u) is made another way than when it was looked at\n", i, k), holes++;
				else if (other)
					printf("  aot_a32_valid : program %u (%u) isn't the same w/ %s\n", i, k, l.t.c_str()), holes++;
			}
			with_taps(true);
#endif
			af_free(a);
			af_exc(false);
		}
	with_taps(false);
	af_low(false);
	af_term();
	u32 all = 0, by = 0, sorts = 0;
	for (const auto& t : T)
	{
		all += t.second.n;
		by += t.second.by;
		sorts++;
		if (t.second.by)
			printf("  aot_a32_valid : %-50s %u of %u got by : %s\n", t.first.c_str(), t.second.by, t.second.n, t.second.eg.c_str());
	}
	printf("  aot_a32_valid : %u sorts of faults , %u planted , %u got by ; %u programs refused as they are\n", sorts, all, by, bad);
	printf("  aot_a32_valid : %u of them run , %u don't do the same\n", ran, holes);
	fails += bad || holes || sorts < 40;
	jit_fp_fast = fast0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
	return fails;
}
UNIT_TEST(aot_a32_valid, t_valid);
#endif
