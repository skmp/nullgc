//host functions that call each other (aot_nat.h) : the records as their code is made . aot_link.cpp puts them together , aot_ccall.cpp
//has the calls of C , aot_run.cpp the ways out and in
#include "aot_nat.h"
#include "aot_a32_valid.h"
#include <algorithm>
#include "aot_opt.h"
#include "aot_hsave.h"
#include "aot_run.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/region.h"
#include "gc/jit/rt.h"
#include "gc/mem/gmem.h"

bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode);

an_mod* an_cur;

//---- while a function is emitted ----
static struct
{
	an_lay l;
	u16 blk[NIR_MAXN];
	u8 fr[NIR_MAXB];//the frame is there from its head (the prologue's block : behind that)
	s32 bias[NIR_MAXN];
	bool prol;//(in the prologue's block : it is behind us)
	u32 pro;
	bool lrpin;//a pin lives in lr
	u32 out[NIR_MAXB];//an_live's
	avec<an_pt> pt;//where it may be entered again , by node
	u32 ipt;
	u32 rend[NIR_MAXN];//where each row's code ends
	avec<av_code::entry> ent;
	bool side;//it is a side block
} S;

void an_init(an_mod& m, u8* p, u32 cap, u64 at)
{
	memset((void*)&m, 0, sizeof(m));
	cb_init(m.c, p, cap, at);
	m.room = 256 << 10;
}
void an_free(an_mod& m)
{
	an_gone(m);
	av_free(m.fn);
	av_free(m.site);
	av_free(m.res);
	av_free(m.unj);
	av_free(m.part);
	av_free(m.place);
	av_free(m.away);
	av_free(m.x);
	av_free(m.to);
	av_free(m.tst);
	av_free(m.rel);
	av_free(m.tab);
	av_free(m.tw);
	av_free(m.sm);
	av_free(m.cv);
	av_free(m.hs);
	av_free(m.hst);
	av_free(m.ent);
	av_free(m.flt);
	av_free(m.relo);
	av_free(m.text);
	av_free(m.wait);
}
//list e , e[0] its length , once
static u32 list(an_mod& m, const u64* e)
{
	const u32 n = (u32)e[0] + 1, s0 = m.fn.n ? m.fn[m.fn.n - 1].s0 : 0;
	if (n == 1)
		return AOT_NONE;
	//(the function's own are looked through : by the sites since it began)
	for (u32 i = m.site.n; i-- > s0;)
		if (m.site[i].sm != AOT_NONE && m.sm[m.site[i].sm] == e[0] && !memcmp(&m.sm[m.site[i].sm], e, n * 8))
			return m.site[i].sm;
	const u32 at = m.sm.n;
	for (u32 i = 0; i < n; i++)
		av_add(m.sm) = e[i];
	return at;
}
//aot_enter_valid.cpp says no : it has the node in it
static void unlike(ectx& E, const char* what)
{
	nir_fail(*E.f, "%s", what);
	E.bad = true;
}
void an_begin(ectx& E)
{
	const nfn& f = *E.f;
	an_mod& m = *an_cur;
	an_layout(f, S.l);
	E.spl = (s32)S.l.spl;
	E.pfl = (s32)S.l.pfl;
	E.syn = (s32)S.l.syn;
	E.nm = S.l.nm;
	S.pro = NIR_NOBLK;
	S.lrpin = false;
	for (u32 p = 0; p < f.npin; p++)
		S.lrpin |= f.pin[p].hr == A_LR;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i], op = f.n[id].op;
			S.blk[id] = (u16)b;
			if (op == OP_a32_prol)
				S.pro = b;
			//(who looks at the places goes by its number)
			if ((op == OP_h_spill || op == OP_h_fill) && (u32)imm_val(f.n[id].a[0]) >= S.l.slots)
				e_fail(E, "a spill slot past the frame's", id);
		}
	for (u32 b = 0; b < f.nb; b++)
		S.fr[b] = S.pro != NIR_NOBLK && f.rpoi[b] != NIR_NOBLK && cfg_dom(f, S.pro, b);
	S.prol = false;
	an_live(f, S.out);
	char e[128];
	if (!an_bias(f, S.bias, e, sizeof(e)))
		e_fail(E, e, f.seq[0]);
	an_fn& x = av_add(m.fn);
	x.pc = x.pc0 = f.pc0;
	x.at = E.c->len;
	x.fr = f.fr;
	x.h0 = m.hs.n;
	if (const aot_prog* p = aot_cur.p; p && aot_cur.fn < p->fn.n)
	{
		//(done in the guest's stack all the same : the caller goes by it)
		const aot_fn& q = p->fn[aot_cur.fn];
		x.nh = q.nh;
		for (u32 k = 0; k < q.nh; k++)
			av_add(m.hs) = nir_hs{ p->hs[q.h0 + k].at, p->hs[q.h0 + k].slot };
		x.nosp = p->hs.n && (q.fl & AFN_HSP);
		aot_junk(*p, aot_cur.fn, &x.jin, &x.jout);
	}
	x.pfl = (u16)S.l.pfl;
	x.spl = (u16)S.l.spl;
	x.s0 = m.site.n;
	x.r0 = m.res.n;
	S.ipt = 0;
	S.ent.n = 0;
	x.pc = S.side ? AOT_NONE : x.pc;
	if (S.side || E.bad)
	{
		S.pt.n = 0;
		return;
	}
	an_points(f, S.pt);
	char v[256];
	if (an_enter_valid(f, S.l, S.pt.p, S.pt.n, v, sizeof(v)))
		return;
	if (jit_debug.validate)
		unlike(E, v);
	//(rows by hand that aren't what their insns do : no way in)
	for (u32 i = 0; i < S.pt.n; i++)
		S.pt[i].why = ANW_VALUE;
}
static bool framed(const ectx& E, u32 id)
{
	const u32 b = S.blk[id];
	return S.fr[b] && (b != S.pro || S.prol) && E.f->n[id].op != OP_a32_stk;
}
bool an_framed(const ectx& E)
{
	return S.fr[E.cur] && (E.cur != S.pro || S.prol);
}
static bool loops(const nfn& f, u32 b)
{
	for (u32 k = 0; k < f.b[b].npred; k++)
		if (cfg_dom(f, b, f.pred[f.b[b].pred_ofs + k]))
			return true;
	return false;
}
void an_node(ectx& E, u32 id, bool after)
{
	an_mod& m = *an_cur;
	S.prol |= after && E.f->n[id].op == OP_a32_prol;
	if (after)
		S.rend[id] = E.c->len;
	for (; S.ipt < S.pt.n; S.ipt++)
	{
		u32 i = S.ipt;
		while (i < S.pt.n && (S.pt[i].id != id || S.pt[i].after != after))
			i++;
		if (i == S.pt.n)
			return;
		std::swap(S.pt[i], S.pt[S.ipt]);
		const an_pt& p = S.pt[S.ipt];
		if (p.why && p.opt)
			continue;
		if (p.why)
		{
			av_add(m.unj) = an_unj{ p.gpc, m.fn.n - 1, p.why, !after && loops(*E.f, S.blk[id]) };
			continue;
		}
		//(the first one there is)
		bool is = false;
		for (u32 k = m.fn[m.fn.n - 1].r0; k < m.res.n && !is; k++)
			if (is = m.res[k].gpc == p.gpc; is)
				m.res[k].opt &= p.opt;
		if (is)
			continue;
		if (!after && S.bias[id] != p.clk)
			e_fail(E, "an entry where the clock is off", id);
		an_res& r = av_add(m.res);
		r.gpc = p.gpc;
		r.at = E.c->len;
		av_add(S.ent) = av_code::entry{ id, r.at, after };
		r.fn = m.fn.n - 1;
		r.fr = framed(E, id);
		r.opt = p.opt;
		r.ret = p.ret;
		r.clk = p.clk;
		r.loop = !after && loops(*E.f, S.blk[id]);
		r.x0 = m.x.n;
		r.nx = p.x.n;
		for (u32 k = 0; k < p.x.n; k++)
			av_add(m.x) = p.x[k];
		r.o0 = m.to.n;
		r.no = p.to.n;
		for (u32 k = 0; k < p.to.n; k++)
			av_add(m.to) = p.to[k];
		r.t0 = m.tst.n;
		r.nt = p.tst.n;
		for (u32 k = 0; k < p.tst.n; k++)
			av_add(m.tst) = p.tst[k];
	}
}
void an_cold(ectx& E)
{
	an_fn& x = an_cur->fn[an_cur->fn.n - 1];
	x.hot = E.c->len - x.at;
}
bool an_end(ectx& E)
{
	const nfn& f = *E.f;
	an_mod& m = *an_cur;
	an_fn& x = m.fn[m.fn.n - 1];
	for (u32 i = 0; i < S.pt.n; i++)
		an_pt_free(S.pt[i]);
	S.pt.n = 0;
	x.len = E.c->len - x.at;
	x.ns = m.site.n - x.s0;
	x.nr = m.res.n - x.r0;
	//the tables' words , now that the blocks have their places
	for (u32 i = 0; i < m.tab.n; i++)
	{
		an_tab& t = m.tab[i];
		if (t.w0 != AOT_NONE)
			continue;
		t.w0 = m.tw.n;
		u32 hi = t.lo;
		for (u32 b = t.n;; b = f.b[b].succ[1])
		{
			hi = std::max(hi, f.b[b].tpc);
			if (f.b[b].succ[1] == NIR_NOBLK)
				break;
		}
		const u32 b0 = t.n;
		t.n = (hi - t.lo) / 4 + 1;
		for (u32 k = 0; k < t.n; k++)
			av_add(m.tw);
		for (u32 b = b0;; b = f.b[b].succ[1])
		{
			//(a pc twice : the first one is taken)
			u32& w = m.tw[t.w0 + (f.b[b].tpc - t.lo) / 4];
			w = w ? w : E.boff[f.b[b].succ[0]];
			if (f.b[b].succ[1] == NIR_NOBLK)
				break;
		}
	}
	if (!E.bad && jit_debug.validate)
	{
		u32 r0 = m.rel.n;
		while (r0 && m.rel[r0 - 1].at >= x.at)
			r0--;
		u32 l0 = m.relo.n, t0 = m.flt.n;
		while (l0 && m.relo[l0 - 1].at >= x.at)
			l0--;
		while (t0 && m.flt[t0 - 1].at >= x.at)
			t0--;
		const av_code v = { E.c->p, x.at, x.len, E.boff, S.rend, m.site.p + x.s0, x.ns, m.sm.p, m.rel.p + r0, m.rel.n - r0, m.cv.p, m.tab.p, m.tw.p, S.ent.p, S.ent.n, &S.l, m.relo.p + l0, m.relo.n - l0, m.flt.p + t0, m.flt.n - t0 };
		char e[900];
		if (!E.c->oflow && !av_check(f, v, e, sizeof(e)))
			unlike(E, e);
	}
	return !E.bad;
}
static void text(an_mod& m, const nfn& f, u32 fn)
{
	avec<u32> o = { 0, 0, 0 };
	for (u32 i = 0; i < f.ng; i++)
		av_add(o) = i;
	std::stable_sort(o.p, o.p + o.n, [&](u32 a, u32 b) { return f.g[a].gpc < f.g[b].gpc; });
	for (u32 i = 0; i < o.n; i++)
	{
		const ginsn& g = f.g[o[i]];
		//(a block may be there twice)
		if (i && f.g[o[i - 1]].gpc == g.gpc)
			continue;
		if (!i || f.g[o[i - 1]].gpc + 4 != g.gpc)
			av_add(m.text) = af_text{ g.gpc, 0, 0, fn };
		m.text[m.text.n - 1].bytes += 4;
	}
	av_free(o);
}
bool an_add(an_mod& m, nfn& f, u32 var)
{
	static rt_bld B;
	memset((void*)&B, 0, sizeof(B));
	B.f = &f;
	B.cb = m.c;
	//(the A9's line . loop heads aren't aligned : measured , the nops are run where a loop is in another one)
	while ((B.cb.len & 31) && !S.side)
		a_udf(B.cb);
	an_cur = &m;
	const u32 fn = m.fn.n;
	const bool ok = a32_emit_t(f, B, 3) && !B.cb.oflow;
	an_cur = 0;
	if (!ok)
	{
		//(as if it hadn't been tried)
		if (m.fn.n > fn)
		{
			m.site.n = m.fn[fn].s0;
			m.res.n = m.fn[fn].r0;
			while (m.unj.n && m.unj[m.unj.n - 1].fn >= fn)
				m.unj.n--;
			m.x.n = m.res.n ? m.res[m.res.n - 1].x0 + m.res[m.res.n - 1].nx : 0;
			m.to.n = m.res.n ? m.res[m.res.n - 1].o0 + m.res[m.res.n - 1].no : 0;
			m.tst.n = m.res.n ? m.res[m.res.n - 1].t0 + m.res[m.res.n - 1].nt : 0;
			while (m.rel.n && m.rel[m.rel.n - 1].at >= m.fn[fn].at)
				m.rel.n--;
			while (m.flt.n && m.flt[m.flt.n - 1].at >= m.fn[fn].at)
				m.flt.n--;
			while (m.relo.n && m.relo[m.relo.n - 1].at >= m.fn[fn].at)
				m.relo.n--;
			while (m.tab.n && m.tab[m.tab.n - 1].w0 == AOT_NONE)
				m.tab.n--;
			m.fn.n = fn;
		}
		return false;
	}
	m.c = B.cb;
	m.mtag = f.mtag & ~MT_QID;
	m.entry = fn ? m.entry : m.fn[0].pc;
	m.fn[fn].var = var;
	for (u32 i = 0; i < f.ng; i++)
		m.fn[fn].fp |= f.g[i].gop >= gisa::GOP_INVALID || (gisa::desc(f.g[i].gop).flags & (gisa::F_FPU | gisa::F_PS));
	m.chk |= f.fr.chk != 0;
	text(m, f, fn);
	return true;
}

//---- sites ----
bool an_add_side(an_mod& m, nfn& f)
{
	S.side = true;
	const bool ok = an_add(m, f, 0);
	S.side = false;
	return ok;
}
//what is in registers besides its map : a call's results when it is back , the arguments nothing has looked at yet
static u32 sm_places(const nfn& f, u32 id, u32 kind, u64* e)
{
	const bool in = f.n[id].op == OP_a32_stk;
	if (!in && !(h_was(f.n[id].op) == OP_h_call && (kind == ANS_TIME || kind == ANS_BACK)))
		return 0;
	u32 n = 0;
	const u32 b = S.blk[id];
	u32 i = blk_beg(f, b);
	while (f.seq[i] != id)
		i++;
	for (i++; i < blk_lim(f, b) && (f.n[f.seq[i]].op == OP_h_cvget || f.n[f.seq[i]].op == OP_a32_prol); i++)
		if (const u32 q = f.seq[i]; f.n[q].op == OP_h_cvget && !(cv_fl(f.aux[q]) & CVF_BOTH))
			e[n++] = sm_ent(slot_of(f.n[q].a[0]), SMK_REG, cv_hr(f.aux[q]));
	//(those nobody passes : the context hasn't got them)
	for (u32 k = 0; k < f.fr.cv.ni && in; k++)
		if (const cv_pl& p = f.fr.cv.in[k]; p.fl & CVF_KNOWN)
		{
			e[n++] = sm_ent(p.slot, SMK_K, HR_NONE);
			e[n++] = p.k;
		}
	return n;
}
//where the function is w/ its guest saves
static u32 hst_of(ectx& E, u32 id, u32 kind, u32 gpc, const u64* l)
{
	const nfn& f = *E.f;
	an_mod& m = *an_cur;
	an_hst h = { 0, 0, 0 };
	if (const aot_prog* p = aot_cur.p; p && p->hs.n)
	{
		const aot_hpt* x = aot_hs_site(f, id, gpc);
		const an_fn& fn = m.fn[m.fn.n - 1];
		if (x && !x->at && !fn.nosp)
			e_fail(E, "nobody knows where r1 is", id);
		//(none : a block no way goes to)
		else if (x)
			//(at a ret its frame is gone)
			h = { x->own, h_was(f.n[id].op) == OP_h_ret ? 0 : x->open, x->sp };
		//(what isn't in the guest's stack the map has to say , where it may leave)
		sset mem = ss_none();
		for (u32 j = 1; l && j <= (u32)l[0]; j += sm_words(sm_kind(l[j])))
			if (sm_slot(l[j]) >= S_MEM)
				ss_add(mem, sm_slot(l[j]) - S_MEM);
		const bool goes = kind != ANS_GPB;
		for (u32 k = 0; k < f.fr.nh && goes; k++)
			if ((h.open >> k & 1) && !ss_has(mem, f.fr.hs[k].slot))
				e_fail(E, "a guest save nobody has said", id);
	}
	if (!h.own && !h.open && !h.sp)
		return AOT_NONE;
	for (u32 i = m.hst.n; i-- > 0;)
		if (m.hst[i].own == h.own && m.hst[i].open == h.open && m.hst[i].sp == h.sp)
			return i;
	av_add(m.hst) = h;
	return m.hst.n - 1;
}
//aot_enter_valid.cpp has counted the cycles charged and not run at node id too
void an_clocked(ectx& E, u32 id, s32 rem, bool before)
{
	const s32 is = jit_debug.validate && !S.side ? an_enter_rem(id, !before) : rem;
	char v[96];
	snprintf(v, sizeof(v), "entries: %%%u: the clock is off where it is left , %d and not %d", id, rem, is);
	if (rem != is)
		unlike(E, v);
}
static an_site& site(ectx& E, u32 id, u32 kind, u32 gpc, s32 rem)
{
	const nfn& f = *E.f;
	an_mod& m = *an_cur;
	u32 sm = AOT_NONE;
	const u64* l = f.smap[id] == NIR_NOSMAP || h_was(f.n[id].op) == OP_h_ret ? 0 : &f.pool[f.smap[id]];
	u64 e[2 * (S_GUEST_END + CV_IN) + 1];
	const u32 k = l ? (u32)l[0] : 0;
	if (k + 2 * CV_IN + 1 > sizeof(e) / sizeof(e[0]))
		e_fail(E, "a map too long", id);
	else if (const u32 n = sm_places(f, id, kind, e + 1 + k))
	{
		memcpy(e + 1, l + 1, 8 * k);
		e[0] = k + n;
		l = e;
	}
	if (l)
		sm = list(m, l);
	const u32 hs = hst_of(E, id, kind, kind == ANS_CALL ? 0 : gpc, l);
	an_site& s = av_add(m.site);
	s.hs = hs;
	s.at = E.c->len;
	s.fn = m.fn.n - 1;
	s.gpc = gpc;
	s.sm = sm;
	s.kind = (u8)kind;
	s.fr = framed(E, id);
	s.rem = (s16)rem;
	an_clocked(E, id, rem, kind >= ANS_INTERP || h_was(f.n[id].op) == OP_h_gblk);
	return s;
}
static void rel(ectx& E, u32 kind, u32 to, u32 var)
{
	an_rel& r = av_add(an_cur->rel);
	r.at = E.c->len;
	r.kind = (u8)kind;
	r.to = to;
	r.var = var;
	r.cv = 0;
}
//the convention call id has in mind : its arguments' rows before it , its results' behind it (a jump : those of the function it is in)
static u32 cv_of(const nfn& f, u32 id, bool lk)
{
	an_mod& m = *an_cur;
	nir_conv c = {};
	const u32 b = S.blk[id];
	u32 i = blk_beg(f, b), k;
	while (f.seq[i] != id)
		i++;
	const auto pl = [&](u32 q) { return cv_pl{ (u8)slot_of(f.n[q].a[0]), (u8)cv_hr(f.aux[q]), (u8)cv_fl(f.aux[q]), 0, cv_fl(f.aux[q]) & CVF_KNOWN ? (u32)f.pool[pool_idx(f.n[q].a[1])] : 0u }; };
	//(what the allocator needs for them may be in between)
	for (k = i; k > blk_beg(f, b) && !(kOps[f.n[f.seq[k - 1]].op].fl & OF_CALL); k--)
		;
	for (; k < i; k++)
		if (f.n[f.seq[k]].op == OP_h_cvput)
			c.in[c.ni++] = pl(f.seq[k]);
	for (k = i + 1; lk && k < blk_lim(f, b) && f.n[f.seq[k]].op == OP_h_cvget; k++)
		c.out[c.no++] = pl(f.seq[k]);
	if (!lk)
	{
		c.no = f.fr.cv.no;
		memcpy(c.out, f.fr.cv.out, sizeof(c.out));
	}
	for (u32 j = m.cv.n; j-- > 0;)
		if (!memcmp(&m.cv[j], &c, sizeof(c)))
			return j;
	av_add(m.cv) = c;
	return m.cv.n - 1;
}
//(an idle loop is left at each slice : the jit skips it)
u32 an_stub_of(u32 kind, u32 gpc)
{
	if (kind == ANS_GPB)
		return ANT_GPB;
	return kind == ANS_TIME && g_fetch32(gpc) != 0x48000000 && !rgn_idle_len(gpc) ? ANT_TIME : ANT_C;
}
//bl to the one that asks an_c . k : what it costs (e_site's kinds) . keep : lr has something , or it is the only place of the return
//address
an_site& an_to_c(ectx& E, u32 id, u32 kind, u32 gpc, s32 rem, u32 k, bool keep)
{
	cbuf& c = *E.c;
	if (keep)
		a_str_pre(c, A_LR, A_SP, -8);
	rel(E, ANR_STUB, an_stub_of(kind, gpc), 0);
	cb_u32(c, ANB_STUB | k);
	an_site& s = site(E, id, kind, gpc, rem);
	s.fr |= keep ? 2 : 0;
	return s;
}
void an_stub(ectx& E, u32 k, u32 cost)
{
	rel(E, ANR_STUB, k, 0);
	cb_u32(*E.c, ANB_STUB | cost);
}
s32 an_rem(const ectx& E, u32 id)
{
	return (s32)jit_rem_at(*E.f, id) + S.bias[id];
}
//lr has something at node id : the only place of the return address , a pin , a value it , its map or somebody behind it wants
static bool lr_live(const ectx& E, u32 id)
{
	const nfn& f = *E.f;
	if (!framed(E, id) || !(f.fr.g >> A_LR & 1) || S.lrpin)
		return true;
	u32 use, def;
	an_gprs(f, id, &use, &def);
	if (use >> A_LR & 1)
		return true;
	const u32 b = S.blk[id];
	u32 i = blk_beg(f, b);
	while (f.seq[i] != id)
		i++;
	for (i++; i < blk_lim(f, b); i++)
	{
		an_gprs(f, f.seq[i], &use, &def);
		if (use >> A_LR & 1)
			return true;
		if (def >> A_LR & 1)
			return false;
	}
	return S.out[b] >> A_LR & 1;
}
bool an_look(ectx& E, u32 id, u32 kind, u32 gpc, u32 n, u32 cc)
{
	cbuf& c = *E.c;
	//(a call has just had lr)
	const bool keep = h_was(E.f->n[id].op) == OP_h_gblk && lr_live(E, id);
	if (keep && cc != AC_AL)
		return false;
	an_to_c(E, id, kind, gpc, 0, 0, keep).n = (u16)n;
	//(the condition of a bl , by its word)
	cb_put32(c, c.len - 4, (cb_get32(c, c.len - 4) & 0x0FFFFFFF) | cc << 28);
	if (keep)
		a_ldr_post(c, A_LR, A_SP, 8);
	return true;
}
void an_leave(ectx& E, u32 id, u32 kind, u32 gpc)
{
	const u32 k = kind == ANS_EXIT ? 2 : 3 + (kind == ANS_IND);
	//(from a side block to what goes on there)
	if (S.side && kind == ANS_EXIT && framed(E, id) && !(jit_rem_after(*E.f, id) + S.bias[id]) && an_side_go(gpc))
	{
		const nir_frame& x = E.f->fr;
		if (x.slots)
			a_add(*E.c, A_SP, A_SP, a_imm(8 * x.slots));
		a_pop(*E.c, x.g);
		rel(E, ANR_ENT, gpc, 0);
		cb_u32(*E.c, 0xEA000000u);
		return;
	}
	if (S.side && (kind == ANS_IND || kind == ANS_NPC) && framed(E, id) && !(jit_rem_after(*E.f, id) + S.bias[id]))
	{
		const nir_frame& x = E.f->fr;
		if (kind == ANS_NPC)
			a_ldr(*E.c, A32_IP, A32_BASE, a32_cofs(CTX_OFS(npc)));
		a_bic(*E.c, A32_IP, kind == ANS_NPC ? (u32)A32_IP : gpc, a_imm(3));
		if (x.slots)
			a_add(*E.c, A_SP, A_SP, a_imm(8 * x.slots));
		a_pop(*E.c, x.g);
		rel(E, ANR_STUB, ANT_GO, 0);
		cb_u32(*E.c, 0xEA000000u);
		return;
	}
	an_site& s = an_to_c(E, id, kind, kind == ANS_IND ? 0 : gpc, (s32)jit_rem_after(*E.f, id) + S.bias[id], k, lr_live(E, id));
	s.ha = kind == ANS_IND ? (u8)mk_hr(A32C_G, gpc) : (u8)HR_NONE;
}
void an_call(ectx& E, u32 id, bool dir, bool lk)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	const u32 gi = f.gidx[id];
	if (const aot_prog* p = aot_cur.p; p && p->hs.n && !lk && !an_cur->fn[an_cur->fn.n - 1].nosp)
		if (const aot_hpt* x = aot_hs_site(f, id, gi < f.ng ? f.g[gi].gpc : 0); x && (!x->at || x->sp))
			e_fail(E, "a jump out w/ r1 not back", id);
	if (dir)
	{
		rel(E, ANR_BODY, f.aux[id], f.eff[opay(f.n[id].a[0]) & 0xFFFF].var);
		an_cur->rel[an_cur->rel.n - 1].cv = cv_of(f, id, lk);
		cb_u32(c, lk ? 0xEB000000u : 0xEA000000u);
	}
	else
	{
		rel(E, ANR_STUB, ANT_CALLI, 0);
		cb_u32(c, (lk ? ANB_STUB : ANB_STUB & ~(1u << 24)) | 9);
	}
	if (lk)
		site(E, id, ANS_CALL, gi < f.ng ? f.g[gi].gpc + 4 : 0, (s32)jit_rem_after(f, id) + S.bias[id]);
}
void an_table(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	an_mod& m = *an_cur;
	an_tab& t = av_add(m.tab);
	t.lo = ~0u;
	t.w0 = AOT_NONE;
	t.n = S.blk[id];
	for (u32 b = t.n;; b = f.b[b].succ[1])
	{
		t.lo = std::min(t.lo, f.b[b].tpc);
		if (f.b[b].succ[1] == NIR_NOBLK)
			break;
	}
	rel(E, ANR_TABLE, m.tab.n - 1, f.aux[id]);
	a_movw(*E.c, f.aux[id], 0);
	a_movt(*E.c, f.aux[id], 0);
}
bool an_sees(u32 op, u32 w)
{
	if (op != OP_h_interp)
		return (kOps[op].fl & (OF_SYNC | OF_SLOTR | OF_SLOTW | OF_TRAP | OF_EXIT)) != 0;
	const u32 g = gisa::decode(w);
	if (g >= gisa::GOP_INVALID)
		return true;
	const gisa::defuse d = gisa::ud(g, w);
	return (d.use.fps0 | d.use.fps1 | d.def.fps0 | d.def.fps1) != 0;
}
