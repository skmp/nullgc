//P_bits (M , ssa , value maps : between P_promote and P_sink) : a single that is only moved is a word . lfs , stfs into the pipe
//around a loop , the register read by somebody behind it : the load is an integer's , the f64 is made of the word where it is
//wanted (P_sink takes that behind the loop) . not where the value is a float's more often than a word's
#include "aot_opt.h"
#include "aot_alloc.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include "gc/jit/pins.h"

struct bts
{
	u32 w[NIR_MAXB];
	u16 blk[NIR_MAXN];
	u64 word[NIR_MAXN], val[NIR_MAXN];//how often it is used as one
	u8 no[NIR_MAXN];
	u16 by[NIR_MAXN];//the last way (as f.pred) it was looked at on , + 1
	aot_loops lp;
};
static bts T;
u64 aot_words;

static void bits_run(nfn& f, const jit_profile&)
{
	cfg_build(f);
	if (f.oflow)
		return;
	pins_weights(f, T.w);
	memset(T.word, 0, f.nn * sizeof(u64));
	memset(T.val, 0, f.nn * sizeof(u64));
	memset(T.no, 0, f.nn);
	memset(T.by, 0, f.nn * sizeof(u16));
	aot_loops_of(f, T.lp);
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			T.blk[f.seq[i]] = (u16)b;
	const auto val = [&](opnd o, u32 w) {
		if (okind(o) == K_VAL)
			T.val[val_id(o)] += w;
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], b = T.blk[id];
		const irn& n = f.n[id];
		if (n.op == OP_phi)
		{
			for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
				if (const opnd o = list_at(f, l, k); okind(o) == K_VAL)
				{
					const u32 q = f.b[b].pred_ofs + k, p = f.pred[q], h = T.lp.in[p];
					//(once for all the phis there , a way out of a loop is taken once in eight times)
					if (T.by[val_id(o)] != q + 1)
						val(o, h != NIR_NOBLK && !aot_in_loop(T.lp, b, h) ? T.w[p] / 8 : T.w[p]);
					T.by[val_id(o)] = (u16)(q + 1);
					T.no[val_id(o)] |= f.n[val_id(o)].ty == T_F32;
				}
			continue;
		}
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (const opnd o = n.a[k]; okind(o) == K_VAL)
			{
				if (n.op == OP_fsbits)
					T.word[val_id(o)] += T.w[b];
				else if (n.op != OP_fcvt_sd)
					val(o, T.w[b]), T.no[val_id(o)] = 1;
			}
		//(a map has no word for it)
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL)
				val(o, T.w[b]), T.no[val_id(o)] = 1;
		});
	}
	//(all that is made of it is worth what it is worth)
	for (u32 i = 0; i < f.nseq; i++)
		if (const irn& n = f.n[f.seq[i]]; n.op == OP_fcvt_sd && okind(n.a[0]) == K_VAL)
			T.val[val_id(n.a[0])] += T.val[f.seq[i]];
	const auto word = [&](opnd o) {
		return okind(o) == K_VAL && f.n[val_id(o)].op == OP_fmld && !T.no[val_id(o)] && T.word[val_id(o)] > T.val[val_id(o)];
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		if (n.op == OP_fcvt_sd && word(n.a[0]))
			n.op = OP_fflds;
		const auto it = [&](opnd& o) {
			if (okind(o) == K_VAL && f.n[val_id(o)].op == OP_fsbits && word(f.n[val_id(o)].a[0]))
				o = f.n[val_id(o)].a[0];
		};
		for (u32 k = 0; k < kOps[n.op].na; k++)
			it(n.a[k]);
		nir_lists(f, f.seq[i], it);
	}
	//(nobody has them now)
	for (u32 i = 0; i < f.nseq; i++)
		if (irn& n = f.n[f.seq[i]]; n.op == OP_fsbits && word(n.a[0]))
		{
			n.op = OP_const;
			n.a[0] = 0;
			f.aux[f.seq[i]] = 0;
		}
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 id = f.seq[i]; word(mk_val(id, 0)))
		{
			aot_words++;
			f.n[id].op = OP_ld32;
			f.n[id].ty = T_I32;
		}
}
const jit_pass P_bits = { "bits", bits_run, P_MIR | P_SSA, 0, P_USES };
