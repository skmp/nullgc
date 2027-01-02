//P_unit (H , ssa , the last before the registers but P_mapk) : who makes what a pair is made of . the a9 passes a result of the vfp on to
//neon some 8 cycles late , a half written by vmov.f32 and a copy by vmov.f64 too , so nothing of the vfp's stands between the pairs :
//  loads      a single that goes into a pair is loaded into both halves (vld1 {d[]}) , or beside a 1.0 (vld1 {d[1]}) . who reads it as a
//             single has one of the halves
//  constants  in both halves , by neon's vmov
//  sums       a single's + - * (and a product w/ a sum) is a pair's if only pairs read it and nothing in it is the vfp's (--fp fast :
//             neon makes zeros of denormals)
//  fppk       one insn by neon of lanes that are there : vext vrev vsli vsri . what the vfp has made is put in both halves once
//a pair is left to the vfp if only stores read it , or if nobody else wants the two in both halves and the vfp has made them . the two
//halves of what the vfp has made are written right before the first pair op that reads them , not behind the row that makes it
#include "aot_opt.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/passes.h"

u32 un_n[4];

enum : u8
{
	U_PAIR = 1,//a pair wants it
	U_VFP = 2,//the vfp , by lane if need be
	U_ELSE = 4,//a map , a phi , a call .. : as it is
	U_ONE = 8,//.. a pair , not as (x , 1.0)
	U_SUM = 16,//a row that may be a pair's
	U_LANE = 32//a product of a pair w/ it : by lane if it is the vfp's
};
static struct
{
	u8 use[NIR_MAXN];
	u8 sum[NIR_MAXN];//1 : becomes a pair's
	u8 rd[NIR_MAXN];//how many read it
	u8 nst[NIR_MAXN];//a pair somebody else than a store reads
	u8 np[NIR_MAXN];//.. how many pairs it goes into
	u8 half[NIR_MAXN];//a fppk of the vfp's
	opnd both[NIR_MAXN];//the pair that has it in both halves
	opnd to[NIR_MAXN];//what it is now
	u32 one;//1.0 , both halves , made in block onb
	u32 onb;
} U;
static const irn* def(const nfn& f, opnd o)
{
	return okind(o) == K_VAL && !val_res(o) ? &f.n[val_id(o)] : 0;
}
static bool single(const nfn& f, opnd o)
{
	const irn* d = def(f, o);
	return d && d->ty == T_F32;
}
static bool load(const irn& n)
{
	return n.op == OP_a32_hld32 || n.op == OP_a32_fmld;
}
//operand k is read by the vfp : a lane would do
static bool by_vfp(u32 op, u32 k)
{
	switch (op)
	{
	case OP_a32_fs3:
	case OP_a32_fssel:
		return k < 2;
	case OP_a32_hst32:
	case OP_a32_fmst:
		return k == 1;
	case OP_a32_fs1:
	case OP_a32_fs2:
	case OP_a32_fsrc:
	case OP_a32_fcc:
	case OP_a32_fsctiw:
	case OP_a32_fsci:
	case OP_a32_fsbits:
	case OP_a32_fsstq:
	case OP_a32_ffcvs:
		return true;
	}
	return false;
}
static bool can_sum(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op, x = f.aux[id] & 0xFF;
	return jit_fp_fast && jit_fp_loose && f.n[id].ty == T_F32 && ((op == OP_a32_fs2 && x < 3) || (op == OP_a32_fs3 && x < 4) || (op == OP_a32_fs1 && x < 3));
}
static void look(nfn& f)
{
	memset(U.use, 0, f.nn);
	memset(U.sum, 0, f.nn);
	memset(U.rd, 0, f.nn);
	memset(U.nst, 0, f.nn);
	memset(U.np, 0, f.nn);
	memset(U.half, 0, f.nn);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		U.sum[id] = can_sum(f, id);
		for (u32 k = 0; k < kOps[n.op].na; k++)
		{
			if (okind(n.a[k]) != K_VAL)
				continue;
			const u32 v = val_id(n.a[k]);
			U.rd[v] += U.rd[v] < 200;
			U.nst[v] |= n.op != OP_a32_hst64 && n.op != OP_a32_fmst2 && n.op != OP_a32_ltst;
			if (!single(f, n.a[k]))
				continue;
			if (n.op == OP_a32_fppk)
				continue;
			if ((n.op == OP_a32_fp2x || n.op == OP_a32_fp3x) && k == 1)
				U.use[v] |= U_LANE;
			else if (U.sum[id])
				U.use[v] |= U_SUM;
			else
				U.use[v] |= by_vfp(n.op, k) ? U_VFP : U_ELSE;
		}
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) != K_VAL)
				return;
			U.rd[val_id(o)] = 200;
			U.nst[val_id(o)] = 1;
			U.use[val_id(o)] |= U_ELSE;
		});
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		if (n.op != OP_a32_fppk)
			continue;
		const bool one = okind(n.a[1]) != K_VAL;
		U.half[id] = !U.nst[id] && single(f, n.a[0]) && (one || single(f, n.a[1]));
		for (u32 k = 0; k < 2; k++)
			if (single(f, n.a[k]))
			{
				U.use[val_id(n.a[k])] |= U.half[id] ? U_VFP : one ? U_PAIR
				                                                  : U_PAIR | U_ONE;
				U.np[val_id(n.a[k])] += U.np[val_id(n.a[k])] < 200;
			}
	}
	//the sums that can't be : somebody else reads them , or what they are of is the vfp's
	for (bool any = true; any;)
	{
		any = false;
		for (u32 i = f.nseq; i-- > 0;)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (!U.sum[id])
				continue;
			bool ok = !(U.use[id] & (U_VFP | U_ELSE)) && U.use[id];
			u32 lanes = 0;
			for (u32 k = 0; k < kOps[n.op].na && ok; k++)
			{
				const irn* d = def(f, n.a[k]);
				ok = d != 0;
				if (!ok || d->ty == T_V2F32)
					lanes++;
				else
					ok = d->op == OP_h_const || U.sum[val_id(n.a[k])] || (load(*d) && !(U.use[val_id(n.a[k])] & U_ELSE));
			}
			if (ok && lanes < 3)
				continue;
			U.sum[id] = 0;
			any = true;
			for (u32 k = 0; k < kOps[n.op].na; k++)
				if (single(f, n.a[k]))
					U.use[val_id(n.a[k])] |= by_vfp(n.op, k) ? U_VFP : U_ELSE;
		}
	}
	//two of the vfp's that go nowhere else
	const auto vfp = [&](opnd o) {
		const u32 v = val_id(o);
		return single(f, o) && !U.sum[v] && U.np[v] == 1 && !load(f.n[v]) && f.n[v].op != OP_h_const;
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		if (n.op != OP_a32_fppk || U.half[id] || !vfp(n.a[0]) || (okind(n.a[1]) == K_VAL && !vfp(n.a[1])))
			continue;
		U.half[id] = 1;
		for (u32 k = 0; k < 2; k++)
			if (okind(n.a[k]) == K_VAL)
				U.use[val_id(n.a[k])] &= ~(U_PAIR | U_ONE);
	}
	//(.. and their operands are wanted in pairs)
	for (u32 i = 0; i < f.nseq; i++)
		for (u32 id = f.seq[i], k = 0; k < kOps[f.n[id].op].na && U.sum[id]; k++)
			if (single(f, f.n[id].a[k]))
				U.use[val_id(f.n[id].a[k])] |= U_PAIR | U_ONE;
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 id = f.seq[i]; (U.use[id] & U_LANE) && (f.n[id].op == OP_h_const || U.sum[id] || (load(f.n[id]) && !(U.use[id] & U_ELSE))))
			U.use[id] |= U_PAIR | U_ONE;
}
static opnd made(u32 id, u32 rd)
{
	U.rd[id] = (u8)rd;
	U.to[id] = U.both[id] = 0;
	return mk_val(id, 0);
}
static opnd add(nfn& f, u32 op, opnd a, opnd b, u32 aux, u32 gi)
{
	return made(nb_add(f, (u16)op, T_V2F32, a, b, 0, aux, (u16)gi), 200);
}
static opnd now(opnd o)
{
	while (okind(o) == K_VAL && U.to[val_id(o)])
		o = (o & (OV_KILL | OV_WEAK)) | U.to[val_id(o)];
	return o;
}
//(what isn't an insn's result has no insn : aot_enter_valid.cpp goes by that)
static opnd konst(nfn& f, u32 w)
{
	const u32 p = nir_pool(f, w | (u64)w << 32);
	return made(nb_add(f, OP_h_const, T_V2F32, mk_op(K_POOL, p), 0, 0, 0, NIR_NOGI), 200);
}
static void both_of(nfn& f, u32 id)
{
	const irn& n = f.n[id];
	if (kOps[n.op].nr && n.ty == T_F32 && (U.use[id] & U_PAIR) && !U.both[id])
		U.both[id] = add(f, OP_a32_fppn, mk_val(id, 0), mk_val(id, 0), 1, NIR_NOGI);
}
//a lane : of pair p , ps1's if low , either if both
struct lane
{
	opnd p;
	bool low, both;
};
static lane lane_of(nfn& f, u32 id, u32 k, u32 b)
{
	const irn& n = f.n[id];
	const opnd o = n.a[k];
	if (okind(o) != K_VAL)
	{
		if (!U.one || U.onb != b)
		{
			U.one = konst(f, 0x3F800000);
			U.onb = b;
		}
		return { U.one, false, true };
	}
	both_of(f, val_id(o));
	if (U.both[val_id(o)])
		return { U.both[val_id(o)], false, true };
	return { o_bare(now(o)), (f.aux[id] >> (8 + k) & 1) != 0, false };
}
//R = (ps0 h , ps1 l)
static opnd put(nfn& f, u32 id, lane h, lane l)
{
	const u32 gi = f.gidx[id];
	if (h.p == l.p && ((h.both && l.both) || (!h.low && l.low)))
		return h.p;
	h.low |= h.both;
	l.low &= !l.both;
	if (!h.low && !l.low && U.rd[val_id(h.p)] == 1)
	{
		un_n[3]++;
		return add(f, OP_a32_fpin, h.p, l.p, 0, gi);
	}
	if (h.low && l.low && U.rd[val_id(l.p)] == 1)
	{
		un_n[3]++;
		return add(f, OP_a32_fpin, l.p, h.p, 1, gi);
	}
	return add(f, OP_a32_fppn, h.p, l.p, 1 | (u32)h.low << 8 | (u32)l.low << 9, gi);
}
//what stands at the head of a block , all of it
static bool heads(u32 op)
{
	return (kOps[op].fl & OF_PHI) || op == OP_h_phi || op == OP_h_cvget;
}
//a double made a single once more in its block : the first one
static void twice(nfn& f)
{
	memset(U.to, 0, f.nn * sizeof(U.to[0]));
	memset(U.both, 0, f.nn * sizeof(U.both[0]));
	bool any = false;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op != OP_a32_ffcvd || okind(n.a[0]) != K_VAL || val_res(n.a[0]))
				continue;
			//(both : the block and the row that made it)
			opnd& q = U.both[val_id(n.a[0])];
			if (q && q >> 16 == b + 1)
			{
				U.to[id] = mk_val(q & 0xFFFF, 0);
				any = true;
			}
			else
				q = (b + 1) << 16 | id;
		}
	for (u32 i = 0; i < f.nseq && any; i++)
	{
		const u32 id = f.seq[i];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			f.n[id].a[k] = now(f.n[id].a[k]);
		nir_lists(f, id, [&](opnd& o) { o = now(o); });
	}
}
//fctiw(z)'s integer alone , if it is all that is read , stays in an s register
static void ints(nfn& f)
{
	static u8 no[NIR_MAXN];
	memset(no, 0, f.nn);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (okind(n.a[k]) == K_VAL)
				no[val_id(n.a[k])] |= n.op != OP_a32_fword || f.aux[id] ? 1 : 2;
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL)
				no[val_id(o)] |= 1;
		});
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		if ((f.n[id].op != OP_a32_fsctiw && f.n[id].op != OP_a32_ffctiw) || !(f.aux[id] & 2) || no[id] != 2)
			continue;
		f.n[id].op = f.n[id].op == OP_a32_fsctiw ? OP_a32_fsci : OP_a32_ffci;
		f.n[id].ty = T_F32;
		f.aux[id] &= ~2u;
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		if (n.op == OP_a32_fword && okind(n.a[0]) == K_VAL && single(f, n.a[0]))
			n.op = OP_a32_fsbits;
	}
}
static void unit_run(nfn& f, const jit_profile&)
{
	ints(f);
	bool any = false;
	for (u32 i = 0; i < f.nseq && !any; i++)
	{
		const u32 op = f.n[f.seq[i]].op;
		any = op == OP_a32_fppk || op == OP_a32_fp2x || op == OP_a32_fp3x;
	}
	if (!any)
		return;
	cfg_build(f);
	if (f.oflow)
		return;
	twice(f);
	look(f);
	memset(U.both, 0, f.nn * sizeof(U.both[0]));
	memset(U.to, 0, f.nn * sizeof(U.to[0]));
	U.one = 0;
	//the loads first : a pair op may stand in front of one in seq (blocks lie as they like)
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		irn& n = f.n[id];
		if (!load(n) || n.ty != T_F32 || !(U.use[id] & U_PAIR) || (U.use[id] & U_ELSE))
			continue;
		n.ty = T_V2F32;
		U.both[id] = mk_val(id, 0);
		const bool one = !(U.use[id] & U_ONE);
		un_n[one]++;
		if (!one)
			continue;
		if (n.op == OP_a32_fmld)
			f.aux[id] |= FMA_ONE;
		else
			f.aux[id] = nir_pool(f, f.pool[f.aux[id]] | HMA_ONE);
	}
	const auto one = [&](opnd o) {
		const irn* d = def(f, o);
		return d && load(*d) && (d->op == OP_a32_fmld ? (f.aux[val_id(o)] & FMA_ONE) != 0 : hma_one(f.pool[f.aux[val_id(o)]])) && U.both[val_id(o)];
	};
	nb_begin(f);
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
	{
		const u32 b = f.rpo[r];
		nb_at(f, (u16)b);
		u32 h = blk_beg(f, b);
		for (; h < blk_lim(f, b) && heads(f.n[f.seq[h]].op); h++)
			nb_keep(f, f.seq[h]);
		for (u32 i = h; i < blk_lim(f, b) && !f.oflow; i++)
		{
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			//(for the blocks behind this one)
			if (kOps[n.op].fl & OF_TERM)
				for (u32 j = blk_beg(f, b); j < i; j++)
					both_of(f, f.seq[j]);
			if (n.op == OP_h_const && n.ty == T_F32 && (U.use[id] & U_PAIR))
			{
				nb_keep(f, (u16)id);
				U.both[id] = konst(f, f.aux[id] | (okind(n.a[0]) == K_POOL ? (u32)f.pool[pool_idx(n.a[0])] : 0u));
				continue;
			}
			if (n.op == OP_a32_fppk)
			{
				//(x , 1.0) of a load is the load
				if (okind(n.a[1]) != K_VAL && one(n.a[0]))
				{
					U.to[id] = o_bare(n.a[0]);
					continue;
				}
				if (U.half[id])
				{
					n.op = OP_a32_fppn;
					nb_keep(f, (u16)id);
					continue;
				}
				const lane x = lane_of(f, id, 0, b);
				const lane y = lane_of(f, id, 1, b);
				const u32 nn = f.nn;
				U.to[id] = put(f, id, x, y);
				//(a pair that was there has more readers now)
				U.rd[val_id(U.to[id])] = f.nn > nn ? U.rd[id] : 200;
				continue;
			}
			//by both halves of a pair , not by a lane : it may be any register then
			if ((n.op == OP_a32_fp2x || n.op == OP_a32_fp3x) && okind(n.a[1]) == K_VAL && U.both[val_id(n.a[1])])
			{
				n.a[1] = U.both[val_id(n.a[1])];
				f.aux[id] = n.op == OP_a32_fp2x ? 2 : f.aux[id] & 0xFF;
				n.op = n.op == OP_a32_fp2x ? OP_a32_fp2 : OP_a32_fp3;
			}
			if (U.sum[id])
			{
				for (u32 k = 0; k < kOps[n.op].na; k++)
				{
					both_of(f, val_id(n.a[k]));
					const u32 lo = f.aux[id] >> (8 + k) & 1;
					//(a fs3's sum has no lane of its own)
					n.a[k] = !U.both[val_id(n.a[k])] ? add(f, OP_a32_fppn, o_bare(now(n.a[k])), o_bare(now(n.a[k])), 1 | lo << 8 | lo << 9, NIR_NOGI) : U.both[val_id(n.a[k])];
				}
				n.op = n.op == OP_a32_fs2 ? OP_a32_fp2 : n.op == OP_a32_fs3 ? OP_a32_fp3
				                                                            : OP_a32_fp1;
				n.ty = T_V2F32;
				f.aux[id] &= 0xFF;
				U.both[id] = mk_val(id, 0);
				un_n[2]++;
			}
			nb_keep(f, (u16)id);
		}
	}
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] != NIR_NOBLK)
			continue;
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			nb_keep(f, f.seq[i]);
	}
	nb_end(f);
	if (f.oflow)
		return;
	const auto to = [&](opnd& o) { o = now(o); };
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			to(f.n[id].a[k]);
		nir_lists(f, id, to);
	}
}
const jit_pass P_unit = { "unit", unit_run, P_HIR | P_SSA, 0, P_USES | P_CFG };
