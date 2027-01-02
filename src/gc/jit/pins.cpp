//pins (pins.h) , core
#include "pins.h"
#include "ra.h"
#include "passes.h"
#include "a32_regs.h"
#include "rt.h"

pin_stats pin_st;

#if NGC_AOT
#define PN_MAXB NIR_MAXB
#define PN_MAXCP 16384
typedef u32 pn_ix;
#else
#define PN_MAXB 128//blocks (a region has at most 16 guest blocks , their exits and side blocks)
#define PN_MAXCP 1024
typedef u16 pn_ix;//a value : node * 2 + result
#endif
#define PN_NC 64//candidates : the bits of the masks
#define PN_NONE 0xFF
#define PN_NO ((pn_ix)~0)

struct pn_st
{
	u16 cs[PN_NC];//candidate -> slot
	u8 cty[PN_NC], creg[PN_NC];//type of its loads / stores , its register (HR_NONE : not taken)
	u32 nc;
	u8 cix[S_SYN_END];
	u8 depth[PN_MAXB];
	u32 w[PN_MAXB];//estimated runs * 64 a region entry
	u64 lset[PN_MAXB][PN_MAXB / 64];//loop bodies by header
	u64 din[PN_MAXB], lin[PN_MAXB];
	//the registers' contents in a block
	u16 pos[NIR_MAXN];
	s32 last[NIR_MAXN * 2];//last use
	pn_ix nxv[NIR_MAXN * 2];
	pn_ix ren[NIR_MAXN * 2];//a pin's value -> its copy
	struct
	{
		pn_ix at, vx;
	} cp[PN_MAXCP];
	u32 ncp;
	//f32 lanes (forms) : candidates , those w/ ps1 along , read before the region writes them , maybe stored back before
	//it does
	u64 f32, tw, lvin, part;
	u64 pm[PN_NC][PN_MAXB / 64];//blocks that wrote a lane , then lead to where some way didn't : its flag is set there
	u8 pfl[PN_NC];//1 + its flag (rt.h RT_PFLG_OFS , the same pm : the same one) , 0 : none
	u16 rep[NIR_MAXN];//a value -> what takes its place (id + 1) , f32
	u16 cvt[NIR_MAXN];//an f32 pin's value -> its f64
	u8 frd[NIR_MAXN];//1 a pin's f32 , 2 read as a double too
	u64 gs;//the candidates that are guest state (names aren't in the context)
};
//written on every way there , per place in seq
static u64 s_mat[NIR_MAXSEQ];
//per place in seq : dirty before the node , live after it (calls and interps : what to load again)
static u64 s_dat[NIR_MAXSEQ], s_lat[NIR_MAXSEQ];
static_assert(sizeof(pn_st) <= NIR_SCRATCH, "pins state fits the scratch");

u32 pin_of(const nfn& f, u32 s)
{
	for (u32 i = 0; i < f.npin; i++)
		if (f.pin[i].slot == s || (f.pin[i].tw && f.pin[i].slot + 32u == s))
			return i;
	return PN_NONE;
}

//what a node is to the pins
enum
{
	PK_NONE,
	PK_LD,
	PK_ST,
	PK_HEAD,//a state map is enough : gblk , al4
	PK_SYNC,//the context canonical before it
	PK_INTERP,//and written by it
	PK_CALL,//clobbers the caller saved registers
	PK_CSYNC,//call + sync
	PK_EXIT,
	//whole functions (NGC_AOT) : a call , a ret , their records say what they read and change
	PK_FCALL,
	PK_RET
};
static u32 pk_of(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	switch (n.op)
	{
	case OP_h_ldctx:
		return PK_LD;
	case OP_h_stctx:
		return PK_ST;
	case OP_h_gblk:
	case OP_a32_al4:
	case OP_a32_al4g:
		return PK_HEAD;
	case OP_h_interp:
		return PK_INTERP;
	case OP_h_exit:
	case OP_h_exit_npc:
	case OP_h_exit_ind:
		return PK_EXIT;
#if NGC_AOT
	case OP_h_call:
	case OP_h_call_ind:
		return PK_FCALL;
	case OP_h_ret:
		return PK_RET;
	case OP_h_chk_npc:
		return PK_SYNC;
#endif
	case OP_a32_evcall:
	case OP_a32_evcallv:
		return (kOps[(u32)(f.pool[f.aux[id]] >> 32)].fl & OF_SYNC) ? PK_CSYNC : PK_CALL;
	}
	if (hopi(n.op).hf & HF_CALL)
		return PK_CSYNC;
	return PK_NONE;
}

//slots that may live in a register : what only st_slot and the interpreter write . fpr lanes only w/ --fp fast (an
//exact commit's cold path runs the interpreter on the context's operands)
static bool can_pin(u32 s, u32 ty)
{
	if (s >= S_SYN0)
		return ty != T_F32 && ty != T_V2F64;
	if (s >= S_PS0 && s < S_PS0 + 64)
		return jit_fp_fast;
	return s < S_PS0 || (s >= S_CR && s <= S_CTR);
}

static u64 c_bit(const pn_st& P, u32 s)
{
	u32 c = P.cix[s];
	return c == PN_NONE ? 0 : 1ull << c;
}

//the pins node id (PK_INTERP) writes in the context : its insn's when the interpreter runs it , what a call may leave changed
static u64 c_defs(const pn_st& P, const nfn& f, u32 id)
{
	const u32 gi = f.gidx[id];
	if (gi >= f.ng || f.g[gi].gop >= gisa::GOP_INVALID)
		return ~0ull;
	gisa::regset d = gisa::ud(f.g[gi].gop, f.g[gi].word).def;
	u64 m = 0;
	for (u32 c = 0; c < P.nc; c++)
	{
		u32 s = P.cs[c];
		bool x = false;
		if (s < S_PS0)
			x = (d.gprs >> s) & 1;
		else if (s < S_PS1)
			x = (d.fps0 >> (s - S_PS0)) & 1;
		else if (s < S_CR)
			x = (d.fps1 >> (s - S_PS1)) & 1;
		else if (s < S_CA)
			x = (d.crbits >> (28 - 4 * (s - S_CR))) & 15;
		else if (s < S_SYN0)
			x = s == S_CA ? (d.xs & gisa::XS_CA) != 0 : s == S_OV        ? (d.xs & gisa::XS_OV) != 0
			                                            : s == S_SO      ? (d.xs & gisa::XS_SO) != 0
			                                              : s == S_LR    ? (d.xs & gisa::XS_LR) != 0
			                                                : s == S_CTR ? (d.xs & gisa::XS_CTR) != 0
			                                                             : true;
		if (x)
			m |= 1ull << c;
	}
	return m;
}

//a call's or a ret's record : the pins it reads (*rd) , those a call may leave changed
#if NGC_AOT
static const ir_eff& eff_of(const nfn& f, u32 id)
{
	return f.eff[opay(f.n[id].a[f.n[id].op != OP_h_call]) & 0xFFFF];
}
static u64 c_eff(const pn_st& P, const nfn& f, u32 id, u64* rd, u64* chg = 0)
{
	const ir_eff& e = eff_of(f, id);
	if (e.fl & EF_UNK)
	{
		*rd = P.gs;
		if (chg)
			*chg = P.gs;
		return P.gs;
	}
	u64 m = 0;
	*rd = 0;
	if (chg)
		*chg = 0;
	for (u64 g = P.gs; g; g &= g - 1)
	{
		const u32 c = (u32)__builtin_ctzll(g);
		const u32 s = P.cs[c], s1 = (P.tw >> c) & 1 ? s + 32 : s;//(both lanes in it : either one)
		if (chg)
			*chg |= (u64)(ss_has(e.chg, s) || ss_has(e.chg, s1)) << c;
		*rd |= (u64)(ss_has(e.in, s) || ss_has(e.in, s1)) << c;
		m |= (u64)(ss_has(e.out, s) || ss_has(e.out, s1)) << c;
	}
	return m;
}
#else
static u64 c_eff(const pn_st& P, const nfn& f, u32 id, u64* rd, u64* chg = 0)
{
	*rd = 0;
	if (chg)
		*chg = 0;
	return 0;
}
#endif
//dirty ones a call wants stored before it : what it reads , and what it may change , for good or until it returns (it may as
//well not , or leave in there : the frame above writes back only what nothing below has changed)
static u64 c_pre(const pn_st& P, const nfn& f, u32 id, u64 cs, u64* wr)
{
	u64 rd, chg;
	*wr = c_eff(P, f, id, &rd, &chg);
	return rd | *wr | chg | cs;
}

//dirty ones that matter at seq[i] , a call that takes the caller saved registers : those something needs later (s_vat : live
//were no register caller saved) , and w/ the context read there (ctx) guest state . a jit region : all
#if NGC_AOT
static u64 s_vat[NIR_MAXSEQ];
static u64 c_keep(const pn_st& P, const nfn& f, u32 i, bool ctx)
{
	return nir_big(f) ? s_vat[i] | (ctx ? P.gs : 0) : ~0ull;
}
#else
static u64 c_keep(const pn_st& P, const nfn& f, u32 i, bool ctx)
{
	return ~0ull;
}
#endif

//---- loops , block weights ----
static bool in_set(const u64* m, u32 b)
{
	return (m[b >> 6] >> (b & 63)) & 1;
}
#if NGC_AOT
//whole functions : a branch between a way that gets to a ret and one that never does (exits , calls that don't return) goes
//there 1 time in 16 , a jump table's cases (BF_SW , a chain of compares) are as likely each
static u8 s_ret[NIR_MAXB];
static void ways(const nfn& f)
{
	memset(s_ret, 0, f.nb);
	for (u32 b = 0; b < f.nb; b++)
		s_ret[b] = f.b[b].seq_len && f.n[f.seq[blk_lim(f, b) - 1]].op == OP_h_ret;
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r];
			for (u32 s = 0; s < 2 && !s_ret[b]; s++)
				if (f.b[b].succ[s] != NIR_NOBLK && s_ret[f.b[b].succ[s]])
					s_ret[b] = chg = true;
		}
	}
}
//what of p's runs (w) go to its successor b , the other one o
static u64 way(const nfn& f, u32 p, u32 b, u32 o, u64 w)
{
	if (f.b[p].fl & BF_SW)
	{
		u32 k = 1;
		for (u32 q = f.b[p].succ[1]; q != NIR_NOBLK && (f.b[q].fl & BF_SW) && k < NIR_MAXB; q = f.b[q].succ[1])
			k++;
		const u64 t = k == 1 ? w - w / 16 : w / k;
		return f.b[p].succ[0] == b ? t : w - t;
	}
	if (s_ret[o] != s_ret[b])
		return s_ret[b] ? w - w / 16 : w / 16;
	return w / 2;
}
#endif
static void weights(pn_st& P, nfn& f)
{
	memset(P.depth, 0, sizeof(P.depth));
	memset(P.lset, 0, f.nb * sizeof(P.lset[0]));
	static u16 stk[NIR_MAXPRED];
	for (u32 r = 0; r < f.nrpo; r++)
	{
		u32 h = f.rpo[r];
		u32 n = 0;
		for (u32 i = 0; i < f.b[h].npred; i++)
		{
			u32 p = f.pred[f.b[h].pred_ofs + i];
			if (f.rpoi[p] != NIR_NOBLK && cfg_dom(f, h, p))
				stk[n++] = (u16)p;
		}
		if (!n)
			continue;
		u64* m = P.lset[h];
		m[h >> 6] |= 1ull << (h & 63);
		while (n)
		{
			u32 b = stk[--n];
			if (in_set(m, b))
				continue;
			m[b >> 6] |= 1ull << (b & 63);
			for (u32 i = 0; i < f.b[b].npred && n < NIR_MAXPRED; i++)
				if (f.rpoi[f.pred[f.b[b].pred_ofs + i]] != NIR_NOBLK)
					stk[n++] = f.pred[f.b[b].pred_ofs + i];
		}
		for (u32 b = 0; b < f.nb; b++)
			P.depth[b] += in_set(m, b);
	}
	for (u32 b = 0; b < f.nb; b++)
	{
		P.w[b] = 0;
		f.b[b].depth = P.depth[b];
	}
#if NGC_AOT
	if (nir_big(f))
		ways(f);
#endif
	for (u32 r = 0; r < f.nrpo; r++)
	{
		u32 b = f.rpo[r];
		u64 w = r ? 0 : 64;
		for (u32 i = 0; i < f.b[b].npred; i++)
		{
			u32 p = f.pred[f.b[b].pred_ofs + i];
			if (f.rpoi[p] == NIR_NOBLK || f.rpoi[p] >= r)
				continue;
			u32 s0 = f.b[p].succ[0], s1 = f.b[p].succ[1];
			u32 o = s0 == b ? s1 : s0;
			if (o == NIR_NOBLK || o == b)
				w += P.w[p];
			else if (P.depth[o] != P.depth[b])
				w += P.depth[o] > P.depth[b] ? P.w[p] / 8 : P.w[p] - P.w[p] / 8;
#if NGC_AOT
			else if (nir_big(f))
				w += way(f, p, b, o, P.w[p]);
#endif
			else
				w += P.w[p] / 2;
		}
#if NGC_AOT
		//(a loop few get to is one)
		if (nir_big(f) && !w)
			w = 1;
#endif
		if (in_set(P.lset[b], b))
			w *= 8;
		P.w[b] = w > (1u << 24) ? 1u << 24 : w ? (u32)w
		                                       : 1;
	}
}

//---- dirty (forward , may) , live (backward : the register is read , or stored back , before it is written) ----
//all : the candidates looked at , cs : those in caller saved registers
static void flow(pn_st& P, nfn& f, u64 all, u64 cs)
{
	for (u32 b = 0; b < f.nb; b++)
		P.din[b] = P.lin[b] = 0;
	//(blocks nothing leads to aren't walked)
	memset(s_dat, 0, sizeof(s_dat[0]) * f.nseq);
	memset(s_lat, 0, sizeof(s_lat[0]) * f.nseq);
	//(a jit region : names too stay live while they are dirty)
	const u64 dl = nir_big(f) ? P.gs : ~0ull;
	u64 x;
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			u32 b = f.rpo[r];
			u64 d = P.din[b];
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				u32 id = f.seq[i];
				s_dat[i] = d;
				switch (pk_of(f, id))
				{
				case PK_ST:
					d |= c_bit(P, slot_of(f.n[id].a[0])) & all;
					break;
				case PK_SYNC:
					d &= ~P.gs;
					break;
				case PK_FCALL:
					d &= ~c_pre(P, f, id, cs, &x);
					break;
				case PK_RET:
				case PK_CSYNC:
				case PK_INTERP:
				case PK_EXIT:
					d = 0;
					break;
				case PK_CALL:
					d &= ~cs;
					break;
				}
			}
			for (u32 s = 0; s < 2; s++)
				if (f.b[b].succ[s] != NIR_NOBLK && (d & ~P.din[f.b[b].succ[s]]))
				{
					P.din[f.b[b].succ[s]] |= d;
					chg = true;
				}
		}
	}
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			u32 b = f.rpo[r];
			u64 l = 0;
			for (u32 s = 0; s < 2; s++)
				if (f.b[b].succ[s] != NIR_NOBLK)
					l |= P.lin[f.b[b].succ[s]];
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				u32 id = f.seq[i];
				s_lat[i] = l;
				switch (pk_of(f, id))
				{
				case PK_LD:
					l |= c_bit(P, slot_of(f.n[id].a[0])) & all;
					break;
				case PK_ST:
					l &= ~c_bit(P, slot_of(f.n[id].a[0]));
					break;
				case PK_HEAD:
				case PK_SYNC:
				case PK_EXIT:
					l |= s_dat[i] & dl;
					break;
				case PK_INTERP:
					l = (l & ~(cs | c_defs(P, f, id))) | (s_dat[i] & (dl | cs) & c_keep(P, f, i, true));
					break;
				case PK_CSYNC:
					l = (l & ~cs) | (s_dat[i] & (dl | cs) & c_keep(P, f, i, true));
					break;
				case PK_FCALL:
					//(what is neither stored nor changed : in its state map)
					c_pre(P, f, id, cs, &x);
					l = (l & ~(cs | x)) | (s_dat[i] & (dl | cs) & c_keep(P, f, i, true));
					break;
				case PK_RET:
					c_eff(P, f, id, &x);
					l |= s_dat[i] & x;
					break;
				case PK_CALL:
					l = (l & ~cs) | (s_dat[i] & cs & c_keep(P, f, i, false));
					break;
				}
			}
			if (l != P.lin[b])
			{
				P.lin[b] = l;
				chg = true;
			}
		}
	}
}

//---- lanes as f32 ----
//forward , every way : the candidates the region has written
static void must(pn_st& P, nfn& f, u64 all)
{
	static u64 in[PN_MAXB];
	for (u32 b = 0; b < f.nb; b++)
		in[b] = all;
	in[f.rpo[0]] = 0;
	memset(s_mat, 0, sizeof(s_mat[0]) * f.nseq);
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			u32 b = f.rpo[r];
			u64 m = in[b];
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				s_mat[i] = m;
				if (f.n[f.seq[i]].op == OP_h_stctx)
					m |= c_bit(P, slot_of(f.n[f.seq[i]].a[0]));
			}
			for (u32 s = 0; s < 2; s++)
				if (f.b[b].succ[s] != NIR_NOBLK && (in[f.b[b].succ[s]] & ~m))
				{
					in[f.b[b].succ[s]] &= m;
					chg = true;
				}
		}
	}
}
static bool f32_use(u32 op)
{
	return op == OP_a32_ffcvd || op == OP_a32_fppkd;
}
//which candidates may live as f32 : every write in the region is an f32 made a double (or another one of these , known
//to be one there) , and what is read before a write is only read rounded . a double the region finds in the context and
//doesn't write is never stored back (fpst) . twins : ps1 gets ps0's value w/ every write , nothing reads it before
static void forms(pn_st& P, nfn& f, u64 all)
{
	P.f32 = P.tw = P.lvin = P.part = 0;
	if (!jit_fp_fast)
		return;
	u64 m = 0;
	for (u32 c = 0; c < P.nc; c++)
		if (P.cs[c] >= S_PS0 && P.cs[c] < S_PS0 + 64 && P.cty[c] == T_F64)
			m |= 1ull << c;
	if (!m)
		return;
	must(P, f, all);
	memset(P.frd, 0, f.nn);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		for (u32 a = 0; a < 3; a++)
			if (okind(n.a[a]) == K_VAL && !f32_use(n.op) && n.op != OP_h_stctx)
				P.frd[val_id(n.a[a])] = 2;
	}
	for (u64 was = 0; was != m;)
	{
		was = m;
		for (u32 b = 0; b < f.nb; b++)
			for (u32 i = blk_beg(f, b); f.rpoi[b] != NIR_NOBLK && i < blk_lim(f, b); i++)
			{
				u32 id = f.seq[i], k = pk_of(f, id);
				const irn& n = f.n[id];
				u64 rd;
				if (k == PK_INTERP)
					m &= ~c_defs(P, f, id);
				else if (k == PK_FCALL)
					m &= ~c_eff(P, f, id, &rd);
				if (k != PK_LD && k != PK_ST)
					continue;
				u64 c = c_bit(P, slot_of(n.a[0]));
				if (k == PK_LD)
				{
					if (!(s_mat[i] & c) && P.frd[id] == 2)
						m &= ~c;
					continue;
				}
				if (okind(n.a[1]) != K_VAL)
				{
					m &= ~c;
					continue;
				}
				u32 v = val_id(n.a[1]);
				if (f.n[v].op == OP_a32_ffcvs)
					continue;
				u64 o = f.n[v].op == OP_h_ldctx ? c_bit(P, slot_of(f.n[v].a[0])) & m : 0;
				u32 q = i;
				while (o && f.seq[q] != v)
					q--;
				if (!o)
					m &= ~c;
				//(a double as it is : neither of them)
				else if (!(s_mat[q] & o))
					m &= ~(c | o);
			}
	}
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); f.rpoi[b] != NIR_NOBLK && i < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i], k = pk_of(f, id);
			if (k == PK_LD)
				P.lvin |= c_bit(P, slot_of(f.n[id].a[0])) & m & ~s_mat[i];
			else if (k == PK_HEAD || k == PK_SYNC || k == PK_CSYNC || k == PK_INTERP || k == PK_EXIT || k == PK_FCALL || k == PK_RET)
				P.part |= s_dat[i] & ~s_mat[i] & m;
		}
	P.f32 = m;
	for (u32 c = 0; c < P.nc; c++)
	{
		u32 s = P.cs[c], c1 = s >= S_PS0 && s < S_PS1 ? P.cix[s + 32] : (u32)PN_NONE;
		if (c1 == PN_NONE || !((m >> c) & (m >> c1) & 1) || ((P.lvin >> c1) & 1))
			continue;
		bool ok = true;
		for (u32 b = 0; b < f.nb && ok; b++)
		{
			opnd v0 = 0, v1 = 0;
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && ok; i++)
			{
				u32 id = f.seq[i], k = pk_of(f, id);
				const irn& n = f.n[id];
				u32 x = k == PK_LD || k == PK_ST ? slot_of(n.a[0]) : 0;
				if (k == PK_ST && x == s)
					v0 = n.a[1];
				else if (k == PK_ST && x == s + 32)
					v1 = n.a[1];
				else if ((x == s || x == s + 32 || (k != PK_NONE && k != PK_LD && k != PK_ST)) && v0 != v1)
					ok = false;
			}
			ok = ok && v0 == v1;
		}
		if (ok)
			P.tw |= 1ull << c;
	}
}

//---- the choice ----
//the registers for pins per class , callee saved first (units 16-31 of the vfp bank are d8-d15)
static const u8 kPinG[] = { 4, 5, 6, 7, 8, 9 };
//s31 - s20 for the f32 lanes , ps0 the high half
#define PN_FD 6
static const u8 kPinD[] = { 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27 };

#if NGC_AOT
//whole functions : slots live at the same time never get the same register , the others may . a callee saved one costs its
//save and restore the first time , a caller saved one a store and a load around every call its slots live over
pins_opt pins_fn = { 6, 0, 0 };
struct as_st
{
	u64 itf[PN_NC];//live together w/ it
	u64 xc[PN_NC];//runs of calls it is live over (loads after , stores before)
	u32 span[PN_NC];//blocks it is in
	u64 in[64];//candidates per register (gprs , then d0-d31 at 16)
	u64 half[32];//s16-s31
	u64 no[16];//gprs : the candidates that are around where a row writes it
};
//gprs a row writes or wants its operands in
static u32 row_gprs(const nfn& f, const irn& n)
{
	const hop_info& h = hopi(n.op);
	u32 m = (u32)h.clob[0];
	for (u32 k = 0; k < 3; k++)
		if (h.a[k].k == HK_FIX && h.a[k].cls == A32C_G && n.a[k])
			m |= 1u << h.a[k].reg;
	for (u32 k = 0; k < 2; k++)
		if (h.r[k].k == HK_FIX && h.r[k].cls == A32C_G)
			m |= 1u << h.r[k].reg;
	return m;
}
static void live_sets(pn_st& P, const nfn& f, as_st& A)
{
	memset(&A, 0, sizeof(A));
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		u64 any = P.lin[b];
		u32 rg = 0;
		if (b == f.rpo[0])
			for (u64 m = any; m; m &= m - 1)
				A.itf[__builtin_ctzll(m)] |= any;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i], k = pk_of(f, id);
			const irn& n = f.n[id];
			u64 df = 0, x;//what gets a value here
			if (k == PK_ST || k == PK_LD)
			{
				any |= c_bit(P, slot_of(n.a[0]));
				df = k == PK_ST ? c_bit(P, slot_of(n.a[0])) : 0;
			}
			else if (k == PK_INTERP)
				df = s_lat[i] & c_defs(P, f, id);
			else if (k == PK_FCALL)
				df = s_lat[i] & c_eff(P, f, id, &x);
			any |= s_lat[i] | s_dat[i];
			for (u64 m = df; m; m &= m - 1)
				A.itf[__builtin_ctzll(m)] |= s_lat[i] | df;
			if (hopi(n.op).hf & HF_CALL)
			{
				//(what the node itself moves is in the gains)
				u64 st = s_dat[i] & c_keep(P, f, i, false), ld = s_lat[i] & ~df;
				if (k == PK_FCALL)
					st &= ~c_pre(P, f, id, 0, &x);
				else if (k != PK_CALL)
					st &= ~P.gs;
				for (u64 m = st | ld; m; m &= m - 1)
				{
					const u32 c = (u32)__builtin_ctzll(m);
					A.xc[c] += (u64)P.w[b] * (((st >> c) & 1) + ((ld >> c) & 1));
				}
				rg |= row_gprs(f, n) & 7;
			}
			else
				rg |= row_gprs(f, n);
		}
		for (u32 r = 0; r < 16; r++)
			if ((rg >> r) & 1)
				A.no[r] |= any;
		for (u64 m = any; m; m &= m - 1)
			A.span[__builtin_ctzll(m)]++;
	}
	for (u32 c = 0; c < P.nc; c++)
		for (u64 m = A.itf[c]; m; m &= m - 1)
			A.itf[__builtin_ctzll(m)] |= 1ull << c;
}
static u64 assign_fn(pn_st& P, nfn& f, s64* gain, u64* cs)
{
	static const u8 cg[] = { A_LR, A_R3, A_R2 };
	static as_st A;
	live_sets(P, f, A);
	s64 save = P.w[f.rpo[0]];
	for (u32 i = 0; i < f.nseq; i++)
		if (f.n[f.seq[i]].op == OP_h_ret)
			for (u32 b = 0; b < f.nb; b++)
				if (i >= blk_beg(f, b) && i < blk_lim(f, b))
					save += f.rpoi[b] != NIR_NOBLK ? P.w[b] : 0;
	save /= 2;
	u64 take = 0, dused = 0;//d registers w/ f32 lanes
	*cs = 0;
	for (u32 c = 0; c < P.nc; c++)
		if ((P.tw >> c) & 1)
		{
			const u32 c1 = P.cix[P.cs[c] + 32];
			A.itf[c] |= A.itf[c1];
			for (u64 m = A.itf[c1]; m; m &= m - 1)
				A.itf[__builtin_ctzll(m)] |= 1ull << c;
			A.itf[c] &= ~(1ull << c);
		}
	for (;;)
	{
		u32 bc = PN_NC;
		s64 bg = 0;
		for (u32 c = 0; c < P.nc; c++)
		{
			const s64 g = pins_fn.order ? gain[c] * 16 / (s64)(A.span[c] + pins_fn.order) : gain[c];
			if (gain[c] > 0 && (bc == PN_NC || g > bg))
			{
				bc = c;
				bg = g;
			}
		}
		if (bc == PN_NC || f.npin >= NIR_MAXPIN)
			break;
		s64 best = gain[bc];
		gain[bc] = 0;
		const u64 itf = A.itf[bc], me = 1ull << bc;
		const u32 s = P.cs[bc];
		u32 h = HR_NONE;
//the register that leaves most
#define TRY(use, cost, hr) \
			if (!((use) & itf) && gain0 - (s64)(cost) > net) \
			{ \
				net = gain0 - (s64)(cost); \
				h = hr; \
			}
		const s64 gain0 = best;
		s64 net = 0;
		if ((P.f32 >> bc) & 1)
		{
			//s31 - s20 , ps0 the high half ; next to its other lane if that has one
			const u32 o = P.cix[s < S_PS1 ? s + 32 : s - 32], odd = s < S_PS1;
			for (u32 k = 0; k < PN_FD; k++)
			{
				const u32 r = 2 * (15 - k) + odd;
				if (A.in[16 + (r >> 1)])
					continue;
				const bool nx = o != PN_NONE && ((A.half[r ^ 1] >> o) & 1);
				TRY(A.half[r], ((dused >> (r >> 1)) & 1 ? 0 : save) - nx, mk_hr(A32C_S, r))
			}
			if (h != HR_NONE)
			{
				A.half[hr_reg(h)] |= me;
				dused |= 1ull << (hr_reg(h) >> 1);
			}
		}
		else if (hd_cls(*f.hd, P.cty[bc]) == A32C_G)
		{
			for (u32 k = 0; k < pins_fn.callee && k < sizeof(kPinG); k++)
				TRY(A.in[kPinG[k]], A.in[kPinG[k]] ? 0 : save, mk_hr(A32C_G, kPinG[k]))
			for (u32 k = 0; k < pins_fn.caller && k < sizeof(cg); k++)
				if (!(A.no[cg[k]] & me))
					TRY(A.in[cg[k]], A.xc[bc], mk_hr(A32C_G, cg[k]))
			if (h != HR_NONE)
				A.in[hr_reg(h)] |= me;
		}
		else if (hd_cls(*f.hd, P.cty[bc]) == A32C_D)
		{
			for (u32 k = 0; k < sizeof(kPinD); k++)
			{
				const u32 r = kPinD[k];
				if (!((dused >> r) & 1))
					TRY(A.in[16 + r], r >= 16 ? A.xc[bc] : A.in[16 + r] ? 0
					                                                    : save,
					    mk_hr(A32C_D, r))
			}
			if (h != HR_NONE)
				A.in[16 + hr_reg(h)] |= me;
		}
#undef TRY
		if (h == HR_NONE)
			continue;
		if (!(hr_units(*f.hd, h) & f.hd->bank[hr_bank(*f.hd, h)].callee))
			*cs |= me;
		P.creg[bc] = (u8)h;
		take |= me;
		nir_pin& p = f.pin[f.npin++];
		p.slot = (u16)s;
		p.hr = (u8)h;
		p.ty = (P.f32 >> bc) & 1 ? (u8)T_F32 : P.cty[bc];
		p.form = (P.f32 >> bc) & 1 ? PF_F32 : p.ty == T_F64 ? PF_F64
		                                                    : PF_WORD;
		p.tw = (P.f32 & P.tw) >> bc & 1;
	}
	P.f32 &= take;
	P.tw &= take;
	for (u32 c = 0; c < P.nc; c++)
		if ((P.tw >> c) & 1)
			P.cix[P.cs[c] + 32] = (u8)c;
	return take;
}
#endif

static u64 choose(pn_st& P, nfn& f, u64* cs)
{
	//candidates : the 64 slots w/ the most weighted accesses
	static u64 aw[S_SYN_END];
	static u8 aty[S_SYN_END];
	memset(aw, 0, sizeof(aw));
	memset(aty, 0, sizeof(aty));
	u64 callw = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i];
			const irn& n = f.n[id];
			u32 k = pk_of(f, id);
			if (k == PK_CALL || k == PK_CSYNC || k == PK_INTERP || k == PK_FCALL)
				callw += P.w[b];
			if (k != PK_LD && k != PK_ST)
				continue;
			u32 s = slot_of(n.a[0]);
			if (!can_pin(s, n.ty) || (aty[s] && aty[s] != n.ty))
			{
				aty[s] = T_UNK;
				aw[s] = 0;
				continue;
			}
			aty[s] = n.ty;
			aw[s] += P.w[b];
		}
	}
	memset(P.cix, PN_NONE, sizeof(P.cix));
	P.nc = 0;
	while (P.nc < PN_NC)
	{
		u32 bs = 0;
		for (u32 s = 0; s < S_SYN_END; s++)
			if (aw[s] > aw[bs])
				bs = s;
		if (!aw[bs])
			break;
		P.cs[P.nc] = (u16)bs;
		P.cty[P.nc] = aty[bs];
		P.creg[P.nc] = HR_NONE;
		P.cix[bs] = (u8)P.nc;
		P.nc++;
		aw[bs] = 0;
	}
	P.gs = 0;
	for (u32 c = 0; c < P.nc; c++)
		if (P.cs[c] < S_SYN0)
			P.gs |= 1ull << c;
	if (!P.nc)
		return 0;
	u64 all = P.nc == 64 ? ~0ull : (1ull << P.nc) - 1;
#if NGC_AOT
	memset(s_vat, 0xFF, f.nseq * sizeof(s_vat[0]));
	P.f32 = P.tw = 0;//(c_eff looks : the scratch has another function's)
#endif
	flow(P, f, all, 0);
#if NGC_AOT
	memcpy(s_vat, s_lat, f.nseq * sizeof(s_vat[0]));
#endif
	forms(P, f, all);
	//what a pin saves : its accesses , less the load in the preheader and the stores at exits and sync ops
	s64 gain[PN_NC];
	for (u32 c = 0; c < P.nc; c++)
		gain[c] = -(s64)(((P.lin[f.rpo[0]] >> c) & 1) * P.w[f.rpo[0]]);
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i], k = pk_of(f, id);
			u64 m = 0, l = 0;
			if (k == PK_LD || k == PK_ST)
			{
				u32 c = P.cix[slot_of(f.n[id].a[0])];
				if (c != PN_NONE)
					gain[c] += P.w[b];
			}
			else if (k == PK_SYNC || k == PK_CSYNC || k == PK_EXIT)
				m = nir_big(f) ? s_dat[i] & P.gs : s_dat[i];
			else if (k == PK_FCALL)
			{
				u64 x;
				m = s_dat[i] & c_pre(P, f, id, 0, &x);
				l = s_lat[i] & x;
			}
			else if (k == PK_RET)
			{
				c_eff(P, f, id, &m);
				m &= s_dat[i];
			}
			else if (k == PK_INTERP)
			{
				m = nir_big(f) ? s_dat[i] & P.gs : s_dat[i];
				l = s_lat[i] & c_defs(P, f, id);
			}
			for (u32 c = 0; c < P.nc; c++)
				gain[c] -= (s64)P.w[b] * (s64)(((m >> c) & 1) + ((l >> c) & 1));
		}
	}
	for (u32 c = 0; c < P.nc; c++)
		if ((P.tw >> c) & 1)
		{
			u32 c1 = P.cix[P.cs[c] + 32];
			gain[c] += gain[c1];
			gain[c1] = 0;
		}
#if NGC_AOT
	if (nir_big(f))
		return assign_fn(P, f, gain, cs);
#endif
	//best first
	u32 nfd = 0, dused = 0;
	u16 half[PN_NC];//a half of a d register kept for the other lane
	memset(half, 0, sizeof(half));
	const hdesc& d = *f.hd;
	u32 ng = 0;
	u64 take = 0;
	*cs = 0;
	for (;;)
	{
		u32 bc = PN_NC;
		for (u32 c = 0; c < P.nc; c++)
			if (gain[c] > 0 && (bc == PN_NC || gain[c] > gain[bc]))
				bc = c;
		if (bc == PN_NC || f.npin >= 48)
			break;
		s64 g = gain[bc];
		gain[bc] = 0;
		u32 cl = hd_cls(d, P.cty[bc]);
		u32 h = HR_NONE;
		if ((P.f32 >> bc) & 1)
		{
			u32 s = P.cs[bc], o = P.cix[s < S_PS1 ? s + 32 : s - 32];
			u32 r = half[bc];
			if (!r && nfd < PN_FD && !((dused >> (15 - nfd)) & 1))
			{
				dused |= 1u << (15 - nfd);
				r = 2 * (15 - nfd++) + (s < S_PS1);
				if (o != PN_NONE && ((P.f32 >> o) & 1) && gain[o] > 0)
					half[o] = (u16)(r ^ 1);
			}
			if (!r)
				continue;
			P.creg[bc] = (u8)mk_hr(A32C_S, r);
			take |= 1ull << bc;
			nir_pin& p = f.pin[f.npin++];
			p.slot = (u16)s;
			p.hr = P.creg[bc];
			p.ty = T_F32;
			p.form = PF_F32;
			p.tw = (P.tw >> bc) & 1;
			continue;
		}
		if (cl == A32C_G && ng < sizeof(kPinG))
			h = mk_hr(cl, kPinG[ng++]);
		else if (cl == A32C_D)
		{
			//caller saved : a store and a load around every call . w/ f32 lanes around the low ones are theirs first
			u32 r = 0;
			for (u32 k = 0; k < sizeof(kPinD) && !r; k++)
			{
				u32 x = P.f32 ? kPinD[(k + 8) % sizeof(kPinD)] : kPinD[k];
				if (!((dused >> x) & 1) && (x < 16 || g > (s64)(2 * callw)))
					r = x;
			}
			if (!r)
				continue;
			dused |= 1u << r;
			h = mk_hr(cl, r);
			if (r >= 16)
				*cs |= 1ull << bc;
		}
		if (h == HR_NONE)
			continue;
		P.creg[bc] = (u8)h;
		take |= 1ull << bc;
		nir_pin& p = f.pin[f.npin++];
		p.slot = P.cs[bc];
		p.hr = (u8)h;
		p.ty = P.cty[bc];
		p.form = p.ty == T_F64 ? PF_F64 : PF_WORD;
		p.tw = 0;
	}
	P.f32 &= take;
	P.tw &= take;
	//(ps1's loads and stores are ps0's)
	for (u32 c = 0; c < P.nc; c++)
		if ((P.tw >> c) & 1)
			P.cix[P.cs[c] + 32] = (u8)c;
	return take;
}

//---- the rewrite ----
static void set_pin(nfn& f, u32 id, u32 r, u32 h)
{
	f.hreg[id][r] = (u8)h;
	f.n[id].fl |= r ? NF_PIN1 : NF_PIN0;
}
static u16 rd(pn_st& P, nfn& f, u32 c, u32 gi)
{
	u16 t = nb_add(f, OP_h_pinrd, (P.f32 >> c) & 1 ? (u8)T_F32 : P.cty[c], mk_slot(P.cs[c]), 0, 0, P.creg[c], (u16)gi);
	if (!f.oflow)
		set_pin(f, t, 0, P.creg[c]);
	return t;
}
//wr : the ones written on every way here
static void flush(pn_st& P, nfn& f, u64 m, u64 wr, u32 gi)
{
	for (u32 c = 0; c < P.nc; c++)
		if ((m >> c) & 1)
		{
			u16 t = rd(P, f, c, gi);
			if ((P.f32 >> c) & 1)
			{
				bool w = (wr >> c) & 1;
				if (w)
					t = nb_add(f, OP_a32_ffcvs, T_F64, mk_val(t, 0), 0, 0, 0, (u16)gi);
				for (u32 l = 0; l <= ((P.tw >> c) & 1); l++)
				{
					if (w)
						nb_add(f, OP_h_stctx, T_F64, mk_slot(P.cs[c] + 32 * l), mk_val(t, 0), 0, 0, (u16)gi);
					else
						nb_add(f, OP_a32_fpst, T_NONE, mk_slot(P.cs[c] + 32 * l), mk_val(t, 0), 0, P.pfl[c] - 1u, (u16)gi);
					pin_st.flushes++;
				}
				continue;
			}
			nb_add(f, OP_h_stctx, P.cty[c], mk_slot(P.cs[c]), mk_val(t, 0), 0, 0, (u16)gi);
			pin_st.flushes++;
		}
}
//(NF_SITE : the slot keeps its meaning , for the validator)
static void load(pn_st& P, nfn& f, u64 m, u32 gi)
{
	for (u32 c = 0; c < P.nc; c++)
		if ((m >> c) & 1)
		{
			bool s = (P.f32 >> c) & 1;
			u16 t;
			if (s && !((P.lvin >> c) & 1))
				t = nb_add(f, OP_a32_fclean, T_F32, 0, 0, 0, P.cs[c], (u16)gi);
			else
				t = nb_add(f, OP_h_ldctx, P.cty[c], mk_slot(P.cs[c]), 0, 0, 0, (u16)gi);
			if (s && ((P.lvin >> c) & 1))
				t = nb_add(f, OP_a32_ffcvd, T_F32, mk_val(t, 0), 0, 0, 0, (u16)gi);
			u16 w = nb_add(f, OP_h_pinwr, s ? (u8)T_F32 : P.cty[c], mk_slot(P.cs[c]), mk_val(t, 0), 0, P.creg[c], (u16)gi);
			if (!f.oflow)
				f.n[w].fl |= NF_SITE;
			pin_st.loads++;
		}
}
//wr : as flush's
//lz : what P_dse left for the head (done last)
//hm : the ones that are in the context too , for the readers of the map
static u16 state_map(pn_st& P, nfn& f, u64 m, u64 wr, u16 lz, u64 hm = 0)
{
	u32 n = lz == NIR_NOSMAP ? 0 : (u32)f.pool[lz];
	const u32 nz = n;
	//(ps1 is the register's value only where the region wrote both : a load brings ps0)
	const u64 tw = P.tw & (m | wr);
	for (u32 c = 0; c < P.nc; c++)
		n += (((m | hm) >> c) & 1) + (((m | hm) & tw) >> c & 1);
	u16 p = nir_pool(f, n);
	for (u32 c = 0; c < P.nc; c++)
		if ((hm >> c) & 1)
			for (u32 l = 0; l <= ((tw >> c) & 1); l++)
				nir_pool(f, sm_ent(P.cs[c] + 32 * l, SMK_HOME, P.creg[c]));
		else if ((m & P.f32) >> c & 1)
		{
			u32 loc = P.creg[c] | ((wr >> c) & 1 ? 0u : (u32)P.pfl[c] << 8);
			nir_pool(f, sm_ent(P.cs[c], SMK_F32, loc));
			if ((P.tw >> c) & 1)
				nir_pool(f, sm_ent(P.cs[c] + 32, SMK_F32, loc));
		}
		else if ((m >> c) & 1)
			nir_pool(f, sm_ent(P.cs[c], P.cs[c] >= S_CR && P.cs[c] < S_CR + 8 ? SMK_WORD : SMK_REG, P.creg[c]));
	for (u32 k = 0; k < nz; k++)
		nir_pool(f, f.pool[lz + 1 + k]);
	return p;
}

//the flags of the f32 lanes that aren't written on every way to where they are stored
static u32 pflags(pn_st& P, nfn& f)
{
	u32 n = 0;
	memset(P.pfl, 0, sizeof(P.pfl));
	memset(P.pm, 0, sizeof(P.pm));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 s = 0; s < 2 && f.rpoi[b] != NIR_NOBLK; s++)
			if (f.b[b].succ[s] != NIR_NOBLK)
				for (u64 m = s_mat[blk_lim(f, b) - 1] & ~s_mat[blk_beg(f, f.b[b].succ[s])] & P.part & P.f32; m; m &= m - 1)
					P.pm[__builtin_ctzll(m)][b >> 6] |= 1ull << (b & 63);
	for (u32 c = 0; c < P.nc; c++)
	{
		if (!((P.part & P.f32) >> c & 1))
			continue;
		for (u32 q = 0; q < c && !P.pfl[c]; q++)
			if (P.pfl[q] && !memcmp(P.pm[q], P.pm[c], sizeof(P.pm[c])))
				P.pfl[c] = P.pfl[q];
		if (!P.pfl[c])
			P.pfl[c] = (u8)++n;
	}
	return n;
}

static void rewrite(pn_st& P, nfn& f, u64 all, u64 cs)
{
	const u32 nfl = pflags(P, f);
	if (nfl > RT_NPFLG)
	{
		nir_fail(f, "pins: too many flags");
		return;
	}
	//(names aren't in the context : only a call's save / restore moves them)
	const u64 gs = P.gs;
	u32 b0 = f.rpo[0];
	u64 lent = P.lin[b0];
	memset(P.rep, 0, sizeof(P.rep[0]) * f.nn);
	memset(P.cvt, 0, sizeof(P.cvt[0]) * f.nn);
	for (u32 i = 0; i < f.nn; i++)
		P.frd[i] &= 2;
	const u32 nn = f.nn;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		//nothing leads here any more (select decided a branch) : a branch to itself
		if (f.rpoi[b] == NIR_NOBLK)
		{
			f.b[b].succ[0] = (u16)b;
			f.b[b].succ[1] = NIR_NOBLK;
			nb_add(f, OP_h_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
			continue;
		}
		if (b == b0)
		{
			load(P, f, lent, NIR_NOGI);
			if (nfl)
				nb_add(f, OP_a32_pflg, T_NONE, 0, 0, 0, (1u << nfl) - 1, NIR_NOGI);
		}
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			u32 id = f.seq[i];
			irn& n = f.n[id];
			u32 k = pk_of(f, id), gi = f.gidx[id];
			u64 dm = s_dat[i] & gs, wr = 0;
			u32 c = k == PK_LD || k == PK_ST ? P.cix[slot_of(n.a[0])] : (u32)PN_NONE;
			if (c != PN_NONE && !((all >> c) & 1))
				c = PN_NONE;
			bool s = c != PN_NONE && ((P.f32 >> c) & 1);
			if (P.f32)
			{
				//(ps1 along w/ ps0)
				if (s && k == PK_ST && slot_of(n.a[0]) != P.cs[c])
					continue;
				u32 v0 = okind(n.a[0]) == K_VAL ? val_id(n.a[0]) : nn, v1 = okind(n.a[1]) == K_VAL ? val_id(n.a[1]) : nn;
				if (n.op == OP_a32_ffcvd && v0 < nn && (P.frd[v0] & 1))
				{
					P.rep[id] = (u16)(v0 + 1);
					continue;
				}
				if (n.op == OP_a32_fppkd && v0 < nn && v1 < nn && (P.frd[v0] & P.frd[v1] & 1))
					n.op = OP_a32_fppk;
				else if (s && k == PK_ST && v1 < nn && f.n[v1].op == OP_a32_ffcvs)
				{
					opnd x = f.n[v1].a[0];
					if (okind(x) != K_VAL || res_ty(f.n[val_id(x)], val_res(x)) != T_F32)
						x = mk_val(nb_add(f, OP_a32_fs1, T_F32, x, 0, 0, 3 | (f.aux[v1] & 0x100), (u16)gi), 0);
					n.a[1] = x;
				}
				else if (s && k == PK_ST && v1 < nn && !(P.frd[v1] & 1))
					n.a[1] = mk_val(nb_add(f, OP_a32_ffcvd, T_F32, n.a[1], 0, 0, 0, (u16)gi), 0);
				else if (n.op == OP_a32_fcc && v0 < nn && v1 < nn && (P.frd[v0] & P.frd[v1] & 1))
					f.aux[id] &= ~0x300u;
				else if (!(s && k == PK_ST))
					for (u32 a = 0; a < 3; a++)
					{
						if (okind(n.a[a]) != K_VAL || val_id(n.a[a]) >= nn)
							continue;
						u32 v = val_id(n.a[a]);
						if (P.rep[v])
							n.a[a] = mk_val(P.rep[v] - 1, 0);
						else if (P.frd[v] & 1)
						{
							if (!P.cvt[v])
								P.cvt[v] = nb_add(f, OP_a32_ffcvs, T_F64, mk_val(v, 0), 0, 0, 0, (u16)gi);
							n.a[a] = mk_val(P.cvt[v], 0);
						}
					}
			}
			switch (k)
			{
			case PK_LD:
				if (c != PN_NONE)
				{
					n.op = OP_h_pinrd;
					if (s)
					{
						n.ty = T_F32;
						n.a[0] = mk_slot(P.cs[c]);
						P.frd[id] |= 1;
					}
					f.aux[id] = P.creg[c];
					set_pin(f, id, 0, P.creg[c]);
				}
				break;
			case PK_ST:
				if (c != PN_NONE)
				{
					n.op = OP_h_pinwr;
					if (s)
						n.ty = T_F32;
					f.aux[id] = P.creg[c];
				}
				break;
			case PK_HEAD:
				if (dm)
					f.smap[id] = state_map(P, f, dm, s_mat[i], f.smap[id]);
				break;
			case PK_SYNC:
			case PK_INTERP:
			case PK_EXIT:
			case PK_CSYNC:
				flush(P, f, k == PK_CSYNC || k == PK_INTERP ? dm | (s_dat[i] & cs & c_keep(P, f, i, true)) : dm, s_mat[i], gi);
				break;
			case PK_CALL:
				flush(P, f, s_dat[i] & cs & c_keep(P, f, i, false), s_mat[i], gi);
				break;
			case PK_FCALL: {
				//the ones that stay : a special return writes the dirty ones back (SMK_REG ..) , SMK_HOME the others . (an f32
				//that isn't written on every way here and never read before that : nothing is in the register yet , load)
				const u64 fl = s_dat[i] & c_pre(P, f, id, cs, &wr) & c_keep(P, f, i, true), hm = s_lat[i] & gs & ~(cs | wr) & (fl | ~s_dat[i]) & ~(P.f32 & ~P.lvin & ~s_mat[i]);
				flush(P, f, fl, s_mat[i], gi);
				if ((dm & ~fl) | hm)
					f.smap[id] = state_map(P, f, dm & ~fl, s_mat[i], NIR_NOSMAP, hm);
				break;
			}
			case PK_RET: {
				u64 rd;
				c_eff(P, f, id, &rd);
				flush(P, f, dm & rd, s_mat[i], gi);
				break;
			}
			}
			if (i + 1 == blk_lim(f, b) && nfl)
			{
				u32 m = 0;
				for (u32 q = 0; q < P.nc; q++)
					m |= P.pfl[q] && in_set(P.pm[q], b) ? 1u << (P.pfl[q] - 1) : 0;
				if (m)
					nb_add(f, OP_a32_pflg, T_NONE, 0, 0, 0, m | 1u << 16, (u16)gi);
			}
			nb_keep(f, (u16)id);
			u64 l = s_lat[i];
			if (k == PK_INTERP)
				load(P, f, l & (cs | (c_defs(P, f, id) & gs)), gi);
			else if (k == PK_FCALL)
				load(P, f, l & (cs | wr), gi);
			else if (k == PK_CALL || k == PK_CSYNC)
				load(P, f, l & cs, gi);
		}
	}
	nb_end(f);
	if (!P.f32 || f.oflow)
		return;
	//the doubles nothing reads any more
	nir_count_uses(f);
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (f.n[f.seq[i]].op != OP_a32_ffcvs || f.nuses[f.seq[i]])
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}

//---- the registers' contents ----
static u32 vx_of(opnd o)
{
	return val_id(o) * 2 + val_res(o);
}
static void need_copy(pn_st& P, nfn& f, u32 at, u32 vx)
{
	if (P.ncp >= PN_MAXCP)
	{
		nir_fail(f, "pins: too many copies");
		return;
	}
	P.cp[P.ncp].at = (pn_ix)at;
	P.cp[P.ncp++].vx = (pn_ix)vx;
}

//per block : each pinwr joined to its value's def where the register is free from there on (its old content isn't
//read any more) , else a move ; values that outlive the content they were read from get a copy before it goes
static void contents(pn_st& P, nfn& f)
{
	const hdesc& d = *f.hd;
	//(pins that share a register : the first one of them stands for it)
	u8 rp[NIR_MAXPIN];
	for (u32 p = 0; p < f.npin; p++)
		for (rp[p] = 0; f.pin[rp[p]].hr != f.pin[p].hr;)
			rp[p]++;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow && !f.fail; b++)
	{
		u32 beg = blk_beg(f, b), lim = blk_lim(f, b);
		for (u32 i = beg; i < lim; i++)
		{
			u32 id = f.seq[i];
			P.pos[id] = (u16)i;
			P.last[id * 2] = P.last[id * 2 + 1] = -1;
			P.ren[id * 2] = P.ren[id * 2 + 1] = PN_NO;
			for (u32 a = 0; a < 3; a++)
				if (okind(f.n[id].a[a]) == K_VAL)
					P.last[vx_of(f.n[id].a[a])] = (s32)i;
		}
		//per pin : the values that are its content (chained) , where that content began , the last site that reads it
		pn_ix eh[NIR_MAXPIN];
		s32 est[NIR_MAXPIN], lsite[NIR_MAXPIN];
		bool cs[NIR_MAXPIN];
		for (u32 p = 0; p < f.npin; p++)
		{
			eh[p] = PN_NO;
			est[p] = lsite[p] = (s32)beg - 1;
			cs[p] = !(hr_units(d, f.pin[p].hr) & d.bank[hr_bank(d, f.pin[p].hr)].callee);
		}
		P.ncp = 0;
		for (u32 i = beg; i < lim && !f.fail; i++)
		{
			u32 id = f.seq[i];
			irn& n = f.n[id];
			if (hopi(n.op).hf & HF_CALL)
				for (u32 p = 0; p < f.npin; p++)
					if (cs[p])
					{
						for (u32 x = eh[p]; x != PN_NO; x = P.nxv[x])
							if (P.last[x] > (s32)i)
								need_copy(P, f, i, x);
						eh[p] = PN_NO;
						est[p] = (s32)i;
					}
			if (f.smap[id] != NIR_NOSMAP)
				for (u32 j = 0; j < f.pool[f.smap[id]] && sm_kind(f.pool[f.smap[id] + 1 + j]) != SMK_CMP; j++)
					lsite[rp[pin_of(f, sm_slot(f.pool[f.smap[id] + 1 + j]))]] = (s32)i;
			if (n.op == OP_h_pinrd)
			{
				u32 p = rp[pin_of(f, slot_of(n.a[0]))];
				P.nxv[id * 2] = eh[p];
				eh[p] = (pn_ix)(id * 2);
				//(even one w/o uses reads it here)
				continue;
			}
			if (n.op != OP_h_pinwr)
				continue;
			u32 p = rp[pin_of(f, slot_of(n.a[0]))];
			u32 R = f.pin[p].hr;
			u32 vx = vx_of(n.a[1]), v = vx >> 1, r = vx & 1;
			bool same = false;
			for (u32 x = eh[p]; x != PN_NO; x = P.nxv[x])
				same |= x == vx;
			if (same)
				continue;
			//(a tied operand that ends at v is in the register from its own def on , and so on up the chain : rlwimi after
			//rlwimi . it is moved there first : no other operand of these may be in it)
			s32 dp = P.pos[v];
			bool ok = !(f.n[v].fl & (r ? NF_PIN1 : NF_PIN0)) && hd_cls(d, res_ty(f.n[v], r)) == hr_cls(R);
			for (u32 q = vx; hopi(f.n[q >> 1].op).r[q & 1].k == HK_TIED;)
			{
				const irn& m = f.n[q >> 1];
				u32 t = hopi(m.op).r[q & 1].reg;
				for (u32 a = 0; a < 3; a++)
					if (a != t && okind(m.a[a]) == K_VAL && (f.n[val_id(m.a[a])].fl & (val_res(m.a[a]) ? NF_PIN1 : NF_PIN0)) && f.hreg[val_id(m.a[a])][val_res(m.a[a])] == R)
						ok = false;
				opnd to = m.a[t];
				if (okind(to) != K_VAL || (f.n[val_id(to)].fl & (val_res(to) ? NF_PIN1 : NF_PIN0)) || P.last[vx_of(to)] > dp)
					break;
				q = vx_of(to);
				dp = P.pos[q >> 1];
			}
			ok = ok && est[p] <= dp && lsite[p] <= dp;
			for (u32 x = eh[p]; x != PN_NO && ok; x = P.nxv[x])
				ok = P.last[x] <= dp && P.pos[x >> 1] <= dp;
			if (ok)
			{
				set_pin(f, v, r, R);
				P.nxv[vx] = PN_NO;
				eh[p] = (pn_ix)vx;
				est[p] = P.pos[v];
				pin_st.joined++;
				continue;
			}
			for (u32 x = eh[p]; x != PN_NO; x = P.nxv[x])
				if (P.last[x] > (s32)i)
					need_copy(P, f, i, x);
			eh[p] = PN_NO;
			est[p] = (s32)i;
			pin_st.moves++;
		}
		//the copies
		nb_at(f, (u16)b);
		u32 k = 0;
		for (u32 i = beg; i < lim && !f.oflow; i++)
		{
			u32 id = f.seq[i];
			for (; k < P.ncp && P.cp[k].at == i; k++)
			{
				u32 x = P.cp[k].vx;
				if (P.ren[x] != PN_NO)
					continue;
				P.ren[x] = nb_add(f, OP_h_copy, (u8)res_ty(f.n[x >> 1], x & 1), mk_val(x >> 1, x & 1), 0, 0, 0, f.gidx[id]);
				pin_st.copies++;
			}
			for (u32 a = 0; a < 3; a++)
			{
				opnd o = f.n[id].a[a];
				if (okind(o) == K_VAL && P.ren[vx_of(o)] != PN_NO)
					f.n[id].a[a] = mk_val(P.ren[vx_of(o)], 0);
			}
			nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
}

//stores of what the slot has already (a lane an op leaves alone) go
static void same_st(nfn& f)
{
	static opnd cur[S_SYN_END];
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		memset(cur, 0, sizeof(cur));
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			u32 id = f.seq[i], k = pk_of(f, id);
			const irn& n = f.n[id];
			if (k == PK_LD)
				cur[slot_of(n.a[0])] = mk_val(id, 0);
			else if (k == PK_ST)
			{
				opnd& c = cur[slot_of(n.a[0])];
				opnd v = okind(n.a[1]) == K_VAL ? mk_val(val_id(n.a[1]), val_res(n.a[1])) : (opnd)0;
				if (v && c == v)
					continue;
				c = v;
			}
#if NGC_AOT
			else if (k == PK_FCALL && !(eff_of(f, id).fl & EF_UNK))
			{
				for (u32 s = 0; s < S_GUEST_END; s++)
					if (ss_has(eff_of(f, id).out, s))
						cur[s] = 0;
			}
#endif
			else if (k != PK_NONE && k != PK_HEAD)
				memset(cur, 0, sizeof(cur));
			nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
}

static void pins_run(nfn& f, const jit_profile& p)
{
	f.npin = 0;
	if (!p.pins || !f.hd || f.hd->tgt != HT_A32)
		return;
	cfg_build(f);
	if (f.nb > (nir_big(f) ? PN_MAXB : 128u) || f.oflow || f.b[f.rpo[0]].npred)
	{
		if (!f.oflow)
			nir_fail(f, "pins: too many blocks , or no preheader");
		return;
	}
	//(P_dse's compares , w/ or w/o pins)
#if NGC_AOT
	const bool lz = f.lzg != 0;//(it can be left out)
#else
	const bool lz = true;
#endif
	for (u32 i = 0; i < f.nseq && lz; i++)
		if (f.n[f.seq[i]].op == OP_h_gblk)
			f.smap[f.seq[i]] = dse_lazy(f.gidx[f.seq[i]]);
	pn_st& P = *(pn_st*)nir_scratch(f);
	same_st(f);
	weights(P, f);
	u64 cs = 0;
	u64 all = choose(P, f, &cs);
#if NGC_AOT
	//(a whole function : the last ones that need flags of their own go without a register)
	while (nir_big(f) && pflags(P, f) > RT_NPFLG)
	{
		u32 p = f.npin;
		while (!P.pfl[P.cix[f.pin[p - 1].slot]])
			p--;
		const u32 c = P.cix[f.pin[p - 1].slot];
		P.creg[c] = HR_NONE;
		P.f32 &= ~(1ull << c);
		P.tw &= ~(1ull << c);
		all &= ~(1ull << c);
		cs &= ~(1ull << c);
		memmove(&f.pin[p - 1], &f.pin[p], (f.npin - p) * sizeof(f.pin[0]));
		f.npin--;
	}
#endif
	if (!all)
		return;
	flow(P, f, all, cs);
	rewrite(P, f, all, cs);
	if (f.oflow)
		return;
	//ra gets the rest
	static hdesc hd;
	hd = *f.hd;
	for (u32 i = 0; i < f.npin; i++)
	{
		u32 b = hr_bank(hd, f.pin[i].hr);
		hd.bank[b].alloc &= ~hr_units(hd, f.pin[i].hr);
	}
	contents(P, f);
	f.hd = &hd;
	pin_st.regions++;
	pin_st.pins += f.npin;
}
#if NGC_AOT
void pins_weights(nfn& f, u32* w)
{
	pn_st& P = *(pn_st*)nir_scratch(f);
	weights(P, f);
	memcpy(w, P.w, f.nb * sizeof(w[0]));
}
#endif
const jit_pass P_pins = { "pins", pins_run, P_HIR, 0, P_CFG | P_USES };
