//a function's native frame (docs/dynarec/AOT-STAGES.md stage 1) : P_frame , after ra : what the function saves and where , calls and
//returns as host calls , tail calls , jump tables . the rows' code (a32_emit_frame) , the rules (aot_frame_valid)
#include "aot_opt.h"
#include "aot_alloc.h"
#include "aot_nat.h"
#include <stdarg.h>
#include "gc/gc_context.h"
#include "gc/gekko/gisa.h"
#include "gc/jit/passes.h"
#include "gc/jit/ra.h"

//---- the registers ----
u32 an_gmap(const nfn& f, u32 id)
{
	u32 m = 0;
	for (u32 j = 0, l = f.smap[id]; l != NIR_NOSMAP && j < f.pool[l]; j += sm_words(sm_kind(f.pool[l + 1 + j])))
	{
		const u32 k = sm_kind(f.pool[l + 1 + j]), x = sm_loc(f.pool[l + 1 + j]);
		if (k == SMK_HOME || k == SMK_SPILL || k == SMK_CMP || k == SMK_K || k == SMK_CTX || k == SMK_RET)
			continue;
		if (hr_cls(x & 0xFF) == A32C_G)
			m |= 1u << hr_reg(x & 0xFF);
		if ((k == SMK_HPTR || k == SMK_CMPS || k == SMK_CMPU) && hr_cls(x >> 8) == A32C_G)
			m |= 1u << hr_reg(x >> 8);
	}
	return m;
}
void an_gprs(const nfn& f, u32 id, u32* use, u32* def)
{
	const irn& n = f.n[id];
	*use = *def = 0;
	//(says where a value is)
	if (n.op == OP_h_phi)
		return;
	*use = an_gmap(f, id);
	for (u32 k = 0; k < kOps[n.op].na; k++)
		if (okind(n.a[k]) == K_VAL)
			if (const u32 h = f.hreg[val_id(n.a[k])][val_res(n.a[k])]; h != HR_NONE)
				*use |= hr_bank(*f.hd, h) ? 0 : (u32)hr_units(*f.hd, h);
	*def = (u32)hop_clob(*f.hd, n.op, 0) | (n.op == OP_a32_sw ? 1u << f.aux[id] : 0u);
	for (u32 r = 0; r < 2; r++)
		if (f.hreg[id][r] != HR_NONE)
			*def |= hr_bank(*f.hd, f.hreg[id][r]) ? 0 : (u32)hr_units(*f.hd, f.hreg[id][r]);
}
void an_live(const nfn& f, u32* out)
{
	memset(out, 0, f.nb * sizeof(out[0]));
	//(only the allocator has values in registers over blocks)
	for (bool any = (f.props & P_GRA) != 0; any;)
	{
		any = false;
		for (u32 k = f.nrpo; k-- > 0;)
		{
			const u32 b = f.rpo[k];
			u32 on = out[b], use, def;
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				an_gprs(f, f.seq[i], &use, &def);
				on = (on & ~def) | use;
			}
			for (u32 p = 0; p < f.b[b].npred; p++)
			{
				u32& o = out[f.pred[f.b[b].pred_ofs + p]];
				any |= (on & ~o) != 0;
				o |= on;
			}
		}
	}
}

//---- the frame ----
static INLINE u32 name_of(const irn& n)
{
	return (n.op == OP_h_ldctx || n.op == OP_h_stctx) && slot_of(n.a[0]) >= S_SYN0 ? slot_of(n.a[0]) - S_SYN0 : AOT_NONE;
}
void an_layout(const nfn& f, an_lay& l)
{
	u32 fl = 0, k = 0;
	memset(l.nm, 0, sizeof(l.nm));
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		const u32 s = name_of(n);
		if (s != AOT_NONE)
			l.nm[s] = 1;
		else if (n.op == OP_a32_pflg)
			fl |= f.aux[f.seq[i]] & 0xFFFF;
	}
	for (u32 i = 0; i < S_SYN_END - S_SYN0; i++)
		if (l.nm[i])
			l.nm[i] = (u16)k++;
	const u32 nf = fl ? (32u - (u32)__builtin_clz(fl) + 1) / 2 : 0u;
	l.spl = 0;
	l.pfl = 8 * f.nspill;
	l.syn = l.pfl + 8 * nf;
	l.slots = f.nspill + nf + k;
}
//what a node takes of the frame : registers it has to have saved (gprs , d registers) , a place . false : nothing
static bool takes(const nfn& f, u32 id, u32* g, u32* d)
{
	const hdesc& hd = *f.hd;
	const irn& n = f.n[id];
	u64 u[HB_MAX] = { 0, 0, 0, 0 };
	const u32 was = h_was(n.op);
	if (was == OP_h_ret)
		return false;
	u[0] = hopi(n.op).clob[0];
	u[1] = hopi(n.op).clob[1];
	for (u32 r = 0; r < 2; r++)
		if (f.hreg[id][r] != HR_NONE)
			u[hr_bank(hd, f.hreg[id][r])] |= hr_units(hd, f.hreg[id][r]);
	if (n.op == OP_h_pinwr)
		u[hr_bank(hd, f.aux[id])] |= hr_units(hd, f.aux[id]);
	u32 gs = (u32)u[0] & (A32_GCALLEE | 1u << A_LR), ds = 0;
	gs |= (hopi(n.op).hf & HF_CALL) || (n.op == OP_a32_sw && f.aux[id] == A_LR) ? 1u << A_LR : 0u;
	for (u32 k = 8; k < 16; k++)
		ds |= u[1] >> (2 * k) & 3 ? 1u << k : 0u;
	*g |= gs;
	*d |= ds;
	return gs || ds || name_of(n) != AOT_NONE || n.op == OP_h_spill || n.op == OP_h_fill || n.op == OP_a32_pflg || (n.op == OP_a32_fpst);
}
//r[] : the blocks x leads to , itself only by a way back
static void reach(const nfn& f, u32 x, u8* r)
{
	static u16 st[NIR_MAXB];
	u32 n = 0;
	memset(r, 0, f.nb);
	st[n++] = (u16)x;
	while (n)
	{
		const irb& b = f.b[st[--n]];
		for (u32 s = 0; s < 2; s++)
			if (b.succ[s] != NIR_NOBLK && !r[b.succ[s]])
			{
				r[b.succ[s]] = 1;
				st[n++] = b.succ[s];
			}
	}
}
//the block the prologue goes in : ahead of everything that needs it , in no loop , on the way to a block always or never .
//NIR_NOBLK : no frame
static u32 place(const nfn& f, u32* g, u32* d)
{
	u32 x = NIR_NOBLK;
	for (u32 i = 0; i < f.nrpo; i++)
	{
		const u32 b = f.rpo[i];
		bool t = false;
		for (u32 k = blk_beg(f, b); k < blk_lim(f, b); k++)
			t |= takes(f, f.seq[k], g, d);
		if (!t)
			continue;
		while (x != NIR_NOBLK && !cfg_dom(f, x, b))
			x = f.idom[x];
		x = x == NIR_NOBLK ? b : x;
	}
	if (x == NIR_NOBLK)
		return x;
	static u8 r[NIR_MAXB];
	for (; x; x = f.idom[x])
	{
		reach(f, x, r);
		//(a table goes past its cases)
		bool ok = !r[x] && (!f.b[x].seq_len || f.n[f.seq[blk_lim(f, x) - 1]].op != OP_a32_swc);
		for (u32 i = 0; i < f.nrpo && ok; i++)
			ok = !r[f.rpo[i]] || cfg_dom(f, x, f.rpo[i]);
		if (ok)
			break;
	}
	return x;
}

//---- tail calls ----
//what is between a call and the ret behind it : 1 it doesn't want anything of the callee's , it can go ahead of the call too ,
//2 it goes there
static u8 mv[NIR_MAXN];
static u32 tgt;//those take the register the call goes to : this one has it , HR_NONE : they don't
#define TG_SPILL 0x100//they take all that are free : a slot of its own
static bool ahead_of(const nfn& f, u32 id, const ir_eff& x, u32 i, u32 k)
{
	const irn& n = f.n[id];
	for (u32 a = 0; a < kOps[n.op].na; a++)
		if (okind(n.a[a]) == K_VAL)
			for (u32 q = i + 1; q < k; q++)
				if (f.seq[q] == val_id(n.a[a]) && !mv[f.seq[q]])
					return false;
	if (n.op == OP_h_ldctx)
	{
		const u32 s = slot_of(n.a[0]);
		return s >= S_SYN0 || !((x.fl & EF_UNK) || ss_has(x.out, s) || ss_has(x.chg, s));
	}
	//(a pin the call's reload has written)
	for (u32 q = i + 1; q < k && n.op == OP_h_pinrd; q++)
		if (f.n[f.seq[q]].op == OP_h_pinwr && f.aux[f.seq[q]] == f.hreg[id][0])
			return false;
	return n.op != OP_h_pinwr;
}
//seq[i] a call : the ret comes right behind it (loads of what nobody reads any more between them , stores of what the callers want
//that were put off until here , the callee doesn't know of those slots : they and what they need go ahead of the call) . the ret's
//index , 0 : no
static u32 tail_at(const nfn& f, u32 b0, u32 i, u32 e)
{
	const irn& c = f.n[f.seq[i]];
	const ir_eff& x = f.eff[opay(c.a[h_effk(c.op)]) & 0xFFFF];
	if ((h_was(c.op) != OP_h_call && h_was(c.op) != OP_h_call_ind) || (x.fl & EF_NORET))
		return 0;
	//(a guest call w/ lk comes back here)
	const u32 gi = f.gidx[f.seq[i]];
	if (gi < f.ng && (f.g[gi].word & 1))
		return 0;
	u32 j = i + 1, ng = 0, np = 0;
	while (i + 1 + ng < e && f.n[f.seq[i + 1 + ng]].op == OP_h_cvget)
		ng++;
	for (; j < e && f.n[f.seq[j]].op != OP_h_ret; j++)
	{
		const u32 id = f.seq[j];
		const irn& n = f.n[id];
		//(its results are the function's , where they are)
		if (n.op == OP_h_cvget)
		{
			mv[id] = 0;
			continue;
		}
		if (n.op == OP_h_cvput)
		{
			bool ok = false;
			for (u32 q = i + 1; q <= i + ng; q++)
				ok |= okind(n.a[1]) == K_VAL && val_id(n.a[1]) == f.seq[q] && f.aux[f.seq[q]] == f.aux[id] && f.n[f.seq[q]].a[0] == n.a[0];
			if (!ok)
				return 0;
			mv[id] = 0;
			np++;
			continue;
		}
		//(fN as f32s : both lanes , a mark for some of them . a look whether it is : the callee doesn't make it so)
		const bool lt = n.op == OP_a32_ltst || n.op == OP_a32_ltmk;
		const bool st = n.op == OP_h_stctx || n.op == OP_a32_fpst || lt;
		mv[id] = ahead_of(f, id, x, i, j);
		if (st)
		{
			const u32 s0 = slot_of(n.a[0]), ns = n.op == OP_a32_ltmk ? f.aux[id] & 15 : 1;
			bool no = !mv[id] || s0 >= S_SYN0 || (x.fl & EF_UNK);
			for (u32 k = 0; k < (lt ? 2 * ns : 1) && !no; k++)
			{
				const u32 s = s0 + k / 2 + 32 * (k & 1);
				no = ss_has(x.chg, s) || ss_has(x.in, s) || ss_has(x.out, s);
			}
			if (no)
				return 0;
			mv[id] = 2;
		}
		else if (n.op == OP_a32_ltlk && !(x.fl & EF_UNK) && !(ss_has(x.chg, slot_of(n.a[0])) && ss_has(x.chg, slot_of(n.a[0]) + 32)))
			mv[id] = 2;
		else if (n.op == OP_h_pinwr ? !(n.fl & NF_SITE) : n.op != OP_h_ldctx && n.op != OP_h_fill && n.op != OP_h_pinrd && (kOps[n.op].fl & (OF_CALL | OF_SIDE | OF_TIME | OF_SYNC | OF_EXIT | OF_TERM | OF_MEMR | OF_MEMW)))
			return 0;
	}
	if (j == e || ng != np)
		return 0;
	//(whatever the ret looks at : a jump , the guest goes where the callee goes back to) . what the stores need
	bool fl = false;
	u64 g = 0;
	const u32 t = h_was(c.op) == OP_h_call_ind ? hreg_of(f, c.a[0]) : (u32)HR_NONE;
	for (u32 k = j; k-- > i + 1;)
	{
		const u32 id = f.seq[k];
		const irn& n = f.n[id];
		if (fl && (hopi(n.op).hf & HF_WF))
		{
			mv[id] = mv[id] ? 2 : 0;
			fl = false;
			if (!mv[id])
				return 0;
		}
		if (mv[id] != 2)
			continue;
		fl |= (hopi(n.op).hf & HF_RF) != 0;
		for (u32 a = 0; a < kOps[n.op].na; a++)
			for (u32 q = i + 1; q < k && okind(n.a[a]) == K_VAL; q++)
				if (f.seq[q] == val_id(n.a[a]))
					mv[f.seq[q]] = 2;
		g |= hop_clob(*f.hd, n.op, 0);
		if (kOps[n.op].nr && f.hreg[id][0] != HR_NONE && hr_cls(f.hreg[id][0]) == A32C_G)
			g |= 1ull << hr_reg(f.hreg[id][0]);
	}
	//(what goes ahead goes in between the arguments and the call)
	for (u32 k = i; k-- > b0 && g && !(kOps[f.n[f.seq[k]].op].fl & OF_CALL);)
		if (f.n[f.seq[k]].op == OP_h_cvput)
			return 0;
	tgt = HR_NONE;
	if (fl || t == HR_NONE || !(g >> t & 1))
		return fl ? 0 : j;
	//(what is alive over the call isn't in these)
	static const u8 free_[] = { A32_IP, 0, 1, 2, 3 };
	for (u32 k = 0; k < sizeof(free_) && tgt == HR_NONE; k++)
		tgt = g >> free_[k] & 1 ? (u32)HR_NONE : free_[k];
	if (tgt == HR_NONE)
		tgt = f.nspill < AL_SLOTS ? (u32)TG_SPILL : (u32)HR_NONE;
	return tgt == HR_NONE ? 0 : j;
}
//.. those of (i , j) go ahead of it : the stores and what they store
static void ahead(nfn& f, u32 i, u32 j)
{
	for (u32 k = i + 1; k < j; k++)
		if (mv[f.seq[k]] == 2)
			nb_keep(f, f.seq[k]);
}
static u32 tail_eff(nfn& f, const irn& c, const irn& ret)
{
	ir_eff x = f.eff[opay(c.a[h_effk(c.op)]) & 0xFFFF];
	const ir_eff& r = f.eff[opay(ret.a[1]) & 0xFFFF];
	if (f.neff >= f.maxeff)
	{
		nir_fail(f, "frame: no room for a record");
		return 0;
	}
	sset w = r.fl & EF_UNK ? ss_all() : r.in;
	ss_andn(w, x.out);
	ss_or(x.in, w);
	x.fl |= r.fl & EF_UNK;
	f.eff[f.neff] = x;
	return f.neff++;
}

//---- jump tables ----
//a register for the table's address next to the index in v , out : what has something behind it . lr (it is saved then) if nothing else
//is free
static bool sw_ok(const nfn& f, u32 v, u32 out, u32 r)
{
	bool ok = v != r && !(out >> r & 1);
	for (u32 i = 0; i < f.npin; i++)
		ok &= f.pin[i].hr != r;
	return ok && (r == A32_IP || r == A_LR || ((f.props & P_GRA) && r < 4));
}
static u32 sw_reg(const nfn& f, u32 v, u32 out)
{
	static const u8 t[] = { A32_IP, 0, 1, 2, 3, A_LR };
	for (u32 k = 0; k < sizeof(t); k++)
		if (sw_ok(f, v, out, t[k]))
			return t[k];
	return HR_NONE;
}
//b : the first of a chain of compares w/ each target of a table , all of them known : the compare (its index) , 0 : no
static u32 sw_at(const nfn& f, u32 b, const u32* out)
{
	if (!(f.b[b].fl & BF_SW) || !aot_cur.p || aot_cur.fn >= aot_cur.p->fn.n)
		return 0;
	for (u32 i = 0; i < f.b[b].npred; i++)
		if (f.b[f.pred[f.b[b].pred_ofs + i]].fl & BF_SW)
			return 0;
	const aot_prog& p = *aot_cur.p;
	const u32 gi = f.gidx[f.seq[blk_lim(f, b) - 1]];
	bool all = false;
	for (u32 i = 0; i < p.jt.n && gi < f.ng && !all; i++)
		all = p.jt[i].pc == f.g[gi].gpc && p.jt[i].all;
	u32 cmp = 0;
	for (u32 x = b; all; x = f.b[x].succ[1])
	{
		//(nothing in them but the compare)
		const u32 b0 = blk_beg(f, x), e = blk_lim(f, x);
		if (f.b[x].seq_len < 3 || f.n[f.seq[e - 1]].op != OP_a32_bcc || imm_val(f.n[f.seq[e - 1]].a[0]) != 0 || f.n[f.seq[e - 2]].op != OP_a32_cmp || f.b[x].succ[1] == NIR_NOBLK)
			return 0;
		for (u32 i = b0; i < e - 2; i++)
		{
			const u32 op = f.n[f.seq[i]].op;
			if (op != OP_h_pinrd && op != OP_h_ldctx && op != OP_h_const && op != OP_a32_bic)
				return 0;
			//(they go w/ the compares , but for the first one's)
			if ((f.props & P_GRA) && x != b && hr_cls(f.hreg[f.seq[i]][0]) == A32C_G && (out[x] >> hr_reg(f.hreg[f.seq[i]][0]) & 1))
				return 0;
		}
		const irn& c = f.n[f.seq[e - 2]];
		u32 k = okind(c.a[1]) == K_IMM ? (u32)imm_val(c.a[1]) : 0;
		if (okind(c.a[1]) == K_VAL && f.n[val_id(c.a[1])].op == OP_h_const)
			k = f.aux[val_id(c.a[1])];
		if (k != f.b[x].tpc || (k & 3) || okind(c.a[0]) != K_VAL)
			return 0;
		cmp = x == b ? e - 2 : cmp;
		if (!(f.b[f.b[x].succ[1]].fl & BF_SW))
			return sw_reg(f, hreg_of(f, f.n[f.seq[cmp]].a[0]), out[b]) != HR_NONE ? cmp : 0;
		if (f.b[f.b[x].succ[1]].npred != 1)
			return 0;
	}
	return 0;
}

//---- the pass ----
//only for compare c , live : registers behind it
static bool is_const_of(const nfn& f, u32 id, const irn& c, u32 live)
{
	return f.n[id].op == OP_h_const && okind(c.a[1]) == K_VAL && val_id(c.a[1]) == id && !((f.props & P_GRA) && live >> hr_reg(f.hreg[id][0]) & 1);
}
//a row at the head of block b
static void put_head(nfn& f, u32 b, u16 op)
{
	nb_begin(f);
	for (u32 k = 0; k < f.nb; k++)
	{
		nb_at(f, (u16)k);
		u32 i = blk_beg(f, k);
		//(what says where a value is has no code)
		for (; i < blk_lim(f, k) && f.n[f.seq[i]].op == OP_h_phi; i++)
			nb_keep(f, f.seq[i]);
		if (k == b)
			nb_add(f, op, T_NONE, 0, 0, 0, 0, NIR_NOGI);
		for (; i < blk_lim(f, k); i++)
			nb_keep(f, f.seq[i]);
	}
	nb_end(f);
	cfg_build(f);
}
//last uses anew (a tail call's ret had one , a table's constants)
static void kills(nfn& f)
{
	static u16 seen[NIR_MAXN][2];//by block + 1
	memset(seen, 0, f.nn * sizeof(seen[0]));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
		{
			irn& n = f.n[f.seq[i]];
			for (u32 k = 0; k < kOps[n.op].na; k++)
				if (okind(n.a[k]) == K_VAL)
					n.a[k] = seen[val_id(n.a[k])][val_res(n.a[k])] == b + 1 || n.op == OP_h_cvput ? n.a[k] & ~OV_KILL : n.a[k] | OV_KILL;
			for (u32 k = 0; k < kOps[n.op].na; k++)
				if (okind(n.a[k]) == K_VAL)
					seen[val_id(n.a[k])][val_res(n.a[k])] = (u16)(b + 1);
		}
}
static void frame_run(nfn& f, const jit_profile&)
{
	if (!(f.props & P_CFG))
		cfg_build(f);
	const aot_prog* p = aot_cur.p;
	const bool in = p && aot_cur.fn < p->fn.n;
	f.fr.on = 1;
	f.fr.chk = p && !(p->cfg->assume & AA_LR_PAIRED);
	//looked at on entry : not in one that calls nothing and has no loop
	u32 calls = 0, ind = 0, heads = 0;
	for (u32 i = 0; i < f.nrpo; i++)
		for (u32 k = blk_beg(f, f.rpo[i]); k < blk_lim(f, f.rpo[i]); k++)
		{
			const u32 op = f.n[f.seq[k]].op;
			calls += op == OP_h_call || op == OP_h_call_ind;
			ind += op == OP_h_call_ind;
			heads += op == OP_h_gblk;
		}
	//a table's blocks : 1 a case , 2 the last , 3 nobody gets there , the index's compare at the first one's
	static u8 r[NIR_MAXB], sw[NIR_MAXB];
	static u16 ix[NIR_MAXB];
	static u32 out[NIR_MAXB];
	an_live(f, out);
	memset(sw, 0, f.nb);
	for (u32 b = 0; b < f.nb; b++)
	{
		ix[b] = f.rpoi[b] != NIR_NOBLK ? (u16)sw_at(f, b, out) : (u16)0;
		//(one case : a compare is as good)
		if (ix[b] && !(f.b[f.b[b].succ[1]].fl & BF_SW))
			ix[b] = 0;
		for (u32 x = b; ix[b] && (f.b[x].fl & BF_SW); x = f.b[x].succ[1])
		{
			sw[x] = f.b[f.b[x].succ[1]].fl & BF_SW ? 1 : 2;
			//(nothing leads to the way for another index then)
			if (sw[x] == 2 && f.b[f.b[x].succ[1]].npred == 1 && f.b[f.b[x].succ[1]].succ[0] == NIR_NOBLK)
				sw[f.b[x].succ[1]] = 3;
		}
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow && !f.fail; b++)
	{
		nb_at(f, (u16)b);
		const u32 b0 = blk_beg(f, b), e = blk_lim(f, b);
		if (sw[b] == 3)
		{
			nb_add(f, OP_h_br, T_NONE, mk_blk(b), 0, 0, 0, f.gidx[f.seq[b0]]);
			continue;
		}
		if (sw[b])
		{
			const opnd t = f.n[f.seq[e - 1]].a[1], nx = f.n[f.seq[e - 1]].a[2];
			const u16 gi = f.gidx[f.seq[e - 1]];
			if (!ix[b])
			{
				nb_add(f, OP_a32_swc, T_NONE, t, sw[b] == 2 ? 0 : nx, 0, 0, gi);
				continue;
			}
			const irn& x = f.n[f.seq[ix[b]]];
			for (u32 i = b0; i < ix[b]; i++)
				if (!is_const_of(f, f.seq[i], x, out[b]))
					nb_keep(f, f.seq[i]);
			nb_add(f, OP_a32_sw, T_NONE, x.a[0], t, nx, sw_reg(f, hreg_of(f, x.a[0]), out[b]), gi);
			continue;
		}
		for (u32 i = b0; i < e && !f.fail; i++)
		{
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			if (n.op == OP_h_gblk || n.op == OP_h_gchg)
			{
				bool look = n.op == OP_h_gblk;
				if (look && !calls && heads == 1)
				{
					reach(f, b, r);
					look = r[b];
				}
				n.op = look ? OP_a32_gblk : OP_a32_gchg;
				n.a[0] = mk_imm((s32)jit_blen(f, f.gidx[id]));
				if (!look)
					f.smap[id] = NIR_NOSMAP;
			}
			else if (n.op == OP_h_call || n.op == OP_h_call_ind)
			{
				const u32 j = f.rpoi[b] != NIR_NOBLK ? tail_at(f, b0, i, e) : 0;
				if (j)
				{
					if (tgt != HR_NONE)
					{
						const opnd s = mk_imm((s32)f.nspill);
						const u16 y = tgt == TG_SPILL ? nb_add(f, OP_h_spill, T_I32, s, n.a[0], 0, 0, f.gidx[id]) : nb_add(f, OP_h_copy, T_I32, n.a[0], 0, 0, 0, f.gidx[id]);
						f.hreg[y][0] = tgt == TG_SPILL ? (u8)HR_NONE : mk_hr(A32C_G, tgt);
						n.a[0] = tgt == TG_SPILL ? s : mk_val(y, 0);
					}
					ahead(f, i, j);
					if (tgt == TG_SPILL)
					{
						const u16 y = nb_add(f, OP_h_fill, T_I32, n.a[0], 0, 0, 0, f.gidx[id]);
						f.hreg[y][0] = mk_hr(A32C_G, A32_IP);
						n.a[0] = mk_val(y, 0);
						f.nspill++;
					}
					const u32 x = tail_eff(f, n, f.n[f.seq[j]]);
					if (n.op == OP_h_call)
						nb_add(f, OP_a32_tail, T_NONE, mk_ext(x), 0, 0, f.aux[id], f.gidx[id]);
					else
						nb_add(f, OP_a32_taili, T_NONE, n.a[0], mk_ext(x), 0, 0, f.gidx[id]);
					break;
				}
				const u32 gi = f.gidx[id];
				if (gi < f.ng && !(f.g[gi].word & 1) && !(f.eff[opay(n.a[h_effk(n.op)]) & 0xFFFF].fl & EF_NORET) && f.rpoi[b] != NIR_NOBLK)
				{
					//(it comes back to wherever the function goes back to : no place to say)
					nir_fail(f, "frame: %%%u: a tail call w/ something behind it", id);
					break;
				}
				n.op = n.op == OP_h_call ? OP_a32_call : OP_a32_calli;
			}
			else if (n.op == OP_h_ret)
			{
				nb_add(f, OP_a32_fchg, T_NONE, mk_imm(0), 0, 0, 0, f.gidx[id]);
				n.op = OP_a32_fret;
				//(a return to an address nobody takes for the caller's)
				f.aux[id] = n.a[0] && !f.fr.chk;
			}
			nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
	if (f.oflow || f.fail)
		return;
	nir_succ_from_terms(f);
	cfg_build(f);
	kills(f);
	//what is saved and where
	u32 g = 0, d = 0;
	const u32 x = place(f, &g, &d);
	an_lay* l = (an_lay*)malloc(sizeof(an_lay));
	verify(l != 0);
	an_layout(f, *l);
	//(there may be slots nobody uses any more)
	f.fr.slots = x == NIR_NOBLK ? 0 : (u16)l->slots;
	free(l);
	if (d)
	{
		f.fr.d0 = (u8)__builtin_ctz(d);
		f.fr.nd = (u8)(32 - __builtin_clz(d) - f.fr.d0);
	}
	//(an even number : lr , its pop is the return then , or r11 , that never changes)
	if (__builtin_popcount(g) & 1)
		g |= g >> A_LR & 1 ? 1u << A32_BASE : 1u << A_LR;
	f.fr.g = (u16)g;
	const bool stk = ind || (in && (p->fn[aot_cur.fn].fl & AFN_REC));
	if (x != NIR_NOBLK && (g || d || f.fr.slots))
		put_head(f, x, OP_a32_prol);
	if (stk)
		put_head(f, 0, OP_a32_stk);
}
const jit_pass P_frame = { "frame", frame_run, P_HIR | P_RA, 0, 0 };

//---- what it has to be ----
static bool bad(char* err, u32 errcap, const char* fmt, ...) NGC_PRINTF(3, 4);
static bool bad(char* err, u32 errcap, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	vsnprintf(err, errcap, fmt, a);
	va_end(a);
	return false;
}
//(what the insn changed may be loaded again in between : it is left at the insn's site)
static bool after_interp(const nfn& f, u32 b, u32 k)
{
	while (k > blk_beg(f, b) && (f.n[f.seq[k - 1]].op == OP_h_ldctx || f.n[f.seq[k - 1]].op == OP_h_pinwr))
		k--;
	return k > blk_beg(f, b) && f.n[f.seq[k - 1]].op == OP_h_interp;
}
bool aot_frame_valid(const nfn& f, char* err, u32 errcap)
{
	static s32 bias[NIR_MAXN];
	if (!(f.props & P_CFG))
		return bad(err, errcap, "frame: no cfg");
	u32 at = NIR_NOBLK, npro = 0;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op == OP_a32_prol)
			{
				at = b;
				npro++;
				u32 k = blk_beg(f, b);
				while (f.n[f.seq[k]].op == OP_h_phi || (f.n[f.seq[k]].op == OP_a32_stk && k + 1 == i))
					k++;
				if (i != k)
					return bad(err, errcap, "frame: b%u: the prologue isn't at its head", b);
			}
	const bool any = f.fr.g || f.fr.nd || f.fr.slots;
	if (npro != any)
		return bad(err, errcap, "frame: %u prologues", npro);
	if ((__builtin_popcount(f.fr.g) & 1) || (f.fr.g & ~(A32_GCALLEE | 1u << A32_BASE | 1u << A_LR)))
		return bad(err, errcap, "frame: saves 0x%X", f.fr.g);
	static u8 r[NIR_MAXB];
	if (any)
	{
		reach(f, at, r);
		if (f.rpoi[at] == NIR_NOBLK || r[at])
			return bad(err, errcap, "frame: b%u: the prologue is in a loop", at);
	}
	static an_lay l;
	an_layout(f, l);
	if (any && l.slots > f.fr.slots)
		return bad(err, errcap, "frame: %u slots , it needs %u", f.fr.slots, l.slots);
	static u32 out[NIR_MAXB];
	an_live(f, out);
	const u32 dm = f.fr.nd ? ((1u << f.fr.nd) - 1) << f.fr.d0 : 0u;
	for (u32 i = 0; i < f.nrpo; i++)
	{
		const u32 b = f.rpo[i];
		const bool fr = any && cfg_dom(f, at, b);
		for (u32 k = blk_beg(f, b); k < blk_lim(f, b); k++)
		{
			const u32 id = f.seq[k], op = f.n[id].op;
			u32 g = 0, d = 0;
			const bool t = !f.fr.side && takes(f, id, &g, &d);
			if (t && !fr)
				return bad(err, errcap, "frame: %%%u %s: before the prologue", id, op_name(op));
			if ((g & ~f.fr.g) || (d & ~dm))
				return bad(err, errcap, "frame: %%%u %s: a register nobody saves", id, op_name(op));
			if (op == OP_h_call || op == OP_h_call_ind || op == OP_h_ret || op == OP_h_gblk || op == OP_h_gchg)
				return bad(err, errcap, "frame: %%%u %s: no native row", id, op_name(op));
			if (op == OP_a32_stk && (b || k != blk_beg(f, b)))
				return bad(err, errcap, "frame: %%%u: not at the entry", id);
			if (op == OP_a32_fret && (k == blk_beg(f, b) || f.n[f.seq[k - 1]].op != OP_a32_fchg))
				return bad(err, errcap, "frame: %%%u: the flags aren't the last charge's", id);
			if (op == OP_h_chk_npc && !after_interp(f, b, k))
				return bad(err, errcap, "frame: %%%u: not behind its insn", id);
			if (op == OP_a32_swc && (k != blk_beg(f, b) || f.b[b].npred != 1 || !(f.b[b].fl & BF_SW) || (f.b[b].tpc & 3)))
				return bad(err, errcap, "frame: %%%u: not a table's case", id);
			if (op == OP_a32_sw && !sw_ok(f, hreg_of(f, f.n[id].a[0]), out[b], f.aux[id]))
				return bad(err, errcap, "frame: %%%u: its table's register is somebody's", id);
			//(their callee doesn't come back w/ this frame)
			if ((op == OP_a32_call || op == OP_a32_calli) && f.smap[id] != NIR_NOSMAP)
				for (u32 j = 0, p = f.smap[id]; j < f.pool[p]; j += sm_words(sm_kind(f.pool[p + 1 + j])))
					if (sm_kind(f.pool[p + 1 + j]) == SMK_SPILL && sm_loc(f.pool[p + 1 + j]) >= f.nspill)
						return bad(err, errcap, "frame: %%%u: a spill slot past the frame's", id);
		}
		if (any && !fr && r[b])
			return bad(err, errcap, "frame: b%u: w/ or w/o a frame", b);
	}
	return an_bias(f, bias, err, errcap);
}

//---- code ----
//r10 -= n , the flags from the last one (n < 65536)
static void charge(cbuf& c, u32 n, bool s)
{
	if (a32_modimm(n) < 0)
	{
		a_dp_i(c, AD_SUB, 0, A32_DC, A32_DC, n & 0xFF);
		n &= ~0xFFu;
	}
	a_dp_i(c, AD_SUB, s, A32_DC, A32_DC, n);
}
//sp +- n
static void move_sp(cbuf& c, u32 n, bool up)
{
	if (a32_modimm(n) < 0)
	{
		a_dp_i(c, up ? AD_ADD : AD_SUB, 0, A_SP, A_SP, n & 0xFF);
		n &= ~0xFFu;
	}
	a_dp_i(c, up ? AD_ADD : AD_SUB, 0, A_SP, A_SP, n);
}
static void epilogue(ectx& E, bool ret)
{
	const nir_frame& x = E.f->fr;
	cbuf& c = *E.c;
	const bool fr = an_framed(E);
	if (fr && x.slots)
		move_sp(c, x.slots * 8, true);
	if (fr && x.nd)
		a_vpop(c, x.d0, x.nd);
	const bool lr = fr && (x.g >> A_LR & 1);
	if (fr && x.g)
		a_pop(c, lr && ret ? (x.g & ~(1u << A_LR)) | 1u << A_PC : x.g);
	if (ret && !lr)
		a_bx(c, A_LR);
}
bool a32_emit_frame(ectx& E, u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	cbuf& c = *E.c;
	const nir_frame& x = f.fr;
	switch (n.op)
	{
	case OP_a32_stk: {
		a_ldr(c, A32_IP, A32_BASE, a32_cofs(CTX_OFS(AN_SP_LIM)));
		a_cmp(c, A_SP, a_reg(A32_IP));
		e_cold_br(E, e_cold(E, ECK_FRAME, id), AC_LS);
		return true;
	}
	case OP_a32_prol:
		if (x.g)
			a_push(c, x.g);
		if (x.nd)
			a_vpush(c, x.d0, x.nd);
		if (x.slots)
			move_sp(c, x.slots * 8, false);
		return true;
	case OP_a32_gblk: {
		const u32 k = (u32)imm_val(n.a[0]);
		const bool one = a32_modimm(k) >= 0;
		//(as rt_a32_gblk's)
		if (one && k)
			charge(c, k, true);
		else
			a_cmp(c, A32_DC, a_imm(0));
		if (!an_look(E, id, ANS_TIME, f.aux[id], one ? k : 0, AC_LE))
		{
			const u32 ci = e_cold(E, ECK_FRAME, id);
			if (ci >= ECOLD_MAX)
				return true;
			e_cold_br(E, ci, AC_LE);
			E.cold[ci].back = c.len;
		}
		if (!one)
			charge(c, k, false);
		return true;
	}
	case OP_a32_gchg:
		if (imm_val(n.a[0]))
			charge(c, (u32)imm_val(n.a[0]), false);
		return true;
	case OP_a32_fchg:
		if (imm_val(n.a[0]))
			charge(c, (u32)imm_val(n.a[0]), true);
		else
			a_cmp(c, A32_DC, a_imm(0));
		return true;
	case OP_a32_call:
	case OP_a32_calli: {
		if (n.op == OP_a32_calli)
			a_mov(c, A32_IP, a_reg(hreg_of(f, n.a[0])));
		an_call(E, id, n.op == OP_a32_call, true);
		if (f.eff[opay(n.a[h_effk(n.op)]) & 0xFFFF].fl & EF_NORET)
			return true;
		if (x.chk)
		{
			const u32 a = f.g[f.gidx[id]].gpc + 4;
			a_movw(c, A_LR, a & 0xFFFF);
			a_movt(c, A_LR, a >> 16);
			a_cmp(c, A32_DC, a_imm(1));
			a_mov(c, A_LR, a_imm(0), AC_LT);
			a_teq(c, A32_IP, a_reg(A_LR));
		}
		an_look(E, id, x.chk ? ANS_BACK : ANS_TIME, f.gidx[id] < f.ng ? f.g[f.gidx[id]].gpc + 4 : 0, 0, x.chk ? AC_NE : AC_LE);
		return true;
	}
	case OP_a32_tail:
		epilogue(E, false);
		an_call(E, id, true, false);
		return true;
	case OP_a32_taili:
		if (hreg_of(f, n.a[0]) != A32_IP)
			a_mov(c, A32_IP, a_reg(hreg_of(f, n.a[0])));
		epilogue(E, false);
		an_call(E, id, false, false);
		return true;
	case OP_a32_fret:
		if (f.aux[id])
		{
			an_leave(E, id, ANS_IND, hreg_of(f, n.a[0]));
			return true;
		}
		if (okind(n.a[0]) == K_VAL)
			a_mov(c, A32_IP, a_reg(hreg_of(f, n.a[0])));
		epilogue(E, true);
		return true;
	case OP_a32_sw:
		an_table(E, id);
		a_ldr(c, A_PC, f.aux[id], a_ix(hreg_of(f, n.a[0])));
		return true;
	case OP_a32_swc:
		return true;
	}
	return false;
}
//out for good , or for a while : back unless there is something to deliver
void a32_emit_frame_tail(ectx& E, u32 i)
{
	const nfn& f = *E.f;
	cbuf& c = *E.c;
	const u32 id = E.cold[i].id;
	const irn& n = f.n[id];
	if (n.op == OP_a32_stk)
	{
		an_leave(E, id, ANS_EXIT, f.pc0);
		return;
	}
	const u32 k = (u32)imm_val(n.a[0]);
	an_look(E, id, ANS_TIME, f.aux[id], a32_modimm(k) >= 0 ? k : 0, AC_AL);
	e_chk(E, a_b(c, c.at + E.cold[i].back), "a cold tail out of reach", id);
}
