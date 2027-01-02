//P_alloc : registers over a whole function (H , ssa , value maps -> P_RA | P_GRA) . one walk in reverse post order , what is
//spilled and which register are decided together :
//  distances   how far the next use of a value is , over blocks (the ways out of a loop are far away) ; a value map's use counts
//              apart , it only wants the value to be somewhere
//  block heads what is in registers where ways meet : a loop's head takes what is used in it first , what only passes through
//              goes when the loop has no room , the rest as on the way that runs most . the ways are made equal at the end ,
//              moves on the edges
//  no room     what is used last goes . a constant is made again , what the context has is loaded from there (no store) , a
//              load whose slot nobody writes while it lives is made at its uses . else one store , where it runs least between the
//              definition and the reloads
//a value's name after a move is the node that moved it (NF_RA , aux the value) , a phi keeps its node at the block's head w/o its
//list : it says where the value is (h_phi , a register ; w/o one aux AL_MEM | its spill slot) , one w/ NF_RA the same for any
//other value (aux) . they are no code
#include "aot_opt.h"
#include "aot_alloc.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/passes.h"
#include "gc/jit/pins.h"
#include "gc/jit/ra.h"
#include <algorithm>
using std::max;
using std::min;

#define NV (NIR_MAXN * 2)
#define FAR 100000u//a loop left
#define INF 0x3FFFFFFFu
#define AL_NS S_GUEST_END
#define AL_MAXLIVE 3000000//live values , all blocks
#define AL_MAXBITS 6000000//words
#define AL_MAXREC 1000000
#define AL_MAXOUT 200000
#define AL_MAXENT 400000

u32 alloc_k[2];
bool alloc_high = true;

struct al_live
{
	u32 v, ds, dw;//distance of its next use , of the next map's
};
struct al_rec
{
	u32 at, v, ds, dw;
};
struct al_ent
{
	u32 v;
	opnd nm;
	u8 hr;
};
struct al_rng
{
	u32 b, n;
};
struct al_fix
{
	u32 id, v;//a fill , a store : its slot
};
struct al_use
{
	u32 v, b;//its slot is read in b
};
struct al_st
{
	u32 gx[NV];//its place in the bit sets + 1 (0 : lives in one block)
	u32 gv[NV];
	u32 ng, gw;
	al_rng lv[NIR_MAXB];
	u32 nlv;
	u32 w[NIR_MAXB];
	aot_loops lp;
	u32 len[NIR_MAXB];
	u32 dcall[NIR_MAXB];//from its head to the next call
	u32 pr[NIR_MAXB][2], pc[NIR_MAXB][2];//most units live , over a call
	u32 cin[NIR_MAXB][AL_NS], cout[NIR_MAXB][AL_NS];//what the context has (a value + 1)
	u16 blk[NIR_MAXN];
	u16 pl[NIR_MAXN];//its place in it
	//the walk
	u32 nu[NV], nw[NV], stamp[NV], cur;
	u32 lst[NV];//its last use in the block (INF : lives on)
	u32 web[NV];//those phis tie together : one of them
	u8 whr[NV];//the register they'd like
	u32 xw[NV];//lives over a call somewhere : the most one of those runs
	u32 own[2][64];//the web of a loop's phi there + 1
	u16 ownb[2][64];//the loop's head
	u32 ncl, icl;
	u64 lcl[NIR_MAXB][2];//a loop's (by head) : what rows in it take , w/o the calls
	u32 b;//the walk's block
	u32 nrec, nput;
	u32 ru[2][64];//value + 1
	u8 rg[NV];
	opnd nm[NV];
	u8 need[NV];//its slot is read somewhere
	u8 gone[NV];//it has been out of the registers
	u8 lazy[NV], hint[NV];
	u8 low[NV];//AL_LOW : a pair by halves (a32_p_low) , AL_LIKE : it becomes one w/o a move
	u8 hs[NV];//a slot that had it + 1
	u32 cx[AL_NS];
	u64 used[2], ok[2], lock[2];
	u64 hold[2];//what the next call gets passed is in them
	al_rng ent[NIR_MAXB], ext[NIR_MAXB], out[NIR_MAXB];
	al_rng way[NIR_MAXPRED];//the nodes of a way (as f.pred)
	u32 wmem[NIR_MAXPRED];//those before this one are phis in memory
	u32 nent, nout, nfix, nuse, npat;
	u8 done[NIR_MAXB];
	u16 from[NIR_MAXB];
	u16 maps[4096];
	u32 mst[NV], mcur;
	s16 slot[NV];
	u32 ring;//slots for rings of moves
	bool bad;
	const char* why;
};
static al_st A;
static al_live lv[AL_MAXLIVE];
static u64 bits[2][AL_MAXBITS];
static al_rec rec[AL_MAXREC];
static al_ent ent[AL_MAXENT];
static u16 outv[AL_MAXOUT];
static al_fix fix[NIR_MAXN];
static al_use use[AL_MAXREC];
struct al_clob
{
	u32 at;
	u64 m[2];
};
static al_clob clob[NIR_MAXN];//rows of a block that take registers , no calls
static u32 pat[NIR_MAXPOOL];//pool words w/ a slot to come
#define PAT_2ND (1u << 31)//of the operand the word before says the place of

static INLINE u32 vx(opnd o)
{
	return val_id(o) * 2 + val_res(o);
}
static INLINE opnd vop(u32 v)
{
	return mk_val(v / 2, v & 1);
}
static void give_up(const char* why)
{
	if (!A.bad)
		A.why = why;
	A.bad = true;
}
static INLINE u32 ty_of(const nfn& f, u32 v)
{
	return res_ty(f.n[v / 2], v & 1);
}
static INLINE u32 cls_of(const nfn& f, u32 v)
{
	return hd_cls(kA32, ty_of(f, v));
}
static INLINE u64 units(u32 hr)
{
	return hr_units(kA32, hr);
}
static INLINE u32 bank(u32 hr)
{
	return hr_bank(kA32, hr);
}
static INLINE bool is_k(const nfn& f, u32 v)
{
	return f.n[v / 2].op == OP_h_const;
}
//(registers a row takes)
static INLINE bool a_reg(const nfn& f, const irn& n, u32 k)
{
	return okind(n.a[k]) == K_VAL && hopi(n.op).a[k].k != HK_NONE;
}

//---- what isn't used goes ----
static void sweep(nfn& f)
{
	static u8 mark[NIR_MAXN];
	static u16 st[NIR_MAXN];
	u32 n = 0;
	memset(mark, 0, f.nn);
	auto see = [&](opnd o) {
		if (okind(o) == K_VAL && !mark[val_id(o)])
		{
			mark[val_id(o)] = 1;
			st[n++] = (u16)val_id(o);
		}
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], op = f.n[id].op;
		const u32 fl = kOps[op].fl;
		//(flags are read by place)
		const bool idle = op == OP_h_phi || op == OP_h_ldctx || (hopi(op).hf & HF_REMAT) || ((fl & OF_PURE) && !(hopi(op).hf & HF_WF)) || op == OP_a32_setcc || op == OP_a32_crf || op == OP_a32_csel || op == OP_a32_fcrw;
		if (!idle)
			see(mk_val(id, 0));
	}
	while (n)
	{
		const u32 id = st[--n];
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			see(f.n[id].a[k]);
		nir_lists(f, id, [&](opnd& o) { see(o); });
	}
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			if (mark[f.seq[i]])
				nb_keep(f, f.seq[i]);
	}
	nb_end(f);
}

//the constants in the rows of an inner loop w/o calls , each once , in front of it : a register that is left over can have it all the time
//(they are no code where they stand)
static void lift_k(nfn& f)
{
	struct lk
	{
		u16 id, b;
	};
	static lk K[256];
	static u16 rep[NIR_MAXN];//the one it is now + 1
	static u16 top[NIR_MAXB];
	static u8 no[NIR_MAXB];//a loop w/ calls , or others in it
	u32 n = 0;
	bool any = false;
	memset(rep, 0, f.nn * sizeof(rep[0]));
	memset(no, 0, f.nb);
	for (u32 b = 0; b < f.nb; b++)
		if (const u32 h = f.rpoi[b] != NIR_NOBLK ? A.lp.in[b] : (u32)NIR_NOBLK; h != NIR_NOBLK)
		{
			if (A.lp.up[h] != NIR_NOBLK)
				no[A.lp.up[h]] = 1;
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				no[h] |= (hopi(f.n[f.seq[i]].op).hf & HF_CALL) != 0;
		}
	for (u32 b = 0; b < f.nb; b++)
	{
		const u32 h = f.rpoi[b] != NIR_NOBLK ? A.lp.in[b] : (u32)NIR_NOBLK;
		top[b] = h != NIR_NOBLK && !no[h] ? f.idom[h] : (u16)NIR_NOBLK;
	}
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 b = f.rpo[r], i = blk_beg(f, b); i < blk_lim(f, b) && top[b] != NIR_NOBLK; i++)
		{
			const u32 id = f.seq[i];
			if (f.n[id].op != OP_h_const || f.n[id].ty != T_I32)
				continue;
			u32 k = 0;
			while (k < n && (K[k].b != top[b] || f.aux[K[k].id] != f.aux[id]))
				k++;
			if (k == sizeof(K) / sizeof(K[0]))
				continue;
			if (k == n)
				K[n++] = { (u16)id, top[b] };
			rep[id] = K[k].id + 1;
			any = true;
		}
	if (!any)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			for (u32 k = 0; k < n && i + 1 == blk_lim(f, b); k++)
				if (K[k].b == b)
					nb_keep(f, K[k].id);
			if (!rep[f.seq[i]])
				nb_keep(f, f.seq[i]);
		}
	}
	nb_end(f);
	const auto to = [&](opnd& o) {
		if (okind(o) == K_VAL && rep[val_id(o)])
			o = mk_val(rep[val_id(o)] - 1, 0) | (o & (OV_KILL | OV_WEAK));
	};
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& x = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[x.op].na; k++)
			to(x.a[k]);
		nir_lists(f, f.seq[i], to);
	}
	cfg_build(f);
}

//---- where values live ----
static void live_up(const nfn& f, u32 v, u32 b, bool map)
{
	static u16 st[NIR_MAXB];
	const u32 g = A.gx[v] - 1, d = A.blk[v / 2];
	u32 n = 0;
	auto in = [&](u32 x) {
		u64& w = bits[map][x * A.gw + g / 64];
		if (x == d || ((w >> (g & 63)) & 1))
			return;
		w |= 1ull << (g & 63);
		st[n++] = (u16)x;
	};
	in(b);
	while (n)
	{
		const irb& x = f.b[st[--n]];
		for (u32 k = 0; k < x.npred; k++)
			if (f.rpoi[f.pred[x.pred_ofs + k]] != NIR_NOBLK)
				in(f.pred[x.pred_ofs + k]);
	}
}
static INLINE bool is_live(u32 v, u32 b)
{
	const u32 g = A.gx[v];
	return g && (((bits[0][b * A.gw + (g - 1) / 64] | bits[1][b * A.gw + (g - 1) / 64]) >> ((g - 1) & 63)) & 1);
}
//fn(value , map , block) for every use , a phi's at the end of its way (end)
template<typename T>
static void each_use(nfn& f, T fn)
{
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			if (n.op == OP_h_phi)
			{
				for (u32 l = pool_idx(n.a[0]), k = 0; k < list_len(f, l); k++)
					if (okind(list_at(f, l, k)) == K_VAL && f.rpoi[f.pred[f.b[b].pred_ofs + k]] != NIR_NOBLK)
						fn(vx(list_at(f, l, k)), false, (u32)f.pred[f.b[b].pred_ofs + k], true);
				continue;
			}
			for (u32 k = 0; k < kOps[n.op].na; k++)
				if (a_reg(f, n, k))
					fn(vx(n.a[k]), false, b, false);
			nir_lists(f, id, [&](opnd& o) {
				if (okind(o) == K_VAL)
					fn(vx(o), true, b, false);
			});
		}
	}
}
static bool live(nfn& f)
{
	memset(A.gx, 0, f.nn * 2 * sizeof(u32));
	A.ng = 0;
	each_use(f, [&](u32 v, bool map, u32 b, bool end) {
		if (A.blk[v / 2] != b && !A.gx[v])
		{
			A.gv[A.ng] = v;
			A.gx[v] = ++A.ng;
		}
	});
	A.gw = A.ng / 64 + 1;
	if ((u64)A.gw * f.nb > AL_MAXBITS)
		return false;
	memset(bits[0], 0, (u64)A.gw * f.nb * 8);
	memset(bits[1], 0, (u64)A.gw * f.nb * 8);
	each_use(f, [&](u32 v, bool map, u32 b, bool end) {
		if (A.gx[v])
			live_up(f, v, b, map);
	});
	A.nlv = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		A.lv[b].b = A.nlv;
		for (u32 k = 0; k < A.gw; k++)
			for (u64 m = bits[0][b * A.gw + k] | bits[1][b * A.gw + k]; m; m &= m - 1)
			{
				if (A.nlv >= AL_MAXLIVE)
					return false;
				lv[A.nlv++] = al_live{ A.gv[k * 64 + __builtin_ctzll(m)], INF, INF };
			}
		A.lv[b].n = A.nlv - A.lv[b].b;
	}
	return true;
}

//---- distances ----
static INLINE void fresh(u32 v)
{
	if (A.stamp[v] != A.cur)
	{
		A.stamp[v] = A.cur;
		A.nu[v] = A.nw[v] = INF;
		A.lst[v] = 0;
	}
}
static INLINE u32 far(u32 d, u32 by)
{
	return d >= INF - by ? INF : d + by;
}
static u32 pd[NV][2];//a phi's first use from its block's head
//the uses after b's end , then those in it backward (nu , nw : the next one's place) . record : what each use hides is kept in rec ,
//the walk forward takes it back
static void dist_blk(nfn& f, u32 b, bool record)
{
	const u32 beg = blk_beg(f, b), n = blk_lim(f, b) - beg;
	A.cur++;
	A.nrec = 0;
	u32 press[2] = { 0, 0 }, call = INF;
	A.pr[b][0] = A.pr[b][1] = A.pc[b][0] = A.pc[b][1] = 0;
	auto count = [&](u32 v, s32 d) {
		const u32 c = cls_of(f, v);
		if (c != HC_NONE && !is_k(f, v) && !A.lazy[v])
			press[kA32.cls[c].bank] += d * kA32.cls[c].units;
	};
	auto touch = [&](u32 v, u32 at, bool map) {
		fresh(v);
		if (record)
		{
			if (A.nrec >= AL_MAXREC)
				return give_up("too many uses in a block");
			rec[A.nrec++] = al_rec{ at, v, A.nu[v], A.nw[v] };
		}
		if (A.nu[v] == INF && A.nw[v] == INF)
			count(v, 1);
		if (!map && A.nu[v] == INF)
			A.lst[v] = at;
		(map ? A.nw[v] : A.nu[v]) = at;
	};
	for (u32 s = 0; s < 2; s++)
	{
		const u32 t = f.b[b].succ[s];
		if (t == NIR_NOBLK || (s && t == f.b[b].succ[0]))
			continue;
		const u32 by = n + (A.lp.in[b] != NIR_NOBLK && !aot_in_loop(A.lp, t, A.lp.in[b]) ? FAR : 0);
		call = min(call, far(A.dcall[t], by));
		for (u32 k = 0; k < A.lv[t].n; k++)
		{
			const al_live& e = lv[A.lv[t].b + k];
			fresh(e.v);
			if (A.nu[e.v] == INF && A.nw[e.v] == INF)
				count(e.v, 1);
			A.nu[e.v] = min(A.nu[e.v], far(e.ds, by));
			A.lst[e.v] = A.nu[e.v] != INF ? INF : 0;
			//(none seen on a way back yet : far , not dead)
			A.nw[e.v] = min(A.nw[e.v], min(far(e.dw, by), INF - 1));
		}
		for (u32 k = 0; k < f.b[t].npred; k++)
			if (f.pred[f.b[t].pred_ofs + k] == b)
				for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && f.n[f.seq[i]].op == OP_h_phi; i++)
				{
					const u32 p = f.seq[i] * 2;
					const opnd o = list_at(f, pool_idx(f.n[p / 2].a[0]), k);
					if (okind(o) != K_VAL)
						continue;
					const u32 v = vx(o);
					fresh(v);
					if (A.nu[v] == INF && A.nw[v] == INF)
						count(v, 1);
					A.nu[v] = min(A.nu[v], far(pd[p][0], by));
					A.lst[v] = A.nu[v] != INF ? INF : 0;
					A.nw[v] = min(A.nw[v], min(far(pd[p][1], by), INF - 1));
				}
	}
	for (u32 i = n; i-- > 0;)
	{
		const u32 id = f.seq[beg + i];
		const irn& x = f.n[id];
		if (x.op == OP_h_phi)
		{
			fresh(id * 2);
			if (call < n && A.lst[id * 2] > call)
				A.xw[id * 2] = max(A.xw[id * 2], A.w[b]);
			pd[id * 2][0] = A.nu[id * 2];
			pd[id * 2][1] = A.nw[id * 2];
			continue;
		}
		const hop_info& h = hopi(x.op);
		for (u32 k = 0; k < 2; k++)
			A.pr[b][k] = max(A.pr[b][k], press[k]);
		for (u32 r = 0; r < kOps[x.op].nr; r++)
		{
			fresh(id * 2 + r);
			if (A.nu[id * 2 + r] != INF || A.nw[id * 2 + r] != INF)
				count(id * 2 + r, -1);
			if (call < n && A.lst[id * 2 + r] > call)
				A.xw[id * 2 + r] = max(A.xw[id * 2 + r], A.w[b]);
		}
		if (h.hf & HF_CALL)
		{
			call = i;
			for (u32 k = 0; k < 2; k++)
				A.pc[b][k] = max(A.pc[b][k], press[k]);
		}
		nir_lists(f, id, [&](opnd& o) {
			if (okind(o) == K_VAL)
				touch(vx(o), i, true);
		});
		for (u32 k = 0; k < kOps[x.op].na; k++)
			if (a_reg(f, x, k))
			{
				touch(vx(x.a[k]), i, false);
				if (record && h_fix_a(f, id, k) != HR_NONE)
					A.hint[vx(x.a[k])] = (u8)h_fix_a(f, id, k);
				for (u32 r = 0; r < kOps[x.op].nr && record; r++)
					if (h.r[r].k == HK_TIED && h.r[r].reg == k)
						A.hint[vx(x.a[k])] = A.hint[id * 2 + r];
			}
	}
	for (u32 k = 0; k < 2; k++)
		A.pr[b][k] = max(A.pr[b][k], press[k]);
	A.dcall[b] = call;
}
static void dists(nfn& f)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		A.len[b] = f.b[b].seq_len;
		A.dcall[b] = INF;
	}
	memset(pd, 0xFF, f.nn * sizeof(pd[0]));
	for (u32 i = 0; i < f.nn * 2; i++)
		pd[i][0] = pd[i][1] = INF;
	for (u32 q = 0; q < 2; q++)
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r];
			dist_blk(f, b, false);
			for (u32 k = 0; k < A.lv[b].n; k++)
			{
				al_live& e = lv[A.lv[b].b + k];
				fresh(e.v);
				e.ds = A.nu[e.v];
				e.dw = A.nw[e.v];
				if (A.dcall[b] < f.b[b].seq_len && A.lst[e.v] > A.dcall[b])
					A.xw[e.v] = max(A.xw[e.v], A.w[b]);
			}
		}
}

//---- what the context has ----
static bool wr_ctx(const nfn& f, u32 id, sset* x)
{
	const u32 op = f.n[id].op;
	*x = ss_all();
	if (const ir_eff* e = nir_known_eff(f, id))
	{
		if (op == OP_h_ret)
			return false;
		*x = e->out;
		ss_or(*x, e->chg);
		//(who takes the arguments from the context has them stored first)
		for (u32 i = blk_beg(f, A.blk[id]) + A.pl[id]; i-- > blk_beg(f, A.blk[id]) && f.n[f.seq[i]].op == OP_h_cvput;)
			if (f.n[f.seq[i]].a[1])
				ss_add(*x, slot_of(f.n[f.seq[i]].a[0]));
		return true;
	}
	if (op == OP_h_chk_npc || op == OP_a32_al4 || op == OP_a32_al4g || op == OP_a32_stm)
		return false;
	//(there , but nothing to load it back from)
	if (op == OP_a32_ltst)
	{
		*x = ss_none();
		ss_add(*x, slot_of(f.n[id].a[0]));
		ss_add(*x, slot_of(f.n[id].a[0]) + 32);
		return true;
	}
	return ra_gwrite(op);
}
static void ctx_step(const nfn& f, u32 id, u32* cx)
{
	const irn& n = f.n[id];
	sset x;
	//(made again : what was stored is the one before)
	for (u32 r = 0; r < kOps[n.op].nr; r++)
		for (u32 k = 0; k < AL_NS && A.hs[id * 2 + r]; k++)
			if (cx[k] == id * 2 + r + 1)
				cx[k] = 0;
	if (n.op == OP_h_stctx)
	{
		const u32 s = slot_of(n.a[0]);
		cx[s] = okind(n.a[1]) == K_VAL && ty_of(f, vx(n.a[1])) == n.ty ? vx(n.a[1]) + 1 : 0;
		if (cx[s])
			A.hs[cx[s] - 1] = (u8)(s + 1);
	}
	else if (n.op == OP_h_ldctx)
	{
		const u32 s = slot_of(n.a[0]);
		if (!cx[s])
			cx[s] = id * 2 + 1;
		if (cx[s] == id * 2 + 1)
			A.hs[id * 2] = (u8)(s + 1);
	}
	else if (wr_ctx(f, id, &x))
		for (u32 k = 0; k < 2; k++)
			for (u64 m = x.m[k]; m; m &= m - 1)
				cx[64 * k + (u32)__builtin_ctzll(m)] = 0;
}
//loads a map wants in a slot : not lazy (alloc_again : f as it was , and once more)
static u8 now[NIR_MAXN];
//values a loop had at its head and threw out before it came round : not there then
struct al_no
{
	u32 v, b;
};
#define AL_MAXNO 4096
#define AL_ROUNDS 2
static al_no no_head[AL_MAXNO];
static u32 nno, rounds;
void aot_alloc_try()
{
	nno = rounds = 0;
}
bool alloc_again;
void aot_alloc_fresh()
{
	memset(now, 0, sizeof(now));
}
static void ctx_flow(nfn& f)
{
	static u8 seen[NIR_MAXB];
	memset(seen, 0, f.nb);
	memset(A.hs, 0, f.nn * 2);
	for (bool chg = true, first = true; chg; first = false)
	{
		chg = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			const irb& x = f.b[b];
			u32 in[AL_NS];
			bool any = false;
			memset(in, 0, sizeof(in));
			for (u32 k = 0; k < x.npred && r; k++)
			{
				const u32 p = f.pred[x.pred_ofs + k];
				if (f.rpoi[p] == NIR_NOBLK || !seen[p])
					continue;
				if (!any)
					memcpy(in, A.cout[p], sizeof(in));
				for (u32 s = 0; s < AL_NS && any; s++)
					if (in[s] != A.cout[p][s])
						in[s] = 0;
				any = true;
			}
			//a phi of what each of them has
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_h_phi && r; i++)
			{
				const u32 p = f.seq[i], l = pool_idx(f.n[p].a[0]);
				for (u32 s = 0; s < AL_NS; s++)
				{
					bool eq = !in[s] && slot_inf(s).ty != T_NONE;
					for (u32 k = 0; k < x.npred && eq; k++)
					{
						const u32 q = f.pred[x.pred_ofs + k];
						const opnd o = list_at(f, l, k);
						if (f.rpoi[q] != NIR_NOBLK && seen[q])
							eq = okind(o) == K_VAL && A.cout[q][s] == vx(o) + 1;
					}
					if (eq)
					{
						in[s] = p * 2 + 1;
						A.hs[p * 2] = (u8)(s + 1);
					}
				}
			}
			for (u32 s = 0; s < AL_NS && !first; s++)
			{
				const u32 o = A.cin[b][s];
				//(down only : a value , a phi here , nothing)
				if (o != in[s] && (!o || (f.n[(o - 1) / 2].op == OP_h_phi && A.blk[(o - 1) / 2] == b)))
					in[s] = 0;
			}
			memcpy(A.cin[b], in, sizeof(in));
			for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
				ctx_step(f, f.seq[i], in);
			if (!seen[b] || memcmp(in, A.cout[b], sizeof(in)))
			{
				chg = true;
				memcpy(A.cout[b], in, sizeof(in));
				seen[b] = 1;
			}
		}
	}
	//loads that can wait for their uses
	memset(A.lazy, 0, f.nn * 2);
	for (u32 i = 0; i < f.nseq; i++)
		A.lazy[f.seq[i] * 2] = f.n[f.seq[i]].op == OP_h_ldctx && !now[f.seq[i]];
	auto see = [&](opnd o, const u32* cx) {
		if (okind(o) == K_VAL && A.lazy[vx(o)] && cx[slot_of(f.n[val_id(o)].a[0])] != vx(o) + 1)
			A.lazy[vx(o)] = 0;
	};
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r];
		u32 cx[AL_NS];
		memcpy(cx, A.cin[b], sizeof(cx));
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			if (f.n[id].op == OP_h_phi)
				continue;
			for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
				see(f.n[id].a[k], cx);
			nir_lists(f, id, [&](opnd& o) { see(o, cx); });
			ctx_step(f, id, cx);
		}
		for (u32 s = 0; s < 2; s++)
			if (const u32 t = f.b[b].succ[s]; t != NIR_NOBLK)
				for (u32 k = 0; k < f.b[t].npred; k++)
					if (f.pred[f.b[t].pred_ofs + k] == b)
						for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && f.n[f.seq[i]].op == OP_h_phi; i++)
							see(list_at(f, pool_idx(f.n[f.seq[i]].a[0]), k), cx);
	}
}

//---- registers ----
static void put_out(u32 id)
{
	if (A.nout >= AL_MAXOUT)
		return give_up("too many nodes");
	outv[A.nout++] = (u16)id;
}
static bool left(u32 v)
{
	fresh(v);
	return A.nu[v] != INF || A.nw[v] != INF;
}
//its register can go w/o a store
static bool cheap(const nfn& f, u32 v)
{
	return is_k(f, v) || A.lazy[v] || A.gone[v] || A.need[v] || (A.hs[v] && A.cx[A.hs[v] - 1] == v + 1);
}
static void drop(u32 v)
{
	if (A.rg[v] == HR_NONE)
		return;
	for (u64 m = units(A.rg[v]); m; m &= m - 1)
		A.ru[bank(A.rg[v])][__builtin_ctzll(m)] = 0;
	A.rg[v] = HR_NONE;
}
static u32 web_of(u32 v)
{
	while (A.web[v] != v)
		v = A.web[v] = A.web[A.web[v]];
	return v;
}
static void take(u32 v, u32 hr, opnd nm)
{
	for (u64 m = units(hr); m; m &= m - 1)
		A.ru[bank(hr)][__builtin_ctzll(m)] = v + 1;
	A.used[bank(hr)] |= units(hr);
	A.rg[v] = (u8)hr;
	A.nm[v] = nm;
	u8& w = A.whr[web_of(v)];
	w = w == HR_NONE ? (u8)hr : w;
}
static void evict(u32 v)
{
	drop(v);
	A.gone[v] = 1;
}
//what a value is worth in its register at place i : the farther its use the less
static u64 worth(const nfn& f, u32 v, u32 i)
{
	fresh(v);
	if (A.nu[v] == INF)
		return A.nw[v] == INF ? 0 : cheap(f, v) ? 1
		                                        : 2;
	const u64 d = A.nu[v] > i ? A.nu[v] - i : 0;
	return 4 + (INF - min((u64)INF, cheap(f, v) ? 2 * d : d));
}
//phis and what they take want one register
static void webs(const nfn& f)
{
	for (u32 i = 0; i < f.nn * 2; i++)
		A.web[i] = i;
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 id = f.seq[i]; f.n[id].op == OP_h_phi)
			for (u32 l = pool_idx(f.n[id].a[0]), k = 0; k < list_len(f, l); k++)
				if (const opnd o = list_at(f, l, k); okind(o) == K_VAL && !is_k(f, vx(o)) && cls_of(f, vx(o)) == cls_of(f, id * 2))
					A.web[web_of(vx(o))] = web_of(id * 2);
}
//pairs in s registers
enum
{
	AL_LOW = 1,
	AL_LIKE = 2
};
static void lows(const nfn& f)
{
	static u8 w[NV];
	const auto is = [&](u32 v) { return cls_of(f, v) == A32C_P; };
	memset(A.low, 0, f.nn * 2);
	memset(w, 0, f.nn * 2);
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (a_reg(f, n, k) && is(vx(n.a[k])) && (!alloc_high || a32_p_low(f, id, k)))
				w[web_of(vx(n.a[k]))] = 1;
		if (kOps[n.op].nr && is(id * 2) && (!alloc_high || a32_p_low(f, id, 3)))
			w[web_of(id * 2)] = 1;
	}
	for (u32 v = 0; v < f.nn * 2; v++)
		A.low[v] = w[web_of(v)] ? AL_LOW : 0;
	for (u32 i = f.nseq; i-- > 0;)
	{
		const irn& n = f.n[f.seq[i]];
		if (const hcon& r = hopi(n.op).r[0]; kOps[n.op].nr && r.k == HK_TIED && A.low[f.seq[i] * 2] && a_reg(f, n, r.reg) && is(vx(n.a[r.reg])))
			A.low[vx(n.a[r.reg])] |= AL_LIKE;
	}
}
static INLINE bool too_high(const nfn& f, u32 v, u32 hr)
{
	return (A.low[v] & AL_LOW) && hr_cls(hr) == A32C_P && hr_reg(hr) >= 16;
}
#define KEEP 40
//used after a call : what it costs in a register calls take , the less the more this block runs than that call
static u32 over(u32 v, u32 call)
{
	fresh(v);
	if (!(A.nu[v] > call || (A.lst[v] == INF ? A.xw[v] != 0 : A.lst[v] > call)))
		return 0;
	//(one on some of the ways around counts as one on all of them)
	return call < A.len[A.b] || 4 * (u64)A.xw[v] > A.w[A.b] ? KEEP : max(1u, (u32)((u64)KEEP * A.xw[v] / A.w[A.b]));
}
//a register of v's class , not in no . want : over() . the cheapest of the free ones (a move is 10) : rows after i that
//take it while v lives , one of the callee's nobody took yet , where v's phis are . may : evicts for it when there is none
static u32 pick(const nfn& f, u32 v, const u64* no, u32 want, u32 i, bool may)
{
	const u32 c = cls_of(f, v);
	const hclass& k = kA32.cls[c];
	const u32 b = k.bank, w = web_of(v), hint = A.hint[v], wh = A.whr[w];
	const u64 callee = kA32.bank[b].callee, low = c == A32C_D                ? kA32.bank[b].low ^ (f.aux[v / 2] & 2 && (f.n[v / 2].op == OP_a32_fsctiw || f.n[v / 2].op == OP_a32_ffctiw) ? ~0ull : 0)
	                                              : c == A32C_P && !A.low[v] ? kA32.bank[b].low
	                                                                         : 0;
	u64 full = 0, cl = 0;
	for (u32 u = 0; u < kA32.bank[b].nunits; u++)
		full |= A.ru[b][u] ? 1ull << u : 0;
	fresh(v);
	for (u32 q = A.icl; q < A.ncl && clob[q].at <= A.lst[v]; q++)
		cl |= clob[q].at >= i ? clob[q].m[b] : 0;
	if (A.lst[v] == INF && A.lp.in[A.b] != NIR_NOBLK)
		cl |= A.lcl[A.lp.in[A.b]][b];
	//(stored and loaded once a call)
	const s32 nw = max(3, (s32)(20ull * A.w[f.rpo[0]] / max(A.w[A.b], 1u)));
	u32 best = HR_NONE;
	s32 bs = 1 << 30;
	for (u32 r = 0; r < k.nregs; r++)
	{
		const u32 hr = mk_hr(c, r);
		const u64 m = units(hr);
		if (too_high(f, v, hr) || (m & ~A.ok[b]) || (m & (full | no[b] | A.lock[b] | A.hold[b])))
			continue;
		const bool sv = (m & callee) != 0;
		s32 s = !sv ? (s32)want : want            ? 0
		                          : A.used[b] & m ? 2
		                                          : nw;
		s += m & low ? 3 : 0;
		s += c == A32C_P && r >= 16 && (A.low[v] & AL_LIKE) ? 2 : 0;
		s += m & cl ? 12 : 0;
		//(half a pair or a double taken already)
		if (c == A32C_S)
			s += full & (3ull << (r & ~1u)) ? 0 : 2;
		const u32 u = (u32)__builtin_ctzll(m);
		if (A.own[b][u] && A.own[b][u] != w + 1 && aot_in_loop(A.lp, A.b, A.ownb[b][u]))
			s += 5;
		s -= hr == hint ? 9 : hr == wh ? 8
		                               : 0;
		if (s < bs)
		{
			bs = s;
			best = hr;
		}
	}
	if (best != HR_NONE || !may)
		return best;
	u64 bw = ~0ull;
	for (u32 r = 0; r < k.nregs; r++)
	{
		const u32 hr = mk_hr(c, r);
		const u64 m = units(hr);
		if (too_high(f, v, hr) || (m & ~A.ok[b]) || (m & (no[b] | A.lock[b] | A.hold[b])))
			continue;
		u64 w = 0;
		for (u64 x = m; x; x &= x - 1)
			if (const u32 v = A.ru[b][__builtin_ctzll(x)])
				w = max(w, worth(f, v - 1, i));
		if (w < bw)
		{
			bw = w;
			best = hr;
		}
	}
	return best;
}
static void clear(u32 hr)
{
	for (u64 m = units(hr); m; m &= m - 1)
		if (const u32 v = A.ru[bank(hr)][__builtin_ctzll(m)])
			evict(v - 1);
}

//---- moves and reloads ----
static u32 mk(nfn& f, u32 op, u32 v, opnd a0, opnd a1, u32 aux, u32 hr, u32 gi)
{
	const u32 id = nir_node(f, (u16)op, (u8)ty_of(f, v), a0, a1, 0, aux, (u16)gi);
	f.n[id].fl |= NF_RA;
	if (op != OP_h_spill)
		f.hreg[id][0] = (u8)hr;
	return id;
}
static void add_fix(u32 id, u32 v)
{
	if (A.nfix >= NIR_MAXN)
		return give_up("too many fills");
	fix[A.nfix++] = al_fix{ id, v };
}
static void add_use(u32 v, u32 b)
{
	if (A.nuse >= AL_MAXREC)
		return give_up("too many fills");
	use[A.nuse++] = al_use{ v, b };
}
//v into register hr from where it is if it isn't in one : made again , the context (cx) , its slot
static u32 reload(nfn& f, u32 v, const u32* cx, u32 hr, u32 gi, u32 b)
{
	if (is_k(f, v))
		return mk(f, OP_h_const, v, f.n[v / 2].a[0], 0, f.aux[v / 2], hr, gi);
	if (A.hs[v] && cx[A.hs[v] - 1] == v + 1)
		return mk(f, OP_h_ldctx, v, mk_slot(A.hs[v] - 1), 0, vop(v), hr, gi);
	const u32 id = mk(f, OP_h_fill, v, mk_imm(0), 0, vop(v), hr, gi);
	A.need[v] = 1;
	add_fix(id, v);
	add_use(v, b);
	return id;
}
struct al_at
{
	u32 b, i, gi, call;
};
//v into a register not in no , locked
static void ensure(nfn& f, u32 v, const u64* no, const al_at& p)
{
	if (A.rg[v] == HR_NONE || (units(A.rg[v]) & no[bank(A.rg[v])]))
	{
		const u32 hr = pick(f, v, no, over(v, p.call), p.i, true);
		if (hr == HR_NONE)
			return give_up("no register");
		clear(hr);
		const u32 id = A.rg[v] == HR_NONE ? reload(f, v, A.cx, hr, p.gi, p.b) : mk(f, OP_h_copy, v, A.nm[v], 0, vop(v), hr, p.gi);
		put_out(id);
		drop(v);
		take(v, hr, mk_val(id, 0));
	}
	A.lock[bank(A.rg[v])] |= units(A.rg[v]);
}

//---- state maps ----
//(a word w/ a slot to come has the value + 1 at bit 40 , nothing at its place)
static u32 m_loc(nfn& f, u32 v, u32 b, u64* pend)
{
	if (A.rg[v] != HR_NONE)
		return A.rg[v];
	A.need[v] = 1;
	*pend = (u64)(v + 1) << 40;
	add_use(v, b);
	return 0;
}
//a constant's bits
static bool m_k(const nfn& f, opnd o, u64* k)
{
	if (okind(o) == K_IMM)
		*k = (u32)imm_val(o);
	else if (okind(o) == K_POOL)
		*k = f.pool[pool_idx(o)];
	else if (okind(o) == K_VAL && is_k(f, vx(o)))
		*k = f.n[val_id(o)].a[0] ? f.pool[pool_idx(f.n[val_id(o)].a[0])] : f.aux[val_id(o)];
	else
		return false;
	return true;
}
static u16 smap_of(nfn& f, u32 id, u32 b)
{
	static u64 e[2 * NIR_MAXPIN + 4 * S_GUEST_END];
	u32 n = 0;
	const u32 l = f.vmap[id];
	sset wr;
	const bool cs = wr_ctx(f, id, &wr);
	for (u32 j = 0; j < list_len(f, l); j++)
	{
		const u64 w = f.pool[l + 1 + j];
		const u32 s = vm_slot(w), k = vm_kind(w);
		const opnd o = (opnd)w, o1 = vm_words(k) == 2 ? (opnd)f.pool[l + 1 + ++j] : (opnd)0;
		u64 c, c1 = 0, p = 0, p1 = 0;
		if (k == VMK_RET)
		{
			e[n++] = sm_ent(s, SMK_RET, 0);
			continue;
		}
		if (k <= VMK_F32)
		{
			if (m_k(f, o, &c))
			{
				e[n++] = sm_ent(s, SMK_K, HR_NONE);
				e[n++] = c;
				continue;
			}
			const u32 v = vx(o);
			const u32 h = A.rg[v] == HR_NONE && A.hs[v] && A.cx[A.hs[v] - 1] == v + 1 ? A.hs[v] : 0;
			//(another slot's word has to be there still when the callee leaves)
			if (h && k != VMK_F32 && (h == s + 1 || !cs || !ss_has(wr, h - 1)))
			{
				if (h != s + 1)
					e[n++] = sm_ent(s, SMK_CTX, h - 1);
				continue;
			}
			const u32 r = m_loc(f, v, b, &p);
			if (p && k == VMK_VAL)
				e[n++] = sm_ent(s, SMK_SPILL, 0) | p;
			else
				e[n++] = sm_ent(s, k == VMK_VAL ? SMK_REG : k == VMK_WORD ? SMK_WORD
				                                                          : SMK_F32,
				                r) |
				         p;
			continue;
		}
		//two operands . a compare may have a constant first , of two of them only how it comes out is left
		const bool ka = m_k(f, o, &c), kb = m_k(f, o1, &c1), cmp = k == VMK_CMPS || k == VMK_CMPU;
		if (ka && !cmp)
		{
			give_up("a map of a constant pointer or a sum of constants");
			continue;
		}
		if (ka && kb)
		{
			const bool lt = k == VMK_CMPS ? (s32)c < (s32)c1 : (u32)c < (u32)c1;
			e[n++] = sm_ent(s, SMK_CMPS, HR_NONE | HR_NONE << 8);
			e[n++] = (u32)(lt ? -1 : (u32)c != (u32)c1);
			continue;
		}
		const u32 r = ka ? (u32)HR_NONE : m_loc(f, vx(o), b, &p);
		const u32 r1 = kb ? (u32)HR_NONE : m_loc(f, vx(o1), b, &p1);
		if (k == VMK_ADD && !kb)
			give_up("a sum of two values in a map");
		e[n++] = sm_ent(s, k == VMK_ADD ? SMK_ADD : k == VMK_HPTR   ? SMK_HPTR
		                                            : k == VMK_CMPS ? SMK_CMPS
		                                                            : SMK_CMPU,
		                k == VMK_ADD ? r : r | r1 << 8) |
		         p;
		e[n++] = ka ? (u32)c | p1 : kb ? (u32)c1
		                               : p1;
	}
	if (!n)
		return NIR_NOSMAP;
	u64 h = n;
	for (u32 j = 0; j < n; j++)
		h = (h ^ e[j]) * 0x9E3779B97F4A7C15ull, h ^= h >> 29;
	u16& at = A.maps[h % 4096];
	if (at != NIR_NOSMAP && f.pool[at] == n && !memcmp(&f.pool[at + 1], e, n * sizeof(u64)))
		return at;
	if (f.npool + n + 1 > f.maxpool)
	{
		give_up("too many maps");
		return NIR_NOSMAP;
	}
	at = nir_pool(f, n);
	for (u32 j = 0; j < n; j++)
	{
		const u16 w = nir_pool(f, e[j]);
		if (e[j] >> 40)
			pat[A.npat++] = w;
		if (sm_words(sm_kind(e[j])) == 2)
		{
			const u16 w1 = nir_pool(f, e[++j]);
			if (sm_kind(e[j - 1]) != SMK_K && e[j] >> 40)
				pat[A.npat++] = w1 | PAT_2ND;
		}
	}
	return at;
}

//---- a node ----
static void node(nfn& f, u32 b, u32 i, u32 id, u32 call)
{
	irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	const hop_info& h = hopi(n.op);
	const al_at p = { b, i, f.gidx[id], call };
	const bool later = h.hf & HF_CALL;
	const u32 vm = f.vmap[id];
	u64 cl[2], no[2] = { 0, 0 };
	for (u32 k = 0; k < 2; k++)
		cl[k] = hop_clob(kA32, n.op, k);
	for (u32 r = 0; r < o.nr; r++)
		if (const u32 hr = h_fix_r(f, id, r); hr != HR_NONE)
			cl[bank(hr)] |= units(hr);
	A.lock[0] = A.lock[1] = 0;
	//(made at its uses)
	if (n.op == OP_h_const || (n.op == OP_h_ldctx && A.lazy[id * 2]))
	{
		ctx_step(f, id, A.cx);
		return;
	}
	u32 va[3] = { 0, 0, 0 }, fa[3] = { HR_NONE, HR_NONE, HR_NONE };
	bool isv[3] = { false, false, false }, tmp[3] = { false, false, false };
	for (u32 k = 0; k < o.na; k++)
		if ((isv[k] = a_reg(f, n, k)))
			va[k] = vx(n.a[k]);
	for (u32 k = 0; k < o.na; k++)
		if (isv[k] && (fa[k] = h_fix_a(f, id, k)) != HR_NONE)
			no[bank(fa[k])] |= units(fa[k]);
	const u64 fx[2] = { no[0], no[1] };
	if (h.hf & (HF_SCR | HF_ECLOB))
	{
		no[0] |= cl[0];
		no[1] |= cl[1];
	}
	//the ones that may be anywhere , out of the fixed ones' way
	for (u32 k = 0; k < o.na && !A.bad; k++)
		if (isv[k] && fa[k] == HR_NONE)
		{
			ensure(f, va[k], no, p);
			n.a[k] = A.nm[va[k]];
		}
	for (u32 k = 0; k < o.na && !A.bad; k++)
	{
		if (!isv[k] || fa[k] == HR_NONE)
			continue;
		const u32 hr = fa[k], bk = bank(hr), v = va[k];
		if (A.rg[v] != hr)
		{
			//somebody's : out , where there is room
			for (u64 m = units(hr); m; m &= m - 1)
			{
				const u32 y = A.ru[bk][__builtin_ctzll(m)];
				if (!y)
					continue;
				const u32 t = pick(f, y - 1, fx, over(y - 1, call), i, false);
				if (t != HR_NONE)
				{
					const u32 c = mk(f, OP_h_copy, y - 1, A.nm[y - 1], 0, vop(y - 1), t, p.gi);
					put_out(c);
					drop(y - 1);
					take(y - 1, t, mk_val(c, 0));
				}
				else
					evict(y - 1);
			}
			const bool in = A.rg[v] != HR_NONE;
			const u32 c = in ? mk(f, OP_h_copy, v, A.nm[v], 0, vop(v), hr, p.gi) : reload(f, v, A.cx, hr, p.gi, b);
			put_out(c);
			if (in)
			{
				tmp[k] = true;
				A.used[bk] |= units(hr);
				n.a[k] = mk_val(c, 0);
			}
			else
				take(v, hr, mk_val(c, 0));
		}
		if (!tmp[k])
			n.a[k] = A.nm[v];
		A.lock[bk] |= units(hr);
	}
	if (A.bad)
		return;
	//from here on the next uses are those after it
	A.mcur++;
	if (vm != NIR_NOSMAP)
		for (u32 j = 0; j < list_len(f, vm); j++)
		{
			const bool two = vm_words(vm_kind(f.pool[vm + 1 + j])) == 2;
			for (u32 q = 0; q < 1u + two; q++)
				if (const opnd x = (opnd)f.pool[vm + 1 + j + q]; okind(x) == K_VAL)
					A.mst[vx(x)] = A.mcur;
			j += two;
		}
	while (A.nrec && rec[A.nrec - 1].at == i)
	{
		const al_rec& x = rec[--A.nrec];
		fresh(x.v);
		A.nu[x.v] = x.ds;
		A.nw[x.v] = x.dw;
	}
	//a tied operand somebody wants later (or twice , or in a register that is somebody else's then) : a copy of it
	u32 tie[2] = { HR_NONE, HR_NONE };
	for (u32 r = 0; r < o.nr; r++)
	{
		if (h.r[r].k != HK_TIED || !isv[h.r[r].reg])
			continue;
		const u32 k = h.r[r].reg, v = va[k];
		bool twice = false;
		for (u32 j = 0; j < o.na; j++)
			twice |= j != k && isv[j] && va[j] == v;
		if (!tmp[k] && (left(v) || twice || too_high(f, id * 2 + r, A.rg[v]) || (vm != NIR_NOSMAP && A.mst[v] == A.mcur)))
		{
			u64 nn[2] = { no[0] | cl[0], no[1] | cl[1] };
			const u32 t = pick(f, id * 2 + r, nn, over(id * 2 + r, call), i + 1, true);
			if (t == HR_NONE)
				return give_up("no register");
			clear(t);
			//(the one of the two that lives on may be the better one for it)
			const u32 c = mk(f, OP_h_copy, v, A.nm[v], 0, vop(v), t, p.gi);
			put_out(c);
			n.a[k] = mk_val(c, 0);
			A.used[bank(t)] |= units(t);
			A.lock[bank(t)] |= units(t);
			tmp[k] = true;
		}
		tie[r] = f.hreg[val_id(n.a[k])][val_res(n.a[k])];
	}
	//what lives on in registers it takes
	for (u32 bk = 0; bk < 2; bk++)
		for (u64 m = cl[bk]; m; m &= m - 1)
		{
			const u32 y = A.ru[bk][__builtin_ctzll(m)];
			if (!y)
				continue;
			const u32 v = y - 1;
			if (!left(v) && !(later && A.mst[v] == A.mcur))
				continue;
			u32 t = HR_NONE;
			if (A.nu[v] != INF && !is_k(f, v) && !A.lazy[v])
			{
				t = pick(f, v, cl, over(v, call), i, false);
				//(a kept register for one that would be stored , of one that is used later)
				if (t == HR_NONE && later && !cheap(f, v))
				{
					t = pick(f, v, cl, KEEP, i, true);
					bool ok = t != HR_NONE;
					for (u64 x = ok ? units(t) : 0; x; x &= x - 1)
						if (const u32 z = A.ru[bk][__builtin_ctzll(x)])
							ok &= worth(f, z - 1, i) < worth(f, v, i);
					if (ok)
						clear(t);
					else
						t = HR_NONE;
				}
			}
			if (t == HR_NONE)
			{
				evict(v);
				continue;
			}
			const u32 c = mk(f, OP_h_copy, v, A.nm[v], 0, vop(v), t, p.gi);
			put_out(c);
			drop(v);
			take(v, t, mk_val(c, 0));
		}
	if (vm != NIR_NOSMAP)
	{
		f.smap[id] = smap_of(f, id, b);
		for (u32 j = 0; j < list_len(f, vm); j++)
		{
			const bool two = vm_words(vm_kind(f.pool[vm + 1 + j])) == 2;
			for (u32 q = 0; q < 1u + two; q++)
				if (const opnd x = (opnd)f.pool[vm + 1 + j + q]; okind(x) == K_VAL && !left(vx(x)))
					drop(vx(x));
			j += two;
		}
	}
	for (u32 k = 0; k < o.na; k++)
	{
		if (!isv[k])
			continue;
		//(its last use in this register)
		const u32 hr = f.hreg[val_id(n.a[k])][val_res(n.a[k])];
		if (!left(va[k]))
			drop(va[k]);
		//(an argument stays there up to the call)
		if (n.op != OP_h_cvput && (tmp[k] || A.rg[va[k]] != hr))
			n.a[k] |= OV_KILL;
	}
	//results
	u64 res[2] = { cl[0], cl[1] };
	A.lock[0] = A.lock[1] = 0;
	for (u32 k = 0; k < o.na; k++)
		if (isv[k] && A.rg[va[k]] != HR_NONE)
			A.lock[bank(A.rg[va[k]])] |= units(A.rg[va[k]]);
	for (u32 r = 0; r < o.nr; r++)
		if (tie[r] != HR_NONE)
			res[bank(tie[r])] |= units(tie[r]);
	for (u32 r = 0; r < o.nr; r++)
	{
		const u32 v = id * 2 + r, c = cls_of(f, v);
		if (c == HC_NONE || h.r[r].k == HK_NONE)
			continue;
		u32 hr = tie[r];
		if (h_fix_r(f, id, r) != HR_NONE)
			hr = h_fix_r(f, id, r);
		else if (hr == HR_NONE)
		{
			hr = pick(f, v, res, over(v, call), i + 1, true);
			if (hr == HR_NONE)
				return give_up("no register");
			clear(hr);
		}
		f.hreg[id][r] = (u8)hr;
		A.used[bank(hr)] |= units(hr);
		res[bank(hr)] |= units(hr);
		take(v, hr, mk_val(id, r));
	}
	ctx_step(f, id, A.cx);
	put_out(id);
	for (u32 r = 0; r < o.nr; r++)
		if (!left(id * 2 + r))
			drop(id * 2 + r);
	if (n.op == OP_h_cvput && isv[1])
		A.hold[bank(fa[1])] |= units(fa[1]);
	else if (o.fl & (OF_CALL | OF_TERM))
		A.hold[0] = A.hold[1] = 0;
}

//---- block heads ----
static void add_ent(al_rng& r, u32 v, opnd nm, u32 hr)
{
	if (A.nent >= AL_MAXENT)
		return give_up("too many values at heads");
	ent[A.nent++] = al_ent{ v, nm, (u8)hr };
	r.n++;
}
static const al_ent* find(const al_rng& r, u32 v)
{
	for (u32 k = 0; k < r.n; k++)
		if (ent[r.b + k].v == v)
			return &ent[r.b + k];
	return 0;
}
struct al_cand
{
	u32 v;
	u64 key;
	u32 hr;
};
static al_cand cand[NIR_MAXN];
static int cand_cmp(const void* a, const void* b)
{
	const al_cand &x = *(const al_cand*)a, &y = *(const al_cand*)b;
	return x.key != y.key ? (x.key < y.key ? -1 : 1) : x.v < y.v ? -1
	                                                             : x.v > y.v;
}
//(f's nu / nw are those at b's head)
static void head(nfn& f, u32 b, u32 r)
{
	const irb& x = f.b[b];
	memset(A.ru, 0, sizeof(A.ru));
	A.ent[b] = al_rng{ A.nent, 0 };
	memcpy(A.cx, A.cin[b], sizeof(A.cx));
	const u16* pr = f.pred + x.pred_ofs;
	//the ways that are done , the heaviest first
	u32 hv = NIR_NOBLK, nd = 0;
	bool back = false;
	u64 ws = 0;
	for (u32 k = 0; k < x.npred && r; k++)
	{
		if (f.rpoi[pr[k]] == NIR_NOBLK)
			continue;
		if (!A.done[pr[k]])
		{
			back = true;
			continue;
		}
		nd++;
		ws += A.w[pr[k]];
		if (hv == NIR_NOBLK || A.w[pr[k]] > A.w[hv])
			hv = pr[k];
	}
	const bool loop = back && A.lp.in[b] == b;
	u32 nc = 0;
	auto reg_in = [&](u32 v, u32 p, u32 k, bool phi) -> const al_ent* {
		if (!phi)
			return find(A.ext[p], v);
		const opnd o = list_at(f, pool_idx(f.n[v / 2].a[0]), k);
		return okind(o) == K_VAL ? find(A.ext[p], vx(o)) : 0;
	};
	auto add = [&](u32 v, bool phi) {
		A.rg[v] = HR_NONE;
		fresh(v);
		if (cls_of(f, v) == HC_NONE || !left(v))
			return;
		for (u32 k = 0; k < nno && loop; k++)
			if (no_head[k].v == v && no_head[k].b == b)
				return;
		u64 in = 0, mk = 0;
		u32 hr = HR_NONE;
		for (u32 k = 0; k < x.npred; k++)
		{
			const u32 p = pr[k];
			if (f.rpoi[p] == NIR_NOBLK || !A.done[p])
				continue;
			const al_ent* e = reg_in(v, p, k, phi);
			if (e)
			{
				in += A.w[p];
				if (hr == HR_NONE || p == hv)
					hr = e->hr;
			}
			else if (phi)
			{
				const opnd o = list_at(f, pool_idx(f.n[v / 2].a[0]), k);
				if (okind(o) != K_VAL || is_k(f, vx(o)))
					mk += A.w[p];
			}
		}
		const u32 ds = A.nu[v];
		if (nd == 1 && !back)
		{
			//one way in : as it is
			if (hr == HR_NONE && !phi)
				return;
		}
		else if (loop)
		{
			//(what isn't used in it and is in the context or a slot already stays out)
			if (hr == HR_NONE && !phi && ds >= FAR)
				return;
		}
		//loads on the ways that haven't got it , against one where it is used if that is ever reached (in quarters) , a phi's stores
		else if (const u64 q = ds < 40 ? 4 : ds < 150   ? 2
		                                     : ds < FAR ? 1
		                                                : 0;
		         4 * (2 * (ws - in - mk) + mk) > 2 * q * ws + (phi ? 4 * (in + 2 * mk) : 0))
			return;
		//by distance , what only passes through behind , only maps behind that . what a loop can load again when it wants it :
		//only where nothing else could use the room
		u64 key = ds == INF ? (cheap(f, v) ? 3ull << 40 : 2ull << 40) : ds;
		if (loop && hr == HR_NONE && !phi)
			key += 1ull << 40;
		cand[nc++] = al_cand{ v, key, hr };
	};
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_h_phi; i++)
		add(f.seq[i] * 2, true);
	for (u32 k = 0; k < A.lv[b].n; k++)
		add(lv[A.lv[b].b + k].v, false);
	if (nc > 1 && !(nd == 1 && !back))
		qsort(cand, nc, sizeof(cand[0]), cand_cmp);
	//a loop w/o room for all of it : not what passes through
	if (loop)
	{
		s32 ex[2] = { -64, -64 };
		for (u32 q = 0; q < f.nb; q++)
			if (A.lp.in[q] != NIR_NOBLK && f.rpoi[q] != NIR_NOBLK && aot_in_loop(A.lp, q, b))
				for (u32 k = 0; k < 2; k++)
				{
					const u32 cap = (u32)__builtin_popcountll(A.ok[k]), kept = (u32)__builtin_popcountll(A.ok[k] & kA32.bank[k].callee);
					ex[k] = max(ex[k], (s32)A.pr[q][k] - (s32)cap);
					ex[k] = max(ex[k], (s32)A.pc[q][k] - (s32)kept);
				}
		for (u32 k = nc; k-- > 0;)
		{
			if (cand[k].key < FAR || (cand[k].key >> 40) == 1)
				continue;
			const u32 c = cls_of(f, cand[k].v), bk = kA32.cls[c].bank;
			if (ex[bk] <= 0)
				continue;
			ex[bk] -= kA32.cls[c].units;
			cand[k].hr = 0xFFFF;
		}
		for (u32 k = 0; k < nc; k++)
		{
			const u32 c = cls_of(f, cand[k].v), bk = kA32.cls[c].bank;
			if ((cand[k].key >> 40) != 1 || cand[k].hr == 0xFFFF)
				continue;
			ex[bk] += kA32.cls[c].units;
			if (ex[bk] > 0)
				cand[k].hr = 0xFFFF;
		}
	}
	const u64 none[2] = { 0, 0 };
	A.lock[0] = A.lock[1] = 0;
	//(those that keep their register first , then the others)
	for (u32 q = 0; q < 2; q++)
		for (u32 k = 0; k < nc; k++)
		{
			const u32 v = cand[k].v;
			if (cand[k].hr == 0xFFFF || A.rg[v] != HR_NONE)
				continue;
			u32 hr = cand[k].hr;
			const u32 c = cls_of(f, v);
			u32 want = over(v, A.dcall[b]);
			//(what comes round from behind a call is in a register that calls leave alone : the phi's too , no move)
			if (loop && f.n[v / 2].op == OP_h_phi && A.blk[v / 2] == b)
				for (u32 j = 0; j < x.npred; j++)
					if (const opnd o = list_at(f, pool_idx(f.n[v / 2].a[0]), j); f.rpoi[pr[j]] != NIR_NOBLK && !A.done[pr[j]] && okind(o) == K_VAL && 4 * (u64)A.xw[vx(o)] > A.w[b])
						want = KEEP;
			if (!q)
			{
				if (hr == HR_NONE || hr_cls(hr) != c || too_high(f, v, hr))
					continue;
				bool ok = true;
				for (u64 m = units(hr); m; m &= m - 1)
					ok &= !A.ru[bank(hr)][__builtin_ctzll(m)];
				//(a loop : one its calls and rows leave alone if there is one)
				if (ok && loop && ((want == KEEP && !(units(hr) & kA32.bank[bank(hr)].callee)) || (A.lst[v] == INF && (units(hr) & A.lcl[b][bank(hr)]))))
				{
					const u32 o = pick(f, v, none, want, 0, false);
					ok = o == HR_NONE || (want == KEEP && !(units(o) & kA32.bank[bank(o)].callee)) || (units(o) & A.lcl[b][bank(o)]);
				}
				if (!ok)
					continue;
			}
			else
				hr = pick(f, v, none, want, 0, false);
			if (hr == HR_NONE)
				continue;
			take(v, hr, 0);
		}
	for (u32 k = 0; k < nc; k++)
	{
		const u32 v = cand[k].v, hr = A.rg[v];
		const bool phi = f.n[v / 2].op == OP_h_phi && A.blk[v / 2] == b;
		if (hr == HR_NONE)
			continue;
		if (phi)
		{
			f.hreg[v / 2][0] = (u8)hr;
			A.nm[v] = vop(v);
		}
		else
		{
			opnd nm = 0;
			for (u32 q = 0; q < x.npred && !nm; q++)
				if (f.rpoi[pr[q]] != NIR_NOBLK && A.done[pr[q]])
					if (const al_ent* e = find(A.ext[pr[q]], v); e && e->hr == hr)
						nm = e->nm;
			if (!nm)
			{
				const u32 id = mk(f, OP_h_phi, v, 0, 0, vop(v), hr, NIR_NOGI);
				put_out(id);
				nm = mk_val(id, 0);
			}
			A.nm[v] = nm;
		}
		add_ent(A.ent[b], v, A.nm[v], hr);
		if (loop)
		{
			A.whr[web_of(v)] = (u8)hr;
			for (u64 m = units(hr); m; m &= m - 1)
			{
				A.own[bank(hr)][__builtin_ctzll(m)] = web_of(v) + 1;
				A.ownb[bank(hr)][__builtin_ctzll(m)] = (u16)b;
			}
		}
	}
	//(what comes round goes where the phi is , not where the value it began with waits for the loop's end)
	for (u32 k = 0; k < nc && loop; k++)
		if (const u32 v = cand[k].v, hr = A.rg[v]; hr != HR_NONE && f.n[v / 2].op == OP_h_phi && A.blk[v / 2] == b)
			A.whr[web_of(v)] = (u8)hr;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_h_phi; i++)
	{
		const u32 v = f.seq[i] * 2;
		put_out(v / 2);
		if (A.rg[v] == HR_NONE)
			A.gone[v] = 1;
	}
}

static u32 find_ds(u32 b, u32 v)
{
	for (u32 k = 0; k < A.lv[b].n; k++)
		if (lv[A.lv[b].b + k].v == v)
			return lv[A.lv[b].b + k].ds;
	return pd[v][0];
}
static void walk(nfn& f)
{
	memset(A.lcl, 0, f.nb * sizeof(A.lcl[0]));
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && A.lp.in[b] != NIR_NOBLK; i++)
			if (const u32 op = f.n[f.seq[i]].op; !(hopi(op).hf & HF_CALL))
				for (u32 h = A.lp.in[b]; h != NIR_NOBLK; h = A.lp.up[h])
					for (u32 k = 0; k < 2; k++)
						A.lcl[h][k] |= hop_clob(kA32, op, k);
	for (u32 r = 0; r < f.nrpo && !A.bad && !f.oflow; r++)
	{
		const u32 b = f.rpo[r], beg = blk_beg(f, b), n = blk_lim(f, b) - beg;
		static u32 calls[NIR_MAXN];
		const u32 dc = A.dcall[b];
		dist_blk(f, b, true);
		A.dcall[b] = dc;
		u32 nc = 0, call = INF;
		for (u32 s = 0; s < 2; s++)
			if (const u32 t = f.b[b].succ[s]; t != NIR_NOBLK)
				call = min(call, far(A.dcall[t], n));
		for (u32 i = n; i-- > 0;)
			if (hopi(f.n[f.seq[beg + i]].op).hf & HF_CALL)
				calls[nc++] = i;
		A.b = b;
		A.ncl = A.icl = 0;
		for (u32 i = 0; i < n; i++)
			if (const u32 op = f.n[f.seq[beg + i]].op; !(hopi(op).hf & HF_CALL))
				if (const al_clob c = { i, { hop_clob(kA32, op, 0), hop_clob(kA32, op, 1) } }; c.m[0] | c.m[1])
					clob[A.ncl++] = c;
		A.out[b].b = A.nout;
		head(f, b, r);
		for (u32 i = 0; i < n && !A.bad && !f.oflow; i++)
		{
			const u32 id = f.seq[beg + i];
			while (nc && calls[nc - 1] <= i)
				nc--;
			while (A.icl < A.ncl && clob[A.icl].at < i)
				A.icl++;
			if (f.n[id].op != OP_h_phi)
				node(f, b, i, id, nc ? calls[nc - 1] : call);
		}
		A.out[b].n = A.nout - A.out[b].b;
		//(live out : what a next block has at its head , or a phi of it takes)
		A.ext[b] = al_rng{ A.nent, 0 };
		for (u32 k = 0; k < 2; k++)
			for (u32 u = 0; u < kA32.bank[k].nunits; u++)
				if (const u32 v = A.ru[k][u]; v && (units(A.rg[v - 1]) & ((1ull << u) - 1)) == 0 && left(v - 1))
					add_ent(A.ext[b], v - 1, A.nm[v - 1], A.rg[v - 1]);
		A.done[b] = 1;
	}
	A.ncl = A.icl = 0;
}

//---- the ways between blocks ----
//what a loop's head has in a register and no way back does
static bool thrown(nfn& f)
{
	const u32 n0 = nno;
	for (u32 r = 0; r < f.nrpo && rounds < AL_ROUNDS; r++)
	{
		const u32 b = f.rpo[r];
		if (A.lp.in[b] != b)
			continue;
		for (u32 j = 0; j < A.ent[b].n; j++)
		{
			const u32 v = ent[A.ent[b].b + j].v;
			const bool phi = f.n[v / 2].op == OP_h_phi && A.blk[v / 2] == b;
			if (is_k(f, v) || (phi && find_ds(b, v) < FAR))
				continue;
			bool back = false, in = false;
			for (u32 k = 0; k < f.b[b].npred; k++)
			{
				const u32 p = f.pred[f.b[b].pred_ofs + k];
				if (f.rpoi[p] == NIR_NOBLK || !aot_in_loop(A.lp, p, b))
					continue;
				const opnd o = phi ? list_at(f, pool_idx(f.n[v / 2].a[0]), k) : vop(v);
				back = true;
				in |= okind(o) != K_VAL || is_k(f, vx(o)) || find(A.ext[p], vx(o));
			}
			if (back && !in && nno < AL_MAXNO)
				no_head[nno++] = al_no{ v, b };
		}
	}
	rounds++;
	return nno != n0;
}
struct al_mv
{
	u32 v;//what is there after it
	opnd src;
	u8 to, fr;
};
#define AL_NRING 2//rings in one another w/ slots of their own , then the one of a register lent
//stay : registers of the next block's that are right already
static void moves(nfn& f, al_mv* m, u32 n, u64* stay, u32 deep = 0)
{
	while (n)
	{
		bool any = false;
		for (u32 k = 0; k < n;)
		{
			bool busy = false;
			for (u32 j = 0; j < n; j++)
				busy |= j != k && bank(m[j].fr) == bank(m[k].to) && (units(m[j].fr) & units(m[k].to));
			if (busy)
			{
				k++;
				continue;
			}
			put_out(mk(f, OP_h_copy, m[k].v, m[k].src, 0, vop(m[k].v), m[k].to, NIR_NOGI));
			stay[bank(m[k].to)] |= units(m[k].to);
			m[k] = m[--n];
			any = true;
		}
		if (any || !n)
			continue;
		//a ring : one that is in another's way (the first ones may only wait for it) waits in a register nobody wants
		for (u32 k = 0, in = 0; k < n && !in; k++)
		{
			for (u32 j = 0; j < n; j++)
				in |= j != k && bank(m[k].fr) == bank(m[j].to) && (units(m[k].fr) & units(m[j].to));
			if (in)
				std::swap(m[0], m[k]);
		}
		{
			const u32 c = hr_cls(m[0].fr), bk = bank(m[0].fr);
			u64 no = stay[bk];
			for (u32 k = 0; k < n; k++)
				no |= (bank(m[k].fr) == bk ? units(m[k].fr) : 0) | (bank(m[k].to) == bk ? units(m[k].to) : 0);
			u32 t = HR_NONE;
			for (u32 r = 0; r < kA32.cls[c].nregs && t == HR_NONE; r++)
				if (const u64 u = units(mk_hr(c, r)); !(u & (no | ~A.ok[bk])) && !(u & kA32.bank[bk].callee & ~A.used[bk]))
					t = mk_hr(c, r);
			if (t != HR_NONE)
			{
				const u32 id = mk(f, OP_h_copy, m[0].v, m[0].src, 0, vop(m[0].v), t, NIR_NOGI);
				put_out(id);
				m[0].src = mk_val(id, 0);
				m[0].fr = (u8)t;
				continue;
			}
		}
		if (deep >= AL_NRING)
			return give_up("rings of moves");
		//or in memory
		const u32 s = mk(f, OP_h_spill, m[0].v, mk_imm(0), m[0].src, vop(m[0].v), 0, NIR_NOGI);
		put_out(s);
		const al_mv x = m[0];
		m[0] = m[--n];
		//(what waited for its register goes on)
		moves(f, m, n, stay, deep + 1);
		const u32 l = mk(f, OP_h_fill, x.v, mk_imm(0), 0, vop(x.v), x.to, NIR_NOGI);
		put_out(l);
		add_fix(s, NV + deep);
		add_fix(l, NV + deep);
		A.ring = max(A.ring, deep + 1);
		return;
	}
}
//the k-th way into b : its nodes at outv[] from the return on
static void edge(nfn& f, u32 b, u32 k)
{
	const u32 p = f.pred[f.b[b].pred_ofs + k];
	static al_mv m[128];
	static al_ent late[128];
	u32 n = 0, nl = 0;
	auto src = [&](u32 v) -> opnd {
		return f.n[v / 2].op == OP_h_phi && !(f.n[v / 2].fl & NF_RA) && A.blk[v / 2] == b ? list_at(f, pool_idx(f.n[v / 2].a[0]), k) : vop(v);
	};
	//phis in memory : stores of what is in registers here . one that takes what another had before that one is written
	static u32 ms[NIR_MAXPIN + 4 * AL_NS];
	u32 nm0 = 0;
	for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.n[f.seq[i]].op == OP_h_phi; i++)
	{
		const u32 v = f.seq[i] * 2;
		if (f.hreg[v / 2][0] != HR_NONE || !A.need[v])
			continue;
		const opnd o = src(v);
		if (okind(o) == K_VAL && vx(o) == v)
			continue;
		if (nm0 == sizeof(ms) / sizeof(ms[0]))
			return give_up("too many phis in memory");
		ms[nm0++] = v;
	}
	//(what comes from a slot)
	auto mem = [&](u32 v) { return !is_k(f, v) && !find(A.ext[p], v) && !(A.hs[v] && A.cout[p][A.hs[v] - 1] == v + 1); };
	//a register nobody has here nor there , or one lent (out) that waits in memory meanwhile
	auto grab = [&](u32 v, al_ent* out) -> u32 {
		u64 full[2] = { 0, 0 };
		for (u32 j = 0; j < A.ext[p].n; j++)
			full[bank(ent[A.ext[p].b + j].hr)] |= units(ent[A.ext[p].b + j].hr);
		memset(A.ru, 0, sizeof(A.ru));
		A.lock[0] = A.lock[1] = 0;
		*out = al_ent{ 0, 0, 0 };
		u32 hr = pick(f, v, full, 0, 0, false);
		//(of its class , or a wider one it is a part of : a single , d0-d15 all doubles')
		const u32 c = cls_of(f, v);
		for (u32 q = 0; q < 2; q++)
			for (u32 j = 0; j < A.ext[p].n && hr == HR_NONE; j++)
			{
				const al_ent& x = ent[A.ext[p].b + j];
				for (u32 r = 0; r < kA32.cls[c].nregs && hr == HR_NONE; r++)
					if (const u32 h = mk_hr(c, r); q ? bank(h) == bank(x.hr) && !(units(h) & (~units(x.hr) | ~A.ok[bank(h)])) : h == x.hr)
						hr = h;
				if (hr == HR_NONE)
					continue;
				*out = x;
				const u32 s = mk(f, OP_h_spill, x.v, mk_imm(0), x.nm, vop(x.v), 0, NIR_NOGI);
				put_out(s);
				add_fix(s, NV + AL_NRING);
				A.ring = max(A.ring, AL_NRING + 1u);
			}
		if (hr == HR_NONE)
			give_up("a phi in memory w/o a register to move it");
		else
			A.used[bank(hr)] |= units(hr);
		return hr;
	};
	auto back = [&](const al_ent& out) {
		if (!out.nm)
			return;
		const u32 l = mk(f, OP_h_fill, out.v, mk_imm(0), 0, vop(out.v), out.hr, NIR_NOGI);
		put_out(l);
		add_fix(l, NV + AL_NRING);
	};
	//phis here whose value from before is wanted after their slot has the new one : it waits in a slot of its own
	static u32 kept[AL_SLOTS];
	u32 nk = 0;
	auto kept_at = [&](u32 v) {
		u32 q = 0;
		while (q < nk && kept[q] != v)
			q++;
		return q;
	};
	auto keep = [&](u32 v) {
		al_ent out;
		const u32 hr = nk < AL_SLOTS ? grab(v, &out) : (u32)HR_NONE;
		if (hr == HR_NONE)
			return give_up("phis in memory in a ring");
		const u32 id = reload(f, v, A.cout[p], hr, NIR_NOGI, p);
		put_out(id);
		const u32 s = mk(f, OP_h_spill, v, mk_imm(0), mk_val(id, 0), vop(v), 0, NIR_NOGI);
		put_out(s);
		add_fix(s, NV + AL_NRING + 1 + nk);
		kept[nk++] = v;
		A.ring = max(A.ring, AL_NRING + 1u + nk);
		back(out);
	};
	auto load = [&](u32 v, u32 hr) -> u32 {
		const u32 q = kept_at(v);
		if (q == nk)
			return reload(f, v, A.cout[p], hr, NIR_NOGI, p);
		const u32 id = mk(f, OP_h_fill, v, mk_imm(0), 0, vop(v), hr, NIR_NOGI);
		add_fix(id, NV + AL_NRING + 1 + q);
		return id;
	};
	for (u32 j = 0; j < A.ent[b].n; j++)
		if (const opnd o = src(ent[A.ent[b].b + j].v); okind(o) == K_VAL && mem(vx(o)) && kept_at(vx(o)) == nk)
			for (u32 i = 0; i < nm0; i++)
				if (ms[i] == vx(o))
				{
					keep(vx(o));
					break;
				}
	while (nm0 && !A.bad)
	{
		u32 i = 0;
		for (; i < nm0; i++)
		{
			bool read = false;
			for (u32 j = 0; j < nm0; j++)
				read |= j != i && okind(src(ms[j])) == K_VAL && vx(src(ms[j])) == ms[i] && mem(ms[i]) && kept_at(ms[i]) == nk;
			if (!read)
				break;
		}
		if (i == nm0)
		{
			//(a ring)
			keep(ms[0]);
			continue;
		}
		const u32 v = ms[i];
		ms[i] = ms[--nm0];
		const opnd o = src(v);
		const al_ent* e = okind(o) == K_VAL ? find(A.ext[p], vx(o)) : 0;
		opnd nm = e ? e->nm : 0;
		al_ent out = { 0, 0, 0 };
		if (!e)
		{
			const u32 hr = grab(v, &out);
			if (hr == HR_NONE)
				return;
			u32 id;
			if (okind(o) == K_VAL)
				id = load(vx(o), hr);
			else
				id = mk(f, OP_h_const, v, okind(o) == K_POOL && ty_of(f, v) == T_F64 ? o : 0, 0, okind(o) == K_POOL ? (u32)f.pool[pool_idx(o)] : (u32)imm_val(o), hr, NIR_NOGI);
			put_out(id);
			nm = mk_val(id, 0);
		}
		const u32 s = mk(f, OP_h_spill, v, mk_imm(0), nm, vop(v), 0, NIR_NOGI);
		put_out(s);
		add_fix(s, v);
		back(out);
	}
	A.wmem[f.b[b].pred_ofs + k] = A.nout;
	u64 stay[2] = { 0, 0 };
	for (u32 j = 0; j < A.ent[b].n && n < 128; j++)
	{
		const al_ent& t = ent[A.ent[b].b + j];
		const opnd o = src(t.v);
		const al_ent* e = okind(o) == K_VAL ? find(A.ext[p], vx(o)) : 0;
		if (!e)
			late[nl++] = al_ent{ t.v, o, t.hr };
		else if (e->hr != t.hr)
			m[n++] = al_mv{ t.v, e->nm, t.hr, e->hr };
		else
			stay[bank(t.hr)] |= units(t.hr);
	}
	moves(f, m, n, stay);
	for (u32 j = 0; j < nl; j++)
	{
		const opnd o = late[j].nm;
		const u32 v = late[j].v, hr = late[j].hr;
		if (okind(o) == K_VAL)
			put_out(load(vx(o), hr));
		else
			put_out(mk(f, OP_h_const, v, okind(o) == K_POOL && ty_of(f, v) == T_F64 ? o : 0, 0, okind(o) == K_POOL ? (u32)f.pool[pool_idx(o)] : (u32)imm_val(o), hr, NIR_NOGI));
	}
}

//---- memory ----
//who is in a slot in a block , from place to place : read at 2 i , written at 2 i + 1
struct al_seg
{
	u32 v, beg, end, nx;
};
struct al_occ
{
	u32 seg, end;//the first of them + 1 , a phi whose slot is written at its end (+ 1)
};
struct al_last
{
	u32 b, at, nx;
};
static al_occ occ[NIR_MAXB][AL_SLOTS];
static al_seg seg[AL_MAXREC];
static al_last last[AL_MAXREC];//a value's last use in a block it doesn't leave
static u32 lhead[NV], whead[NV], wnext[NV];//a value's list of those + 1 , a web's values + 1
static u32 nseg, nlast;
static u32 put_at[NV];//a store at a block's head instead of the definition : block + 1
//the store of v : at its definition , or at the head of a block all reloads are behind where it is in a register and that runs less
static void place(nfn& f, u32 v, const u32* common)
{
	const u32 d = A.blk[v / 2];
	u32 best = d;
	put_at[v] = 0;
	if (common[v] == NIR_NOBLK || f.n[v / 2].op == OP_h_phi)
		return;
	for (u32 x = common[v]; x != d && x != NIR_NOBLK; x = f.idom[x])
		if (A.w[x] < A.w[best] && find(A.ent[x], v))
			best = x;
	put_at[v] = best == d ? 0 : best + 1;
}
//a moved one's value
static u32 org(const nfn& f, u32 v)
{
	return (f.n[v / 2].fl & NF_RA) && f.n[v / 2].op != OP_h_const ? vx((opnd)f.aux[v / 2]) : v;
}
//where each value ends in the blocks it ends in
static bool lasts(nfn& f)
{
	nlast = 0;
	for (u32 i = 0; i < f.nseq; i++)
		lhead[f.seq[i] * 2] = lhead[f.seq[i] * 2 + 1] = 0;
	A.cur++;
	bool ok = true;
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 b = f.rpo[r], beg = blk_beg(f, b);
		auto see = [&](u32 v, u32 at) {
			if (!A.need[v] || (lhead[v] && last[lhead[v] - 1].b == b))
				return;
			if (nlast >= AL_MAXREC)
			{
				ok = false;
				return;
			}
			last[nlast] = al_last{ b, at, lhead[v] };
			lhead[v] = ++nlast;
		};
		for (u32 x = 0; x < 2; x++)
			if (const u32 t = f.b[b].succ[x]; t != NIR_NOBLK)
			{
				for (u32 k = 0; k < A.lv[t].n; k++)
					see(lv[A.lv[t].b + k].v, INF);
				for (u32 k = 0; k < f.b[t].npred; k++)
					if (f.pred[f.b[t].pred_ofs + k] == b)
						for (u32 i = blk_beg(f, t); i < blk_lim(f, t) && f.n[f.seq[i]].op == OP_h_phi; i++)
							if (const opnd o = list_at(f, pool_idx(f.n[f.seq[i]].a[0]), k); okind(o) == K_VAL)
								see(vx(o), INF);
			}
		for (u32 i = blk_lim(f, b); i-- > beg;)
		{
			const u32 id = f.seq[i];
			if (f.n[id].op == OP_h_phi)
				break;
			for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
				if (a_reg(f, f.n[id], k))
					see(org(f, vx(f.n[id].a[k])), 2 * (i - beg) + 1);
			nir_lists(f, id, [&](opnd& o) {
				if (okind(o) == K_VAL)
					see(vx(o), 2 * (i - beg) + 1);
			});
		}
	}
	return ok;
}
//few : those that need one of the first come first
static bool slots(nfn& f, bool few)
{
	memset(A.slot, 0xFF, f.nn * 2 * sizeof(A.slot[0]));
	memset(occ, 0, f.nb * sizeof(occ[0]));
	nseg = 0;
	memset(whead, 0, f.nn * 2 * sizeof(whead[0]));
	if (!lasts(f))
		return false;
	u32 top = 0;
	//(o is what phi p takes from b)
	auto takes = [&](u32 p, u32 o, u32 b) {
		const irb& d = f.b[A.blk[p / 2]];
		const u32 l = pool_idx(f.n[p / 2].a[0]);
		bool ok = true;
		for (u32 k = 0; k < d.npred && ok; k++)
			if (f.pred[d.pred_ofs + k] == b)
			{
				const opnd x = list_at(f, l, k);
				ok = okind(x) == K_VAL && vx(x) == o;
			}
		return ok;
	};
	//a phi's slot is written at the ends of the blocks before : nothing else may be there still , but what it takes
	//fn(block , from , to) where v's slot is v's
	auto each = [&](u32 v, auto fn) {
		const u32 d = A.blk[v / 2], at = f.n[v / 2].op == OP_h_phi || is_live(v, d) ? 0 : 2u * A.pl[v / 2] + 1;
		//(made , then never read : its store all the same)
		u32 e = at + 1;
		bool ok = true;
		for (u32 k = lhead[v]; k && ok; k = last[k - 1].nx)
			if (last[k - 1].b == d)
				e = max(last[k - 1].at, at + 1);
			else
				ok = fn(last[k - 1].b, 0u, last[k - 1].at);
		return ok && fn(d, at, e);
	};
	auto fits = [&](u32 v, u32 s) {
		bool ok = each(v, [&](u32 b, u32 beg, u32 end) {
			const al_occ& o = occ[b][s];
			for (u32 x = o.seg; x; x = seg[x - 1].nx)
				if (seg[x - 1].end > beg && end > seg[x - 1].beg)
					return false;
			return end != INF || !o.end || o.end == v + 1 || takes(o.end - 1, v, b);
		});
		const irb& d = f.b[A.blk[v / 2]];
		for (u32 k = 0; k < d.npred && ok && f.n[v / 2].op == OP_h_phi; k++)
		{
			const al_occ& o = occ[f.pred[d.pred_ofs + k]][s];
			for (u32 x = o.seg; x && ok; x = seg[x - 1].nx)
				ok = seg[x - 1].end != INF || takes(v, seg[x - 1].v, f.pred[d.pred_ofs + k]);
			ok &= !o.end || o.end == v + 1;
		}
		return ok;
	};
	auto put = [&](u32 v, u32 s) {
		each(v, [&](u32 b, u32 beg, u32 end) {
			if (nseg >= AL_MAXREC)
				return false;
			seg[nseg] = al_seg{ v, beg, end, occ[b][s].seg };
			occ[b][s].seg = ++nseg;
			return true;
		});
		const irb& d = f.b[A.blk[v / 2]];
		for (u32 k = 0; k < d.npred && f.n[v / 2].op == OP_h_phi; k++)
			occ[f.pred[d.pred_ofs + k]][s].end = v + 1;
		A.slot[v] = (s16)s;
		top = max(top, s + 1);
	};
	//(those a map names in a byte)
	static u8 byte[NV];
	for (u32 i = 0; i < f.nseq; i++)
		byte[f.seq[i] * 2] = byte[f.seq[i] * 2 + 1] = 0;
	for (u32 i = 0; i < A.npat; i++)
	{
		const u64 w = f.pool[pat[i] & ~PAT_2ND];
		byte[(u32)(w >> 40) - 1] |= (pat[i] & PAT_2ND) || sm_kind(w & ((1ull << 40) - 1)) != SMK_SPILL;
	}
	//those phis tie together : one slot for as many as can be , by what their stores and loads would run
	static u32 ord[NV];
	static u64 wt[NV];
	u32 no = 0;
	for (u32 r = 0; r < f.nrpo; r++)
		for (u32 i = blk_beg(f, f.rpo[r]); i < blk_lim(f, f.rpo[r]); i++)
			for (u32 k = 0; k < kOps[f.n[f.seq[i]].op].nr; k++)
				if (const u32 v = f.seq[i] * 2 + k; A.need[v])
				{
					const u32 w = web_of(v);
					//(w may be a value of a block no way goes to)
					if (!whead[w])
						ord[no++] = w;
					wnext[v] = whead[w];
					whead[w] = v + 1;
				}
	for (u32 i = 0; i < no; i++)
	{
		u64 t = 0;
		for (u32 x = whead[ord[i]]; x; x = wnext[x - 1])
			t += (f.n[(x - 1) / 2].op == OP_h_phi ? A.w[A.blk[(x - 1) / 2]] : 0) + ((u64)(few && byte[x - 1]) << 40);
		wt[ord[i]] = t;
	}
	std::stable_sort(ord, ord + no, [&](u32 x, u32 y) { return wt[x] > wt[y]; });
	for (u32 i = 0; i < no; i++)
		for (bool any = true; any;)
		{
			any = false;
			u64 bw = 0;
			u32 best = 0;
			for (u32 s = 0; s < min(top + 1, (u32)AL_SLOTS); s++)
			{
				u64 t = 0, all = 0;
				for (u32 x = whead[ord[i]]; x; x = wnext[x - 1])
					if (const u32 v = x - 1; A.slot[v] < 0)
					{
						const u64 w = 1 + (u64)A.w[A.blk[v / 2]] * 2;
						all += w;
						t += s < (byte[v] ? SM_NSPILL : AL_SLOTS) && fits(v, s) ? w : 0;
					}
				if (t > bw)
				{
					bw = t;
					best = s;
				}
				if (t == all)
					break;
			}
			for (u32 x = whead[ord[i]]; x; x = wnext[x - 1])
				if (const u32 v = x - 1; A.slot[v] < 0)
				{
					//(another of them may be there by now)
					if (bw && best < (byte[v] ? SM_NSPILL : AL_SLOTS) && fits(v, best))
						put(v, best);
					else
						any = true;
				}
			if (any && !bw)
				return false;
		}
	if (nseg >= AL_MAXREC)
		return false;
	const u32 r0 = top;
	top += A.ring;
	if (top > AL_SLOTS)
		return false;
	for (u32 i = 0; i < A.nfix; i++)
		f.n[fix[i].id].a[0] = mk_imm(fix[i].v >= NV ? (s32)(r0 + fix[i].v - NV) : A.slot[fix[i].v]);
	for (u32 i = 0; i < A.npat; i++)
	{
		const bool snd = (pat[i] & PAT_2ND) != 0;
		u64& w = f.pool[pat[i] & ~PAT_2ND];
		const u32 s = (u32)A.slot[(u32)(w >> 40) - 1];
		w &= (1ull << 40) - 1;
		(snd ? f.pool[(pat[i] & ~PAT_2ND) - 1] : w) |= snd ? sm_sph(s) << 8 : sm_kind(w) == SMK_SPILL ? s
		                                                                                              : sm_sph(s);
	}
	f.nspill = (u16)top;
	return true;
}

//---- the pass ----
u32 alloc_kept[2] = { 6, 8 };//registers calls leave alone it may take : general ones , doubles
static void setup(nfn& f)
{
	const u32 nv = f.nn * 2;
	A.nent = A.nout = A.nfix = A.nuse = A.npat = A.ring = A.nrec = 0;
	A.bad = false;
	A.mcur = A.cur = 0;
	memset(A.done, 0, f.nb);
	memset(A.way, 0, f.npred * sizeof(A.way[0]));
	memset(A.maps, 0xFF, sizeof(A.maps));
	A.used[0] = A.used[1] = 0;
	for (u32 k = 0; k < 2; k++)
	{
		const hbank& b = kA32.bank[k];
		A.ok[k] = b.alloc & ~b.callee;
		u32 n = 0;
		for (u32 u = 0; u < b.nunits; u += k ? 2 : 1)
			if (((b.callee >> u) & 1) && n++ < alloc_kept[k])
				A.ok[k] |= (k ? 3ull : 1ull) << u;
		//(tests : few of them)
		n = 0;
		for (u32 u = 0; u < b.nunits && alloc_k[k]; u++)
			if (((A.ok[k] >> u) & 1) && n++ >= alloc_k[k])
				A.ok[k] &= ~(1ull << u);
	}
	for (u32 b = 0; b < f.nb; b++)
	{
		A.from[b] = (u16)b;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			A.blk[f.seq[i]] = (u16)b;
			A.pl[f.seq[i]] = (u16)(i - blk_beg(f, b));
		}
	}
	//(the nodes made here are values of nobody's)
	memset(A.stamp, 0, nv * 4);
	memset(A.mst, 0, nv * 4);
	memset(A.need, 0, nv);
	memset(A.gone, 0, nv);
	memset(A.rg, HR_NONE, nv);
	memset(A.hint, HR_NONE, nv);
	memset(A.whr, HR_NONE, nv);
	memset(A.xw, 0, nv * 4);
	memset(A.own, 0, sizeof(A.own));
}
//a map's compare reads its operands from registers or slots
static void eager(nfn& f)
{
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 l = f.vmap[f.seq[i]]; l != NIR_NOSMAP)
			for (u32 j = 0; j < list_len(f, l); j++)
				if (vm_words(vm_kind(f.pool[l + 1 + j])) == 2)
				{
					for (u32 q = 0; q < 2; q++)
						if (const opnd o = (opnd)f.pool[l + 1 + j + q]; okind(o) == K_VAL)
							A.lazy[vx(o)] = 0;
					j++;
				}
}
static void edges(nfn& f)
{
	//(a reload may want the slot of a phi whose ways are done : again)
	for (u32 last = ~0u, k0 = A.nout, x0 = A.nfix, u0 = A.nuse, n0 = f.nn; !A.bad && !f.oflow;)
	{
		u32 n = 0;
		f.nn = n0;
		A.nout = k0;
		A.nfix = x0;
		A.nuse = u0;
		for (u32 r = 0; r < f.nrpo && !A.bad && !f.oflow; r++)
			for (u32 b = f.rpo[r], k = 0; k < f.b[b].npred; k++)
			{
				al_rng& w = A.way[f.b[b].pred_ofs + k];
				w = al_rng{ A.nout, 0 };
				const u32 p = f.pred[f.b[b].pred_ofs + k];
				bool twice = false;
				for (u32 j = 0; j < k; j++)
					twice |= f.pred[f.b[b].pred_ofs + j] == p;
				if (f.rpoi[p] == NIR_NOBLK || twice)
					continue;
				edge(f, b, k);
				w.n = A.nout - w.b;
			}
		for (u32 i = 0; i < f.nseq; i++)
			n += f.n[f.seq[i]].op == OP_h_phi && A.need[f.seq[i] * 2];
		if (n == last)
			break;
		last = n;
	}
}
//phis in memory of what is in their slot already : what was loaded to be stored there again , registers lent for that
static void same_slot(nfn& f)
{
	const s32 ring = f.nspill - (s32)A.ring;
	for (u32 w = 0; w < f.npred; w++)
	{
		al_rng& x = A.way[w];
		if (!x.n)
			continue;
		const u32 e = A.wmem[w];
		u32 n = x.b;
		for (u32 i = x.b; i < x.b + x.n; i++)
		{
			const u32 id = outv[i];
			if (n > x.b && i < e && (f.n[id].op == OP_h_spill || f.n[id].op == OP_h_fill))
			{
				const u32 q = outv[n - 1], s = f.n[id].op == OP_h_spill;
				const bool pair = f.n[q].op == (s ? OP_h_fill : OP_h_spill) && f.n[q].a[0] == f.n[id].a[0];
				const u32 fl = s ? q : id, st = s ? id : q;
				if (pair && (s || (imm_val(f.n[id].a[0]) >= ring && imm_val(f.n[id].a[0]) <= ring + AL_NRING)) && f.hreg[fl][0] == f.hreg[val_id(f.n[st].a[1])][val_res(f.n[st].a[1])])
				{
					n--;
					continue;
				}
			}
			outv[n++] = (u16)id;
		}
		x.n = n - x.b;
	}
}
static void store(nfn& f, u32 v, opnd nm)
{
	const u32 s = nb_add(f, OP_h_spill, (u8)ty_of(f, v), mk_imm(A.slot[v]), nm, 0, vop(v), NIR_NOGI);
	f.n[s].fl |= NF_RA;
}
//the nodes of a way out of p that goes on elsewhere too stand in front of p's branch instead of in a block of their own (a loop's way
//around : a branch less) : what they write is nobody's on the other way , and that one runs so much less that it can have them too
static bool in_front(const nfn& f, u32 p, u32 t, const al_rng& w)
{
	const u32 o = f.b[p].succ[f.b[p].succ[0] == t];
	if (f.n[outv[A.out[p].b + A.out[p].n - 1]].op != OP_a32_bcc || (u64)w.n * A.w[o] >= A.w[p])
		return false;
	auto hurts = [&](u32 v) {
		const al_ent* e = find(A.ext[p], v);
		for (u32 j = 0; j < w.n; j++)
		{
			const irn& n = f.n[outv[w.b + j]];
			const u32 hr = f.hreg[outv[w.b + j]][0];
			if (n.op == OP_h_spill ? A.need[v] && imm_val(n.a[0]) == A.slot[v] : e && bank(e->hr) == bank(hr) && (units(e->hr) & units(hr)))
				return true;
		}
		return false;
	};
	for (u32 k = 0; k < A.lv[o].n; k++)
		if (hurts(lv[A.lv[o].b + k].v))
			return false;
	for (u32 k = 0; k < f.b[o].npred; k++)
		if (f.pred[f.b[o].pred_ofs + k] == p)
			for (u32 i = blk_beg(f, o); i < blk_lim(f, o) && f.n[f.seq[i]].op == OP_h_phi; i++)
				if (const opnd x = list_at(f, pool_idx(f.n[f.seq[i]].a[0]), k); okind(x) == K_VAL && hurts(vx(x)))
					return false;
	return true;
}
static void lay(nfn& f)
{
	static al_use at[NIR_MAXN];//stores at heads
	static u16 front[NIR_MAXB];//the way (as f.pred) in front of its branch
	u32 nat = 0;
	const u32 nb = f.nb;
	memset(front, 0xFF, nb * sizeof(front[0]));
	for (u32 t = 0; t < nb; t++)
		for (u32 k = 0; k < f.b[t].npred && f.rpoi[t] != NIR_NOBLK && f.b[t].npred > 1; k++)
		{
			const u32 q = f.b[t].pred_ofs + k, p = f.pred[q];
			if (A.way[q].n && f.b[p].succ[1] != NIR_NOBLK && f.b[p].succ[0] != f.b[p].succ[1] && front[p] == 0xFFFF && in_front(f, p, t, A.way[q]))
				front[p] = (u16)q;
		}
	for (u32 i = 0; i < f.nseq; i++)
		for (u32 r = 0; r < kOps[f.n[f.seq[i]].op].nr; r++)
			if (const u32 v = f.seq[i] * 2 + r; A.need[v] && put_at[v] && nat < NIR_MAXN)
				at[nat++] = al_use{ v, put_at[v] - 1 };
	nb_begin(f);
	for (u32 b = 0; b < nb && !f.oflow; b++)
	{
		nb_at(f, (u16)b);
		if (f.rpoi[b] == NIR_NOBLK)
		{
			nb_add(f, OP_h_br, T_NONE, mk_blk(b), 0, 0, 0, NIR_NOGI);
			continue;
		}
		const irb& x = f.b[b];
		const al_rng o = A.out[b];
		u32 i = 0;
		for (; i < o.n && f.n[outv[o.b + i]].op == OP_h_phi; i++)
			nb_keep(f, outv[o.b + i]);
		//the only way in , from a block that goes on elsewhere too
		if (x.npred == 1)
		{
			const u32 p = f.pred[x.pred_ofs];
			if (f.b[p].succ[1] != NIR_NOBLK && f.b[p].succ[0] != f.b[p].succ[1])
				for (u32 k = 0; k < A.way[x.pred_ofs].n; k++)
					nb_keep(f, outv[A.way[x.pred_ofs].b + k]);
		}
		for (u32 k = 0; k < i; k++)
			if (const u32 id = outv[o.b + k]; !(f.n[id].fl & NF_RA) && A.need[id * 2] && f.hreg[id][0] != HR_NONE)
				store(f, id * 2, mk_val(id, 0));
		for (u32 k = 0; k < nat; k++)
			if (at[k].b == b)
				store(f, at[k].v, find(A.ent[b], at[k].v)->nm);
		for (u32 g0 = i; i < o.n; i++)
		{
			const u32 id = outv[o.b + i];
			//the only way out
			if (i + 1 == o.n && x.succ[0] != NIR_NOBLK && (x.succ[1] == NIR_NOBLK || x.succ[0] == x.succ[1]))
				for (u32 t = x.succ[0], k = 0; k < f.b[t].npred; k++)
					if (f.pred[f.b[t].pred_ofs + k] == b)
						for (u32 j = 0; j < A.way[f.b[t].pred_ofs + k].n; j++)
							nb_keep(f, outv[A.way[f.b[t].pred_ofs + k].b + j]);
			if (i + 1 == o.n && front[b] != 0xFFFF)
				for (u32 j = 0; j < A.way[front[b]].n; j++)
					nb_keep(f, outv[A.way[front[b]].b + j]);
			nb_keep(f, (u16)id);
			g0 = i && f.n[id].op == OP_h_cvget && f.n[outv[o.b + i - 1]].op == OP_h_cvget ? g0 : i;
			//(places come one after the other)
			if (f.n[id].op == OP_h_cvget && i + 1 < o.n && f.n[outv[o.b + i + 1]].op == OP_h_cvget)
				continue;
			for (u32 k = g0; k <= i; k++)
				for (u32 q = outv[o.b + k], r = 0; r < kOps[f.n[q].op].nr && !(f.n[q].fl & NF_RA); r++)
					if (A.need[q * 2 + r] && !put_at[q * 2 + r])
						store(f, q * 2 + r, mk_val(q, r));
		}
	}
	//the others : a block of their own
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
		for (u32 t = f.rpo[r], k = 0; k < f.b[t].npred && !f.oflow; k++)
		{
			const al_rng w = A.way[f.b[t].pred_ofs + k];
			const u32 p = f.pred[f.b[t].pred_ofs + k];
			if (!w.n || front[p] == f.b[t].pred_ofs + k || f.b[t].npred == 1 || f.b[p].succ[1] == NIR_NOBLK || f.b[p].succ[0] == f.b[p].succ[1])
				continue;
			const u32 at = nir_blk(f, 0);
			if (f.oflow)
				return;
			irn& tm = f.n[outv[A.out[p].b + A.out[p].n - 1]];
			for (u32 j = 0; j < 3; j++)
				if (okind(tm.a[j]) == K_BLK && blk_id(tm.a[j]) == t)
					tm.a[j] = mk_blk(at);
			nb_at(f, (u16)at);
			for (u32 j = 0; j < w.n; j++)
				nb_keep(f, outv[w.b + j]);
			nb_add(f, OP_h_br, T_NONE, mk_blk(t), 0, 0, 0, NIR_NOGI);
		}
	nb_end(f);
	nir_succ_from_terms(f);
}
static void alloc_run(nfn& f, const jit_profile& pf)
{
	const u64 t0 = aot_now();
	cfg_build(f);
	sweep(f);
	if (f.oflow)
		return;
	alloc_st.nodes += f.nseq;
	const u32 n0 = f.nn;
	aot_loops_of(f, A.lp);
	lift_k(f);
	setup(f);
	pins_weights(f, A.w);
	ctx_flow(f);
	eager(f);
	if (!live(f))
		return nir_fail(f, "too many live values");
	dists(f);
	webs(f);
	lows(f);
	walk(f);
	alloc_again = !A.bad && !f.oflow && thrown(f);
	if (alloc_again)
		return nir_fail(f, "loops w/o room");
	edges(f);
	for (u32 i = 0; i < f.nseq; i++)
		if (A.need[f.seq[i] * 2] && A.lazy[f.seq[i] * 2])
			now[f.seq[i]] = 1, alloc_again = true;
	if (alloc_again)
		give_up("loads that can't wait");
	if (!A.bad && !f.oflow)
	{
		static u32 common[NV];
		for (u32 i = 0; i < A.nuse; i++)
			common[use[i].v] = ~0u;
		for (u32 i = 0; i < A.nuse; i++)
		{
			u32 &c = common[use[i].v], x = use[i].b;
			if (c != ~0u)
				while (c != x)
					(f.rpoi[c] > f.rpoi[x] ? c : x) = f.idom[f.rpoi[c] > f.rpoi[x] ? c : x];
			c = x;
		}
		for (u32 i = 0; i < A.nuse; i++)
			place(f, use[i].v, common);
		if (!slots(f, false) && !slots(f, true))
			give_up("out of spill slots");
	}
	if (A.bad)
		return nir_fail(f, "%s", A.why);
	if (f.oflow)
		return;
	same_slot(f);
	lay(f);
	for (u32 i = 0; i < f.nn; i++)
	{
		f.vmap[i] = NIR_NOSMAP;
		if (i >= n0 || f.n[i].op != OP_h_phi)
			continue;
		f.n[i].a[0] = 0;
		const u32 h = A.hs[i * 2];
		f.aux[i] = f.hreg[i][0] != HR_NONE ? 0 : A.need[i * 2]                              ? AL_MEM | (u32)A.slot[i * 2]
		                                         : h && A.cin[A.blk[i]][h - 1] == i * 2 + 1 ? AL_CTX | (h - 1)
		                                                                                    : 0;
	}
	alloc_st.us_alloc += aot_now() - t0;
}
const jit_pass P_alloc = { "alloc", alloc_run, P_HIR | P_SSA, P_RA | P_GRA, P_SSA | P_USES | P_CFG };

//a map's compare , host pointer or sum of a constant (somebody has found out behind P_promote that it is one) : it gets a register
static bool k_first(const nfn& f, u32 at)
{
	return vm_words(vm_kind(f.pool[at])) == 2 && okind((opnd)f.pool[at]) == K_VAL && is_k(f, vx((opnd)f.pool[at]));
}
static void mapk_run(nfn& f, const jit_profile&)
{
	const auto any = [&](u32 id) {
		bool k = false;
		if (const u32 l = f.vmap[id]; l != NIR_NOSMAP)
			for (u32 i = l + 1; i < l + 1 + (u32)f.pool[l]; i += vm_words(vm_kind(f.pool[i])))
				k |= k_first(f, i);
		return k;
	};
	bool on = false;
	for (u32 i = 0; i < f.nseq; i++)
		on |= any(f.seq[i]);
	if (!on)
		return;
	nb_begin(f);
	for (u32 b = 0; b < f.nb; b++)
	{
		nb_at(f, (u16)b);
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			if (any(id))
			{
				const u32 l = f.vmap[id], n = (u32)f.pool[l], at = nir_pool(f, n);
				for (u32 k = 0; k < n; k++)
					nir_pool(f, f.pool[l + 1 + k]);
				if (f.oflow)
					return;
				for (u32 k = at + 1; k < at + 1 + n; k += vm_words(vm_kind(f.pool[k])))
					if (k_first(f, k))
					{
						const u64 e = f.pool[k];
						f.pool[k] = vm_ent(vm_slot(e), vm_kind(e), mk_val(nb_add(f, OP_a32_add, f.n[val_id((opnd)e)].ty, (opnd)e, mk_imm(0), 0, 0, NIR_NOGI), 0));
					}
				f.vmap[id] = (u16)at;
			}
			nb_keep(f, id);
		}
	}
	nb_end(f);
}
const jit_pass P_mapk = { "mapk", mapk_run, P_HIR | P_SSA, 0, P_USES };
