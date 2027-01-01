//nir validator (design sec. 3.6) . the pass manager runs it between passes (NGC_JIT_VALIDATE=1 , tests)
#include "hreg.h"
#include "nir_vec.h"
#if NGC_AOT
#include "a32_regs.h"
#endif
#include <stdarg.h>

struct vst
{
	const nfn* f;
	char* err;
	u32 errcap;
	bool bad;
	u16 blk[NIR_MAXN];//block of each node in seq
	u16 pos[NIR_MAXN];//seq index
};

static void verr(vst& v, const char* fmt, ...) NGC_PRINTF(2, 3);
static void verr(vst& v, const char* fmt, ...)
{
	if (v.bad)
		return;
	v.bad = true;
	if (!v.errcap)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(v.err, v.errcap, fmt, ap);
	va_end(ap);
}

static bool int_ty(u32 t)
{
	return t >= T_I1 && t <= T_I64;
}

#if NGC_AOT
static void v_eff(vst& v, u32 id, u32 e)
{
	const nfn& f = *v.f;
	const irn& n = f.n[id];
	if (e >= f.neff)
	{
		verr(v, "%%%u %s: effect record %u out of range", id, op_name(n.op), e);
		return;
	}
	const ir_eff& x = f.eff[e];
	const sset a = ss_all();
	const bool r = n.op == OP_ret || n.op == OP_h_ret || n.op == OP_a32_fret;
	if ((x.in.m[1] | x.out.m[1]) & ~a.m[1])
		verr(v, "%%%u %s: effects on slots past the guest's", id, op_name(n.op));
	if ((x.def.m[0] & ~x.out.m[0]) || (x.def.m[1] & ~x.out.m[1]))
		verr(v, "%%%u %s: def isn't in out", id, op_name(n.op));
	if (r != ((x.fl & EF_RET) != 0) || (r && (ss_any(x.out) || (x.fl & EF_NORET))))
		verr(v, "%%%u %s: the effect record of another op", id, op_name(n.op));
	if ((n.op == OP_call || n.op == OP_h_call || n.op == OP_a32_call || n.op == OP_a32_tail) && (!f.aux[id] || (f.aux[id] & 3)))
		verr(v, "%%%u %s: target 0x%08X", id, op_name(n.op), f.aux[id]);
}
#endif

//a value use : kind legal for the row , defined , typed right , def before use
static void v_use(vst& v, u32 id, u32 k, opnd o, u8 ak, u8 at, bool phi_ok)
{
	const nfn& f = *v.f;
	const irn& n = f.n[id];
	u32 kind = okind(o);
	u32 a = ak & ~AK_OPT;
	if (kind == K_NONE)
	{
		if (!(ak & AK_OPT) && a != AK_NONE)
			verr(v, "%%%u %s: operand %u missing", id, op_name(n.op), k);
		return;
	}
	bool ok = false;
	switch (a)
	{
	case AK_VAL:
		ok = kind == K_VAL || kind == K_IMM || kind == K_POOL || kind == K_SLOT || (kind == K_HREG && (f.props & P_HIR));
		break;
	case AK_IMM:
		ok = kind == K_IMM || kind == K_POOL;
		break;
	case AK_SLOT:
		ok = kind == K_SLOT;
		break;
	case AK_BLK:
		ok = kind == K_BLK;
		break;
	case AK_EXT:
		ok = kind == K_EXT;
		break;
	case AK_EFF:
		ok = kind == K_EXT;
#if NGC_AOT
		if (ok)
			v_eff(v, id, opay(o) & 0xFFFF);
#endif
		break;
	case AK_LIST:
		ok = kind == K_POOL;
		break;
	}
	if (!ok)
	{
		verr(v, "%%%u %s: operand %u has the wrong kind (%u)", id, op_name(n.op), k, kind);
		return;
	}
	u32 want = at == T_ANY ? n.ty : at;
	if (want == T_UNK)
		want = T_ANY;
	if (kind == K_SLOT)
	{
		u32 s = slot_of(o);
		slot_info si = slot_inf(s);
		if (si.ty == T_NONE)
			verr(v, "%%%u %s: bad slot %u", id, op_name(n.op), s);
		else if (!(f.props & P_SLOTMODE) && a == AK_VAL)
			verr(v, "%%%u %s: slot use outside slot mode", id, op_name(n.op));
		else if (a == AK_VAL && si.ty != T_ANY && want != T_ANY && si.ty != want)
			verr(v, "%%%u %s: slot %u is %s , wants %s", id, op_name(n.op), s, nir_ty_name(si.ty), nir_ty_name(want));
		return;
	}
	if (kind == K_IMM && a == AK_VAL && !int_ty(want) && want != T_CR4 && want != T_ANY)
		verr(v, "%%%u %s: immediate for a %s operand", id, op_name(n.op), nir_ty_name(want));
	if (kind == K_POOL && pool_idx(o) >= f.npool)
		verr(v, "%%%u %s: pool index out of range", id, op_name(n.op));
	if (kind == K_BLK && blk_id(o) >= f.nb)
		verr(v, "%%%u %s: block b%u out of range", id, op_name(n.op), blk_id(o));
	if (kind == K_POOL && a == AK_LIST)
	{
		u32 l = pool_idx(o);
		if (l < f.npool)
		{
			u32 ln = list_len(f, l);
			if (l + 1 + ln > f.npool)
				verr(v, "%%%u %s: list past the pool", id, op_name(n.op));
			else
				for (u32 j = 0; j < ln && !v.bad; j++)
					v_use(v, id, k, list_at(f, l, j), AK_VAL, at, true);
		}
		return;
	}
	if (kind != K_VAL)
		return;
	if (val_sel(o))
		verr(v, "%%%u %s: operand %u is a half or a lane , no vertex kernel", id, op_name(n.op), k);
	u32 d = val_id(o);
	if (d >= f.nn || v.blk[d] == NIR_NOBLK)
	{
		verr(v, "%%%u %s: uses %%%u , not in the region", id, op_name(n.op), d);
		return;
	}
	const irn& dn = f.n[d];
	if (val_res(o) >= kOps[dn.op].nr)
	{
		verr(v, "%%%u %s: uses result %u of %%%u (%s) , it has %u", id, op_name(n.op), val_res(o), d, op_name(dn.op), kOps[dn.op].nr);
		return;
	}
	u32 dt = res_ty(dn, val_res(o));
	//(a cr field's nibble in a register is a word too , select takes it for one)
	if (want != T_ANY && dt != want && !((f.props & P_HIR) && dt == T_CR4 && want == T_I32))
		verr(v, "%%%u %s: operand %u is %s , wants %s", id, op_name(n.op), k, nir_ty_name(dt), nir_ty_name(want));
	//def before use . phi operands are checked against the preds (v_phi)
	if (phi_ok)
		return;
	u32 ub = v.blk[id], db = v.blk[d];
	if (ub == db)
	{
		if (v.pos[d] >= v.pos[id] && !(f.props & P_GRA))
			verr(v, "%%%u %s: uses %%%u before its def", id, op_name(n.op), d);
	}
	else if (f.props & P_GRA)
		return;
	else if (!(f.props & P_SSA))
		verr(v, "%%%u %s: uses %%%u from b%u , no cross block values here", id, op_name(n.op), d, db);
	else if ((f.props & P_CFG) && f.rpoi[ub] != NIR_NOBLK && !cfg_dom(f, db, ub))
		verr(v, "%%%u %s: uses %%%u , b%u doesn't dominate b%u", id, op_name(n.op), d, db, ub);
}

#if NGC_AOT
//a value map : on sync sites (gp alone : on whatever may run C , a memory access that turns out to be mmio) , a slot once , each operand a value there of the kind's type
//(put : the slots passed in registers to the call at id , told : its lr in this map only)
static void v_vmap(vst& v, u32 id, const sset& put, bool told)
{
	const nfn& f = *v.f;
	const u32 l = f.vmap[id];
	if (l == NIR_NOSMAP)
		return;
	const op_info& o = kOps[f.n[id].op];
	const bool sync = nir_leaves(f, id);
	if (!sync && !(o.fl & OF_TIME) && !(is_hop(f.n[id].op) && (hopi(f.n[id].op).hf & HF_MEM)))
		verr(v, "%%%u %s: a value map on an op that can't leave", id, o.name);
	if (l >= f.npool || l + 1 + f.pool[l] > f.npool)
	{
		verr(v, "%%%u %s: value map past the pool", id, o.name);
		return;
	}
	//(a call , a ret : what is read in there , or written and maybe brought back , the context has to have)
	sset had = ss_none(), no = ss_none();
	for (u32 k = 0; k < o.na; k++)
		if ((o.ak[k] & ~AK_OPT) == AK_EFF)
		{
			const ir_eff* e = nir_known_eff(f, id);
			no = e ? e->in : ss_all();
			ss_or(no, e ? e->chg : ss_all());
			//(one passed that nobody in there writes : whoever wants it later says so)
			sset x = put;
			ss_andn(x, e ? e->chg : ss_all());
			ss_andn(no, x);
			if (told)
				ss_del(no, S_LR);
		}
	bool gp = false;
	sset mem = ss_none();
	for (u32 j = 0; j < list_len(f, l) && !v.bad; j++)
	{
		const u64 e = f.pool[l + 1 + j];
		const u32 s = vm_slot(e), k = vm_kind(e);
		char t[16];
		if (s >= S_MEM)
		{
			//(a saved one's word : where the function leaves , once , and it has to know where that is)
			bool ok = sync && k < VMK_COUNT && !ss_has(mem, s - S_MEM) && (k == VMK_VAL || (k == VMK_F32 && slot_inf(s).ty == T_F64) || k == VMK_RET);
			u32 q = 0;
			while (q < f.fr.nh && f.fr.hs[q].slot != s - S_MEM)
				q++;
			if (!ok || q == f.fr.nh || (k == VMK_RET && s != S_MEM + S_LR))
			{
				verr(v, "%%%u %s: value map entry %u : %s isn't saved , or not there", id, o.name, j, slot_name(s, t));
				return;
			}
			ss_add(mem, s - S_MEM);
			if (k != VMK_RET)
				v_use(v, id, 3, (opnd)e, AK_VAL, k == VMK_F32 ? (u8)T_F32 : slot_inf(s).ty, false);
			else if ((opnd)e)
				verr(v, "%%%u %s: value map : ret takes nothing", id, o.name);
			continue;
		}
		if (s > S_GP || k >= VMK_COUNT || (!sync && s != S_GP) || (s < S_GP ? ss_has(had, s) : gp))
		{
			verr(v, "%%%u %s: value map entry %u : slot %u kind %u", id, o.name, j, s, k);
			return;
		}
		if (s < S_GP && ss_has(no, s))
		{
			verr(v, "%%%u %s: value map : %s has to be in the context here", id, o.name, slot_name(s, t));
			return;
		}
		s < S_GP ? ss_add(had, s) : (void)(gp = true);
		const u32 st = slot_inf(s).ty;
		const bool ok = k == VMK_VAL || st == (k == VMK_F32 ? T_F64 : k == VMK_HPTR || k == VMK_ADD || k == VMK_RET ? T_I32
		                                                                                                            : T_CR4);
		if (!ok || (vm_words(k) == 2 && j + 1 >= list_len(f, l)))
		{
			verr(v, "%%%u %s: value map : %s as %s", id, o.name, slot_name(s, t), kVmk[k]);
			return;
		}
		if (k == VMK_RET)
		{
			if ((opnd)e)
				verr(v, "%%%u %s: value map : ret takes nothing", id, o.name);
			continue;
		}
		const u8 want = k == VMK_VAL ? (u8)st : (u8)(k == VMK_F32 ? T_F32 : k == VMK_HPTR ? T_PTR
		                                                                                  : T_I32);
		v_use(v, id, 3, (opnd)e, AK_VAL, want, false);
		if (vm_words(k) == 2)
			v_use(v, id, 3, (opnd)f.pool[l + 1 + ++j], AK_VAL, T_I32, false);
	}
}
#endif

#if NGC_AOT
//the places (nir_conv) : gets at the function's head as its line says or right behind a call , puts w/ nothing that leaves or calls up to
//their call , a ret's as the line says ; each register once , one a call may change , of the slot's class
static void v_places(vst& v)
{
	const nfn& f = *v.f;
	const nir_conv& c = f.fr.cv;
	auto place = [&](u32 id, sset* s, u64* rs) -> void {
		const irn& n = f.n[id];
		const u32 h = cv_hr(f.aux[id]), t = slot_of(n.a[0]), fl = cv_fl(f.aux[id]);
		const bool put = n.op == OP_cv_put || n.op == OP_h_cvput;
		if (t >= S_GUEST_END || ss_has(*s, t) || (put && !n.a[1] != ((fl & CVF_TOLD) != 0)) || (fl & CVF_KNOWN && (!put || h != HR_NONE || okind(n.a[1]) == K_VAL)))
			return verr(v, "%%%u %s: not a place", id, op_name(n.op));
		ss_add(*s, t);
		if (fl & CVF_TOLD)
			return t != S_LR || h != HR_NONE || !put ? verr(v, "%%%u %s: only the lr of a call can be told", id, op_name(n.op)) : (void)0;
		if (fl & CVF_KNOWN)
			return;
		if (h == HR_NONE || hr_cls(h) != hd_cls(kA32, slot_inf(t).ty) || hr_reg(h) >= kA32.cls[hr_cls(h)].nregs)
			return verr(v, "%%%u %s: in no register for it", id, op_name(n.op));
		const u32 b = hr_bank(kA32, h);
		const u64 u = hr_units(kA32, h);
		if ((u & rs[b]) || (u & ~hb_caller(kA32, b)) || (!b && hr_reg(h) > A_R3))
			return verr(v, "%%%u %s: the register is another's", id, op_name(n.op));
		rs[b] |= u;
	};
	auto in = [&](const cv_pl* p, u32 n, u32 id) {
		for (u32 i = 0; i < n; i++)
			if (p[i].slot == slot_of(f.n[id].a[0]))
				return p[i].hr == cv_hr(f.aux[id]) && p[i].fl == cv_fl(f.aux[id]);
		return false;
	};
	for (u32 b = 0; b < f.nb && !v.bad; b++)
	{
		sset s = ss_none();
		u64 rs[HB_MAX] = { 0, 0, 0, 0 };
		u16 put[CV_IN];
		u32 np = 0, ng = 0;
		bool get = !b, own = !b;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !v.bad; i++)
		{
			const u32 id = f.seq[i], op = f.n[id].op, was = h_was(op);
			if (op == OP_cv_get || op == OP_h_cvget)
			{
				if (!get || np)
					return verr(v, "%%%u %s: not behind a call , nor at the entry", id, op_name(op));
				if (own && !in(c.in, c.ni, id))
					return verr(v, "%%%u %s: not what the conv line says", id, op_name(op));
				ng += own;
				place(id, &s, rs);
				continue;
			}
			if (own && op != OP_a32_stk && op != OP_a32_prol)
			{
				own = false;
				for (u32 k = 0; k < c.ni; k++)
					ng += c.in[k].hr == HR_NONE;
				if (ng != c.ni)
					return verr(v, "b0: %u of %u arguments taken", ng, c.ni);
			}
			if (get && !own)
			{
				get = false;
				s = ss_none();
				memset(rs, 0, sizeof(rs));
			}
			if (op == OP_cv_put || op == OP_h_cvput)
			{
				if (np >= CV_IN)
					return verr(v, "%%%u %s: too many", id, op_name(op));
				put[np++] = (u16)id;
				place(id, &s, rs);
				continue;
			}
			const bool call = op == OP_call || was == OP_h_call || op == OP_a32_tail, ret = op == OP_ret || op == OP_h_ret || op == OP_a32_fret;
			if (ret)
			{
				for (u32 k = 0; k < np; k++)
					if (!in(c.out, c.no, put[k]))
						return verr(v, "%%%u %s: not what the conv line says", put[k], op_name(f.n[put[k]].op));
				if (np != c.no)
					return verr(v, "%%%u %s: %u of %u results", id, op_name(op), np, c.no);
			}
			else if (np && !call && (kOps[op].fl & (OF_CALL | OF_SYNC | OF_EXIT | OF_TERM)))
				return verr(v, "%%%u %s: between arguments and their call", id, op_name(op));
			if (!call && !ret)
				continue;
			np = 0;
			s = ss_none();
			memset(rs, 0, sizeof(rs));
			get = call && op != OP_a32_tail;
		}
	}
}
#endif

//a phi's i-th value comes from pred i : its def dominates that pred
static void v_phi(vst& v, u32 id, u32 b)
{
	const nfn& f = *v.f;
	const irn& n = f.n[id];
	if (okind(n.a[0]) != K_POOL)
		return;
	u32 l = pool_idx(n.a[0]);
	if (!(f.props & P_CFG))
		return;
	if (list_len(f, l) != f.b[b].npred)
	{
		verr(v, "%%%u phi: %u values , b%u has %u preds", id, list_len(f, l), b, f.b[b].npred);
		return;
	}
	for (u32 j = 0; j < list_len(f, l); j++)
	{
		opnd o = list_at(f, l, j);
		if (okind(o) != K_VAL)
			continue;
		u32 d = val_id(o);
		u32 p = f.pred[f.b[b].pred_ofs + j];
		if (f.rpoi[p] != NIR_NOBLK && !cfg_dom(f, v.blk[d], p))
			verr(v, "%%%u phi: value %u (%%%u) doesn't dominate pred b%u", id, j, d, p);
	}
}

#if NGC_AOT
//somebody has written the context's lr before row i of b , on every way
static bool v_lrset(const nfn& f, u32 b, u32 i)
{
	const auto wr = [&](u32 id) {
		const ir_eff* e = nir_known_eff(f, id);
		return f.n[id].op == OP_h_stctx ? slot_of(f.n[id].a[0]) == S_LR : e ? !(kOps[f.n[id].op].fl & OF_TERM) && ss_has(e->out, S_LR)
		                                                                    : (kOps[f.n[id].op].fl & OF_CALL) != 0;
	};
	for (; i-- > blk_beg(f, b);)
		if (wr(f.seq[i]))
			return true;
	for (u32 k = 0; k < f.nb; k++)
		if (k != b && (f.props & P_CFG) && f.rpoi[k] != NIR_NOBLK && f.rpoi[b] != NIR_NOBLK && cfg_dom(f, k, b))
			for (u32 j = blk_beg(f, k); j < blk_lim(f, k); j++)
				if (wr(f.seq[j]))
					return true;
	return false;
}
#endif
bool nir_validate(const nfn& f, char* err, u32 errcap)
{
	if (f.props & P_VEC)
		return xv_valid(f, err, errcap);
	static vst v;
	v.f = &f;
	v.err = err;
	v.errcap = errcap;
	v.bad = false;
	if (errcap)
		err[0] = 0;
	if (f.oflow)
	{
		verr(v, "arena overflow");
		return false;
	}
	bool gl = (f.props & P_GIR) != 0;
	for (u32 i = 0; i < f.nn; i++)
		v.blk[i] = NIR_NOBLK;
	u32 k = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		const irb& x = f.b[b];
		if (x.seq_beg != k || x.seq_beg + x.seq_len > f.nseq)
			verr(v, "b%u: seq slice out of order", b);
		k = x.seq_beg + x.seq_len;
		for (u32 s = 0; s < 2; s++)
			if (x.succ[s] != NIR_NOBLK && x.succ[s] >= f.nb)
				verr(v, "b%u: succ out of range", b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !v.bad; i++)
		{
			u32 id = f.seq[i];
			if (id >= f.nn)
				verr(v, "b%u: node %u out of range", b, id);
			else if (v.blk[id] != NIR_NOBLK)
				verr(v, "%%%u is in seq twice", id);
			else
			{
				v.blk[id] = b;
				v.pos[id] = i;
			}
		}
	}
	if (k != f.nseq)
		verr(v, "seq has nodes past the last block");
	if (f.nb == 0)
		verr(v, "no blocks");
	for (u32 i = 0; i < f.ng && !v.bad; i++)
		if (f.g[i].gop != gisa::decode(f.g[i].word))
			verr(v, "gi %u: gop doesn't match the word", i);
	for (u32 b = 0; b < f.nb && !v.bad; b++)
	{
		const irb& x = f.b[b];
		bool heads = true;
		u32 nterm = 0;
#if NGC_AOT
		sset put = ss_none();
		bool told = false;
#endif
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !v.bad; i++)
		{
			u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op >= OP_COUNT)
			{
				verr(v, "%%%u: bad op %u", id, n.op);
				break;
			}
			const op_info& o = kOps[n.op];
			if (f.gidx[id] != NIR_NOGI && f.gidx[id] >= f.ng)
				verr(v, "%%%u %s: gi out of range", id, o.name);
			//level
			if (gl != (o.lvl == L_G))
				verr(v, "%%%u %s: level %u op in a %s region", id, o.name, o.lvl, gl ? "G" : "M");
			if ((o.lvl == L_H) != ((f.props & P_HIR) != 0))
				verr(v, "%%%u %s: level %u op in a%s H region", id, o.name, o.lvl, (f.props & P_HIR) ? "n" : " non");
			if (o.lvl == L_G)
			{
				if (gisa::decode(f.aux[id]) != n.op)
					verr(v, "%%%u %s: aux 0x%08X isn't this op", id, o.name, f.aux[id]);
				if (n.a[0] || n.a[1] || n.a[2])
					verr(v, "%%%u %s: G nodes have no operands", id, o.name);
				continue;
			}
			//w/o results ty types the '*' operands (st_slot)
			bool anyop = o.at[0] == T_ANY || o.at[1] == T_ANY || o.at[2] == T_ANY;
			if (o.nr == 0 && n.ty != T_NONE && !anyop)
				verr(v, "%%%u %s: no result , ty %u", id, o.name, n.ty);
			if (o.nr && (n.ty == T_NONE || n.ty >= T_ANY || (o.rt[0] != T_ANY && o.rt[0] != n.ty)))
				verr(v, "%%%u %s: result type %s , the row says %s", id, o.name, nir_ty_name(n.ty), nir_ty_name(o.rt[0]));
			for (u32 a = o.na; a < 3; a++)
				if (n.a[a])
					verr(v, "%%%u %s: operand %u past the row's %u", id, o.name, a, o.na);
			for (u32 a = 0; a < o.na && !v.bad; a++)
				if (n.a[a] || !(o.fl & OF_PHI) || !(f.props & P_GRA))
					v_use(v, id, a, n.a[a], o.ak[a], o.at[a], (o.fl & OF_PHI) != 0);
#if NGC_AOT
			if (!v.bad)
				v_vmap(v, id, put, told);
			if (n.op == OP_cv_put || n.op == OP_h_cvput)
			{
				if (cv_fl(f.aux[id]) & CVF_TOLD)
					told = true;
				else if (!(cv_fl(f.aux[id]) & CVF_BOTH) && slot_of(n.a[0]) < S_GUEST_END)
					ss_add(put, slot_of(n.a[0]));
			}
			else if (o.fl & (OF_CALL | OF_TERM))
			{
				put = ss_none();
				told = false;
			}
#endif
#if NGC_AOT
			if (is_cv(n.op) && okind(n.a[0]) == K_SLOT && (n.a[1] || n.ty != T_NONE) && slot_inf(slot_of(n.a[0])).ty != n.ty)
				verr(v, "%%%u %s: slot is %s , node ty %s", id, o.name, nir_ty_name(slot_inf(slot_of(n.a[0])).ty), nir_ty_name(n.ty));
#endif
			if ((n.op == OP_st_slot || n.op == OP_ld_slot) && okind(n.a[0]) == K_SLOT)
			{
				slot_info si = slot_inf(slot_of(n.a[0]));
				if (si.ty != T_ANY && si.ty != n.ty)
					verr(v, "%%%u %s: slot is %s , node ty %s", id, o.name, nir_ty_name(si.ty), nir_ty_name(n.ty));
			}
			if (o.fl & OF_PHI)
			{
				if (!heads)
					verr(v, "%%%u phi: not at the block head", id);
				//out of ssa (sec. 3.6) : no phis , no cross block values
				if (!(f.props & (P_SSA | P_GRA)))
					verr(v, "%%%u phi: not in an ssa region", id);
				v_phi(v, id, b);
			}
			else
				heads = false;
			if (o.fl & OF_TERM)
			{
				nterm++;
				if (i != blk_lim(f, b) - 1)
					verr(v, "%%%u %s: terminator not last in b%u", id, o.name, b);
				u16 s[2] = { NIR_NOBLK, NIR_NOBLK };
				nir_term_succ(n, s);
				if (x.succ[0] != s[0] || x.succ[1] != s[1])
					verr(v, "b%u: succ doesn't match its terminator", b);
			}
		}
		if (!gl && nterm != 1 && !v.bad)
			verr(v, "b%u: %u terminators , wants 1", b, nterm);
		if (gl && x.ng && x.g0 + x.ng > f.ng)
			verr(v, "b%u: guest insns out of range", b);
	}
	if ((f.props & P_USES) && !v.bad)
	{
		static u16 cnt[NIR_MAXN];
		memset(cnt, 0, sizeof(cnt));
		for (u32 i = 0; i < f.nseq; i++)
		{
			const irn& n = f.n[f.seq[i]];
			const op_info& o = kOps[n.op];
			for (u32 a = 0; a < o.na; a++)
			{
				if ((o.ak[a] & ~AK_OPT) == AK_LIST && okind(n.a[a]) == K_POOL)
				{
					u32 l = pool_idx(n.a[a]);
					for (u32 j = 0; j < list_len(f, l); j++)
						if (okind(list_at(f, l, j)) == K_VAL)
							cnt[val_id(list_at(f, l, j))]++;
				}
				else if (okind(n.a[a]) == K_VAL)
					cnt[val_id(n.a[a])]++;
			}
#if NGC_AOT
			const u32 l = f.vmap[f.seq[i]];
			for (u32 j = 0; l != NIR_NOSMAP && j < list_len(f, l); j++)
				if (okind(list_at(f, l, j)) == K_VAL)
					cnt[val_id(list_at(f, l, j))]++;
#endif
		}
		for (u32 i = 0; i < f.nseq; i++)
			if (cnt[f.seq[i]] != f.nuses[f.seq[i]])
				verr(v, "%%%u: nuses %u , counted %u", f.seq[i], f.nuses[f.seq[i]], cnt[f.seq[i]]);
	}
#if NGC_AOT
	if (!gl && !v.bad)
		v_places(v);
	//(an lr only told isn't in the context)
	bool tl = false;
	for (u32 k = 0; k < f.fr.cv.ni; k++)
		tl |= (f.fr.cv.in[k].fl & CVF_TOLD) != 0;
	for (u32 b = 0; b < f.nb && tl && (f.props & P_HIR) && !v.bad; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (const irn& n = f.n[f.seq[i]]; n.op == OP_h_ldctx && slot_of(n.a[0]) == S_LR && !v_lrset(f, b, i))
				verr(v, "%%%u %s: the lr is told , not in the context", f.seq[i], op_name(n.op));
	if (!gl && !v.bad)
	{
		char e[192];
		if (!aot_pipe_valid(f, e, sizeof(e)) || !aot_late_valid(f, e, sizeof(e)))
			verr(v, "%s", e);
	}
#endif
	if ((f.props & P_HIR) && !v.bad)
	{
		char e[192];
		if (!h_validate(f, e, sizeof(e)))
			verr(v, "%s", e);
#if NGC_AOT
		else if (f.fr.on && !aot_frame_valid(f, e, sizeof(e)))
			verr(v, "%s", e);
#endif
	}
	return !v.bad;
}
