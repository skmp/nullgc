//nir validator (design sec. 3.6) . the pass manager runs it between passes (NGC_JIT_VALIDATE=1 , tests)
#include "hreg.h"
#include "nir_vec.h"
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
	if (want != T_ANY && dt != want)
		verr(v, "%%%u %s: operand %u is %s , wants %s", id, op_name(n.op), k, nir_ty_name(dt), nir_ty_name(want));
	//def before use . phi operands are checked against the preds (v_phi)
	if (phi_ok)
		return;
	u32 ub = v.blk[id], db = v.blk[d];
	if (ub == db)
	{
		if (v.pos[d] >= v.pos[id])
			verr(v, "%%%u %s: uses %%%u before its def", id, op_name(n.op), d);
	}
	else if (!(f.props & P_SSA))
		verr(v, "%%%u %s: uses %%%u from b%u , no cross block values here", id, op_name(n.op), d, db);
	else if ((f.props & P_CFG) && f.rpoi[ub] != NIR_NOBLK && !cfg_dom(f, db, ub))
		verr(v, "%%%u %s: uses %%%u , b%u doesn't dominate b%u", id, op_name(n.op), d, db, ub);
}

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
				v_use(v, id, a, n.a[a], o.ak[a], o.at[a], (o.fl & OF_PHI) != 0);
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
				if (!(f.props & P_SSA))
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
		}
		for (u32 i = 0; i < f.nseq; i++)
			if (cnt[f.seq[i]] != f.nuses[f.seq[i]])
				verr(v, "%%%u: nuses %u , counted %u", f.seq[i], f.nuses[f.seq[i]], cnt[f.seq[i]]);
	}
	if ((f.props & P_HIR) && !v.bad)
	{
		char e[192];
		if (!h_validate(f, e, sizeof(e)))
			verr(v, "%s", e);
	}
	return !v.bad;
}
