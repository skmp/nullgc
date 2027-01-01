//the functions of a module as one image (aot_nat.h) : the stubs , what goes between conventions , the tables , the branches
#include "aot_nat.h"
#include <algorithm>
#include "aot_a32_valid.h"
#include "aot_conv.h"
#include "aot_run.h"
#include "gc/jit/a32.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/rt.h"
#include "gc/gc_context.h"

//---- the link ----
s32 an_body(const an_mod& m, u32 pc, u32 var)
{
	for (u32 i = 0; i < m.fn.n; i++)
		if (m.fn[i].pc == pc && m.fn[i].var == var)
			return (s32)i;
	return -1;
}
//a place from , into the context
static void pl_move(cbuf& c, const cv_pl& p, bool st)
{
	const s32 o = a32_cofs(slot_inf(p.slot).ofs);
	const u32 r = hr_reg(p.hr);
	if (hr_cls(p.hr) == A32C_G)
		st ? a_str(c, r, A32_BASE, o) : a_ldr(c, r, A32_BASE, o);
	else
		st ? a_vstr(c, r, A32_BASE, o) : a_vldr(c, r, A32_BASE, o);
}
static bool floats(const cv_pl* l, u32 n)
{
	bool r = false;
	for (u32 i = 0; i < n; i++)
		r |= l[i].hr != HR_NONE && hr_cls(l[i].hr) != A32C_G;
	return r;
}
//(lr is what it was)
static void late(an_mod& m)
{
	a_str_pre(m.c, A_LR, A_SP, -8);
	a_bl(m.c, m.c.at + m.stub[ANT_LATE]);
	a_ldr_post(m.c, A_LR, A_SP, 8);
}
static void args_ctx(cbuf& c, const nir_conv& v)
{
	for (u32 i = 0; i < v.ni; i++)
	{
		cv_pl p = v.in[i];
		if (p.fl & CVF_KNOWN)
		{
			a_movk(c, A32_IP, p.k);
			p.hr = mk_hr(A32C_G, A32_IP);
		}
		if (!(p.fl & (CVF_BOTH | CVF_TOLD)))
			pl_move(c, p, true);
	}
}
bool an_told(const nir_conv& v)
{
	bool r = false;
	for (u32 i = 0; i < v.ni; i++)
		r |= (v.in[i].fl & CVF_TOLD) != 0;
	return r;
}
static bool cv_same(const nir_conv& a, const nir_conv& b)
{
	return aot_conv_same(a.in, a.ni, b.in, b.ni) && aot_conv_same(a.out, a.no, b.out, b.no);
}
static bool junked(const an_fn& f)
{
	return ss_any(f.jin) || ss_any(f.jout);
}
//(r2 r3 are free) an fpr is its two f64s then
static void junk(cbuf& c, const sset& s)
{
	a_movk(c, A_R3, 0);
	for (u32 r = 0; r < LT_N; r++)
		if (ss_has(s, S_PS0 + r) && ss_has(s, S_PS1 + r))
			a_strb(c, A_R3, A32_BASE, a32_cofs(CTX_OFS(AN_LATE) + r));
	for (u32 k = 0; k < S_GUEST_END; k++)
	{
		if (!ss_has(s, k))
			continue;
		//(one lane : the other may be read , as what it is)
		if (k >= S_PS0 && k < S_CR && !(ss_has(s, S_PS0 + (k & 31)) && ss_has(s, S_PS1 + (k & 31))))
			continue;
		const u32 o = slot_inf(k).ofs;
		a_movk(c, A_R3, 0x7FF8BAD0 + k);
		a_str(c, A_R3, A32_BASE, a32_cofs(o));
		if (slot_inf(k).ty == T_F64)
			a_str(c, A_R3, A32_BASE, a32_cofs(o + 4));
	}
}
//function k (its convention b) for who calls by a : what is somewhere else goes by the context . the flags stay , a frame of its own if
//there is something behind the call , back : the place behind it (0 none)
static u32 an_thunk(an_mod& m, const nir_conv& a, u32 k, u32* back, bool jk = false)
{
	cbuf& c = m.c;
	const nir_conv b = m.fn[k].fr.cv;
	const u32 at = c.len, body = m.fn[k].at;
	*back = 0;
	if (floats(a.in, a.ni) || floats(b.in, b.ni))
		late(m);
	args_ctx(c, a);
	const sset ji = m.fn[k].jin, jo = m.fn[k].jout;
	const bool fr = a.no || b.no || (jk && ss_any(jo));
	if (jk)
		junk(c, ji);
	if (fr)
		a_push(c, 1u << A32_BASE | 1u << A_LR);
	for (u32 i = 0; i < b.ni; i++)
		if (b.in[i].hr != HR_NONE)
			pl_move(c, b.in[i], false);
	if (fr)
	{
		a_bl(c, c.at + body);
		*back = c.len;
		an_fn& x = av_add(m.fn);
		x.pc = AOT_NONE;
		x.at = x.std = at;
		x.fr.on = 1;
		x.fr.g = 1u << A32_BASE | 1u << A_LR;
		x.s0 = m.site.n;
		x.ns = 1;
		x.r0 = m.res.n;
		an_site& s = av_add(m.site);
		s.at = c.len;
		s.fn = m.fn.n - 1;
		s.sm = AOT_NONE;
		s.hs = AOT_NONE;
		s.kind = ANS_CALL;
		s.fr = 1;
		if (floats(a.out, a.no) || floats(b.out, b.no))
			late(m);
		for (u32 i = 0; i < b.no; i++)
			pl_move(c, b.out[i], true);
		if (jk)
			junk(c, jo);
		for (u32 i = 0; i < a.no; i++)
			pl_move(c, a.out[i], false);
		a_pop(c, 1u << A32_BASE | 1u << A_PC);
		x.len = x.hot = c.len - at;
	}
	else
		a_b(c, c.at + body);
	m.nthunk++;
	m.thunks += c.len - at;
	return at;
}
//ANT_GO : r12 where to . lr when it is the dispatcher's after all : which of the two came here
static void an_way_on(an_mod& m, u32 ret)
{
	cbuf& c = m.c;
	verify(c.len - m.back == AN_BACK_RET);
	m.stub[ANT_GO] = c.len;
	a_sub(c, A_LR, A_PC, a_imm(AN_BACK_RET + 8 - AN_BACK_GO));
	verify(c.len - m.back == AN_BACK_GO);
	a_bind(c, ret);
	a_mov(c, A_R5, a_reg(A_LR));
	const auto four = [&](u32 ofs) {
		const u32 k = (u32)a32_cofs(ofs);
		a_add(c, A_R0, A32_BASE, a_imm(k & ~0xFFu));
		if (k & 0xFF)
			a_add(c, A_R0, A_R0, a_imm(k & 0xFF));
		a_ldm(c, A_R0, AM_IA, false, 15);
	};
	four(CTX_OFS(AN_LATE));
	a_dp(c, AD_ORR, 0, A_R0, A_R0, a_reg(A_R1));
	a_dp(c, AD_ORR, 0, A_R0, A_R0, a_reg(A_R2));
	a_dp(c, AD_ORR, 1, A_R0, A_R0, a_reg(A_R3));
	a_bl(c, c.at + m.stub[ANT_LATE], AC_NE);
	u32 no[4];
	four(CTX_OFS(AN_GO));
	//(16 bits , out of ldrh's reach)
	a_add(c, A_R4, A32_BASE, a_imm((u32)a32_cofs(CTX_OFS(mtag)) & ~0xFFu));
	a_ldrh(c, A_R4, A_R4, a32_cofs(CTX_OFS(mtag)) & 0xFF);
	a_sub(c, A_R1, A32_IP, a_reg(A_R1));
	a_cmp(c, A_R4, a_reg(A_R0));
	no[0] = a_b_fwd(c, AC_NE);
	a_cmp(c, A_R1, a_reg(A_R2));
	no[1] = a_b_fwd(c, AC_HS);
	a_cmp(c, A32_DC, a_imm(0));
	no[2] = a_b_fwd(c, AC_LE);
	a_ldr(c, A_R1, A_R3, a_ix(A_R1));
	a_cmp(c, A_R1, a_imm(0));
	no[3] = a_b_fwd(c, AC_EQ);
	a_ldr(c, A_R0, A32_BASE, a32_cofs(slot_inf(S_LR).ofs));
	a_bic(c, A_R0, A_R0, a_imm(3));
	a_str(c, A_R0, A_SP, 0);
	a_sub(c, A_LR, A_PC, a_imm(c.len + 8 - m.back));
	m.goj = c.len;
	a_bx(c, A_R1);
	for (const u32 n : no)
		a_bind(c, n);
	a_mov(c, A_LR, a_reg(A_R5));
	a_b(c, c.at + m.stub[ANT_C]);
}
//the range calli tests : whole pages , what cmp takes for a constant
static void range(u32* lo, u32* n)
{
	const u32 l0 = *lo & ~0xFFFu;
	u32 lim = 4 * *n + (*lo - l0);
	while (a32_modimm(lim) < 0)
		lim += 4;
	*lo = l0;
	*n = lim / 4;
}
//movw , movt : an offset in the image , as all that is left to the loader
static void word(an_mod& m, u32 at, u32 rd, u32 v)
{
	av_add(m.relo) = an_reloc{ at, AFR_MOV, 0 };
	u8 t[8];
	cbuf x;
	cb_init(x, t, sizeof(t), 0);
	a_movw(x, rd, v & 0xFFFF);
	a_movt(x, rd, v >> 16);
	cb_put32(m.c, at, cb_get32(x, 0));
	cb_put32(m.c, at + 4, cb_get32(x, 4));
}
//(a stub's word had its cost in it)
static bool patch(cbuf& c, u32 at, u32 to)
{
	cb_put32(c, at, cb_get32(c, at) & 0xFF000000);
	return a_patch_b(c, at, c.at + to);
}
static bool cold(an_mod& m);
static bool bodies(an_mod& m);
bool an_base(an_mod& m, u32 lo, u32 n)
{
	cbuf& c = m.c;
	verify(!m.cold);
	an_cstubs(m);
	for (u32 r = 0; r < LT_N; r++)
	{
		m.stub[ANT_LOOK + r] = c.len;
		an_look(c, r);
	}
	//enter(registers , code) : r[13] the guest address it goes back to , for m.back
	m.enter = c.len;
	a_push(c, AN_SAVED | 1u << A_LR);
	a_vpush(c, 8, 8);
	a_ldr(c, A_R4, A_R0, 4 * A_SP);
	a_str_pre(c, A_R4, A_SP, -8);
	a_str_pre(c, A_R1, A_SP, -8);
	a_add(c, A_R1, A_R0, a_imm(72));
	a_vldm(c, A_R1, AM_IA, true, 0, 16);
	a_vldm(c, A_R1, AM_IA, false, 16, 16);
	a_ldr(c, A_LR, A_R0, 4 * A_LR);
	a_ldm(c, A_R0, AM_IA, false, 0x1FFF);
	a_ldr_post(c, A_PC, A_SP, 8);
	//a function the dispatcher entered is back : where to in r12 (a return that is looked at has it there)
	m.back = c.len;
	if (m.chk)
		a_mov(c, A32_IP, a_reg(A32_IP));
	else
		a_ldr(c, A32_IP, A_SP, 0);
	a_str(c, A32_IP, A32_BASE, a32_cofs(slot_inf(S_LR).ofs));
	a_add(c, A_LR, A_PC, a_imm(AN_BACK_RET - 16));
	const u32 ret = a_b_fwd(c);
	an_way_on(m, ret);
	//no code for a call's target , r12 (+ 1 : its lr is told) : its site is lr's (ANS_CALL)
	m.none = c.len;
	a_b(c, c.at + m.stub[ANT_C]);
	m.unone = c.len;
	a_udf(c, 0xA5F);
	//r12 : a guest address , by a table of host ones , the loader's (AFR_TAB) : who isn't in it goes to the first miss below
	range(&lo, &n);
	const u32 l0 = lo, l1 = l0 >> 16 << 16, lim = 4 * n;
	m.lo = lo;
	m.n = n;
	const auto tab = [&](bool add) {
		av_add(m.relo) = an_reloc{ c.len, AFR_TAB, 0 };
		for (u32 k = 0; k < 2; k++)
			a_dp(c, add ? AD_ADD : AD_SUB, 0, A32_IP, A32_IP, a_imm(0));
	};
	m.stub[ANT_CALLI] = c.len;
	a_sub(c, A32_IP, A32_IP, a_imm(l1 & 0xFF000000));
	a_sub(c, A32_IP, A32_IP, a_imm(l1 & 0x00FF0000));
	a_sub(c, A32_IP, A32_IP, a_imm(l0 & 0x0000F000));
	a_cmp(c, A32_IP, a_imm(lim));
	const u32 far = a_b_fwd(c, AC_HS);
	tab(true);
	a_ldr(c, A_PC, A32_IP, 0);
	m.miss = c.len;
	tab(false);
	a_bind(c, far);
	a_push(c, 3);
	a_movk(c, A_R0, l0);
	a_add(c, A32_IP, A32_IP, a_reg(A_R0));
	a_pop(c, 3);
	a_b(c, c.at + m.none);
	const nir_conv none_ = {};
	for (u32 i = 0, nf = m.fn.n; i < nf; i++)
	{
		m.fn[i].std = m.fn[i].at;
		if (m.fn[i].var)
			continue;
		const bool jk = junked(m.fn[i]);
		if (jk || !cv_same(m.fn[i].fr.cv, none_))
		{
			u32 b;
			const u32 t = an_thunk(m, none_, i, &b, jk);
			m.fn[i].std = t;
			m.fn[i].back = b;
		}
	}
	word(m, m.stkb, A_LR, m.back);
	if (!bodies(m))
		return false;
	//(behind the code : data)
	m.data = c.len;
	for (u32 i = 0; i < m.tw.n; i++)
	{
		if (m.tw[i])
			av_add(m.relo) = an_reloc{ c.len, AFR_WORD, 0 };
		cb_u32(c, m.tw[i]);
	}
	for (u32 i = 0; i < m.rel.n; i++)
		if (const an_rel& r = m.rel[i]; r.kind == ANR_TABLE)
			word(m, r.at, r.var, m.data + 4 * m.tab[r.to].w0 - m.tab[r.to].lo);
	while (c.len & 31)
		cb_u32(c, 0);
	m.cold = c.len;
	return !c.oflow;
}
//the functions' branches , but for those to a table's words
static bool bodies(an_mod& m)
{
	cbuf& c = m.c;
	const nir_conv none_ = {};
	struct miss
	{
		u32 pc, at, cv;//pc : a function that isn't here , or a body's number
	};
	avec<miss> ms = { 0, 0, 0 }, th = { 0, 0, 0 };
	bool ok = true;
	for (m.nfill = 0; m.nfill < m.rel.n && ok; m.nfill++)
	{
		const an_rel& r = m.rel[m.nfill];
		u32 to = 0;
		if (r.kind == ANR_TABLE)
			continue;
		if (r.kind == ANR_STUB)
			to = m.stub[r.to];
		//(only a side block's)
		else if (r.kind == ANR_ENT)
			break;
		else
		{
			s32 k = an_body(m, r.to, r.var);
			//(a variant that isn't there : what all of them can do)
			k = k < 0 ? an_body(m, r.to, 0) : k;
			const nir_conv a = m.cv[r.cv];
			//(an lr only the caller's map says : not to one that wants it)
			if (k >= 0 && !m.fn[(u32)k].nosp && !(an_told(a) && !an_told(m.fn[(u32)k].fr.cv)))
			{
				//(a variant has no way in of that kind : one for this call)
				to = cv_same(a, m.fn[(u32)k].fr.cv) ? m.fn[(u32)k].at : cv_same(a, none_) && !m.fn[(u32)k].var && !junked(m.fn[(u32)k]) ? m.fn[(u32)k].std
				                                                                                                                        : 0;
				for (u32 j = 0; j < th.n && !to; j++)
					to = th[j].pc == (u32)k && th[j].cv == r.cv ? th[j].at : 0;
				if (!to)
				{
					u32 b;
					to = an_thunk(m, a, (u32)k, &b);
					av_add(th) = miss{ (u32)k, to, r.cv };
				}
			}
			for (u32 j = 0; j < ms.n && !to; j++)
				to = ms[j].pc == r.to && ms[j].cv == r.cv ? ms[j].at : 0;
			if (!to)
			{
				to = c.len;
				av_add(ms) = miss{ r.to, to, r.cv };
				if (floats(a.in, a.ni))
					late(m);
				args_ctx(c, a);
				//(1 : who the dispatcher entered goes by the lr it was given , the context has an older one)
				a_movk(c, A32_IP, r.to | (u32)an_told(a));
				a_b(c, c.at + m.none);
			}
		}
		ok = patch(c, r.at, to);
	}
	ok = ok && m.nfill == m.rel.n;
	av_free(ms);
	av_free(th);
	return ok;
}
//the ways in and the side blocks : what the dispatcher finds by a line in ENTR waits for it , the rest (a side block behind a way's tests , the
//way from side blocks to a function) comes along with who goes there
static void pool(an_mod& m, u32 lo, u32 hi)
{
	//constants among a piece's instructions : who loads one is in front of it
	avec<u32> k = { 0, 0, 0 };
	for (u32 a = lo; a < hi; a += 4)
	{
		if (std::find(k.p, k.p + k.n, a) != k.p + k.n)
		{
			an_reloc* const r = m.relo.n ? &m.relo[m.relo.n - 1] : 0;
			if (r && r->kind == AFR_POOL && r->at + 4 * r->v == a)
				r->v++;
			else
				av_add(m.relo) = an_reloc{ a, AFR_POOL, 1 };
			continue;
		}
		//ldr , vldr off pc
		const u32 w = cb_get32(m.c, a), v = (w & 0x0E000F00) == 0x0C000B00 ? 2 : 1;
		const bool f = (w & 0x0F3F0E00) == 0x0D1F0A00;
		if (!f && (w & 0x0F7F0000) != 0x051F0000)
			continue;
		const u32 o = f ? (w & 0xFF) * 4 : w & 0xFFF, at = w >> 23 & 1 ? a + 8 + o : a + 8 - o;
		for (u32 i = 0; i < v; i++)
			av_add(k) = at + 4 * i;
	}
	av_free(k);
}
static bool cold(an_mod& m)
{
	cbuf& c = m.c;
	struct to_fn
	{
		u32 pc, at;
	};
	avec<to_fn> sd = { 0, 0, 0 };
	if (!an_ents(m))
		return false;
	bool ok = true;
	for (; m.nfill < m.rel.n && ok; m.nfill++)
	{
		const an_rel& r = m.rel[m.nfill];
		if (r.kind == ANR_STUB)
		{
			ok = patch(c, r.at, m.stub[r.to]);
			continue;
		}
		const an_ent* const e = r.kind == ANR_ENT ? an_entry(m, r.to) : 0;
		if (!e)
			break;
		u32 to = e->fl & AFE_STD ? 0 : e->at;
		for (u32 j = 0; j < sd.n && !to; j++)
			to = sd[j].pc == r.to ? sd[j].at : 0;
		if (!to)
		{
			//(it goes back to where the guest's lr says , as if the dispatcher had put it there)
			to = c.len;
			av_add(sd) = to_fn{ r.to, to };
			a_ldr(c, A32_IP, A32_BASE, a32_cofs(slot_inf(S_LR).ofs));
			a_bic(c, A32_IP, A32_IP, a_imm(3));
			a_str(c, A32_IP, A_SP, 0);
			a_b(c, c.at + e->at);
		}
		ok = patch(c, r.at, to);
	}
	ok = ok && m.nfill == m.rel.n;
	m.wait.n = 0;
	for (u32 i = 0; i < m.ent.n; i++)
		if (!(m.ent[i].fl & AFE_STD))
			av_add(m.wait) = af_wait{ m.ent[i].at, m.ent[i].gpc };
	for (u32 i = 0; i < m.part.n; i++)
		if (const an_ent* const e = an_entry(m, m.part[i].pc); !e || e->at != m.part[i].at)
			av_add(m.wait) = af_wait{ m.part[i].at, 0 };
	for (u32 i = 0; i < sd.n; i++)
		av_add(m.wait) = af_wait{ sd[i].at, 0 };
	std::sort(m.wait.p, m.wait.p + m.wait.n, [](const af_wait& a, const af_wait& b) { return a.at < b.at; });
	av_free(sd);
	for (u32 i = 0; i < m.wait.n; i++)
		pool(m, m.wait[i].at, i + 1 < m.wait.n ? m.wait[i + 1].at : c.len);
	return ok;
}
bool an_link(an_mod& m, u32 lo, u32 n)
{
	cbuf& c = m.c;
	range(&lo, &n);
	if (m.cold && (m.lo != lo || m.n != n))
	{
		snprintf(m.why, sizeof(m.why), "two ranges of code , %08X + %X and %08X + %X", m.lo, 4 * m.n, lo, 4 * n);
		return false;
	}
	const bool all = (m.cold || an_base(m, lo, n)) && cold(m);
	if (m.why[0])
		return false;
	std::sort(m.site.p, m.site.p + m.site.n, [](const an_site& a, const an_site& b) { return a.at < b.at; });
	std::sort(m.relo.p, m.relo.p + m.relo.n, [](const an_reloc& a, const an_reloc& b) { return a.at < b.at; });
	//(ANT_TIME has no record of what was charged)
	for (u32 i = 0; i < m.site.n && all; i++)
		if (const an_site& s = m.site[i]; s.kind == ANS_TIME && (s.rem || an_charged(c.p + s.at) != s.n))
		{
			snprintf(m.why, sizeof(m.why), "the look at the time at +%X : %u cycles by its code , not %u", s.at, an_charged(c.p + s.at), s.n);
			return false;
		}
	static u32 made;
	m.made = ++made;
	m.linked = all && !c.oflow;
	char e[256];
	if (m.linked && jit_debug.validate && !av_image(m, c.p, 0, e, sizeof(e)))
	{
		printf("aot: the linked code : %s\n", e);
		m.linked = false;
	}
	return m.linked;
}

//---- its size ----
u32 an_data(const an_mod& m)
{
	u32 n = 12 * m.site.n + 8 * m.relo.n;
	n += 12 * m.res.n + 4 * m.tw.n + 12 * m.hst.n + 4 * m.hs.n;
	for (u32 i = 0; i < m.sm.n;)
	{
		const u32 e = i + 1 + (u32)m.sm[i];
		//(its length)
		n += 4;
		for (i++; i < e;)
		{
			const u32 k = sm_words(sm_kind(m.sm[i]));
			n += 4 * k;
			i += k;
		}
	}
	return n;
}
