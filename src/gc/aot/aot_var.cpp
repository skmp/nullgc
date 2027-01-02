//constants across functions , variants (docs/dynarec/AOT.md , passes 2) . what every caller passes is the function's (down from
//the callers , optimistic , until nothing changes) ; callers that differ get copies of it , one for each set of values worth it .
//"known" is by aot_flow's analysis of the machine code : gprs , gqrs , cr1.eq (varargs : fprs passed or not)
#include "aot_conv.h"
#include "aot_hsave.h"
#include "aot_late.h"
#include "aot_flow.h"
#include "aot_hle.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include <algorithm>

using namespace gisa;

#define CR1EQ 0x02000000u//crbits order
#define VAR_ROUNDS 6//how far constants go on from variant to variant
//only branches decided : 1 / VAR_SHARE of its insns gone at least , or VAR_CALLS calls ; and VAR_LEAST insns gone , each as often
//as it is called
#define VAR_SHARE 4
#define VAR_CALLS 8
#define VAR_LEAST 16
#define VAR_TRY 48//sets looked at per function and round

//---- known values ----
void aot_known_of(const aot_prog& p, u32 i, aconst* c)
{
	const aot_sum& m = p.fn[i].sum;
	memset(c, 0, sizeof(*c));
	for (u32 k = m.k0; k < m.k0 + m.nk; k++)
	{
		const aot_known& n = p.known[k];
		if (n.bit)
		{
			const u32 b = 0x80000000u >> (4 * (n.slot - S_CR) + n.bit - 1);
			c->ck |= b;
			c->cv |= n.val ? b : 0;
		}
		else if (n.slot < 32)
		{
			c->kr |= 1u << n.slot;
			c->r[n.slot] = n.val;
		}
		else if (n.slot >= S_GQR && n.slot < S_GQR + 8)
		{
			c->kq |= 1u << (n.slot - S_GQR);
			c->q[n.slot - S_GQR] = n.val;
		}
		c->assumed |= n.assumed;
	}
}
static bool any(const aconst& c)
{
	return (c.kr | c.kq | c.ck) != 0;
}
static bool same(const aconst& a, const aconst& b)
{
	bool e = a.kr == b.kr && a.kq == b.kq && a.ck == b.ck && a.cv == b.cv;
	for (u32 i = 0; i < 32; i++)
		e &= !(a.kr >> i & 1) || a.r[i] == b.r[i];
	for (u32 i = 0; i < 8; i++)
		e &= !(a.kq >> i & 1) || a.q[i] == b.q[i];
	return e;
}
//all of k holds in s
static bool holds(const aconst& s, const aconst& k)
{
	bool e = !(k.kr & ~s.kr) && !(k.kq & ~s.kq) && !(k.ck & ~s.ck) && !((k.cv ^ s.cv) & k.ck);
	for (u32 i = 0; i < 32; i++)
		e &= !(k.kr >> i & 1) || k.r[i] == s.r[i];
	for (u32 i = 0; i < 8; i++)
		e &= !(k.kq >> i & 1) || k.q[i] == s.q[i];
	return e;
}
static aconst both(const aconst& a, const aconst& b)
{
	aconst c = a;
	for (u32 i = 0; i < 32; i++)
		if (b.kr >> i & 1)
			c.r[i] = b.r[i];
	for (u32 i = 0; i < 8; i++)
		if (b.kq >> i & 1)
			c.q[i] = b.q[i];
	c.kr |= b.kr;
	c.kq |= b.kq;
	c.cv = (c.cv & ~b.ck) | b.cv;
	c.ck |= b.ck;
	c.assumed |= b.assumed;
	return c;
}
static void put(aot_prog& p, const aconst& c, u32* k0, u32* nk)
{
	*k0 = p.known.n;
	for (u32 i = 0; i < 41; i++)
	{
		if (!(i < 32 ? c.kr >> i & 1 : i < 40 ? c.kq >> (i - 32) & 1
		                                      : (c.ck & CR1EQ) != 0))
			continue;
		aot_known& n = av_add(p.known);
		n.slot = (u16)(i < 32 ? s_gpr(i) : i < 40 ? S_GQR + i - 32
		                                          : S_CR + 1);
		n.bit = i == 40 ? 3 : 0;
		n.val = i < 32 ? c.r[i] : i < 40 ? c.q[i - 32]
		                                 : (u32)((c.cv & CR1EQ) != 0);
		n.assumed = c.assumed;
	}
	*nk = p.known.n - *k0;
}

//---- what an insn does w/ constants ----
static bool is_psq(u32 g, u32 w, u32* n)
{
	if (g >= GOP_INVALID || !(desc(g).mem & MF_PSQ))
		return false;
	*n = field(g, K_i, w) & 7;
	return true;
}
//a branch that asks a cr bit alone
static bool on_crb(u32 g, u32 w, u32* n)
{
	*n = w >> 16 & 31;
	return (g == GOP_bcx || g == GOP_bclrx || g == GOP_bcctrx) && (w >> 21 & 0x14) == 4;
}
struct cnt
{
	u32 ni;//that may run
	u32 psq, psqn, gp, mmio, ram, br, ptr;//psq w/ a known gqr , all ; accesses at known addresses ; branches decided ; others
};
struct cntr
{
	const aot_prog* p;
	cnt c;
	u32 why[AY_COUNT];//psq w/o
	u32 pt[AY_COUNT];//stores at unknown addresses , not the frame's : where the address comes from
	u32 pp[AY_COUNT];//.. two or more in a row to the same place (what writes to the gather pipe look like)
	u32 lb, la, ln, lw;//(the last one : block , insn's base , disp)
};
static void count_v(void* u, aflow& f, u32 bi, u32 pc, const aot_site* site, const ast& s)
{
	cntr& x = *(cntr*)u;
	if (site || !pc)
		return;
	const u32 w = g_fetch32(pc), g = decode(w);
	u32 n;
	x.c.ni++;
	if (g >= GOP_INVALID)
		return;
	if (on_crb(g, w, &n))
		x.c.br += s.ck >> (31 - n) & 1;
	const op_desc& o = desc(g);
	if (!o.mem || (o.mem & MF_CL))
		return;
	const bool ps = is_psq(g, w, &n);
	if (ps)
	{
		x.c.psqn++;
		if (s.kq >> n & 1)
			x.c.psq++;
		else
			x.why[s.qy[n]]++;
	}
	aval ea;
	const u32 k = aflow_mem(s, w, g, &ea), a = w >> 16 & 31, b = w >> 11 & 31;
	x.c.gp += k == AMC_GPIPE;
	x.c.mmio += k == AMC_MMIO;
	x.c.ram += k == AMC_GLOBAL || k == AMC_SDA;
	if (k != AMC_PTR)
		return;
	x.c.ptr++;
	if (!(o.flags & F_STORE))
		return;
	const u32 r = a && s.r[a].k != AV_CONST ? a : b;
	const u32 y = s.r[r].k == AV_ENTRY ? (u32)AY_ENTRY : s.r[r].k == AV_ANY ? s.ry[r]
	                                                                        : (u32)AY_OTHER;
	x.pt[y]++;
	//(the same registers and place as the store before it in the block , nothing wrote the base in between)
	const u32 at = o.mem & MF_X ? 0x10000 | b : has(g, K_d12) ? field(g, K_d12, w) & 0xFFFF
	                                                          : w & 0xFFFF;
	bool rep = x.ln && x.lb == bi && x.la == a && x.lw == at && !(o.mem & MF_UPD);
	for (u32 q = x.ln; rep && q < pc; q += 4)
	{
		const u32 v = g_fetch32(q);
		rep = !(ud(decode(v), v).def.gprs & (1u << a | (o.mem & MF_X ? 1u << b : 0u)));
	}
	x.pp[y] += rep;
	x.lb = bi;
	x.la = a;
	x.lw = at;
	x.ln = pc;
}
//fn[i] w/ what e says at its entry
static u32 run(aot_prog& p, aflow& f, u32 i, const aconst* e)
{
	f.ent = e;
	aflow_run(f, p, i, AFC_FACTS);
	return aflow_assumed();
}
static cnt count(aot_prog& p, u32 i, const aconst& e, cntr* all = 0)
{
	static aflow f;
	cntr x;
	memset(&x, 0, sizeof(x));
	run(p, f, i, &e);
	aflow_visit(f, count_v, &x);
	for (u32 k = 0; k < (offsetof(cntr, lb) - offsetof(cntr, c)) / 4 && all; k++)
		((u32*)&all->c)[k] += ((const u32*)&x.c)[k];
	return x.c;
}

//---- gqrs , functions as a whole ---- who writes them (bringing a context back isn't : os_transparent) , what they are after it
struct gqv
{
	aot_prog* p;
	u32 wr, kq, q[8];
	bool sys, any;
	u32 nv[8], v[8];//values written other than 0 : how many , one
	bool odd[8];//.. one nobody knows
};
static void gq_v(void* u, aflow& f, u32 bi, u32 pc, const aot_site* site, const ast& s)
{
	gqv& x = *(gqv*)u;
	if (site)
		return;
	if (!pc)
	{
		for (u32 n = 0; n < 8; n++)
			if (x.any && s.q[n] != x.q[n])
				x.kq &= ~(1u << n);
		x.kq &= s.kq;
		if (!x.any)
			memcpy(x.q, s.q, sizeof(x.q));
		x.any = true;
		return;
	}
	const u32 w = g_fetch32(pc), n = spr_num(w) - 912;
	if (decode(w) != GOP_mtspr || n >= 8)
		return;
	const aval& v = s.r[w >> 21 & 31];
	if (v.k == AV_CONST ? v.v != 0 : !x.sys)
	{
		x.odd[n] |= v.k != AV_CONST;
		if (v.k == AV_CONST && (!x.nv[n] || x.v[n] != v.v))
		{
			x.nv[n]++;
			x.v[n] = v.v;
		}
	}
	if (v.k == AV_CONST || !x.sys)
		x.wr |= 1u << n;
}
static u32 dom[8], domn[8];//the only value besides 0 anybody writes (domn 1) ; 2 : several , or unknown ones
static void gqrs(aot_prog& p)
{
	const u32 need = AA_CODE_COMPLETE | AA_OS_TRANSPARENT;
	static aflow f;
	gqv x;
	memset(&x, 0, sizeof(x));
	x.p = &p;
	p.gq_ok = false;
	p.gq_wr = 0xFF;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		p.fn[i].qw = 0xFF;
		p.fn[i].qr = 0;
	}
	for (u32 n = 0; n < 8; n++)
		domn[n] = 2;
	if ((p.cfg->assume & need) != need)
		return;
	aconst none;
	memset(&none, 0, sizeof(none));
	u32 all = 0;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_fn& c = p.fn[i];
		bool wr = false;
		c.qw = 0;
		for (u32 b = 0; b < c.nb && !wr; b++)
			for (u32 j = 0; j < p.blk[c.b0 + b].ng; j++)
			{
				const u32 w = g_fetch32(p.blk[c.b0 + b].pc + 4 * j);
				wr |= decode(w) == GOP_mtspr && spr_num(w) - 912 < 8;
			}
		if (!wr)
			continue;
		x.sys = (c.fl & AFN_CTXSW) || aot_is_sys(p, c);
		x.wr = 0;
		run(p, f, i, &none);
		aflow_visit(f, gq_v, &x);
		c.qw = (u8)x.wr;
		all |= x.wr;
	}
	for (u32 n = 0; n < 8; n++)
	{
		domn[n] = x.odd[n] || x.nv[n] > 1 ? 2 : x.nv[n];
		dom[n] = x.v[n];
	}
	//w/ what they call . whom nobody knows : what anybody writes
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 o = 0; o < p.order.n; o++)
		{
			aot_fn& c = p.fn[p.order[o]];
			u32 m = c.qw;
			for (u32 k = 0; k < c.ns; k++)
			{
				const aot_site& s = p.site[c.s0 + k];
				m |= s.all && s.nt ? 0 : all;
				for (u32 j = 0; j < s.nt; j++)
					m |= p.fn[p.tgt[s.t0 + j]].qw;
			}
			for (u32 b = 0; b < c.nb; b++)
				m |= p.blk[c.b0 + b].jt == AOT_NONE && (p.blk[c.b0 + b].fl & AB_LEAVE) ? all : 0;
			ch |= m != c.qw;
			c.qw = (u8)m;
		}
	}
	p.gq_ok = true;
	p.gq_wr = (u8)all;
	for (u32 o = 0; o < p.order.n; o++)
	{
		aot_fn& c = p.fn[p.order[o]];
		if (!c.qw || (c.fl & AFN_CTXSW) || !c.fa.ok || !(c.fl & AFN_BAL))
			continue;
		x.any = false;
		x.kq = 0xFF;
		run(p, f, p.order[o], &none);
		aflow_visit(f, gq_v, &x);
		c.qr = x.any ? (u8)x.kq : 0;
		memcpy(c.qv, x.q, sizeof(c.qv));
	}
}

//---- where a constant at entry would matter ---- backward : the base of an access , a compare a branch asks , a psq's gqr ,
//through moves and simple arithmetic , and through calls
struct dem
{
	u32 adr, cmp, gq, crb;
};
static avec<dem> W;//per function , at entry
static avec<dem> DB;
static bool simple(u32 g)
{
	switch (g)
	{
	case GOP_addi:
	case GOP_addis:
	case GOP_addic:
	case GOP_addic_dot:
	case GOP_addx:
	case GOP_subfx:
	case GOP_ori:
	case GOP_oris:
	case GOP_xori:
	case GOP_xoris:
	case GOP_orx:
	case GOP_rlwinmx:
		return true;
	}
	return false;
}
static void dem_insn(dem& d, u32 w, u32 g)
{
	if (g >= GOP_INVALID)
		return;
	const defuse u = ud(g, w);
	const op_desc& o = desc(g);
	const dem was = d;
	u32 n;
	d.adr &= ~u.def.gprs;
	d.cmp &= ~u.def.gprs;
	d.crb &= ~u.def.crbits;
	if (simple(g))
	{
		d.adr |= was.adr & u.def.gprs ? u.use.gprs : 0;
		d.cmp |= (was.cmp & u.def.gprs) || (was.crb & u.def.crbits) ? u.use.gprs : 0;
	}
	else if (g == GOP_cmpi || g == GOP_cmpli || g == GOP_cmp || g == GOP_cmpl)
		d.cmp |= was.crb & u.def.crbits ? u.use.gprs : 0;
	else if (!(o.flags & F_BRANCH) && !o.mem && u.use.crbits && u.def.crbits && !u.use.gprs && !u.def.gprs)
		d.crb |= was.crb & u.def.crbits ? u.use.crbits : 0;
	else if (g == GOP_mtspr && (n = spr_num(w) - 912) < 8)
	{
		d.cmp |= was.gq >> n & 1 ? u.use.gprs : 0;
		d.gq &= ~(1u << n);
	}
	else if (on_crb(g, w, &n))
		d.crb |= 0x80000000u >> n;
	if (!o.mem || (o.mem & MF_CL))
		return;
	if (is_psq(g, w, &n))
		d.gq |= 1u << n;
	d.adr |= ((o.mem & MF_UPD) || (w >> 16 & 31) ? 1u << (w >> 16 & 31) : 0) | (o.mem & MF_X ? 1u << (w >> 11 & 31) : 0);
}
static void dem_or(dem& a, const dem& b)
{
	a.adr |= b.adr;
	a.cmp |= b.cmp;
	a.gq |= b.gq;
	a.crb |= b.crb;
}
static dem demand(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	dem z = { 0, 0, 0, 0 };
	while (DB.n < f.nb)
		av_add(DB);
	for (u32 b = 0; b < f.nb; b++)
		DB[b] = z;
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			dem d = z;
			if (k.fall != AOT_NONE)
				d = DB[k.fall];
			if (k.site != AOT_NONE)
			{
				const aot_site& s = p.site[k.site];
				aot_seff e;
				const bool ok = aot_site_eff(p, s, &e);
				dem c = d;
				if (!ok)
					e.pres = ss_none();
				d.adr &= (u32)e.pres.m[0];
				d.cmp &= (u32)e.pres.m[0];
				for (u32 q = 0; q < 8; q++)
					d.crb &= ss_has(e.pres, S_CR + q) ? ~0u : ~(15u << (28 - 4 * q));
				for (u32 j = 0; j < s.nt; j++)
					dem_or(d, W[p.tgt[s.t0 + j]]);
				d.gq |= c.gq;
				if (s.cond)
					dem_or(d, c);
			}
			if (k.taken != AOT_NONE)
				dem_or(d, DB[k.taken]);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				dem_or(d, DB[p.tgt[p.jt[k.jt].t0 + j]]);
			for (u32 j = k.ng; j-- > 0;)
			{
				const u32 w = g_fetch32(k.pc + 4 * j);
				dem_insn(d, w, decode(w));
			}
			ch |= memcmp(&d, &DB[b], sizeof(d)) != 0;
			DB[b] = d;
		}
	}
	return f.nb ? DB[0] : z;
}
static void demands(const aot_prog& p)
{
	W.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
		av_add(W);
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 o = 0; o < p.order.n; o++)
		{
			const u32 i = p.order[o];
			dem d = demand(p, i);
			d.adr &= (u32)p.fn[i].fa.in.m[0];
			d.cmp &= (u32)p.fn[i].fa.in.m[0];
			d.crb &= CR1EQ;
			const bool c = memcmp(&d, &W[i], sizeof(d)) != 0;
			W[i] = d;
			ch |= c && (p.fn[i].fl & AFN_REC);
		}
	}
}

//---- how often ---- loops : back edges of a walk from the entry , what gets to their ends without the head
static avec<u8> dep;
u32 aot_loop_w(u32 b)
{
	return b < dep.n ? 1u << (3 * dep[b]) : 1;
}
void aot_depths(const aot_prog& p, u32 i)
{
	const aot_fn& f = p.fn[i];
	struct ent
	{
		u32 b, k;
	};
	static avec<ent> st;
	static avec<u32> back, wl;
	static avec<u8> on;
	dep.n = on.n = st.n = back.n = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		av_add(dep);
		av_add(on);
	}
	const auto suc = [&](u32 b, u32 k) {//AOT_NONE - 1 : no more
		const aot_blk& x = p.blk[f.b0 + b];
		if (k < 2)
			return k ? x.fall : x.taken;
		return x.jt != AOT_NONE && k - 2 < p.jt[x.jt].nt ? p.tgt[p.jt[x.jt].t0 + k - 2] : AOT_NONE - 1;
	};
	if (!f.nb)
		return;
	av_add(st);
	on[0] = 1;
	while (st.n)
	{
		ent& e = st[st.n - 1];
		const u32 b = e.b, t = suc(b, e.k++);
		if (t == AOT_NONE - 1)
		{
			on[b] = 2;
			st.n--;
		}
		else if (t != AOT_NONE && on[t] == 1)
		{
			av_add(back) = b;
			av_add(back) = t;
		}
		else if (t != AOT_NONE && !on[t])
		{
			on[t] = 1;
			av_add(st).b = t;
		}
	}
	//(a head once , w/ all its back edges)
	for (u32 k = 0; k < back.n; k += 2)
	{
		const u32 h = back[k + 1];
		bool first = true;
		for (u32 j = 0; j < k; j += 2)
			first &= back[j + 1] != h;
		if (!first)
			continue;
		memset(on.p, 0, on.n);
		on[h] = 1;
		wl.n = 0;
		for (u32 j = k; j < back.n; j += 2)
			if (back[j + 1] == h && !on[back[j]])
			{
				on[back[j]] = 1;
				av_add(wl);
			}
		//(few and small : go round over the blocks for who leads there)
		for (bool ch = wl.n != 0; ch;)
		{
			ch = false;
			for (u32 b = f.nb; b-- > 0;)
				for (u32 q = 0, t; !on[b] && (t = suc(b, q)) != AOT_NONE - 1; q++)
					if (t != AOT_NONE && t != h && on[t])
					{
						on[b] = 1;
						ch = true;
					}
		}
		for (u32 b = 0; b < f.nb; b++)
			dep[b] += on[b] && dep[b] < 3;
	}
}

//---- calls w/ what they pass ----
struct call_c
{
	u32 to;//the function called , not which variant
	u32 at;//site
	bool name;//it can name a variant (one target , in the insn)
	u32 w;
	aconst c;
	u32 own;//a gain : what it has so far (pick)
};
static avec<call_c> calls;
static void call_v(void* u, aflow& f, u32 bi, u32 pc, const aot_site* site, const ast& s)
{
	const aot_prog& p = *f.p;
	for (u32 k = 0; site && k < site->nt; k++)
	{
		call_c& c = av_add(calls);
		c.to = p.fn[p.tgt[site->t0 + k]].base;
		c.at = (u32)(site - p.site.p);
		c.name = site->nt == 1 && site->all && (site->kind == LE_CALL || site->kind == LE_TAIL);
		c.w = aot_loop_w(bi);
		aflow_consts(s, &c.c);
		c.c.kr &= ~(2u | (p.sda_ok[0] ? 1u << 2 : 0u) | (p.sda_ok[1] ? 1u << 13 : 0u));
		c.c.ck &= CR1EQ;
		c.c.cv &= CR1EQ;
	}
}
#define AA_VARS (AA_CODE_COMPLETE | AA_CODE_CONSTANT)
//what nobody passes different , over all the calls of all functions . E[i] , once on[i]
static avec<aconst> E;
static avec<u8> eon;
static void seen(const aot_prog& p, u32 i, const aconst& c, avec<u8>& todo)
{
	aconst& e = E[i];
	if (!eon[i])
	{
		e = c;
		eon[i] = todo[i] = 1;
		return;
	}
	const aconst was = e;
	for (u32 r = 0; r < 32; r++)
		if (e.r[r] != c.r[r])
			e.kr &= ~(1u << r);
	for (u32 q = 0; q < 8; q++)
		if (e.q[q] != c.q[q])
			e.kq &= ~(1u << q);
	e.kr &= c.kr;
	e.kq &= c.kq;
	e.ck &= c.ck & ~(e.cv ^ c.cv);
	e.cv &= e.ck;
	e.assumed |= c.assumed;
	if (e.kr != was.kr || e.kq != was.kq || e.ck != was.ck || e.assumed != was.assumed)
		todo[i] = 1;
}
static void agree(aot_prog& p)
{
	static aflow f;
	const u32 n = p.nbase;
	avec<u8> todo = { 0, 0, 0 };
	aconst none;
	memset(&none, 0, sizeof(none));
	E.n = eon.n = 0;
	for (u32 i = 0; i < n; i++)
	{
		av_add(E);
		av_add(eon);
		av_add(todo);
	}
	const bool as = (p.cfg->assume & AA_VARS) == AA_VARS && aot_on(*p.cfg, ANP_CONSTS);
	for (u32 i = 0; i < n; i++)
	{
		const aot_fn& c = p.fn[i];
		if (as && (c.fl & AFN_CALLERS))
			continue;
		aconst e = none;
		//(the start of it all : gqrs as at boot)
		if (as && c.pc == p.entry && !(c.fl & AFN_TAKEN))
		{
			e.kq = p.gqr_boot;
			e.assumed = AA_VARS;
		}
		seen(p, i, e, todo);
	}
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 o = p.order.n; o-- > 0;)
		{
			const u32 i = p.order[o];
			if (!todo[i] || !eon[i])
				continue;
			todo[i] = 0;
			ch = true;
			calls.n = dep.n = 0;
			const u32 a = run(p, f, i, &E[i]) | AA_VARS;
			aflow_visit(f, call_v, 0);
			for (u32 k = 0; k < calls.n; k++)
			{
				calls[k].c.assumed = a;
				seen(p, calls[k].to, calls[k].c, todo);
			}
		}
		//(callers all in code nobody runs : it may be that somebody does)
		for (u32 i = 0; i < n && !ch; i++)
			if (!eon[i])
			{
				seen(p, i, none, todo);
				ch = true;
			}
	}
	av_free(todo);
}

//---- variants ----
struct vcand
{
	aconst k;//what it has besides the generic one's
	u32 to;
	u32 gain;//a call of it
	cnt c;//besides the generic one (ni : the insns that are gone)
	bool chk;
	u32 uses, w;
	u32 at;//its copy
};
static avec<vcand> V;//the ones made
struct vfn
{
	cnt c;//the generic one's
	bool cok;
	u32 n;//variants
	bool full;//more were wanted
	bool dear;//.. and weren't worth the copy
};
static avec<vfn> VF;
//an address in ram : no reason for a copy , and not part of what one is for
static bool in_ram(u32 a)
{
	return (a >> 30 & 1 ? a - 0xC0000000u : a - 0x80000000u) < RAM_SIZE;
}
//c w/o what doesn't matter to fn[i] or is known there anyway . hard : gqrs and addresses that aren't in ram only
static aconst only(const aot_prog& p, u32 i, const aconst& c, bool hard)
{
	const dem& d = W[i];
	aconst k;
	memset(&k, 0, sizeof(k));
	k.assumed = c.assumed;
	for (u32 r = 0; r < 32; r++)
	{
		if (!(c.kr & ~E[i].kr & (d.adr | d.cmp)) || !(((c.kr & ~E[i].kr) >> r) & 1) || !((d.adr | d.cmp) >> r & 1))
			continue;
		if ((in_ram(c.r[r]) && (hard || !p.cfg->vars_all)) || (!(d.cmp >> r & 1) || hard ? !(d.adr >> r & 1) || (c.r[r] >> 24 != 0xCC && (hard || !p.cfg->vars_all)) : false))
			continue;
		k.kr |= 1u << r;
		k.r[r] = c.r[r];
	}
	k.kq = c.kq & ~E[i].kq & d.gq & ~(u32)p.gqr_ok;
	for (u32 q = 0; q < 8; q++)
		k.q[q] = k.kq >> q & 1 ? c.q[q] : 0;
	k.ck = hard ? 0 : c.ck & ~E[i].ck & d.crb;
	k.cv = c.cv & k.ck;
	return k;
}
//what a call of fn[i] gets out of it , in some unit
static u32 gain(aot_prog& p, u32 i, const aconst& k, cnt* c)
{
	if (!VF[i].cok)
	{
		VF[i].c = count(p, i, E[i]);
		VF[i].cok = true;
	}
	const cnt& g = VF[i].c;
	*c = count(p, i, both(E[i], k));
	//(paths that are gone take theirs w/ them)
	const auto more = [](u32 a, u32 b) { return a > b ? a - b : 0; };
	c->psq = more(c->psq, g.psq);
	c->gp = more(c->gp, g.gp);
	c->mmio = more(c->mmio, g.mmio);
	c->br = more(c->br, g.br);
	c->ram = more(c->ram, g.ram);
	c->ni = more(g.ni, c->ni);
	return 8 * (c->psq + c->gp) + 4 * c->mmio + 3 * c->br + c->ni + (p.cfg->vars_all ? c->ram : 0);
}
//the calls of fn[i] at calls[idx..] : the sets worth a copy , the best first , while there is room
static void pick(aot_prog& p, u32 i, avec<call_c>& cs)
{
	static avec<vcand> cd;
	cd.n = 0;
	const u32 have = V.n;
	//what each has w/ the ones made before
	for (u32 a = 0; a < cs.n; a++)
	{
		cs[a].own = 0;
		for (u32 v = 0; v < have; v++)
			if (V[v].to == i && V[v].gain > cs[a].own && holds(cs[a].c, V[v].k))
				cs[a].own = V[v].gain;
		for (u32 h = 0; h < 2; h++)
		{
			const aconst k = only(p, i, cs[a].c, h == 0);
			if (!any(k))
				continue;
			u32 q = 0;
			while (q < cd.n && !same(cd[q].k, k))
				q++;
			if (q == cd.n)
			{
				vcand& x = av_add(cd);
				x.k = k;
				x.to = i;
			}
			cd[q].k.assumed |= k.assumed;
			cd[q].w += cs[a].w;
		}
	}
	//(the ones most calls have)
	while (cd.n > VAR_TRY)
	{
		u32 lo = 0;
		for (u32 q = 1; q < cd.n; q++)
			if (cd[q].w < cd[lo].w)
				lo = q;
		cd[lo] = cd[cd.n - 1];
		cd.n--;
	}
	for (u32 q = 0; q < cd.n; q++)
		cd[q].gain = gain(p, i, cd[q].k, &cd[q].c);
	for (;;)
	{
		u64 best = 0;
		u32 bq = 0;
		bool dear = false;
		for (u32 q = 0; q < cd.n; q++)
		{
			const cnt& c = cd[q].c;
			u64 s = 0, l = 0;
			u32 m = 0;
			for (u32 a = 0; a < cs.n; a++)
				if (cd[q].gain > cs[a].own && holds(cs[a].c, cd[q].k))
				{
					s += (u64)cs[a].w * (cd[q].gain - cs[a].own);
					l += (u64)cs[a].w * c.ni;
					m++;
				}
			if (s && !p.cfg->vars_all && !c.psq && !c.gp && !c.mmio && (l < VAR_LEAST || (c.ni * VAR_SHARE < p.fn[i].ni && m < VAR_CALLS)))
				dear = true;
			else if (s > best)
			{
				best = s;
				bq = q;
			}
		}
		if (!best)
		{
			VF[i].dear |= dear;
			return;
		}
		if (VF[i].n >= p.cfg->variants)
		{
			VF[i].full = true;
			return;
		}
		VF[i].n++;
		av_add(V) = cd[bq];
		for (u32 a = 0; a < cs.n; a++)
			if (cd[bq].gain > cs[a].own && holds(cs[a].c, cd[bq].k))
				cs[a].own = cd[bq].gain;
	}
}
//the variant the call c takes , AOT_NONE : the generic one
static u32 bind(const call_c& c)
{
	u32 v = AOT_NONE;
	for (u32 k = 0; k < V.n; k++)
		if (V[k].to == c.to && holds(c.c, V[k].k) && (v == AOT_NONE || V[k].gain > V[v].gain))
			v = k;
	return v;
}
static void choose(aot_prog& p)
{
	static aflow f;
	V.n = VF.n = 0;
	for (u32 i = 0; i < p.nbase; i++)
		av_add(VF);
	if (!p.cfg->variants || !aot_on(*p.cfg, ANP_VARIANTS))
		return;
	//the config file's
	const avec<aot_ckv>& kv = p.cfg->kv;
	for (u32 a = 0, e; a < kv.n; a = e)
	{
		vcand x;
		memset(&x, 0, sizeof(x));
		x.k.assumed = AA_CONFIG;
		for (e = a; e < kv.n && kv[e].set == kv[a].set; e++)
			if (kv[e].bit)
			{
				x.k.ck = CR1EQ;
				x.k.cv = kv[e].val ? CR1EQ : 0;
			}
			else if (kv[e].slot < 32)
			{
				x.k.kr |= 1u << kv[e].slot;
				x.k.r[kv[e].slot] = kv[e].val;
			}
			else
			{
				x.k.kq |= 1u << (kv[e].slot - S_GQR);
				x.k.q[kv[e].slot - S_GQR] = kv[e].val;
			}
		const u32 i = aot_fn_at(p, kv[a].pc);
		if (i == AOT_NONE || !p.fn[i].nb || (p.fn[i].fl & (AFN_CTXSW | AFN_BIG | AFN_BAD)))
		{
			printf("aot: config : no variant of %08X can be made\n", kv[a].pc);
			continue;
		}
		x.to = i;
		x.chk = true;
		x.gain = gain(p, i, x.k, &x.c) + 1;
		VF[i].n++;
		av_add(V) = x;
	}
	//functions somebody unknown calls : a gqr that only ever gets one value , or is 0 yet , is worth a look at the entry
	for (u32 i = 0; i < p.nbase; i++)
	{
		const aot_fn& c = p.fn[i];
		if ((c.fl & (AFN_CALLERS | AFN_CTXSW | AFN_BIG | AFN_BAD)) || !c.nb || !p.gq_ok)
			continue;
		vcand x;
		memset(&x, 0, sizeof(x));
		for (u32 n = 0; n < 8; n++)
			if ((W[i].gq & ~E[i].kq & ~(u32)p.gqr_ok) >> n & 1 && domn[n] == 1)
			{
				x.k.kq |= 1u << n;
				x.k.q[n] = dom[n];
			}
		if (!x.k.kq)
			continue;
		x.to = i;
		x.chk = true;
		x.gain = gain(p, i, x.k, &x.c);
		if (!x.gain)
			continue;
		VF[i].n++;
		av_add(V) = x;
	}
	avec<call_c> todo = { 0, 0, 0 }, cs = { 0, 0, 0 };
	u32 done = 0;
	for (u32 r = 0; r < VAR_ROUNDS; r++)
	{
		//the calls of the functions (first round) , of the variants made in the last one
		const u32 e = V.n;
		todo.n = 0;
		for (u32 k = r ? done : 0; k < (r ? e : p.nbase + e); k++)
		{
			const bool gen = !r && k < p.nbase;
			const u32 v = r ? k : k - p.nbase, i = gen ? k : V[v].to;
			if ((p.fn[i].fl & (AFN_BIG | AFN_BAD)) || !p.fn[i].nb)
				continue;
			const aconst c = gen ? E[i] : both(E[i], V[v].k);
			aot_depths(p, i);
			calls.n = 0;
			const u32 a = run(p, f, i, &c);
			aflow_visit(f, call_v, 0);
			for (u32 q = 0; q < calls.n; q++)
			{
				if (!calls[q].name)
					continue;
				calls[q].c.assumed = a;
				av_add(todo) = calls[q];
			}
		}
		done = e;
		//by function
		std::sort(todo.p, todo.p + todo.n, [](const call_c& a, const call_c& b) { return a.to != b.to ? a.to < b.to : a.at < b.at; });
		for (u32 q = 0; q < todo.n;)
		{
			const u32 i = todo[q].to;
			cs.n = 0;
			for (; q < todo.n && todo[q].to == i; q++)
				av_add(cs) = todo[q];
			const aot_fn& c = p.fn[i];
			if (!(c.fl & (AFN_CTXSW | AFN_BIG | AFN_BAD | AFN_HELPER)) && c.nb)
				pick(p, i, cs);
		}
		if (V.n == e)
			break;
	}
	av_free(todo);
	av_free(cs);
}

//---- the copies ----
u32 aot_copy_fn(aot_prog& p, u32 i, u32 var)
{
	const u32 at = p.fn.n;
	av_add(p.fn);
	p.fn[at] = p.fn[i];
	aot_fn& f = p.fn[at];
	f.base = i;
	f.var = var;
	f.b0 = p.blk.n;
	f.s0 = p.site.n;
	f.c0 = f.nc = f.nv = 0;
	const aot_fn& o = p.fn[i];
	for (u32 b = 0; b < o.nb; b++)
	{
		av_add(p.blk);
		aot_blk& k = p.blk[p.blk.n - 1];
		k = p.blk[o.b0 + b];
		if (k.site != AOT_NONE)
			k.site = f.s0 + k.site - o.s0;
	}
	for (u32 s = 0; s < o.ns; s++)
	{
		av_add(p.site);
		aot_site& x = p.site[p.site.n - 1];
		x = p.site[o.s0 + s];
		x.fn = at;
		const u32 t = x.t0;
		x.t0 = p.tgt.n;
		for (u32 k = 0; k < x.nt; k++)
		{
			const u32 y = p.tgt[t + k];
			av_add(p.tgt) = y;
		}
	}
	return at;
}
//each direct call to its variant , those of fn[i] (e : what it has at entry)
static void name(aot_prog& p, u32 i, const aconst& e, avec<u8>& used, avec<u32>& wl)
{
	static aflow f;
	aot_depths(p, i);
	calls.n = 0;
	run(p, f, i, &e);
	aflow_visit(f, call_v, 0);
	for (u32 k = 0; k < calls.n; k++)
	{
		const u32 v = calls[k].name ? bind(calls[k]) : AOT_NONE;
		if (v == AOT_NONE)
			continue;
		V[v].uses++;
		V[v].w += calls[k].w;
		if (!used[v])
		{
			used[v] = 1;
			V[v].at = aot_copy_fn(p, V[v].to, 0);
			av_add(wl) = v;
		}
		p.tgt[p.site[calls[k].at].t0] = V[v].at;
	}
}
void aot_vars_none(aot_prog& p)
{
	if (p.nbase)
	{
		for (u32 i = 0; i < p.bs0; i++)
			for (u32 k = 0; k < p.site[i].nt; k++)
				p.tgt[p.site[i].t0 + k] = p.fn[p.tgt[p.site[i].t0 + k]].base;
		p.fn.n = p.nbase;
		p.site.n = p.bs0;
		p.blk.n = p.bb0;
		p.tgt.n = p.bt0;
		aot_graph(p);
	}
	p.nbase = 0;
	p.gq_ok = false;
	p.var.n = p.known.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_fn& f = p.fn[i];
		f.base = i;
		f.var = 0;
		f.sum.k0 = f.sum.nk = 0;
		f.v0 = p.var.n;
		f.nv = 1;
		aot_variant& v = av_add(p.var);
		v.fn = v.at = i;
	}
}
void aot_vars(aot_prog& p)
{
	aot_vars_none(p);
	const u32 n = p.fn.n;
	gqrs(p);
	demands(p);
	p.nbase = n;
	p.bs0 = p.site.n;
	p.bb0 = p.blk.n;
	p.bt0 = p.tgt.n;
	agree(p);
	choose(p);
	//what is really called : from the generic ones on
	avec<u8> used = { 0, 0, 0 };
	avec<u32> wl = { 0, 0, 0 };
	for (u32 v = 0; v < V.n; v++)
	{
		av_add(used);
		V[v].uses = V[v].w = 0;
	}
	for (u32 v = 0; v < V.n; v++)
		if (V[v].chk)
		{
			used[v] = 1;
			V[v].at = aot_copy_fn(p, V[v].to, 0);
			av_add(wl) = v;
		}
	for (u32 i = 0; i < n; i++)
		if (p.fn[i].nb && !(p.fn[i].fl & (AFN_BIG | AFN_BAD)))
			name(p, i, E[i], used, wl);
	for (u32 k = 0; k < wl.n; k++)
	{
		const vcand x = V[wl[k]];
		name(p, x.at, both(E[x.to], x.k), used, wl);
	}
	//(only what it may read)
	p.var.n = 0;
	for (u32 i = 0; i < n; i++)
	{
		aconst e = E[i];
		e.kr &= (u32)p.fn[i].fa.in.m[0];
		e.kq &= (u32)(p.fn[i].fa.in.m[1] >> (S_GQR - 64)) & ~(u32)p.gqr_ok;
		e.ck &= ss_has(p.fn[i].fa.in, S_CR + 1) ? CR1EQ : 0;
		put(p, e, &p.fn[i].sum.k0, &p.fn[i].sum.nk);
		p.fn[i].v0 = p.var.n;
		aot_variant& g = av_add(p.var);
		g.fn = g.at = i;
		for (u32 v = 0; v < V.n; v++)
		{
			if (V[v].to != i || !used[v])
				continue;
			const vcand& x = V[v];
			aot_variant& y = av_add(p.var);
			y.fn = i;
			y.at = x.at;
			y.uses = x.uses;
			y.w = x.w;
			y.chk = x.chk;
			y.psq = x.c.psq;
			y.gp = x.c.gp;
			y.mmio = x.c.mmio;
			y.br = x.c.br;
			y.ram = x.c.ram;
			y.gone = x.c.ni;
			put(p, x.k, &y.k0, &y.nk);
			aot_fn& c = p.fn[x.at];
			put(p, both(e, x.k), &c.sum.k0, &c.sum.nk);
			c.var = p.var.n - 1 - p.fn[i].v0;
			//(who calls it is known : it is called by its name)
			c.fl = x.chk ? c.fl & ~(u32)AFN_CALLERS : (c.fl | AFN_CALLERS) & ~(u32)AFN_TAKEN;
		}
		p.fn[i].nv = p.var.n - p.fn[i].v0;
	}
	av_free(used);
	av_free(wl);
	aot_graph(p);
}
//---- pipe_words ---- the data's words that are the gather pipe's address
static void pipe_words(aot_prog& p)
{
	p.pw.n = 0;
	for (u32 i = 0; i < p.sect.n; i++)
		for (u32 a = (p.sect[i].addr + 3) & ~3u; p.sect[i].kind == AX_DATA && a + 4 <= p.sect[i].addr + p.sect[i].size; a += 4)
			if (g_fetch32(a) >> 12 == 0xCC008)
			{
				aot_pw& x = av_add(p.pw);
				x.addr = a;
				x.val = g_fetch32(a);
			}
}
//a store goes to one : it isn't one . true : the facts took it for one
static bool pipe_written(aot_prog& p)
{
	bool r = false;
	for (u32 k = 0; k < p.pw.n; k++)
		for (u32 i = 0; i < p.acc.n && !p.pw[k].wr; i++)
		{
			const aot_acc& x = p.acc[i];
			if (!(x.fl & AAC_WR) || !(x.fl & AAC_AT) || x.cls == AMC_STACK || (x.size && x.addr + x.size <= p.pw[k].addr) || x.addr >= p.pw[k].addr + 4 || (!x.size && p.pw[k].addr - x.addr >= 128))
				continue;
			p.pw[k].wr = true;
			r |= (p.cfg->assume & AA_PIPE_WORDS) != 0;
		}
	return r;
}
//the stores those words would make ones to the pipe , if they aren't believed : each tests its address then (a32_gst*) , a fault for every
//one is some 20 times what the jit takes
static void maybe_v(void* u, aflow&, u32, u32 pc, const aot_site* site, const ast& s)
{
	if (site || !pc)
		return;
	const u32 w = g_fetch32(pc), g = decode(w);
	aval ea;
	if (g < GOP_INVALID && desc(g).mem && !(desc(g).mem & MF_CL) && (desc(g).flags & F_STORE) && aflow_mem(s, w, g, &ea) == AMC_GPIPE)
		av_add(((aot_prog*)u)->gst) = pc;
}
static void pipe_maybe(aot_prog& p)
{
	static aflow f;
	p.gst.n = 0;
	bool any = false;
	for (u32 k = 0; k < p.pw.n; k++)
		any |= !p.pw[k].wr;
	if (!any || (p.cfg->assume & AA_PIPE_WORDS) || !aot_on(*p.cfg, ANP_PIPE))
		return;
	p.cfg->assume |= AA_PIPE_WORDS;
	for (u32 i = 0; i < p.nbase; i++)
		if (p.fn[i].nb)
		{
			aconst c;
			aot_known_of(p, i, &c);
			run(p, f, i, &c);
			aflow_visit(f, maybe_v, &p);
		}
	p.cfg->assume &= ~(u32)AA_PIPE_WORDS;
	std::sort(p.gst.p, p.gst.p + p.gst.n);
	//(known w/o them : no test)
	const auto known = [&](u32 pc) {
		for (u32 i = 0; i < p.acc.n; i++)
			if (p.acc[i].pc == pc && p.acc[i].cls == AMC_GPIPE)
				return true;
		return false;
	};
	u32* const e = std::unique(p.gst.p, p.gst.p + p.gst.n);
	p.gst.n = (u32)(std::remove_if(p.gst.p, e, known) - p.gst.p);
}

void aot_prove(aot_prog& p)
{
	aot_vars_none(p);
	aot_hle_mark(p);
	do
	{
		pipe_words(p);
		do
		{
			aot_vars_none(p);
			aot_next("facts");
			aot_facts(p);
			aot_next("constants , variants");
			aot_vars(p);
			aot_next("facts w/ them");
			aot_facts(p);
		}
		while (pipe_written(p));
		aot_next("summaries");
		aot_sums(p);
		if (aot_lean(p))
		{
			aot_facts(p);
			aot_sums(p);
		}
	}
	while (aot_hle_refuse(p));
	aot_hsaves(p);
	aot_conv_make(p);
	aot_late_regs(p);
	pipe_maybe(p);
	aot_lines(p);
	aot_inlines(p);
}

//---- in numbers ----
static u32 bits(u32 x)
{
	return (u32)__builtin_popcount(x);
}
void aot_vars_say(const aot_prog& p_)
{
	aot_prog& p = (aot_prog&)p_;
	static const char* const yn[AY_COUNT] = { "made some other way", "from the caller", "what a call left", "what an unknown call left", "another one per path", "a global word", "loaded through a pointer", "from the stack" };
	cntr g, z;
	aconst none;
	memset(&g, 0, sizeof(g));
	memset(&z, 0, sizeof(z));
	memset(&none, 0, sizeof(none));
	//(nothing across functions : no constants at entry , a gqr after a call only if its one value is known)
	const bool gq = p.gq_ok;
	p.gq_ok = false;
	for (u32 i = 0; i < p.nbase; i++)
		if (p.fn[i].nb)
			count(p, i, none, &z);
	p.gq_ok = gq;
	u32 fk = 0, vals = 0, kg = 0, kq = 0, kc = 0, unc = 0, unc_e = 0;
	for (u32 i = 0; i < p.nbase; i++)
	{
		const aot_fn& f = p.fn[i];
		if (!f.nb)
			continue;
		aconst c;
		aot_known_of(p, i, &c);
		const u32 psq = g.c.psq, psqn = g.c.psqn, ent = g.why[AY_ENTRY] + g.pt[AY_ENTRY];
		count(p, i, c, &g);
		fk += f.sum.nk != 0;
		vals += f.sum.nk;
		kg += bits(c.kr);
		kq += bits(c.kq);
		kc += c.ck != 0;
		unc += !(f.fl & AFN_CALLERS) && g.c.psqn - psqn != g.c.psq - psq;
		if (!(f.fl & AFN_CALLERS))
			unc_e += g.why[AY_ENTRY] + g.pt[AY_ENTRY] - ent;
	}
	//what pipe_words would give (on : gives)
	cntr h;
	memset(&h, 0, sizeof(h));
	u32 pw = 0, pl = 0;
	const u32 as = p.cfg->assume;
	p.cfg->assume |= AA_PIPE_WORDS;
	for (u32 k = 0; k < p.pw.n; k++)
	{
		pw += p.pw[k].wr;
		for (u32 i = 0; i < p.acc.n; i++)
			pl += !p.pw[k].wr && (p.acc[i].fl & (AAC_RD | AAC_AT)) == (AAC_RD | AAC_AT) && p.acc[i].cls != AMC_STACK && p.acc[i].addr == p.pw[k].addr;
	}
	for (u32 i = 0; i < p.nbase && pl; i++)
		if (p.fn[i].nb)
		{
			aconst c;
			aot_known_of(p, i, &c);
			count(p, i, c, &h);
		}
	p.cfg->assume = as;
	const auto say = [](const char* n, const cnt& c) {
		aot_say("%s psq %u of %u  gpipe %u  mmio %u  ram %u  other %u  branches %u\n", n, c.psq, c.psqn, c.gp, c.mmio, c.ram, c.ptr, c.br);
	};
	say("known alone", z.c);
	say("known      ", g.c);
	aot_say("pipe words  %u  written %u  loads of the others %u  gpipe w/ them %u , tested %u\n", p.pw.n, pw, pl, pl ? h.c.gp : g.c.gp, p.gst.n);
	aot_say("constants   functions %u  values %u  gprs %u  gqrs %u  cr1.eq %u  gqrs always 0 %02X\n", fk, vals, kg, kq, kc, p.gqr_ok);
	//variants
	u32 n = 0, how[12], w[2][5], sites = 0, calls_ = 0, chk = 0, ni = 0, full = 0, dear = 0;
	memset(how, 0, sizeof(how));
	memset(w, 0, sizeof(w));
	for (u32 i = 0; i < p.nbase; i++)
	{
		const u32 v = p.fn[i].nv - 1;
		how[v < 11 ? v : 11]++;
		full += i < VF.n && VF[i].full;
		dear += i < VF.n && VF[i].dear;
		for (u32 k = 1; k <= v; k++)
		{
			const aot_variant& x = p.var[p.fn[i].v0 + k];
			const u32 y[5] = { x.psq, x.gp, x.mmio, x.br, x.ram };
			n++;
			chk += x.chk;
			sites += x.uses;
			ni += p.fn[i].ni;
			for (u32 q = 0; q < 5; q++)
			{
				w[0][q] += y[q] != 0;
				w[1][q] += y[q];
			}
		}
	}
	for (u32 k = 0; k < p.bs0; k++)
		calls_ += p.site[k].kind == LE_CALL || p.site[k].kind == LE_TAIL;
	aot_say("variants    copies %u  of functions %u  insns %u  by an entry check %u  functions w/ 1: %u  2: %u  3: %u  4: %u  more: %u\n", n, p.nbase - how[0], ni, chk, how[1], how[2], how[3], how[4], how[5]);
	aot_say("variant use calls %u  of direct ones %u  functions over the limit %u  not worth it %u\n", sites, calls_, full, dear);
	aot_say("variant for psq %u (insns %u)  gpipe %u (insns %u)  mmio %u (insns %u)  branches %u (insns %u)  ram besides %u (insns %u)\n", w[0][0], w[1][0], w[0][1], w[1][1], w[0][2], w[1][2], w[0][3], w[1][3], w[0][4], w[1][4]);
	//what stays : calls that pass something else , or nothing known
	for (u32 k = 0; k < AY_COUNT; k++)
		if (g.why[k])
			aot_say("psq open    %u : the gqr is %s\n", g.why[k], yn[k]);
	if (unc)
		aot_say("psq open    in %u functions whose callers aren't all known\n", unc);
	for (u32 q = 0; q < 8; q++)
		if (p.gq_wr >> q & 1)
			aot_say("gqr%u        %s\n", q, domn[q] == 1 ? "one value written" : domn[q] ? "several values , or unknown ones"
			                                                                             : "0 only");
	for (u32 k = 0; k < AY_COUNT; k++)
		if (g.pt[k])
			aot_say("store open  %u : the address is %s ; %u go where the one before went\n", g.pt[k], yn[k], g.pp[k]);
	aot_say("store open  %u from the caller are in functions whose callers aren't all known\n", unc_e);
	aflow_free();
}
