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
//a vertex kernel's (P_VEC , nir_vec.h) : %3.lo %3.hi a half , %3[1] a lane
//every node prints its id (garbage nodes , not in seq , don't print) , attributes only when not 0 . ';' starts a comment
#include "hreg.h"
#include "nir_vec.h"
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
		pf(b, " sm=%u", f.smap[id]);
	//G : the fields , for reading
	if (is_gop(n.op) && n.op != OP_g_invalid)
	{
		const gisa::op_desc& d = gisa::desc(n.op);
		pf(b, " ;");
		for (u32 k = 0; k < d.nopr; k++)
			pf(b, " %s=%d", fk_names[d.opr[k].kind], (s32)gisa::field(n.op, d.opr[k].kind, f.aux[id]));
	}
	pf(b, "\n");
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
	pf(b, "rgn @%08X mtag=0x%04X props=0x%X", f.pc0, f.mtag, f.props & (P_GIR | P_MIR | P_SSA | P_DEADF | P_SLOTMODE | P_HIR | P_RA | P_VEC));
	if (f.hd)
		pf(b, " host=%s", f.hd->name);
	if (f.nspill)
		pf(b, " nspill=%u", f.nspill);
	pf(b, "\n");
	for (u32 i = 0; i < f.ng; i++)
	{
		const ginsn& g = f.g[i];
		pf(b, "gi %u @%08X %08X +%u", i, g.gpc, g.word, g.ofs);
		if (g.gfl)
			pf(b, " fl=0x%X", g.gfl);
		pf(b, " ; %s\n", gisa::desc(g.gop).name);
	}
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
			p_node(b, f, f.seq[i]);
	}
	return b.len;
}

void nir_dump(const nfn& f, FILE* to)
{
	static char buf[1 << 20];
	nir_print(f, buf, sizeof(buf));
	fputs(buf, to);
}
