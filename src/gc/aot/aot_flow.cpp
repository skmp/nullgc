//what a function's machine code shows by itself (aot_flow.h) : a forward analysis over its blocks , registers and the words
//of its frame as constants , offsets from r1 at entry or values at entry . the facts it gives : frame , saves , preserved
//registers , memory classes , whole context saves / loads , resume points . the tables behind bctr
#include "aot_flow.h"
#include "aot_hle.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include <algorithm>

using namespace gisa;

#define I_D(w) ((w) >> 21 & 31)
#define I_A(w) ((w) >> 16 & 31)
#define I_B(w) ((w) >> 11 & 31)
#define R14_31 0xFFFFC000u
#define R3_10 0x7F8u

static INLINE u32 pop(u32 x)
{
	return (u32)__builtin_popcount(x);
}
static INLINE aval mk(u8 k, u32 v = 0, u8 r = 0)
{
	aval x;
	x.k = k;
	x.r = r;
	x.v = v;
	return x;
}
static INLINE bool same(const aval& a, const aval& b)
{
	return a.k == b.k && a.r == b.r && a.v == b.v;
}
static INLINE bool from_sp(const aval& a)
{
	return a.k == AV_SP || a.k == AV_SPX;
}
static aval join(const aval& a, const aval& b)
{
	if (same(a, b))
		return a;
	if (from_sp(a) || from_sp(b))
		return mk(AV_SPX);
	if (a.k == AV_CONST && b.k == AV_CONST && a.v == b.v)
		return mk(AV_CONST, a.v, (a.r | b.r) & 1);
	if (a.k == AV_CRS && b.k == AV_CRS && (a.v & b.v))
		return mk(AV_CRS, a.v & b.v);
	return mk(AV_ANY);
}
static aval add(const aval& a, const aval& b)
{
	if (a.k == AV_CONST && b.k == AV_CONST)
		return mk(AV_CONST, a.v + b.v, (a.r | b.r) & 1);
	if (a.k == AV_CONST && !a.v)
		return b;
	if (b.k == AV_CONST && !b.v)
		return a;
	if ((a.k == AV_SP && b.k == AV_CONST) || (a.k == AV_CONST && b.k == AV_SP))
		return mk(AV_SP, a.v + b.v);
	return mk(from_sp(a) || from_sp(b) ? AV_SPX : AV_ANY);
}
static INLINE u32 mb_me(u32 w)
{
	const u32 mb = w >> 6 & 31, me = w >> 1 & 31, a = 0xFFFFFFFFu >> mb, b = 0xFFFFFFFFu << (31 - me);
	return mb <= me ? a & b : a | b;
}
static INLINE u32 rol(u32 x, u32 n)
{
	return n ? x << n | x >> (32 - n) : x;
}

//---- the frame's words ----
static INLINE bool sl_in(const aslot& x, s32 o, u32 n)
{
	return x.ofs < o + (s32)n && o < x.ofs + (s32)x.size;
}
//all : every byte of it is written . else , or where only a part of it is , a stack address stays one somehow
static void sl_kill(ast& s, s32 o, u32 n, bool all)
{
	for (u32 i = 0; i < s.ns;)
	{
		aslot& x = s.s[i];
		if (!sl_in(x, o, n))
			i++;
		else if (from_sp(x.v) && !(all && x.ofs >= o && x.ofs + x.size <= o + n))
		{
			x.v = mk(AV_SPX);
			i++;
		}
		else
			x = s.s[--s.ns];
	}
}
static void sl_set(aflow& f, ast& s, s32 o, u32 n, const aval& v, bool all = true)
{
	sl_kill(s, o, n, all);
	//(r2 / r13 , and what is known at entry , may be saved too ; for a guess , a jump table's address)
	if (v.k == AV_ANY || (v.k == AV_CONST && !v.r && !(f.calls == AFC_ABI && aot_sect_at(*f.p, v.v))))
		return;
	if (s.ns == AF_MAXSLOT)
	{
		f.esc |= from_sp(v);
		return;
	}
	s.s[s.ns].ofs = o;
	s.s[s.ns].size = n;
	s.s[s.ns++].v = v;
}
//(a stack address in any part of it : it comes from r1)
static aval sl_get(const ast& s, s32 o, u32 n)
{
	aval v = mk(AV_ANY);
	u32 k = 0;
	bool sp = false, is = false;
	for (u32 i = 0; i < s.ns; i++)
	{
		if (!sl_in(s.s[i], o, n))
			continue;
		k++;
		sp |= from_sp(s.s[i].v);
		if (s.s[i].ofs == o && s.s[i].size == n)
		{
			is = true;
			v = s.s[i].v;
		}
	}
	return k == 1 && is ? v : mk(sp ? AV_SPX : AV_ANY);
}
//something may have stored into the frame , nobody knows where : the saved registers stay only if locals are kept to
//(AA_LOCAL_BOUNDS) , a pointer into it may be another one
static void sl_forget(aflow& f, ast& s);

static bool ast_join(aflow& f, ast& d, const ast& s)
{
	if (!d.on)
	{
		d = s;
		d.on = 1;
		return true;
	}
	bool ch = false;
	for (u32 i = 0; i < 34; i++)
	{
		aval v = join(d.r[i], s.r[i]);
		ch |= !same(v, d.r[i]);
		if (v.k == AV_ANY)
			d.ry[i] = d.r[i].k == AV_ANY ? d.ry[i] : s.r[i].k == AV_ANY ? s.ry[i]
			                                                            : (u8)AY_JOIN;
		d.r[i] = v;
	}
	const u32 f0 = d.fe0 & s.fe0, f1 = d.fe1 & s.fe1, fr = (d.fr1 | d.fe1) & (s.fr1 | s.fe1), xe = d.xe & s.xe, ce = d.cre & s.cre;
	ch |= f0 != d.fe0 || f1 != d.fe1 || fr != (d.fr1 | d.fe1) || xe != d.xe || ce != d.cre;
	d.fe0 = f0;
	d.fe1 = f1;
	d.fr1 = fr;
	d.xe = xe;
	d.cre = (u8)ce;
	u32 kq = d.kq & s.kq;
	for (u32 i = 0; i < 8; i++)
		if (d.q[i] != s.q[i])
			kq &= ~(1u << i);
	const u32 ck = d.ck & s.ck & ~(d.cv ^ s.cv);
	ch |= kq != d.kq || ck != d.ck;
	for (u32 i = 0; i < 8; i++)
		if (!(kq >> i & 1))
			d.qy[i] = d.kq >> i & 1 ? s.kq >> i & 1 ? (u8)AY_JOIN : s.qy[i] : d.qy[i];
	d.kq = (u8)kq;
	d.ck = ck;
	d.cv &= ck;
	for (u32 i = 0; i < d.ns;)
	{
		aval v = join(d.s[i].v, sl_get(s, d.s[i].ofs, d.s[i].size));
		if (same(v, d.s[i].v))
			i++;
		else
		{
			ch = true;
			if (v.k == AV_ANY)
				d.s[i] = d.s[--d.ns];
			else
				d.s[i++].v = v;
		}
	}
	for (u32 i = 0; i < s.ns; i++)
	{
		if (!from_sp(s.s[i].v))
			continue;
		u32 k = 0;
		while (k < d.ns && (d.s[k].ofs != s.s[i].ofs || d.s[k].size != s.s[i].size))
			k++;
		if (k < d.ns)
			continue;
		if (d.ns == AF_MAXSLOT)
		{
			f.esc = true;
			continue;
		}
		d.s[d.ns].ofs = s.s[i].ofs;
		d.s[d.ns].size = s.s[i].size;
		d.s[d.ns++].v = mk(AV_SPX);
		ch = true;
	}
	return ch;
}

//cr bits m : those in k are v , the others anything
static INLINE void cr_set(ast& s, u32 m, u32 k, u32 v)
{
	s.ck = (s.ck & ~m) | (k & m);
	s.cv = (s.cv & ~m) | (v & k & m);
}
//gqr n where nothing is known of what wrote it : its one value in the program , the config's
static void gq_any(const aot_prog& p, ast& s, u32 n);

//---- what the last round leaves ----
static struct
{
	bool inl;//in a helper's insns
	u32 st_g, st_f;//registers stored through pointers w/ their value at entry
	u32 ld_g, ld_f;//loaded through pointers (floats : whole ones , lfs is a matrix' or the like)
	bool st_sp;//r1 too
	bool sp_new;//r1 isn't the caller's stack any more
	s32 low;//of r1
	u32 sv_g, sv_f, sv_f1;//stored in the frame , as at entry
	u8 sv_cr;
	bool sv_lr;
	sset pres;
	u32 ps1;
	bool bal, lr;
	u32 rets;
	u32 assumed;
	bool sargs, sc;
	bool spx;//its own accesses to an unknown place in the frame
} R;

static void sl_forget(aflow& f, ast& s)
{
	const u32 a = f.p->cfg->assume;
	const bool keep = (a & AA_STACK_PRIVATE) && (a & AA_LOCAL_BOUNDS);
	for (u32 i = 0; i < s.ns;)
	{
		aslot& x = s.s[i];
		if (!(a & AA_STACK_PRIVATE))
			f.esc |= from_sp(x.v);
		if (keep && !(x.v.k == AV_SP && x.v.v) && x.v.k != AV_SPX)//(the back chain too : r1 at entry)
			R.assumed |= AA_LOCAL_BOUNDS;
		else if (from_sp(x.v))
			x.v = mk(AV_SPX);
		else
		{
			x = s.s[--s.ns];
			continue;
		}
		i++;
	}
}

static u32 cls_of(const aval& e)
{
	if (e.k == AV_SP)
		return (s32)e.v < 8 ? AMC_STACK : AMC_UNK;//(0 .. 7 : the back chain and the lr word , this function's to use)
	if (e.k == AV_SPX)
		return AMC_UNK;
	if (e.k != AV_CONST)
		return AMC_PTR;
	if (e.v >> 12 == 0xCC008)
		return AMC_GPIPE;
	if (e.v >> 16 == 0xCC00 || e.v >> 16 == 0xCC01)
		return AMC_MMIO;
	if (mem_ram_pa(e.v, 1) == 0xFFFFFFFF && e.v >> 14 != 0xE0000000u >> 14)//(the locked cache is memory)
		return AMC_UNK;
	return e.r & 1 ? AMC_SDA : AMC_GLOBAL;
}

u32 aflow_mem(const ast& s, u32 w, u32 g, aval* ea)
{
	const op_desc& o = desc(g);
	aval e = (o.mem & MF_UPD) || I_A(w) ? s.r[I_A(w)] : mk(AV_CONST);
	*ea = e = add(e, o.mem & MF_X ? s.r[I_B(w)] : mk(AV_CONST, has(g, K_d12) ? field(g, K_d12, w) : has(g, K_d) ? field(g, K_d, w)
	                                                                                                            : 0));
	return cls_of(e);
}
static void mem_insn(aflow& f, ast& s, u32 pc, u32 w, u32 g, const op_desc& o)
{
	const u32 d = I_D(w), a = I_A(w), m = o.mem;
	aval e = (m & MF_UPD) || a ? s.r[a] : mk(AV_CONST);
	if (m & MF_X)
		e = g == GOP_stwux && a == 1 && s.r[I_B(w)].k == AV_ANY ? mk(AV_SPX) : add(e, s.r[I_B(w)]);
	else
		e = add(e, mk(AV_CONST, has(g, K_d12) ? field(g, K_d12, w) : has(g, K_d) ? field(g, K_d, w)
		                                                                         : 0));
	if (g == GOP_stwux && a == 1 && s.r[1].k == AV_SP && e.k == AV_SPX)
	{
		//a frame w/ alignment , or as big as a register says : offsets from its start from here on
		for (u32 i = 0; i < s.ns;)
			if (IN_VAR(s.s[i].ofs))
				s.s[i] = s.s[--s.ns];
			else
				i++;
		e = mk(AV_SP, SP_VAR);
	}
	u32 n = m & MF_SIZE;
	bool plain = false;//a psq that is two singles if gqr0 is 0 (it is , wherever registers are saved so)
	if (m & MF_PSQ)
	{
		n = field(g, K_w, w) ? 4 : 8;
		plain = n == 8 && field(g, K_i, w) == 0;
	}
	else if (m & MF_MULTI)
		n = 4 * (32 - d);
	else if (m & MF_STR)
		n = has(g, K_NB) ? (field(g, K_NB, w) ? field(g, K_NB, w) : 32) : 128;
	else if (m & MF_CL)
	{
		if (e.k == AV_SP || e.k == AV_CONST)
			e = e.k == AV_SP ? mk(AV_SPX) : mk(AV_CONST, e.v & ~31u, e.r);
	}
	const bool st = (o.flags & F_STORE) != 0, fp = has(g, K_fD) || has(g, K_fS);
	//(where it isn't known the config may say)
	u32 c = cls_of(e);
	u8 lfl = 0;
	if (const aot_cacc* l = aot_config_acc(*f.p->cfg, pc))
	{
		const bool known = e.k == AV_CONST || e.k == AV_SP, hw = c == AMC_MMIO || c == AMC_GPIPE;
		lfl = !known ? AAC_LINE : (l->k == ACK_RAM && hw) || (l->k == ACK_MMIO && !hw) || (l->k == ACK_REG && (e.k == AV_SP || e.v != l->reg)) ? AAC_NOT
		                                                                                                                                       : 0;
		if (!known && l->k == ACK_REG)
			e = mk(AV_CONST, l->reg);
		else if (!known && l->k == ACK_MMIO)
			e = mk(AV_ANY);
		c = !known && l->k == ACK_MMIO ? (u32)AMC_MMIO : cls_of(e);
		R.assumed |= known ? 0 : AA_CONFIG;
	}
	const bool wd = n == 4 && !fp && !(m & (MF_BR | MF_RESV | MF_EC | MF_STR | MF_CL | MF_MULTI));
	if (f.rec && !R.inl)
	{
		aot_fn& fn = f.p->fn[f.fi];
		fn.sum.mem[c]++;
		(st ? fn.fa.mwr : fn.fa.mrd) |= 1u << c;
		R.sargs |= e.k == AV_SP && (s32)e.v >= 8;
		R.spx |= e.k == AV_SPX;
		aot_acc& x = av_add(f.p->acc);
		x.pc = pc;
		x.cls = (u8)c;
		x.fl = lfl | (st ? AAC_WR : AAC_RD) | (e.k == AV_CONST || (e.k == AV_SP && !IN_VAR(e.v)) ? AAC_AT : 0);
		x.addr = e.k == AV_CONST || e.k == AV_SP ? e.v : 0;
		x.size = (u8)(m & MF_PSQ && !plain ? 0 : n);
		fn.fa.na++;
	}
	//(a register's place in the frame)
	auto save = [&](u32 i, u8 k, u32 r, u8 fl) {
		aot_save& x = av_add(f.p->sv);
		x.pc = pc;
		x.at = e.v + 4 * i;
		x.size = k == ASK_REG ? 4 : 8;
		x.k = k;
		x.r = (u8)r;
		x.fl = fl | (R.inl || (m & MF_UPD) ? ASV_HELP : 0);
		f.p->fn[f.fi].fa.nv++;
	};
	//the values , before anything is written
	aval v[32];
	const u32 nr = m & MF_MULTI ? 32 - d : 1;
	if (st)
	{
		for (u32 i = 0; i < nr; i++)
		{
			const u32 r = d + i;
			v[i] = mk(AV_ANY);
			if (fp)
			{
				if (n == 8 && !(m & MF_PSQ) && (s.fe0 >> r & 1))
					v[i] = mk(AV_FP, 0, (u8)r);
				else if (plain && (s.fe0 & s.fe1) >> r & 1)
					v[i] = mk(AV_PS, 0, (u8)r);
			}
			else if (!(m & MF_CL))
			{
				//(in pieces , or a string of registers)
				bool sp = false;
				for (u32 k = 0; k < (m & MF_STR ? (n + 3) / 4 : 1); k++)
					sp |= from_sp(s.r[(r + k) & 31]);
				v[i] = wd || (m & MF_MULTI) ? s.r[r] : mk(sp ? AV_SPX : AV_ANY);
			}
			if (e.k == AV_SP && (s32)e.v < 8)
			{
				if (f.rec && fp)
				{
					if (v[i].k == AV_FP || v[i].k == AV_PS)
						save(i, v[i].k == AV_FP ? ASK_PS0 : ASK_PS, r, 0);
					R.sv_f |= v[i].k == AV_FP || v[i].k == AV_PS ? 1u << r : 0;
					R.sv_f1 |= v[i].k == AV_PS ? 1u << r : 0;
				}
				else if (f.rec && v[i].k == AV_ENTRY && v[i].r == r && (r == 2 || r >= 13))
				{
					R.sv_g |= 1u << r;
					save(i, ASK_REG, r, 0);
				}
				else if (f.rec && v[i].k == AV_ENTRY && v[i].r == 32)
				{
					R.sv_lr = true;
					save(i, ASK_REG, 32, 0);
				}
				else if (f.rec && v[i].k == AV_CRS)
					R.sv_cr |= (u8)v[i].v;
			}
			else
			{
				f.esc |= from_sp(v[i]);
				if (f.rec && !R.inl && e.k != AV_SPX)
				{
					R.st_g |= v[i].k == AV_ENTRY && v[i].r < 32 ? 1u << v[i].r : 0;
					R.st_f |= v[i].k == AV_FP || v[i].k == AV_PS ? 1u << r : 0;
					R.st_sp |= v[i].k == AV_SP && !v[i].v;
				}
			}
		}
		if (e.k == AV_SP)
			for (u32 i = 0; i < nr; i++)
				sl_set(f, s, (s32)e.v + 4 * i, nr == 1 ? n : 4, v[i], !(m & (MF_PSQ | MF_RESV)) && (!(m & MF_STR) || has(g, K_NB)));
		else if (e.k == AV_SPX || (!(f.p->cfg->assume & AA_STACK_PRIVATE) && c != AMC_GPIPE && c != AMC_MMIO) || (f.esc && e.k != AV_CONST))
			sl_forget(f, s);
	}
	else
	{
		bool psl = false;//(a pointer into the frame is somewhere in it)
		for (u32 i = 0; i < s.ns && e.k == AV_SPX; i++)
			psl |= from_sp(s.s[i].v);
		for (u32 i = 0; i < nr; i++)
		{
			v[i] = e.k == AV_SP ? sl_get(s, (s32)e.v + 4 * i, nr == 1 ? n : 4) : mk(psl ? AV_SPX : AV_ANY);
			f.esc |= fp && from_sp(v[i]);//(nobody follows it through an fpr)
			for (u32 k = 0; k < f.p->pw.n && wd && e.k == AV_CONST && (f.p->cfg->assume & AA_PIPE_WORDS); k++)
				if (f.p->pw[k].addr == e.v && !f.p->pw[k].wr)
				{
					v[i] = mk(AV_CONST, f.p->pw[k].val);
					R.assumed |= AA_PIPE_WORDS;
				}
			if (wd && e.k == AV_CONST)
				for (u32 k = 0; k < f.p->cfg->con.n; k++)
					if (f.p->cfg->con[k].addr == e.v)
					{
						v[i] = mk(AV_CONST, f.p->cfg->con[k].val);
						R.assumed |= AA_CONFIG;
					}
		}
	}
	const defuse u = ud(g, w);
	for (u32 r = 0; r < 32; r++)
		if (u.def.gprs >> r & 1)
		{
			s.r[r] = mk(!st && !fp && nr == 1 && from_sp(v[0]) ? AV_SPX : AV_ANY);
			s.ry[r] = e.k == AV_CONST ? (u8)AY_WORD : from_sp(e) ? (u8)AY_STACK
			                                                     : (u8)AY_LOAD;
		}
	s.fe0 &= ~u.def.fps0;
	s.fe1 &= ~u.def.fps1;
	s.fr1 &= ~u.def.fps1;
	s.xe &= ~u.def.xs;
	for (u32 k = 0; k < 8; k++)
		if (u.def.crbits >> (28 - 4 * k) & 15)
			s.cre &= (u8) ~(1u << k);
	cr_set(s, u.def.crbits, 0, 0);
	if (m & MF_UPD)
		s.r[a] = e;
	if (st)
		return;
	for (u32 i = 0; i < nr; i++)
	{
		const u32 r = d + i;
		if (fp)
		{
			if (v[i].k == AV_FP && v[i].r == r && !(m & MF_FS))
				s.fe0 |= 1u << r;
			if (v[i].k == AV_PS && v[i].r == r && plain)
				s.fr1 |= 1u << r;
			if (f.rec && v[i].r == r && ((v[i].k == AV_FP && !(m & MF_FS)) || (v[i].k == AV_PS && plain)))
				save(i, v[i].k == AV_FP ? ASK_PS0 : ASK_PS, r, ASV_LD);
			if (e.k != AV_SP && e.k != AV_SPX && f.rec && !R.inl && !(m & MF_FS))
				R.ld_f |= 1u << r;
		}
		else
		{
			if (wd || (m & MF_MULTI))
				s.r[r] = v[i];
			if (f.rec && e.k == AV_SP && (wd || (m & MF_MULTI)) && v[i].k == AV_ENTRY && ((v[i].r == r && (r == 2 || r >= 13)) || v[i].r == 32))
				save(i, ASK_REG, v[i].r, ASV_LD);
			if (e.k != AV_SP && e.k != AV_SPX && f.rec && !R.inl)
				R.ld_g |= 1u << r;
		}
	}
}

static void gq_any(const aot_prog& p, ast& s, u32 n)
{
	const bool one = p.gqr_ok >> n & 1, cf = p.cfg->gqr_set >> n & 1;
	s.kq = (u8)((s.kq & ~(1u << n)) | (u32)(one || cf) << n);
	s.q[n] = one ? p.gqr[n] : p.cfg->gqr[n];
}
static u32 cr_lge(bool lt, bool gt)//as a field's lt gt eq so
{
	return lt ? 8 : gt ? 4
	                   : 2;
}
//the cr bits an insn makes that are known , after its def's are gone . c : the state before it , v : the value it gives a gpr
static void cr_insn(ast& s, const ast& c, u32 w, u32 g, const defuse& u, const aval& v)
{
	const u32 d = I_D(w), a = I_A(w), b = I_B(w);
	const auto bit = [&](u32 n, u32* x) {
		*x = c.cv >> (31 - n) & 1;
		return (c.ck >> (31 - n) & 1) != 0;
	};
	cr_set(s, u.def.crbits, 0, 0);
	switch (g)
	{
	case GOP_cmpi:
	case GOP_cmpli:
	case GOP_cmp:
	case GOP_cmpl: {
		const bool im = g == GOP_cmpi || g == GOP_cmpli, sg = g == GOP_cmpi || g == GOP_cmp;
		if (c.r[a].k != AV_CONST || (!im && c.r[b].k != AV_CONST))
			return;
		const u32 x = c.r[a].v, y = !im ? c.r[b].v : sg ? (u32)(s32)(s16)w
		                                                : w & 0xFFFF;
		const u32 sh = 28 - (d & ~3u);
		cr_set(s, 15u << sh, 14u << sh, cr_lge(sg ? (s32)x < (s32)y : x < y, sg ? (s32)x > (s32)y : x > y) << sh);
		return;
	}
	case GOP_crand:
	case GOP_cror:
	case GOP_crxor:
	case GOP_crnand:
	case GOP_crnor:
	case GOP_creqv:
	case GOP_crandc:
	case GOP_crorc: {
		//(truth table , bit a << 1 | b ; a bit w/ itself : crclr , crset)
		const u32 tt = g == GOP_crand ? 8 : g == GOP_cror             ? 14
		                                    : g == GOP_crxor          ? 6
		                                      : g == GOP_crnand       ? 7
		                                        : g == GOP_crnor      ? 1
		                                          : g == GOP_creqv    ? 9
		                                            : g == GOP_crandc ? 4
		                                                              : 13;
		u32 x = 0, y = 0;
		const bool kx = bit(a, &x), ky = bit(b, &y);
		bool k = kx && ky;
		u32 r = tt >> (x << 1 | y) & 1;
		if (a == b && !kx && (tt >> 3 & 1) == (tt & 1))
		{
			k = true;
			r = tt & 1;
		}
		cr_set(s, 0x80000000u >> d, k ? 0x80000000u >> d : 0, r ? 0x80000000u >> d : 0);
		return;
	}
	case GOP_mcrf: {
		const u32 f = 28 - (d & ~3u), t = 28 - (a & ~3u);
		cr_set(s, 15u << f, (c.ck >> t & 15) << f, (c.cv >> t & 15) << f);
		return;
	}
	case GOP_mtcrf:
		for (u32 k = 0; k < 8 && c.r[d].k == AV_CONST; k++)
			if (w >> 12 >> (7 - k) & 1)
				cr_set(s, 15u << (28 - 4 * k), ~0u, c.r[d].v);
		return;
	}
	//(a record form's cr0)
	if ((u.def.crbits >> 28) == 15 && v.k == AV_CONST)
		cr_set(s, 15u << 28, 14u << 28, cr_lge((s32)v.v < 0, (s32)v.v > 0) << 28);
}

void aflow_insn(aflow& f, ast& s, u32 pc, u32 w, u32 g)
{
	const op_desc& o = desc(g);
	const aval r1 = s.r[1];
	if (o.mem)
		mem_insn(f, s, pc, w, g, o);
	else
	{
		const u32 d = I_D(w), a = I_A(w), b = I_B(w);
		u32 to = 34;
		aval v = mk(AV_ANY);
		u8 cre = 0;
		switch (g)
		{
		case GOP_addi:
		case GOP_addis:
			to = d;
			v = add(a ? s.r[a] : mk(AV_CONST), mk(AV_CONST, g == GOP_addi ? (u32)(s32)(s16)w : w << 16));
			break;
		case GOP_addic:
		case GOP_addic_dot:
			to = d;
			v = add(s.r[a], mk(AV_CONST, (u32)(s32)(s16)w));
			break;
		case GOP_addx:
			to = d;
			v = add(s.r[a], s.r[b]);
			break;
		case GOP_subfx:
			to = d;
			if (s.r[a].k == AV_CONST)
				v = add(s.r[b], mk(AV_CONST, 0u - s.r[a].v));
			else if (s.r[a].k == AV_SP && s.r[b].k == AV_SP)
				v = mk(AV_CONST, s.r[b].v - s.r[a].v);
			else
				v = mk(from_sp(s.r[a]) || from_sp(s.r[b]) ? AV_SPX : AV_ANY);
			break;
		case GOP_ori:
		case GOP_oris:
		case GOP_xori:
		case GOP_xoris: {
			const u32 i = g == GOP_ori || g == GOP_xori ? w & 0xFFFF : w << 16;
			to = a;
			if (!i)
				v = s.r[d];
			else if (s.r[d].k == AV_CONST)
				v = mk(AV_CONST, g == GOP_ori || g == GOP_oris ? s.r[d].v | i : s.r[d].v ^ i, s.r[d].r);
			else
				v = mk(from_sp(s.r[d]) ? AV_SPX : AV_ANY);
			break;
		}
		case GOP_orx:
			to = a;
			if (d == b)
				v = s.r[d];
			else if (s.r[d].k == AV_CONST && s.r[b].k == AV_CONST)
				v = mk(AV_CONST, s.r[d].v | s.r[b].v);
			else
				v = mk(from_sp(s.r[d]) || from_sp(s.r[b]) ? AV_SPX : AV_ANY);
			break;
		case GOP_rlwinmx:
			to = a;
			if (s.r[d].k == AV_CONST)
				v = mk(AV_CONST, rol(s.r[d].v, b) & mb_me(w));
			else
				v = mk(from_sp(s.r[d]) ? AV_SPX : AV_ANY);
			break;
		case GOP_mfcr:
			to = d;
			v = s.cre ? mk(AV_CRS, s.cre) : mk(AV_ANY);
			break;
		case GOP_mtcrf:
			f.esc |= from_sp(s.r[d]);
			for (u32 k = 0; k < 8; k++)
				if ((w >> 12 >> (7 - k) & 1) ? s.r[d].k == AV_CRS && (s.r[d].v >> k & 1) : s.cre >> k & 1)
					cre |= (u8)(1u << k);
			break;
		case GOP_mfspr:
			if (spr_num(w) == 8 || spr_num(w) == 9)
			{
				to = d;
				v = s.r[spr_num(w) + 24];
			}
			break;
		case GOP_mtspr:
			if (spr_num(w) == 8 || spr_num(w) == 9)
			{
				to = spr_num(w) + 24;
				v = s.r[d];
			}
			else
				f.esc |= from_sp(s.r[d]);
			if (spr_num(w) - 912 < 8)
			{
				const u32 n = spr_num(w) - 912;
				gq_any(*f.p, s, n);
				s.qy[n] = AY_OTHER;
				if (s.r[d].k == AV_CONST)
				{
					s.kq |= (u8)(1u << n);
					s.q[n] = s.r[d].v;
				}
			}
			break;
		}
		const defuse u = ud(g, w);
		if (u.def.crbits)
		{
			static ast c;//(one at a time)
			memcpy((void*)&c, &s, offsetof(ast, s));
			cr_insn(s, c, w, g, u, v);
		}
		bool sp = false;
		for (u32 r = 0; r < 32; r++)
			sp |= (u.use.gprs >> r & 1) && from_sp(s.r[r]);
		//(why a result isn't known : the first operand that isn't)
		u8 y = AY_OTHER;
		for (u32 r = 32; r-- > 0;)
			if ((u.use.gprs >> r & 1) && s.r[r].k != AV_CONST)
				y = s.r[r].k == AV_ENTRY ? (u8)AY_ENTRY : s.r[r].k == AV_ANY ? s.ry[r]
				                                                             : y;
		for (u32 r = 0; r < 32; r++)
			if (u.def.gprs >> r & 1)
			{
				s.r[r] = mk(sp ? AV_SPX : AV_ANY);
				s.ry[r] = y;
			}
		if (u.def.xs & XS_LR)
			s.r[32] = mk(AV_ANY);
		if (u.def.xs & XS_CTR)
			s.r[33] = mk(AV_ANY);
		s.fe0 &= ~u.def.fps0;
		s.fe1 &= ~u.def.fps1;
		s.fr1 &= ~u.def.fps1;
		s.xe &= ~u.def.xs;
		if (g == GOP_mtcrf)
			s.cre = cre;
		else
			for (u32 k = 0; k < 8; k++)
				if (u.def.crbits >> (28 - 4 * k) & 15)
					s.cre &= (u8) ~(1u << k);
		if (to < 34)
			s.r[to] = v;
		if (to >= 32 && to < 34)
			s.ry[to] = s.ry[d];
		R.sc |= g == GOP_sc;
	}
	if (!f.rec || same(r1, s.r[1]))
		return;
	if (s.r[1].k == AV_SP)
		R.low = (s32)s.r[1].v < R.low && !IN_VAR(s.r[1].v) ? (s32)s.r[1].v : R.low;
	else if (s.r[1].k != AV_SPX)
		R.sp_new = true;
}

//---- calls ----
static const struct
{
	u32 x;
	u8 s;
} xs_slot[] = { { XS_CA, S_CA }, { XS_OV, S_OV }, { XS_SO, S_SO }, { XS_BC, S_XERBC }, { XS_FPSCR, S_FPSCR }, { XS_MSR, S_MSR }, { XS_HID2, S_HID2 }, { XS_GQR0, S_GQR }, { XS_GQR0 << 1, S_GQR + 1 }, { XS_GQR0 << 2, S_GQR + 2 }, { XS_GQR0 << 3, S_GQR + 3 }, { XS_GQR0 << 4, S_GQR + 4 }, { XS_GQR0 << 5, S_GQR + 5 }, { XS_GQR0 << 6, S_GQR + 6 }, { XS_GQR0 << 7, S_GQR + 7 } };
#define XS_SLOTS (sizeof(xs_slot) / sizeof(xs_slot[0]))

static void ss_and(sset& x, const sset& y)
{
	x.m[0] &= y.m[0];
	x.m[1] &= y.m[1];
}
const sset& aot_abi_set()
{
	static sset x;
	if (ss_any(x))
		return x;
	ss_word(&x, "r1-r2", 5);
	ss_word(&x, "r13-r31", 7);
	ss_word(&x, "f14-f31", 7);
	ss_word(&x, "cr2-cr4", 7);
	return x;
}
//unknown_abi : the arguments and what every callee needs , saves or can't do without ; what a caller looks at after a return
const sset& aot_abi_in()
{
	static sset x;
	if (ss_any(x))
		return x;
	x = aot_abi_set();
	for (const char* s : { "r3-r10", "f1-f8", "cr1", "lr", "so", "fpscr", "gqr0-gqr7", "msr", "hid2" })
		ss_word(&x, s, (u32)strlen(s));
	return x;
}
const sset& aot_abi_out()
{
	static sset x;
	if (ss_any(x))
		return x;
	x = aot_abi_set();
	for (const char* s : { "r3-r4", "f1", "so", "fpscr", "gqr0-gqr7", "msr", "hid2" })
		ss_word(&x, s, (u32)strlen(s));
	return x;
}
//what a site's targets leave alone
static sset site_pres(aflow& f, const aot_site& t)
{
	const aot_prog& p = *f.p;
	if (f.calls != AFC_FACTS)
		return f.calls == AFC_ABI ? aot_abi_set() : ss_none();
	aot_seff e;
	if (!aot_site_eff(p, t, &e))
		return ss_none();
	R.assumed |= e.assumed;
	return e.pres;
}
//a stack address in a register is given to a call if the callee may read that register . (r3-r10 where nothing is known , the
//abi's arguments ; a recursive group's own functions : not known yet) . def : what it surely writes
static u32 site_args(aflow& f, const aot_site& t, u32* def)
{
	const aot_prog& p = *f.p;
	*def = 0;
	if (f.calls != AFC_FACTS)
		return R3_10;
	aot_seff e;
	const bool ok = aot_site_eff(p, t, &e);
	bool in = ok && t.nt;
	for (u32 i = 0; i < t.nt && in && !aot_hle_all(p, t); i++)
		in = p.fn[p.tgt[t.t0 + i]].scc != p.fn[f.fi].scc || p.fn[p.tgt[t.t0 + i]].fa.ins;
	*def = in ? (u32)e.def.m[0] : 0;
	return (in ? (u32)e.in.m[0] : ok && !t.nt ? R3_10
	                                          : 0xFFFFFFFF) &
	       ~2u;
}
//may it read what its caller left on the stack for it (or give the address of that away) ?
static bool site_sargs(const aflow& f, const aot_site& t)
{
	const aot_prog& p = *f.p;
	if (f.calls != AFC_FACTS || !t.all || !t.nt)
		return true;
	for (u32 i = 0; i < t.nt && !aot_hle_all(p, t); i++)
	{
		const aot_fn& c = p.fn[p.tgt[t.t0 + i]];
		if (c.scc == p.fn[f.fi].scc || !c.fa.ok || (c.fl & (AFN_SARGS | AFN_ESC)))
			return true;
	}
	return false;
}
//true : a helper , done insn by insn
static bool call(aflow& f, ast& s, const aot_site& t)
{
	const aot_prog& p = *f.p;
	const bool tail = t.kind == LE_TAIL || t.kind == LE_ITAIL;
	if (t.kind == LE_CALL)
		s.r[32] = mk(AV_CONST, t.pc + 4);
	if (f.calls == AFC_FACTS && t.nt == 1 && t.all && (p.fn[p.tgt[t.t0]].fl & AFN_HELPER) && !R.inl)
	{
		//its insns are the function's as well as the function's own are
		const aot_fn& h = p.fn[p.tgt[t.t0]];
		R.inl = true;
		for (u32 a = h.pc; a < h.end; a += 4)
		{
			const u32 w = g_fetch32(a);
			aflow_insn(f, s, a, w, decode(w));
		}
		R.inl = false;
		return true;
	}
	u32 def;
	const u32 args = site_args(f, t, &def);
	for (u32 r = 0; r < 32; r++)
		f.esc |= (args >> r & 1) && from_sp(s.r[r]);
	f.esc |= from_sp(s.r[33]) || from_sp(s.r[32]);
	//(one in the frame , but for the back chain : an argument on the stack)
	for (u32 i = 0; i < s.ns && !tail && !f.esc; i++)
		if (from_sp(s.s[i].v) && !(s.s[i].v.k == AV_SP && !s.s[i].v.v))
			f.esc = site_sargs(f, t);
	const sset x = site_pres(f, t);
	//(r2 / r13 are what they were before it , not whatever they should be)
	bool sda[2];
	for (u32 k = 0; k < 2; k++)
		sda[k] = p.sda_ok[k] && s.r[k ? 13 : 2].k == AV_CONST && s.r[k ? 13 : 2].v == p.sda[k];
	for (u32 r = 0; r < 32; r++)
		if (r != 1 && !ss_has(x, s_gpr(r)))
		{
			//(it may leave one there that it didn't look at)
			s.r[r] = mk(from_sp(s.r[r]) && !((args | def) >> r & 1) ? AV_SPX : AV_ANY);
			s.ry[r] = AY_CALL;
		}
	if (!ss_has(x, s_gpr(1)))
	{
		if (p.cfg->assume & AA_SP_PAIRED)
			R.assumed |= AA_SP_PAIRED;
		else
			s.r[1] = mk(AV_SPX);
	}
	u32 k0 = 0, k1 = 0;
	for (u32 r = 0; r < 32; r++)
	{
		k0 |= ss_has(x, S_PS0 + r) ? 1u << r : 0;
		k1 |= ss_has(x, S_PS1 + r) ? 1u << r : 0;
	}
	u32 kp = 0;
	if (f.calls == AFC_FACTS && t.all && t.nt)
	{
		kp = 0xFFFFFFFF;
		for (u32 i = 0; i < t.nt; i++)
			kp &= p.fn[p.tgt[t.t0 + i]].fa.ps1;
	}
	s.fr1 = (s.fr1 | s.fe1) & (k1 | kp);
	s.fe0 &= k0;
	s.fe1 &= k1;
	for (u32 k = 0; k < 8; k++)
		if (!ss_has(x, S_CR + k))
			s.cre &= (u8) ~(1u << k);
	for (u32 k = 0; k < XS_SLOTS; k++)
		if (!ss_has(x, xs_slot[k].s))
			s.xe &= ~xs_slot[k].x;
	if (!tail)
		s.r[32] = ss_has(x, S_LR) && t.kind == LE_CALL ? mk(AV_CONST, t.pc + 4) : mk(AV_ANY);
	else if (!ss_has(x, S_LR))
		s.r[32] = mk(AV_ANY);
	s.ry[32] = AY_IND;//(left by the call itself : lr_gone)
	if (!ss_has(x, S_CTR))
		s.r[33] = mk(AV_ANY);
	s.ry[33] = AY_CALL;
	for (u32 k = 0; k < 2; k++)
		if (sda[k])
			s.r[k ? 13 : 2] = mk(AV_CONST, p.sda[k], 1);
	for (u32 k = 0; k < 8; k++)
		if (!ss_has(x, S_CR + k))
			cr_set(s, 15u << (28 - 4 * k), 0, 0);
	for (u32 k = 0; k < 8; k++)
	{
		//(who doesn't write it leaves it alone , but for contexts : os_transparent)
		const u32 qw = p.gq_ok ? t.all && t.nt ? 0 : p.gq_wr : 0xFFu;
		bool wr = qw >> k & 1, one = p.gq_ok && t.all && t.nt;
		u32 v = 0;
		for (u32 i = 0; i < t.nt && p.gq_ok; i++)
		{
			const aot_fn& c = p.fn[p.tgt[t.t0 + i]];
			wr |= c.qw >> k & 1;
			one &= (c.qr >> k & 1) && (!i || c.qv[k] == v);
			v = c.qv[k];
		}
		if (ss_has(x, S_GQR + k) || !wr)
			continue;
		gq_any(p, s, k);
		s.qy[k] = t.all && t.nt ? AY_CALL : AY_IND;
		if (one)
		{
			s.kq |= (u8)(1u << k);
			s.q[k] = v;
		}
	}
	if (f.esc || !(p.cfg->assume & AA_STACK_PRIVATE))
		sl_forget(f, s);
	return false;
}

//---- returns ----
static aconst s_ent;//gprs known at entry (entry_consts)
static void ret(const aflow& f, ast& s)
{
	const aot_prog& p = *f.p;
	sset x = ss_none();
	for (u32 r = 0; r < 32; r++)
	{
		if (r == 1 ? s.r[1].k == AV_SP && !s.r[1].v : s.r[r].k == AV_ENTRY && s.r[r].r == r)
			ss_add(x, s_gpr(r));
		//(a known value was the one there at entry too)
		if (r != 1 && (s_ent.kr >> r & 1) && s.r[r].k == AV_CONST && s.r[r].v == s_ent.r[r])
			ss_add(x, s_gpr(r));
		if ((r == 2 || r == 13) && p.sda_ok[r == 13] && s.r[r].k == AV_CONST && s.r[r].v == p.sda[r == 13])
			ss_add(x, s_gpr(r));
		if (s.fe0 >> r & 1)
			ss_add(x, S_PS0 + r);
		if ((s.fe1 | (f.ps1 ? s.fr1 : 0)) >> r & 1)
		{
			ss_add(x, S_PS1 + r);
			R.assumed |= s.fe1 >> r & 1 ? 0u : (u32)AA_PS1_SINGLE;
		}
	}
	for (u32 k = 0; k < 8; k++)
		if (s.cre >> k & 1)
			ss_add(x, S_CR + k);
	for (u32 k = 0; k < XS_SLOTS; k++)
		if (s.xe & xs_slot[k].x)
			ss_add(x, xs_slot[k].s);
	if (s.r[32].k == AV_ENTRY && s.r[32].r == 32)
		ss_add(x, S_LR);
	if (s.r[33].k == AV_ENTRY && s.r[33].r == 33)
		ss_add(x, S_CTR);
	ss_and(R.pres, x);
	R.bal &= s.r[1].k == AV_SP && !s.r[1].v;
	R.ps1 &= s.fr1 | s.fe1;
	R.rets++;
}
//it goes where nothing is known of it
static void leave()
{
	R.pres = ss_none();
	R.bal = R.lr = false;
	R.ps1 = 0;
	R.rets++;
}

//---- the blocks ----
static ast* st_in;
static u8* st_new;
static u32 st_cap;
void aflow_free()
{
	free(st_in);
	free(st_new);
	st_in = 0;
	st_new = 0;
	st_cap = 0;
}
static void to_blk(aflow& f, u32 b, const ast& s)
{
	if (b != AOT_NONE && !f.rec && !f.vis && ast_join(f, f.in[b], s))
		st_new[b] = 1;
}
static bool is_lr(const ast& s)
{
	return s.r[32].k == AV_ENTRY && s.r[32].r == 32;
}
//which way the conditional branch w at the end of a block goes : 1 taken , 2 not , 0 who knows
//(only where what calls leave alone is a fact)
static u32 decided(const aflow& f, const ast& s, u32 w)
{
	if (f.calls != AFC_FACTS)
		return 0;
	const u32 g = decode(w), bo = I_D(w), n = I_A(w);
	if ((g != GOP_bcx && g != GOP_bclrx && g != GOP_bcctrx) || (bo & 0x14) != 4 || !(s.ck >> (31 - n) & 1) || !aot_on(*f.p->cfg, ANP_BRANCHES))
		return 0;
	return (s.cv >> (31 - n) & 1) == (bo >> 3 & 1) ? 1 : 2;
}
static void run_blk(aflow& f, u32 bi)
{
	aot_prog& p = *f.p;
	const aot_fn& fn = p.fn[f.fi];
	const aot_blk b = p.blk[fn.b0 + bi];
	static ast s;
	s = f.in[bi];
	u32 w = 0;
	for (u32 i = 0; i < b.ng; i++)
	{
		w = g_fetch32(b.pc + 4 * i);
		if (f.vis)
			f.vis(f.vu, f, bi, b.pc + 4 * i, 0, s);
		aflow_insn(f, s, b.pc + 4 * i, w, decode(w));
	}
	const u32 dc = decided(f, s, w);
	if (f.rec)
	{
		u16& fl = p.blk[fn.b0 + bi].fl;
		fl = (u16)((fl & ~(AB_DEAD | AB_YES | AB_NO)) | (dc == 1 ? AB_YES : dc == 2 ? AB_NO
		                                                                            : 0));
	}
	if (dc == 2)
	{
		//(all that is left of it)
		to_blk(f, b.fall, s);
		if (f.rec && b.fall == AOT_NONE)
			leave();
		return;
	}
	to_blk(f, b.taken, s);
	if (b.jt != AOT_NONE)
	{
		const aot_jt& t = p.jt[b.jt];
		for (u32 i = 0; i < t.nt; i++)
			to_blk(f, p.tgt[t.t0 + i], s);
		if (f.rec && !t.all)
			leave();
		//(a conditional bctr)
		if (dc != 1)
			to_blk(f, b.fall, s);
		if (f.rec && dc != 1 && b.fall == AOT_NONE && (w >> 21 & 0x14) != 0x14)
			leave();
		return;
	}
	if (b.site == AOT_NONE)
	{
		if (b.fl & AB_RET)
		{
			if (f.rec)
			{
				R.lr &= is_lr(s);
				ret(f, s);
			}
			if (f.vis)
				f.vis(f.vu, f, bi, 0, 0, s);
		}
		else if (f.rec && ((b.fl & AB_LEAVE) || (b.fall == AOT_NONE && b.taken == AOT_NONE)))
			leave();
		if (dc == 1)
			return;
		to_blk(f, b.fall, s);
		if (f.rec && b.fall == AOT_NONE && b.taken != AOT_NONE && ((w >> 26) != 18 && (w >> 21 & 0x14) != 0x14))
			leave();//(a conditional branch at the end)
		return;
	}
	const aot_site& t = p.site[b.site];
	if (f.vis)
		f.vis(f.vu, f, bi, t.pc, &t, s);
	if (t.cond && dc != 1)
		to_blk(f, b.fall, s);
	const bool tail = t.kind == LE_TAIL || t.kind == LE_ITAIL;
	const bool lr = is_lr(s), h = call(f, s, t);
	if (tail && f.rec)
		R.lr &= h ? is_lr(s) : lr;
	if (b.fl & AB_NORET)
	{
		R.bal &= !tail || (s.r[1].k == AV_SP && !s.r[1].v);
		return;
	}
	if (!tail)
	{
		to_blk(f, b.fall, s);
		if (f.rec && b.fall == AOT_NONE)
			leave();
	}
	else
	{
		if (f.rec)
			ret(f, s);
		if (f.vis)
			f.vis(f.vu, f, bi, 0, 0, s);
	}
}
u32 aflow_assumed()
{
	return R.assumed;
}
void aflow_visit(aflow& f, void (*vis)(void* u, aflow& f, u32 bi, u32 pc, const aot_site* site, const ast& s), void* u)
{
	f.vis = vis;
	f.vu = u;
	for (u32 b = 0; b < f.p->fn[f.fi].nb; b++)
		if (f.in[b].on)
			run_blk(f, b);
	f.vis = 0;
}
void aflow_consts(const ast& s, aconst* c)
{
	memset(c, 0, sizeof(*c));
	for (u32 r = 0; r < 32; r++)
		if (s.r[r].k == AV_CONST)
		{
			c->kr |= 1u << r;
			c->r[r] = s.r[r].v;
		}
	c->kq = s.kq;
	memcpy(c->q, s.q, sizeof(c->q));
	c->ck = s.ck;
	c->cv = s.cv;
}
//the state at entry
static void entry_consts(const aflow& f, ast& e)
{
	const aot_prog& p = *f.p;
	for (u32 n = 0; n < 8; n++)
	{
		gq_any(p, e, n);
		e.qy[n] = AY_ENTRY;
	}
	aconst c;
	if (f.ent)
		c = *f.ent;
	else
		aot_known_of(p, f.fi, &c);
	s_ent = c;
	for (u32 r = 0; r < 32; r++)
		if ((c.kr >> r & 1) && r != 1)
			e.r[r] = mk(AV_CONST, c.r[r], 2);//(kept when saved in the frame)
	for (u32 n = 0; n < 8; n++)
		if (c.kq >> n & 1)
		{
			e.kq |= (u8)(1u << n);
			e.q[n] = c.q[n];
		}
	e.ck = c.ck;
	e.cv = c.cv & c.ck;
	R.assumed |= c.assumed;
}
void aflow_run(aflow& f, aot_prog& p, u32 fi, u8 calls)
{
	const aot_fn& fn = p.fn[fi];
	if (fn.nb > st_cap)
	{
		aflow_free();
		st_cap = fn.nb + 256;
		st_in = (ast*)malloc(st_cap * sizeof(ast));
		st_new = (u8*)malloc(st_cap);
		verify(st_in != 0 && st_new != 0);
	}
	f.p = &p;
	f.fi = fi;
	f.calls = calls;
	f.esc = false;
	f.rec = false;
	f.vis = 0;
	f.in = st_in;
	memset((void*)&R, 0, sizeof(R));
	for (;;)
	{
		const bool esc = f.esc;
		for (u32 i = 0; i < fn.nb; i++)
			st_in[i].on = st_new[i] = 0;
		if (!fn.nb)
			return;
		ast& e = st_in[0];
		memset((void*)&e, 0, sizeof(e));
		for (u32 r = 0; r < 34; r++)
			e.r[r] = mk(AV_ENTRY, 0, (u8)r);
		e.r[1] = mk(AV_SP);
		for (u32 k = 0; k < 2; k++)
			if (p.sda_ok[k])
				e.r[k ? 13 : 2] = mk(AV_CONST, p.sda[k], 1);
		entry_consts(f, e);
		e.fe0 = e.fe1 = e.xe = 0xFFFFFFFF;
		e.cre = 0xFF;
		e.on = st_new[0] = 1;
		for (bool any = true; any;)
		{
			any = false;
			for (u32 b = 0; b < fn.nb; b++)
				if (st_new[b])
				{
					st_new[b] = 0;
					run_blk(f, b);
					any = true;
				}
		}
		//(it says what calls may do to the frame)
		if (esc == f.esc)
			return;
	}
}

//---- jump tables ----
//the way to the bctr through blocks w/ one way in , in values of their own : id * 2^sh + k (id 0 : k) . the table's address
//and the index's bound come out of that , or of the state at its head
struct sv
{
	u32 id, sh, k;
};
struct svar
{
	sv src;//made of , w/ (rotated right by rot) & m
	u32 rot, m;
	bool der;
	bool ub, sm, sg;//id + uk <= umax ; signed : id + sk <= smax , id + gk >= 0
	u32 uk, umax, sk, smax, gk;
	bool ld;//the word at at
	sv at;
	u32 gen;
	bool mix;//an unknown base and an index * 4
};
#define JT_MAXV 1500
static svar jv[JT_MAXV];
static u32 njv, jgen;
static sv s_new()
{
	if (njv < JT_MAXV - 1)
		njv++;
	memset((void*)&jv[njv], 0, sizeof(jv[0]));
	return sv{ njv, 0, 0 };
}
static bool s_eq(const sv& a, const sv& b)
{
	return a.id == b.id && a.sh == b.sh && a.k == b.k;
}
static sv s_add(const sv& a, const sv& b)
{
	if (!a.id)
		return sv{ b.id, b.sh, b.k + a.k };
	if (!b.id)
		return sv{ a.id, a.sh, a.k + b.k };
	sv x = s_new();
	jv[x.id].mix = (a.sh == 2) != (b.sh == 2);
	return x;
}
static sv s_mask(const sv& a, u32 rot, u32 m)//((a rotl rot) & m)
{
	if (!a.id)
		return sv{ 0, 0, rol(a.k, rot) & m };
	if (!m)
		return sv{ 0, 0, 0 };
	if (m == 0xFFFFFFFFu << rot)
		return sv{ a.id, a.sh + rot > 31 ? 31 : a.sh + rot, a.k << rot };
	const u32 tz = (u32)__builtin_ctz(m), r = (tz - rot) & 31;
	for (u32 i = 1; i <= njv; i++)
		if (jv[i].der && s_eq(jv[i].src, a) && jv[i].rot == r && jv[i].m == m >> tz)
			return sv{ i, tz, 0 };
	sv x = s_new();
	svar& v = jv[x.id];
	v.der = v.ub = true;
	v.src = a;
	v.rot = r;
	v.m = v.umax = m >> tz;
	x.sh = tz;
	return x;
}
static void s_bound(const sv& a, u32 k, bool sgn, u32 bit, bool set)
{
	if (!a.id || a.sh)
		return;
	svar& v = jv[a.id];
	if (!sgn)
	{
		//gt off , lt on , eq on
		if ((bit == 1 && !set) || (bit == 0 && set && k) || (bit == 2 && set))
		{
			const u32 m = bit == 0 ? k - 1 : k;
			if (!v.ub || v.uk != a.k || m < v.umax)
			{
				v.ub = true;
				v.uk = a.k;
				v.umax = m;
			}
		}
		return;
	}
	if ((bit == 1 && !set) || (bit == 0 && set))
	{
		v.sm = true;
		v.sk = a.k;
		v.smax = bit == 0 ? k - 1 : k;
	}
	if ((bit == 0 && !set && k == 0) || (bit == 1 && set && k == 0xFFFFFFFF))
	{
		v.sg = true;
		v.gk = a.k;
	}
}

//idx : small constants count (else they are values like others : a loop's index before its cases are known)
static bool jt_find(aflow& f, u32 bi, u32 lo, u32 hi, ajt* out, bool idx)
{
	const aot_prog& p = *f.p;
	const aot_fn& fn = p.fn[f.fi];
	memset((void*)out, 0, sizeof(*out));
	if (!f.in[bi].on)
		return false;
	//back while there is one way in
	u32 path[16], n = 0;
	path[n++] = bi;
	while (n < 16)
	{
		const u32 t = path[n - 1];
		u32 from = AOT_NONE, np = t == 0;
		for (u32 i = 0; i < fn.nb; i++)
		{
			const aot_blk& b = p.blk[fn.b0 + i];
			bool e = b.taken == t || b.fall == t;
			for (u32 k = 0; b.jt != AOT_NONE && k < p.jt[b.jt].nt; k++)
				e |= p.tgt[p.jt[b.jt].t0 + k] == t;
			if (e)
			{
				from = i;
				np++;
			}
		}
		if (np != 1 || from == AOT_NONE)
			break;
		bool again = false;
		for (u32 i = 0; i < n; i++)
			again |= path[i] == from;
		if (again)
			break;
		path[n++] = from;
	}
	njv = jgen = 0;
	const ast& h = f.in[path[n - 1]];
	sv r[34];
	for (u32 i = 0; i < 34; i++)
		r[i] = h.r[i].k == AV_CONST && (idx || h.r[i].v >= 2048) ? sv{ 0, 0, h.r[i].v } : s_new();
	struct
	{
		bool on, sgn;
		sv a;
		u32 k;
	} cr[8];
	memset((void*)cr, 0, sizeof(cr));
	while (n--)
	{
		const aot_blk& b = p.blk[fn.b0 + path[n]];
		u32 w = 0, g = 0;
		static ast z;
		z = f.in[path[n]];
		for (u32 i = 0; i < b.ng; i++)
		{
			w = g_fetch32(b.pc + 4 * i);
			g = decode(w);
			const u32 d = I_D(w), a = I_A(w), rb = I_B(w);
			u32 to = 34;
			sv v = { 0, 0, 0 };
			const op_desc& o = desc(g);
			const defuse u = ud(g, w);
			const bool own = z.r[a].k == AV_SP;
			aflow_insn(f, z, b.pc + 4 * i, w, g);
			for (u32 k = 0; k < 8; k++)
				if (u.def.crbits >> (28 - 4 * k) & 15)
					cr[k].on = false;
			switch (g)
			{
			case GOP_addi:
			case GOP_addis:
				to = d;
				v = s_add(a ? r[a] : sv{ 0, 0, 0 }, sv{ 0, 0, g == GOP_addi ? (u32)(s32)(s16)w : w << 16 });
				if (!idx && !a && v.k < 2048)
					v = s_new();
				break;
			case GOP_addic:
			case GOP_addic_dot:
				to = d;
				v = s_add(r[a], sv{ 0, 0, (u32)(s32)(s16)w });
				break;
			case GOP_addx:
				to = d;
				v = s_add(r[a], r[rb]);
				break;
			case GOP_ori:
				to = a;
				v = !(w & 0xFFFF) ? r[d] : r[d].id ? s_new()
				                                   : sv{ 0, 0, r[d].k | (w & 0xFFFF) };
				break;
			case GOP_orx:
				to = a;
				v = d == rb ? r[d] : s_new();
				break;
			case GOP_rlwinmx:
				to = a;
				v = s_mask(r[d], rb, mb_me(w));
				break;
			case GOP_andi_dot:
				to = a;
				v = s_mask(r[d], 0, w & 0xFFFF);
				break;
			case GOP_mfspr:
			case GOP_mtspr:
				if (spr_num(w) == 8 || spr_num(w) == 9)
				{
					to = g == GOP_mfspr ? d : spr_num(w) + 24;
					v = r[g == GOP_mfspr ? spr_num(w) + 24 : d];
				}
				break;
			case GOP_cmpi:
			case GOP_cmpli:
			case GOP_cmp:
			case GOP_cmpl: {
				const bool im = g == GOP_cmpi || g == GOP_cmpli;
				if (im || !r[rb].id)
				{
					auto& c = cr[d >> 2];
					c.on = true;
					c.sgn = g == GOP_cmpi || g == GOP_cmp;
					c.a = r[a];
					c.k = !im ? r[rb].k : g == GOP_cmpi ? (u32)(s32)(s16)w
					                                    : w & 0xFFFF;
				}
				break;
			}
			}
			if ((o.flags & F_LOAD) && !(o.mem & (MF_PSQ | MF_MULTI | MF_STR | MF_BR | MF_EC)) && has(g, K_rD))
			{
				const u32 sz = o.mem & MF_SIZE;
				sv e = a || (o.mem & MF_UPD) ? r[a] : sv{ 0, 0, 0 };
				e = s_add(e, o.mem & MF_X ? r[rb] : sv{ 0, 0, field(g, K_d, w) });
				to = d;
				if (own && z.r[d].k == AV_CONST)
					v.k = z.r[d].v;//(the table's address , kept in the frame)
				else if (sz == 4)
				{
					for (u32 k = 1; k <= njv && !v.id; k++)
						if (jv[k].ld && jv[k].gen == jgen && s_eq(jv[k].at, e))
							v = sv{ k, 0, 0 };
					if (!v.id)
					{
						v = s_new();
						jv[v.id].ld = true;
						jv[v.id].at = e;
						jv[v.id].gen = jgen;
					}
				}
				else
				{
					v = s_new();
					if (!(o.mem & MF_SX))
					{
						jv[v.id].ub = true;
						jv[v.id].umax = sz == 1 ? 0xFF : 0xFFFF;
					}
				}
			}
			for (u32 k = 0; k < 32; k++)
				if ((u.def.gprs >> k & 1) && k != to)
					r[k] = s_new();
			if ((u.def.xs & XS_CTR) && to != 33)
				r[33] = s_new();
			if ((u.def.xs & XS_LR) && to != 32)
				r[32] = s_new();
			if (to < 34)
				r[to] = v;
			jgen += (o.flags & F_STORE) != 0;
		}
		if (!n)
			break;
		if (b.site != AOT_NONE)
		{
			//(what f.calls says : the abi for a guess , facts when it counts)
			const sset x = site_pres(f, p.site[b.site]);
			for (u32 k = 0; k < 34; k++)
				if (k >= 32 || !ss_has(x, s_gpr(k)))
					r[k] = s_new();
			for (u32 k = 0; k < 8; k++)
				cr[k].on = false;
			jgen++;
		}
		else if ((g == GOP_bcx || (g == GOP_bclrx && b.fall == path[n - 1])) && b.taken != b.fall)
		{
			const u32 bo = I_D(w), c = I_A(w);
			const bool tk = b.taken == path[n - 1];
			//(a counted one that isn't taken says nothing of the condition)
			if (!(bo & 16) && (tk || (bo & 4)) && cr[c >> 2].on && (c & 3) < 3)
				s_bound(cr[c >> 2].a, cr[c >> 2].k, cr[c >> 2].sgn, c & 3, ((bo >> 3) & 1) == (u32)tk);
		}
	}
	const sv& t = r[33];
	if (!t.id || t.sh || njv >= JT_MAXV - 1 || !jv[t.id].ld)
		return false;
	const sv at = jv[t.id].at;
	if (!at.id || at.sh != 2)
	{
		out->like = at.id && !at.sh && jv[at.id].mix;
		return false;
	}
	out->like = true;
	svar& x = jv[at.id];
	if (!x.ub && x.sm && x.sg && x.sk == x.gk && (s32)x.smax >= 0)
	{
		x.ub = true;
		x.uk = x.sk;
		x.umax = x.smax;
	}
	bool ok = x.ub && x.umax < 2048;
	out->table = at.k - (ok ? x.uk << 2 : 0);
	out->rel = t.k;
	const u32 cap = ok ? x.umax + 1 : 512;
	if ((out->table & 3) || !aot_sect_at(p, out->table))
		return false;
	for (; out->count < cap; out->count++)
	{
		const u32 a = out->table + 4 * out->count;
		const aot_sect* sc = aot_sect_at(p, a);
		if (!sc || sc->kind == AX_BSS)
			break;
		const u32 e = g_fetch32(a) + out->rel;
		if (!aot_text(p, e) || decode(g_fetch32(e)) >= GOP_INVALID || (!ok && (e < lo || e >= hi)))
			break;
	}
	out->all = ok && out->count == cap;
	return out->count != 0;
}
bool aflow_table(aflow& f, u32 bi, u32 lo, u32 hi, ajt* out)
{
	return jt_find(f, bi, lo, hi, out, true) || (!out->like && jt_find(f, bi, lo, hi, out, false));
}

//---- facts ----
u32 aot_mem_class(const aot_prog& p, u32 i, u32 pc)
{
	const aot_fact& a = p.fn[i].fa;
	u32 lo = a.a0, hi = a.a0 + a.na;
	while (lo < hi)
	{
		const u32 m = (lo + hi) / 2;
		if (p.acc[m].pc < pc)
			lo = m + 1;
		else
			hi = m;
	}
	return lo < a.a0 + a.na && p.acc[lo].pc == pc ? p.acc[lo].cls : (u32)AMC_COUNT;
}

//stores or loads of r14-r31 / f14-f31 off r11 (r12 , r1) , nothing else but that register and lr : what compilers call to
//save and restore
bool aot_is_helper(const aot_prog& p, const aot_fn& f)
{
	if (f.nb != 1 || f.ni > 40 || f.end - f.pc != 4 * f.ni || !(p.blk[f.b0].fl & AB_RET) || p.blk[f.b0].site != AOT_NONE)
		return false;
	u32 base = 32, n = 0;
	for (u32 a = f.pc; a < f.end - 4; a += 4)
	{
		const u32 w = g_fetch32(a), g = decode(w);
		const op_desc& o = desc(g);
		const u32 d = I_D(w), b = I_A(w);
		if (o.mem)
		{
			if ((o.mem & (MF_UPD | MF_CL | MF_STR | MF_EC | MF_RESV)) || (b != 1 && b != 11 && b != 12) || (base != 32 && b != base))
				return false;
			if (d < 13 && !(d == 0 && !(has(g, K_fD) || has(g, K_fS))))
				return false;
			base = b;
			n += d >= 13;
		}
		else if (g == GOP_mtspr || g == GOP_mfspr)
		{
			if (spr_num(w) != 8)
				return false;
		}
		else if (g == GOP_addi || g == GOP_orx)
		{
			//(li r0 , n : the index of a psq ; the frame goes : mr r1 , r11 / addi r1 , r11 , n)
			const defuse u = ud(g, w);
			if (u.def.gprs & ~(1u << 0 | 1u << 1 | 1u << 11 | 1u << 12))
				return false;
		}
		else
			return false;
	}
	return n > 0;
}

//gqr0 is 0 (two floats) wherever f uses it , ga : what for
static bool gqr0_plain(const aot_prog& p, const aot_fn& f, u32* ga)
{
	if ((p.gqr_ok & 1) && !p.gqr[0])
	{
		*ga = p.gqr_as;
		return true;
	}
	if (!(p.cfg->gqr_set & 1) || p.cfg->gqr[0])
		return false;
	*ga = AA_CONFIG;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j);
			if (decode(w) == GOP_mtspr && spr_num(w) == 912)
				return false;
		}
	return true;
}
//(two pieces of memory have nothing in common)
//which places of the frame hold a saved register and nothing else : no other access to them , and nobody w/ an address into
//the frame (spx : f itself has an index into it) , or those keep to their local . a frame that is still there when f goes on in
//another function is that one's too : it brings the registers back
static bool apart(u32 a, u32 an, u32 b, u32 bn)
{
	return b - a + bn - 1 >= an + bn - 1;
}
static void pure(aot_prog& p, const aot_fn& f, bool spx)
{
	const u32 as = p.cfg->assume, need = AA_STACK_PRIVATE | (spx || (f.fl & AFN_ESC) ? (u32)AA_LOCAL_BOUNDS : 0u);
	const aot_fact& a = f.fa;
	if ((as & need) != need || (f.fl & AFN_CTXSW) || !(f.fl & AFN_BAL))
		return;
	for (u32 i = a.v0; i < a.v0 + a.nv; i++)
	{
		aot_save& x = p.sv[i];
		bool ok = true;
		for (u32 k = a.v0; k < a.v0 + a.nv && ok; k++)
		{
			const aot_save& y = p.sv[k];
			ok = (y.at == x.at && y.k == x.k && y.r == x.r) || apart(x.at, x.size, y.at, y.size);
		}
		for (u32 k = a.a0; k < a.a0 + a.na && ok; k++)
		{
			const aot_acc& y = p.acc[k];
			if (y.cls != AMC_STACK || apart(x.at, x.size, y.addr, y.size ? y.size : 128))
				continue;
			ok = false;
			for (u32 q = a.v0; q < a.v0 + a.nv && !ok; q++)
				ok = p.sv[q].pc == y.pc && p.sv[q].at == x.at;
		}
		if (!ok)
			continue;
		x.fl |= ASV_PURE;
		x.assumed = need;
	}
}

static void facts_fn(aot_prog& p, u32 i)
{
	aot_fn& f = p.fn[i];
	static aflow fl;
	f.fl &= ~(u32)(AFN_ESC | AFN_SARGS | AFN_BAL | AFN_LR | AFN_CTXSW);
	aot_fact& a = f.fa;
	const aot_fact a_ = a;
	memset((void*)&a, 0, sizeof(a));
	a.in = a_.in;
	a.def = a_.def;
	a.ins = a_.ins;
	a.v0 = p.sv.n;
	memset(f.sum.mem, 0, sizeof(f.sum.mem));
	f.sum.saves = f.sum.kept = ss_none();
	a.a0 = p.acc.n;
	const aot_cfn* c = aot_config_fn(*p.cfg, f.pc);
	if (!f.nb)
	{
		f.fa.mrd = f.fa.mwr = AMC_ALL;
		f.fl |= AFN_ESC | (c && (c->fl & ACF_CTXSW) ? (u32)AFN_CTXSW : 0u);
		return;
	}
	u32 ga = 0;
	fl.ps1 = (p.cfg->assume & AA_PS1_SINGLE) && gqr0_plain(p, f, &ga);
	aflow_run(fl, p, i, AFC_FACTS);
	//(the tables again , w/ what calls are now known to leave alone)
	for (u32 k = 0; k < f.nb; k++)
	{
		const u32 j = p.blk[f.b0 + k].jt, was = R.assumed;
		ajt t;
		//(w/ constants a table's index may be one : what was proven w/o them stays)
		if (j == AOT_NONE || !p.jt[j].all || p.nbase)
			continue;
		R.assumed = 0;
		if (!aflow_table(fl, k, 0, 0xFFFFFFFF, &t) || !t.all || t.table != p.jt[j].table || t.count != p.jt[j].count)
			p.jt[j].all = false;
		p.jt[j].assumed = p.jt[j].all ? R.assumed : 0;
		R.assumed = was;
	}
	R.pres = ss_all();
	R.ps1 = 0xFFFFFFFF;
	R.bal = R.lr = true;
	R.low = 0;
	fl.rec = true;
	for (u32 k = 0; k < f.nb; k++)
		p.blk[f.b0 + k].fl = (u16)((p.blk[f.b0 + k].fl & ~(AB_YES | AB_NO)) | AB_DEAD);
	for (u32 k = 0; k < f.nb; k++)
		if (fl.in[k].on)
			run_blk(fl, k);
	fl.rec = false;
	R.assumed |= R.assumed & AA_PS1_SINGLE ? ga : 0;
	for (u32 k = 0; k < f.nb; k++)
		if (p.blk[f.b0 + k].jt != AOT_NONE)
			R.assumed |= AA_CODE_CONSTANT | p.jt[p.blk[f.b0 + k].jt].assumed;
	std::sort(p.acc.p + a.a0, p.acc.p + a.a0 + a.na, [](const aot_acc& x, const aot_acc& y) { return x.pc < y.pc; });
	//whole contexts : most of the registers a function must keep , out to or in from memory that isn't its frame , or another
	//stack
	u32 ng = 0, nf = 0;
	for (u32 r = 14; r < 32; r++)
	{
		ng |= ss_has(R.pres, s_gpr(r)) ? 0 : 1u << r;
		nf |= ss_has(R.pres, S_PS0 + r) ? 0 : 1u << r;
	}
	if (aot_is_helper(p, f))
		f.fl |= AFN_HELPER;
	else if (pop(R.st_g & R14_31) >= 16 || pop(R.st_f & R14_31) >= 16 || pop(R.ld_g & ng) >= 16 || pop(R.ld_f & nf) >= 16 || R.sp_new || (f.fl & AFN_AGAIN) || (c && (c->fl & ACF_CTXSW)))
		f.fl |= AFN_CTXSW;
	//a context saved : its registers are for whoever goes on from there , nobody looks at them (context_private)
	const u32 cp = AA_CONTEXT_PRIVATE | AA_OS_TRANSPARENT;
	const bool st = pop(R.st_g & R14_31) >= 16 || pop(R.st_f & R14_31) >= 16, ld = R.sp_new || pop(R.ld_g & ng) >= 16 || pop(R.ld_f & nf) >= 16;
	if (c && (c->fl & ACF_CARRY))
	{
		a.keeps = AKE_CFG;
		R.assumed |= AA_CONFIG;
	}
	//(.. if it returns : else they are its caller's)
	else if ((f.fl & AFN_CTXSW) && st && (R.rets || !(f.fl & AFN_AGAIN)) && !(c && (c->fl & ACF_CTXSW)) && (p.cfg->assume & cp) == cp)
	{
		a.keeps = (u8)(R.st_f == 0xFFFFFFFF ? AKE_OWN | AKE_FPR : AKE_OWN);
		R.assumed |= cp;
	}
	//(it goes back to somebody else)
	a.keeps |= (a.keeps & AKE_OWN) && ld ? (u8)AKE_ELSE : (u8)0;
	f.fl |= (fl.esc ? (u32)AFN_ESC : 0u) | (R.sargs ? (u32)AFN_SARGS : 0u) | (R.bal ? (u32)AFN_BAL : 0u) | (R.lr ? (u32)AFN_LR : 0u);
	a.ok = true;
	a.pres = f.fl & AFN_CTXSW ? ss_none() : R.pres;
	a.ps1 = f.fl & AFN_CTXSW ? 0 : R.ps1;
	a.frame = (u32)-R.low;
	for (u32 k = 0; k < p.blk[f.b0].ng && !a.frame; k++)
	{
		//(clrlwi r11 , r1 , .. ; subfic r11 , r11 , -n ; stwux r1 , r1 , r11)
		const u32 w = g_fetch32(f.pc + 4 * k), g = decode(w);
		if (g == GOP_stwux && I_A(w) == 1)
			break;
		if (g == GOP_subfic && (w & 0x8000))
			a.frame = 0x10000 - (w & 0xFFFF);
	}
	sset& s = f.sum.saves;
	for (u32 r = 0; r < 32 && R.rets; r++)
	{
		if ((R.sv_g >> r & 1) && ss_has(R.pres, s_gpr(r)))
			ss_add(s, s_gpr(r));
		if (r >= 14 && (R.sv_f >> r & 1) && ss_has(R.pres, S_PS0 + r))
			ss_add(s, S_PS0 + r);
		if (r >= 14 && (R.sv_f1 >> r & 1) && ss_has(R.pres, S_PS1 + r))
			ss_add(s, S_PS1 + r);
	}
	if (R.sv_lr && ss_has(R.pres, S_LR))
		ss_add(s, S_LR);
	for (u32 k = 2; k < 5; k++)//(mfcr takes them all , these are the ones to keep)
		if ((R.sv_cr >> k & 1) && ss_has(R.pres, S_CR + k))
			ss_add(s, S_CR + k);
	f.sum.kept = s;
	if (ss_any(s))
		R.assumed |= p.cfg->assume & AA_STACK_PRIVATE;//(off : nothing in it can have written there)
	pure(p, f, R.spx);
	a.assumed = R.assumed;
	//memory , w/ what it calls : a callee's own frame is gone when it is back
	if (R.sc)
		f.fa.mrd = f.fa.mwr = AMC_ALL;
	for (u32 k = 0; k < f.ns; k++)
	{
		const aot_site& t = p.site[f.s0 + k];
		if (aot_hle_all(p, t))
			continue;
		if (!t.all || !t.nt)
			f.fa.mrd = f.fa.mwr = AMC_ALL;
		for (u32 j = 0; j < t.nt; j++)
		{
			const aot_fn& x = p.fn[p.tgt[t.t0 + j]];
			f.fa.mrd |= x.fa.mrd & ~(1u << AMC_STACK);
			f.fa.mwr |= x.fa.mwr & ~(1u << AMC_STACK);
		}
	}
	for (u32 k = 0; k < f.nb; k++)
	{
		const aot_blk& b = p.blk[f.b0 + k];
		if ((b.fl & AB_LEAVE) || (b.jt != AOT_NONE && !p.jt[b.jt].all))
			f.fa.mrd = f.fa.mwr = AMC_ALL;
	}
}

//after each call , at loop heads , after insns that may leave (chk_npc) . to be sorted
static void resume(aot_prog& p, aot_fn& f)
{
	f.sum.r0 = p.resume.n;
	for (u32 k = 0; k < f.nb; k++)
	{
		const aot_blk& b = p.blk[f.b0 + k];
		const u32 e = b.pc + 4 * b.ng, w = g_fetch32(e - 4), g = decode(w);
		if (b.site != AOT_NONE)
		{
			const u32 kd = p.site[b.site].kind;
			if ((kd == LE_CALL || kd == LE_IND) && !(b.fl & AB_NORET))
				av_add(p.resume) = e;
		}
		else if (b.fall != AOT_NONE && ends_block(g, w) && !(desc(g).flags & F_BRANCH))
			av_add(p.resume) = e;
		if (b.taken != AOT_NONE && p.blk[f.b0 + b.taken].pc < e)
			av_add(p.resume) = p.blk[f.b0 + b.taken].pc;
		for (u32 j = 0; b.jt != AOT_NONE && j < p.jt[b.jt].nt; j++)
			if (p.blk[f.b0 + p.tgt[p.jt[b.jt].t0 + j]].pc < e)
				av_add(p.resume) = p.blk[f.b0 + p.tgt[p.jt[b.jt].t0 + j]].pc;
	}
	u32* q = p.resume.p + f.sum.r0;
	std::sort(q, p.resume.p + p.resume.n);
	p.resume.n = (u32)(std::unique(q, p.resume.p + p.resume.n) - p.resume.p);
	f.sum.nr = p.resume.n - f.sum.r0;
}

//AA_OBSERVED : what those read that somebody nobody knows may call . fresh : not more to what there is
static void obs_of(aot_prog& p, bool fresh)
{
	if (fresh)
	{
		p.obs_in = p.obs_carry = ss_none();
		p.obs_crb = 0;
	}
	for (u32 i = 0; i < p.fn.n && (p.cfg->assume & AA_OBSERVED); i++)
		if (!(p.fn[i].fl & AFN_CALLERS) && (p.fn[i].pc != p.entry || (p.fn[i].fl & AFN_TAKEN)) && !((aot_reads_plant & ARP_PTR) && (i & 1)))
		{
			const aot_cfn* c = aot_config_fn(*p.cfg, p.fn[i].pc);
			if (c && (c->fl & ACF_GIVEN))
			{
				ss_or(p.obs_in, c->in);
				p.obs_crb = ~0u;
				continue;
			}
			ss_or(p.obs_in, p.fn[i].fa.in);
			p.obs_crb |= p.fn[i].fa.crb;
			ss_or(p.obs_carry, p.fn[i].fa.carry);
		}
}
//what order[o .. e) read and write , a group's together
static void live_grp(aot_prog& p, u32 o, u32 e, bool rec)
{
	for (u32 k = o; k < e; k++)
	{
		p.fn[p.order[k]].fa.in = p.fn[p.order[k]].fa.own = ss_none();
		p.fn[p.order[k]].fa.def = ss_all();
		p.fn[p.order[k]].fa.chg = p.fn[p.order[k]].fa.va = ss_none();
		p.fn[p.order[k]].fa.crb = 0;
		p.fn[p.order[k]].fl &= ~(u32)AFN_HALT;
	}
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 k = o; k < e; k++)
		{
			const aot_fact a = p.fn[p.order[k]].fa;
			const u32 fl = p.fn[p.order[k]].fl;
			aot_live_up(p, p.order[k]);
			const aot_fact& x = p.fn[p.order[k]].fa;
			ch |= !ss_eq(a.in, x.in) || !ss_eq(a.own, x.own) || !ss_eq(a.def, x.def) || !ss_eq(a.chg, x.chg) || !ss_eq(a.carry, x.carry) || a.crb != x.crb || !ss_eq(a.va, x.va) || fl != p.fn[p.order[k]].fl;
		}
		ch &= rec;
	}
	for (u32 k = o; k < e; k++)
		p.fn[p.order[k]].fa.ins = true;
}

//AFN_MAIN : a function and its copies together , all of them or none
static void mains(aot_prog& p)
{
	static avec<u8> no;
	no.n = 0;
	const auto of = [&](u32 i) { return p.nbase ? p.fn[i].base : i; };
	for (u32 i = 0; i < p.fn.n; i++)
		av_add(no) = 0;
	for (u32 i = 0; i < p.fn.n; i++)
		if (const aot_fn& f = p.fn[i]; (f.fl & AFN_TAKEN) || (!(f.fl & AFN_CALLERS) && f.pc != p.entry) || !(p.cfg->assume & AA_CODE_COMPLETE))
			no[of(i)] = 1;
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 i = 0; i < p.site.n; i++)
			if (const aot_site& s = p.site[i]; no[of(s.fn)])
				for (u32 k = 0; k < s.nt; k++)
					if (u8& x = no[of(p.tgt[s.t0 + k])]; !x)
						x = 1, ch = true;
	}
	for (u32 i = 0; i < p.fn.n; i++)
		p.fn[i].fl = no[of(i)] ? p.fn[i].fl & ~(u32)AFN_MAIN : p.fn[i].fl | AFN_MAIN;
}
void aot_live_ups(aot_prog& p)
{
	mains(p);
	for (u32 o = 0, e; o < p.order.n; o = e)
	{
		for (e = o; e < p.order.n && p.fn[p.order[e]].scc == p.fn[p.order[o]].scc;)
			e++;
		live_grp(p, o, e, e - o > 1 || (p.fn[p.order[o]].fl & AFN_REC));
	}
	obs_of(p, true);
}

static void facts_round(aot_prog& p)
{
	p.acc.n = p.sv.n = 0;
	for (u32 o = 0; o < p.order.n;)
	{
		u32 e = o;
		while (e < p.order.n && p.fn[p.order[e]].scc == p.fn[p.order[o]].scc)
			e++;
		//a recursive group : starts from everything preserved , down until it is stable
		for (u32 k = o; k < e; k++)
		{
			aot_fn& f = p.fn[p.order[k]];
			memset((void*)&f.fa, 0, sizeof(f.fa));
			f.fl &= ~(u32)AFN_HELPER;
			f.fa.ok = f.nb != 0;
			f.fa.pres = ss_all();
			f.fa.ps1 = 0xFFFFFFFF;
			f.fa.def = ss_all();
		}
		const bool rec = e - o > 1 || (p.fn[p.order[o]].fl & AFN_REC);
		const u32 a0 = p.acc.n, v0 = p.sv.n;
		//(a recursive group twice : the second time it is known what its own functions read)
		for (u32 pass = 0; pass < (rec ? 2u : 1u); pass++)
		{
			u32 round = 0;
			for (u32 k = o; k < e && pass; k++)
			{
				aot_fact& a = p.fn[p.order[k]].fa;
				a.ok = p.fn[p.order[k]].nb != 0;
				a.pres = ss_all();
				a.ps1 = 0xFFFFFFFF;
				a.assumed = a.mrd = a.mwr = 0;
			}
			for (bool ch = true; ch;)
			{
				ch = false;
				p.acc.n = a0;
				p.sv.n = v0;
				verify(++round < 1000);//(sets that only shrink , masks that only grow)
				for (u32 k = o; k < e; k++)
				{
					const aot_fn f = p.fn[p.order[k]];
					facts_fn(p, p.order[k]);
					const aot_fn& g = p.fn[p.order[k]];
					ch |= !ss_eq(f.fa.pres, g.fa.pres) || f.fa.ps1 != g.fa.ps1 || f.fa.assumed != g.fa.assumed || f.fa.mrd != g.fa.mrd || f.fa.mwr != g.fa.mwr;
				}
				ch &= rec;
			}
			live_grp(p, o, e, rec);
		}
		o = e;
	}
}

//who jumps to one that returns to an lr out of its caller's frame returns there too , whatever its own lr is (a function in parts :
//the part itself may be a load and a branch)
static void lr_tails(aot_prog& p)
{
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 i = 0; i < p.site.n; i++)
		{
			const aot_site& s = p.site[i];
			aot_fn& f = p.fn[s.fn];
			if ((s.kind != LE_TAIL && s.kind != LE_ITAIL) || !(f.fl & AFN_LR))
				continue;
			for (u32 k = 0; k < s.nt; k++)
				//(one that brings its caller's registers back : gone through , facts_fn saw what lr is behind it)
				if (const aot_fn& t = p.fn[p.tgt[s.t0 + k]]; !(t.fl & (AFN_LR | AFN_HELPER)))
					f.fl &= ~(u32)AFN_LR, ch = true;
		}
	}
}

static void all_facts(aot_prog& p)
{
	p.obs_in = p.obs_carry = ss_none();
	p.obs_crb = 0;
	mains(p);
	//(what a pointer's callee reads : up from nothing , they call through pointers too)
	for (bool ch = true; ch;)
	{
		facts_round(p);
		const sset in = p.obs_in, ca = p.obs_carry;
		const u32 crb = p.obs_crb;
		obs_of(p, false);
		ch = !ss_eq(in, p.obs_in) || !ss_eq(ca, p.obs_carry) || crb != p.obs_crb;
	}
	lr_tails(p);
}

//deals w/ exceptions (rfi , srr0 / 1 , sprgs , segment registers) : what it does to registers is undone before anybody else runs
//(AA_OS_TRANSPARENT)
bool aot_is_sys(const aot_prog& p, const aot_fn& f)
{
	for (u32 b = 0; b < f.nb; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j), g = decode(w);
			if (g == GOP_rfi || g == GOP_mfsr || g == GOP_mtsr)
				return true;
			if ((g == GOP_mfspr || g == GOP_mtspr) && (spr_num(w) == 26 || spr_num(w) == 27 || (spr_num(w) >= 272 && spr_num(w) <= 275)))
				return true;
		}
	return false;
}
//the last write of gpr r in each block of fn[i] : one constant , the same in all of them ?
static bool sda_val(aot_prog& p, u32 i, u32 r, u8 calls, u32* v)
{
	static aflow fl;
	const aot_fn& f = p.fn[i];
	bool one = true, have = false;
	aflow_run(fl, p, i, calls);
	for (u32 b = 0; b < f.nb; b++)
	{
		if (!fl.in[b].on)
			continue;
		static ast s;
		s = fl.in[b];
		bool wr = false;
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 a = p.blk[f.b0 + b].pc + 4 * j, w = g_fetch32(a), g = decode(w);
			aflow_insn(fl, s, a, w, g);
			wr |= ud(g, w).def.gprs >> r & 1;
		}
		if (!wr)
			continue;
		one &= s.r[r].k == AV_CONST && (!have || s.r[r].v == *v);
		*v = s.r[r].v;
		have = true;
	}
	return one && have;
}
//ask(calls) w/ nothing said of calls and the frame , then w/ the facts : their assumptions go into as
template<typename T>
static bool proven(aot_prog& p, u32* as, const T& ask)
{
	const u32 a = p.cfg->assume;
	p.cfg->assume &= ~(u32)(AA_SP_PAIRED | AA_STACK_PRIVATE | AA_LOCAL_BOUNDS);
	bool ok = ask(AFC_NONE);
	p.cfg->assume = a;
	ok = ok || ask(AFC_FACTS);
	*as |= ok ? aflow_assumed() : 0;
	return ok;
}
//r2 / r13 : who writes them . the start up code has its one value (a guess , calls keep to the abi) , aot_facts looks at all of
//by again once more is known
static void sda_find(aot_prog& p, avec<u32>* by)
{
	for (u32 k = 0; k < 2; k++)
	{
		const u32 r = k ? 13 : 2;
		u32 best = 0;
		p.sda_ok[k] = false;
		by[k].n = 0;
		if ((p.cfg->assume & (AA_CODE_COMPLETE | AA_OS_TRANSPARENT)) != (AA_CODE_COMPLETE | AA_OS_TRANSPARENT))
			continue;
		for (u32 i = 0; i < p.fn.n; i++)
		{
			const aot_fn& f = p.fn[i];
			bool wr = false;
			for (u32 b = 0; b < f.nb && !wr; b++)
				for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
				{
					const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j);
					wr |= ud(decode(w), w).def.gprs >> r & 1;
				}
			if (!wr || (f.pc != p.entry && aot_is_sys(p, f)))
				continue;
			av_add(by[k]) = i;
			u32 v = 0;
			if (!sda_val(p, i, r, AFC_ABI, &v))
				continue;
			//(the entry's own , or what it calls , goes before any other)
			u32 how = f.pc == p.entry ? 3 : 1;
			for (u32 c = 0; c < f.nc && how < 2; c++)
				how = p.fn[p.site[p.csite[f.c0 + c]].fn].pc == p.entry ? 2 : 1;
			if (how > best)
			{
				best = how;
				p.sda[k] = v;
			}
		}
		p.sda_ok[k] = best != 0;
	}
}
//the gqrs fn[i] writes something other than 0 to (or who knows what , unk)
static u32 gqr_odd(aot_prog& p, u32 i, u8 calls, u32* unk)
{
	static aflow fl;
	const aot_fn& f = p.fn[i];
	u32 no = 0;
	*unk = 0;
	aflow_run(fl, p, i, calls);
	for (u32 b = 0; b < f.nb; b++)
	{
		if (!fl.in[b].on)
			continue;
		static ast s;
		s = fl.in[b];
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 a = p.blk[f.b0 + b].pc + 4 * j, w = g_fetch32(a), g = decode(w), n = spr_num(w) - 912;
			if (g == GOP_mtspr && n < 8)
			{
				const aval& v = s.r[I_D(w)];
				(v.k != AV_CONST ? *unk : no) |= v.k != AV_CONST || v.v ? 1u << n : 0;
			}
			aflow_insn(fl, s, a, w, g);
		}
	}
	return no;
}
//the gqrs that have one value all through the program : the one they have at boot . by : who writes any , looked at again as
//above (one from a register nobody knows : has to be what restores a context)
static void gqr_find(aot_prog& p, avec<u32>& by)
{
	p.gqr_ok = 0;
	memset(p.gqr, 0, sizeof(p.gqr));
	if ((p.cfg->assume & (AA_CODE_COMPLETE | AA_OS_TRANSPARENT)) != (AA_CODE_COMPLETE | AA_OS_TRANSPARENT))
		return;
	u32 no = ~(u32)p.gqr_boot;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		const aot_fn& f = p.fn[i];
		bool wr = false;
		for (u32 b = 0; b < f.nb; b++)
			for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
			{
				const u32 w = g_fetch32(p.blk[f.b0 + b].pc + 4 * j);
				wr |= decode(w) == GOP_mtspr && spr_num(w) - 912 < 8;
			}
		if (!wr)
			continue;
		av_add(by) = i;
		u32 unk;
		no |= gqr_odd(p, i, AFC_ABI, &unk);
	}
	p.gqr_ok = (u8)~no;
}
//does r have its value again when i is through : it brings it back , or all that call it do (they load a whole context)
static bool sda_back(const aot_prog& p, u32 i, u32 r, u32 deep)
{
	const aot_fn& f = p.fn[i];
	if ((f.fl & AFN_CTXSW) || (f.fa.ok && ss_has(f.fa.pres, s_gpr(r))))
		return true;
	bool ok = (f.fl & AFN_CALLERS) && deep < 4;
	for (u32 c = 0; c < f.nc && ok; c++)
		ok = sda_back(p, p.site[p.csite[f.c0 + c]].fn, r, deep + 1);
	return ok;
}
//r2 / r13 are set before anybody reads them , from the program's entry on : not live there (what a call reads , surely writes)
//live at the start of fn[fi] , ret : after it . what sets r1 up reads and changes everything as far as its facts go : looked into
static bool sda_live(const aot_prog& p, u32 fi, u32 r, bool ret, u32 deep)
{
	const aot_fn& f = p.fn[fi];
	if (!f.nb)
		return true;
	u8* in = (u8*)calloc(f.nb + 1, 1);
	verify(in != 0);
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			bool l = (k.fl & AB_LEAVE) || ((k.fl & AB_RET) && ret) || (k.taken != AOT_NONE && in[k.taken]) || (k.fall != AOT_NONE && in[k.fall]) || (k.jt != AOT_NONE && !p.jt[k.jt].all);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				l |= in[p.tgt[p.jt[k.jt].t0 + j]] != 0;
			if (k.site != AOT_NONE)
			{
				const aot_site& s = p.site[k.site];
				const bool tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
				l |= tail && ret;
				bool rd = !s.all || !s.nt, wr = !s.cond && !rd;
				if (!rd && s.nt == 1 && !s.cond && (p.fn[p.tgt[s.t0]].fl & AFN_CTXSW) && deep < 3)
				{
					rd = l = sda_live(p, p.tgt[s.t0], r, l, deep + 1);
					wr = true;
				}
				else
					for (u32 j = 0; j < s.nt; j++)
					{
						const aot_fact& a = p.fn[p.tgt[s.t0 + j]].fa;
						rd |= !a.ok || ss_has(a.in, s_gpr(r));
						wr &= a.ok && ss_has(a.def, s_gpr(r));
					}
				l = rd || (l && !wr);
			}
			for (u32 j = k.ng; j-- > 0;)
			{
				const u32 w = g_fetch32(k.pc + 4 * j);
				const defuse u = ud(decode(w), w);
				l = (u.use.gprs >> r & 1) || (l && !(u.def.gprs >> r & 1));
			}
			ch |= l && !in[b];
			in[b] |= l;
		}
	}
	const bool l = in[0];
	free(in);
	return l;
}
static bool sda_first(const aot_prog& p, u32 r)
{
	const u32 fi = aot_fn_at(p, p.entry);
	return fi != AOT_NONE && !sda_live(p, fi, r, true, 0);
}
void aot_facts(aot_prog& p)
{
	avec<u32> by[2], bq;
	memset((void*)by, 0, sizeof(by));
	memset((void*)&bq, 0, sizeof(bq));
	p.sda_as = p.gqr_as = AA_CODE_COMPLETE | AA_OS_TRANSPARENT;
	sda_find(p, by);
	gqr_find(p, bq);
	for (bool again = true; again;)
	{
		all_facts(p);
		again = false;
		for (u32 k = 0; k < 2; k++)
		{
			if (p.sda_ok[k] && !sda_first(p, k ? 13 : 2))
			{
				p.sda_ok[k] = false;
				again = true;
			}
			for (u32 i = 0; i < by[k].n && p.sda_ok[k]; i++)
			{
				//(up to the first write of another value all of the facts hold , so the first one shows)
				const bool is = proven(p, &p.sda_as, [&](u8 c) {
					u32 v = 0;
					return sda_val(p, by[k][i], k ? 13 : 2, c, &v) && v == p.sda[k];
				});
				if (!is && !sda_back(p, by[k][i], k ? 13 : 2, 0))
				{
					p.sda_ok[k] = false;
					again = true;
				}
			}
		}
		for (u32 i = 0; i < bq.n && p.gqr_ok; i++)
		{
			u32 no = 0, unk = 0;
			if (proven(p, &p.gqr_as, [&](u8 c) {
				    no = gqr_odd(p, bq[i], c, &unk);
				    return !((no | unk) & p.gqr_ok);
			    }))
				continue;
			if (!(p.fn[bq[i]].fl & AFN_CTXSW) && !aot_is_sys(p, p.fn[bq[i]]))
				no |= unk;
			again |= no & p.gqr_ok & 1;//(the facts look at gqr0 only)
			p.gqr_ok &= (u8)~no;
		}
	}
	p.resume.n = 0;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		resume(p, p.fn[i]);
		p.fn[i].sum.assumed = p.fn[i].fa.assumed | ((p.sda_ok[0] || p.sda_ok[1]) && p.fn[i].sum.mem[AMC_SDA] ? p.sda_as : 0u);
	}
	av_free(bq);
	av_free(by[0]);
	av_free(by[1]);
	aflow_free();
}
