//ra validator (ra.h , design sec. 12.8) . owner : ra module
//a forward simulation per block of what every register unit , spill slot and context slot holds , as value identities
//(canons) : an original value is its own , a copy / fill / home refill the canon of what it reads , a remat clone the
//canon of the first h_const w/ the same bits . a use must find its value's canon in its register , a fill / refill
//the canon of the value it names (aux) . fills may repeat (no consuming unspill , Mansell's RAValidation w/o it)
#include "ra.h"
#include <stdarg.h>

#define RV_NV (NIR_MAXN * 2)
#define RV_MAXSLOT 1024
#if NGC_AOT
#define RV_NC 16384
typedef u32 rv_ix;
#else
#define RV_NC 1024//h_const table
typedef u16 rv_ix;//a canon , a value
#endif

struct vstate
{
	rv_ix canon[RV_NV];
	u16 stamp[RV_NV];//block + 1 : defined in it
	u16 spst[RV_NV];//block + 1 : stored to a slot in it
	u16 last[RV_NV];//position of its last use in its block
	rv_ix reg[HB_MAX][64];//canon per unit , 0 unknown
	rv_ix sl[RV_MAXSLOT];
	rv_ix ctx[S_SYN_END];//canon of the value the slot holds (0 unknown) , read back as ctxty
	u8 ctxty[S_SYN_END];
	u16 cnode[RV_NC], cst[RV_NC];
	//h_ldctx ra dropped (every use refilled) : ra keeps the node after it in its aux , the load is simulated there
	u16 dq[RV_NV];
	rv_ix dnext[RV_NV];//block + 1 : queued , the next queued at the same node
	rv_ix dhead[NIR_MAXN];
	u16 dst[NIR_MAXN];//(v_flow : blocks something leads to)
	//pins : what the slot means now (its canon) , per block : bit p its register holds that at the head (pv) , its
	//context does (pc)
	rv_ix sem[NIR_MAXPIN];
	u64 pv[NIR_MAXB], pc[NIR_MAXB];
};
//a pinned slot's value at a block head (canons past every node's)
#define RV_PIN(p) (rv_ix)(RV_NV + 1 + (p))
//and what the interpreter left in one
#if NGC_AOT
#define RV_IPIN(id, p) (RV_PIN(NIR_MAXPIN) + (id)*NIR_MAXPIN + (p))
#else
#define RV_IPIN(id, p) (u16)(RV_PIN(NIR_MAXPIN) + ((id)*NIR_MAXPIN + (p)) % (0xFFFF - RV_PIN(NIR_MAXPIN)))
#endif
static_assert(sizeof(vstate) <= NIR_SCRATCH, "ra validator state fits the scratch");

static bool verr(char* err, u32 errcap, const char* fmt, ...) NGC_PRINTF(3, 4);
static bool verr(char* err, u32 errcap, const char* fmt, ...)
{
	if (errcap)
	{
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(err, errcap, fmt, ap);
		va_end(ap);
	}
	return false;
}

static INLINE u32 b_first(u64 m)
{
	u32 i = 0;
	while (i < 63 && !((m >> i) & 1))
		i++;
	return i;
}
static INLINE u32 vx_of(opnd o)
{
	return val_id(o) * 2 + val_res(o);
}

//the canon of an h_const : the first one in the block w/ the same type and bits
static rv_ix c_canon(vstate& V, const nfn& f, u32 id, u16 st)
{
	const irn& n = f.n[id];
	u32 hsh = (n.ty * 0x9E3779B1u) ^ (n.a[0] * 0x85EBCA6Bu) ^ (f.aux[id] * 0xC2B2AE35u);
	for (u32 k = 0; k < RV_NC; k++)
	{
		u32 i = (hsh + k) & (RV_NC - 1);
		if (V.cst[i] != st)
		{
			V.cst[i] = st;
			V.cnode[i] = (u16)id;
			return (rv_ix)(id * 2 + 1);
		}
		const irn& m = f.n[V.cnode[i]];
		if (m.ty == n.ty && m.a[0] == n.a[0] && f.aux[V.cnode[i]] == f.aux[id])
			return (rv_ix)(V.cnode[i] * 2 + 1);
	}
	return (rv_ix)(id * 2 + 1);
}

//rows that may write guest words of the context besides h_stctx / OF_SLOTW : the validator's own list , not ra's
//ra_gwrite (a slip there shows here) . calls and every row w/ a side effect but the frame's spill and the block head
static bool v_gwrite(u32 op)
{
	if (op == OP_h_spill || op == OP_h_gblk || op == OP_h_gchg || op == OP_h_pinwr || (hopi(op).hf & HF_MEM))
		return false;
	return (kOps[op].fl & (OF_CALL | OF_SIDE)) != 0;
}

static u32 v_pin(const nfn& f, u32 s)
{
	for (u32 p = 0; p < f.npin; p++)
		if (f.pin[p].slot == s || (f.pin[p].tw && f.pin[p].slot + 32u == s))
			return p;
	return 0xFF;
}
//f32 pins (PF_F32) : the pin of the slot a double is loaded from
static u32 v_f32ld(const nfn& f, opnd o)
{
	if (okind(o) != K_VAL || f.n[val_id(o)].op != OP_h_ldctx)
		return 0xFF;
	u32 p = v_pin(f, slot_of(f.n[val_id(o)].a[0]));
	return p != 0xFF && f.pin[p].form == PF_F32 ? p : 0xFF;
}
//what may write a pinned slot in the context : the interpreter , a call
static bool v_fcall(u32 op)
{
#if NGC_AOT
	return h_was(op) == OP_h_call || h_was(op) == OP_h_call_ind;
#else
	return false;
#endif
}
static bool v_interp(u32 op)
{
	return op == OP_h_interp || v_fcall(op);
}
//a call's / a ret's record : slot s read by it , left changed , written at all . pin p : either lane
enum
{
	VE_OUT,
	VE_IN,
	VE_CHG
};
static bool v_eff(const nfn& f, u32 id, u32 s, u32 what)
{
#if NGC_AOT
	const irn& n = f.n[id];
	const ir_eff& e = f.eff[opay(n.a[h_effk(n.op)]) & 0xFFFF];
	return s < S_SYN0 && ((e.fl & EF_UNK) || ss_has(what == VE_IN ? e.in : what == VE_CHG ? e.chg
	                                                                                      : e.out,
	                                                s));
#else
	return true;
#endif
}
static bool v_effp(const nfn& f, u32 id, u32 p, u32 what)
{
	return v_eff(f, id, f.pin[p].slot, what) || (f.pin[p].tw && v_eff(f, id, f.pin[p].slot + 32, what));
}
//the slot of pin p may be written by it at node id
static bool v_idef(const nfn& f, u32 id, u32 p)
{
	if (v_fcall(f.n[id].op))
		return v_effp(f, id, p, VE_OUT);
	u32 gi = f.gidx[id], s = f.pin[p].slot;
	if (s >= S_SYN0)
		return false;
	if (gi >= f.ng || f.g[gi].gop >= gisa::GOP_INVALID)
		return true;
	gisa::regset d = gisa::ud(f.g[gi].gop, f.g[gi].word).def;
	if (s < S_PS0)
		return (d.gprs >> s) & 1;
	if (s < S_CR)
		return ((s < S_PS1 ? d.fps0 : d.fps1) >> (s & 31)) & 1;
	if (s < S_CA)
		return (d.crbits >> (28 - 4 * (s - S_CR))) & 15;
	static const u32 x[5] = { gisa::XS_CA, gisa::XS_OV, gisa::XS_SO, gisa::XS_LR, gisa::XS_CTR };
	return s > S_CTR || (d.xs & x[s - S_CA]);
}
static bool v_syn(const nfn& f, u32 p)
{
	return f.pin[p].slot >= S_SYN0;
}
//pv / pc at the block heads , over every path
static void v_flow(vstate& V, const nfn& f, const hdesc& d)
{
	u64 all = f.npin ? ~0ull >> (64 - f.npin) : 0, cs = 0;
	for (u32 p = 0; p < f.npin; p++)
		if (!(hr_units(d, f.pin[p].hr) & d.bank[hr_bank(d, f.pin[p].hr)].callee))
			cs |= 1ull << p;
	//registers may be shared : what puts something else in one (a row's result , a clobber) ends every pin that is there
	u64 pu[HB_MAX] = { 0, 0, 0, 0 };
	for (u32 p = 0; p < f.npin; p++)
		pu[hr_bank(d, f.pin[p].hr)] |= hr_units(d, f.pin[p].hr);
	for (u32 b = 0; b < f.nb; b++)
		V.pv[b] = V.pc[b] = all;
	V.pv[0] = 0;
	//(what nothing leads to : nothing is known there)
	for (u32 b = 0; b < f.nb; b++)
		V.dst[b] = 0;
	V.dst[0] = 1;
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = 0; b < f.nb; b++)
			for (u32 s = 0; s < 2 && V.dst[b]; s++)
				if (f.b[b].succ[s] != NIR_NOBLK && !V.dst[f.b[b].succ[s]])
					chg = (V.dst[f.b[b].succ[s]] = 1) != 0;
	}
	for (u32 b = 0; b < f.nb; b++)
		if (!V.dst[b])
			V.pv[b] = V.pc[b] = 0;
	for (bool chg = f.npin != 0; chg;)
	{
		chg = false;
		for (u32 b = 0; b < f.nb; b++)
		{
			u64 v = V.pv[b], c = V.pc[b];
			if (!V.dst[b])
				continue;
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				u32 id = f.seq[i];
				const irn& n = f.n[id];
				if (hopi(n.op).hf & HF_CALL)
					v &= ~cs;
				u64 wu[HB_MAX] = { 0, 0, 0, 0 }, hit = 0;
				for (u32 rb = 0; rb < d.nbank; rb++)
					wu[rb] = hopi(n.op).clob[rb];
				for (u32 r = 0; r < kOps[n.op].nr && n.op != OP_h_pinrd; r++)
					if (f.hreg[id][r] != HR_NONE)
						wu[hr_bank(d, f.hreg[id][r])] |= hr_units(d, f.hreg[id][r]);
				if (n.op == OP_h_pinwr && hr_cls(f.aux[id]) < d.ncls)
					wu[hr_bank(d, f.aux[id])] |= hr_units(d, f.aux[id]);
				for (u32 rb = 0; rb < d.nbank; rb++)
					hit |= wu[rb] & pu[rb];
				for (u32 p = 0; p < f.npin && hit; p++)
					if (wu[hr_bank(d, f.pin[p].hr)] & hr_units(d, f.pin[p].hr))
						v &= ~(1ull << p);
				if (v_interp(n.op))
				{
					for (u32 p = 0; p < f.npin; p++)
						if (v_idef(f, id, p))
							v &= ~(1ull << p);
				}
				u32 p = n.op == OP_h_pinwr || n.op == OP_h_stctx || n.op == OP_a32_fpst ? v_pin(f, slot_of(n.a[0])) : 0xFF;
				if (p == 0xFF)
					continue;
				if (n.op != OP_h_pinwr)
				{
					//(ps1 along : the second store)
					if (slot_of(n.a[0]) == f.pin[p].slot + (f.pin[p].tw ? 32u : 0u))
						c |= 1ull << p;
				}
				else
				{
					v |= 1ull << p;
					if (!(n.fl & NF_SITE))
						c &= ~(1ull << p);
				}
			}
			for (u32 s = 0; s < 2; s++)
			{
				u32 t = f.b[b].succ[s];
				if (t != NIR_NOBLK && ((V.pv[t] & ~v) || (V.pc[t] & ~c)))
				{
					V.pv[t] &= v;
					V.pc[t] &= c;
					chg = true;
				}
			}
		}
	}
}

bool ra_validate(const nfn& f, const hdesc& d, char* err, u32 errcap)
{
	if (!(f.props & P_RA))
		return verr(err, errcap, "no P_RA");
	if (!f.ar)
		return verr(err, errcap, "a frozen region (no scratch)");
	if (f.nspill > d.nspill || f.nspill > RV_MAXSLOT)
		return verr(err, errcap, "nspill %u , the frame has %u", f.nspill, d.nspill);
	if (!h_validate(f, err, errcap))
		return false;
	vstate& V = *(vstate*)nir_scratch(const_cast<nfn&>(f));
	for (u32 i = 0; i < f.nn * 2u; i++)
		V.stamp[i] = V.spst[i] = V.dq[i] = 0;
	char hb[8];
	v_flow(V, f, d);
	for (u32 i = 0; i < f.nn; i++)
		V.dst[i] = 0;
	if (f.npin && f.b[0].npred)
		return verr(err, errcap, "pins w/o a preheader");
	for (u32 b = 0; b < f.nb; b++)
	{
		u16 st = (u16)(b + 1);
		memset(V.reg, 0, sizeof(V.reg));
		memset(V.sl, 0, sizeof(V.sl));
		memset(V.ctx, 0, sizeof(V.ctx));
		memset(V.cst, 0, sizeof(V.cst));
		for (u32 p = 0; p < f.npin; p++)
		{
			const nir_pin& x = f.pin[p];
			V.sem[p] = RV_PIN(p);
			if ((V.pc[b] >> p) & 1)
			{
				V.ctx[x.slot] = V.sem[p];
				V.ctxty[x.slot] = x.form == PF_F32 ? (u8)T_F64 : x.ty;
				if (x.tw)
				{
					V.ctx[x.slot + 32] = V.sem[p];
					V.ctxty[x.slot + 32] = T_F64;
				}
			}
			for (u64 m = (V.pv[b] >> p) & 1 ? hr_units(d, x.hr) : 0; m; m &= m - 1)
				V.reg[hr_bank(d, x.hr)][b_first(m)] = V.sem[p];
		}
		u32 beg = blk_beg(f, b), len = f.b[b].seq_len;
		for (u32 i = 0; i < len; i++)
		{
			u32 id = f.seq[beg + i];
			const irn& n = f.n[id];
			for (u32 k = 0; k < 3; k++)
				if (okind(n.a[k]) == K_VAL)
					V.last[vx_of(n.a[k])] = (u16)i;
			//a refill of a dropped load : queue the load at the node ra says followed it
			if (n.op != OP_h_ldctx || !(n.fl & NF_RA) || okind(f.aux[id]) != K_VAL)
				continue;
			u32 av = vx_of(f.aux[id]);
			if (av >= f.nn * 2u || !(f.n[av / 2].fl & NF_DEAD) || V.dq[av] == st)
				continue;
			const irn& m = f.n[av / 2];
			u32 x = val_id(f.aux[av / 2]);
			if (m.op != OP_h_ldctx || okind(f.aux[av / 2]) != K_VAL || x >= f.nn)
				return verr(err, errcap, "%%%u h_ldctx: refills %%%u , a dropped node w/o its position", id, av / 2);
			V.dq[av] = st;
			V.dnext[av] = V.dst[x] == st ? V.dhead[x] : (rv_ix)RV_NV;
			V.dhead[x] = (rv_ix)av;
			V.dst[x] = st;
		}
		for (u32 i = 0; i < len; i++)
		{
			u32 id = f.seq[beg + i];
			const irn& n = f.n[id];
			const op_info& o = kOps[n.op];
			const hop_info& h = hopi(n.op);
			//dropped loads right before this node : the slot's value there
			for (u32 av = V.dst[id] == st ? V.dhead[id] : RV_NV; av != RV_NV; av = V.dnext[av])
			{
				const irn& m = f.n[av / 2];
				u32 s = slot_of(m.a[0]);
				if (!V.ctx[s] || V.ctxty[s] != m.ty)
				{
					V.ctx[s] = (rv_ix)(av + 1);
					V.ctxty[s] = m.ty;
				}
				V.canon[av] = V.ctx[s];
				V.stamp[av] = st;
			}
			//uses
			for (u32 k = 0; k < o.na; k++)
			{
				opnd a = n.a[k];
				if (okind(a) != K_VAL)
					continue;
				u32 vx = vx_of(a);
				if (vx >= f.nn * 2u || V.stamp[vx] != st)
					return verr(err, errcap, "%%%u %s: operand %u (%%%u) isn't defined before it in b%u", id, op_name(n.op), k, val_id(a), b);
				if (h.a[k].k == HK_NONE)
					return verr(err, errcap, "%%%u %s: operand %u is a value , the row takes none", id, op_name(n.op), k);
				if (((a & OV_KILL) != 0) != (V.last[vx] == i))
					return verr(err, errcap, "%%%u %s: operand %u (%%%u) %s", id, op_name(n.op), k, val_id(a), (a & OV_KILL) ? "killed , used later" : "last use w/o a kill");
				u32 hr = f.hreg[val_id(a)][val_res(a)];
				if (hr == HR_NONE)
					return verr(err, errcap, "%%%u %s: operand %u (%%%u) has no register", id, op_name(n.op), k, val_id(a));
				u32 rb = hr_bank(d, hr);
				u64 m = hr_units(d, hr);
				for (u32 u = 0; u < 64; u++)
					if ((m >> u) & 1)
						if (V.reg[rb][u] != V.canon[vx])
						{
							u32 c = V.reg[rb][u];
							if (!c)
								return verr(err, errcap, "%%%u %s: operand %u (%%%u) : %s holds nothing known (clobbered)", id, op_name(n.op), k, val_id(a), hr_name(&d, hr, hb));
							return verr(err, errcap, "%%%u %s: operand %u (%%%u) : %s holds %%%u", id, op_name(n.op), k, val_id(a), hr_name(&d, hr, hb), (c - 1) / 2);
						}
			}
			//pins : the slots' values where C reads them , a state map's registers
#if NGC_AOT
			const u32 was = h_was(n.op);
#else
			const u32 was = n.op;
#endif
			bool leaves = (o.fl & OF_EXIT) && was != OP_h_gblk && !(n.op == OP_h_exit && imm_val(n.a[0]) == EK_PRECOND && !(f.props & P_FN));
			bool sync = leaves || v_interp(n.op);
			//a call : what it neither reads nor changes may be in the state map instead ; a ret : what the callers need
			const bool fc = v_fcall(n.op);
#if NGC_AOT
			const bool ret = was == OP_h_ret;
#else
			const bool ret = false;
#endif
			if (n.op == OP_a32_evcall || n.op == OP_a32_evcallv)
				sync = (kOps[(u32)(f.pool[f.aux[id]] >> 32)].fl & OF_SYNC) != 0;
			for (u32 p = 0; p < f.npin && (sync || was == OP_h_gblk || n.op == OP_a32_al4 || n.op == OP_a32_al4g); p++)
			{
				const nir_pin& x = f.pin[p];
				const bool s = x.form == PF_F32;
				if (v_syn(f, p) || (V.ctx[x.slot] == V.sem[p] && V.ctxty[x.slot] == (s ? (u8)T_F64 : x.ty) && (!x.tw || V.ctx[x.slot + 32] == V.sem[p])))
					continue;
				if (ret && !v_effp(f, id, p, VE_IN))
					continue;
				u32 ok = 0;
				if ((fc ? !v_effp(f, id, p, VE_IN) && !v_effp(f, id, p, VE_CHG) : !sync) && f.smap[id] != NIR_NOSMAP)
					for (u32 j = 0; j < f.pool[f.smap[id]]; j++)
					{
						u64 e = f.pool[f.smap[id] + 1 + j];
						u32 k = s ? (u32)SMK_F32 : x.slot >= S_CR && x.slot < S_CR + 8 ? (u32)SMK_WORD
						                                                               : (u32)SMK_REG;
						ok += v_pin(f, sm_slot(e)) == p && (s ? sm_loc(e) & 0xFF : sm_loc(e)) == x.hr && sm_kind(e) == k;
					}
				if (ok != 1u + x.tw)
					return verr(err, errcap, "%%%u %s: the context of pin %u (slot %u) is stale", id, op_name(n.op), p, x.slot);
			}
			//what the result is
			rv_ix c0 = 0;
			bool ra = (n.fl & NF_RA) != 0;
			//aux : the value a copy / fill / refill stands for (a remat clone's is its constant)
			u32 av = ra && n.op != OP_h_const && okind(f.aux[id]) == K_VAL ? vx_of(f.aux[id]) : RV_NV;
			if (av != RV_NV && av >= f.nn * 2u)
				return verr(err, errcap, "%%%u %s: names no value", id, op_name(n.op));
			//a constant dropped for its clones : its canon is the clones'
			if (av != RV_NV && V.stamp[av] != st && !(av & 1) && f.n[av / 2].op == OP_h_const && n.op != OP_h_ldctx)
			{
				V.canon[av] = c_canon(V, f, av / 2, st);
				V.stamp[av] = st;
			}
			if (n.op == OP_h_copy)
			{
				c0 = okind(n.a[0]) == K_VAL ? V.canon[vx_of(n.a[0])] : 0;
				if (av != RV_NV && (V.stamp[av] != st || V.canon[av] != c0))
					return verr(err, errcap, "%%%u h_copy: doesn't copy %%%u", id, av / 2);
			}
			else if (n.op == OP_h_fill || n.op == OP_h_spill)
			{
				s32 k = imm_val(n.a[0]);
				if (okind(n.a[0]) != K_IMM || k < 0 || k >= (s32)f.nspill)
					return verr(err, errcap, "%%%u %s: slot %d out of the frame (nspill %u)", id, op_name(n.op), k, f.nspill);
				if (n.op == OP_h_fill)
				{
					c0 = V.sl[k];
					if (!c0)
						return verr(err, errcap, "%%%u h_fill: slot %d holds nothing", id, k);
					if (av != RV_NV && (V.stamp[av] != st || V.canon[av] != c0))
						return verr(err, errcap, "%%%u h_fill: slot %d doesn't hold %%%u (%%%u)", id, k, av / 2, (c0 - 1) / 2);
				}
				else if (okind(n.a[1]) == K_VAL)
				{
					u32 vx = vx_of(n.a[1]);
					if (f.n[val_id(n.a[1])].op == OP_h_fill)
						return verr(err, errcap, "%%%u h_spill: spills a fill", id);
					if (ra && V.spst[vx] == st)
						return verr(err, errcap, "%%%u h_spill: %%%u stored twice", id, val_id(n.a[1]));
					V.spst[vx] = st;
					V.sl[k] = V.canon[vx];
				}
			}
			else if (n.op == OP_h_pinrd || n.op == OP_h_pinwr)
			{
				u32 p = v_pin(f, slot_of(n.a[0]));
				if (p == 0xFF || f.aux[id] != f.pin[p].hr || n.ty != f.pin[p].ty)
					return verr(err, errcap, "%%%u %s: not a pin", id, op_name(n.op));
				u32 hr = f.pin[p].hr;
				if (n.op == OP_h_pinrd)
				{
					if (f.hreg[id][0] != hr)
						return verr(err, errcap, "%%%u h_pinrd: not in the pin's register", id);
					for (u64 m = hr_units(d, hr); m; m &= m - 1)
						if (V.reg[hr_bank(d, hr)][b_first(m)] != V.sem[p])
							return verr(err, errcap, "%%%u h_pinrd: %s doesn't hold slot %u", id, hr_name(&d, hr, hb), slot_of(n.a[0]));
					c0 = V.sem[p];
				}
				else
				{
					if (okind(n.a[1]) != K_VAL)
						return verr(err, errcap, "%%%u h_pinwr: no value", id);
					rv_ix c = V.canon[vx_of(n.a[1])];
					if ((n.fl & NF_SITE) && c != V.sem[p])
						return verr(err, errcap, "%%%u h_pinwr: loads something else than slot %u", id, slot_of(n.a[0]));
					V.sem[p] = c;
					for (u64 m = hr_units(d, hr); m; m &= m - 1)
						V.reg[hr_bank(d, hr)][b_first(m)] = c;
				}
			}
			else if (n.op == OP_h_const)
				c0 = c_canon(V, f, id, st);
			//f32 pins : a loaded double rounded is the slot , fclean stands for what the context has , fpst stores the slot
			else if (n.op == OP_a32_ffcvd && v_f32ld(f, n.a[0]) != 0xFF)
				c0 = V.canon[vx_of(n.a[0])];
			else if (n.op == OP_a32_fclean)
			{
				u32 p = v_pin(f, f.aux[id]);
				if (p == 0xFF || f.pin[p].form != PF_F32 || V.ctx[f.aux[id]] != V.sem[p])
					return verr(err, errcap, "%%%u a32_fclean: not a clean f32 pin", id);
				c0 = V.sem[p];
			}
			else if (n.op == OP_a32_fpst)
			{
				u32 p = v_pin(f, slot_of(n.a[0]));
				if (p == 0xFF || f.pin[p].form != PF_F32 || V.canon[vx_of(n.a[1])] != V.sem[p])
					return verr(err, errcap, "%%%u a32_fpst: not the value of slot %u", id, slot_of(n.a[0]));
			}
			else if (n.op == OP_h_ldctx)
			{
				u32 s = slot_of(n.a[0]);
				if (ra)
				{
					if (av == RV_NV || res_ty(f.n[av / 2], av & 1) != n.ty)
						return verr(err, errcap, "%%%u h_ldctx: a refill w/o a value or of another type", id);
					//(a dropped load got its canon where it was , above)
					if (V.stamp[av] != st)
						return verr(err, errcap, "%%%u h_ldctx: refills %%%u , not loaded before it", id, av / 2);
					if (V.ctx[s] != V.canon[av] || V.ctxty[s] != n.ty)
						return verr(err, errcap, "%%%u h_ldctx: the home of %%%u was written since", id, av / 2);
					c0 = V.canon[av];
				}
				else
				{
					//the bits a store of the same type left , else a value of its own
					if (!V.ctx[s] || V.ctxty[s] != n.ty)
					{
						V.ctx[s] = (rv_ix)(id * 2 + 1);
						V.ctxty[s] = n.ty;
					}
					c0 = V.ctx[s];
				}
			}
			//the state map (the state at the site : operands read , nothing written)
			if (f.smap[id] != NIR_NOSMAP)
			{
				u32 p = f.smap[id];
				if (p >= f.npool || p + f.pool[p] >= f.npool)
					return verr(err, errcap, "%%%u: state map out of the pool", id);
				for (u32 j = 0; j < f.pool[p]; j++)
				{
					u64 e = f.pool[p + 1 + j];
					u32 c = 0, s = sm_slot(e), loc = sm_loc(e);
					//(a compare of slots , and its second word : P_dse's , done on the context)
					if (sm_kind(e) == SMK_CMP)
					{
						j++;
						continue;
					}
					//a pin : its register has the slot's value
					u32 pn = v_pin(f, s);
					if (pn != 0xFF)
					{
						u64 m = hr_units(d, f.pin[pn].hr);
						if (f.pin[pn].form == PF_F32)
							loc &= 0xFF;
						//(over a call : not one the call takes , nor one the context hasn't)
						if (fc && (v_effp(f, id, pn, sm_kind(e) == SMK_HOME ? VE_OUT : VE_CHG) || (hr_units(d, loc) & ~d.bank[hr_bank(d, loc)].callee)))
							return verr(err, errcap, "%%%u %s: state map , slot %u doesn't live over it", id, op_name(n.op), s);
						if (fc && sm_kind(e) == SMK_HOME && V.ctx[s] != V.sem[pn])
							return verr(err, errcap, "%%%u %s: state map , the context doesn't have slot %u", id, op_name(n.op), s);
						for (; m; m &= m - 1)
							if (loc != f.pin[pn].hr || V.reg[hr_bank(d, loc)][b_first(m)] != V.sem[pn])
								return verr(err, errcap, "%%%u %s: state map , the register of slot %u doesn't hold it", id, op_name(n.op), s);
						continue;
					}
					if (sm_kind(e) == SMK_REG)
					{
						if (hr_cls(loc) >= d.ncls)
							return verr(err, errcap, "%%%u: state map , bad register", id);
						u64 m = hr_units(d, loc);
						c = V.reg[hr_bank(d, loc)][b_first(m)];
					}
					else if (sm_kind(e) == SMK_SPILL)
						c = loc < f.nspill ? V.sl[loc] : 0;
					else if (sm_kind(e) == SMK_HOME)
						c = s < S_SYN_END ? V.ctx[s] : 0;
					bool ok = c != 0;
					if (ok)
					{
						ok = false;
						for (u32 k = 0; k < o.na; k++)
							if (okind(n.a[k]) == K_VAL && (n.a[k] & OV_WEAK) && V.canon[vx_of(n.a[k])] == c)
								ok = true;
					}
					if (!ok)
						return verr(err, errcap, "%%%u %s: state map entry %u (slot %u) doesn't hold a weak value of the site", id, op_name(n.op), j, s);
				}
			}
			//writes : clobbers , the context , the results
			rv_ix pctx[NIR_MAXPIN];
			for (u32 p = 0; p < f.npin; p++)
			{
				pctx[p] = V.ctx[f.pin[p].slot];
				if (f.pin[p].tw && V.ctx[f.pin[p].slot + 32] != pctx[p])
					pctx[p] = 0;
			}
			for (u32 rb = 0; rb < d.nbank; rb++)
			{
				u64 m = hop_clob(d, n.op, rb);
				for (u32 u = 0; u < 64; u++)
					if ((m >> u) & 1)
						V.reg[rb][u] = 0;
			}
			//(pins aren't in alloc)
			if (hopi(n.op).hf & HF_CALL)
				for (u32 p = 0; p < f.npin; p++)
				{
					u32 rb = hr_bank(d, f.pin[p].hr);
					for (u64 m = hr_units(d, f.pin[p].hr) & ~d.bank[rb].callee; m; m &= m - 1)
						V.reg[rb][b_first(m)] = 0;
				}
			if (n.op == OP_h_stctx)
			{
				u32 s = slot_of(n.a[0]);
				V.ctx[s] = okind(n.a[1]) == K_VAL ? V.canon[vx_of(n.a[1])] : 0;
				V.ctxty[s] = n.ty;
				//(an f32 pin's : its double)
				u32 p = v_pin(f, s);
				if (p != 0xFF && f.pin[p].form == PF_F32 && okind(n.a[1]) == K_VAL && f.n[val_id(n.a[1])].op == OP_a32_ffcvs)
					V.ctx[s] = V.canon[vx_of(f.n[val_id(n.a[1])].a[0])];
			}
			else if (n.op == OP_a32_fpst)
			{
				V.ctx[slot_of(n.a[0])] = V.canon[vx_of(n.a[1])];
				V.ctxty[slot_of(n.a[0])] = T_F64;
			}
			else if (o.fl & OF_SLOTW)
				memset(V.ctx, 0, sizeof(V.ctx));
			else if (v_gwrite(n.op))
			{
				//helpers write guest state , not the frame's names ; a call what its record says
				for (u32 s = 0; s < S_SYN0; s++)
					if (!fc || v_eff(f, id, s, VE_OUT))
						V.ctx[s] = 0;
				//(a pinned slot : only the interpreter writes it , a new value)
				for (u32 p = 0; p < f.npin; p++)
				{
					if (v_syn(f, p))
						continue;
					const bool df = v_interp(n.op) && v_idef(f, id, p), cur = pctx[p] == V.sem[p];
					if (df)
						V.sem[p] = RV_IPIN(id, p);
					V.ctx[f.pin[p].slot] = df || cur ? V.sem[p] : (rv_ix)0;
					if (f.pin[p].tw)
						V.ctx[f.pin[p].slot + 32] = V.ctx[f.pin[p].slot];
				}
			}
			for (u32 r = 0; r < o.nr; r++)
			{
				u32 vx = id * 2 + r;
				rv_ix c = r == 0 && c0 ? c0 : (rv_ix)(vx + 1);
				V.canon[vx] = c;
				V.stamp[vx] = st;
				u32 hr = f.hreg[id][r];
				if (hr == HR_NONE)
					continue;
				u32 rb = hr_bank(d, hr);
				u64 m = hr_units(d, hr);
				for (u32 u = 0; u < 64; u++)
					if ((m >> u) & 1)
						V.reg[rb][u] = c;
			}
		}
		//the edges : what the successors take for granted
		for (u32 s = 0; s < 2; s++)
		{
			u32 t = f.b[b].succ[s];
			for (u32 p = 0; p < f.npin && t != NIR_NOBLK; p++)
			{
				const nir_pin& x = f.pin[p];
				for (u64 m = (V.pv[t] >> p) & 1 ? hr_units(d, x.hr) : 0; m; m &= m - 1)
					if (V.reg[hr_bank(d, x.hr)][b_first(m)] != V.sem[p])
						return verr(err, errcap, "b%u -> b%u: %s doesn't hold slot %u", b, t, hr_name(&d, x.hr, hb), x.slot);
				if (((V.pc[t] >> p) & 1) && !v_syn(f, p) && (V.ctx[x.slot] != V.sem[p] || (x.tw && V.ctx[x.slot + 32] != V.sem[p])))
					return verr(err, errcap, "b%u -> b%u: the context of slot %u is stale", b, t, x.slot);
			}
		}
	}
	return true;
}
