//values shared over the whole function (docs/dynarec/AOT-STAGES.md stage 5) , M , behind the block passes :
//  values   the same row off the same operands as in a block that dominates this one -> that one's . not what is made again
//           in RM_CHEAP insns , nor compares (a branch is on the host's flags) , nor floats (a name of one has no register)
//  loads    of the same bytes w/ nothing in between that may write them , on any way (a dataflow : a diamond in between doesn't
//           end it) . by the access's memory class (sh_cls) : the own frame over all but its stores , the others not over an
//           event , a call , mmio , a store that isn't known to be elsewhere . a gather pipe write is to the pipe . a pointer's
//           only where it is ram : proven , AA_PTR_RAM , or a test at the head of a loop or a block w/ an event test , a miss
//           leaves there before the block has done anything
//  loops    what is the same every time around is made before them , i * m becomes a sum
//  the host pointers : aot_hp.cpp , floats by twos : aot_pairs.cpp
#include "aot_share.h"
#include "gc/jit/pins.h"
#include "gc/jit/passes.h"
#include "gc/jit/ssa.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32_enc.h"
#include "gc/mem/gmem.h"

sh_st sh;
aot_share_stats sh_n;
#define CHK_MAX 64
//tests that a pointer is to ram : root + k at block b's head , or at b's end , in front of loop h (what root is the first time) . or
//that it is far enough from another (sh_apart)
struct ld_chk
{
	opnd root;
	u32 k;
	u16 b, h;
	u32 gain;
	bool on;
	opnd by;//(far : root + k - by isn't under it , the window's bits)
	u32 far;
	u64 to[(NIR_MAXB + 63) / 64];//(at a head) blocks w/ a load it is for
};
static ld_chk chk[CHK_MAX];
static u32 nchk;

//---- the function ----
void sh_look(nfn& f)
{
	static u32 w[NIR_MAXB];
	cfg_build(f);
	pins_weights(f, w);
	nir_node_blocks(f, sh.blk);
	memcpy(sh.w, w, f.nb * sizeof(w[0]));
	memset(sh.rep, 0, f.nn * sizeof(sh.rep[0]));
	memset(sh.ins, 0, f.nn * sizeof(sh.ins[0]));
	memset(sh.call, 0, f.nb);
	sh.chg = false;
	for (u32 b = 0; b < f.nb; b++)
		sh.lh[b] = sh.up[b] = sh.pre[b] = sh.back[b] = SH_NOL;
	//(inner loops first : their blocks are done as one)
	static u16 st[NIR_MAXPRED + NIR_MAXB];
	for (u32 r = f.nrpo; r-- > 0;)
	{
		const u32 h = f.rpo[r];
		u32 n = 0, in = 0, bk = 0;
		for (u32 i = 0; i < f.b[h].npred; i++)
		{
			const u32 p = f.pred[f.b[h].pred_ofs + i];
			if (f.rpoi[p] == NIR_NOBLK)
				continue;
			const bool b = cfg_dom(f, h, p);
			(b ? sh.back : sh.pre)[h] = (u16)p;
			(b ? bk : in)++;
			if (b)
				st[n++] = (u16)p;
		}
		if (in != 1)
			sh.pre[h] = SH_NOL;
		if (bk != 1)
			sh.back[h] = SH_NOL;
		if (!bk)
			continue;
		sh.lh[h] = (u16)h;
		while (n)
		{
			u32 b = st[--n];
			if (sh.lh[b] == SH_NOL)
				sh.lh[b] = (u16)h;
			else
			{
				for (b = sh.lh[b]; sh.up[b] != SH_NOL;)
					b = sh.up[b];
				if (b == h)
					continue;
				sh.up[b] = (u16)h;
			}
			for (u32 i = 0; i < f.b[b].npred && n < sizeof(st) / sizeof(st[0]); i++)
				if (f.rpoi[f.pred[f.b[b].pred_ofs + i]] != NIR_NOBLK)
					st[n++] = f.pred[f.b[b].pred_ofs + i];
		}
	}
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 op = f.n[f.seq[i]].op;
			for (u32 h = sh.lh[b]; h != SH_NOL && (op == OP_call || op == OP_call_ind || op == OP_interp); h = sh.up[h])
				sh.call[h] = 1;
		}
}
bool sh_in(u32 b, u32 h)
{
	for (b = b == NIR_NOBLK ? SH_NOL : sh.lh[b]; b != SH_NOL && b != h;)
		b = sh.up[b];
	return b == h;
}
bool sh_k(const nfn& f, opnd o, u32* v)
{
	o = sh_r(o);
	if (okind(o) == K_IMM)
		*v = (u32)imm_val(o);
	else if (okind(o) == K_POOL)
		*v = (u32)f.pool[pool_idx(o)];
	else if (okind(o) == K_VAL && f.n[val_id(o)].op == OP_const)
		*v = f.n[val_id(o)].a[0] ? (u32)f.pool[pool_idx(f.n[val_id(o)].a[0])] : f.aux[val_id(o)];
	else
		return false;
	return true;
}
bool sh_out(const nfn& f, opnd o, u32 h)
{
	u32 v;
	return sh_k(f, o, &v) || (okind(sh_r(o)) == K_VAL && !sh_in(sh.blk[val_id(sh_r(o))], h));
}
u32 sh_body(const nfn& f, u32 b)
{
	u32 i = blk_beg(f, b), g = i;
	while (f.n[f.seq[i]].op == OP_phi)
		i++;
	for (g = i; g < blk_lim(f, b) && f.n[f.seq[g]].op != OP_gblk && f.n[f.seq[g]].op != OP_gchg;)
		g++;
	return f.seq[g + 1 < blk_lim(f, b) ? g + 1 : i];
}

//---- changes ----
opnd sh_r(opnd o)
{
	while (okind(o) == K_VAL && !val_res(o) && sh.rep[val_id(o)])
		o = sh.rep[val_id(o)];
	return o;
}
void sh_ins(u32 at, u32 id)
{
	u16* q = &sh.ins[at];
	while (*q)
		q = &sh.nxt[*q - 1];
	*q = (u16)(id + 1);
	sh.nxt[id] = 0;
	sh.rep[id] = 0;
	sh.ins[id] = 0;
	sh.blk[id] = sh.blk[at];
	sh.chg = true;
}
u32 sh_node(nfn& f, u32 op, u32 ty, opnd a, opnd b, u32 aux, u32 at)
{
	const u32 id = nir_node(f, (u16)op, (u8)ty, a, b, 0, aux, NIR_NOGI);
	if (!f.oflow)
		sh_ins(at, id);
	return id;
}
void sh_apply(nfn& f)
{
	if (!sh.chg || f.oflow)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			for (u32 k = sh.ins[id]; k; k = sh.nxt[k - 1])
				nb_keep(f, (u16)(k - 1));
			if (!sh.rep[id])
				nb_keep(f, (u16)id);
		}
	}
	nb_end(f);
	for (u32 i = 0; i < nchk; i++)
	{
		chk[i].root = sh_r(chk[i].root);
		chk[i].by = sh_r(chk[i].by);
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		const op_info& o = kOps[n.op];
		for (u32 k = 0; k < o.na; k++)
			if ((o.ak[k] & ~AK_OPT) == AK_LIST && okind(n.a[k]) == K_POOL)
				for (u32 l = pool_idx(n.a[k]), j = 0; j < list_len(f, l); j++)
					f.pool[l + 1 + j] = sh_r(list_at(f, l, j));
			else
				n.a[k] = sh_r(n.a[k]);
		const u32 l = f.vmap[f.seq[i]];
		for (u32 j = 0; l != NIR_NOSMAP && j < list_len(f, l); j++)
			if (okind(list_at(f, l, j)) == K_VAL)
				f.pool[l + 1 + j] = (f.pool[l + 1 + j] & ~(u64)0xFFFFFFFF) | sh_r(list_at(f, l, j));
	}
	f.props &= ~(P_CFG | P_USES);
}

//---- sums ----
opnd sh_kop(nfn& f, u32 v)
{
	return imm_fits((s32)v) ? mk_imm((s32)v) : mk_pool(nir_pool(f, v));
}
opnd sh_root(const nfn& f, opnd o, u32* k)
{
	*k = 0;
	for (u32 v;;)
	{
		o = sh_r(o);
		if (sh_k(f, o, &v))
		{
			*k += v;
			return 0;
		}
		if (okind(o) != K_VAL || val_res(o))
			return o;
		const irn& n = f.n[val_id(o)];
		if (n.op != OP_add && n.op != OP_addc)//(the count of addic. too)
			return o;
		const u32 c = sh_k(f, n.a[1], &v) ? 1 : 0;
		if (!c && !sh_k(f, n.a[0], &v))
			return o;
		*k += v;
		o = n.a[c ^ 1];
	}
}
opnd sh_sum(nfn& f, opnd o, u32 k, u32 at)
{
	if (!o)
		return sh_kop(f, k);
	return k ? mk_val(sh_node(f, OP_add, T_I32, o, sh_kop(f, k), 0, at), 0) : o;
}

//---- what steps ----
opnd phi_way(const nfn& f, u32 id, u32 from)
{
	const u32 b = sh.blk[id], l = pool_idx(f.n[id].a[0]);
	for (u32 i = 0; i < f.b[b].npred; i++)
		if (f.pred[f.b[b].pred_ofs + i] == from)
			return sh_r(list_at(f, l, i));
	return 0;
}
bool sh_ind(const nfn& f, opnd o, u32 h, u32* step)
{
	u32 k;
	if (okind(o) != K_VAL || val_res(o) || sh.pre[h] == SH_NOL || sh.back[h] == SH_NOL)
		return false;
	const irn& n = f.n[val_id(o)];
	if (n.op == OP_phi)
	{
		if (sh.blk[val_id(o)] != h || n.ty != T_I32 || sh_root(f, phi_way(f, val_id(o), sh.back[h]), &k) != o)
			return false;
		*step = k;
		return k != 0;
	}
	if (n.op != OP_add || !sh_in(sh.blk[val_id(o)], h))
		return false;
	for (u32 i = 0; i < 2; i++)
		if (sh_out(f, n.a[i ^ 1], h) && sh_ind(f, sh_root(f, n.a[i], &k), h, step))
			return true;
	return false;
}
opnd sh_first(nfn& f, opnd o, u32 h)
{
	const irn n = f.n[val_id(o)];
	const u32 at = sh_term(f, sh.pre[h]);
	u32 k, s;
	if (n.op == OP_phi)
	{
		o = phi_way(f, val_id(o), sh.pre[h]);
		return sh_k(f, o, &k) ? sh_kop(f, k) : o;
	}
	const u32 i = sh_out(f, n.a[1], h) && sh_ind(f, sh_root(f, n.a[0], &k), h, &s) ? 0 : 1;
	const opnd r = sh_root(f, n.a[i], &k);
	const opnd x = sh_sum(f, sh_first(f, r, h), k, at);
	return mk_val(sh_node(f, OP_add, T_I32, sh_r(n.a[i ^ 1]), x, 0, at), 0);
}
opnd sh_phi(nfn& f, u32 ty, opnd first, u32 h, u32* id)
{
	static opnd v[NIR_MAXPRED];
	for (u32 i = 0; i < f.b[h].npred; i++)
		v[i] = first;
	*id = sh_node(f, OP_phi, ty, mk_pool(nir_list(f, v, f.b[h].npred)), 0, 0, f.seq[blk_beg(f, h)]);
	return mk_val(*id, 0);
}
void sh_phi_back(nfn& f, u32 phi, u32 h, opnd next)
{
	for (u32 i = 0; i < f.b[h].npred; i++)
		if (f.pred[f.b[h].pred_ofs + i] == sh.back[h])
			f.pool[pool_idx(f.n[phi].a[0]) + 1 + i] = next;
}

//---- values ----
//insns of a row that may be shared (or moved out of a loop) , 0 : not one
static u32 v_own(const irn& n)
{
	if (n.ty != T_I32)
		return 0;
	switch (n.op)
	{
	case OP_add:
	case OP_sub:
	case OP_neg:
	case OP_and:
	case OP_or:
	case OP_xor:
	case OP_andc:
	case OP_orc:
	case OP_nand:
	case OP_nor:
	case OP_eqv:
	case OP_not:
	case OP_clz:
	case OP_sext8:
	case OP_sext16:
	case OP_rotl:
		return 1;
	case OP_rotlmask:
	case OP_rotlmi:
	case OP_slw:
	case OP_srw:
	case OP_sraw:
		return 2;
	case OP_mul:
	case OP_mulhs:
	case OP_mulhu:
		return 3;
	case OP_divs:
	case OP_divu:
		return 20;
	}
	return 0;
}
//.. w/ what it is made of
static u32 v_cost(const nfn& f, opnd o, u32 depth = 0)
{
	o = sh_r(o);
	if (okind(o) != K_VAL || val_res(o))
		return 0;
	const irn& n = f.n[val_id(o)];
	u32 c = v_own(n);
	for (u32 k = 0; c && k < kOps[n.op].na && depth < 4; k++)
		c += v_cost(f, n.a[k], depth + 1);
	return c;
}
#define VH 4096
static void values(nfn& f)
{
	static u16 hd[VH], nx[NIR_MAXN];
	memset(hd, 0, sizeof(hd));
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			irn& n = f.n[id];
			u32 v;
			//(a sum w/ a constant goes into an access's distance)
			if (sh.rep[id] || v_cost(f, mk_val(id, 0)) <= RM_CHEAP || (n.op == OP_add && (sh_k(f, n.a[0], &v) || sh_k(f, n.a[1], &v))))
				continue;
			u64 key[3];
			for (u32 k = 0; k < 3; k++)
			{
				n.a[k] = sh_r(n.a[k]);
				key[k] = sh_k(f, n.a[k], &v) ? 1ull << 32 | v : n.a[k];
			}
			if ((kOps[n.op].fl & OF_COMM) && key[0] < key[1])
			{
				const u64 t = key[0];
				key[0] = key[1];
				key[1] = t;
			}
			const u32 h = (u32)((((key[0] * 31 + key[1]) * 31 + key[2] + n.op) * 0x9E3779B97F4A7C15ull) >> 52);
			for (u32 q = hd[h]; q && !sh.rep[id]; q = nx[q - 1])
			{
				const irn& m = f.n[q - 1];
				if (m.op != n.op || f.aux[q - 1] != f.aux[id] || !cfg_dom(f, sh.blk[q - 1], b))
					continue;
				u64 mk[3];
				for (u32 k = 0; k < 3; k++)
				{
					u32 v;
					mk[k] = sh_k(f, m.a[k], &v) ? 1ull << 32 | v : m.a[k];
				}
				const bool x = (kOps[n.op].fl & OF_COMM) && mk[0] < mk[1];
				if (mk[x] == key[0] && mk[!x] == key[1] && mk[2] == key[2])
				{
					sh.rep[id] = mk_val(q - 1, 0);
					sh.chg = true;
					sh_n.val++;
				}
			}
			if (!sh.rep[id])
			{
				nx[id] = hd[h];
				hd[h] = (u16)(id + 1);
			}
		}
}

//---- loads ----
bool sh_acc(u32 op, u32* n, bool* st)
{
	*st = kOps[op].fl & OF_MEMW;
	switch (op)
	{
	case OP_ld8:
	case OP_st8:
		*n = 1;
		return true;
	case OP_ld16:
	case OP_ld16s:
	case OP_st16:
		*n = 2;
		return true;
	case OP_ld32:
	case OP_st32:
	case OP_fmld:
	case OP_fmst:
		*n = 4;
		return true;
	case OP_fmldp:
	case OP_fmldd:
	case OP_fmstp:
	case OP_fmstd:
		*n = 8;
		return true;
	}
	return false;
}
u32 sh_cls(const nfn& f, u32 id)
{
	u32 k, c = AMC_COUNT;
	const u32 gi = f.gidx[id];
	if (aot_cur.p && gi < f.ng)
		c = aot_mem_class(*aot_cur.p, aot_owner(gi), f.g[gi].gpc);
	if (c != AMC_COUNT)
		return c;
	return !sh_root(f, f.n[id].a[0], &k) && mem_ram_pa(k, 4) != 0xFFFFFFFF ? (u32)AMC_GLOBAL : (u32)AMC_UNK;
}

#define LD_MAX 2048
#define LD_W (LD_MAX / 64)
#define CHK_COST 4//of a test (add cmp b) , an insn is held up by the load
struct ld_c
{
	opnd root;
	u32 k;
	u16 id;
	u8 n, cls;
	bool ram;
};
static ld_c ld_[LD_MAX];
static u32 nld;
static u16 ld_ix[NIR_MAXN];//1 + a load's
struct ld_set
{
	u64 m[LD_W];
};

//nobody has the address of the own frame
static bool hidden()
{
	return (aot_cur.p->cfg->assume & AA_STACK_PRIVATE) && !(aot_cur.p->fn[aot_cur.fn].fl & AFN_ESC);
}
//a known place in it , and one of class c off something else (AMC_UNK : an array in it too)
bool sh_not_frame(u32 c)
{
	return c == AMC_PTR ? hidden() : c != AMC_STACK && c != AMC_UNK && (aot_cur.p->cfg->assume & AA_STACK_PRIVATE);
}
static void kill_all(ld_set& s, bool stack)
{
	stack |= !hidden();
	for (u32 i = 0; i < nld; i++)
		if (stack || ld_[i].cls != AMC_STACK)
			s.m[i >> 6] &= ~(1ull << (i & 63));
}
//const addresses : cached or not is the same memory
static u32 k_at(opnd root, u32 k)
{
	return root ? k : k & 0x3FFFFFFF;
}
static void ld_kill(const nfn& f, u32 id, ld_set& s)
{
	const irn& n = f.n[id];
	u32 by, k;
	bool st;
	switch (n.op)
	{
	case OP_gblk:
		kill_all(s, false);
		return;
	case OP_gchg:
	case OP_gp_w8:
	case OP_gp_w16:
	case OP_gp_w32:
	case OP_al4:
		return;
	case OP_call:
	case OP_call_ind: {
		const ir_eff* e = nir_known_eff(f, id);
		kill_all(s, !e || (e->mwr & (1u << AMC_STACK | 1u << AMC_PTR | 1u << AMC_UNK)));
		return;
	}
	}
	if (sh_acc(n.op, &by, &st))
	{
		if (!st)
			return;
		const opnd r = sh_root(f, n.a[0], &k);
		const u32 c = sh_cls(f, id), a = k_at(r, k - (by == 8 ? 4 : 0));
		for (u32 i = 0; i < nld; i++)
		{
			const ld_c& l = ld_[i];
			if (!((s.m[i >> 6] >> (i & 63)) & 1))
				continue;
			const bool apart = l.root == r ? a - l.k >= l.n && l.k - a >= by : (l.cls == AMC_STACK && sh_not_frame(c)) || (c == AMC_STACK && sh_not_frame(l.cls));
			if (!apart)
				s.m[i >> 6] &= ~(1ull << (i & 63));
			else if (l.root != r)
				aot_cur.assumed |= AA_STACK_PRIVATE;
		}
		return;
	}
	const u32 fl = kOps[n.op].fl;
	if (!(fl & OF_TERM) && (fl & (OF_CALL | OF_MEMW | OF_SLOTW | OF_TRAP | OF_SYNC | OF_EXIT)) && n.op != OP_st_slot)
		kill_all(s, true);
}
//the head a pointer can be tested at for a load in block b : its value is there , all of the state too
static u32 chk_at(const nfn& f, opnd root, u32 b)
{
	for (u32 d = b, w = sh.w[b]; d != NIR_NOBLK; d = f.idom[d])
	{
		u32 i = blk_beg(f, d);
		while (f.n[f.seq[i]].op == OP_phi)
			i++;
		const u32 v = sh.blk[val_id(root)];
		if (v == d && f.n[val_id(root)].op != OP_phi)
			return NIR_NOBLK;
		const u32 g = f.seq[i];
		if (f.n[g].op == OP_gblk && f.gidx[g] < f.ng && (v == d || cfg_dom(f, v, d)))
			//(not where P_dse left a cr field to the event's state map , nor if a branch may go around the load : it may be 0 then)
			return 8 * sh.w[d] <= 9 * w && (!f.lzg || f.lzg[f.gidx[g]] == NIR_NOSMAP) ? d : (u32)NIR_NOBLK;
		if (v == d)
			return NIR_NOBLK;
	}
	return NIR_NOBLK;
}
//what o , a value at h's head , is on the way in
static opnd way_in(const nfn& f, opnd o, u32 h, u32 from, const u16* pred)
{
	for (u32 i = blk_beg(f, h); i < blk_lim(f, h) && okind(o) == K_VAL && f.n[f.seq[i]].op == OP_phi; i++)
		if (f.seq[i] == val_id(o))
			for (u32 j = 0; j < list_len(f, pool_idx(f.n[f.seq[i]].a[0])); j++)
				if (pred[j] == from)
					return sh_r(list_at(f, pool_idx(f.n[f.seq[i]].a[0]), j));
	return o;
}
//.. a sum of one and what stays the same there (sh_ind's) : made where the nodes go now
static opnd way_sum(nfn& f, opnd o, u32 h, u32 from, const u16* pred)
{
	u32 v;
	if (sh_k(f, o, &v))
		return sh_kop(f, v);
	if (sh_out(f, o, h) || f.n[val_id(o)].op != OP_add)
		return way_in(f, o, h, from, pred);
	const irn n = f.n[val_id(o)];
	const opnd a = way_sum(f, sh_r(n.a[0]), h, from, pred);
	const opnd b = way_sum(f, sh_r(n.a[1]), h, from, pred);
	return mk_val(nb_add(f, OP_add, T_I32, a, b, 0, 0, NIR_NOGI), 0);
}
//.. or in front of a loop around b (no store , call or event changes where a device is) : the outermost it is the same in , or
//where it steps by 64 kb at most w/ an access each time : it gets to no device w/o one outside of ram , that is done by its address .
//only one that every round loads by (else it may be 0) , and not of a loop w/ calls : an event in there leaves it , nobody comes back in
static u32 chk_loop(const nfn& f, opnd root, u32 k, u32 b)
{
	u32 to = SH_NOL, s, v;
	for (u32 h = sh.lh[b]; h != SH_NOL; h = sh.up[h])
	{
		u32 i = blk_beg(f, h);
		while (f.n[f.seq[i]].op == OP_phi)
			i++;
		const u32 g = f.seq[i], pre = sh.pre[h];
		if (sh.call[h] || sh.back[h] == SH_NOL || !cfg_dom(f, b, sh.back[h]))
			break;
		const bool ok = pre != SH_NOL && f.b[pre].succ[1] == NIR_NOBLK && f.n[g].op == OP_gblk && f.gidx[g] < f.ng && (!f.lzg || f.lzg[f.gidx[g]] == NIR_NOSMAP);
		if (sh_out(f, root, h))
		{
			to = ok ? h : to;
			continue;
		}
		if (to != SH_NOL || !ok || (f.n[val_id(root)].op != OP_phi && (aot_cur.nopass & ANP_INDEXED)) || !sh_ind(f, root, h, &s) || s + 65536 > 131072)
			break;
		if (sh_k(f, way_in(f, root, h, pre, &f.pred[f.b[h].pred_ofs]), &v) && v + k + 0x80000000 >= RAM_SIZE)
			break;
		for (u32 r = 0; r < f.nrpo; r++)
			for (u32 x = f.rpo[r], j = blk_beg(f, x); j < blk_lim(f, x) && sh_in(x, h) && cfg_dom(f, x, sh.back[h]); j++)
			{
				bool st;
				u32 o, n;
				if (sh_acc(f.n[f.seq[j]].op, &n, &st) && !sh.rep[f.seq[j]] && sh_root(f, f.n[f.seq[j]].a[0], &o) == root && o - k + 4096 < 8192)
					return h;
			}
		break;
	}
	return to;
}
static ld_chk* chk_of(const nfn& f, const ld_c& l, u32 b)
{
	const u32 h = chk_loop(f, l.root, l.k, b), at = h != SH_NOL ? sh.pre[h] : chk_at(f, l.root, b);
	if (at == NIR_NOBLK)
		return 0;
	for (u32 i = 0; i < nchk; i++)
		if (chk[i].b == at && chk[i].h == h && chk[i].root == l.root && l.k - chk[i].k + 4096 < 8192)
			return &chk[i];
	if (nchk == CHK_MAX)
		return 0;
	chk[nchk] = { l.root, l.k, (u16)at, (u16)h, 0, false, 0, 0, {} };
	return &chk[nchk++];
}
static void loads(nfn& f)
{
	static u16 hd[VH], nx[LD_MAX], cnt[LD_MAX];
	for (u32 i = 0; i < nchk; i++)
		chk[i].gain = 0;
	const bool any_ram = aot_cur.p && (aot_cur.p->cfg->assume & AA_PTR_RAM);
	nld = 0;
	memset(hd, 0, sizeof(hd));
	memset(ld_ix, 0, f.nn * sizeof(ld_ix[0]));
	for (u32 r = 0; r < f.nrpo && nld < LD_MAX; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && nld < LD_MAX; i++)
		{
			const u32 id = f.seq[i], op = f.n[id].op;
			u32 by, k;
			bool st;
			if (sh.rep[id] || f.n[id].ty != T_I32 || !sh_acc(op, &by, &st) || st)
				continue;
			const u32 c = sh_cls(f, id), gi = f.gidx[id];
			if (c == AMC_MMIO || c == AMC_GPIPE || gi >= f.ng || hint_has(f.g[gi].gpc, HINT_SLOWMEM))
				continue;
			const opnd root = sh_root(f, f.n[id].a[0], &k);
			k = k_at(root, k);
			ld_[nld] = { root, k, (u16)id, (u8)by, (u8)c, c == AMC_STACK || c == AMC_SDA || c == AMC_GLOBAL || (f.g[gi].gfl & GF_RAN) };
			cnt[nld] = 0;
			const u32 h = (root * 31 + k) * 0x9E3779B1u >> 20;
			u32 q = hd[h];
			while (q && (ld_[q - 1].root != root || ld_[q - 1].k != k || f.n[ld_[q - 1].id].op != op))
				q = nx[q - 1];
			if (q)
				cnt[q - 1]++;
			else
			{
				nx[nld] = hd[h];
				hd[h] = (u16)(nld + 1);
			}
			ld_ix[id] = (u16)((q ? q : nld + 1));
			nld++;
		}
	//only those there are two of
	u32 n = 0;
	static u16 key[LD_MAX];
	for (u32 i = 0; i < nld; i++)
	{
		const u32 id = ld_[i].id, q = ld_ix[id] - 1u;
		ld_ix[id] = 0;
		if (!cnt[q])
			continue;
		ld_[n] = ld_[i];
		key[n] = (u16)q;
		ld_ix[id] = (u16)++n;
	}
	nld = n;
	if (!nld)
		return;
	//there on every way : the blocks' ends
	static ld_set out[NIR_MAXB];
	const u32 nw = (nld + 63) / 64;
	memset(out, 0xFF, f.nb * sizeof(out[0]));
	ld_set s;
	auto head = [&](u32 b) {
		memset(&s, b == f.rpo[0] ? 0 : 0xFF, sizeof(s));
		for (u32 i = 0; i < f.b[b].npred; i++)
			for (u32 w = 0; w < nw && f.rpoi[f.pred[f.b[b].pred_ofs + i]] != NIR_NOBLK; w++)
				s.m[w] &= out[f.pred[f.b[b].pred_ofs + i]].m[w];
	};
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			head(b);
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				ld_kill(f, f.seq[i], s);
				if (const u32 l = ld_ix[f.seq[i]])
					s.m[(l - 1) >> 6] |= 1ull << ((l - 1) & 63);
			}
			if (memcmp(s.m, out[b].m, nw * 8))
			{
				memcpy(out[b].m, s.m, nw * 8);
				chg = true;
			}
		}
	}
	//first what the tests would bring , then those that are ram
	for (u32 go = 0; go < 2; go++)
	{
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			head(b);
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			{
				const u32 id = f.seq[i], l = ld_ix[id];
				ld_kill(f, id, s);
				if (!l)
					continue;
				const ld_c& x = ld_[l - 1];
				for (u32 q = 0; q < l - 1 && !sh.rep[id]; q++)
				{
					if (!((s.m[q >> 6] >> (q & 63)) & 1) || key[q] != key[l - 1] || (go && sh.rep[ld_[q].id]))
						continue;
					ld_chk* c = x.ram || ld_[q].ram || any_ram || !x.root ? 0 : chk_of(f, ld_[q], sh.blk[ld_[q].id]);
					if (!go)
					{
						//(the ea's bic and sub , the load)
						if (c)
							c->gain += 3 * sh.w[b];
						break;
					}
					if (!x.ram && !ld_[q].ram && !any_ram && (!c || !c->on))
						continue;
					if (c && c->h == SH_NOL && !x.ram && !ld_[q].ram && !any_ram)
						c->to[b >> 6] |= 1ull << (b & 63);
					aot_cur.assumed |= x.cls == AMC_STACK ? aot_cur.p->cfg->assume & AA_STACK_PRIVATE : !x.ram && !ld_[q].ram && any_ram ? (u32)AA_PTR_RAM
					                                                                                                                     : 0u;
					//(it isn't ram after all : the end . the config may have said so of the second alone)
					if (!ld_[q].ram && (x.ram ? (f.g[f.gidx[id]].gfl & GF_SAID) != 0 : any_ram))
						f.g[f.gidx[ld_[q].id]].gfl |= GF_SAID | GF_MOVED;
					sh.rep[id] = mk_val(ld_[q].id, 0);
					sh.chg = true;
					sh_n.load++;
				}
				s.m[(l - 1) >> 6] |= 1ull << ((l - 1) & 63);
			}
		}
		for (u32 i = 0; i < nchk; i++)
			chk[i].on |= chk[i].gain > CHK_COST * sh.w[chk[i].b];
	}
}

//---- the tests ----
bool sh_room(u32 n)
{
	return nchk + n <= CHK_MAX;
}
void sh_apart(u32 b, opnd r, u32 k, u32 n, opnd by, u32 bk, u32 bn)
{
	//(four times the bytes , as a compare can say it)
	u32 far = 4 * (n + bn - 1);
	while (a32_modimm(far) < 0)
		far += 4;
	chk[nchk] = { r, k - bk + n - 1, (u16)b, SH_NOL, 0, true, by, far, {} };
	chk[nchk++].to[b >> 6] |= 1ull << (b & 63);
}
//(a block's phis , the test , the rest in a block of its own . a miss : what P_dse left to the event test's state map is made ,
//then the block is the interpreter's or the jit's)
static void tests(nfn& f)
{
	static u16 opred[NIR_MAXPRED], from[NIR_MAXB], onp[NIR_MAXB];
	static u32 oofs[NIR_MAXB];
	static u16 rest[NIR_MAXB];//what is left of a block behind its tests
	u32 any = 0;
	for (u32 i = 0; i < nchk; i++)
		any += chk[i].on;
	if (!any)
		return;
	if (f.nb + 3 * any > NIR_MAXB - 8)
	{
		nir_fail(f, "share: no room for the tests");
		return;
	}
	cfg_build(f);
	const u32 nb = f.nb;
	memcpy(opred, f.pred, f.npred * sizeof(u16));
	for (u32 b = 0; b < nb; b++)
	{
		from[b] = (u16)b;
		oofs[b] = f.b[b].pred_ofs;
		onp[b] = (u16)f.b[b].npred;
	}
	nb_begin(f);
	//those of block b in front of loop h (none : at its head)
	auto put = [&](u32 b, u32 h) {
		u32 x = NIR_NOBLK, v, i = blk_beg(f, h == SH_NOL ? b : h);
		while (f.n[f.seq[i]].op == OP_phi)
			i++;
		for (u32 c = 0; c < nchk; c++)
		{
			if (!chk[c].on || chk[c].b != b || chk[c].h != h)
				continue;
			const opnd r = h == SH_NOL ? sh_r(chk[c].root) : way_sum(f, sh_r(chk[c].root), h, b, &opred[oofs[h]]);
			//(chk_loop saw where it is)
			if (!chk[c].far && sh_k(f, r, &v))
				continue;
			const u16 t = nir_blk(f, 0);
			if (x == NIR_NOBLK)
			{
				x = nir_blk(f, 0);
				f.b[x].fl = BF_EXIT;
				from[x] = (u16)x;
			}
			f.b[t].fl = 0;
			from[t] = (u16)b;
			//0x80000000 .. the end of ram
			const u32 far = chk[c].far;
			const opnd k = sh_kop(f, chk[c].k + (far ? 0 : 0x80000000)), d = r && chk[c].by ? mk_val(nb_add(f, OP_sub, T_I32, r, chk[c].by, 0, 0, NIR_NOGI), 0) : r;
			u16 a = nb_add(f, d ? OP_add : OP_sub, T_I32, d ? d : k, d ? k : chk[c].by, 0, 0, NIR_NOGI);
			a = far ? nb_add(f, OP_slw, T_I32, mk_val(a, 0), mk_imm(2), 0, 0, NIR_NOGI) : a;
			const u16 q = nb_add(f, OP_cmp4u, T_CR4, mk_val(a, 0), sh_kop(f, far ? far : RAM_SIZE), mk_imm(0), 0, NIR_NOGI);
			const u16 l = nb_add(f, OP_crbit, T_I1, mk_val(q, 0), mk_imm(0), 0, 0, NIR_NOGI);
			nb_add(f, OP_cbr, T_NONE, mk_val(l, 0), mk_blk(far ? x : t), mk_blk(far ? t : x), 0, NIR_NOGI);
			nb_at(f, t);
			sh_n.chk++;
			sh_n.front += h != SH_NOL;
		}
		if (x != NIR_NOBLK)
		{
			const u16 t = nb_cur(f);
			if (h != SH_NOL)
				f.b[h].fl |= BF_RAM;
			nb_at(f, (u16)x);
			//(the pipe's position is held over the head : the bytes so far , a look)
			if (const u32 l = f.vmap[f.seq[i]]; l != NIR_NOSMAP)
				for (u32 j = 0; j < list_len(f, l); j += vm_words(vm_kind(f.pool[l + 1 + j])))
					if (const u64 e = f.pool[l + 1 + j]; vm_slot(e) == S_GP)
						nb_add(f, OP_gp_close, T_NONE, h == SH_NOL ? (opnd)e & ~OV_WEAK : way_in(f, (opnd)e & ~OV_WEAK, h, b, &opred[oofs[h]]), vm_kind(e) == VMK_ADD ? (opnd)f.pool[l + 2 + j] : mk_imm(0), 0, 0, NIR_NOGI);
			nb_add(f, OP_exit, T_NONE, mk_imm(EK_PRECOND), 0, 0, f.aux[f.seq[i]], NIR_NOGI);
			nb_at(f, t);
		}
	};
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		u32 i = blk_beg(f, b);
		for (; f.n[f.seq[i]].op == OP_phi; i++)
			nb_keep(f, f.seq[i]);
		put(b, SH_NOL);
		rest[b] = nb_cur(f);
		f.b[b].fl |= rest[b] != b ? (bfl_t)BF_TEST : (bfl_t)0;
		for (; i < blk_lim(f, b) - 1; i++)
			nb_keep(f, f.seq[i]);
		if (f.b[b].succ[1] == NIR_NOBLK && f.b[b].succ[0] != NIR_NOBLK && sh.pre[f.b[b].succ[0]] == b)
			put(b, f.b[b].succ[0]);
		nb_keep(f, f.seq[i]);
	}
	nb_end(f);
	cfg_build(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_phi; i++)
		{
			static opnd v[NIR_MAXPRED];
			irn& n = f.n[f.seq[i]];
			const u32 l = pool_idx(n.a[0]);
			for (u32 j = 0; j < f.b[b].npred; j++)
				for (u32 q = 0; q < onp[b]; q++)
					if (opred[oofs[b] + q] == from[f.pred[f.b[b].pred_ofs + j]])
						v[j] = list_at(f, l, q);
			n.a[0] = mk_pool(nir_list(f, v, onp[b]));
		}
	//from a test at a head to its loads : who comes in between hasn't made it
	static u16 st[NIR_MAXB];
	static u8 in[NIR_MAXB];
	for (u32 i = 0; i < nchk && !f.oflow; i++)
	{
		const ld_chk& c = chk[i];
		if (!c.on || c.h != SH_NOL || rest[c.b] == c.b)
			continue;
		memset(in, 0, f.nb);
		u32 n = 0;
		in[c.b] = in[rest[c.b]] = 1;
		f.b[rest[c.b]].fl |= BF_NOENT;
		for (u32 b = 0; b < nb; b++)
			if ((c.to[b >> 6] >> (b & 63) & 1) && !in[rest[b]])
			{
				in[rest[b]] = 1;
				st[n++] = rest[b];
			}
		while (n)
		{
			const u32 b = st[--n];
			f.b[b].fl |= BF_NOENT;
			for (u32 k = 0; k < f.b[b].npred; k++)
				if (const u32 p = f.pred[f.b[b].pred_ofs + k]; !in[p])
				{
					in[p] = 1;
					st[n++] = (u16)p;
				}
		}
	}
}

//---- loops ----
static bool same(const nfn& f, opnd o, u32 h, u32 depth)
{
	if (sh_out(f, o, h))
		return true;
	o = sh_r(o);
	if (okind(o) != K_VAL || val_res(o) || depth > 5 || !v_own(f.n[val_id(o)]))
		return false;
	bool ok = true;
	for (u32 k = 0; k < kOps[f.n[val_id(o)].op].na && ok; k++)
		ok = same(f, f.n[val_id(o)].a[k], h, depth + 1);
	return ok;
}
static opnd copy_out(nfn& f, opnd o, u32 h)
{
	u32 v;
	o = sh_r(o);
	if (sh_k(f, o, &v))
		return sh_kop(f, v);
	if (sh_out(f, o, h))
		return o;
	const irn n = f.n[val_id(o)];
	const u32 aux = f.aux[val_id(o)];
	opnd a[3] = { 0, 0, 0 };
	for (u32 k = 0; k < kOps[n.op].na; k++)
		a[k] = copy_out(f, n.a[k], h);
	const u32 id = sh_node(f, n.op, n.ty, a[0], a[1], aux, sh_term(f, sh.pre[h]));
	f.n[id].a[2] = a[2];
	return mk_val(id, 0);
}
#define LP_MAX 8//values a loop gets , w/ calls in it LP_CALL
#define LP_CALL 4
static void loop_values(nfn& f)
{
	static u8 got[NIR_MAXB];
	memset(got, 0, f.nb);
	const u32 nn = f.nn;
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && sh.lh[b] != SH_NOL && !f.oflow; i++)
		{
			const u32 id = f.seq[i];
			if (id >= nn || sh.rep[id] || !v_own(f.n[id]) || v_cost(f, mk_val(id, 0)) <= RM_CHEAP)
				continue;
			//(the outermost loop it is the same in)
			u32 to = SH_NOL;
			for (u32 h = sh.lh[b]; h != SH_NOL && same(f, mk_val(id, 0), h, 0); h = sh.up[h])
				if (sh.pre[h] != SH_NOL && sh.w[sh.pre[h]] < sh.w[b] && got[h] < (sh.call[h] ? LP_CALL : LP_MAX))
					to = h;
			if (to != SH_NOL)
			{
				got[to]++;
				sh.rep[id] = copy_out(f, mk_val(id, 0), to);
				sh.chg = true;
				sh_n.out++;
				continue;
			}
			//i * m
			const u32 h = sh.lh[b];
			u32 m, k, s;
			const u32 c = sh_k(f, f.n[id].a[1], &m) ? 1 : 0;
			if (f.n[id].op != OP_mul || (!c && !sh_k(f, f.n[id].a[0], &m)) || got[h] >= (sh.call[h] ? LP_CALL : LP_MAX))
				continue;
			const opnd x = sh_root(f, f.n[id].a[c ^ 1], &k);
			if (!sh_ind(f, x, h, &s) || f.n[val_id(x)].op != OP_phi || 2 * sh.w[b] <= sh.w[sh.back[h]])
				continue;
			got[h]++;
			const u32 at = sh_term(f, sh.pre[h]), in = sh_body(f, h);
			u32 v, p;
			const opnd i0 = sh_first(f, x, h);
			const opnd p0 = sh_k(f, i0, &v) ? sh_kop(f, v * m) : mk_val(sh_node(f, OP_mul, T_I32, i0, sh_kop(f, m), 0, at), 0);
			const opnd q = sh_phi(f, T_I32, p0, h, &p);
			sh_phi_back(f, p, h, sh_sum(f, q, s * m, sh_term(f, sh.back[h])));
			sh_node(f, OP_rmk, T_I32, q, mk_val(sh_node(f, OP_mul, T_I32, x, sh_kop(f, m), 0, in), 0), 0, in);
			if (f.oflow)
				return;
			if (k * m != 0)
			{
				f.n[id].op = OP_add;
				f.n[id].a[0] = q;
				f.n[id].a[1] = sh_kop(f, k * m);
			}
			else
				sh.rep[id] = q;
			sh_n.step++;
		}
}

static void share_run(nfn& f, const jit_profile& p)
{
	if (!aot_cur.p || f.oflow)
		return;
	const bool v = !(aot_cur.nopass & ANP_SHARE), two = !(aot_cur.nopass & ANP_PAIRS) && jit_fp_fast;
	nchk = 0;
	//(a load that is another's makes the sums off it the same , those the next loads)
	for (u32 n = 0; n < 4 && v && !f.oflow; n++)
	{
		sh_look(f);
		values(f);
		loads(f);
		if (!sh.chg)
			break;
		sh_apply(f);
	}
	if (v && !f.oflow)
	{
		sh_look(f);
		loop_values(f);
		values(f);
		sh_apply(f);
	}
	if (two && !f.oflow)
	{
		sh_look(f);
		pr_values(f);
		sh_apply(f);
	}
	if (!f.oflow)
		tests(f);
	if (!(aot_cur.nopass & (ANP_HPTRS | ANP_HPTR)) && jit_fp_fast && !f.oflow && !f.fail)
	{
		sh_look(f);
		hp_values(f);
		sh_apply(f);
		if (~aot_cur.nopass & (ANP_AHEAD | ANP_STRIDES) && !f.oflow)
		{
			sh_look(f);
			ah_values(f);
			sh_apply(f);
		}
	}
	if (!f.oflow && !f.fail)
		P_dce.run(f, p);
}
const jit_pass P_share = { "share", share_run, P_MIR | P_SSA, 0, P_USES | P_CFG };

//---- rows ----
u32 rmk_bad;
void ev_rmk(u64* r, const u64* a, u32 aux)
{
	rmk_bad += a[0] != a[1];
}

static bool sel_rmk(sctx& S, u32 id, const irn& n)
{
	return true;
}
void a32_sel_share_reg(sel_reg_fn* reg)
{
	reg(OP_rmk, sel_rmk);
	a32_sel_hp_reg(reg);
}
