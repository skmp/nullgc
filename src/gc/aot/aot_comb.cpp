//the selected rows once more (H , ssa , behind P_a32_mem) , two passes of their own
//P_copies : words loaded off one pointer that go into the gather pipe one behind the other , 16 .. 32 bytes at once through
//  d27-d30 (gpcp) . it is where the first of them was written : the loads behind that come before it , so nothing between the first
//  load and the last write may be anything but pure rows , loads and pipe writes . one word somebody else wants too comes out of the
//  vector (gpcpw) . what isn't known to be ram may be a device : each word is read once , no other load goes over another
//P_fold : a shift by a constant only dp rows want , in the same block : their operand . (P_a32_peep has the pairs that are left) . a
//  compare w/ 0 for eq or ne of a sum made there , or of an and : the flags of that
#include "aot_opt.h"
#include "aot_flow.h"
#include "gc/jit/passes.h"
#include <algorithm>

struct cbs
{
	u16 use[NIR_MAXN], blk[NIR_MAXN], at[NIR_MAXN];//uses , of a value : its block and place there
	u8 act[NIR_MAXN];
	u16 fl[NIR_MAXN];//.. as a single that is made a double
	u8 res[NIR_MAXN];//a word that is a single now : the result (of row as[]) + 1
	u16 as[NIR_MAXN];
};
static cbs K;
u32 cb_n[5];
enum : u8
{
	CA_DROP = 1,
	CA_COPY = 2//row as[id] here
};
static void uses(nfn& f)
{
	memset(K.use, 0, f.nn * sizeof(K.use[0]));
	memset(K.act, 0, f.nn);
	memset(K.fl, 0, f.nn * sizeof(K.fl[0]));
	memset(K.res, 0, f.nn);
	const auto use = [&](opnd o) {
		if (okind(o) == K_VAL)
			K.use[val_id(o)]++;
	};
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			K.blk[id] = (u16)b;
			K.at[id] = (u16)i;
			for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
				use(f.n[id].a[k]);
			if (f.n[id].op == OP_a32_fflds && okind(f.n[id].a[0]) == K_VAL)
				K.fl[val_id(f.n[id].a[0])]++;
			nir_lists(f, id, [&](opnd& o) { use(o); });
		}
}

//---- copies ----
#define CP_MAX 8//words
//row id writes a single's bits , nobody else has them (P_bits) : the row that makes them , else 0xFFFF
static u32 bits_of(const nfn& f, u32 id, u32 b)
{
	const opnd o = f.n[id].a[1];
	return okind(o) == K_VAL && f.n[val_id(o)].op == OP_a32_fsbits && K.use[val_id(o)] == 1 && K.blk[val_id(o)] == b && okind(f.n[val_id(o)].a[0]) == K_VAL ? val_id(o) : 0xFFFF;
}
//row id writes a word into the pipe that was loaded in this block : the load , else 0xFFFF
static u32 word_of(const nfn& f, u32 id, u32 b)
{
	const irn& n = f.n[id];
	if (n.op != OP_a32_gps32 || okind(n.a[1]) != K_VAL)
		return 0xFFFF;
	const u32 x = bits_of(f, id, b), l = val_id(x != 0xFFFF ? f.n[x].a[0] : n.a[1]);
	const irn& m = f.n[l];
	return m.op == OP_a32_hld32 && m.ty == (x != 0xFFFF ? T_F32 : T_I32) && K.blk[l] == b && o_bare(m.a[1]) == o_bare(n.a[0]) ? l : 0xFFFF;
}
//row j writes another word where that of base's next would go , and that one is loaded in front of it all the same : the load
static u32 other_word(const nfn& f, u32 j, u32 b, u32 base, s32 d)
{
	if (f.n[f.seq[j]].op != OP_a32_gps32)
		return 0xFFFF;
	const irn& m = f.n[base];
	for (u32 q = j; q-- > blk_beg(f, b);)
		if (const irn& l = f.n[f.seq[q]]; l.op == OP_a32_hld32 && l.ty == T_I32 && o_bare(l.a[0]) == o_bare(m.a[0]) && o_bare(l.a[1]) == o_bare(m.a[1]) && hma_d(f.pool[f.aux[f.seq[q]]]) == d)
			return f.seq[q];
	return 0xFFFF;
}
//only in registers , or a charge (what is copied at once has the time of its first word)
static bool nothing(const nfn& f, u32 id)
{
	const u32 op = h_was(f.n[id].op);
	return (kOps[op].fl & OF_PURE) || op == OP_gchg || op == OP_h_gchg || op == OP_a32_pld || op == OP_a32_ahead || op == OP_a32_ntput;
}
//may go up over a load , or a load over it
static bool quiet(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op;
	return nothing(f, id) || (op >= OP_a32_fld8 && op <= OP_a32_fld32) || (op >= OP_a32_hld8 && op <= OP_a32_hld32) || op == OP_a32_hld64 || op == OP_h_const;
}
static bool a_load(const nfn& f, u32 id)
{
	return quiet(f, id) && !nothing(f, id) && f.n[id].op != OP_h_const;
}
static bool sure(const nfn& f, u32 gi)
{
	const u32 c = aot_mem_class(*aot_cur.p, aot_owner(gi), f.g[gi].gpc);
	return c == AMC_STACK || c == AMC_SDA || c == AMC_GLOBAL || (f.g[gi].gfl & GF_RAN);
}
//a load from ram : by its class , or said to be
static bool of_ram(const nfn& f, u32 id)
{
	const u32 gi = f.gidx[id];
	if (!aot_cur.p || gi >= f.ng)
		return false;
	if (sure(f, gi))
		return true;
	aot_cur.assumed |= aot_cur.p->cfg->assume & AA_PTR_RAM;
	return (aot_cur.p->cfg->assume & AA_PTR_RAM) != 0;
}
//somebody in block b wants value l before row i
static bool wanted(nfn& f, u32 l, u32 b, u32 i)
{
	bool r = false;
	for (u32 q = K.at[l]; q < i; q++)
	{
		const u32 id = f.seq[q];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			r |= o_bare(f.n[id].a[k]) == mk_val(l, 0);
		nir_lists(f, id, [&](opnd& o) { r |= o_bare(o) == mk_val(l, 0); });
	}
	return r;
}
static void copies_run(nfn& f, const jit_profile&)
{
	uses(f);
	bool any = false;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u32 st[CP_MAX], ld[CP_MAX], n = 0, j = i, last, ov = 0;//ov : those that are written over again
			if (K.act[f.seq[i]] || (ld[0] = word_of(f, st[0] = f.seq[i], b)) == 0xFFFF)
				continue;
			const s32 d = hma_d(f.pool[f.aux[ld[0]]]);
			//the words behind it , what is in between
			for (; n < CP_MAX && j < blk_lim(f, b); j++)
			{
				const u32 id = f.seq[j];
				u32 l = word_of(f, id, b);
				if (l == 0xFFFF && (l = other_word(f, j, b, ld[0], d + 4 * (s32)n)) != 0xFFFF)
					ov |= 1u << n;
				if (l == 0xFFFF)
				{
					if (!quiet(f, id))
						break;
					continue;
				}
				if (o_bare(f.n[l].a[0]) != o_bare(f.n[ld[0]].a[0]) || o_bare(f.n[id].a[0]) != o_bare(f.n[st[0]].a[0]) || hma_d(f.pool[f.aux[l]]) != d + 4 * (s32)n || imm_val(f.n[id].a[2]) != imm_val(f.n[st[0]].a[2]) + 4 * (s32)n)
					break;
				st[n] = id;
				ld[n++] = l;
			}
			//(in front of the first write : from its load on)
			for (u32 k = 0; k < n; k++)
				for (u32 q = K.at[ld[k]]; q < i; q++)
					if (const u32 id = f.seq[q]; !quiet(f, id) && f.n[id].op != OP_a32_gps8 && f.n[id].op != OP_a32_gps16 && f.n[id].op != OP_a32_gps32)
						n = k;
			u32 w[2] = { 0, 0 }, keep = 0, ord = 0, ns = 0;
			bool sgl = false, mix = false, ram = true;//they stay where the vector is ; not in their order w/ other loads ; all of them ram
			const u32 as = aot_cur.assumed;
			//(as many of them as can be)
			for (n &= ~1u; n >= 4; n -= 2)
			{
				ov &= (1u << n) - 1;
				last = K.at[st[n - 1]];
				//the rows between them must do w/o what is written (a load says how many bytes the pipe has for the guest there)
				bool ok = true;
				for (u32 q = i; q < last && ok; q++)
					if (const u32 id = f.seq[q]; !nothing(f, id) && !a_load(f, id))
						ok = std::find(st, st + n, id) != st + n || std::find(ld, ld + n, id) != ld + n;
				//three cycles a word , 5 + a half each at once , three to get one out (a load of ram stays as well : two)
				u32 lo = i, hi = i, c0 = 0, c1 = 5 + n / 2, no = 0;
				bool own = true;
				ram = true;
				keep = ord = ns = 0;
				sgl = true;
				for (u32 k = 0; k < n; k++)
				{
					const bool over = ov >> k & 1, more = K.use[ld[k]] > !over, r = of_ram(f, ld[k]);
					const bool s = more && ns < 2 && (f.n[ld[k]].ty == T_F32 || K.fl[ld[k]] == K.use[ld[k]] - !over) && !wanted(f, ld[k], b, i), at = more && r && !s;
					c0 += over ? 2 : 3;
					c1 += at ? 2 : 0;
					lo = std::min(lo, (u32)K.at[ld[k]]);
					hi = std::max(hi, K.at[ld[k]] + 1u);
					ram &= r;
					keep |= at ? 1u << k : 0;
					if (more && !at)
					{
						sgl &= s;
						if (ns < 2)
							w[ns] = k;
						ns += s || f.n[ld[k]].ty == T_I32 ? 1 : CP_MAX;//(gpcpw's is an i32)
					}
				}
				//(all of them ram : whatever is in between)
				for (u32 q = lo; q < hi; q++)
				{
					const u32 k = (u32)(std::find(ld, ld + n, f.seq[q]) - ld);
					if (k < n && no++ < 7)//(the eighth is what is left)
						ord |= k << 3 * (no - 1);
					own &= k < n || !a_load(f, f.seq[q]);
				}
				//(both of them after the first one's insn)
				if (ns == 2 && f.gidx[ld[w[0]]] > f.gidx[ld[w[1]]])
					std::swap(w[0], w[1]);
				sgl &= ns == 1 || (ns == 2 && f.gidx[ld[w[1]]] - f.gidx[ld[w[0]]] < 64);
				c1 += ns && !sgl ? 3 : 0;
				mix = !own;
				if (ok && (sgl || ns < 2) && c0 > c1 && (ram || own) && !(ns && wanted(f, ld[w[0]], b, i)))
					break;
			}
			if (n < 4)
			{
				aot_cur.assumed = as;
				continue;
			}
			any = true;
			cb_n[0] += n;
			cb_n[3] += (u32)__builtin_popcount(ov);
			K.act[st[0]] = CA_COPY;
			//(the load somebody wants is the row then , where the first write was)
			const irn s0 = f.n[st[0]];
			const u32 to = ns ? ld[w[0]] : st[0];
			irn& x = f.n[to];
			K.as[st[0]] = (u16)to;
			//(ptr_ram : it isn't after all , the end)
			for (u32 k = 0; k < n; k++)
				if ((mix || (keep >> k & 1)) && f.gidx[ld[k]] < f.ng && !sure(f, f.gidx[ld[k]]))
					f.g[f.gidx[ld[k]]].gfl |= GF_SAID | GF_MOVED, f.g[f.gidx[to]].gfl |= GF_SAID | GF_MOVED;
				else if (ram && f.gidx[ld[k]] < f.ng && (f.g[f.gidx[ld[k]]].gfl & GF_SAID))
					f.g[f.gidx[to]].gfl |= GF_SAID | GF_MOVED;//(.. the config's word for it)
			f.aux[to] = (ns ? w[0] << 20 : 0) | (n / 2) << 16 | (u32)(u16)d;
			x.op = !ns ? OP_a32_gpcp : sgl ? OP_a32_gpcps
			                               : OP_a32_gpcpw;
			if (ns && sgl)
			{
				//(one : its neighbour , nobody's)
				f.aux[to] |= (ns == 2 ? w[1] | (u32)(f.gidx[ld[w[1]]] - f.gidx[to]) << 3 : w[0] ^ 1) << 23;
				x.ty = T_F32;
				K.res[to] = 1;
				if (ns == 2)
				{
					K.res[ld[w[1]]] = 2;
					K.as[ld[w[1]]] = (u16)to;
				}
			}
			x.a[0] = f.n[ld[0]].a[0];
			x.a[1] = s0.a[0];
			x.a[2] = mk_imm((s32)((u32)imm_val(s0.a[2]) | ord << 8));
			f.smap[to] = f.smap[st[0]];
			for (u32 k = 0; k < n; k++)
			{
				K.act[st[k]] |= k && !(ov >> k & 1) ? CA_DROP : 0;
				if (const u32 q = bits_of(f, st[k], b); q != 0xFFFF && !(ov >> k & 1))
					K.act[q] = CA_DROP;
				K.act[ld[k]] = keep >> k & 1 ? 0 : CA_DROP;
			}
		}
	if (!any || f.oflow)
		return;
	const auto to = [&](opnd& o) {
		if (okind(o) == K_VAL && K.res[val_id(o)] == 2)
			o = mk_val(K.as[val_id(o)], 1) | (o & (OV_KILL | OV_WEAK));
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& u = f.n[f.seq[i]];
		if (u.op == OP_a32_fflds && okind(u.a[0]) == K_VAL && K.res[val_id(u.a[0])])
			u.op = OP_a32_ffcvs;
		for (u32 k = 0; k < kOps[u.op].na; k++)
			to(u.a[k]);
		nir_lists(f, f.seq[i], to);
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i], a = K.act[id];
			if (!(a & CA_DROP))
				nb_keep(f, a & CA_COPY ? K.as[id] : (u16)id);
		}
	}
	nb_end(f);
}
const jit_pass P_copies = { "copies", copies_run, P_HIR | P_SSA, 0, P_USES };

//---- fold ----
//row n takes value s (a shift's) shifted : its operand (2 : none) , rev : the others the other way round
static u32 takes(const irn& n, u32 aux, u32 s, bool* rev)
{
	*rev = false;
	if (aux || okind(n.a[0]) != K_VAL || okind(n.a[1]) != K_VAL || val_id(n.a[0]) == val_id(n.a[1]))
		return 2;
	const u32 k = val_id(n.a[1]) == s ? 1 : 0;
	switch (n.op)
	{
	case OP_a32_add:
	case OP_a32_adds:
	case OP_a32_and:
	case OP_a32_orr:
	case OP_a32_eor:
		return k;
	case OP_a32_sub:
	case OP_a32_rsb:
		*rev = !k;
		return k;
	case OP_a32_bic:
	case OP_a32_cmp:
		return k ? 1 : 2;
	}
	return 2;
}
bool cb_carry = true;
//a store whose place may turn out to be no ram : patched it keeps the flags , if somebody wants them , w/ 4 insns more . two of them
//may be a run into the pipe that nobody knows for one : no flags over those
static bool stores(u32 op)
{
	return (op >= OP_a32_fst8 && op <= OP_a32_fst32) || (op >= OP_a32_hst8 && op <= OP_a32_hst32) || op == OP_a32_hst64 || op == OP_a32_fmst || op == OP_a32_fmst2;
}
//cmp x , #0 that only eq and ne are asked of (row i) , x made in its block : by the row that makes it (adds subs rsbs) , an and
//nobody else wants as tst
static bool zero(nfn& f, u32 b, u32 i)
{
	const u32 id = f.seq[i];
	irn& c = f.n[id];
	if (c.op != OP_a32_cmp || f.aux[id] || okind(c.a[0]) != K_VAL || val_res(c.a[0]) || okind(c.a[1]) != K_IMM || imm_val(c.a[1]))
		return false;
	const u32 d = val_id(c.a[0]);
	irn& n = f.n[d];
	if (K.blk[d] != b || n.op == OP_phi || n.op == OP_h_phi)
		return false;
	for (u32 j = i + 1; j < blk_lim(f, b); j++)
	{
		const irn& u = f.n[f.seq[j]];
		const u32 hf = hopi(u.op).hf;
		if ((hf & HF_RF) && ((u.op != OP_a32_bcc && u.op != OP_a32_csel && u.op != OP_a32_setcc) || (u32)imm_val(u.a[0]) > AC_NE))
			return false;
		if (hf & (HF_WF | HF_CALL))
			break;
	}
	//(tst has no other way to say a mask)
	const bool m = okind(n.a[1]) == K_VAL || (okind(n.a[1]) == K_IMM && a32_modimm((u32)imm_val(n.a[1])) >= 0) || (okind(n.a[1]) == K_POOL && a32_modimm((u32)f.pool[pool_idx(n.a[1])]) >= 0);
	if (n.op == OP_a32_and && K.use[d] == 1 && m)
	{
		c.op = OP_a32_tst;
		c.a[0] = o_bare(n.a[0]);
		c.a[1] = o_bare(n.a[1]);
		f.aux[id] = f.aux[d];
		K.act[d] = CA_DROP;
		return true;
	}
	const bool sh = cb_carry && n.op == OP_a32_lsr && okind(n.a[1]) == K_IMM && imm_val(n.a[1]) > 0 && imm_val(n.a[1]) < 32;
	const u32 s = n.op == OP_a32_add ? OP_a32_adds : n.op == OP_a32_sub                                                                    ? OP_a32_subs
	                                                 : n.op == OP_a32_rsb                                                                  ? OP_a32_rsbs
	                                                   : sh                                                                                ? OP_a32_lsrs
	                                                     : n.op == OP_a32_adds || n.op == OP_a32_subs || (cb_carry && n.op == OP_a32_sbcs) ? (u32)n.op
	                                                                                                                                       : 0u;
	//(one that has them as it is , its carry may be asked for in between)
	const u32 rf = s == n.op && cb_carry ? 0u : (u32)HF_RF;
	u32 st = 0;
	for (u32 j = K.at[d] + 1; j < i && s; j++)
	{
		const u32 hf = K.act[f.seq[j]] ? 0u : (u32)hopi(f.n[f.seq[j]].op).hf;
		if (hf & (HF_WF | rf | HF_CALL))
			return false;
		st += stores(f.n[f.seq[j]].op);
	}
	if (st > 1 && cb_carry)
		return false;
	if (!s)
		return false;
	n.op = (u16)s;
	K.act[id] = CA_DROP;
	return true;
}
//cmp ca , #1 (row i) , who asks wants C only : it is there if ca is made of it here and nobody has had the flags since
static bool carry(nfn& f, u32 b, u32 i)
{
	const u32 id = f.seq[i];
	const irn& c = f.n[id];
	if (c.op != OP_a32_cmp || f.aux[id] || okind(c.a[0]) != K_VAL || val_res(c.a[0]) || okind(c.a[1]) != K_IMM || imm_val(c.a[1]) != 1)
		return false;
	const u32 d = val_id(c.a[0]);
	const irn& n = f.n[d];
	if (K.blk[d] != b || n.op != OP_a32_setcc || (u32)imm_val(n.a[0]) != AC_CS)
		return false;
	u32 st = 0;
	for (u32 j = K.at[d] + 1; j < i; j++)
		if (!K.act[f.seq[j]] && ((hopi(f.n[f.seq[j]].op).hf & (HF_WF | HF_CALL)) || (stores(f.n[f.seq[j]].op) && st++)))
			return false;
	for (u32 j = i + 1; j < blk_lim(f, b); j++)
	{
		const irn& u = f.n[f.seq[j]];
		const u32 hf = hopi(u.op).hf;
		if ((hf & HF_RF) && u.op != OP_a32_adcs && u.op != OP_a32_sbcs && u.op != OP_a32_rscs)
			return false;
		if (hf & (HF_WF | HF_CALL))
			break;
	}
	K.act[id] = CA_DROP;
	if (!--K.use[d])
		K.act[d] = CA_DROP;
	return true;
}
static void fold_run(nfn& f, const jit_profile&)
{
	uses(f);
	bool any = false;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn s = f.n[id];
			const u32 t = s.op == OP_a32_lsl ? AS_LSL : s.op == OP_a32_lsr   ? AS_LSR
			                                            : s.op == OP_a32_asr ? AS_ASR
			                                                                 : 0xFFu;
			if (t == 0xFF || okind(s.a[0]) != K_VAL || okind(s.a[1]) != K_IMM || imm_val(s.a[1]) < 1 || imm_val(s.a[1]) > 31 || !K.use[id] || K.use[id] > 2)
				continue;
			u32 at[2], n = 0;
			bool rev;
			for (u32 j = i + 1; j < blk_lim(f, b) && n < K.use[id]; j++)
			{
				const irn& u = f.n[f.seq[j]];
				bool it = false;
				for (u32 k = 0; k < kOps[u.op].na; k++)
					it |= okind(u.a[k]) == K_VAL && val_id(u.a[k]) == id;
				if (it && takes(u, f.aux[f.seq[j]], id, &rev) == 2)
					break;
				if (it)
					at[n++] = f.seq[j];
			}
			if (n != K.use[id])
				continue;
			for (u32 k = 0; k < n; k++)
			{
				irn& u = f.n[at[k]];
				const u32 o = takes(u, 0, id, &rev);
				const opnd x = u.a[o ? 0 : 1];
				u.op = !rev ? u.op : u.op == OP_a32_sub ? (u16)OP_a32_rsb
				                                        : (u16)OP_a32_sub;
				u.a[0] = x;
				u.a[1] = o_bare(s.a[0]);
				//(ops_a32.def : the shifter)
				f.aux[at[k]] = t << 5 | (u32)imm_val(s.a[1]);
			}
			K.act[id] = CA_DROP;
			cb_n[1]++;
			any = true;
		}
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (cb_carry && carry(f, b, i))
			{
				cb_n[4]++;
				any = true;
			}
			else if (!K.act[f.seq[i]] && zero(f, b, i))
			{
				cb_n[2]++;
				any = true;
			}
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!K.act[f.seq[i]])
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}
const jit_pass P_fold = { "fold", fold_run, P_HIR | P_SSA, 0, P_USES };
