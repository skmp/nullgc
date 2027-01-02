//side blocks (docs/dynarec/AOT-FILE.md 5.4) : the guest's blocks from every place the hot code can't be entered at , or not if a test
//fails , up to one where it can . each part is the jit's block of its insns (nothing known , everything in the context at its head and
//its end) , w/ a frame of its own for as long as it runs ; from one to the next , and into the hot code , by a branch . a call , a
//return and a jump by pointer leave : the dispatcher goes on w/ the standard entry
#include "aot_nat.h"
#include "aot_a32_valid.h"
#include <algorithm>
#include "aot_opt.h"
#include "gc/gc_config.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/lift.h"
#include "gc/jit/passes.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"

//---- the guest's code ---- its blocks by address , how many functions have them
struct sblk
{
	u32 pc, end, fn, jt;
};
struct ssav
{
	u32 pc, no, yes;//registers whose save or restore there isn't done , is , by somebody (bit 31 of a function : no register's)
};
static struct
{
	const aot_prog* p;
	u32 what, only;//(the numbers of one function alone) , AOT_NONE
	u32 nblk;//(what code_of saw)
	an_mod* m;
	avec<sblk> blk;
	avec<ssav> sv;
	avec<u32> cut, todo;//where a part ends all the same , pcs to be made
	u32 lo, n;//.. by word
	u32 *at, *res;//(res : 1 + an_mod.res)
} S;
static const sblk* blk_at(u32 pc, u32* n)
{
	const sblk *b = S.blk.p, *e = b + S.blk.n, *x = std::upper_bound(b, e, pc, [](u32 v, const sblk& k) { return v < k.pc; });
	const sblk* r = 0;
	*n = 0;
	//(blocks are short : who has it starts at most GISA_BLK_CAP insns before)
	while (x-- > b && x->pc + 4 * GISA_BLK_CAP > pc)
		if (pc < x->end)
		{
			r = r && r->fn < x->fn ? r : x;
			++*n;
		}
	return r;
}
static bool before(u32 a, u32 b)
{
	return a < b;
}
bool an_shared(u32 pc)
{
	u32 n;
	blk_at(pc, &n);
	return n > 1;
}

//---- the lifter's questions ---- the mode's gqrs , as far as nobody writes them
static bool q_known(void*, u32 s, bool, u64* v)
{
	const u32 q = s - S_GQR;
	if (q >= 8 || !(S.p->gqr_ok >> q & 1))
		return false;
	*v = S.p->gqr[q];
	return true;
}
static bool q_gqr(void*, u32, u32 n, u32* v)
{
	*v = S.p->gqr[n];
	return S.p->gqr_ok >> n & 1;
}
//a save nobody reads isn't in the guest's stack , nor is it to come back . one function does it : it's done
static const ssav* sv_at(u32 pc)
{
	const ssav *e = S.sv.p + S.sv.n, *x = std::lower_bound((const ssav*)S.sv.p, e, pc, [](const ssav& a, u32 v) { return a.pc < v; });
	return x != e && x->pc == pc ? x : 0;
}
static u32 q_skip(void*, u32 pc)
{
	const ssav* x = S.what == AIR_BEFORE ? 0 : sv_at(pc);
	return x ? x->no & ~x->yes : 0;
}
static bool q_eff(void*, u32, u32, u32, ir_eff*)
{
	return false;
}

//---- a part ----
static bool form(nfn& f, u32 pc, u32 end)
{
	nfn_init(f, f.ar);
	f.pc0 = pc;
	f.hd = &kA32;
	f.mtag = S.p->mtag;
	f.props = P_GIR | P_FN;
	nb_begin(f);
	const u16 b = nir_blk(f, pc);
	nb_at(f, b);
	irb& x = f.b[b];
	x.fl = BF_GHEAD;
	x.g0 = 0;
	x.ng = (u16)((end - pc) / 4);
	x.succ[0] = x.succ[1] = NIR_NOBLK;
	for (u32 a = pc; a < end; a += 4)
	{
		u32 w = g_fetch32(a), g = gisa::decode(w);
		if (g != gisa::GOP_lmw && g != gisa::GOP_stmw && q_skip(0, a))
		{
			w = 0x60000000;
			g = gisa::GOP_ori;
		}
		const u16 gi = f.ng++;
		ginsn& y = f.g[gi];
		y.gpc = a;
		y.word = w;
		y.gop = (u16)g;
		y.ofs = (u8)gi;
		nb_add(f, (u16)g, T_NONE, 0, 0, 0, w, gi);
	}
	nb_end(f);
	return !f.oflow;
}
//its rows as a native function's : the head looks at the time w/ a record , the frame is there from the start
static void side_run(nfn& f, const jit_profile&)
{
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		if (!b)
			nb_add(f, OP_a32_prol, T_NONE, 0, 0, 0, 0, NIR_NOGI);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			irn& n = f.n[f.seq[i]];
			if (n.op == OP_h_gblk)
			{
				n.op = OP_a32_gblk;
				n.a[0] = mk_imm((s32)jit_blen(f, f.gidx[f.seq[i]]));
			}
			nb_keep(f, f.seq[i]);
		}
	}
	nb_end(f);
	nir_succ_from_terms(f);
	cfg_build(f);
	static an_lay l;
	f.fr.on = f.fr.side = 1;
	f.fr.g = 1u << A32_BASE | 1u << A_LR;
	an_layout(f, l);
	f.fr.slots = (u16)l.slots;
}
static const jit_pass P_side = { "side", side_run, P_HIR | P_RA, 0, 0 };
static const jit_pass* const pipe[] = { &P_gdead, &P_lift, &P_ctrack, &P_cse, &P_dce, &P_ossa, &P_a32_legal, &P_a32_sel, &P_a32_mem, &P_ra };
static const jit_pass* const behind[] = { &P_a32_peep, &P_side };
static const jit_profile kSide = { "aot_side", AOT_MAXI, NIR_MAXB, false, false, false, false, 2, pipe, (u8)(sizeof(pipe) / sizeof(pipe[0])) };
static const jit_profile kRows = { "aot_side_rows", AOT_MAXI, NIR_MAXB, false, false, false, false, 2, behind, (u8)(sizeof(behind) / sizeof(behind[0])) };

//what a pc is to those who come there
static bool is_std(u32 pc)
{
	const u32 i = aot_fn_at(*S.p, pc);
	if (i == AOT_NONE || (S.only == AOT_NONE ? an_body(*S.m, pc, 0) < 0 : (S.p->fn[i].fl & (AFN_BIG | AFN_BAD)) != 0))
		return false;
	//(one that loads the lr it returns to from its caller's frame : what it was entered w/ isn't it , a side block looks at it)
	return (S.p->fn[i].fl & AFN_LR) || !(S.p->cfg->assume & AA_LR_PAIRED);
}
static u32& at_of(u32 pc)
{
	return S.at[(pc - S.lo) / 4];
}
static bool in_code(u32 pc)
{
	u32 n;
	return pc - S.lo < 4 * S.n && !(pc & 3) && blk_at(pc, &n);
}
static void want(u32 pc)
{
	if (!in_code(pc) || at_of(pc))
		return;
	u32 n;
	if (S.only != AOT_NONE && blk_at(pc, &n)->fn != S.only)
		return;
	at_of(pc) = 1;
	av_add(S.todo) = pc;
}
//where a branch of a part goes to , and where he goes on who is left at a site
bool an_side_go(u32 pc)
{
	if (!in_code(pc))
		return false;
	want(pc);
	return true;
}
static u32 place(const an_site& s)
{
	switch (s.kind)
	{
	case ANS_CALL:
	case ANS_TIME:
	case ANS_BACK:
	case ANS_EXIT:
		return s.gpc;
	case ANS_INTERP:
		return s.gpc + 4;
	}
	return AOT_NONE;
}
static u32 q_reg(void*, u32 pc)
{
	const aot_cacc* const l = aot_line(*S.p, pc);
	return l ? l->reg : 0;
}
static bool part(nir_arena* ar, u32 pc, char* err, u32 errcap)
{
	u32 n;
	const sblk& b = *blk_at(pc, &n);
	u32 end = b.end;
	if (const u32* c = std::upper_bound((const u32*)S.cut.p, (const u32*)S.cut.p + S.cut.n, pc); c != S.cut.p + S.cut.n)
		end = std::min(end, *c);
	static nfn f;
	f.ar = ar;
	const u32 e0 = (u32)snprintf(err, errcap, "entry %08X: side block: ", pc);
	if (!form(f, pc, end))
	{
		snprintf(err + e0, errcap - e0, "over the ir's capacities");
		return false;
	}
	static const lift_env q = { 0, q_eff, false, q_known, q_gqr, q_skip, 0, 0, 0, 0, 0, q_reg };
	lift_fenv = &q;
	//(nobody knows here what a pointer is : by a call , not by a fault . but the stack and the small data)
	aot_hints(f);
	aot_gst_hints(*S.p, f);
	for (u32 i = 0; i < f.ng; i++)
		if (const aot_cacc* l = aot_line(*S.p, f.g[i].gpc); l && l->k == ACK_RAM)
			continue;
		else if (const u32 a = f.g[i].word >> 16 & 31; a != 1 && a != 2 && a != 13)
			hint_bump(f.g[i].gpc, HINT_SLOWMEM);
	const bool il = gc_cfg.gx_inline;
	gc_cfg.gx_inline = false;
	bool ok = pm_run(f, kSide, err + e0, errcap - e0);
	static nir_snap r;
	if (ok && jit_debug.validate)
		nir_save(r, f);
	ok = ok && pm_run(f, kRows, err + e0, errcap - e0);
	if (ok && jit_debug.validate)
	{
		nfn was;
		nir_view(was, r);
		ok = av_rows(was, f, err + e0, errcap - e0);
	}
	ok = ok && aot_lines_valid(f, *S.p, err + e0, errcap - e0);
	hint_clear();
	gc_cfg.gx_inline = il;
	lift_fenv = 0;
	if (!ok)
		return false;
	const u32 s0 = S.m->site.n;
	if (!an_add_side(*S.m, f))
	{
		snprintf(err + e0, errcap - e0, "the encoder: %s", nir_fail_msg(f));
		return false;
	}
	an_part& x = av_add(S.m->part);
	x.pc = pc;
	x.at = S.m->fn[S.m->fn.n - 1].at;
	x.shared = n > 1;
	for (u32 i = s0; i < S.m->site.n; i++)
		if (const u32 g = place(S.m->site[i]); g != AOT_NONE)
		{
			want(g);
			if (!in_code(g))
				av_add(S.m->away) = g;
		}
	//(a call it leaves by comes back there , a table's cases are entered by the dispatcher)
	const u32 w = g_fetch32(end - 4), g = gisa::decode(w);
	if (end == b.end && gisa::ends_block(g, w) && (w & 1))
		want(end);
	for (u32 k = 0; end == b.end && b.jt != AOT_NONE && k < S.p->jt[b.jt].nt; k++)
	{
		const aot_fn& fn = S.p->fn[b.fn];
		want(S.p->blk[fn.b0 + S.p->tgt[S.p->jt[b.jt].t0 + k]].pc);
	}
	return true;
}

//---- all of them ----
static void code_of(const aot_prog& p)
{
	S.blk.n = S.sv.n = 0;
	u32 lo = ~0u, hi = 0;
	for (u32 i = 0; i < aot_nbase(p); i++)
	{
		const aot_fn& f = p.fn[i];
		//(one that is left to the jit has none either)
		for (u32 b = 0; b < f.nb && !(f.fl & (AFN_BIG | AFN_BAD | AFN_LEFT)); b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			av_add(S.blk) = sblk{ k.pc, k.pc + 4 * k.ng, i, k.jt };
			lo = std::min(lo, k.pc);
			hi = std::max(hi, k.pc + 4 * k.ng);
		}
		//(who has it and doesn't leave it out does it)
		for (u32 k = f.fa.v0; k < f.fa.v0 + f.fa.nv; k++)
		{
			const aot_save& x = p.sv[k];
			const u32 r = x.k == ASK_REG && x.r < 32 ? 1u << x.r : 1u;
			av_add(S.sv) = ssav{ x.pc, x.fl & ASV_GONE ? r : 0u, x.fl & ASV_GONE ? 0u : r };
		}
	}
	std::sort(S.blk.p, S.blk.p + S.blk.n, [](const sblk& a, const sblk& b) { return a.pc != b.pc ? a.pc < b.pc : a.fn < b.fn; });
	std::sort(S.sv.p, S.sv.p + S.sv.n, [](const ssav& a, const ssav& b) { return a.pc < b.pc; });
	u32 n = 0;
	for (u32 i = 0; i < S.sv.n; i++)
		if (n && S.sv[n - 1].pc == S.sv[i].pc)
		{
			S.sv[n - 1].no |= S.sv[i].no;
			S.sv[n - 1].yes |= S.sv[i].yes;
		}
		else
			S.sv[n++] = S.sv[i];
	S.sv.n = n;
	S.lo = S.blk.n ? lo : 0;
	S.n = S.blk.n ? (hi - lo) / 4 : 0;
}
bool an_sides(an_mod& m, const aot_prog& p, u32 what, u32 only, char* err, u32 errcap)
{
	const bool same = only != AOT_NONE && S.p == &p && S.nblk == p.blk.n;
	S.p = &p;
	S.m = &m;
	S.only = only;
	S.what = what;
	S.nblk = p.blk.n;
	if (!same)
		code_of(p);
	m.st = {};
	m.part.n = m.place.n = m.away.n = 0;
	S.at = (u32*)calloc(S.n + 1, 4);
	S.res = (u32*)calloc(S.n + 1, 4);
	verify(S.at && S.res);
	S.cut.n = S.todo.n = 0;
	for (u32 i = 0; i < m.fn.n; i++)
		m.fn[i].part = !m.fn[i].var && m.fn[i].pc != AOT_NONE && !is_std(m.fn[i].pc);
	//(a place in two functions , or one of a function that doesn't know where its r1 is , isn't joined)
	for (u32 i = 0; i < m.res.n; i++)
	{
		an_res& r = m.res[i];
		const u32 l = m.c.len, lr = m.relo.n;
		u32 n;
		const sblk* const b = blk_at(r.gpc, &n);
		//(behind a call another function's code may begin : that one has the place)
		r.out = an_nojoin || m.fn[r.fn].nosp || n != 1 || p.fn[b->fn].pc != m.fn[r.fn].pc || !an_way(m, i, 0);
		if (!r.out)
			S.res[(r.gpc - S.lo) / 4] = i + 1;
		m.c.len = l;
		m.relo.n = lr;
		if (!r.opt)
			av_add(S.cut) = r.gpc;
	}
	for (u32 i = 0; i < m.unj.n; i++)
		av_add(S.cut) = m.unj[i].gpc;
	for (u32 i = 0; i < m.site.n; i++)
		if (const u32 g = place(m.site[i]); g != AOT_NONE)
			av_add(S.cut) = g;
	const auto sort = [] {
		std::sort(S.cut.p, S.cut.p + S.cut.n, before);
		S.cut.n = (u32)(std::unique(S.cut.p, S.cut.p + S.cut.n) - S.cut.p);
	};
	sort();
	for (u32 i = 0; i < S.cut.n; i++)
	{
		const u32 pc = S.cut[i];
		want(pc);
		if (!in_code(pc))
		{
			m.st.gone++;
			av_add(m.away) = pc;
			continue;
		}
		if (!at_of(pc))
			continue;
		const u32 k = S.res[(pc - S.lo) / 4];
		m.st.places++;
		av_add(m.place) = pc;
		m.st.std += is_std(pc);
		m.st.joined += k && !is_std(pc);
		m.st.shared += an_shared(pc);
	}
	for (u32 i = 0; i < m.res.n; i++)
		if (m.res[i].opt && !m.res[i].out)
			av_add(S.cut) = m.res[i].gpc;
	sort();
	//(what is there from the start comes first)
	if (only == AOT_NONE)
	{
		u32 lo = ~0u, hi = 0;
		for (u32 i = 0; i < p.sect.n; i++)
			if (const aot_sect& s = p.sect[i]; s.kind == AX_TEXT)
			{
				lo = std::min(lo, s.addr & ~3u);
				hi = std::max(hi, s.addr + s.size);
			}
		if (hi <= lo || !an_base(m, lo, (hi - lo + 3) / 4))
		{
			snprintf(err, errcap, "%s", hi <= lo ? "no code" : m.c.oflow ? "more code than there is room for"
			                                                             : "a branch goes nowhere");
			free(S.at);
			free(S.res);
			S.at = S.res = 0;
			return false;
		}
	}
	const u32 l0 = m.c.len;
	nir_arena* const ar = nir_arena_new();
	const aot_curt was = aot_cur;
	void (*const row)(const nfn&, u32, const cbuf&, u32, u32, bool) = a32_row;
	a32_row = 0;
	aot_cur = {};
	bool ok = true;
	for (u32 i = 0; i < S.todo.n && ok; i++)
	{
		const u32 pc = S.todo[i];
		if (is_std(pc))
			continue;
		const u32 k = S.res[(pc - S.lo) / 4];
		ok = (k && !m.res[k - 1].test) || part(ar, pc, err, errcap);
	}
	//(nobody goes there)
	for (u32 i = 0; i < m.res.n; i++)
	{
		an_res& r = m.res[i];
		const u32 l = m.c.len, lr = m.relo.n;
		r.out |= r.opt && !at_of(r.gpc);
		if (r.out)
			continue;
		an_way(m, i, 0);
		m.st.way += m.c.len - l;
		m.st.vals += r.no;
		for (u32 k = r.t0; k < r.t0 + r.nt; k++)
			(an_noram && m.tst[k].ram ? m.st.left : m.st.tests)++;
		m.st.more += r.opt;
		m.c.len = l;
		m.relo.n = lr;
	}
	//(a loop goes on by side blocks then until something else is joined)
	for (u32 i = 0; i < m.unj.n; i++)
		if (const u32 pc = m.unj[i].gpc; m.unj[i].loop && in_code(pc))
			m.st.slow += !S.res[(pc - S.lo) / 4] && !is_std(pc), m.st.heads++;
	for (u32 i = 0; i < m.res.n; i++)
		if (const an_res& r = m.res[i]; r.loop && !r.opt)
			m.st.slow += r.out && !S.res[(r.gpc - S.lo) / 4] && !is_std(r.gpc), m.st.heads++;
	std::sort(m.away.p, m.away.p + m.away.n, before);
	m.away.n = (u32)(std::unique(m.away.p, m.away.p + m.away.n) - m.away.p);
	m.st.parts = m.part.n;
	m.st.side = m.c.len - l0;
	aot_cur = was;
	a32_row = row;
	nir_arena_free(ar);
	free(S.at);
	free(S.res);
	S.at = S.res = 0;
	return ok;
}
//the ways in , now that the standard entries have their places (an_link)
bool an_ents(an_mod& m)
{
	cbuf& c = m.c;
	m.ent.n = 0;
	const auto put = [&](u32 pc, u32 at, u32 fl) { av_add(m.ent) = an_ent{ pc, at, (u8)fl }; };
	const auto by = [](const an_ent& a, const an_ent& b) { return a.gpc != b.gpc ? a.gpc<b.gpc : (a.fl & AFE_STD)>(b.fl & AFE_STD); };
	for (u32 i = 0; i < m.fn.n; i++)
		if (const an_fn& f = m.fn[i]; !f.var && f.pc != AOT_NONE && !f.part)
			put(f.pc, f.std, AFE_STD | (f.nosp ? (u32)AFE_NOCALL : 0u));
	for (u32 i = 0; i < m.part.n; i++)
		put(m.part[i].pc, m.part[i].at, AFE_SIDE | (m.part[i].shared ? (u32)AFE_SHARED : 0u));
	std::sort(m.ent.p, m.ent.p + m.ent.n, by);
	//(a test that fails w/ no side block for it , a module by hand : nobody goes on)
	const u32 none = m.unone, n = m.ent.n;
	bool ok = true;
	for (u32 i = 0; i < m.res.n && ok; i++)
	{
		const an_res& r = m.res[i];
		if (r.out)
			continue;
		const an_ent *e = m.ent.p + n, *x = std::lower_bound((const an_ent*)m.ent.p, e, r.gpc, [](const an_ent& a, u32 v) { return a.gpc < v; });
		const bool is = x != e && x->gpc == r.gpc;
		if (is && (x->fl & AFE_STD))
			continue;
		const u32 k = (u32)(x - m.ent.p), at = c.len, fl = AFE_SIDE | (an_noram && r.ram ? (u32)AFE_TEST : 0u);
		ok = an_way(m, i, is ? x->at : none);
		if (is)
		{
			m.ent[k].at = at;
			m.ent[k].fl = (u8)fl;
		}
		else
			put(r.gpc, at, fl);
	}
	std::sort(m.ent.p, m.ent.p + m.ent.n, by);
	for (u32 i = 0; i < m.place.n && ok; i++)
		if (!an_entry(m, m.place[i]))
		{
			snprintf(m.why, sizeof(m.why), "entries: %08X: no way in", m.place[i]);
			ok = false;
		}
	an_nofp(m);
	return ok && !c.oflow;
}
