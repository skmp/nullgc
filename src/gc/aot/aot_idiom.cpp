//P_idiom (M , ssa , the first of the aot's) : what compilers write in several insns for want of one , that A32 has
//  !!x      neg r , x ; addic t , r , -1 ; subfe d , t , r (or w/o the neg) is x != 0 . w/ one bit in x that can be set : that bit
//  a field  x & ~m | y , y in the field m (its value's bits known) , is rotlmi : bfi
//  mfcr  two of its fields at once (sel_crcat)
//  -a * b + c , a + -b (--fp fast , safe ; of doubles fast alone)  are c - a * b , a - b : no neg , a nan's sign may be another
#include "aot_opt.h"
#include "gc/jit/passes.h"

u32 id_n[4];

static bool kv(const nfn& f, opnd o, u32* v)
{
	const u32 k = okind(o);
	if (k == K_IMM)
		*v = (u32)imm_val(o);
	else if (k == K_POOL)
		*v = (u32)f.pool[pool_idx(o)];
	else if (k == K_VAL && f.n[val_id(o)].op == OP_const && !f.n[val_id(o)].a[0])
		*v = f.aux[val_id(o)];
	else
		return false;
	return true;
}
static const irn* by(const nfn& f, opnd o, u32 op)
{
	return okind(o) == K_VAL && !val_res(o) && f.n[val_id(o)].op == op ? &f.n[val_id(o)] : 0;
}
static u32 rot(u32 v, u32 n)
{
	n &= 31;
	return n ? v << n | v >> (32 - n) : v;
}
//rotl(*s , *n) & *m that o is . a shift , a mask
static bool rotm(const nfn& f, opnd o, opnd* s, u32* n, u32* m)
{
	if (const irn* x = by(f, o, OP_rotlmask); x && kv(f, x->a[1], n))
	{
		*s = x->a[0];
		*m = f.aux[val_id(o)];
		return true;
	}
	if (const irn* x = by(f, o, OP_slw); x && kv(f, x->a[1], n) && *n < 32)
	{
		*s = x->a[0];
		*m = 0xFFFFFFFF << *n;
		return true;
	}
	if (const irn* x = by(f, o, OP_srw); x && kv(f, x->a[1], n) && *n < 32)
	{
		*s = x->a[0];
		*m = 0xFFFFFFFF >> *n;
		*n = (32 - *n) & 31;
		return true;
	}
	if (const irn* x = by(f, o, OP_and))
		for (u32 k = 0; k < 2; k++)
			if (kv(f, x->a[k ^ 1], m))
			{
				*s = x->a[k];
				*n = 0;
				return true;
			}
	return false;
}
//bits that may be set in o
static u32 bits(const nfn& f, opnd o, u32 deep)
{
	u32 v, n;
	opnd s;
	if (kv(f, o, &v))
		return v;
	if (deep && rotm(f, o, &s, &n, &v))
		return rot(bits(f, s, deep - 1), n) & v;
	if (by(f, o, OP_ld8) || by(f, o, OP_ld16))
		return by(f, o, OP_ld8) ? 0xFF : 0xFFFF;
	return 0xFFFFFFFF;
}
//d = subfe t , r , c : t and c of addc r , -1
static bool truth(nfn& f, u32 id)
{
	const irn& d = f.n[id];
	u32 k, n, m;
	const irn* a = by(f, d.a[0], OP_addc);
	if (!a || okind(d.a[2]) != K_VAL || val_id(d.a[2]) != val_id(d.a[0]) || val_res(d.a[2]) != 1 || a->a[0] != d.a[1] || !kv(f, a->a[1], &k) || k != 0xFFFFFFFF)
		return false;
	opnd x = d.a[1], s;
	if (const irn* g = by(f, x, OP_neg))
		x = g->a[0];
	else if (const irn* g = by(f, x, OP_sub); g && kv(f, g->a[0], &k) && !k)
		x = g->a[1];
	if (!rotm(f, x, &s, &n, &m) || !m || (m & (m - 1)))
		return false;
	f.n[id].op = OP_rotlmask;
	f.n[id].a[0] = s;
	f.n[id].a[1] = mk_imm((s32)((n - (31 - (u32)__builtin_clz(m))) & 31));
	f.n[id].a[2] = 0;
	f.aux[id] = 1;
	return true;
}
static bool field(nfn& f, u32 id)
{
	irn& d = f.n[id];
	for (u32 k = 0; k < 2; k++)
	{
		opnd x, y;
		u32 n, m, r, ym;
		if (!rotm(f, d.a[k], &x, &n, &m) || n || !rotm(f, d.a[k ^ 1], &y, &r, &ym) || !~m || (~m & (~m + (~m & (0 - ~m)))))
			continue;
		const u32 has = rot(bits(f, y, 3), r);
		if ((has & ym & m) || (has & ~m & ~ym))
			continue;
		d.op = OP_rotlmi;
		d.a[0] = y;
		d.a[1] = mk_imm((s32)(r & 31));
		d.a[2] = x;
		f.aux[id] = ~m;
		return true;
	}
	return false;
}
//every other one
static bool two(nfn& f, u32 id)
{
	const irn* p = by(f, f.n[id].a[0], OP_crcat);
	f.aux[id] = p && !f.aux[val_id(f.n[id].a[0])];
	return f.aux[id] != 0;
}
//a single's sum , or product and sum , of something negated . aux 0 .. + .. , 1 .. - .. : a zero's sign is the same too (vmls vnmla) , a
//nan's isn't . a double's too (jit_fp_loose)
static bool negs(nfn& f, u32 id)
{
	irn& d = f.n[id];
	const bool dbl = d.op == OP_ff2 || d.op == OP_ff3, three = d.op == OP_fs3 || d.op == OP_ff3;
	if (dbl && (!jit_fp_loose || !(f.aux[id] & 4)))
		return false;
	bool did = false;
	for (u32 k = 0; k < (three ? 3u : 2u); k++)
	{
		const irn* const n = by(f, d.a[k], dbl ? OP_fneg_b : OP_fs1);
		if (!n || (!dbl && f.aux[val_id(d.a[k])]) || (f.aux[id] & 3) > 1)
			continue;
		if (k == (three ? 2u : 1u))
			f.aux[id] ^= 1;
		else if (three)
			f.aux[id] ^= 3;
		else if (f.aux[id] & 1)
			continue;
		else
		{
			//(-a + b)
			const opnd b = d.a[1];
			d.a[1] = n->a[0];
			d.a[0] = b;
			f.aux[id] ^= 1;
			did = true;
			break;
		}
		d.a[k] = n->a[0];
		did = true;
	}
	return did;
}
static void idiom_run(nfn& f, const jit_profile&)
{
	static u8 ca[NIR_MAXN];//the second result is wanted
	memset(ca, 0, f.nn);
	const auto use = [&](opnd o) {
		if (okind(o) == K_VAL && val_res(o))
			ca[val_id(o)] = 1;
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		for (u32 k = 0; k < kOps[f.n[f.seq[i]].op].na; k++)
			use(f.n[f.seq[i]].a[k]);
		nir_lists(f, f.seq[i], [&](opnd& o) { use(o); });
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		id_n[0] += f.n[id].op == OP_subfe && !ca[id] && truth(f, id);
		id_n[1] += f.n[id].op == OP_or && f.n[id].ty == T_I32 && field(f, id);
		id_n[2] += f.n[id].op == OP_crcat && two(f, id);
		id_n[3] += (f.n[id].op == OP_fs2 || f.n[id].op == OP_fs3 || f.n[id].op == OP_ff2 || f.n[id].op == OP_ff3) && negs(f, id);
	}
}
const jit_pass P_idiom = { "idiom", idiom_run, P_MIR | P_SSA, 0, P_USES };
