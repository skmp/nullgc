//whole functions (NGC_AOT , docs/dynarec/AOT.md) : guest slot sets , effect records , the arena's compaction
#include "nir.h"
#include <type_traits>
#if NGC_AOT
static const char* const amc_names[AMC_COUNT] = { "stack", "sda", "global", "mmio", "gpipe", "ptr", "unknown" };
const char* amc_name(u32 c)
{
	return c < AMC_COUNT ? amc_names[c] : "?";
}

//---- slot sets ----
u32 ss_count(const sset& x)
{
	u32 n = 0;
	for (u32 k = 0; k < 2; k++)
		for (u64 m = x.m[k]; m; m &= m - 1)
			n++;
	return n;
}

struct sbuf
{
	char* p;
	u32 cap, len;
};
static void sb_add(sbuf& b, const char* s)
{
	u32 room = b.len < b.cap ? b.cap - b.len : 0;
	b.len += (u32)snprintf(room ? b.p + b.len : 0, room, "%s%s", b.len ? " " : "", s);
}
//the runs of bits [0 , n) of m as <p>i or <p>i-<p>j
static void sb_runs(sbuf& b, u32 m, u32 n, const char* p, const char* suf)
{
	for (u32 i = 0; i < n; i++)
	{
		if (!((m >> i) & 1))
			continue;
		u32 j = i;
		while (j + 1 < n && ((m >> (j + 1)) & 1))
			j++;
		char t[32];
		if (j == i)
			snprintf(t, sizeof(t), "%s%u%s", p, i, suf);
		else
			snprintf(t, sizeof(t), "%s%u%s-%s%u%s", p, i, suf, p, j, suf);
		sb_add(b, t);
		i = j;
	}
}
u32 ss_print(const sset& x, char* buf, u32 cap)
{
	sbuf b = { buf, cap, 0 };
	if (cap)
		buf[0] = 0;
	if (ss_eq(x, ss_all()))
	{
		sb_add(b, "*");
		return b.len;
	}
	const u32 p0 = (u32)(x.m[0] >> 32), p1 = (u32)x.m[1];
	sb_runs(b, (u32)x.m[0], 32, "r", "");
	sb_runs(b, p0 & p1, 32, "f", "");
	sb_runs(b, p0 & ~p1, 32, "f", ".0");
	sb_runs(b, p1 & ~p0, 32, "f", ".1");
	sb_runs(b, (u32)(x.m[1] >> (S_CR - 64)) & 0xFF, 8, "cr", "");
	char t[16];
	for (u32 s = S_CA; s < S_GQR; s++)
		if (ss_has(x, s))
			sb_add(b, slot_name(s, t));
	sb_runs(b, (u32)(x.m[1] >> (S_GQR - 64)) & 0xFF, 8, "gqr", "");
	for (u32 s = S_MSR; s < S_GUEST_END; s++)
		if (ss_has(x, s))
			sb_add(b, slot_name(s, t));
	return b.len;
}
//one name : its slot and how many lanes it is (f1 : ps0 and ps1) , S_GUEST_END not one
static u32 ss_name(const char* w, u32 n, u32* lanes)
{
	*lanes = 1;
	u32 s = slot_find(w, n);
	if (s < S_GUEST_END)
		return s;
	char t[8];
	if (n < 2 || n > 3 || w[0] != 'f')
		return S_GUEST_END;
	memcpy(t, w, n);
	memcpy(t + n, ".0", 3);
	*lanes = 2;
	s = slot_find(t, n + 2);
	return s < S_GUEST_END ? s : (u32)S_GUEST_END;
}
bool ss_word(sset* x, const char* w, u32 n)
{
	if (n == 1 && *w == '*')
	{
		*x = ss_all();
		return true;
	}
	u32 d = 0, la, lb;
	while (d < n && w[d] != '-')
		d++;
	u32 a = ss_name(w, d, &la), b = a;
	lb = la;
	if (d < n)
		b = ss_name(w + d + 1, n - d - 1, &lb);
	//(a range : in one bank , upward)
	if (a >= S_GUEST_END || b >= S_GUEST_END || b < a || la != lb || slot_inf(a).ty != slot_inf(b).ty || (a < S_CR && a / 32 != b / 32))
		return false;
	for (u32 s = a; s <= b; s++)
	{
		ss_add(*x, s);
		if (la == 2)
			ss_add(*x, s + 32);
	}
	return true;
}

//---- value maps ----
const char* const kVmk[VMK_COUNT] = { "val", "word", "f32", "ret", "hptr", "add", "cmps", "cmpu" };

//---- effect records ----
u16 nir_eff(nfn& f)
{
	if (f.neff >= f.maxeff)
	{
		f.oflow = 1;
		return 0;
	}
	ir_eff& e = f.eff[f.neff];
	memset(&e, 0, sizeof(e));
	e.fl = EF_UNK;
	e.mrd = e.mwr = AMC_ALL;
	return f.neff++;
}

bool nir_leaves(const nfn& f, u32 id)
{
	const u32 op = f.n[id].op;
	if (op == OP_a32_evcall || op == OP_a32_evcallv)
		return f.aux[id] < f.npool && (f.pool[f.aux[id]] >> 32) < OP_COUNT && (kOps[f.pool[f.aux[id]] >> 32].fl & OF_SYNC);
	return (kOps[op].fl & (OF_SYNC | OF_EXIT)) || op == OP_a32_al4 || op == OP_a32_al4g;
}
const ir_eff* nir_known_eff(const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	if (!(o.fl & (OF_CALL | OF_TERM)))
		return 0;
	for (u32 k = 0; k < o.na; k++)
		if ((o.ak[k] & ~AK_OPT) == AK_EFF && okind(n.a[k]) == K_EXT)
		{
			const ir_eff& e = f.eff[opay(n.a[k]) & 0xFFFF];
			return (e.fl & EF_UNK) ? 0 : &e;
		}
	return 0;
}

//---- compaction ----
template<typename T>
static void nc_perm(const nfn& f, T* a, void* tmp)
{
	T* t = (T*)tmp;
	for (u32 i = 0; i < f.nseq; i++)
		memcpy(&t[i], &a[f.seq[i]], sizeof(T));
	memcpy((void*)a, t, f.nseq * sizeof(T));
}
struct nc_st
{
	u16 map[NIR_MAXN];
	u64 pool[NIR_MAXPOOL];
	u32 np;
	ir_eff eff[NIR_MAXEFF];
	u32 ne;
	irn tmp[NIR_MAXN];//(the biggest per node array)
	u16 vl[NIR_MAXPOOL];//value map lists done , sites may share one : where it is now
};
static_assert(sizeof(nc_st) <= NIR_SCRATCH, "the compaction's state fits the scratch");
static opnd nc_op(const nc_st& S, opnd o)
{
	if (okind(o) != K_VAL)
		return o;
	verify(S.map[val_id(o)] != 0xFFFF);
	return (o & ~0xFFFFu) | S.map[val_id(o)];
}
//pool list l (count , words) as it is
static u16 nc_list(const nfn& f, nc_st& S, u32 l)
{
	u32 n = (u32)f.pool[l] + 1;
	u16 r = (u16)S.np;
	memcpy(&S.pool[S.np], &f.pool[l], n * sizeof(u64));
	S.np += n;
	return r;
}
bool nir_compact(nfn& f)
{
	//(host rows keep pool indices in aux , ra nodes there : the nodes may go before ra , the pool only while there are none)
	if (!f.ar || nb_active(f) || (f.props & P_RA))
		return false;
	nc_st& S = *(nc_st*)nir_scratch(f);
	const bool pool = !(f.props & P_HIR);
	memset(S.map, 0xFF, f.nn * sizeof(S.map[0]));
	memset(S.vl, 0xFF, f.npool * sizeof(S.vl[0]));
	S.np = S.ne = 0;
	for (u32 i = 0; i < f.nseq; i++)
		S.map[f.seq[i]] = (u16)i;
	for (u32 i = 0; i < f.nseq; i++)
	{
		irn& n = f.n[f.seq[i]];
		const op_info& o = kOps[n.op];
		for (u32 k = 0; k < o.na; k++)
		{
			const u32 ak = o.ak[k] & ~AK_OPT;
			if (ak == AK_LIST && okind(n.a[k]) == K_POOL)
			{
				u32 l = pool_idx(n.a[k]);
				if (pool)
				{
					u32 l1 = nc_list(f, S, l);
					for (u32 j = 1; j <= S.pool[l1]; j++)
						S.pool[l1 + j] = nc_op(S, (opnd)S.pool[l1 + j]);
					n.a[k] = mk_pool(l1);
				}
				else
					for (u32 j = 1; j <= f.pool[l]; j++)
						f.pool[l + j] = nc_op(S, (opnd)f.pool[l + j]);
			}
			else if (okind(n.a[k]) == K_POOL && pool)
			{
				S.pool[S.np] = f.pool[pool_idx(n.a[k])];
				n.a[k] = mk_pool(S.np++);
			}
			else if (ak == AK_EFF && okind(n.a[k]) == K_EXT)
			{
				S.eff[S.ne] = f.eff[opay(n.a[k]) & 0xFFFF];
				n.a[k] = mk_ext(S.ne++);
			}
			else
				n.a[k] = nc_op(S, n.a[k]);
		}
	}
	for (u32 i = 0; i < f.nseq; i++)
	{
		//(the slot and kind stay in the high word)
		u16& v = f.vmap[f.seq[i]];
		if (v == NIR_NOSMAP)
			continue;
		u16& to = S.vl[v];
		if (to != NIR_NOSMAP)
		{
			v = to;
			continue;
		}
		to = v;
		u64* p = f.pool + v;
		if (pool)
		{
			v = to = nc_list(f, S, v);
			p = S.pool + v;
		}
		for (u32 j = 1; j <= p[0]; j++)
		{
			const u64 hi = p[j] & ~0xFFFFFFFFull;
			opnd o = (opnd)p[j];
			if (okind(o) == K_POOL && pool)
			{
				S.pool[S.np] = f.pool[pool_idx(o)];
				o = mk_pool(S.np++);
			}
			p[j] = hi | nc_op(S, o);
		}
	}
	if (pool)
	{
		for (u32 i = 0; f.lzg && i < f.ng; i++)
			if (f.lzg[i] != NIR_NOSMAP)
				f.lzg[i] = nc_list(f, S, f.lzg[i]);
		for (u32 i = 0; i < f.nseq; i++)
			if (f.smap[f.seq[i]] != NIR_NOSMAP)
				f.smap[f.seq[i]] = nc_list(f, S, f.smap[f.seq[i]]);
		verify(S.np <= f.maxpool);
		memcpy(f.pool, S.pool, S.np * sizeof(u64));
		f.npool = (u16)S.np;
	}
	memcpy(f.eff, S.eff, S.ne * sizeof(ir_eff));
	f.neff = (u16)S.ne;
	nc_perm(f, f.n, S.tmp);
	nc_perm(f, f.aux, S.tmp);
	nc_perm(f, f.gidx, S.tmp);
	nc_perm(f, f.nuses, S.tmp);
	nc_perm(f, f.dead, S.tmp);
	nc_perm(f, f.hreg, S.tmp);
	nc_perm(f, f.smap, S.tmp);
	nc_perm(f, f.vmap, S.tmp);
	for (u32 i = 0; i < f.nseq; i++)
		f.seq[i] = (u16)i;
	f.nn = f.nseq;
	return true;
}

//---- copies ----
//every array of f that is in use , in or out of s
static u32 sn_go(nfn& f, u8* q, bool in)
{
	const struct
	{
		void* a;
		u32 n;
	} x[] = {
		{ f.n, f.nn * (u32)sizeof(irn) },
		{ f.aux, f.nn * 4u },
		{ f.gidx, f.nn * 2u },
		{ f.nuses, f.nn * 2u },
		{ f.hreg, f.nn * 2u },
		{ f.smap, f.nn * 2u },
		{ f.vmap, f.nn * 2u },
		{ f.seq, f.nseq * 2u },
		{ f.b, f.nb * (u32)sizeof(irb) },
		{ f.pred, f.npred * 2u },
		{ f.pool, f.npool * 8u },
		{ f.rpo, f.nb * 2u },
		{ f.idom, f.nb * 2u },
		{ f.rpoi, f.nb * 2u },
		{ f.eff, f.neff * (u32)sizeof(ir_eff) },
	};
	u32 o = 0;
	for (u32 i = 0; i < sizeof(x) / sizeof(x[0]); i++)
	{
		if (q)
			memcpy(in ? q + o : (u8*)x[i].a, in ? (u8*)x[i].a : q + o, x[i].n);
		o += (x[i].n + 7) & ~7u;
	}
	return o;
}
void nir_save(nir_snap& s, const nfn& f)
{
	verify(f.ar && !nb_active(f));
	s.f = f;
	const u32 n = sn_go(s.f, 0, true);
	if (n > s.cap)
	{
		s.p = (u8*)realloc(s.p, n);
		verify(s.p != 0);
		s.cap = n;
	}
	sn_go(s.f, s.p, true);
}
void nir_restore(nfn& f, const nir_snap& s)
{
	verify(f.ar == s.f.ar && !nb_active(f));
	u16* const q = f.seq;//(one of two , the builder's turn)
	f = s.f;
	f.seq = q;
	sn_go(f, s.p, false);
}
void nir_view(nfn& v, const nir_snap& s)
{
	v = s.f;
	u8* q = s.p;
	auto at = [&](auto*& a, u32 n) {
		a = (std::remove_reference_t<decltype(a)>)q;
		q += (n * sizeof(*a) + 7) & ~7u;
	};
	//(sn_go's order)
	at(v.n, v.nn);
	at(v.aux, v.nn);
	at(v.gidx, v.nn);
	at(v.nuses, v.nn);
	at(v.hreg, v.nn);
	at(v.smap, v.nn);
	at(v.vmap, v.nn);
	at(v.seq, v.nseq);
	at(v.b, v.nb);
	at(v.pred, v.npred);
	at(v.pool, v.npool);
	at(v.rpo, v.nb);
	at(v.idom, v.nb);
	at(v.rpoi, v.nb);
	at(v.eff, v.neff);
	v.ar = 0;
}
void nir_snap_free(nir_snap& s)
{
	free(s.p);
	memset(&s, 0, sizeof(s));
}
#endif
