//P_lanes (M , ssa) : a half of a pair nobody reads is anything . the lanes each pair is asked for , from who uses it up , then a pair
//that is put together for one of them only : the pair the float comes out of , one there is w/ it in the same place , or twice itself
//(no conversion , no load and no move for the other one)
#include "aot_opt.h"
#include "gc/jit/passes.h"

u32 ln_n, ln_plant;

static u8 want[NIR_MAXN];//1 : ps0 , 2 : ps1
static opnd to[NIR_MAXN];

static bool pair(const nfn& f, opnd o)
{
	return okind(o) == K_VAL && !val_res(o) && f.n[val_id(o)].ty == T_V2F32;
}
//of operand k (a pair) node id reads , if of itself w is wanted
static u8 reads(const nfn& f, u32 id, u32 k, u8 w)
{
	switch (f.n[id].op)
	{
	case OP_phi:
	case OP_fp1:
	case OP_fp3:
	case OP_fp3x:
	case OP_fp2x:
	case OP_fpsel:
		return w;
	case OP_fp2:
		return f.aux[id] < 4 || (ln_plant & 1) ? w : f.aux[id] == 4 && !(w & 1 << k) ? 0
		                                                                             : 3;
	case OP_fplane:
		return (u8)(1 << f.aux[id]);
	}
	return 3;
}
static const irn* lane(const nfn& f, opnd o, u32 k)
{
	return okind(o) == K_VAL && f.n[val_id(o)].op == OP_fplane && f.aux[val_id(o)] == k && pair(f, f.n[val_id(o)].a[0]) ? &f.n[val_id(o)] : 0;
}
static void lanes_run(nfn& f, const jit_profile&)
{
	memset(want, 0, f.nn);
	memset(to, 0, f.nn * sizeof(to[0]));
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 i = f.nseq; i-- > 0;)
		{
			const u32 id = f.seq[i];
			const auto use = [&](opnd o, u8 m) {
				if (pair(f, o) && (m & ~want[val_id(o)]))
					want[val_id(o)] |= m, ch = true;
			};
			for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
				use(f.n[id].a[k], reads(f, id, k, want[id]));
			nir_lists(f, id, [&](opnd& o) { use(o, f.n[id].op == OP_phi ? want[id] : 3); });
		}
	}
	bool any = false;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			if (n.op != OP_fppk || (want[id] != 1 && want[id] != 2))
				continue;
			const u32 k = want[id] >> 1 ^ (ln_plant >> 1 & 1);
			const opnd x = n.a[k];
			if (okind(x) != K_VAL)
				continue;
			ln_n++;
			if (const irn* l = lane(f, x, k))
			{
				to[id] = l->a[0];
				any = true;
				continue;
			}
			u32 j = i;
			while (j-- > blk_beg(f, b) && !to[id])
				if (const u32 q = f.seq[j]; f.n[q].op == OP_fppk && !to[q] && f.n[q].a[k] == x)
					to[id] = mk_val(q, 0);
			any |= to[id] != 0;
			if (!to[id])
				n.a[k ^ 1] = x;
		}
	const auto now = [&](opnd& o) {
		while (okind(o) == K_VAL && to[val_id(o)])
			o = to[val_id(o)];
	};
	for (u32 i = 0; i < f.nseq && any; i++)
	{
		for (u32 k = 0; k < kOps[f.n[f.seq[i]].op].na; k++)
			now(f.n[f.seq[i]].a[k]);
		nir_lists(f, f.seq[i], now);
	}
}
const jit_pass P_lanes = { "lanes", lanes_run, P_MIR | P_SSA, 0, P_USES };
