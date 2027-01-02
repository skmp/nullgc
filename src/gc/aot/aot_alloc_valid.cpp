//P_alloc's result against what it was made of , with nothing of the allocator's own but the h_phi rows (where a phi is) : what
//every register unit , spill slot and context slot holds is followed over all ways , as values of the function before (a
//constant : its bits) . a row has to be there , in its place , and find in its operands' registers the values it had as operands ;
//the ways into a block have to bring what its phis take ; a state map has to say what the value map said , from places that have it
#include "aot_opt.h"
#include "aot_alloc.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/ra.h"
#include <stdarg.h>

#define VU0 0//units of the general registers
#define VU1 16//of the vfp bank
#define VSL 80//spill slots
#define VCX (VSL + AL_SLOTS)//the context's
#define VLOC (VCX + S_GUEST_END)
#define VTOP 0xFFFFFFFFu//no way here yet
#define VNV (NIR_MAXN * 2)
#define VK (VNV + 1)//constants from here
#define VKH (1u << 17)

struct va_st
{
	u32 in[NIR_MAXB][VLOC], out[NIR_MAXB][VLOC];
	u64 kb[VKH];//constants' bits
	u8 kn[VKH];
	u32 canon[VNV];//a phi like one before it in its block : that one
	u16 owner[NIR_MAXN];//a node's block before
	u8 again[NIR_MAXN];//a load of the context the allocator makes once more
	u16 org[NIR_MAXB];//a block of a way : where it comes from
	u16 pred[2][NIR_MAXB * 2 + 2];
	u32 pofs[2][NIR_MAXB + 1];
	u16 st[NIR_MAXB], idx[NIR_MAXB * 2 + 2];
	u16 ord[NIR_MAXB];//its place among them
	u8 seen[NIR_MAXB], reach[NIR_MAXB];
	const nfn *f, *w;
	char* err;
	u32 cap;
	bool bad;
	u16 put[CV_IN];//what the next call is passed (h_cvput) , before
	u32 nput;
};
static va_st V;

static void bad(const char* fmt, ...) NGC_PRINTF(1, 2);
static void bad(const char* fmt, ...)
{
	if (!V.bad && V.cap)
	{
		va_list a;
		va_start(a, fmt);
		vsnprintf(V.err, V.cap, fmt, a);
		va_end(a);
	}
	V.bad = true;
}
//wide : 8 bytes of it (0 and 0.0 aren't the same : a slot stored as one is half of the other)
static u32 k_of(u64 bits, bool wide)
{
	const u8 kn = wide ? 2 : 1;
	u32 h = (u32)(((bits + kn) * 0x9E3779B97F4A7C15ull) >> 47);
	for (u32 i = 0; i < VKH; i++, h = (h + 1) & (VKH - 1))
	{
		if (!V.kn[h])
		{
			V.kn[h] = kn;
			V.kb[h] = bits;
		}
		if (V.kb[h] == bits && V.kn[h] == kn)
			return VK + h;
	}
	bad("too many constants");
	return 0;
}
//an operand of the function before (wide : a constant's a double) as a value : 0 none
static u32 val(opnd o, bool wide = false)
{
	const nfn& w = *V.w;
	if (okind(o) == K_IMM)
		return k_of((u32)imm_val(o), wide);
	if (okind(o) == K_POOL)
		return k_of(w.pool[pool_idx(o)], wide);
	if (okind(o) != K_VAL)
		return 0;
	const irn& n = w.n[val_id(o)];
	if (n.op == OP_h_const)
		return k_of(n.a[0] ? w.pool[pool_idx(n.a[0])] : w.aux[val_id(o)], n.ty == T_F64);
	return V.canon[val_id(o) * 2 + val_res(o)];
}
static u32 own(u32 id, u32 r)
{
	return V.canon[id * 2 + r];
}
template<typename T>
static void each_unit(u32 hr, T fn)
{
	const u32 b = hr_bank(kA32, hr) ? VU1 : VU0;
	for (u64 m = hr_units(kA32, hr); m; m &= m - 1)
		fn(b + (u32)__builtin_ctzll(m));
}
//what register hr holds (0 : nothing known , or not one thing)
static u32 reg(const u32* s, u32 hr)
{
	u32 c = VTOP;
	if (hr_cls(hr) >= kA32.ncls || hr_reg(hr) >= kA32.cls[hr_cls(hr)].nregs)
		return 0;
	each_unit(hr, [&](u32 u) { c = c == VTOP || c == s[u] ? s[u] : 0; });
	return c;
}
static void set(u32* s, u32 hr, u32 c)
{
	each_unit(hr, [&](u32 u) { s[u] = c; });
}
static void preds(const nfn& f, u32 q)
{
	u32 n = 0;
	static u32 cnt[NIR_MAXB + 1];
	memset(cnt, 0, sizeof(cnt));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 s = 0; s < 2; s++)
			if (f.b[b].succ[s] != NIR_NOBLK && !(s && f.b[b].succ[0] == f.b[b].succ[1]))
				cnt[f.b[b].succ[s]]++;
	for (u32 b = 0; b < f.nb; b++)
	{
		V.pofs[q][b] = n;
		n += cnt[b];
		cnt[b] = V.pofs[q][b];
	}
	V.pofs[q][f.nb] = n;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 s = 0; s < 2; s++)
			if (f.b[b].succ[s] != NIR_NOBLK && !(s && f.b[b].succ[0] == f.b[b].succ[1]))
				V.pred[q][cnt[f.b[b].succ[s]]++] = (u16)b;
}

//what row id may write of the context
static bool writes(u32 id, sset* x)
{
	const irn& n = V.w->n[id];
	const u32 fl = kOps[n.op].fl;
	*x = ss_all();
	if (const ir_eff* e = nir_known_eff(*V.w, id))
	{
		*x = e->out;
		ss_or(*x, e->chg);
		for (u32 k = 0; k < V.nput; k++)
			ss_add(*x, slot_of(V.w->n[V.put[k]].a[0]));
		return !(fl & OF_TERM);
	}
	if (n.op == OP_a32_ltst)
	{
		*x = ss_none();
		for (u32 k = 0; k < 2; k++)
			ss_add(*x, slot_of(n.a[0]) + (S_PS1 - S_PS0) * k);
		return true;
	}
	if (n.op == OP_h_gblk || n.op == OP_h_gchg || n.op == OP_h_stctx || n.op == OP_h_chk_npc || n.op == OP_a32_al4 || n.op == OP_a32_al4g || n.op == OP_a32_stm || (hopi(n.op).hf & HF_MEM))
		return false;
	return (fl & (OF_CALL | OF_SIDE)) != 0;
}
//---- state maps ----
//what the byte of a place names holds , cs : a call's (what the callee may change doesn't count)
static u32 m_reg(const u32* s, u32 hr, bool cs)
{
	if (hr == HR_NONE)
		return 0;
	if (sm_sp(hr))
		return s[VSL + sm_spn(hr)];
	if (hr_cls(hr) >= kA32.ncls)
		return 0;
	if (cs && (hr_units(kA32, hr) & ~kA32.bank[hr_bank(kA32, hr)].callee))
		return 0;
	return reg(s, hr);
}
//a compare's constant
static bool a_k(opnd o, u32* k)
{
	const nfn& w = *V.w;
	const bool c = okind(o) == K_VAL && w.n[val_id(o)].op == OP_h_const;
	*k = c ? w.aux[val_id(o)] : okind(o) == K_IMM ? (u32)imm_val(o)
	                                              : 0;
	return c || okind(o) == K_IMM;
}
static void maps(u32 id, const u32* s)
{
	const nfn &f = *V.f, &w = *V.w;
	const bool cs = (hopi(f.n[id].op).hf & HF_CALL) != 0;
	const u32 l = w.vmap[id], m = f.smap[id];
	sset wr;
	const bool ch = writes(id, &wr);
	static u32 at[S_SYN0];
	memset(at, 0, sizeof(at));
	for (u32 j = 0; m != NIR_NOSMAP && j < f.pool[m]; j++)
	{
		const u32 x = sm_slot(f.pool[m + 1 + j]);
		if (x >= S_SYN0 || at[x])
			return bad("%%%u %s: state map : slot %u", id, op_name(f.n[id].op), x);
		at[x] = m + 1 + j;
		j += sm_words(sm_kind(f.pool[m + 1 + j])) - 1;
	}
	for (u32 j = 0; l != NIR_NOSMAP && j < list_len(w, l); j++)
	{
		const u64 e = w.pool[l + 1 + j];
		const u32 x = vm_slot(e), k = vm_kind(e);
		const opnd o1 = vm_words(k) == 2 ? (opnd)w.pool[l + 1 + ++j] : (opnd)0;
		if (x >= S_SYN0)
			return bad("%%%u: a map of slot %u", id, x);
		const bool wide = k == VMK_VAL && slot_inf(x).ty == T_F64;
		const u32 want = k == VMK_RET ? 0 : val((opnd)e, wide), p = at[x];
		at[x] = 0;
		bool ok = false;
		if (!p)
			ok = x < S_GUEST_END && k <= VMK_WORD && want && s[VCX + x] == want;
		else
		{
			const u64 g = f.pool[p], g1 = sm_words(sm_kind(g)) == 2 ? f.pool[p + 1] : 0;
			const u32 gk = sm_kind(g), lo = sm_loc(g);
			switch (gk)
			{
			case SMK_REG:
				ok = k == VMK_VAL && m_reg(s, lo & 0xFF, cs) == want && lo < 0x100;
				break;
			case SMK_SPILL:
				ok = k == VMK_VAL && lo < AL_SLOTS && s[VSL + lo] == want;
				break;
			case SMK_WORD:
			case SMK_F32:
				ok = k == (gk == SMK_WORD ? VMK_WORD : VMK_F32) && lo < 0x100 && m_reg(s, lo, cs) == want;
				break;
			case SMK_CTX:
				ok = k <= VMK_WORD && lo < S_GUEST_END && s[VCX + lo] == want && !(ch && ss_has(wr, lo));
				break;
			case SMK_RET:
				ok = k == VMK_RET;
				break;
			case SMK_K:
				ok = k <= VMK_WORD && k_of(g1, wide) == want;
				break;
			case SMK_ADD:
				ok = k == VMK_ADD && m_reg(s, lo & 0xFF, cs) == want && k_of((u32)g1, false) == val(o1);
				break;
			case SMK_HPTR:
				ok = k == VMK_HPTR && m_reg(s, lo & 0xFF, cs) == want && (lo >> 8 == HR_NONE ? k_of((u32)g1, false) : m_reg(s, lo >> 8, cs)) == val(o1);
				break;
			case SMK_CMPS:
			case SMK_CMPU: {
				const u32 g2 = k_of((u32)g1, false);
				u32 a, b;
				//(two constants : the word against 0 is what they are)
				if (lo == (HR_NONE | HR_NONE << 8))
					ok = (k == VMK_CMPS || k == VMK_CMPU) && gk == SMK_CMPS && a_k((opnd)e, &a) && a_k(o1, &b) && (s32)g1 == (k == VMK_CMPS ? ((s32)a > (s32)b) - ((s32)a < (s32)b) : (a > b) - (a < b));
				else
					ok = k == (gk == SMK_CMPS ? VMK_CMPS : VMK_CMPU) && ((lo & 0xFF) == HR_NONE ? g2 : m_reg(s, lo & 0xFF, cs)) == want && (lo >> 8 == HR_NONE ? g2 : m_reg(s, lo >> 8, cs)) == val(o1);
				break;
			}
			}
		}
		if (!ok)
			return bad("%%%u %s: state map : slot %u isn't what it was", id, op_name(f.n[id].op), x);
	}
	for (u32 x = 0; x < S_SYN0; x++)
		if (at[x])
			return bad("%%%u %s: state map : slot %u , nothing said so", id, op_name(f.n[id].op), x);
}

//---- a block ----
static void redef(u32* s, u32 c)
{
	for (u32 i = 0; i < VLOC; i++)
		if (s[i] == c)
			s[i] = 0;
}
//a node of the allocator's
static void moved(u32 id, u32* s, bool chk)
{
	const nfn& f = *V.f;
	const irn& n = f.n[id];
	const u32 hr = f.hreg[id][0];
	auto from = [&](opnd o) { return okind(o) == K_VAL ? reg(s, f.hreg[val_id(o)][val_res(o)]) : 0; };
	auto slot = [&]() {
		const s32 k = okind(n.a[0]) == K_IMM ? imm_val(n.a[0]) : -1;
		if (k < 0 || k >= f.nspill)
			bad("%%%u %s: slot %d", id, op_name(n.op), k);
		return V.bad ? 0u : (u32)k;
	};
	u32 c = 0;
	switch (n.op)
	{
	case OP_h_spill:
		s[VSL + slot()] = from(n.a[1]);
		return;
	case OP_h_copy:
		c = from(n.a[0]);
		if (okind(n.a[0]) == K_VAL && hr_cls(f.hreg[val_id(n.a[0])][val_res(n.a[0])]) != hr_cls(hr))
			bad("%%%u h_copy: over classes", id);
		break;
	case OP_h_fill:
		c = s[VSL + slot()];
		break;
	case OP_h_ldctx:
		c = slot_of(n.a[0]) < S_GUEST_END ? s[VCX + slot_of(n.a[0])] : 0;
		break;
	case OP_h_const:
		c = k_of(n.a[0] ? f.pool[pool_idx(n.a[0])] : f.aux[id], n.ty == T_F64);
		break;
	default:
		bad("%%%u %s: not one of the allocator's", id, op_name(n.op));
		return;
	}
	if (hr == HR_NONE || (hr_units(kA32, hr) & ~kA32.bank[hr_bank(kA32, hr)].alloc))
		return bad("%%%u %s: in no register it may have", id, op_name(n.op));
	if (chk && !c)
		bad("%%%u %s: moves nothing known", id, op_name(n.op));
	set(s, hr, c);
}
static bool same_op(opnd a, opnd b)
{
	if (okind(a) == K_BLK && okind(b) == K_BLK)
		return blk_id(a) == blk_id(b) || (blk_id(a) >= V.w->nb && blk_id(a) < V.f->nb && V.f->b[blk_id(a)].succ[0] == blk_id(b) && V.f->b[blk_id(a)].succ[1] == NIR_NOBLK);
	return a == b;
}
//a row that was there
static void row(u32 id, u32* s, bool chk)
{
	const nfn &f = *V.f, &w = *V.w;
	const irn &n = f.n[id], &o = w.n[id];
	const op_info& p = kOps[n.op];
	const hop_info& h = hopi(n.op);
	if (n.op != o.op || n.ty != o.ty || f.aux[id] != w.aux[id] || f.gidx[id] != w.gidx[id])
		return bad("%%%u %s: was %s", id, op_name(n.op), op_name(o.op));
	u64 cl[2], us[2] = { 0, 0 };
	for (u32 k = 0; k < 2; k++)
		cl[k] = hop_clob(kA32, n.op, k);
	for (u32 k = 0; k < p.na; k++)
	{
		const hcon& c = h.a[k];
		if (okind(o.a[k]) != K_VAL || c.k == HK_NONE)
		{
			if (!same_op(n.a[k], o.a[k]))
				bad("%%%u %s: operand %u was another", id, op_name(n.op), k);
			continue;
		}
		if (okind(n.a[k]) != K_VAL)
			return bad("%%%u %s: operand %u isn't a value", id, op_name(n.op), k);
		const u32 hr = f.hreg[val_id(n.a[k])][val_res(n.a[k])];
		if (hr == HR_NONE || hr_cls(hr) != hd_cls(kA32, res_ty(w.n[val_id(o.a[k])], val_res(o.a[k]))))
			return bad("%%%u %s: operand %u in no register of its class", id, op_name(n.op), k);
		if (hr_cls(hr) == A32C_P && hr_reg(hr) >= 16 && a32_p_low(w, id, k))
			return bad("%%%u %s: operand %u is read by halves , its register has none", id, op_name(n.op), k);
		if (chk && reg(s, hr) != val(o.a[k]))
			return bad("%%%u %s: operand %u (%%%u) isn't in its register", id, op_name(n.op), k, val_id(o.a[k]));
		if (h_fix_a(w, id, k) != HR_NONE && hr != h_fix_a(w, id, k))
			return bad("%%%u %s: operand %u not in the row's register", id, op_name(n.op), k);
		const u32 b = hr_bank(kA32, hr);
		if ((h.hf & (HF_SCR | HF_ECLOB)) && (hr_units(kA32, hr) & cl[b]))
			return bad("%%%u %s: operand %u in a scratch register", id, op_name(n.op), k);
		us[b] |= hr_units(kA32, hr);
	}
	if (n.op == OP_h_cvput && o.a[1])
	{
		if (V.nput == CV_IN || (n.a[1] & OV_KILL))
			return bad("%%%u %s: not up to the call", id, op_name(n.op));
		V.put[V.nput++] = (u16)id;
	}
	const bool go = (p.fl & (OF_CALL | OF_TERM)) != 0;
	for (u32 k = 0; k < V.nput && go && chk; k++)
		if (const irn& q = w.n[V.put[k]]; cv_hr(w.aux[V.put[k]]) != HR_NONE && reg(s, cv_hr(w.aux[V.put[k]])) != val(q.a[1], q.ty == T_F64))
			return bad("%%%u %s: what %%%u passes isn't there any more", id, op_name(n.op), V.put[k]);
	if (chk)
		maps(id, s);
	//what is dead from here on holds nothing (a use later of the same register is wrong)
	for (u32 k = 0; k < p.na; k++)
		if (okind(n.a[k]) == K_VAL && (n.a[k] & OV_KILL))
			set(s, f.hreg[val_id(n.a[k])][val_res(n.a[k])], 0);
	for (u64 m = cl[0]; m; m &= m - 1)
		s[VU0 + __builtin_ctzll(m)] = 0;
	for (u64 m = cl[1]; m; m &= m - 1)
		s[VU1 + __builtin_ctzll(m)] = 0;
	sset x;
	if (n.op == OP_h_stctx)
	{
		const u32 t = slot_of(n.a[0]);
		if (t < S_GUEST_END)
			s[VCX + t] = okind(o.a[1]) == K_VAL && res_ty(w.n[val_id(o.a[1])], val_res(o.a[1])) != o.ty ? 0 : val(o.a[1], o.ty == T_F64);
	}
	else if (writes(id, &x))
		for (u32 t = 0; t < S_GUEST_END; t++)
			if (ss_has(x, t))
				s[VCX + t] = 0;
	if (go)
		V.nput = 0;
	u64 rs[2] = { 0, 0 };
	for (u32 r = 0; r < p.nr; r++)
	{
		const u32 hr = f.hreg[id][r];
		if (h.r[r].k == HK_NONE)
			continue;
		if (hr == HR_NONE || hr_cls(hr) != hd_cls(kA32, res_ty(n, r)) || hr_reg(hr) >= kA32.cls[hr_cls(hr)].nregs || (hr_units(kA32, hr) & ~kA32.bank[hr_bank(kA32, hr)].alloc))
			return bad("%%%u %s: result %u in no register it may have", id, op_name(n.op), r);
		if (hr_cls(hr) == A32C_P && hr_reg(hr) >= 16 && a32_p_low(w, id, 3))
			return bad("%%%u %s: the result is written by halves , its register has none", id, op_name(n.op));
		const u32 b = hr_bank(kA32, hr);
		const u64 u = hr_units(kA32, hr);
		const u32 fix = h_fix_r(w, id, r);
		if (fix != HR_NONE ? hr != fix : (u & cl[b]) != 0)
			return bad("%%%u %s: result %u in the wrong register", id, op_name(n.op), r);
		if (h.r[r].k == HK_TIED && okind(n.a[h.r[r].reg]) == K_VAL && hr != f.hreg[val_id(n.a[h.r[r].reg])][val_res(n.a[h.r[r].reg])])
			return bad("%%%u %s: result %u not in its operand's register", id, op_name(n.op), r);
		for (u32 k = 0; k < p.na && h.r[r].k == HK_TIED; k++)
			if (k != h.r[r].reg && okind(n.a[k]) == K_VAL && h.a[k].k != HK_NONE && f.hreg[val_id(n.a[k])][val_res(n.a[k])] == hr)
				return bad("%%%u %s: operand %u where a result is tied", id, op_name(n.op), k);
		if (u & rs[b])
			return bad("%%%u %s: two results in one register", id, op_name(n.op));
		rs[b] |= u;
		redef(s, own(id, r));
		set(s, hr, own(id, r));
	}
	if (n.op == OP_h_ldctx && slot_of(n.a[0]) < S_GUEST_END && !s[VCX + slot_of(n.a[0])])
		s[VCX + slot_of(n.a[0])] = own(id, 0);
}
//a row nobody reads , or that is made where it is read
static bool may_go(u32 op)
{
	return op == OP_h_const || op == OP_h_ldctx || op == OP_a32_setcc || op == OP_a32_crf || op == OP_a32_csel || op == OP_a32_fcrw || ((kOps[op].fl & OF_PURE) && !(hopi(op).hf & HF_WF));
}
static void block(u32 b, u32* s, bool chk)
{
	const nfn &f = *V.f, &w = *V.w;
	V.nput = 0;
	u32 i = blk_beg(f, b);
	const u32 e = blk_lim(f, b);
	for (; i < e && f.n[f.seq[i]].op == OP_h_phi; i++)
		;
	const u32 n0 = b < w.nb ? blk_beg(w, b) : 0, n1 = b < w.nb ? blk_lim(w, b) : 0;
	for (u32 j = n0; j <= n1 && !V.bad; j++)
	{
		if (j < n1 && w.n[w.seq[j]].op == OP_h_phi)
			continue;
		//the next that was there before
		u32 q = i;
		while (q < e && f.seq[q] >= w.nn)
			q++;
		if (const u32 id = j < n1 ? w.seq[j] : ~0u; j < n1 && (q == e || f.seq[q] != id))
		{
			if (!may_go(w.n[id].op))
				return bad("%%%u %s: gone", id, op_name(w.n[id].op));
			for (u32 r = 0; r < kOps[w.n[id].op].nr && w.n[id].op != OP_h_const; r++)
				redef(s, own(id, r));
			//(what was known of it is as true : the name that is asked for)
			if (w.n[id].op == OP_h_ldctx && slot_of(w.n[id].a[0]) < S_GUEST_END && (V.again[id] || !s[VCX + slot_of(w.n[id].a[0])]))
				s[VCX + slot_of(w.n[id].a[0])] = own(id, 0);
			continue;
		}
		//(the allocator's before it)
		for (; i < q && !V.bad; i++)
		{
			if (b >= w.nb && i + 1 == e)
				break;
			if (!(f.n[f.seq[i]].fl & NF_RA))
				return bad("%%%u: made of nothing", f.seq[i]);
			moved(f.seq[i], s, chk);
		}
		if (j == n1)
			break;
		if (!V.bad)
			row(f.seq[i++], s, chk);
	}
	if (!V.bad && (b < w.nb ? i != e : i + 1 != e || f.n[f.seq[i]].op != OP_h_br))
		bad("b%u: rows out of place", b);
}
//the k-th way in before of the block way q comes from , as f.pred's of b
static u32 way_of(u32 b, u32 q)
{
	const u32 p = V.org[q];
	for (u32 k = V.pofs[1][b]; k < V.pofs[1][b + 1]; k++)
		if (V.pred[1][k] == p)
			return k - V.pofs[1][b];
	return ~0u;
}
//where the h_phi rows of b say they are : a place , ~0 none
static u32 phi_at(u32 id, u32* hr)
{
	const nfn& f = *V.f;
	*hr = f.hreg[id][0];
	if (*hr != HR_NONE)
		return ~0u;
	return f.aux[id] & AL_MEM ? VSL + (f.aux[id] & 0xFF) : f.aux[id] & AL_CTX ? VCX + (f.aux[id] & 0xFF)
	                                                                          : ~0u;
}
//fn(phi , register , place) for the phis of b that say where they are . one way in : what that brings , moved behind the phis
template<typename T>
static void claims(u32 b, T fn)
{
	const nfn& f = *V.f;
	if (V.pofs[0][b + 1] - V.pofs[0][b] == 1)
		return;
	for (u32 j = blk_beg(f, b); j < blk_lim(f, b) && f.n[f.seq[j]].op == OP_h_phi; j++)
		if (const u32 id = f.seq[j]; id < V.w->nn)//(the allocator's own : checked where they are used)
		{
			u32 hr;
			const u32 at = phi_at(id, &hr);
			if (hr != HR_NONE || at != ~0u)
				fn(id, hr, at);
		}
}
//young : nothing on a way back isn't known to be lost yet (any end of the rounds after those is right)
static u32 way_out(u32 b, u32 q, u32 i, bool young)
{
	const u32 v = V.out[q][i];
	return !v && young && V.ord[q] >= V.ord[b] ? VTOP : v;
}
static void meet(u32 b, u32* s, bool young)
{
	const nfn& w = *V.w;
	const u32 p0 = V.pofs[0][b], p1 = V.pofs[0][b + 1];
	if (!b)
	{
		memset(s, 0, VLOC * 4);
		return;
	}
	memset(s, 0xFF, VLOC * 4);
	for (u32 k = p0; k < p1; k++)
	{
		const u32 q = V.pred[0][k];
		if (!V.seen[q])
			continue;
		for (u32 i = 0; i < VLOC; i++)
			if (const u32 v = way_out(b, q, i, young); v != VTOP)
				s[i] = s[i] == VTOP || s[i] == v ? v : 0;
	}
	if (b >= w.nb)
		return;
	static u32 raw[VLOC];
	memcpy(raw, s, sizeof(raw));
	//a value of a phi here from before isn't it any more
	const u32 n0 = blk_beg(w, b), n1 = blk_lim(w, b);
	for (u32 i = 0; i < VLOC; i++)
		if (s[i] && s[i] < VK && w.n[(s[i] - 1) / 2].op == OP_h_phi && V.owner[(s[i] - 1) / 2] == b)
			s[i] = 0;
	for (u32 j = n0; j < n1 && w.n[w.seq[j]].op == OP_h_phi; j++)
	{
		const u32 id = w.seq[j], l = pool_idx(w.n[id].a[0]);
		//(one no way has it in : not a word of it)
		u8 ok[VLOC];
		memset(ok, 1, sizeof(ok));
		for (u32 k = p0; k < p1; k++)
		{
			const u32 q = V.pred[0][k];
			if (!V.seen[q])
				continue;
			const u32 x = way_of(b, q);
			const u32 c = x == ~0u ? 0 : val(list_at(w, l, x), w.n[id].ty == T_F64);
			for (u32 i = 0; i < VLOC; i++)
				if (const u32 v = way_out(b, q, i, young); v != VTOP)
					ok[i] &= c && v == c;
		}
		u32 hr;
		const u32 at = phi_at(id, &hr);
		for (u32 i = 0; i < VLOC; i++)
		{
			bool mine = i == at;
			if (hr != HR_NONE && i < VSL)
				each_unit(hr, [&](u32 u) { mine |= u == i; });
			if (ok[i] && (mine || (!raw[i] && !s[i])))
				s[i] = own(id, 0);
		}
	}
	//what the rows say is taken for so , at the end each way in has to bring it
	claims(b, [&](u32 id, u32 hr, u32 at) {
		if (hr != HR_NONE)
			set(s, hr, own(id, 0));
		else
			s[at] = own(id, 0);
	});
}

bool aot_alloc_validate(const nfn& f, const nfn& was, char* err, u32 errcap)
{
	V.f = &f;
	V.w = &was;
	V.err = err;
	V.cap = errcap;
	V.bad = false;
	if (!(f.props & P_GRA) || f.nb < was.nb || f.nspill > AL_SLOTS)
	{
		bad("not registers over blocks");
		return false;
	}
	memset(V.kn, 0, sizeof(V.kn));
	memset(V.seen, 0, f.nb);
	memset(V.again, 0, was.nn);
	for (u32 i = was.nn; i < f.nn; i++)
		if (f.n[i].op == OP_h_ldctx && okind((opnd)f.aux[i]) == K_VAL && val_id((opnd)f.aux[i]) < was.nn)
			V.again[val_id((opnd)f.aux[i])] = 1;
	preds(f, 0);
	preds(was, 1);
	for (u32 b = 0; b < was.nb; b++)
		for (u32 i = blk_beg(was, b); i < blk_lim(was, b); i++)
		{
			const u32 id = was.seq[i];
			V.owner[id] = (u16)b;
			V.canon[id * 2] = id * 2 + 1;
			V.canon[id * 2 + 1] = id * 2 + 2;
		}
	//phis of the same values are one (as far as one look finds them)
	for (u32 r = 0, b = 0; r < was.nrpo && (b = was.rpo[r], true); r++)
		for (u32 i = blk_beg(was, b); i < blk_lim(was, b) && was.n[was.seq[i]].op == OP_h_phi; i++)
		{
			//one value on all ways : that (its def is before the phi on all of them , one more of it comes with a phi again)
			const irn& n = was.n[was.seq[i]];
			const u32 l = pool_idx(n.a[0]);
			u32 c = val(list_at(was, l, 0), n.ty == T_F64);
			for (u32 k = 1; k < list_len(was, l); k++)
				c = c == val(list_at(was, l, k), n.ty == T_F64) ? c : 0;
			if (c)
			{
				V.canon[was.seq[i] * 2] = c;
				continue;
			}
			for (u32 j = blk_beg(was, b); j < i; j++)
			{
				const irn &x = was.n[was.seq[i]], &y = was.n[was.seq[j]];
				const u32 lx = pool_idx(x.a[0]), ly = pool_idx(y.a[0]);
				bool eq = x.ty == y.ty;
				for (u32 k = 0; k < list_len(was, lx) && eq; k++)
					eq = val(list_at(was, lx, k), x.ty == T_F64) == val(list_at(was, ly, k), x.ty == T_F64);
				if (eq)
					V.canon[was.seq[i] * 2] = V.canon[was.seq[j] * 2];
			}
		}
	for (u32 b = 0; b < f.nb; b++)
	{
		V.org[b] = (u16)b;
		if (b < was.nb)
			continue;
		if (V.pofs[0][b + 1] - V.pofs[0][b] < 1)
			bad("b%u: leads from nowhere", b);
		else
			V.org[b] = V.pred[0][V.pofs[0][b]];
	}
	//(in reverse post order)
	u32 n = 0, sp = 0;
	static u8 at[NIR_MAXB];
	memset(at, 0, f.nb);
	memset(V.reach, 0, f.nb);
	V.st[sp++] = 0;
	V.reach[0] = 1;
	while (sp)
	{
		const u32 b = V.st[sp - 1];
		if (at[b] == 2)
		{
			V.idx[n++] = (u16)b;
			sp--;
			continue;
		}
		const u32 t = f.b[b].succ[at[b]++];
		if (t != NIR_NOBLK && !V.reach[t])
		{
			V.reach[t] = 1;
			V.st[sp++] = (u16)t;
		}
	}
	for (u32 i = 0; i < n; i++)
		V.ord[V.idx[i]] = (u16)(n - i);
	//(young : until nothing changes , or long enough)
	bool chg = true, young = true;
	for (u32 q = 0, q0 = 0; (chg || young) && !V.bad; q++)
	{
		if (young && (!chg || q == 24))
		{
			young = false;
			q0 = q;
		}
		chg = false;
		if (q > 200)
			bad("no end to it");
		for (u32 i = n; i-- > 0 && !V.bad;)
		{
			const u32 b = V.idx[i];
			static u32 s[VLOC];
			meet(b, s, young);
			//(what was lost stays lost , once the phis had time to come round)
			for (u32 k = 0; k < VLOC && !young && q > q0 + 12; k++)
				if (V.in[b][k] == 0)
					s[k] = 0;
			if (V.seen[b] && !memcmp(s, V.in[b], sizeof(s)))
				continue;
			memcpy(V.in[b], s, sizeof(s));
			block(b, s, false);
			V.seen[b] = 1;
			memcpy(V.out[b], s, sizeof(s));
			chg = true;
		}
	}
	for (u32 i = n; i-- > 0 && !V.bad;)
	{
		const u32 b = V.idx[i];
		static u32 s[VLOC];
		memcpy(s, V.in[b], sizeof(s));
		claims(b, [&](u32 id, u32 hr, u32 at) {
			for (u32 k = V.pofs[0][b]; k < V.pofs[0][b + 1]; k++)
			{
				const u32 q = V.pred[0][k], x = way_of(b, q);
				const u32 c = x == ~0u || !V.reach[q] ? 0 : val(list_at(was, pool_idx(was.n[id].a[0]), x), was.n[id].ty == T_F64);
				if (V.reach[q] && (!c || (hr != HR_NONE ? reg(V.out[q], hr) : V.out[q][at]) != c))
					bad("%%%u h_phi: b%u brings something else", id, q);
			}
		});
		block(b, s, true);
	}
	return !V.bad;
}
