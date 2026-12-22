//pins (pins.h) , core
#include "pins.h"
#include "ra.h"
#include "a32_regs.h"

pin_stats pin_st;

#define PN_MAXB 128//blocks (a region has at most 16 guest blocks , their exits and side blocks)
#define PN_NC 64//candidates : the bits of the masks
#define PN_NONE 0xFF
#define PN_NO 0xFFFF
#define PN_MAXCP 1024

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
	u16 nxv[NIR_MAXN * 2];
	u16 ren[NIR_MAXN * 2];//a pin's value -> its copy
	struct
	{
		u16 at, vx;
	} cp[PN_MAXCP];
	u32 ncp;
};
//per place in seq : dirty before the node , live after it (calls and interps : what to load again)
static u64 s_dat[NIR_MAXSEQ], s_lat[NIR_MAXSEQ];
static_assert(sizeof(pn_st) <= NIR_SCRATCH, "pins state fits the scratch");

u32 pin_of(const nfn& f, u32 s)
{
	for (u32 i = 0; i < f.npin; i++)
		if (f.pin[i].slot == s)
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
	PK_EXIT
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
		return PK_HEAD;
	case OP_h_interp:
		return PK_INTERP;
	case OP_h_exit:
	case OP_h_exit_npc:
	case OP_h_exit_ind:
		return PK_EXIT;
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

//the pins insn gi writes in the context when the interpreter runs it
static u64 c_defs(const pn_st& P, const nfn& f, u32 gi)
{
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

//---- loops , block weights ----
static bool in_set(const u64* m, u32 b)
{
	return (m[b >> 6] >> (b & 63)) & 1;
}
static void weights(pn_st& P, nfn& f)
{
	memset(P.depth, 0, sizeof(P.depth));
	memset(P.lset, 0, sizeof(P.lset));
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
			else
				w += P.w[p] / 2;
		}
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
					l |= s_dat[i];
					break;
				case PK_INTERP:
					l = (l & ~(cs | c_defs(P, f, f.gidx[id]))) | s_dat[i];
					break;
				case PK_CSYNC:
					l = (l & ~cs) | s_dat[i];
					break;
				case PK_CALL:
					l = (l & ~cs) | (s_dat[i] & cs);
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

//---- the choice ----
//the registers for pins per class , callee saved first (units 16-31 of the vfp bank are d8-d15)
static const u8 kPinG[] = { 4, 5, 6, 7, 8, 9 };
static const u8 kPinD[] = { 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27 };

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
			if (k == PK_CALL || k == PK_CSYNC || k == PK_INTERP)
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
	if (!P.nc)
		return 0;
	u64 all = P.nc == 64 ? ~0ull : (1ull << P.nc) - 1;
	flow(P, f, all, 0);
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
				m = s_dat[i];
			else if (k == PK_INTERP)
			{
				m = s_dat[i];
				l = s_lat[i] & c_defs(P, f, f.gidx[id]);
			}
			for (u32 c = 0; c < P.nc; c++)
				gain[c] -= (s64)P.w[b] * (s64)(((m >> c) & 1) + ((l >> c) & 1));
		}
	}
	//best first
	const hdesc& d = *f.hd;
	u32 ng = 0, nd = 0;
	u64 take = 0;
	*cs = 0;
	for (;;)
	{
		u32 bc = PN_NC;
		for (u32 c = 0; c < P.nc; c++)
			if (gain[c] > 0 && (bc == PN_NC || gain[c] > gain[bc]))
				bc = c;
		if (bc == PN_NC || f.npin >= NIR_MAXPIN)
			break;
		s64 g = gain[bc];
		gain[bc] = 0;
		u32 cl = hd_cls(d, P.cty[bc]);
		u32 h = HR_NONE;
		if (cl == A32C_G && ng < sizeof(kPinG))
			h = mk_hr(cl, kPinG[ng++]);
		else if (cl == A32C_D && nd < sizeof(kPinD))
		{
			h = mk_hr(cl, kPinD[nd]);
			//caller saved : a store and a load around every call
			if (!(hr_units(d, h) & d.bank[hr_bank(d, h)].callee))
			{
				if (g <= (s64)(2 * callw))
					continue;
				*cs |= 1ull << bc;
			}
			nd++;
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
	}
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
	u16 t = nb_add(f, OP_h_pinrd, P.cty[c], mk_slot(P.cs[c]), 0, 0, P.creg[c], (u16)gi);
	if (!f.oflow)
		set_pin(f, t, 0, P.creg[c]);
	return t;
}
static void flush(pn_st& P, nfn& f, u64 m, u32 gi)
{
	for (u32 c = 0; c < P.nc; c++)
		if ((m >> c) & 1)
		{
			u16 t = rd(P, f, c, gi);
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
			u16 t = nb_add(f, OP_h_ldctx, P.cty[c], mk_slot(P.cs[c]), 0, 0, 0, (u16)gi);
			u16 w = nb_add(f, OP_h_pinwr, P.cty[c], mk_slot(P.cs[c]), mk_val(t, 0), 0, P.creg[c], (u16)gi);
			if (!f.oflow)
				f.n[w].fl |= NF_SITE;
			pin_st.loads++;
		}
}
static u16 state_map(pn_st& P, nfn& f, u64 m)
{
	u32 n = 0;
	for (u32 c = 0; c < P.nc; c++)
		n += (m >> c) & 1;
	u16 p = nir_pool(f, n);
	for (u32 c = 0; c < P.nc; c++)
		if ((m >> c) & 1)
			nir_pool(f, sm_ent(P.cs[c], P.cs[c] >= S_CR && P.cs[c] < S_CR + 8 ? SMK_WORD : SMK_REG, P.creg[c]));
	return p;
}

static void rewrite(pn_st& P, nfn& f, u64 all, u64 cs)
{
	//(names aren't in the context : only a call's save / restore moves them)
	u64 gs = 0;
	for (u32 c = 0; c < P.nc; c++)
		if (P.cs[c] < S_SYN0)
			gs |= 1ull << c;
	u32 b0 = f.rpo[0];
	u64 lent = P.lin[b0];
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
			load(P, f, lent, NIR_NOGI);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			u32 id = f.seq[i];
			irn& n = f.n[id];
			u32 k = pk_of(f, id), gi = f.gidx[id];
			u64 dm = s_dat[i] & gs;
			u32 c = k == PK_LD || k == PK_ST ? P.cix[slot_of(n.a[0])] : (u32)PN_NONE;
			if (c != PN_NONE && !((all >> c) & 1))
				c = PN_NONE;
			switch (k)
			{
			case PK_LD:
				if (c != PN_NONE)
				{
					n.op = OP_h_pinrd;
					f.aux[id] = P.creg[c];
					set_pin(f, id, 0, P.creg[c]);
				}
				break;
			case PK_ST:
				if (c != PN_NONE)
				{
					n.op = OP_h_pinwr;
					f.aux[id] = P.creg[c];
				}
				break;
			case PK_HEAD:
				if (dm)
					f.smap[id] = state_map(P, f, dm);
				break;
			case PK_SYNC:
			case PK_INTERP:
			case PK_EXIT:
			case PK_CSYNC:
				flush(P, f, k == PK_CSYNC || k == PK_INTERP ? dm | (s_dat[i] & cs) : dm, gi);
				break;
			case PK_CALL:
				flush(P, f, s_dat[i] & cs, gi);
				break;
			}
			nb_keep(f, (u16)id);
			u64 l = s_lat[i];
			if (k == PK_INTERP)
				load(P, f, l & (cs | (c_defs(P, f, gi) & gs)), gi);
			else if (k == PK_CALL || k == PK_CSYNC)
				load(P, f, l & cs, gi);
		}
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
	P.cp[P.ncp].at = (u16)at;
	P.cp[P.ncp++].vx = (u16)vx;
}

//per block : each pinwr joined to its value's def where the register is free from there on (its old content isn't
//read any more) , else a move ; values that outlive the content they were read from get a copy before it goes
static void contents(pn_st& P, nfn& f)
{
	const hdesc& d = *f.hd;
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
		u16 eh[NIR_MAXPIN];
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
				for (u32 j = 0; j < f.pool[f.smap[id]]; j++)
					lsite[pin_of(f, sm_slot(f.pool[f.smap[id] + 1 + j]))] = (s32)i;
			if (n.op == OP_h_pinrd)
			{
				u32 p = pin_of(f, slot_of(n.a[0]));
				P.nxv[id * 2] = eh[p];
				eh[p] = (u16)(id * 2);
				//(even one w/o uses reads it here)
				continue;
			}
			if (n.op != OP_h_pinwr)
				continue;
			u32 p = pin_of(f, slot_of(n.a[0]));
			u32 R = f.pin[p].hr;
			u32 vx = vx_of(n.a[1]), v = vx >> 1, r = vx & 1;
			bool same = false;
			for (u32 x = eh[p]; x != PN_NO; x = P.nxv[x])
				same |= x == vx;
			if (same)
				continue;
			//(a tied operand that ends at v is in the register from its own def on)
			s32 dp = P.pos[v];
			const hop_info& h = hopi(f.n[v].op);
			opnd to = h.r[r].k == HK_TIED ? f.n[v].a[h.r[r].reg] : (opnd)0;
			if (okind(to) == K_VAL && !(f.n[val_id(to)].fl & (val_res(to) ? NF_PIN1 : NF_PIN0)) && P.last[vx_of(to)] <= dp)
				dp = P.pos[val_id(to)];
			bool ok = !(f.n[v].fl & (r ? NF_PIN1 : NF_PIN0)) && est[p] <= dp && lsite[p] <= dp && hd_cls(d, res_ty(f.n[v], r)) == hr_cls(R);
			for (u32 x = eh[p]; x != PN_NO && ok; x = P.nxv[x])
				ok = P.last[x] <= dp && P.pos[x >> 1] <= dp;
			if (ok)
			{
				//a tied operand is moved into the result's register first : no other operand may be there
				if (h.r[r].k == HK_TIED)
					for (u32 a = 0; a < 3; a++)
					{
						opnd o = f.n[v].a[a];
						if (a != h.r[r].reg && okind(o) == K_VAL && (f.n[val_id(o)].fl & (val_res(o) ? NF_PIN1 : NF_PIN0)) && f.hreg[val_id(o)][val_res(o)] == R)
							ok = false;
					}
			}
			if (ok)
			{
				set_pin(f, v, r, R);
				P.nxv[vx] = PN_NO;
				eh[p] = (u16)vx;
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

static void pins_run(nfn& f, const jit_profile& p)
{
	f.npin = 0;
	if (!p.pins || !f.hd || f.hd->tgt != HT_A32)
		return;
	cfg_build(f);
	if (f.nb > PN_MAXB || f.oflow || f.b[f.rpo[0]].npred)
	{
		if (!f.oflow)
			nir_fail(f, "pins: too many blocks , or no preheader");
		return;
	}
	pn_st& P = *(pn_st*)nir_scratch(f);
	weights(P, f);
	u64 cs = 0;
	u64 all = choose(P, f, &cs);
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
const jit_pass P_pins = { "pins", pins_run, P_HIR, 0, P_CFG | P_USES };
