//nir text form (design sec. 3.6) , nir_parse.cpp reads it back (print(parse(print(f))) == print(f))
//  rgn @80003100 mtag=0x0013 props=0x2
//  gi 0 @80003100 38630001 +0
//  b0 @80003100 succ=b1,- fl=0x1 g=0+4 tpc=80003100
//    %3:i32 = ld_slot r3 gi=0
//    %4:i32,i1 = addc %3, #1 gi=0
//    %5 = st_slot r3, %4
//    %6 = cbr %7, b0, b1 gi=3
//H level : rgn host=x64 nspill=N , results' registers hr=rax[,rcx] ('-' none) , sm=<pool list> a state map ,
//a K_HREG operand @rax
//NGC_AOT : an effect record , %9 = call <in r3 r4 out r3 cr0> aux=0x80012340 (p_eff)
//  whole functions w/ registers : pin r31=r5:i32.word , a pinned slot (nfn.pin) , and the state maps' entries themselves :
//  sm=[r31:reg:r5 f1.0:f32:s30/2 cr0:cmp:0x..:0x..] (hreg.h SMK_* ; /n the flag) . pw=0x.. the pool word a
//  host row's aux names . drop %n = .. : a def ra took out , its uses load or make it again (their aux names it) . the notes ra and the pins left (what a
//  call finds and leaves in registers , reloads) are comments , made from the ir
//a vertex kernel's (P_VEC , nir_vec.h) : %3.lo %3.hi a half , %3[1] a lane
//every node prints its id (garbage nodes , not in seq , don't print) , attributes only when not 0 . ';' starts a comment
#include "hreg.h"
#include "nir_vec.h"
#include "ra.h"
#if NGC_AOT
#include "a32_regs.h"
#endif
#include <stdarg.h>

struct pbuf
{
	char* p;
	u32 cap, len;
};
static void pf(pbuf& b, const char* fmt, ...) NGC_PRINTF(2, 3);
static void pf(pbuf& b, const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	u32 room = b.len < b.cap ? b.cap - b.len : 0;
	int n = vsnprintf(room ? b.p + b.len : 0, room, fmt, ap);
	va_end(ap);
	if (n > 0)
		b.len += n;
}

static const char* const ty_names[T_COUNT] = { "none", "i1", "i8", "i16", "i32", "i64", "f32", "f64", "v2f64", "v2f32", "cr4", "ptr", "v4f32", "v4i32", "v8i16", "v16i8", "d2f32", "d2i32", "d4i16", "d8i8", "any", "unk" };
const char* nir_ty_name(u32 t)
{
	return t < T_COUNT ? ty_names[t] : "?";
}

static const char* const fk_names[gisa::K_COUNT] = { "rD", "rS", "rA", "rA0", "rB", "fD", "fS", "fA", "fB", "fC", "crfD", "crfS", "crbD", "crbA", "crbB", "fsfD", "fsfS", "fsbD", "SIMM", "UIMM", "d", "d12", "SH", "MB", "ME", "NB", "TO", "BO", "BI", "BD", "LI", "Rc", "OE", "LK", "AA", "w", "i", "L", "CRM", "FM", "SR", "IMM", "spr", "tbr" };

#if NGC_AOT
//<in r3 r4 out r3 cr0> : what it may read , what it may change . <*> everything . rd= wr= the memory classes unless any ('-'
//none) . a ret : <in r3> , what the callers need
static void p_mem(pbuf& b, const char* k, u32 m)
{
	if (m == AMC_ALL)
		return;
	pf(b, " %s=", k);
	for (u32 c = 0, n = 0; c < AMC_COUNT; c++)
		if ((m >> c) & 1)
			pf(b, n++ ? ",%s" : "%s", amc_name(c));
	if (!m)
		pf(b, "-");
}
static void p_eff(pbuf& b, const ir_eff& e)
{
	char s[1024];
	if (e.fl & EF_UNK)
		pf(b, "<*");
	else
	{
		ss_print(e.in, s, sizeof(s));
		pf(b, "<in%s%s", *s ? " " : "", s);
		if (!(e.fl & EF_RET))
		{
			ss_print(e.out, s, sizeof(s));
			pf(b, " out%s%s", *s ? " " : "", s);
			ss_print(e.def, s, sizeof(s));
			if (*s)
				pf(b, " def %s", s);
			sset x = e.chg;
			ss_andn(x, e.out);
			ss_print(x, s, sizeof(s));
			if (*s)
				pf(b, " chg %s", s);
			p_mem(b, "rd", e.mrd);
			p_mem(b, "wr", e.mwr);
		}
	}
	if (e.var)
		pf(b, " var=%u", e.var);
	pf(b, "%s>", e.fl & EF_NORET ? " noret" : "");
}
#endif

static void p_opnd(pbuf& b, const nfn& f, opnd o, u8 ak)
{
	char sn[16];
	u32 k = okind(o);
	switch (k)
	{
	case K_NONE:
		pf(b, "_");
		break;
	case K_VAL:
		pf(b, "%%%u%s", val_id(o), val_res(o) ? ".1" : "");
		if (const u32 s = val_sel(o))
			s < XS_LANE ? pf(b, s == XS_LO ? ".lo" : ".hi") : pf(b, "[%u]", s - XS_LANE);
		pf(b, "%s%s", (o & OV_KILL) ? "^" : "", (o & OV_WEAK) ? "~" : "");
		break;
	case K_SLOT:
		pf(b, "%s", slot_name(slot_of(o), sn));
		break;
	case K_IMM:
		pf(b, "#%d", imm_val(o));
		break;
	case K_POOL: {
		u32 i = pool_idx(o);
		if ((ak & ~AK_OPT) == AK_LIST)
		{
			pf(b, "[");
			u32 n = i < f.npool ? list_len(f, i) : 0;
			for (u32 j = 0; j < n; j++)
			{
				if (j)
					pf(b, ", ");
				p_opnd(b, f, list_at(f, i, j), AK_VAL);
			}
			pf(b, "]");
		}
		else
			pf(b, "$0x%llX", (unsigned long long)(i < f.npool ? f.pool[i] : 0));
		break;
	}
	case K_BLK:
		pf(b, "b%u", blk_id(o));
		break;
	case K_HREG: {
		char hb[8];
		pf(b, "@%s", hr_name(f.hd, opay(o) & 0xFF, hb));
		break;
	}
	case K_EXT:
#if NGC_AOT
		if ((ak & ~AK_OPT) == AK_EFF && (opay(o) & 0xFFFF) < f.neff)
		{
			p_eff(b, f.eff[opay(o) & 0xFFFF]);
			break;
		}
#endif
		pf(b, "x%u", opay(o) & 0xFFFF);
		break;
	default:
		pf(b, "?%08X", o);
		break;
	}
}

u32 nir_print_opnd(const nfn& f, opnd o, u8 ak, char* buf, u32 cap)
{
	pbuf b = { buf, cap, 0 };
	if (cap)
		buf[0] = 0;
	p_opnd(b, f, o, ak);
	return b.len;
}

#if NGC_AOT
//" r3=r0 f1.0=d0 lr=told" , "" for none
u32 cv_str(const cv_pl* p, u32 n, char* buf, u32 cap)
{
	pbuf b = { buf, cap, 0 };
	char s[16], h[8];
	if (cap)
		buf[0] = 0;
	for (u32 i = 0; i < n; i++)
		if (p[i].fl & CVF_KNOWN)
			pf(b, " %s=known:0x%X", slot_name(p[i].slot, s), p[i].k);
		else
			pf(b, " %s=%s%s", slot_name(p[i].slot, s), (p[i].fl & CVF_TOLD) ? "told" : hr_name(&kA32, p[i].hr, h), (p[i].fl & CVF_BOTH) ? ":both" : "");
	return b.len;
}
static const char* const smk_names[] = { "reg", "spill", "word", "f32", "home", "cmp", "k", "hptr", "add", "cmps", "cmpu", "ctx", "ret" };
static void p_smap(pbuf& b, const nfn& f, u32 l)
{
	char t[16], h[8];
	pf(b, " sm=[");
	const u32 n = l < f.npool ? (u32)f.pool[l] : 0;
	for (u32 j = 0; j < n && l + 1 + j < f.npool; j++)
	{
		const u64 e = f.pool[l + 1 + j];
		const u32 k = sm_kind(e), loc = sm_loc(e);
		pf(b, "%s%s:%s:", j ? " " : "", slot_name(sm_slot(e), t), k < SMK_COUNT ? smk_names[k] : "?");
		if (k == SMK_CMP && j + 1 < n)
			pf(b, "0x%X:0x%llX", loc, (unsigned long long)f.pool[l + 1 + ++j]);
		else if (k == SMK_SPILL || k == SMK_RET)
			pf(b, "%u", loc);
		else if (k == SMK_CTX)
			pf(b, "%s", slot_name(loc, t));
		else
		{
			pf(b, "%s", hr_name(f.hd, loc & 0xFF, h));
			if (loc >> 8)
				pf(b, "/%u", loc >> 8);
			if (sm_words(k) == 2 && j + 1 < n)
				pf(b, ":0x%llX", (unsigned long long)f.pool[l + 1 + ++j]);
		}
	}
	pf(b, "]");
}
//vm=[r31:val:%12 cr0:word:%40 r5:add:%3,#4]
static void p_vmap(pbuf& b, const nfn& f, u32 l)
{
	char t[16];
	pf(b, " vm=[");
	for (u32 j = 0, n = l < f.npool ? list_len(f, l) : 0; j < n && l + 1 + j < f.npool; j++)
	{
		const u64 e = f.pool[l + 1 + j];
		const u32 k = vm_kind(e);
		pf(b, "%s%s:%s:", j ? " " : "", slot_name(vm_slot(e), t), k < VMK_COUNT ? kVmk[k] : "?");
		p_opnd(b, f, (opnd)e, AK_VAL);
		if (vm_words(k) == 2 && j + 1 < n && l + 2 + j < f.npool)
		{
			pf(b, ",");
			p_opnd(b, f, (opnd)f.pool[l + 1 + ++j], AK_VAL);
		}
	}
	pf(b, "]");
}
static bool pinned(const nfn& f, u32 s, u32* hr)
{
	for (u32 i = 0; i < f.npin; i++)
		if (f.pin[i].slot == s || (f.pin[i].tw && f.pin[i].slot + 32u == s))
		{
			*hr = f.pin[i].hr;
			return true;
		}
	return false;
}
//a node the pins and ra put around calls
static bool glue(const irn& n)
{
	return (n.fl & NF_RA) || n.op == OP_h_pinrd || n.op == OP_h_stctx || n.op == OP_h_ldctx || n.op == OP_a32_ffcvs || n.op == OP_a32_ffcvd || n.op == OP_a32_fclean || n.op == OP_a32_fpst || (n.op == OP_h_pinwr && (n.fl & NF_SITE));
}
//host rows whose aux is a pool index (a32_sel.h hma_* , an eval's op and aux) , --fp fast's
static bool aux_pool(u32 op)
{
	return op == OP_a32_evcall || op == OP_a32_evcallv || op == OP_a32_fpev2 || op == OP_a32_fpevp || op == OP_a32_fpev1 || (op >= OP_a32_hld8 && op <= OP_a32_hst64) || (op >= OP_a32_gpp8 && op <= OP_a32_gppf32) || op == OP_a32_al4g || op == OP_a32_ahead || op == OP_ahead;
}
void (*nir_note)(const nfn& f, u32 id, char* b, u32 cap);
//seq[at] , after ra : over a call kept (* : the context hasn't got it , a special return writes it back) , stored before it ,
//loaded after it ; what ra put in
static void p_note(pbuf& b, const nfn& f, u32 blk, u32 at)
{
	const u32 id = f.seq[at];
	const irn& n = f.n[id];
	char t[16], h[8];
	u32 hr, k = 0;
	if (h_was(n.op) != OP_h_call && h_was(n.op) != OP_h_call_ind)
	{
		if (n.fl & NF_RA)
			pf(b, " ; ra: %s", n.op == OP_h_const ? "made again" : n.op == OP_h_ldctx     ? "from its slot"
			                                                       : n.op == OP_h_fill    ? "fill"
			                                                         : n.op == OP_h_spill ? "spill"
			                                                                              : "move");
		if ((n.op == OP_a32_evcall || n.op == OP_a32_evcallv) && f.aux[id] < f.npool && (f.pool[f.aux[id]] >> 32) < OP_COUNT)
			pf(b, " ; %s in C", op_name((u32)(f.pool[f.aux[id]] >> 32)));
		return;
	}
	pf(b, " ; kept:");
	for (u32 j = 0, l = f.smap[id]; l != NIR_NOSMAP && l < f.npool && j < f.pool[l] && l + 1 + j < f.npool; j++, k++)
	{
		const u64 e = f.pool[l + 1 + j];
		pf(b, " %s=%s%s", slot_name(sm_slot(e), t), hr_name(f.hd, sm_loc(e) & 0xFF, h), sm_kind(e) == SMK_HOME ? "" : "*");
	}
	pf(b, k ? " stored:" : " - stored:");
	u32 j = at;
	while (j > blk_beg(f, blk) && glue(f.n[f.seq[j - 1]]))
		j--;
	for (k = 0; j < at; j++)
	{
		const irn& m = f.n[f.seq[j]];
		if ((m.op == OP_h_stctx || m.op == OP_a32_fpst) && pinned(f, slot_of(m.a[0]), &hr))
			k++, pf(b, " %s=%s", slot_name(slot_of(m.a[0]), t), hr_name(f.hd, hr, h));
	}
	pf(b, k ? " loaded:" : " - loaded:");
	for (j = at + 1, k = 0; j < blk_lim(f, blk) && glue(f.n[f.seq[j]]); j++)
	{
		const irn& m = f.n[f.seq[j]];
		if (m.op == OP_h_pinwr)
			k++, pf(b, " %s=%s", slot_name(slot_of(m.a[0]), t), hr_name(f.hd, f.aux[f.seq[j]], h));
	}
	if (!k)
		pf(b, " -");
}
#endif

static void p_node(pbuf& b, const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	const op_info& o = kOps[n.op < OP_COUNT ? (u32)n.op : (u32)OP_nop];
	pf(b, "  %%%u", id);
	if (o.nr || n.ty)
	{
		pf(b, ":%s", nir_ty_name(n.ty));
		if (o.nr > 1)
			pf(b, ",%s", nir_ty_name(res_ty(n, 1)));
	}
	pf(b, " = %s", op_name(n.op));
	//trailing optional operands that are absent don't print
	u32 na = o.na;
	while (na && (o.ak[na - 1] & AK_OPT) && !n.a[na - 1])
		na--;
	for (u32 k = 0; k < na; k++)
	{
		pf(b, k ? ", " : " ");
		p_opnd(b, f, n.a[k], o.ak[k]);
	}
#if NGC_AOT
	if (nir_big(f) && aux_pool(n.op) && f.aux[id] < f.npool)
		pf(b, " pw=0x%llX", (unsigned long long)f.pool[f.aux[id]]);
	else if (is_cv(n.op))
	{
		char hb[8];
		const u32 fl = cv_fl(f.aux[id]);
		pf(b, " pl=%s%s", (fl & CVF_TOLD) ? "told" : (fl & CVF_KNOWN) ? "known"
		                                                              : hr_name(&kA32, cv_hr(f.aux[id]), hb),
		   (fl & CVF_BOTH) ? ":both" : "");
	}
	else
#endif
	if (f.aux[id])
		pf(b, " aux=0x%X", f.aux[id]);
	if (f.gidx[id] != NIR_NOGI)
		pf(b, " gi=%u", f.gidx[id]);
	if (n.fl)
		pf(b, " fl=0x%X", n.fl);
	if (f.dead && f.dead[id])
		pf(b, " dead=0x%llX", (unsigned long long)f.dead[id]);
	if (f.hreg && (f.hreg[id][0] != HR_NONE || f.hreg[id][1] != HR_NONE))
	{
		char hb[8];
		pf(b, " hr=%s", hr_name(f.hd, f.hreg[id][0], hb));
		if (f.hreg[id][1] != HR_NONE)
			pf(b, ",%s", hr_name(f.hd, f.hreg[id][1], hb));
	}
	if (f.smap && f.smap[id] != NIR_NOSMAP)
	{
#if NGC_AOT
		if (nir_big(f))
			p_smap(b, f, f.smap[id]);
		else
#endif
			pf(b, " sm=%u", f.smap[id]);
	}
#if NGC_AOT
	if (f.vmap && f.vmap[id] != NIR_NOSMAP)
		p_vmap(b, f, f.vmap[id]);
#endif
	//G : the fields , for reading
	if (is_gop(n.op) && n.op != OP_g_invalid)
	{
		const gisa::op_desc& d = gisa::desc(n.op);
		pf(b, " ;");
		for (u32 k = 0; k < d.nopr; k++)
			pf(b, " %s=%d", fk_names[d.opr[k].kind], (s32)gisa::field(n.op, d.opr[k].kind, f.aux[id]));
	}
}

static void p_blkref(pbuf& b, u32 x)
{
	if (x == NIR_NOBLK)
		pf(b, "-");
	else
		pf(b, "b%u", x);
}

u32 nir_print(const nfn& f, char* buf, u32 cap)
{
	pbuf b = { buf, cap, 0 };
	if (cap)
		buf[0] = 0;
	pf(b, "rgn @%08X mtag=0x%04X props=0x%X", f.pc0, f.mtag, f.props & (P_GIR | P_MIR | P_SSA | P_DEADF | P_SLOTMODE | P_HIR | P_RA | P_GRA | P_LATE | P_VEC));
	if (f.hd)
		pf(b, " host=%s", f.hd->name);
	if (f.nspill)
		pf(b, " nspill=%u", f.nspill);
	pf(b, "\n");
#if NGC_AOT
	if (f.fr.cv.ni | f.fr.cv.no)
	{
		char t[512];
		cv_str(f.fr.cv.in, f.fr.cv.ni, t, sizeof(t));
		pf(b, "conv in:%s", t);
		cv_str(f.fr.cv.out, f.fr.cv.no, t, sizeof(t));
		pf(b, " out:%s\n", t);
	}
	for (u32 k = 0; k < f.fr.nh; k++)
	{
		char t[16];
		pf(b, "%s%s:%d%s", k ? " " : "hsaves ", slot_name(f.fr.hs[k].slot, t), f.fr.hs[k].at, k + 1 == f.fr.nh ? "\n" : "");
	}
	if (f.fr.on)
	{
		pf(b, "frame saves=");
		u32 k = 0;
		char h[8];
		for (u32 r = 0; r < 16; r++)
			if (f.fr.g >> r & 1)
				pf(b, "%s%s", k++ ? "," : "", hr_name(f.hd, mk_hr(0, r), h));
		for (u32 r = 0; r < f.fr.nd; r++)
			pf(b, "%s%s", k++ ? "," : "", hr_name(f.hd, hr_find(f.hd, "d8", 2) + f.fr.d0 - 8 + r, h));
		pf(b, "%s slots=%u ret=%s\n", k ? "" : "-", f.fr.slots, f.fr.chk ? "checked" : "paired");
	}
	for (u32 i = 0; i < f.npin && nir_big(f); i++)
	{
		static const char* const fn[] = { "word", "f64", "f32" };
		const nir_pin& p = f.pin[i];
		char t[16], h[8];
		pf(b, "pin %s=%s:%s.%s%s\n", slot_name(p.slot, t), hr_name(f.hd, p.hr, h), nir_ty_name(p.ty), fn[p.form], p.tw ? ".both" : "");
	}
#endif
	for (u32 i = 0; i < f.ng; i++)
	{
		const ginsn& g = f.g[i];
		pf(b, "gi %u @%08X %08X +%u", i, g.gpc, g.word, g.ofs);
		if (g.gfl)
			pf(b, " fl=0x%X", g.gfl);
		pf(b, " ; %s\n", gisa::desc(g.gop).name);
	}
#if NGC_AOT
	static u8 said[NIR_MAXN];
	memset(said, 0, f.nn);
#endif
	for (u32 x = 0; x < f.nb; x++)
	{
		const irb& k = f.b[x];
		pf(b, "b%u @%08X succ=", x, k.gpc);
		p_blkref(b, k.succ[0]);
		pf(b, ",");
		p_blkref(b, k.succ[1]);
		if (k.fl)
			pf(b, " fl=0x%X", k.fl);
		if (k.ng)
			pf(b, " g=%u+%u", k.g0, k.ng);
		if (k.tpc)
			pf(b, " tpc=%08X", k.tpc);
		if (k.fpc)
			pf(b, " fpc=%08X", k.fpc);
		if (k.depth)
			pf(b, " depth=%u", k.depth);
		pf(b, "\n");
		for (u32 i = blk_beg(f, x); i < blk_lim(f, x); i++)
		{
#if NGC_AOT
			//(a def ra took out , all of its uses made or loaded again : those name it)
			const u32 id = f.seq[i];
			const u32 v = nir_big(f) && (f.props & P_RA) && (f.n[id].fl & NF_RA) && okind(f.aux[id]) == K_VAL && f.n[id].op != OP_h_const ? val_id(f.aux[id]) : id;
			if (v < f.nn && v != id && (f.n[v].fl & NF_DEAD) && !said[v])
			{
				said[v] = 1;
				pf(b, "  drop");
				p_node(b, f, v);
				pf(b, "\n");
			}
#endif
			p_node(b, f, f.seq[i]);
#if NGC_AOT
			if (nir_big(f) && (f.props & P_RA))
			{
				p_note(b, f, x, i);
				char t[96];
				if (nir_note)
					nir_note(f, f.seq[i], t, sizeof(t)), pf(b, "%s", t);
			}
#endif
			pf(b, "\n");
		}
	}
	return b.len;
}

void nir_dump(const nfn& f, FILE* to)
{
#if NGC_AOT
	static char buf[16 << 20];
#else
	static char buf[1 << 20];
#endif
	nir_print(f, buf, sizeof(buf));
	fputs(buf, to);
}
