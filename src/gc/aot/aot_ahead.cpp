//what a loop will read soon is asked for now (P_share's last part , M , behind the host pointers : aot_hp.cpp) . the a9 has no
//prefetcher for it , and a miss holds up all behind it . by what steps :
//  ahead    base + idx[i] * k , elements of 32 bytes or more by a list of numbers : the number AH_IDX further on is loaded for the pld
//           alone , one row that leaves nothing in a register . that load is the only one nobody has asked for : it may be past the
//           list's end and past ram's . its fault record says so (AFL_AHEAD) : the number is 0 then , and a mov from there on
//  strides  a pointer that steps by 32 bytes or more w/ a load each time around : AH_STEP steps on . not where a loop around it walks
//           there again (again())
//a pld never faults . not in a loop that says itself that it is short . what is always in the l1 loses by it (2 to 7 cycles a time
//around) and nobody here can know : nopass
#include "aot_share.h"
#include "aot_nat.h"
#include "gc/jit/a32_enc.h"
#include "gc/mem/gmem.h"
#include <algorithm>

u32 ah_n[2];

#define AH_MAX 4//elements a loop
#define AH_IDX 3
#define AH_LONG 2//.. a time around that is longer than a miss : a call in it , AH_BIG rows
#define AH_BIG 160
#define AH_STEP 4
#define AH_REACH 4000
#define AH_SPAN 252//of an element
#define AH_HELD 512//lines : half the l1

//---- an address by a number that is loaded ---- base + k * that + c
struct lin
{
	u32 ld, k, c;
	bool sx;
	opnd base;
};
//the pointer that steps (a phi at h's head) under an access's address , its distance , its step
static bool by_ptr(const nfn& f, opnd ea, u32 h, opnd* q, u32* k, u32* step)
{
	const opnd r = sh_root(f, ea, k);
	if (okind(r) != K_VAL || f.n[val_id(r)].op != OP_hpea)
		return false;
	*q = sh_r(f.n[val_id(r)].a[0]);
	const irn& p = f.n[val_id(*q)];
	if (p.op != OP_phi || p.ty != T_PTR || sh.blk[val_id(*q)] != h)
		return false;
	const u32 l = pool_idx(p.a[0]);
	for (u32 i = 0; i < f.b[h].npred; i++)
		if (f.pred[f.b[h].pred_ofs + i] == sh.back[h])
			if (const opnd n = sh_r(list_at(f, l, i)); okind(n) == K_VAL && f.n[val_id(n)].op == OP_hpadd && sh_r(f.n[val_id(n)].a[0]) == *q)
				return sh_k(f, f.n[val_id(n)].a[1], step);
	return false;
}
static bool is_idx(const nfn& f, opnd o, u32 h)
{
	u32 n, k, s;
	bool st;
	opnd q;
	return okind(o) == K_VAL && !val_res(o) && f.n[val_id(o)].ty == T_I32 && sh_acc(f.n[val_id(o)].op, &n, &st) && !st && sh.blk[val_id(o)] != NIR_NOBLK && sh.lh[sh.blk[val_id(o)]] == h && by_ptr(f, f.n[val_id(o)].a[0], h, &q, &k, &s);
}
//by how much a row multiplies its first operand , 0 : it doesn't
static u32 times(const nfn& f, const irn& n, u32 aux, opnd* x)
{
	u32 v;
	if (n.op == OP_mul)
	{
		const u32 c = sh_k(f, n.a[1], &v) ? 1 : 0;
		if (!c && !sh_k(f, n.a[0], &v))
			return 0;
		*x = n.a[c ^ 1];
		return v;
	}
	*x = n.a[0];
	if (n.op == OP_slw && sh_k(f, n.a[1], &v) && v < 32)
		return 1u << v;
	//(rlwinm : a shift to the left , what the mask takes off at the top isn't there in an address)
	if (n.op == OP_rotlmask && sh_k(f, n.a[1], &v) && v && v < 32 && !(aux & ((1u << v) - 1)) && (aux >> v & 0xFFFF) == 0xFFFF)
		return 1u << v;
	return 0;
}
static bool has_idx(const nfn& f, opnd o, u32 h, u32 deep)
{
	o = sh_r(o);
	if (okind(o) != K_VAL || val_res(o) || deep > 6)
		return false;
	if (is_idx(f, o, h))
		return true;
	const irn& n = f.n[val_id(o)];
	opnd x;
	if (n.op == OP_add || n.op == OP_sub)
		return has_idx(f, n.a[0], h, deep + 1) || has_idx(f, n.a[1], h, deep + 1);
	if (n.op == OP_sext16 || times(f, n, f.aux[val_id(o)], &x))
		return has_idx(f, n.op == OP_sext16 ? n.a[0] : x, h, deep + 1);
	return false;
}
static bool sum(const nfn& f, opnd o, u32 h, u32 m, lin& l)
{
	u32 k;
	if (m == 1 && !has_idx(f, o, h, 0))
	{
		const opnd r = sh_root(f, o, &k);
		l.c += k;
		if (r && l.base)
			return false;
		l.base = r ? r : l.base;
		return true;
	}
	o = sh_r(o);
	if (sh_k(f, o, &k))
	{
		l.c += m * k;
		return true;
	}
	if (is_idx(f, o, h))
	{
		if (l.ld != NIR_NOBLK && l.ld != val_id(o))
			return false;
		l.ld = val_id(o);
		l.k += m;
		return true;
	}
	if (!has_idx(f, o, h, 0))
		return false;
	const irn& n = f.n[val_id(o)];
	opnd x;
	if (n.op == OP_add || n.op == OP_sub)
		return sum(f, n.a[0], h, m, l) && sum(f, n.a[1], h, n.op == OP_add ? m : 0 - m, l);
	if (n.op == OP_sext16)
	{
		if (!is_idx(f, sh_r(n.a[0]), h) || f.n[val_id(sh_r(n.a[0]))].op != OP_ld16)
			return false;
		l.sx = true;
		return sum(f, n.a[0], h, m, l);
	}
	const u32 t = times(f, n, f.aux[val_id(o)], &x);
	return sum(f, x, h, m * t, l);
}
//an access's address , through the pointers that don't step
static opnd guest(const nfn& f, opnd ea, u32* k)
{
	*k = 0;
	for (;;)
	{
		u32 v;
		const opnd r = sh_root(f, ea, &v);
		*k += v;
		if (okind(r) != K_VAL || f.n[val_id(r)].op != OP_hpea)
			return r;
		const opnd p = sh_r(f.n[val_id(r)].a[0]);
		if (f.n[val_id(p)].op != OP_hptr)
			return r;
		ea = f.n[val_id(p)].a[0];
	}
}

//(a list's number loaded once more)
static bool same_num(const nfn& f, u32 a, u32 b, u32 h)
{
	opnd p, q;
	u32 i, j, s;
	return a == b || (f.n[a].op == f.n[b].op && by_ptr(f, f.n[a].a[0], h, &p, &i, &s) && by_ptr(f, f.n[b].a[0], h, &q, &j, &s) && p == q && i == j);
}

//---- a loop ----
struct elem
{
	lin l;
	avec<s32> w;//its words that are read
	u32 at;//its first access
};
struct strd
{
	opnd q;
	u32 step;
	avec<s32> w;
	u32 at;
	bool each;
};
static void reads(avec<s32>& w, s32 k, u32 n)
{
	av_add(w) = k;
	if (n == 8)
		av_add(w) = k + 4;
}
//what to ask for : the first word , then the last one within 32 bytes of it (what is between is in the line of one of the two) or the
//next there is . at the end half of a line more in one step . lo and pt are p's , the last one's distance
static s32 points(avec<s32>& w, ah_par& p)
{
	std::sort(w.p, w.p + w.n);
	const s32 lo = w[0], e = w[w.n - 1];
	memset(p.pt, 0, sizeof(p.pt));
	p.lo = lo;
	s32 is = lo;
	for (u32 i = 0; i < AH_PTS && e - is >= 8; i++)
	{
		u32 j = w.n - 1;
		if (e - is >= 48)
			for (j = 0; w[j] <= is || (j + 1 < w.n && w[j + 1] - is <= 32);)
				j++;
		//(a double's two words are one)
		while (w[j] - is < 8)
			j++;
		if (w[j] - lo > AH_SPAN)
			break;
		is = w[j];
		p.pt[i] = (u8)((is - lo) / 4);
	}
	return is;
}
//.. and its last one is in a line that the next step or the one before asks for
static void dense(ah_par& p, s32 step)
{
	u32 n = 0;
	while (n < AH_PTS && p.pt[n])
		n++;
	for (; n && (step < 0 ? 0 - step : step) - (n > 1 ? 4 * p.pt[n - 2] : 0) <= 32; n--)
		p.pt[n - 1] = 0;
}
//by what the place a walk begins at moves each time around loop o , 0 : it is the same . false : nobody knows
static bool moves(const nfn& f, opnd v, u32 o, s32* by)
{
	u32 k;
	for (v = sh_r(v); okind(v) == K_VAL; v = sh_r(f.n[val_id(v)].a[0]))
	{
		const irn& n = f.n[val_id(v)];
		if (sh_out(f, v, o))
		{
			*by = 0;
			return true;
		}
		if (n.op == OP_phi && n.ty == T_PTR && sh.blk[val_id(v)] == o)
		{
			const opnd x = sh_r(phi_way(f, val_id(v), sh.back[o]));
			const bool is = okind(x) == K_VAL && f.n[val_id(x)].op == OP_hpadd && sh_r(f.n[val_id(x)].a[0]) == v && sh_k(f, f.n[val_id(x)].a[1], &k);
			*by = is ? (s32)k : 0;
			return is;
		}
		if (n.op != OP_hptr && n.op != OP_hpea && n.op != OP_hpadd)
			break;
	}
	v = sh_root(f, v, &k);
	if (!v || sh_out(f, v, o))
	{
		*by = 0;
		return true;
	}
	const bool is = sh_ind(f, v, o, &k);
	*by = is ? (s32)k : 0;
	return is;
}
//a matrix by its columns : the loop around the walk begins a word further on each time , in the lines it has just read . they are still
//there unless the walk says itself that it is a long one . from the same place each time : only if it says that it is a short one
static bool again(nfn& f, opnd q, u32 h)
{
	const u32 n = sh_times(f, h);
	const opnd first = phi_way(f, val_id(q), sh.pre[h]);
	s32 by;
	for (u32 o = sh.up[h]; o != SH_NOL; o = sh.up[o])
	{
		if (sh.pre[o] == SH_NOL || sh.back[o] == SH_NOL || !moves(f, first, o, &by))
			return false;
		if (by)
			return by > -32 && by < 32 && n <= AH_HELD;
		if (n && n <= AH_HELD)
			return true;
	}
	return false;
}
static void loop(nfn& f, u32 h, u64 no)
{
	static elem el[AH_MAX];
	static strd sd[AH_MAX];
	u32 ne = 0, ns = 0, rows = 0;
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		if (!sh_in(b, h))
			continue;
		rows += f.b[b].seq_len;
		//(an inner loop's are its own , and not on a rare way)
		if (sh.lh[b] != h || 2 * sh.w[b] < sh.w[sh.back[h]])
			continue;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			u32 n, k, s;
			bool st;
			opnd q;
			if (!sh_acc(f.n[id].op, &n, &st) || f.gidx[id] >= f.ng)
				continue;
			const s32 back = n == 8 ? 4 : 0;//(a pair's address is its second word's)
			if (by_ptr(f, f.n[id].a[0], h, &q, &k, &s))
			{
				const u32 a = s >> 31 ? 0 - s : s;
				if (st || a < 32 || a > AH_REACH / 2)
					continue;
				u32 j = 0;
				while (j < ns && sd[j].q != q)
					j++;
				if (j == AH_MAX)
					continue;
				if (j == ns)
				{
					strd& x = sd[ns++];
					x.q = q;
					x.step = s;
					x.w.n = 0;
					x.at = id;
					x.each = false;
				}
				reads(sd[j].w, (s32)k - back, n);
				sd[j].each |= cfg_dom(f, b, sh.back[h]);
				continue;
			}
			if (st)
				continue;
			const opnd g = guest(f, f.n[id].a[0], &k);
			lin l = { NIR_NOBLK, 0, 0, false, 0 };
			if (!g || !sum(f, g, h, 1, l) || l.ld == NIR_NOBLK || l.k < 32 || l.k > 4095 || !cfg_dom(f, sh.blk[l.ld], sh.back[h]))
				continue;
			const u32 own = l.c;
			k += own;
			l.c = k;
			u32 j = 0;
			while (j < ne && (!same_num(f, el[j].l.ld, l.ld, h) || el[j].l.k != l.k || el[j].l.base != l.base || (!l.base && l.c - el[j].l.c + l.k > 2 * l.k)))
				j++;
			if (j == AH_MAX)
				continue;
			if (j == ne)
			{
				el[ne].l = l;
				el[ne].w.n = 0;
				el[ne++].at = id;
				//(a function that gets the address reads more of it)
				bool out = false;
				for (u32 x = 0; x < f.nseq && sh.call[h] && !out; x++)
				{
					u32 c;
					out = f.n[f.seq[x]].op == OP_st_slot && sh_in(sh.blk[f.seq[x]], h) && guest(f, f.n[f.seq[x]].a[1], &c) == g && c + own == (l.base ? 0 : l.c);
				}
				if (out)
				{
					reads(el[j].w, 0, 4);
					reads(el[j].w, 28, 4);
				}
			}
			//(a table's address is the base)
			reads(el[j].w, (s32)(l.base ? k : k - el[j].l.c) - back, n);
		}
	}
	for (u32 j = 0; j < ns && !(no & ANP_STRIDES) && !f.oflow; j++)
	{
		strd& x = sd[j];
		s32 n = AH_STEP, b;
		ah_par p;
		const s32 s = (s32)x.step, to = points(x.w, p);
		const auto far = [&](s32 v) { return n * s + v > AH_REACH || n * s + v < -AH_REACH; };
		while (n && (far(p.lo) || far(to)))
			n /= 2;
		if (!x.each || !n || again(f, x.q, h))
			continue;
		dense(p, s);
		for (u32 i = 0; ah_line(p, i, &b); i++)
			sh_node(f, OP_pld, T_NONE, x.q, mk_imm(n * s + b), 0, x.at);
		ah_n[1]++;
	}
	for (u32 j = 0; j < ne && !(no & ANP_AHEAD) && !f.oflow; j++)
	{
		elem& x = el[j];
		const irn& l = f.n[x.l.ld];
		u32 n, k, s;
		bool st;
		opnd q;
		sh_acc(l.op, &n, &st);
		by_ptr(f, l.a[0], h, &q, &k, &s);
		ah_par p;
		p.d = (s32)(k + (sh.call[h] || rows > AH_BIG ? AH_LONG : AH_IDX) * s);
		p.n = (u8)n;
		p.sx = l.op == OP_ld16s || x.l.sx;
		p.k = x.l.k;
		const s32 to = points(x.w, p);
		const s32 at = 4 - (s32)n - p.d, far = p.n == 2 ? 255 : AH_FAR;
		//(d has to fit too , at is up to 3 less)
		if (p.d > AH_FAR || p.d < -AH_FAR || at > far || at < -far || p.lo < -AH_REACH || to > AH_REACH)
			continue;
		const opnd base = x.l.base ? x.l.base : sh_kop(f, x.l.c);
		const u32 w = nir_pool(f, ah_word(p));
		const u32 id = sh_node(f, OP_ahead, T_NONE, q, base, 0, x.at);
		if (f.oflow)
			return;
		f.aux[id] = w;
		f.gidx[id] = f.gidx[x.l.ld];
		ah_n[0]++;
	}
}
void ah_values(nfn& f)
{
	const u64 no = aot_cur.nopass;
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
		if (const u32 h = f.rpo[r]; sh.lh[h] == h && sh.pre[h] != SH_NOL && sh.back[h] != SH_NOL && sh_trips(f, h) == 8)
			loop(f, h, no);
}

//---- rows ----
//(nothing anybody could see)
void ev_ahead(u64* r, const u64* a, u32 aux)
{
}
//x * k = (x + x << a) << s , or (x << a - x) << s ; a 0 : x << s . false : a multiply
bool ah_mul(u32 k, u32* a, bool* neg, u32* s)
{
	*s = (u32)__builtin_ctz(k);
	k >>= *s;
	*a = 0;
	*neg = false;
	if (k == 1)
		return true;
	*neg = (k & (k + 1)) == 0;
	const u32 x = *neg ? k + 1 : k - 1;
	*a = (u32)__builtin_ctz(x);
	return !(x & (x - 1));
}
static bool sel_ahead(sctx& S, u32 id, const irn& n)
{
	const opnd p = s_reg(S, n.a[0], T_PTR), b = s_reg(S, n.a[1], T_I32);
	u32 a, s;
	bool neg;
	const u32 k = ah_parts(S.f->pool[S.f->aux[id]]).k;
	const opnd m = ah_mul(k, &a, &neg, &s) ? 0 : s_const(S, k, T_I32);
	s_add(S, OP_a32_ahead, T_NONE, p, b, m, S.f->aux[id]);
	return true;
}
static bool sel_pld(sctx& S, u32 id, const irn& n)
{
	s_add(S, OP_a32_pld, T_NONE, s_reg(S, n.a[0], T_PTR), n.a[1], 0, 0);
	return true;
}
void a32_sel_ahead_reg(sel_reg_fn* reg)
{
	reg(OP_ahead, sel_ahead);
	reg(OP_pld, sel_pld);
}
bool a32_emit_ahead(ectx& E, u32 id)
{
	nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	if (n.op != OP_a32_ahead && n.op != OP_a32_pld)
		return false;
	//(the jit's runtime has no record for it)
	if (!E.nat && !E.tmode)
		return true;
	const u32 p = hreg_of(f, n.a[0]);
	if (n.op == OP_a32_pld)
	{
		verify(a_pld(c, p, 3 - imm_val(n.a[1])));
		return true;
	}
	const ah_par x = ah_parts(f.pool[f.aux[id]]);
	const u32 b = hreg_of(f, n.a[1]);
	const s32 o = 4 - (s32)x.n - x.d;
	if (E.nat)
		e_fault(E, id, 0, 0);
	verify(x.n == 4 ? a_ldr(c, A32_IP, p, o) : x.n == 1 ? a_ldrb(c, A32_IP, p, o)
	                                           : x.sx   ? a_ldrsh(c, A32_IP, p, o)
	                                                    : a_ldrh(c, A32_IP, p, o));
	u32 a, s;
	bool neg;
	if (!ah_mul(x.k, &a, &neg, &s))
		a_mla(c, A32_IP, A32_IP, hreg_of(f, n.a[2]), b);
	else
	{
		if (neg)
			a_rsb(c, A32_IP, A32_IP, a_reg(A32_IP, AS_LSL, a));
		else if (a)
			a_add(c, A32_IP, A32_IP, a_reg(A32_IP, AS_LSL, a));
		a_add(c, A32_IP, b, a_reg(A32_IP, AS_LSL, s));
	}
	a_bic(c, A32_IP, A32_IP, a_imm(E.tmode ? 0x80000000 : gmem_ea_mask()));
	a_sub(c, A32_IP, A32_BASE, a_reg(A32_IP));
	s32 at;
	for (u32 i = 0; ah_line(x, i, &at); i++)
		verify(a_pld(c, A32_IP, 3 - at));
	return true;
}
