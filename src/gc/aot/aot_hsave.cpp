//guest saves become host saves (aot_hsave.h)
#include "aot_hsave.h"
#include "aot_flow.h"
#include "aot_hle.h"
#include "aot_opt.h"
#include <algorithm>
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/spr.h"
#undef spr
#undef lr
#undef ctr
#include "gc/jit/passes.h"
#include "gc/jit/hreg.h"
#include "gc/jit/ra.h"
#include "gc/mem/gmem.h"

//---- which ----
static u32 slot_of_save(const aot_save& x, u32 lane)
{
	return x.k != ASK_REG ? (lane ? S_PS1 : S_PS0) + x.r : x.r == 32 ? (u32)S_LR
	                                                                 : S_GPR + x.r;
}
//(a psq_st has the double's place , rounded , in its first word : that one isn't what comes back)
static bool in_save(const aot_save& x, u32 slot, s32* at)
{
	const u32 l = x.k == ASK_PS;
	*at = (s32)x.at + 4 * (s32)l;
	return slot_of_save(x, l) == slot;
}
u32 aot_hs_find(const aot_prog& p, u32 fn, u32 slot)
{
	const aot_fn& f = p.fn[fn];
	for (u32 k = 0; k < f.nh; k++)
		if (p.hs[f.h0 + k].slot == slot)
			return k;
	return AOT_NONE;
}
//---- where ----
struct hst
{
	u64 own, open, all;//open on some way here , on all
	bool on;
};
static struct
{
	const aot_prog* p;
	u32 fn;
	avec<aot_hpt> pt;
	avec<hst> in;
	u64 bad;//what isn't as it has to be
	sset ret;
	avec<u32> back;//mtlrs that bring the entry's back
} H = { 0, AOT_NONE, { 0, 0, 0 }, { 0, 0, 0 }, 0, { { 0, 0 } }, { 0, 0, 0 } };
void aot_hs_drop()
{
	H.p = 0;
	H.fn = AOT_NONE;
}
static u32 bit_of(const gisa::regset& r, u32 s)
{
	return s == S_LR ? (r.xs & gisa::XS_LR) != 0 : (s < S_PS0 ? r.gprs >> s : s < S_PS1 ? r.fps0 >> (s - S_PS0)
	                                                                                    : r.fps1 >> (s - S_PS1)) &
	                                               1;
}
//the insn at pc . lr is back w/ the mtlr (H.back)
static void step(const aot_prog& p, const aot_fn& f, u32 pc, hst& s)
{
	const u32 w = g_fetch32(pc), g = gisa::decode(w);
	const gisa::defuse d = gisa::ud(g, w);
	for (u32 k = 0; k < f.nh; k++)
	{
		const u64 m = 1ull << k;
		const u32 sl = p.hs[f.h0 + k].slot;
		if (g < gisa::GOP_INVALID && bit_of(d.def, sl))
			s.own |= m;
		for (u32 i = 0; i < H.back.n && sl == S_LR; i++)
			s.own &= H.back[i] == pc ? ~m : ~0ull;
		H.bad |= s.own & ~s.all & m;
		for (u32 i = f.fa.v0; i < f.fa.v0 + f.fa.nv; i++)
		{
			const aot_save& x = p.sv[i];
			s32 at;
			if (x.pc != pc || !in_save(x, sl, &at))
				continue;
			if (!(x.fl & ASV_LD))
			{
				H.bad |= s.own & m;
				s.open |= m;
				s.all |= m;
				continue;
			}
			H.bad |= ~s.all & m;
			s.own &= sl == S_LR ? ~0ull : ~m;
		}
	}
}
static void call(const aot_prog& p, const aot_fn& f, const aot_site& t, hst& s)
{
	aot_seff e;
	const bool ok = aot_site_eff(p, t, &e);
	for (u32 k = 0; k < f.nh; k++)
		if (!ok || !ss_has(e.pres, p.hs[f.h0 + k].slot))
		{
			s.own |= 1ull << k;
			H.bad |= ~s.all & 1ull << k;
		}
}
static void flow(const aot_prog& p, u32 fn)
{
	const aot_fn& f = p.fn[fn];
	H.p = &p;
	H.fn = fn;
	H.pt.n = 0;
	H.in.n = 0;
	for (u32 b = 0; b < f.nb; b++)
		av_add(H.in) = hst{ 0, 0, ~0ull, false };
	if (!f.nb)
		return;
	H.in[0] = hst{ 0, 0, 0, true };
	const auto run = [&](u32 b, bool rec) {
		const aot_blk& k = p.blk[f.b0 + b];
		hst s = H.in[b];
		for (u32 i = 0; i < k.ng; i++)
		{
			const u32 pc = k.pc + 4 * i;
			if (rec)
			{
				aot_hpt& x = av_add(H.pt);
				x = { pc, s.own, s.open, 0, false, false, false, 0 };
				const u32 l = aot_hs_find(p, fn, S_LR), w = g_fetch32(pc);
				if (l != AOT_NONE && i + 1 == k.ng && k.site != AOT_NONE && (w & 1))
					x.own |= 1ull << l;
			}
			step(p, f, pc, s);
		}
		if (k.site != AOT_NONE)
			call(p, f, p.site[k.site], s);
		return s;
	};
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = 0; b < f.nb; b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			if (!H.in[b].on || (k.fl & AB_DEAD))
				continue;
			const hst s = run(b, false);
			const auto to = [&](u32 t) {
				if (t == AOT_NONE)
					return;
				hst& d = H.in[t];
				const hst n = { d.own | s.own, d.open | s.open, d.all & s.all, true };
				ch |= n.own != d.own || n.open != d.open || n.all != d.all || !d.on;
				d = n;
			};
			if (!(k.fl & AB_NO))
				to(k.taken);
			//(a bl comes back)
			if (!(k.fl & AB_YES) || (k.site != AOT_NONE && (p.site[k.site].kind == LE_CALL || p.site[k.site].kind == LE_IND)))
				to(k.fall);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				to(p.tgt[p.jt[k.jt].t0 + j]);
		}
	}
	H.bad = 0;
	for (u32 b = 0; b < f.nb; b++)
		if (H.in[b].on)
			run(b, true);
	std::sort(H.pt.p, H.pt.p + H.pt.n, [](const aot_hpt& a, const aot_hpt& b) { return a.pc < b.pc; });
}
static aot_hpt* pt_at(u32 pc)
{
	aot_hpt *const b = H.pt.p, *const e = b + H.pt.n;
	aot_hpt* const x = std::lower_bound(b, e, pc, [](const aot_hpt& a, u32 v) { return a.pc < v; });
	return x != e && x->pc == pc ? x : 0;
}
//the insn's op is done by C , or may leave for the interpreter : the context has all of the guest's there
static bool wants_all(u32 g, u32 w, const ast& s)
{
	if (g >= gisa::GOP_INVALID)
		return true;
	const gisa::op_desc& d = gisa::desc(g);
	if (d.flags & gisa::F_SPR)
	{
		const u32 n = gisa::spr_num(w);
		return n != SPR_LR && n != SPR_CTR && n != SPR_XER;
	}
	if ((d.mem & gisa::MF_PSQ) && (gisa::ud(g, w).use.xs / gisa::XS_GQR0 & 0xFF & ~(u32)s.kq))
		return true;
	return (d.flags & (gisa::F_PRIV | gisa::F_TRAP | gisa::F_ILL | gisa::F_CACHE | gisa::F_SYNC | gisa::F_TIME)) || (d.mem & (gisa::MF_STR | gisa::MF_RESV | gisa::MF_EC));
}
static bool is_mtlr(u32 g, u32 w)
{
	return g == gisa::GOP_mtspr && gisa::spr_num(w) == SPR_LR;
}
static bool is_lr(const ast& s, u32 r)
{
	return s.r[r].k == AV_ENTRY && s.r[r].r == 32;
}
static void see_back(void*, aflow&, u32, u32 pc, const aot_site* site, const ast& s)
{
	if (site || !pc)
		return;
	const u32 w = g_fetch32(pc);
	if (is_mtlr(gisa::decode(w), w) && is_lr(s, w >> 21 & 31))
		av_add(H.back) = pc;
}
//r1 , and where the lr of the entry goes besides its place in the frame
static void see(void*, aflow& a, u32, u32 pc, const aot_site* site, const ast& s)
{
	const auto held = [&](const sset& x) {
		for (u32 r = 0; r < 32; r++)
			if (ss_has(x, s_gpr(r)) && is_lr(s, r))
				return true;
		return false;
	};
	if (site)
	{
		if (aot_hpt* x = pt_at(site->pc))
		{
			aot_seff e;
			aot_site_eff(*a.p, *site, &e);
			ss_or(e.in, aot_site_carry(*a.p, *site));
			x->lru |= held(e.in);
		}
		return;
	}
	if (!pc)
	{
		if (held(H.ret))
			H.bad |= 1ull << 63;
		return;
	}
	aot_hpt* const x = pt_at(pc);
	if (!x)
		return;
	x->at = s.r[1].k == AV_SP && !IN_VAR(s.r[1].v);
	x->sp = 0 - (s32)s.r[1].v;
	const u32 w = g_fetch32(pc), g = gisa::decode(w);
	x->all = wants_all(g, w, s);
	for (u32 r = 0; r < 33; r++)
		x->lrs |= (u64)is_lr(s, r) << r;
	if (g >= gisa::GOP_INVALID || is_mtlr(g, w) || w == 0x60000000)
		return;
	sset u = ss_none();
	u.m[0] = gisa::ud(g, w).use.gprs;
	const aot_fn& f = a.p->fn[a.fi];
	for (u32 i = f.fa.v0; i < f.fa.v0 + f.fa.nv; i++)
		if (a.p->sv[i].pc == pc && a.p->sv[i].r == 32)
			return;
	x->lru |= held(u);
}
static void places(const aot_prog& p, u32 fn)
{
	static aflow a;
	H.back.n = 0;
	if (p.fn[fn].nb)
	{
		aflow_run(a, const_cast<aot_prog&>(p), fn, AFC_FACTS);
		aflow_visit(a, see_back, 0);
	}
	flow(p, fn);
	if (!p.fn[fn].nb)
		return;
	H.ret = p.fn[fn].sum.live_out;
	aflow_visit(a, see, 0);
}
const aot_hpt* aot_hs_at(const aot_prog& p, u32 fn, u32 pc)
{
	if (H.p != &p || H.fn != fn)
		places(p, fn);
	return pt_at(pc);
}

//---- an lr nobody is given ---- (AFN_HLR) a register that holds it may be in a map (VMK_RET) , but not be stored for somebody who
//reads the context , nor meet another value where somebody wants either : there is no word of it
//an fp insn the lifter may leave to the interpreter (--fp exact : any . fast : its cr1 , a paired one w/ hid2 or a gqr unknown)
static bool by_int(const aot_prog& p, u32 g, u32 w)
{
	if (g >= gisa::GOP_INVALID || !(gisa::desc(g).flags & gisa::F_FPU))
		return false;
	const u32 fl = gisa::desc(g).flags, mf = gisa::desc(g).mem;
	const bool mem = (fl & (gisa::F_LOAD | gisa::F_STORE)) != 0, x = (mf & gisa::MF_X) != 0, ps = w >> 26 == 4 || w >> 26 == 56 || w >> 26 == 57 || w >> 26 == 60 || w >> 26 == 61;
	if (!jit_fp_fast || (!mem && (w & 1)))
		return true;
	return ps && (!(p.mtag & MT_PSE) || (mem && (!((p.gqr_ok | p.cfg->gqr_set) >> (w >> (x ? 7 : 12) & 7) & 1) || (!x && !(p.mtag & MT_LSQE)))));
}
static bool told_ok(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	const u64 lr = 1ull << 32, all = 2 * lr - 1, open = 1ull << aot_hs_find(p, i, S_LR);
	static avec<u64> in;
	in.n = 0;
	for (u32 b = 0; b < f.nb; b++)
		av_add(in) = 0;
	bool ok = true;
	const auto at = [&](u32 pc) {
		const aot_hpt* x = pt_at(pc);
		return x ? x->lrs : 0ull;
	};
	const auto of = [&](const sset& x) { return (x.m[0] & (lr - 1)) | (ss_has(x, S_LR) ? lr : 0ull); };
	//live at b's head
	const auto back = [&](u32 b, bool rec) {
		const aot_blk& k = p.blk[f.b0 + b];
		const u32 end = k.pc + 4 * k.ng - 4;
		const u64 he = at(end);
		u64 l = 0;
		const auto to = [&](u32 t, u64 h) {
			l |= t != AOT_NONE ? in[t] : all;
			ok &= !rec || t == AOT_NONE || (p.blk[f.b0 + t].fl & AB_DEAD) || !(h & ~at(p.blk[f.b0 + t].pc) & in[t]);
		};
		if (k.fl & AB_NO)
			to(k.fall, he);
		else if (k.site != AOT_NONE)
		{
			const aot_site& s = p.site[k.site];
			aot_seff e;
			const bool kn = aot_site_eff(p, s, &e), tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
			ss_or(e.in, aot_site_carry(p, s));
			sset chg = s.all && s.nt && kn ? ss_none() : ss_all();
			for (u32 j = 0; j < s.nt; j++)
				ss_or(chg, p.fn[p.tgt[s.t0 + j]].sum.chg);
			if (tail || (k.fl & AB_NORET))
				l = tail ? of(H.ret) : all;
			else
				to(k.fall, he & of(e.pres) & ~lr);
			l &= ~of(e.def);
			ok &= !rec || !(he & (lr - 1) & (of(e.in) | (of(chg) & l)));
			l |= of(e.in);
			if (s.cond && !(k.fl & AB_YES))
				to(k.fall, he);
		}
		else
		{
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				to(p.tgt[p.jt[k.jt].t0 + j], he);
			//(P_gdead has a table's last case go on somewhere)
			l |= k.jt != AOT_NONE ? all : 0ull;
			l |= k.fl & AB_LEAVE ? all : k.fl & AB_RET ? of(H.ret)
			                                           : 0ull;
			//(b . : whoever looks at it there wants all)
			if (k.taken == b && (k.fall == AOT_NONE || (k.fl & AB_YES)))
				l = all;
			if (k.taken != AOT_NONE)
				to(k.taken, he);
			if (k.fall != AOT_NONE && !(k.fl & AB_YES))
				to(k.fall, he);
		}
		for (u32 pc = end; pc >= k.pc; pc -= 4)
		{
			const aot_hpt* x = pt_at(pc);
			const u32 w = g_fetch32(pc), g = gisa::decode(w);
			const bool sees = (x && x->all) || gd_reads_all(p.mtag, g, w);
			ok &= !rec || !x || !sees || !(x->lrs & (x->open & open ? all : lr - 1));
			if (sees)
				l = all;
			else if (w != 0x60000000)
			{
				const gisa::defuse d = gisa::ud(g, w);
				l = (l & ~(d.def.gprs | (d.def.xs & gisa::XS_LR ? lr : 0ull))) | d.use.gprs | (d.use.xs & gisa::XS_LR ? lr : 0ull);
				//(some of them are the interpreter's , its map has every register)
				if (by_int(p, g, w))
					l = all;
			}
		}
		return l;
	};
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
			if (const u64 l = p.blk[f.b0 + b].fl & AB_DEAD ? 0ull : back(b, false); l != in[b])
			{
				in[b] = l;
				ch = true;
			}
	}
	for (u32 b = 0; b < f.nb && ok; b++)
		if (!(p.blk[f.b0 + b].fl & AB_DEAD))
			back(b, true);
	return ok;
}

//---- all of them ----
//r1 at each of its insns is so much from where it was , and back there where it jumps out
static bool sp_all(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	bool wr = false, at = true;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j), g = gisa::decode(w);
			wr |= g >= gisa::GOP_INVALID || (gisa::ud(g, w).def.gprs & 2);
		}
	if (!wr)
		return true;
	aot_hs_at(p, i, 0);
	for (u32 k = 0; k < H.pt.n; k++)
		at &= H.pt[k].at;
	//(a jump out w/ r1 not back : there is no frame of this function then to say how far it is)
	for (u32 b = 0; b < f.nb && at; b++)
	{
		const aot_blk& k = p.blk[f.b0 + b];
		if (k.site == AOT_NONE || (k.fl & AB_DEAD) || (p.site[k.site].kind != LE_TAIL && p.site[k.site].kind != LE_ITAIL))
			continue;
		const aot_hpt* x = pt_at(k.pc + 4 * (k.ng - 1));
		at = !x || !x->sp;
	}
	return at;
}
static void collect(aot_prog& p, u32 i)
{
	aot_fn& f = p.fn[i];
	f.h0 = p.hs.n;
	f.nh = 0;
	f.fl &= ~(u32)(AFN_HLR | AFN_HSP);
	if (!f.nb || !f.fa.ok || (f.fl & (AFN_BIG | AFN_BAD | AFN_HELPER | AFN_CTXSW)))
		return;
	for (u32 b = 0; b < f.nb; b++)
		if (p.blk[f.b0 + b].taken == 0 || p.blk[f.b0 + b].fall == 0)
			return;
	sset no = ss_none(), have = ss_none();
	for (u32 k = f.fa.v0; k < f.fa.v0 + f.fa.nv; k++)
	{
		const aot_save& x = p.sv[k];
		const u32 s = slot_of_save(x, x.k == ASK_PS);
		s32 at;
		in_save(x, s, &at);
		const u32 q = aot_hs_find(p, i, s);
		if ((x.fl & (ASV_PURE | ASV_HELP | ASV_GONE)) != ASV_PURE || !ss_has(f.fa.pres, s) || (s != S_LR && ss_has(f.fa.in, s)) || (q != AOT_NONE && p.hs[f.h0 + q].at != at) || (s == S_LR && !(p.cfg->assume & AA_LR_PAIRED)))
			ss_add(no, s);
		if (!(x.fl & ASV_LD))
			ss_add(have, s);
		if (q == AOT_NONE)
		{
			av_add(p.hs) = aot_hs{ at, (u8)s, x.assumed };
			f.nh++;
		}
	}
	const auto only = [&](sset bad) {
		//(both lanes , or none)
		for (u32 r = 0; r < 32; r++)
			if (ss_has(bad, S_PS0 + r) || ss_has(bad, S_PS1 + r) || (aot_hs_find(p, i, S_PS1 + r) != AOT_NONE && aot_hs_find(p, i, S_PS0 + r) == AOT_NONE))
			{
				ss_add(bad, S_PS0 + r);
				ss_add(bad, S_PS1 + r);
			}
		u32 n = 0;
		for (u32 k = 0; k < f.nh; k++)
			if (const aot_hs x = p.hs[f.h0 + k]; !ss_has(bad, x.slot))
				p.hs[f.h0 + n++] = x;
		p.hs.n = f.h0 + n;
		f.nh = n;
	};
	for (u32 k = 0; k < f.nh; k++)
		if (!ss_has(have, p.hs[f.h0 + k].slot))
			ss_add(no, p.hs[f.h0 + k].slot);
	only(no);
	if (!f.nh)
		return;
	for (bool ch = true; ch && f.nh;)
	{
		aot_hs_drop();
		aot_hs_at(p, i, 0);
		sset bad = ss_none();
		for (u32 k = 0; k < f.nh; k++)
			if (H.bad >> k & 1)
				ss_add(bad, p.hs[f.h0 + k].slot);
		ch = ss_any(bad);
		if (ch)
			only(bad);
	}
	bool lr = aot_hs_find(p, i, S_LR) != AOT_NONE && !(H.bad >> 63);
	for (u32 k = 0; k < H.pt.n; k++)
		lr &= !H.pt[k].lru;
	lr = lr && told_ok(p, i);
	f.fl |= lr ? (u32)AFN_HLR : 0u;
}
void aot_hsaves(aot_prog& p)
{
	p.hs.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
		p.fn[i].h0 = p.fn[i].nh = 0;
	aot_hs_drop();
	if (aot_nopass(p.cfg->nopass) & (ANP_HSAVES | ANP_SUMS))
		return;
	//what a function writes itself , and what is its caller's still at each of its calls
	avec<sset> w, own;
	memset((void*)&w, 0, sizeof(w));
	memset((void*)&own, 0, sizeof(own));
	for (u32 s = 0; s < p.site.n; s++)
		av_add(own) = ss_none();
	for (u32 i = 0; i < p.fn.n; i++)
	{
		collect(p, i);
		if (p.fn[i].nb && !(p.fn[i].fl & (AFN_BIG | AFN_BAD)) && !sp_all(p, i))
		{
			p.fn[i].fl = (p.fn[i].fl & ~(u32)AFN_HLR) | AFN_HSP;
			p.hs.n = p.fn[i].h0;
			p.fn[i].nh = 0;
		}
		const aot_fn& f = p.fn[i];
		sset x = ss_none(), mine = ss_none();
		for (u32 k = 0; k < f.nh; k++)
			ss_add(mine, p.hs[f.h0 + k].slot);
		for (u32 b = 0; b < f.nb; b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			for (u32 j = 0; j < k.ng && !(k.fl & AB_DEAD); j++)
			{
				sset u, d = ss_all();
				const u32 q = g_fetch32(k.pc + 4 * j), g = gisa::decode(q);
				if (g < gisa::GOP_INVALID && !(gisa::desc(g).flags & (gisa::F_TRAP | gisa::F_ILL)) && g != gisa::GOP_rfi)
				{
					aot_use_def(p, g, q, &u, &d);
					//(a bit of a field is all of it)
					for (u32 c = 0; c < 8; c++)
						if (gisa::ud(g, q).def.crbits >> (28 - 4 * c) & 15)
							ss_add(d, S_CR + c);
				}
				ss_or(x, d);
			}
			if (k.site == AOT_NONE || !f.nh)
				continue;
			if (const aot_hpt* t = aot_hs_at(p, i, k.pc + 4 * k.ng - 4))
				for (u32 q = 0; q < f.nh; q++)
					if (t->own >> q & 1)
						ss_add(own[k.site], p.hs[f.h0 + q].slot);
		}
		ss_andn(x, mine);
		av_add(w) = x;
	}
	//up the calls
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 o = 0; o < p.order.n; o++)
		{
			const aot_fn& f = p.fn[p.order[o]];
			sset x = w[p.order[o]];
			for (u32 k = 0; k < f.ns; k++)
			{
				const aot_site& s = p.site[f.s0 + k];
				sset c = ss_none();
				if (const aot_hle* h = aot_hle_all(p, s))
					aot_hle_set(h->out, &c);
				else if (!s.all || !s.nt)
					c = ss_all();
				for (u32 j = 0; j < s.nt && !aot_hle_all(p, s); j++)
				{
					const aot_fn& t = p.fn[p.tgt[s.t0 + j]];
					const aot_cfn* q = aot_config_fn(*p.cfg, t.pc);
					ss_or(c, t.fa.ok && !(q && (q->fl & (ACF_CTXSW | ACF_GIVEN))) ? w[p.tgt[s.t0 + j]] : ss_all());
				}
				ss_andn(c, own[f.s0 + k]);
				ss_or(x, c);
			}
			ch |= !ss_eq(x, w[p.order[o]]);
			w[p.order[o]] = x;
		}
	}
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_fn& f = p.fn[i];
		const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
		if (!f.sum.ok || (c && (c->fl & ACF_GIVEN)) || (f.fl & AFN_CTXSW) || !f.nb)
			continue;
		sset x = w[i];
		ss_or(x, f.sum.out);
		//(never more than before)
		for (u32 k = 0; k < 2; k++)
			f.sum.chg.m[k] &= x.m[k];
		for (u32 k = 0; k < f.nh; k++)
			f.sum.assumed |= p.hs[f.h0 + k].assumed;
	}
	av_free(w);
	av_free(own);
	aot_hs_drop();
}

//---- the lifter ----
u32 aot_hs_skip(const aot_prog& p, u32 fn, u32 pc)
{
	const aot_fact& a = p.fn[fn].fa;
	u32 m = 0;
	for (u32 i = a.v0; i < a.v0 + a.nv && aot_cur.hs; i++)
		if (const aot_save& x = p.sv[i]; x.pc == pc && x.k == ASK_REG && x.r < 32 && aot_hs_find(p, fn, S_GPR + x.r) != AOT_NONE)
			m |= 1u << x.r;
	return m;
}
bool aot_hs_lift(void* u, lctx& L)
{
	const aot_env& v = *(const aot_env*)u;
	const aot_prog& p = *v.p;
	const aot_fact& a = p.fn[v.fn].fa;
	const bool many = L.gop == gisa::GOP_lmw || L.gop == gisa::GOP_stmw;
	const auto ent = [&](u32 s) { return l_emit(L, OP_ld_ent, slot_inf(s).ty, mk_slot(s)); };
	bool did = false;
	for (u32 i = a.v0; i < a.v0 + a.nv; i++)
	{
		const aot_save& x = p.sv[i];
		const u32 s = slot_of_save(x, x.k == ASK_PS);
		if (x.pc != L.gpc || aot_hs_find(p, v.fn, s) == AOT_NONE)
			continue;
		did = true;
		if (!(x.fl & ASV_LD))
			continue;
		l_wr(L, s == S_LR ? (u32)S_GPR + (L.op >> 21 & 31) : s, ent(s));
		//(ps0 as a float , until its own load behind that)
		if (x.k == ASK_PS)
			l_wr(L, S_PS0 + x.r, l_emit(L, OP_fcvt_sd, T_F64, l_emit(L, OP_fcvt_ds, T_F32, ent(S_PS0 + x.r))));
	}
	return did && !many;
}

//---- the maps ----
const aot_hpt* aot_hs_site(const nfn& f, u32 id, u32 gpc)
{
	const aot_prog* p = aot_cur.p;
	if (!p)
		return 0;
	const u32 gi = f.gidx[id];
	//(in a function that is part of this one : as at the call)
	if (gi < f.ng && aot_inlined(gi))
		return aot_hs_at(*p, aot_cur.fn, aot_call_pc(f, gi));
	const aot_hpt* x = h_was(f.n[id].op) == OP_h_ret || f.n[id].op == OP_ret ? 0 : aot_hs_at(*p, aot_cur.fn, gpc);
	return x ? x : aot_hs_at(*p, aot_cur.fn, gi < f.ng ? f.g[gi].gpc : f.pc0);
}
static void hsave_run(nfn& f, const jit_profile&)
{
	const aot_prog& p = *aot_cur.p;
	const aot_fn& fn = p.fn[aot_cur.fn];
	static opnd rep[NIR_MAXN];
	u16 v[NIR_HS];
	f.fr.nh = (u8)fn.nh;
	for (u32 k = 0; k < fn.nh; k++)
	{
		f.fr.hs[k] = { p.hs[fn.h0 + k].at, p.hs[fn.h0 + k].slot };
		aot_cur.assumed |= p.hs[fn.h0 + k].assumed;
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		for (u32 k = 0; k < fn.nh && !b; k++)
		{
			const u32 s = f.fr.hs[k].slot;
			v[k] = nb_add(f, OP_ld_slot, slot_inf(s).ty, mk_slot(s), 0, 0, s == S_LR ? AOT_LRIN : 0, NIR_NOGI);
		}
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			const u16 id = f.seq[i];
			const irn& n = f.n[id];
			rep[id] = 0;
			if (n.op == OP_ld_ent)
			{
				rep[id] = mk_val(v[aot_hs_find(p, aot_cur.fn, slot_of(n.a[0]))], 0);
				continue;
			}
			nb_keep(f, id);
			if (!(kOps[n.op].fl & (OF_EXIT | OF_SYNC)) || n.op == OP_ret)
				continue;
			//(before the insn or behind it : one more word is only one more)
			const u32 pc = aot_call_pc(f, f.gidx[id]);
			u64 open = 0;
			for (u32 q : { pc, pc + 4, f.aux[id] })
				if (const aot_hpt* x = aot_hs_at(p, aot_cur.fn, q))
					open |= x->open;
			if (!open)
				continue;
			const u32 l = f.vmap[id], n0 = l == NIR_NOSMAP ? 0 : list_len(f, l), nl = n0 + (u32)__builtin_popcountll(open);
			if (f.npool + nl + 1 > f.maxpool)
			{
				f.oflow = 1;
				break;
			}
			const u16 at = nir_pool(f, nl);
			for (u32 k = 0; k < n0; k++)
				nir_pool(f, f.pool[l + 1 + k]);
			for (u64 m = open; m; m &= m - 1)
			{
				const u32 k = (u32)__builtin_ctzll(m), s = f.fr.hs[k].slot;
				nir_pool(f, vm_ent(S_MEM + s, s == S_LR ? VMK_RET : VMK_VAL, s == S_LR ? 0 : mk_val(v[k], 0)));
			}
			f.vmap[id] = at;
		}
	}
	nb_end(f);
	const auto to = [&](opnd& o) {
		if (okind(o) == K_VAL && val_id(o) < NIR_MAXN && f.n[val_id(o)].op == OP_ld_ent)
			o = rep[val_id(o)];
	};
	for (u32 i = 0; i < f.nseq && !f.oflow; i++)
	{
		irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			to(n.a[k]);
		nir_lists(f, f.seq[i], to);
	}
}
const jit_pass P_hsave = { "hsave", hsave_run, P_MIR | P_SSA, 0, P_USES };

//what the context has of the saved slots : what it had at entry (1) , or not
static void hback_run(nfn& f, const jit_profile&)
{
	if (!f.fr.nh)
		return;
	cfg_build(f);
	static u64 in[NIR_MAXB];
	u32 ld[NIR_HS];
	for (u32 k = 0; k < f.fr.nh; k++)
		ld[k] = NIR_NOGI;
	const auto step = [&](u32 id, u64* s) {
		const irn& n = f.n[id];
		const bool st = n.op == OP_h_stctx;
		bool same = false;
		const ir_eff* e = st ? 0 : nir_known_eff(f, id);
		for (u32 k = 0; k < f.fr.nh; k++)
		{
			const u32 x = f.fr.hs[k].slot;
			if (st && slot_of(n.a[0]) == x)
			{
				const bool back = okind(n.a[1]) == K_VAL && val_id(n.a[1]) == ld[k];
				same = back && (*s >> k & 1);
				*s = back ? *s | 1ull << k : *s & ~(1ull << k);
			}
			else if (e ? !(kOps[n.op].fl & OF_TERM) && (ss_has(e->out, x) || ss_has(e->chg, x)) : !st && n.op != OP_h_chk_npc && ra_gwrite(n.op))
				*s &= ~(1ull << k);
		}
		return same;
	};
	//(what is loaded before anybody has written it)
	u64 s0 = ~0ull;
	for (u32 i = blk_beg(f, 0); i < blk_lim(f, 0); i++)
	{
		for (u32 k = 0; k < f.fr.nh; k++)
			if (const irn& n = f.n[f.seq[i]]; n.op == OP_h_ldctx && slot_of(n.a[0]) == f.fr.hs[k].slot && ld[k] == NIR_NOGI && (s0 >> k & 1))
				ld[k] = f.seq[i];
		step(f.seq[i], &s0);
	}
	for (u32 b = 0; b < f.nb; b++)
		in[b] = ~0ull;
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			u64 s = in[b];
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				step(f.seq[i], &s);
			for (u32 t : { (u32)f.b[b].succ[0], (u32)f.b[b].succ[1] })
				if (t != NIR_NOBLK && (in[t] & ~s))
				{
					in[t] &= s;
					ch = true;
				}
		}
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		u64 s = in[b];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!step(f.seq[i], &s) || f.rpoi[b] == NIR_NOBLK)
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}
const jit_pass P_hback = { "hback", hback_run, P_HIR, 0, P_USES };
