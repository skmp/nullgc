//two singles at once (docs/dynarec/AOT.md , ANP_PAIRS) , in P_share , M , --fp fast : what matrix and vector code does to one float
//after the other neon does to the two of a d register . looked for from the stores up : two of neighbouring words , whose values are
//made alike down to loads of neighbouring words , or by the same float (a scalar lane) . all of it in one block , between two calls
//  what the registers still have to have for somebody else stays a single's row as well : it is worth it if less is left in all
//  order    a pair is loaded where its first word was and stored where its last one was : what is written or read in between has to
//           be somewhere else . the same root and another distance , the own frame , or a test in front of the block (P_share's :
//           a miss leaves there before anything is done) . a float loaded again is the one there is by the same rule
//  devices  they'd see another order . a float's load or store that moves goes to ram (AA_FLOAT_RAM) , a fault there is the end
#include "aot_share.h"
#include "gc/jit/hreg.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32_sel.h"
#include <algorithm>

pr_stats pr_n;
#define PR_MEM 256
#define PR_NODE 512
#define PR_SEED 48
#define PR_NEED 4//tests of one block
#define PR_TEST 5//insns of one
struct pr_mem
{
	opnd root;
	u32 k, at, id;//(at : its place in seq)
	u8 by, cls;
	bool st, fl;//fl : one float
};
enum : u8
{
	PN_LOAD,
	PN_OP,
	PN_PACK
};
struct pr_node
{
	opnd v[2];//(ps0 , ps1)
	opnd s;//PN_OP : the second factor of both , if it is one
	s32 a[3];//PN_OP : nodes , -1 none
	u32 val;//once made , + 1
	u8 k;
	bool on;
};
struct pr_need
{
	opnd r[2];//[0] is loaded , .. [1] what is stored
	u32 lo[2], hi[2];
};
static pr_mem M[PR_MEM];
static pr_node N[PR_NODE];
static struct
{
	u32 m[2], to;//(memory rows . none : two loads whose words are read where they are)
	bool on;
} S[PR_SEED];
static pr_need need[PR_NEED];
static u32 nm, nn, ns, nneed;
static u32 cur, s0, s1;//the block , its part [s0 , s1) of seq
static bool ask, full;//tests may be made ; there was no room for one
static u16 pos[NIR_MAXN], gb[NIR_MAXN], mem[NIR_MAXN], uses[NIR_MAXN], cnt[NIR_MAXN], dup[NIR_MAXN];//(mem dup : + 1)

static bool a_ram(const pr_mem& m)
{
	return m.cls == AMC_STACK || m.cls == AMC_SDA || m.cls == AMC_GLOBAL;
}
static bool in_part(opnd o)
{
	return okind(o) == K_VAL && !val_res(o) && sh.blk[val_id(o)] == cur && pos[val_id(o)] >= s0 && pos[val_id(o)] < s1;
}
//a value at the block's head
static bool early(const nfn& f, opnd o)
{
	return !o || sh.blk[val_id(o)] != cur || f.n[val_id(o)].op == OP_phi;
}
static bool aparts(const nfn& f, const pr_mem& a, const pr_mem& b)
{
	const u32 ak = a.root ? a.k : a.k & 0x3FFFFFFF, bk = b.root ? b.k : b.k & 0x3FFFFFFF;
	if (a.root == b.root)
		return ak - bk >= b.by && bk - ak >= a.by;
	if ((a.cls == AMC_STACK && sh_not_frame(b.cls)) || (b.cls == AMC_STACK && sh_not_frame(a.cls)))
	{
		aot_cur.assumed |= AA_STACK_PRIVATE;
		return true;
	}
	if (!ask || (!a.st && !b.st) || !early(f, a.root) || !early(f, b.root))
		return false;
	const pr_mem* q[2] = { a.st ? &b : &a, a.st ? &a : &b };
	u32 i = 0;
	while (i < nneed && (need[i].r[0] != q[0]->root || need[i].r[1] != q[1]->root))
		i++;
	if (i == PR_NEED)
	{
		full = true;
		return false;
	}
	pr_need& x = need[i];
	for (u32 k = 0; k < 2; k++)
	{
		const u32 lo = q[k]->k, hi = lo + q[k]->by;
		if (i < nneed && ((s32)(hi - x.lo[k]) > 1024 || (s32)(x.hi[k] - lo) > 1024))
			return false;
		x.r[k] = q[k]->root;
		x.lo[k] = i == nneed || (s32)(lo - x.lo[k]) < 0 ? lo : x.lo[k];
		x.hi[k] = i == nneed || (s32)(hi - x.hi[k]) > 0 ? hi : x.hi[k];
	}
	nneed += i == nneed;
	return true;
}
//m can be done where memory row [to] is
static bool moves(const nfn& f, u32 m, u32 to)
{
	const pr_mem& a = M[m];
	for (u32 i = std::min(m, to); i <= std::max(m, to); i++)
		if (i != m && (a.st || M[i].st) && !aparts(f, a, M[i]))
			return false;
	return true;
}
static opnd can(opnd o)
{
	while (in_part(o) && dup[val_id(o)])
		o = mk_val(dup[val_id(o)] - 1u, 0);
	return o;
}
static pr_mem* load_of(const nfn& f, opnd o)
{
	return in_part(o) && f.n[val_id(o)].op == OP_fmld && mem[val_id(o)] ? &M[mem[val_id(o)] - 1] : 0;
}
static bool next_to(const nfn& f, opnd a, opnd b)
{
	const pr_mem *p = load_of(f, a), *q = load_of(f, b);
	return p && q && p->fl && q->fl && p->root == q->root && q->k == p->k + 4 && gb[p->id] == gb[q->id] && moves(f, (u32)(std::max(p, q) - M), (u32)(std::min(p, q) - M));
}
static bool alike(const nfn& f, opnd a, opnd b)
{
	if (!in_part(a) || !in_part(b))
		return false;
	const irn &x = f.n[val_id(a)], &y = f.n[val_id(b)];
	return x.op == y.op && f.aux[val_id(a)] == f.aux[val_id(b)] && (x.op == OP_fs2 || x.op == OP_fs3 || x.op == OP_fs1) && f.aux[val_id(a)] < (x.op == OP_fs3 ? 4 : 3);
}
static u32 score(const nfn& f, opnd a, opnd b)
{
	a = can(a);
	b = can(b);
	return a == b ? 4 : next_to(f, a, b) ? 5
	                    : alike(f, a, b) ? 3
	                                     : 0;
}
static s32 build(const nfn& f, opnd a, opnd b, u32 deep)
{
	a = can(a);
	b = can(b);
	for (u32 i = 0; i < nn; i++)
		if (N[i].v[0] == a && N[i].v[1] == b)
			return (s32)i;
	if (nn == PR_NODE || okind(a) != K_VAL || okind(b) != K_VAL || val_res(a) || val_res(b))
		return -1;
	const u32 id = nn++;
	N[id] = { { a, b }, 0, { -1, -1, -1 }, 0, PN_PACK, false };
	if (next_to(f, a, b))
		N[id].k = PN_LOAD;
	if (a == b || deep > 24 || !alike(f, a, b))
		return (s32)id;
	const irn &x = f.n[val_id(a)], &y = f.n[val_id(b)];
	const u32 na = kOps[x.op].na;
	opnd p[2][3];
	for (u32 k = 0; k < 3; k++)
	{
		p[0][k] = k < na ? can(x.a[k]) : 0;
		p[1][k] = k < na ? can(y.a[k]) : 0;
	}
	const bool mul = x.op == OP_fs3 || (x.op == OP_fs2 && f.aux[val_id(a)] == 2);
	if ((mul || (x.op == OP_fs2 && !f.aux[val_id(a)])) && score(f, p[0][0], p[1][1]) + score(f, p[0][1], p[1][0]) > score(f, p[0][0], p[1][0]) + score(f, p[0][1], p[1][1]))
		std::swap(p[1][0], p[1][1]);
	if (mul && p[0][0] == p[1][0])
		for (u32 k = 0; k < 2; k++)
			std::swap(p[k][0], p[k][1]);
	const bool one = mul && p[0][1] == p[1][1];
	s32 r[3] = { -1, -1, -1 };
	for (u32 k = 0; k < na; k++)
		if (!(k == 1 && one) && (r[k] = build(f, p[0][k], p[1][k], deep + 1)) < 0)
			return (s32)id;
	N[id].k = PN_OP;
	N[id].s = one ? p[0][1] : 0;
	memcpy(N[id].a, r, sizeof(r));
	return (s32)id;
}
static void reach(s32 i)
{
	if (i < 0 || N[i].on)
		return;
	N[i].on = true;
	for (u32 k = 0; k < 3; k++)
		reach(N[i].a[k]);
}
//insns of the part's floats if the seeds that are on are done
static u32 left(const nfn& f, bool dups)
{
	u32 r = 0;
	for (u32 i = 0; i < nn; i++)
		N[i].on = false;
	for (u32 i = 0; i < ns; i++)
		if (S[i].on)
			reach((s32)S[i].to), r += S[i].m[0] != PR_MEM;
	//(a use of a value in here : counted as who has it stays)
	static u8 gone[NIR_MAXN];
	for (u32 i = s0; i < s1; i++)
	{
		cnt[f.seq[i]] = uses[f.seq[i]];
		gone[f.seq[i]] = 0;
	}
	const auto use = [&](opnd o) {
		if (dups)
			o = can(o);
		if (in_part(o))
			cnt[val_id(o)]++;
	};
	for (u32 i = 0; i < ns; i++)
		if (S[i].on && S[i].m[0] != PR_MEM)
			gone[M[S[i].m[0]].id] = gone[M[S[i].m[1]].id] = 1;
	for (u32 i = 0; i < nn; i++)
	{
		const pr_node& n = N[i];
		if (!n.on)
			continue;
		r += n.k == PN_PACK && n.v[0] != n.v[1] ? 2 : 1;
		if (n.k == PN_LOAD)
			gone[val_id(n.v[0])] = gone[val_id(n.v[1])] = 1;
		for (u32 k = 0; k < 2 && n.k == PN_PACK; k++)
			use(n.v[k]);
		if (n.s)
			use(n.s);
	}
	for (u32 i = s1; i-- > s0;)
	{
		const u32 id = f.seq[i];
		const irn& n = f.n[id];
		const op_info& o = kOps[n.op];
		if (gone[id] || (o.nr && (o.fl & OF_PURE) && !cnt[id]) || (n.op == OP_fmld && (!cnt[id] || (dups && dup[id]))))
		{
			if (dups && dup[id] && cnt[id])
				cnt[dup[id] - 1] = (u16)(cnt[dup[id] - 1] + cnt[id]);
			continue;
		}
		r += n.op == OP_fmld || n.op == OP_fmst || n.op == OP_fs1 || n.op == OP_fs2 || n.op == OP_fs3;
		for (u32 k = 0; k < o.na; k++)
			use(n.a[k]);
	}
	return r + (dups ? nneed * PR_TEST : 0);
}
static void ram(nfn& f, const pr_mem& m)
{
	if (a_ram(m) || (f.g[f.gidx[m.id]].gfl & GF_RAN))
		return;
	aot_cur.assumed |= AA_FLOAT_RAM;
	f.g[f.gidx[m.id]].gfl |= GF_SAID | GF_MOVED;
}
static u32 behind(const nfn& f, opnd a, opnd b)
{
	u32 p = 0;
	for (const opnd o : { a, b })
		p = std::max(p, in_part(o) ? pos[val_id(o)] + 1u : s0);
	return f.seq[p];
}
//the pair's node
static opnd make(nfn& f, s32 i)
{
	pr_node& n = N[i];
	if (n.val)
		return mk_val(n.val - 1, 0);
	u32 id;
	if (n.k == PN_LOAD)
	{
		const pr_mem *p = load_of(f, n.v[0]), *q = load_of(f, n.v[1]), *at = std::min(p, q);
		ram(f, *p);
		ram(f, *q);
		f.g[f.gidx[at->id]].gfl |= (f.g[f.gidx[p->id]].gfl | f.g[f.gidx[q->id]].gfl) & (GF_SAID | GF_MOVED);
		id = sh_node(f, OP_fmldp, T_V2F32, sh_sum(f, p->root, p->k + 4, at->id), 0,
		             FMA_TWO | (at == q ? FMA_LOW : 0) | (u32)(f.gidx[at == p ? q->id : p->id] - f.gidx[at->id]), at->id);
		f.gidx[id] = f.gidx[at->id];
		f.vmap[id] = f.vmap[at->id];//(the pipe's position)
		for (u32 h = 0; h < 2; h++)
			sh.rep[val_id(n.v[h])] = mk_val(sh_node(f, OP_fplane, T_F32, mk_val(id, 0), 0, h, at->id), 0);
		pr_n.load++;
	}
	else if (n.k == PN_PACK)
		id = sh_node(f, OP_fppk, T_V2F32, n.v[0], n.v[1], 0, behind(f, n.v[0], n.v[1]));
	else
	{
		const irn x = f.n[val_id(n.v[0])];
		const u32 aux = f.aux[val_id(n.v[0])];
		opnd a[3] = { 0, n.s, 0 };
		for (u32 k = 0; k < 3; k++)
			if (n.a[k] >= 0)
				a[k] = make(f, n.a[k]);
		if (f.oflow)
			return a[0];
		id = sh_node(f, x.op == OP_fs1 ? OP_fp1 : x.op == OP_fs2 ? n.s ? OP_fp2x : OP_fp2
		                                          : n.s          ? OP_fp3x
		                                                         : OP_fp3,
		             T_V2F32, a[0], a[1], aux, behind(f, n.v[0], n.v[1]));
		f.n[id].a[2] = a[2];
		pr_n.op++;
	}
	N[i].val = id + 1;
	return mk_val(id, 0);
}
//everything of the part as it would be , tests or not -> insns less
static s32 plan(const nfn& f, bool tests)
{
	ask = tests;
	full = false;
	nneed = nn = ns = 0;
	for (u32 i = s0; i < s1; i++)
		dup[f.seq[i]] = 0;
	const u32 was = left(f, false);
	//the same word again
	for (u32 i = 0; i < nm; i++)
		for (u32 j = i; j-- > 0 && !M[i].st && M[i].fl && !dup[M[i].id];)
			if (!M[j].st && M[j].fl && !dup[M[j].id] && M[j].root == M[i].root && M[j].k == M[i].k && moves(f, i, j))
				dup[M[i].id] = (u16)(M[j].id + 1);
	for (u32 i = 0; i < nm && ns < PR_SEED; i++)
	{
		//(the lower word of a pair : by twos from the first one there is)
		const auto taken = [&](u32 m) {
			for (u32 k = 0; k < ns; k++)
				if (S[k].m[0] == m || S[k].m[1] == m)
					return true;
			return false;
		};
		const auto at = [&](u32 k) {
			for (u32 j = 0; j < nm; j++)
				if (M[j].st && M[j].fl && M[j].root == M[i].root && M[j].k == k && !taken(j))
					return j;
			return (u32)PR_MEM;
		};
		if (!M[i].st || !M[i].fl || taken(i))
			continue;
		u32 a = i, b;
		for (u32 j; (j = at(M[a].k - 4)) != PR_MEM && M[i].k - M[a].k < 64;)
			a = j;
		for (; (b = at(M[a].k + 4)) != PR_MEM && ns < PR_SEED;)
		{
			const u32 t = moves(f, std::min(a, b), std::max(a, b)) ? (u32)build(f, f.n[M[a].id].a[1], f.n[M[b].id].a[1], 0) : ~0u;
			if (t != ~0u && N[t].k != PN_PACK)
				S[ns++] = { { a, b }, t, true };
			if ((a = at(M[b].k + 4)) == PR_MEM)
				break;
		}
	}
	//what is left : floats that are only calculated with , where they are (one that is moved is a word , P_bits and P_copies)
	static u8 other[NIR_MAXN];
	for (u32 i = s0; i < s1; i++)
		other[f.seq[i]] = uses[f.seq[i]] != 0;
	for (u32 i = s0; i < s1; i++)
	{
		const irn& n = f.n[f.seq[i]];
		const bool in = n.op == OP_fs2 || n.op == OP_fs3 || n.op == OP_fscmp || n.op == OP_fcvt_sd || (n.op == OP_fs1 && f.aux[f.seq[i]] < 3);
		for (u32 k = 0; k < kOps[n.op].na; k++)
			if (const opnd o = can(n.a[k]); in_part(o))
				other[val_id(o)] |= !in || (n.op == OP_fs3 && k == 2);
	}
	for (u32 i = 0; i < ns; i++)
		reach((s32)S[i].to);
	const auto in = [&](opnd v) {
		for (u32 k = 0; k < nn; k++)
			if (N[k].on && N[k].k == PN_LOAD && (N[k].v[0] == v || N[k].v[1] == v))
				return true;
		return false;
	};
	for (u32 i = 0; i < nm; i++)
		for (u32 j = 0; j < nm && ns < PR_SEED && nn < PR_NODE; j++)
			if (const opnd a = mk_val(M[i].id, 0), b = mk_val(M[j].id, 0); M[i].root == M[j].root && M[j].k == M[i].k + 4 && !dup[M[i].id] && !dup[M[j].id] && !other[M[i].id] && !other[M[j].id] && !in(a) && !in(b) && next_to(f, a, b))
			{
				S[ns] = { { PR_MEM, PR_MEM }, (u32)build(f, a, b, 0), true };
				reach((s32)S[ns++].to);
			}
	u32 now = left(f, true);
	for (bool ch = ns != 0; ch;)
	{
		ch = false;
		for (u32 i = 0; i < ns; i++)
			if (S[i].on)
			{
				S[i].on = false;
				const u32 c = left(f, true);
				S[i].on = c >= now;
				ch |= c < now;
				now = std::min(now, c);
			}
	}
	for (u32 i = 0; i < ns; i++)
		if (S[i].on)
			return full ? 0 : (s32)(was - left(f, true));
	return 0;
}
//nothing goes by twos here : a float there is already isn't loaded again (lfs and psq_l of one word) . one that is moved is a word
static void again(nfn& f)
{
	plan(f, false);
	static u8 word[NIR_MAXN];
	for (u32 i = s0; i < s1; i++)
		word[f.seq[i]] = uses[f.seq[i]] != 0;
	for (u32 i = s0; i < s1; i++)
	{
		const irn& n = f.n[f.seq[i]];
		for (u32 k = 0; k < kOps[n.op].na && (n.op == OP_fsbits || n.op == OP_fmst); k++)
			if (in_part(n.a[k]))
				word[val_id(n.a[k])] = 1;
	}
	for (u32 i = s0; i < s1; i++)
		if (const u32 id = f.seq[i]; dup[id] && !word[id] && !word[dup[id] - 1])
		{
			ram(f, M[mem[id] - 1]);
			ram(f, M[mem[dup[id] - 1] - 1]);
			sh.rep[id] = mk_val(dup[id] - 1u, 0);
			sh.chg = true;
			pr_n.again++;
		}
}
static void part(nfn& f, bool head)
{
	nm = 0;
	for (u32 i = s0; i < s1; i++)
	{
		const u32 id = f.seq[i], op = f.n[id].op, gi = f.gidx[id];
		u32 by, k;
		bool st;
		mem[id] = 0;
		if (!sh_acc(op, &by, &st))
			continue;
		if (nm == PR_MEM)
			return;
		const opnd root = sh_root(f, f.n[id].a[0], &k);
		const u32 c = sh_cls(f, id);
		M[nm] = { root, k - (by == 8 ? 4 : 0), i, id, (u8)by, (u8)c, st, (op == OP_fmld || op == OP_fmst) && c != AMC_MMIO && c != AMC_GPIPE && gi < f.ng && !hint_has(f.g[gi].gpc, HINT_SLOWMEM) && !hint_has(f.g[gi].gpc, HINT_GP) };
		M[nm].fl &= a_ram(M[nm]) || (gi < f.ng && (f.g[gi].gfl & GF_RAN)) || (aot_cur.p->cfg->assume & AA_FLOAT_RAM);
		mem[id] = (u16)++nm;
	}
	//how often it is wanted by who isn't in here
	for (u32 i = s0; i < s1; i++)
		for (u32 k = 0; k < kOps[f.n[f.seq[i]].op].na; k++)
			if (const opnd o = f.n[f.seq[i]].a[k]; in_part(o))
				uses[val_id(o)]--;
	const s32 a = plan(f, false), t = head ? plan(f, true) : 0, b = sh_room(nneed) ? t : 0;
	if (a <= 0 && b <= 0)
	{
		if (!(aot_cur.nopass & ANP_AGAIN))
			again(f);
		return;
	}
	if (a >= b)
		plan(f, false);
	for (u32 i = s0; i < s1; i++)
		if (const u32 id = f.seq[i]; dup[id])
		{
			ram(f, M[mem[id] - 1]);
			ram(f, M[mem[dup[id] - 1] - 1]);
			sh.rep[id] = mk_val(dup[id] - 1u, 0);
			pr_n.again++;
		}
	for (u32 i = 0; i < ns && !f.oflow; i++)
	{
		if (S[i].on && S[i].m[0] == PR_MEM)
			make(f, (s32)S[i].to);
		if (!S[i].on || S[i].m[0] == PR_MEM)
			continue;
		const pr_mem &p = M[S[i].m[0]], &q = M[S[i].m[1]], &at = p.at > q.at ? p : q;
		const opnd v = make(f, (s32)S[i].to);
		if (f.oflow)
			return;
		//(the lower one is written first)
		if (q.at - p.at != 1)
		{
			ram(f, p);
			ram(f, q);
		}
		const u32 id = sh_node(f, OP_fmstp, T_NONE, sh_sum(f, p.root, p.k + 4, at.id), v, 0, at.id);
		f.gidx[id] = f.gidx[at.id];
		f.vmap[id] = f.vmap[at.id];
		sh.rep[p.id] = sh.rep[q.id] = mk_imm(0);
		pr_n.store++;
	}
	for (u32 i = 0; i < nneed; i++)
		sh_apart(cur, need[i].r[0], need[i].lo[0], need[i].hi[0] - need[i].lo[0], need[i].r[1], need[i].lo[1], need[i].hi[1] - need[i].lo[1]);
}
void pr_values(nfn& f)
{
	memset(uses, 0, f.nn * sizeof(uses[0]));
	const auto use = [&](opnd o) {
		if (okind(o) == K_VAL && uses[val_id(o)] < 0xFFF)
			uses[val_id(o)]++;
	};
	u16 g = 0;//(guest blocks)
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i];
		pos[id] = (u16)i;
		gb[id] = g = (u16)(g + (f.n[id].op == OP_gchg));
		for (u32 k = 0; k < kOps[f.n[id].op].na; k++)
			use(f.n[id].a[k]);
		nir_lists(f, id, [&](opnd& o) { use(o); });
	}
	for (u32 r = 0; r < f.nrpo && !f.oflow; r++)
	{
		cur = f.rpo[r];
		u32 i = blk_beg(f, cur);
		const u32 e = blk_lim(f, cur) - 1;
		while (i < e && f.n[f.seq[i]].op == OP_phi)
			i++;
		bool head = f.n[f.seq[i]].op == OP_gblk && f.gidx[f.seq[i]] < f.ng && (!f.lzg || f.lzg[f.gidx[f.seq[i]]] == NIR_NOSMAP);
		for (s0 = i + (f.n[f.seq[i]].op == OP_gblk); s0 < e && !f.oflow; s0 = s1 + 1)
		{
			for (s1 = s0; s1 < e; s1++)
			{
				const u32 op = f.n[f.seq[s1]].op, fl = kOps[op].fl;
				u32 by;
				bool st;
				if (op == OP_gblk || (!sh_acc(op, &by, &st) && op != OP_gchg && op != OP_gp_w8 && op != OP_gp_w16 && op != OP_gp_w32 && op != OP_st_slot && (fl & (OF_CALL | OF_MEMW | OF_SLOTW | OF_TRAP | OF_SYNC | OF_EXIT))))
					break;
			}
			if (s1 - s0 > 3)
				part(f, head);
			head = false;
		}
	}
}
