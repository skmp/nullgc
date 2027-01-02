//calling conventions (aot_conv.h)
#include "aot_conv.h"
#include "aot_hsave.h"
#include "gc/jit/a32_regs.h"
#include "gc/gekko/gisa.h"
#include "gc/mem/gmem.h"

//---- the choice ----
//mflr , mtlr , a call : lr isn't the caller's all the way
static bool lr_used(const aot_prog& p, const aot_fn& f)
{
	//(or it only saves it , for its own calls : nobody wants it in the context then)
	if (f.fl & AFN_HLR)
		return ss_has(f.sum.live_out, S_LR);
	if (ss_has(f.sum.chg, S_LR))
		return true;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 k = 0; k < p.blk[f.b0 + b].ng; k++)
		{
			const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * k);
			const u32 g = gisa::decode(w);
			if (g == gisa::GOP_mfspr && ((w >> 16 & 31) | (w >> 6 & 0x3E0)) == 8)
				return true;
		}
	return false;
}
//---- who uses what ---- what is read or left anywhere is in the summaries , w/ all that code nobody knows may read . here : how likely an
//argument is read before it is written (it was a load) , whether its callers have it in a register (it was a store) or would have to
//load it for the call . branches go either way
#define CN 26
static const u8 kCand[CN] = { S_GPR + 1, S_GPR + 3, S_GPR + 4, S_GPR + 5, S_GPR + 6, S_GPR + 7, S_GPR + 8, S_GPR + 9, S_GPR + 10, S_LR,
                              S_PS0 + 1, S_PS0 + 2, S_PS0 + 3, S_PS0 + 4, S_PS0 + 5, S_PS0 + 6, S_PS0 + 7, S_PS0 + 8,
                              S_PS1 + 1, S_PS1 + 2, S_PS1 + 3, S_PS1 + 4, S_PS1 + 5, S_PS1 + 6, S_PS1 + 7, S_PS1 + 8 };
struct cv_use
{
	f32 in[CN];//read before it is written
	f32 have[CN], after[CN];//over the calls of it : there already , read behind them
	u32 n;//those calls
};
struct cv_blk
{
	s8 in[CN];//1 read first , 0 written first , -1 neither
	u8 out[CN];//in a register behind it
};
static u32 bit(const gisa::regset& r, u32 s)
{
	if (s == S_LR)
		return (r.xs & gisa::XS_LR) != 0;
	return (s < S_PS0 ? r.gprs >> (s - S_GPR) : s < S_PS1 ? r.fps0 >> (s - S_PS0)
	                                                      : r.fps1 >> (s - S_PS1)) &
	       1;
}
//function t's part in a call : what it reads , whether it leaves x (1) , nothing (0) or doesn't touch it (-1)
static void at_call(const aot_prog& p, const aot_site& s, const avec<cv_use>& U, f32* in, s8* out)
{
	const u32 t = s.nt == 1 && s.all ? p.tgt[s.t0] : AOT_NONE;
	for (u32 k = 0; k < CN; k++)
	{
		const u32 x = kCand[k];
		in[k] = t == AOT_NONE ? 0.f : U[t].in[k];
		if (t == AOT_NONE || !p.fn[t].sum.ok)
			out[k] = x == S_GPR + 1 ? -1 : 0;
		else
			out[k] = ss_has(p.fn[t].sum.def, x) ? 1 : ss_has(p.fn[t].sum.out, x) ? 0
			                                                                     : -1;
	}
}
static void uses(const aot_prog& p, avec<cv_use>& U)
{
	avec<cv_blk> B;
	memset(&B, 0, sizeof(B));
	for (u32 b = 0; b < p.blk.n; b++)
	{
		cv_blk& x = av_add(B);
		memset(x.in, -1, sizeof(x.in));
		for (u32 i = 0; i < p.blk[b].ng; i++)
		{
			const u32 w = g_fetch32(p.blk[b].pc + 4 * i), g = gisa::decode(w);
			if (g >= gisa::GOP_INVALID)
				continue;
			const gisa::defuse d = gisa::ud(g, w);
			for (u32 k = 0; k < CN; k++)
			{
				const u32 r = bit(d.use, kCand[k]), wr = bit(d.def, kCand[k]);
				x.in[k] = x.in[k] < 0 && (r | wr) ? (s8)r : x.in[k];
				x.out[k] |= r | wr;
			}
		}
	}
	avec<f32> E;
	memset(&E, 0, sizeof(E));
	f32 in[CN];
	s8 out[CN];
	for (u32 i = 0; i < p.fn.n; i++)
		av_add(U);
	const auto grow = [&](u32 nb) {
		while (E.n < nb * CN)
			av_add(E);
		memset(E.p, 0, E.n * sizeof(f32));
	};
	//what is read behind b's last insn (the call's own not counted)
	const auto behind = [&](const aot_blk& b, u32 k) {
		const u32 n = (b.taken != AOT_NONE) + (b.fall != AOT_NONE);
		return n ? ((b.taken != AOT_NONE ? E[b.taken * CN + k] : 0) + (b.fall != AOT_NONE ? E[b.fall * CN + k] : 0)) / (f32)n : 0.f;
	};
	const auto up = [&](u32 i) {
		const aot_fn& f = p.fn[i];
		grow(f.nb);
		for (u32 q = 0; q < 8; q++)
			for (u32 b = f.nb; b-- > 0;)
			{
				const aot_blk& x = p.blk[f.b0 + b];
				const bool call = x.site != AOT_NONE;
				if (call)
					at_call(p, p.site[x.site], U, in, out);
				for (u32 k = 0; k < CN; k++)
				{
					f32 e = behind(x, k);
					if (call)
						e = in[k] + (1 - in[k]) * (out[k] < 0 ? e : 0);
					const s8 h = B[f.b0 + b].in[k];
					E[b * CN + k] = h < 0 ? e : h;
				}
			}
	};
	for (u32 q = 0; q < 3; q++)
		for (u32 o = 0; o < p.fn.n; o++)
			if (p.fn[o].nb)
			{
				up(o);
				memcpy(U[o].in, E.p, sizeof(U[o].in));
			}
	//the callers : forward , what is there
	avec<f32> H;
	memset(&H, 0, sizeof(H));
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_fn& f = p.fn[i];
		if (!f.nb)
			continue;
		up(i);
		while (H.n < f.nb * (CN + 1))
			av_add(H);
		//(sums and how many ways , of the round before)
		memset(H.p, 0, H.n * sizeof(f32));
		for (u32 q = 0; q < 6; q++)
		{
			avec<f32> N;
			memset(&N, 0, sizeof(N));
			while (N.n < H.n)
				av_add(N);
			for (u32 k = 0; k < CN; k++)
				N[k] = U[i].in[k];
			N[CN] = 1;
			for (u32 b = 0; b < f.nb; b++)
			{
				const aot_blk& x = p.blk[f.b0 + b];
				const f32* h = &H[b * (CN + 1)];
				const bool call = x.site != AOT_NONE;
				if (call)
					at_call(p, p.site[x.site], U, in, out);
				f32 o[CN];
				for (u32 k = 0; k < CN; k++)
					o[k] = B[f.b0 + b].out[k] ? 1.f : h[CN] ? h[k] / h[CN]
					                                        : 0.f;
				if (call && q == 5 && p.site[x.site].nt == 1 && p.site[x.site].all)
				{
					cv_use& u = U[p.tgt[p.site[x.site].t0]];
					u.n++;
					for (u32 k = 0; k < CN; k++)
					{
						u.have[k] += o[k];
						u.after[k] += behind(x, k);
					}
				}
				for (u32 k = 0; k < CN && call; k++)
					o[k] = out[k] < 0 ? o[k] : out[k];
				for (u32 q = 0; q < 2; q++)
					if (const u32 t = q ? x.fall : x.taken; t != AOT_NONE)
					{
						f32* d = &N[t * (CN + 1)];
						for (u32 k = 0; k < CN; k++)
							d[k] += o[k];
						d[CN] += 1;
					}
			}
			memcpy(H.p, N.p, N.n * sizeof(f32));
			av_free(N);
		}
	}
	av_free(B);
	av_free(E);
	av_free(H);
}
static bool has(const cv_pl* l, u32 n, u32 s)
{
	for (u32 i = 0; i < n; i++)
		if (l[i].slot == s)
			return true;
	return false;
}
static void put(cv_pl* l, u8& n, u32 s, u32 hr, u32 fl, u32 k = 0)
{
	u32 i = n++;
	for (; i && l[i - 1].slot > s; i--)
		l[i] = l[i - 1];
	l[i] = { (u8)s, (u8)hr, (u8)fl, 0, k };
}
void aot_conv_make(aot_prog& p)
{
	const u32 n = p.fn.n;
	av_free(p.conv);
	if ((aot_nopass(p.cfg->nopass) & (ANP_CONV | ANP_SUMS)) || !(p.cfg->assume & AA_LR_PAIRED))
		return;
	//functions one of which goes on in the other leave their results in the same places
	avec<u32> up;
	memset(&up, 0, sizeof(up));
	avec<u8> ok, told, outs;
	memset(&ok, 0, sizeof(ok));
	memset(&told, 0, sizeof(told));
	memset(&outs, 0, sizeof(outs));
	for (u32 i = 0; i < n; i++)
	{
		const aot_fn& f = p.fn[i];
		const nir_conv none = {};
		av_add(p.conv) = none;
		av_add(up) = i;
		bool loop = false;
		for (u32 b = 0; b < f.nb; b++)
			loop |= p.blk[f.b0 + b].taken == 0 || p.blk[f.b0 + b].fall == 0;
		av_add(ok) = ((u8)(f.nb && !loop && f.sum.ok && !(f.fl & (AFN_BIG | AFN_BAD | AFN_CTXSW | AFN_LRX))));
		av_add(told) = ((u8)(ok[i] && !lr_used(p, f)));
		av_add(outs) = ok[i];
	}
	const auto root = [&](u32 i) {
		while (up[i] != i)
			i = up[i] = up[up[i]];
		return i;
	};
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 i = 0; i < n; i++)
			for (u32 k = 0; k < p.fn[i].ns; k++)
			{
				const aot_site& s = p.site[p.fn[i].s0 + k];
				if (s.kind != LE_TAIL && s.kind != LE_ITAIL)
					continue;
				const u32 t = s.kind == LE_TAIL && s.nt == 1 && s.all ? p.tgt[s.t0] : AOT_NONE;
				if (told[i] && (t == AOT_NONE || !told[t]))
				{
					told[i] = 0;
					ch = true;
				}
				if (t != AOT_NONE && (p.fn[t].fl & AFN_NORET))
					continue;
				const u32 a = root(i), b = t == AOT_NONE ? a : root(t);
				const u8 o = outs[a] & outs[b] & (t != AOT_NONE);
				ch |= a != b || o != outs[a];
				up[b] = a;
				outs[a] = o;
			}
	}
	avec<cv_use> U;
	memset(&U, 0, sizeof(U));
	uses(p, U);
	//(a class : what all of them write , whoever wants it)
	avec<sset> def, live;
	memset(&def, 0, sizeof(def));
	memset(&live, 0, sizeof(live));
	for (u32 i = 0; i < n; i++)
	{
		av_add(def) = ss_all();
		av_add(live) = ss_none();
	}
	avec<f32> aft;//read behind a call of one of them : r3 r4 f1.0 f1.1
	memset(&aft, 0, sizeof(aft));
	for (u32 i = 0; i < 4 * n; i++)
		av_add(aft);
	for (u32 i = 0; i < n; i++)
	{
		const u32 r = root(i);
		static const u8 o[] = { 1, 2, 10, 18 };
		for (u32 k = 0; k < 4; k++)
			aft[r * 4 + k] += U[i].after[o[k]];
		for (u32 k = 0; k < 2; k++)
			def[r].m[k] &= p.fn[i].sum.def.m[k] & p.fn[i].sum.out.m[k];
		ss_or(live[r], p.fn[i].sum.live_out);
		outs[r] &= ok[i];
	}
	for (u32 i = 0; i < n; i++)
	{
		if (!ok[i])
			continue;
		const aot_sum& s = p.fn[i].sum;
		nir_conv& c = p.conv[i];
		const auto fl = [&](u32 x) { return ss_has(s.chg, x) && !ss_has(s.out, x) ? (u32)CVF_BOTH : 0u; };
		const auto known = [&](u32 x) {
			for (u32 k = 0; k < s.nk; k++)
				if (p.known[s.k0 + k].slot == x)
					return true;
			return false;
		};
		if (told[i])
			put(c.in, c.ni, S_LR, HR_NONE, CVF_TOLD);
		for (u32 k = 0; k < s.nk; k++)
			if (const aot_known& q = p.known[s.k0 + k]; q.slot < S_PS0 && ss_has(s.in, q.slot) && !fl(q.slot) && c.ni < 6)
				put(c.in, c.ni, q.slot, HR_NONE, CVF_KNOWN, q.val);
		//(cycles a call : loads there and stores here saved , moves and loads made for it)
		const cv_use& u = U[i];
		f32 v[CN];
		for (u32 k = 0; k < CN; k++)
		{
			const u32 x = kCand[k];
			const f32 h = u.n ? u.have[k] / (f32)u.n : 0;
			v[k] = !u.n || !ss_has(s.in, x) || known(x) || (told[i] && x == S_LR) ? 0 : 2 * u.in[k] - (fl(x) ? h : 0) - (1 - h) * 2 - .2f;
		}
		for (u32 g = 0, d = 0; c.ni < CV_IN;)
		{
			u32 b = CN;
			for (u32 k = 0; k < CN; k++)
				if (v[k] > 0 && (b == CN || v[k] > v[b]) && (k < 10 ? g < 4 : d < 8))
					b = k;
			if (b == CN)
				break;
			v[b] = 0;
			put(c.in, c.ni, kCand[b], b < 10 ? g : A32C_D << 5 | d, fl(kCand[b]));
			b < 10 ? g++ : d++;
		}
		const u32 r = root(i);
		if (!outs[r] || (p.fn[i].fl & AFN_NORET))
			continue;
		static const u8 o[] = { 1, 2, 10, 18 };
		for (u32 k = 0; k < 4; k++)
			if (const u32 x = kCand[o[k]]; ss_has(def[r], x) && ss_has(live[r], x) && aft[r * 4 + k] > 0)
				put(c.out, c.no, x, k < 2 ? k : A32C_D << 5 | (k - 2), 0);
	}
	av_free(up);
	av_free(ok);
	av_free(told);
	av_free(outs);
	av_free(def);
	av_free(live);
	av_free(aft);
	av_free(U);
}

const nir_conv* aot_conv_of(const aot_prog& p, u32 fn)
{
	return fn < p.conv.n && (p.conv[fn].ni | p.conv[fn].no) ? &p.conv[fn] : 0;
}
const nir_conv* aot_conv_at(const aot_prog& p, u32 pc, u32 var)
{
	const u32 i = p.conv.n ? aot_fn_at(p, pc) : (u32)AOT_NONE;
	if (i == AOT_NONE || var >= p.fn[i].nv)
		return 0;
	return aot_conv_of(p, p.var[p.fn[i].v0 + var].at);
}
bool aot_conv_same(const cv_pl* a, u32 na, const cv_pl* b, u32 nb)
{
	return na == nb && !memcmp(a, b, na * sizeof(cv_pl));
}
sset aot_conv_in(const aot_prog& p, u32 i)
{
	sset s = ss_none();
	if (const nir_conv* c = aot_conv_of(p, i))
		for (u32 k = 0; k < c->ni; k++)
			ss_add(s, c->in[k].slot);
	return s;
}
sset aot_conv_keep(const aot_prog& p, u32 i)
{
	sset s = ss_none();
	if (const nir_conv* c = aot_conv_of(p, i))
		for (u32 k = 0; k < c->ni; k++)
			//(one it saves is written in there all the same)
			if (!(c->in[k].fl & CVF_BOTH) && !ss_has(p.fn[i].sum.chg, c->in[k].slot) && aot_hs_find(p, i, c->in[k].slot) == AOT_NONE && !has(c->out, c->no, c->in[k].slot))
				ss_add(s, c->in[k].slot);
	return s;
}

//---- the nodes ----
static void conv_run(nfn& f, const jit_profile&)
{
	const aot_prog* p = aot_cur.p;
	if (!p || !p->conv.n)
		return;
	cfg_build(f);
	const nir_conv* own = aot_conv_of(*p, aot_cur.fn);
	if (own && f.b[0].npred)
		return nir_fail(f, "arguments in registers at a loop's head");
	f.fr.cv = own ? *own : nir_conv{};
	const auto get = [&](const cv_pl* l, u32 n, u16 gi) {
		u16 v[CV_IN];
		for (u32 k = 0; k < n; k++)
			v[k] = l[k].hr == HR_NONE ? 0 : nb_add(f, OP_cv_get, slot_inf(l[k].slot).ty, mk_slot(l[k].slot), 0, 0, l[k].hr | l[k].fl << 8, gi);
		for (u32 k = 0; k < n; k++)
			if (!(l[k].fl & (CVF_TOLD | CVF_BOTH)))
			{
				const u16 x = (l[k].fl & CVF_KNOWN) ? nb_add(f, OP_const, T_I32, 0, 0, 0, l[k].k, gi) : v[k];
				nb_add(f, OP_st_slot, slot_inf(l[k].slot).ty, mk_slot(l[k].slot), mk_val(x, 0), 0, 0, gi);
			}
	};
	const auto give = [&](const cv_pl* l, u32 n, u16 gi) {
		opnd v[CV_IN];
		for (u32 k = 0; k < n; k++)
			if (l[k].fl & CVF_KNOWN)
				v[k] = mk_pool(nir_pool(f, l[k].k));
			else
				v[k] = (l[k].fl & CVF_TOLD) ? 0 : mk_val(nb_add(f, OP_ld_slot, slot_inf(l[k].slot).ty, mk_slot(l[k].slot), 0, 0, 0, gi), 0);
		for (u32 k = 0; k < n; k++)
			nb_add(f, OP_cv_put, v[k] ? slot_inf(l[k].slot).ty : (u8)T_NONE, mk_slot(l[k].slot), v[k], 0, l[k].hr | l[k].fl << 8, gi);
	};
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		if (!b && own)
			get(own->in, own->ni, NIR_NOGI);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			const u16 id = f.seq[i], gi = f.gidx[id];
			const irn& n = f.n[id];
			if (n.op == OP_ret && own)
			{
				if (n.a[0] && own->no)
					nir_fail(f, "results in registers , back to who knows where");
				give(own->out, own->no, gi);
			}
			const ir_eff* e = n.op == OP_call ? nir_known_eff(f, id) : 0;
			const nir_conv* c = e ? aot_conv_at(*p, f.aux[id], e->var) : 0;
			if (c)
				give(c->in, c->ni, gi);
			nb_keep(f, id);
			if (c && !(e->fl & EF_NORET))
				get(c->out, c->no, gi);
		}
	}
	nb_end(f);
}
const jit_pass P_conv = { "conv", conv_run, P_MIR | P_SSA, 0, P_USES };
