//A32 memory pass (H , after select , before ra) . owner : sel module (gp) . per block , three rewrites of the rows of
//ops_a32_mem.def :
//  al4 : an alignment check of an ea a multiple of 4 away from one checked before it (the same base value) goes
//  gather pipe runs (gc_cfg.gx_relaxed , threaded only : the bursts move to the run's end) : gst* writes off one base
//    value , or gpw* ones , w/ ram accesses and pure rows in between -> one gptst , one gpopen , a store each (gpp*) , one
//    gpclose . up to GP_RUN_MAX bytes (gp_buf has room for them after 31) . anything that can see the pipe , time or leave
//    the block ends the run before it (every call , interp , mmio , traps) ; an alignment check that fails inside leaves
//    after the bytes so far are counted (al4g) ; a ram access that faults (the first time : its pc is hinted then) gets the
//    pipe's exact state (rt.h gp_mid_in)
//  host pointers (--fp fast) : loads / stores off one base value -> one hptr and an insn each . the pointer is the lowest
//    ea's , the others lie above it : a group that runs over the top of a segment ends in the guard below the window (the
//    slow path wraps it , rt_fault.cpp hp_ea) , never in the context above ram . constant ram eas (globals) share one too ,
//    a multiple of 1 kb : two insns at most , the accesses on both sides of it
//  copies (--fp fast) : a single loaded only for its bits (the pipe takes words , vstr can't) is loaded into a gpr
//then the pure rows nobody uses any more (the sums of the eas) go
#include "a32_sel.h"
#include "a32_enc.h"
#include "rt.h"
#include "jit_hint.h"
#include "gc/gc_config.h"
#if NGC_AOT
#include "gc/aot/aot.h"
#endif
#include "gc/mem/gmem.h"

#define HP_MAX 32//groups / checks followed at once in a block
#define HP_HREACH 257//ldrh / strh [p , #2 - d]
#define HP_SREACH 1016//vldr / vstr
#define HP_REACH 4095

a32_mem_stats a32_mst;
u8 a32_mem_hp = 2;
bool a32_mem_near;

struct hgroup
{
	opnd root;
	u32 k0;//the first member's k
	s32 lo, hi, hlo, hhi, slo, shi;//distances from it : all , halfwords , s registers
	u16 first, n;
	s32 gain;
	bool fp;//a word that goes by [fp , -ip] if it has no pointer , the others have one in ip
	opnd hp;
	s32 base;//the pointer's distance (lo , or the root's)
	bool open, sum;//sum : the first ea is a sum only it uses
	bool cst;//constant eas : k0 the pointer's pa
};
struct mstate
{
	u16 uses[NIR_MAXN][2];
	u16 grp[NIR_MAXN];//group + 1 of an access
	s32 kd[NIR_MAXN];//its distance from the group's first ea
	u8 act[NIR_MAXN];
	hgroup g[NIR_MAXN / 8];
	u32 ng;
};
static_assert(sizeof(mstate) <= NIR_SCRATCH, "state fits the scratch");
enum : u8
{
	AC_DROP = 1,
	AC_OPEN = 2,//gptst / gpopen before it
	AC_CLOSE = 4//gpclose after it
};

//ea = root + k
static opnd root_of(const nfn& f, opnd o, u32* k)
{
	*k = 0;
	o = o_bare(o);
	while (okind(o) == K_VAL && !val_res(o))
	{
		u32 id = val_id(o);
		const irn& n = f.n[id];
		if (n.op == OP_h_copy)
		{
			o = o_bare(n.a[0]);
			continue;
		}
		if ((n.op != OP_a32_add && n.op != OP_a32_sub) || f.aux[id])
			break;
		u32 v;
		opnd b = n.a[1];
		if (okind(b) == K_IMM)
			v = (u32)imm_val(b);
		else if (okind(b) == K_POOL)
			v = (u32)f.pool[pool_idx(b)];
		else if (okind(b) == K_VAL && f.n[val_id(b)].op == OP_h_const && !f.n[val_id(b)].a[0])
			v = f.aux[val_id(b)];
		else
			break;
		*k += n.op == OP_a32_add ? v : 0 - v;
		o = o_bare(n.a[0]);
	}
	return o;
}

//a ram access row through the window (not the ones at a constant address)
static bool is_fpm(u32 op)
{
	return op == OP_a32_fmld || op == OP_a32_fmst || op == OP_a32_fmld2 || op == OP_a32_fmst2;
}
static bool is_fm(const irn& x)
{
	return (x.op >= OP_a32_fld8 && x.op <= OP_a32_fst32) || (is_fpm(x.op) && okind(x.a[0]) == K_VAL);
}
//its bytes (8 : at the second word's ea)
static u32 fm_n(u32 op)
{
	static const u8 n[7] = { 1, 2, 2, 4, 1, 2, 4 };
	if (is_fpm(op))
		return op == OP_a32_fmld || op == OP_a32_fmst ? 4 : 8;
	return n[op - OP_a32_fld8];
}
//a pipe write row : its bytes (0 : not one)
static u32 gp_n(u32 op)
{
	switch (op)
	{
	case OP_a32_gst8:
	case OP_a32_gpw8:
		return 1;
	case OP_a32_gst16:
	case OP_a32_gpw16:
		return 2;
	case OP_a32_gst32:
	case OP_a32_gpw32:
		return 4;
	}
	return 0;
}
static bool is_gst(u32 op)
{
	return op == OP_a32_gst8 || op == OP_a32_gst16 || op == OP_a32_gst32;
}
//a row that may see the pipe , the time , or leave
static bool barrier(u32 op)
{
	return (hopi(op).hf & HF_CALL) || (kOps[op].fl & (OF_CALL | OF_TIME | OF_TERM | OF_EXIT | OF_SYNC | OF_TRAP)) || op == OP_h_gblk;
}
//the rows of a position held (ops_a32_pipe.def)
static bool gp_pos(u32 op)
{
#if NGC_AOT
	return op >= OP_a32_gpos && op <= OP_a32_gpend;
#else
	return false;
#endif
}
static bool sreg(const nfn& f, opnd o)
{
	return okind(o) == K_VAL && res_ty(f.n[val_id(o)], val_res(o)) == T_F32;
}

static void al4_run(nfn& f, mstate& S, u32 b)
{
	struct
	{
		opnd root;
		u32 k;
	} c[HP_MAX];
	u32 nc = 0;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
	{
		u32 id = f.seq[i], k;
#if NGC_AOT
		//(a way in goes past what the guest blocks before it have looked at)
		if ((f.props & P_FN) && (f.n[id].op == OP_h_gblk || f.n[id].op == OP_h_gchg))
			nc = 0;
#endif
		if (f.n[id].op != OP_a32_al4)
			continue;
		opnd r = root_of(f, f.n[id].a[0], &k);
		bool dup = false;
		for (u32 j = 0; j < nc && j < HP_MAX; j++)
			dup |= c[j].root == r && !((c[j].k - k) & 3);
		if (dup)
		{
			S.act[id] = AC_DROP;
			a32_mst.al4++;
			continue;
		}
		c[nc % HP_MAX].root = r;
		c[nc % HP_MAX].k = k;
		nc++;
	}
}

//the run seq[i0 .. i1] (its first and last pipe write) , total bytes
static void gp_rewrite(nfn& f, mstate& S, u32 i0, u32 i1, bool gst)
{
	u32 o = 0, k0 = 0, k;
	if (gst)
		root_of(f, f.n[f.seq[i0]].a[0], &k0);
	S.act[f.seq[i0]] |= AC_OPEN;
	S.act[f.seq[i1]] |= AC_CLOSE;
	for (u32 i = i0; i <= i1; i++)
	{
		u32 id = f.seq[i], n;
		if (S.act[id] & AC_DROP)
			continue;
		irn& x = f.n[id];
		if ((n = gp_n(x.op)) != 0)
		{
			//(the access rows write w/ the value in a[1] ; a[0] : gpopen's , at the rebuild)
			k = 0;
			if (gst)
				root_of(f, x.a[0], &k);
			else
				x.a[1] = x.a[0];
			x.op = n == 1 ? OP_a32_gpp8 : n == 2            ? OP_a32_gpp16
			                              : sreg(f, x.a[1]) ? OP_a32_gppf32
			                                                : OP_a32_gpp32;
			//the tested ea stays an operand of gptst only
			S.kd[id] = gst && i == i0 ? (s32)x.a[0] : 0;
			x.a[0] = 0;
			f.aux[id] = nir_pool(f, hma_mk(0, (s32)(k - k0), o, !gst));
			o += n;
			a32_mst.gpw++;
		}
		else if (is_fm(x))
			f.aux[id] |= o << FMA_GO_SHIFT;
		else if (x.op == OP_a32_al4)
		{
			x.op = OP_a32_al4g;
			f.aux[id] = nir_pool(f, hma_mk(f.aux[id], 0, o, false));
		}
	}
	a32_mst.runs++;
}

static void gp_run(nfn& f, mstate& S, u32 b)
{
	u32 n = 0, i0 = 0, i1 = 0, k0 = 0, bytes = 0;
	bool gst = false;
	opnd root = 0;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
	{
		u32 id = f.seq[i], k = 0;
		const irn& x = f.n[id];
		if (S.act[id] & AC_DROP)
			continue;
		u32 g = gp_n(x.op);
#if NGC_AOT
		//(ahead of time a run whose ea isn't the pipe has nobody who does its writes one by one : each by itself , gst*'s tail calls)
		if ((f.props & P_FN) && is_gst(x.op))
		{
			if (n)
				gp_rewrite(f, S, i0, i1, gst);
			n = 0;
			continue;
		}
#endif
		if (!g)
		{
			if (n && (barrier(x.op) || gp_pos(x.op)))
			{
				gp_rewrite(f, S, i0, i1, gst);
				n = 0;
			}
			continue;
		}
		opnd r = is_gst(x.op) ? root_of(f, x.a[0], &k) : 0;
		if (n && (gst != is_gst(x.op) || r != root || k - k0 >= 0x1000 || bytes + g > GP_RUN_MAX))
		{
			gp_rewrite(f, S, i0, i1, gst);
			n = 0;
		}
		if (!n)
		{
			i0 = i;
			k0 = k;
			root = r;
			gst = is_gst(x.op);
			bytes = 0;
		}
		i1 = i;
		bytes += g;
		n++;
	}
	if (n)
		gp_rewrite(f, S, i0, i1, gst);
}

//joins access id (ea root + k) to group g when the reach allows it
static bool hp_join(const nfn& f, mstate& S, u32 gi, u32 id, u32 k)
{
	hgroup& g = S.g[gi];
	const irn& x = f.n[id];
	u32 n = fm_n(x.op);
	s32 d = (s32)(k - g.k0);
	if (d < -HP_REACH || d > HP_REACH)
		return false;
	bool s = is_fpm(x.op) || (n == 4 && (x.op == OP_a32_fld32 ? x.ty == T_F32 : sreg(f, x.a[1])));
	if (s && hint_has(f.gidx[id] < f.ng ? f.g[f.gidx[id]].gpc : 0, HINT_UNAL))
		return false;
	hgroup t = g;
	if (d < t.lo)
		t.lo = d;
	if (d > t.hi)
		t.hi = d;
	if (n == 2)
	{
		if (d < t.hlo)
			t.hlo = d;
		if (d > t.hhi)
			t.hhi = d;
	}
	//vldr takes multiples of 4 : the group's first ea decides
	if (s)
	{
		if (d < t.slo)
			t.slo = d;
		if (d > t.shi)
			t.shi = d;
		if (d & 3)
			return false;
	}
	if (t.hi - t.lo > HP_REACH || (t.hhi >= t.hlo && t.hhi - t.lo > HP_HREACH))
		return false;
	if (t.shi >= t.slo && (t.shi - t.lo > HP_SREACH || (t.lo & 3)))
		return false;
	g = t;
	g.n++;
	//an insn less for a word (bic) , two for the rest , and the ea's sum when this was its only use
	g.gain += n == 4 && !s ? 1 : 2;
	g.fp |= n == 4 && !s;
	opnd e = x.a[0];
	if (k && okind(e) == K_VAL && S.uses[val_id(e)][0] == 1)
	{
		g.gain++;
		g.sum |= id == g.first;
	}
	S.grp[id] = (u16)(gi + 1);
	S.kd[id] = d;
	return true;
}

//an access at a constant ea in ram (not 0xC , that may be another view) : its pa (8 bytes : the second word's)
static bool k_pa(const nfn& f, const irn& x, u32* pa)
{
	u32 n = fm_n(x.op), k;
	if (okind(x.a[0]) == K_IMM)
	{
		*pa = (u32)imm_val(x.a[0]) + (n == 8 ? 4 : 0);
		return true;
	}
	opnd r = root_of(f, x.a[0], &k);
	if (okind(r) != K_VAL || f.n[val_id(r)].op != OP_h_const || f.n[val_id(r)].a[0])
		return false;
	k += f.aux[val_id(r)];
	*pa = k & 0x1FFFFFFF;
	return ((k >> 29) & 3) == 0 && mem_ram_pa(n == 8 ? k - 4 : k, n) != 0xFFFFFFFF;
}
//insns to get to pa from r11 but for its low 10 bits
static s32 k_cost(u32 pa)
{
	return ((pa & 0x3FC00) != 0) + ((pa & 0x1FC0000) != 0);
}
static bool kp_join(const nfn& f, mstate& S, u32 gi, u32 id, u32 pa)
{
	hgroup& g = S.g[gi];
	const irn& x = f.n[id];
	u32 n = fm_n(x.op);
	s32 d = (s32)(pa - g.k0);
	bool s = is_fpm(x.op) || (n == 4 && (x.op == OP_a32_fld32 ? x.ty == T_F32 : sreg(f, x.a[1])));
	s32 r = s ? HP_SREACH : n == 2 ? HP_HREACH - 8
	                               : HP_REACH - 8;
	if (d < -r || d > r || (s && (d & 3)))
		return false;
	opnd e = x.a[0];
	if (okind(e) == K_IMM)
		g.gain += k_cost(pa);
	else
		g.gain += (n == 4 && !s ? 1 : 2) + (S.uses[val_id(e)][0] == 1 ? 2 : 0);
	g.n++;
	S.grp[id] = (u16)(gi + 1);
	S.kd[id] = d;
	return true;
}

static void hp_run(nfn& f, mstate& S, u32 b)
{
	const u32 gb = S.ng;
	u32 g0 = gb;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
	{
		u32 id = f.seq[i], k;
		const irn& x = f.n[id];
		if (S.act[id] & AC_DROP)
			continue;
		//(an event's tail leaves for good , nothing is called at a block head)
		if (barrier(x.op) && x.op != OP_h_gblk && x.op != OP_h_gchg)
		{
			//(a pointer over a call wants a callee saved register) new groups after it
			for (u32 j = g0; j < S.ng; j++)
				S.g[j].open = false;
			g0 = S.ng;
			continue;
		}
		if (!is_fm(x) && !(is_fpm(x.op) && okind(x.a[0]) == K_IMM))
			continue;
		if (k_pa(f, x, &k))
		{
			bool in = false;
			for (u32 j = S.ng; j-- > g0 && !in;)
				in = S.g[j].cst && kp_join(f, S, j, id, k);
			if (in || S.ng >= sizeof(S.g) / sizeof(S.g[0]))
				continue;
			hgroup& g = S.g[S.ng];
			memset(&g, 0, sizeof(g));
			g.cst = true;
			g.k0 = (k + 0x200) & ~0x3FFu;
			g.gain = k_cost(g.k0) ? -k_cost(g.k0) : -1;
			g.first = (u16)id;
			if (kp_join(f, S, S.ng, id, k))
				S.ng++;
			continue;
		}
		if (okind(x.a[0]) != K_VAL)
			continue;
		opnd r = root_of(f, x.a[0], &k);
		if (okind(r) != K_VAL)
			continue;
		bool done = false;
		for (u32 j = S.ng; j-- > g0 && !done;)
			if (S.g[j].open && S.g[j].root == r)
			{
				done = hp_join(f, S, j, id, k);
				if (!done)
					S.g[j].open = false;
			}
		if (done || S.ng >= sizeof(S.g) / sizeof(S.g[0]))
			continue;
		hgroup& g = S.g[S.ng];
		memset(&g, 0, sizeof(g));
		g.root = r;
		g.k0 = k;
		g.hlo = g.slo = 0x7FFFFFF;
		g.hhi = g.shi = -0x7FFFFFF;
		g.first = (u16)id;
		g.open = true;
#if NGC_AOT
		//(a pointer that is there already , gc/aot/aot_hp.cpp : the distances are from it)
		if (f.n[val_id(r)].op == OP_a32_hpea)
		{
			g.k0 = 0;
			g.hp = f.n[val_id(r)].a[0];
			g.gain = 1;
		}
#endif
		if (hp_join(f, S, S.ng, id, k))
			S.ng++;
	}
	for (u32 j = gb; j < S.ng; j++)
	{
		hgroup& g = S.g[j];
		if (g.hp || !g.n || g.cst)
			continue;
		//the root itself when it lies below all of them and they stay in reach (no sum)
		s32 k = (s32)(g.k0 + (u32)g.lo);
		g.base = g.lo;
		if (k > 0 && k + g.hi - g.lo <= HP_REACH && (g.hhi < g.hlo || k + g.hhi - g.lo <= HP_HREACH) && (g.shi < g.slo || (k + g.shi - g.lo <= HP_SREACH && !(k & 3))))
			g.base = g.lo - k;
		//hptr : two insns , + the lowest ea's sum
		g.gain -= 2 + (g.base != g.lo ? 0 : g.lo ? k != 0
		                                         : g.sum);
		//(as many insns : the others have one in ip anyway . for a single word [fp , -ip] keeps a register free)
		g.gain += a32_mem_near && !g.gain && (g.n > 1 || !g.fp);
	}
}

static opnd nn(nfn& f, u16 op, u32 ty, opnd a0, opnd a1, u32 aux, u32 at)
{
	return vo(nb_add(f, op, (u8)ty, a0, a1, 0, aux, f.gidx[at]));
}
//root + k in a register
static opnd sum(nfn& f, opnd root, u32 k, u32 at)
{
	if (!k)
		return root;
	if (a32_imm_ok(OP_a32_add, k))
		return nn(f, OP_a32_add, T_I32, root, imm_fits((s32)k) ? mk_imm((s32)k) : mk_pool(nir_pool(f, k)), 0, at);
	return nn(f, OP_a32_add, T_I32, root, nn(f, OP_h_const, T_I32, 0, 0, k, at), 0, at);
}

#if NGC_AOT
//the values node id has in lists (ssa : a phi's , a value map's)
template<typename T>
static void list_uses(nfn& f, u32 id, T fn)
{
	if (f.props & P_SSA)
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL)
				fn(o);
		});
}
#endif
static void uses_of(nfn& f, mstate& S)
{
	memset(S.uses, 0, f.nn * sizeof(S.uses[0]));
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (okind(n.a[k]) == K_VAL)
				S.uses[val_id(n.a[k])][val_res(n.a[k])]++;
#if NGC_AOT
		list_uses(f, f.seq[i], [&](opnd o) { S.uses[val_id(o)][val_res(o)]++; });
#endif
	}
}

//a loaded single that goes into a pair : a pair of it (the word through a core register , vdup) . an s register written
//alone holds the pair's read up (a72)
static bool dup_use(u32 op, u32 k, bool* pk)
{
	switch (op)
	{
	case OP_a32_fppk:
	case OP_a32_fp2x:
	case OP_a32_fp3x:
		*pk = true;
		return true;
	case OP_a32_fs3:
	case OP_a32_fssel:
		return k < 2;
	case OP_a32_fs2:
	case OP_a32_fs1:
	case OP_a32_fsrc:
	case OP_a32_fcc:
	case OP_a32_fsctiw:
	case OP_a32_fsbits:
	case OP_a32_fsstq:
	case OP_a32_ffcvs:
		return true;
	}
	return false;
}
static void dup_run(nfn& f, mstate& S)
{
	memset(S.act, 0, f.nn * sizeof(S.act[0]));
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (okind(n.a[k]) == K_VAL)
			{
				bool pk = false;
				bool ok = dup_use(n.op, k, &pk) && res_ty(f.n[val_id(n.a[k])], 0) == T_F32;
				S.act[val_id(n.a[k])] |= !ok ? 1 : pk ? 2
				                                      : 0;
			}
#if NGC_AOT
		list_uses(f, f.seq[i], [&](opnd o) { S.act[val_id(o)] |= 1; });
#endif
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		if ((n.op == OP_a32_fmld || n.op == OP_a32_hld32) && n.ty == T_F32 && S.act[f.seq[i]] == 2)
			n.ty = T_V2F32;
	}
}

//a loaded single that only goes to memory , its bits through a gpr somewhere (fsbits , gppf32) : ldr , str
static void copy_run(nfn& f, mstate& S)
{
	enum
	{
		CP_NO = 1,
		CP_BITS = 2
	};
	memset(S.act, 0, f.nn * sizeof(S.act[0]));
	bool any = false;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (okind(n.a[k]) == K_VAL)
			{
				const bool bits = n.op == OP_a32_fsbits || (n.op == OP_a32_gppf32 && k == 1);
				const bool st = (n.op == OP_a32_hst32 || n.op == OP_a32_fst32) && k == 1;
				S.act[val_id(n.a[k])] |= bits ? CP_BITS : st ? 0
				                                             : CP_NO;
				any |= bits;
			}
#if NGC_AOT
		list_uses(f, f.seq[i], [&](opnd o) { S.act[val_id(o)] |= CP_NO; });
#endif
	}
	if (!any)
		return;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		irn& n = f.n[id];
		//(a constant ea's fmld has no gpr row)
		const bool ld = n.op == OP_a32_hld32 || n.op == OP_a32_fld32 || (n.op == OP_a32_fmld && okind(n.a[0]) == K_VAL);
		if (!ld || n.ty != T_F32 || S.act[id] != CP_BITS)
		{
			S.act[id] = 0;
			continue;
		}
		if (n.op == OP_a32_fmld)
		{
			n.op = OP_a32_fld32;
			f.aux[id] &= ~((1u << FMA_GO_SHIFT) - 1);
		}
		n.ty = T_I32;
		a32_mst.copies++;
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		if (n.op == OP_a32_gppf32 && S.act[val_id(n.a[1])] == CP_BITS)
			n.op = OP_a32_gpp32;
		//the word itself , the fsbits goes w/ the unused rows
		const auto word = [&](opnd& o) {
			if (okind(o) != K_VAL)
				return;
			const irn& d = f.n[val_id(o)];
			if (d.op == OP_a32_fsbits && okind(d.a[0]) == K_VAL && S.act[val_id(d.a[0])] == CP_BITS)
				o = vo(val_id(d.a[0])) | (o & OV_WEAK);
		};
		for (u32 k = 0; k < kOps[n.op].na; k++)
			word(n.a[k]);
#if NGC_AOT
		//(one a map or a phi has stays else , and there is no f32 any more)
		if (f.props & P_SSA)
			nir_lists(f, f.seq[i], word);
#endif
	}
}

static bool gp_on()
{
	static s32 off = -1;
	if (off < 0)
	{
		const char* e = getenv("NGC_JIT_NOGPB");
		off = e && *e && *e != '0';
	}
	return !off && gc_cfg.gx_relaxed && !gc_cfg.gx_inline;
}

static void mem_run(nfn& f, const jit_profile& p)
{
	static_assert(GP_BURST - 1 + GP_RUN_MAX <= GP_BUF_SIZE, "a run fits gp_buf");
	bool gp = false, fm = false, al = false;
	for (u32 i = 0; i < f.nseq; i++)
	{
		u32 op = f.n[f.seq[i]].op;
		gp |= gp_n(op) != 0;
		fm |= is_fm(f.n[f.seq[i]]) || is_fpm(op);
		al |= op == OP_a32_al4;
	}
	gp &= gp_on();
	fm &= a32_mem_hp == 2 ? jit_fp_fast : a32_mem_hp != 0;
	if (!gp && !fm && !al)
		return;
	mstate& S = *(mstate*)nir_scratch(f);
	memset(S.grp, 0, f.nn * sizeof(S.grp[0]));
	memset(S.act, 0, f.nn * sizeof(S.act[0]));
	S.ng = 0;
	uses_of(f, S);
	for (u32 b = 0; b < f.nb; b++)
	{
		if (al)
			al4_run(f, S, b);
		if (gp)
			gp_run(f, S, b);
	}
	//the dropped checks' and the writes' eas are free now
	if (fm)
	{
		memset(S.uses, 0, f.nn * sizeof(S.uses[0]));
		for (u32 i = 0; i < f.nseq; i++)
		{
			u32 id = f.seq[i];
			const irn& n = f.n[id];
			for (u32 k = 0; k < kOps[n.op].na && !(S.act[id] & AC_DROP); k++)
				if (okind(n.a[k]) == K_VAL)
					S.uses[val_id(n.a[k])][val_res(n.a[k])]++;
#if NGC_AOT
			if (!(S.act[id] & AC_DROP))
				list_uses(f, id, [&](opnd o) { S.uses[val_id(o)][val_res(o)]++; });
#endif
		}
		for (u32 b = 0; b < f.nb; b++)
			hp_run(f, S, b);
	}
	if (f.oflow)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		opnd gpp = 0;
		u32 total = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && !f.oflow; i++)
		{
			u32 id = f.seq[i];
			if (S.act[id] & AC_DROP)
				continue;
			irn& x = f.n[id];
			if (S.act[id] & AC_OPEN)
			{
				if (S.kd[id])
					nb_add(f, OP_a32_gptst, T_NONE, (opnd)S.kd[id], 0, 0, 0, f.gidx[id]);
				gpp = nn(f, OP_a32_gpopen, T_I32, 0, 0, 0, id);
			}
			hgroup* g = S.grp[id] ? &S.g[S.grp[id] - 1] : 0;
			if (g && g->gain > 0)
			{
				if (!g->hp)
				{
					g->hp = nn(f, OP_a32_hptr, T_I32, g->cst ? mk_imm((s32)g->k0) : !g->base ? f.n[g->first].a[0]
					                                                                         : sum(f, g->root, g->k0 + (u32)g->base, id),
					           0, 0, id);
					a32_mst.hptr++;
				}
				u32 a = f.aux[id], ln = 0;
				if (is_fpm(x.op))
				{
					ln = x.op == OP_a32_fmst ? (a >> 9) & 1 : 0;
					a &= x.op == OP_a32_fmld2 ? ~0u : ~((1u << FMA_GO_SHIFT) - 1);
					x.op = x.op == OP_a32_fmld ? OP_a32_hld32 : x.op == OP_a32_fmst    ? OP_a32_hst32
					                                            : x.op == OP_a32_fmld2 ? OP_a32_hld64
					                                                                   : OP_a32_hst64;
				}
				else
					x.op = (u16)(OP_a32_hld8 + (x.op - OP_a32_fld8));
				x.a[0] = g->hp;
				f.aux[id] = nir_pool(f, hma_mk(a & ((1u << FMA_GO_SHIFT) - 1), S.kd[id] - g->base, a >> FMA_GO_SHIFT, false) | (u64)ln << 57);
				a32_mst.hacc++;
			}
			if (x.op == OP_a32_gpp8 || x.op == OP_a32_gpp16 || x.op == OP_a32_gpp32 || x.op == OP_a32_gppf32)
			{
				x.a[0] = gpp;
				total = hma_go(f.pool[f.aux[id]]) + (x.op == OP_a32_gpp8 ? 1 : x.op == OP_a32_gpp16 ? 2
				                                                                                    : 4);
			}
			nb_keep(f, (u16)id);
			if (S.act[id] & AC_CLOSE)
				nb_add(f, OP_a32_gpclose, T_NONE, 0, 0, 0, total, f.gidx[id]);
		}
	}
	nb_end(f);
	if (f.oflow)
		return;
#if NGC_AOT
	//(the a9 has no such wait)
	if (!aot_cur.p)
#endif
		dup_run(f, S);
	copy_run(f, S);
	//pure rows w/o a use , backward (a sum's operand after it)
	uses_of(f, S);
	bool any = false;
	memset(S.act, 0, f.nn * sizeof(S.act[0]));
	for (u32 i = f.nseq; i-- > 0;)
	{
		u32 id = f.seq[i];
		const irn& n = f.n[id];
		const op_info& o = kOps[n.op];
		if (!(o.fl & OF_PURE) || (hopi(n.op).hf & HF_WF) || S.uses[id][0] || S.uses[id][1])
			continue;
		S.act[id] = AC_DROP;
		any = true;
		for (u32 k = 0; k < o.na; k++)
			if (okind(n.a[k]) == K_VAL)
				S.uses[val_id(n.a[k])][val_res(n.a[k])]--;
	}
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (!(S.act[f.seq[i]] & AC_DROP))
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}
const jit_pass P_a32_mem = { "a32_mem", mem_run, P_HIR, 0, P_USES | P_CFG };
