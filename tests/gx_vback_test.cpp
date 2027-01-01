//the encoder of the vertex kernels' rows (jit/a32_vec.h) against an oracle : random forms of every row (types , halves , lanes , numbers ,
//registers , addresses) , their words against llvm-mc's for the same text where there is one , and a sum of all of them on every
//host . what the check lets through has an insn , what it doesn't has none
//then random regions through the back end (gx/xf/xk_back.cpp) , NGC_VB_N of them : on an arm the same bits as each row on its own w/ all
//values in memory , and faults planted in its plan : it stops , or the bits are the same
#include "unit.h"
#include "gc/gx/xf/xk.h"
#include "gc/jit/a32_vec.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/jit.h"
#include "gc/jit/pass.h"
#include "gc/jit/ra.h"
#include <stdarg.h>
#include <new>
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#define VB_POPEN 1
#endif
#if defined(__arm__) && defined(__ARM_NEON)
#include <sys/mman.h>
#define VB_RUN 1
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static nir_arena* ar;
static u32 rs;
static u32 rnd(u32 n)
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return (u32)((u64)rs * n >> 32);
}

//---- the texts
#define VB_N 200000
struct vtxt
{
	char s[VB_N * 48];
	u32 n, len;
	u32 w[VB_N];
};
static vtxt* tx;
struct sbuf
{
	char s[256];
	u32 n;
};
static void sp(sbuf& b, const char* fmt, ...) NGC_PRINTF(2, 3);
static void sp(sbuf& b, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	b.n += (u32)vsnprintf(b.s + b.n, sizeof(b.s) - b.n, fmt, a);
	va_end(a);
}
static u32 dreg(const nfn& f, opnd o)
{
	const u32 h = f.hreg[val_id(o)][val_res(o)];
	return hr_cls(h) == A32C_Q ? hr_reg(h) * 2 + (val_sel(o) == XS_HI) : hr_reg(h);
}
static void s_val(sbuf& b, const nfn& f, opnd o, u32 el)
{
	const u32 h = f.hreg[val_id(o)][val_res(o)], s = val_sel(o);
	if (s >= XS_LANE)
		sp(b, "d%u[%u]", dreg(f, o) + (s - XS_LANE) / (64 / el), (s - XS_LANE) % (64 / el));
	else if (hr_cls(h) == A32C_Q && !s)
		sp(b, "q%u", hr_reg(h));
	else if (hr_cls(h) == A32C_G)
		sp(b, "%s", a32_gname[hr_reg(h)]);
	else
		sp(b, "d%u", dreg(f, o));
}
//a row's text . $ and : d a b c the result and operands , e f as d registers (the result's other half , ..) , t i32 / f32 , g s32 / f32 ,
//s s32 / u32 (XVA_U) / f32 , n 32 , W H the same twice and half as wide , x the aux's low byte , y .. in hex
static const struct
{
	u16 op;
	const char* t;
} kT[] = {
	{ OP_a32_vadd, "vadd.$t $d, $a, $b" },
	{ OP_a32_vsub, "vsub.$t $d, $a, $b" },
	{ OP_a32_vmul, "vmul.$t $d, $a, $b" },
	{ OP_a32_vmla, "vmla.$t $d, $b, $c" },
	{ OP_a32_vneg, "vneg.$g $d, $a" },
	{ OP_a32_vabs, "vabs.$g $d, $a" },
	{ OP_a32_vmin, "vmin.$s $d, $a, $b" },
	{ OP_a32_vmax, "vmax.$s $d, $a, $b" },
	{ OP_a32_vrecpe, "vrecpe.f32 $d, $a" },
	{ OP_a32_vrecps, "vrecps.f32 $d, $a, $b" },
	{ OP_a32_vrsqrte, "vrsqrte.f32 $d, $a" },
	{ OP_a32_vrsqrts, "vrsqrts.f32 $d, $a, $b" },
	{ OP_a32_vand, "vand $d, $a, $b" },
	{ OP_a32_vorr, "vorr $d, $a, $b" },
	{ OP_a32_veor, "veor $d, $a, $b" },
	{ OP_a32_vbic, "vbic $d, $a, $b" },
	{ OP_a32_vmvn, "vmvn $d, $a" },
	{ OP_a32_vbsl, "vbsl $d, $b, $c" },
	{ OP_a32_vorri, "vorr.i32 $d, #$y" },
	{ OP_a32_vbici, "vbic.i32 $d, #$y" },
	{ OP_a32_vdup, "vdup.$n $d, $a" },
	{ OP_a32_vdupr, "vdup.$n $d, $a" },
	{ OP_a32_vmov, "vmov $d, $a" },
	{ OP_a32_vins, "vmov $f, $b" },
	{ OP_a32_vshl, "vshl.i$n $d, $a, #$x" },
	{ OP_a32_vshr, "vshr.$s $d, $a, #$x" },
	{ OP_a32_vsra, "vsra.$s $d, $b, #$x" },
	{ OP_a32_vsli, "vsli.$n $d, $b, #$x" },
	{ OP_a32_vshlv, "vshl.$s $d, $a, $b" },
	{ OP_a32_vmovn, "vmovn.i$W $d, $a" },
	{ OP_a32_vshrn, "vshrn.i$W $d, $a, #$x" },
	{ OP_a32_vmovl, "vmovl.$H $d, $a" },
	{ OP_a32_vmull, "vmull.$H $d, $a, $b" },
	{ OP_a32_vaddw, "vaddw.$H $d, $a, $b" },
	{ OP_a32_vqadd, "vqadd.$s $d, $a, $b" },
	{ OP_a32_vtrn, "vtrn.$n $d, $e" },
	{ OP_a32_vzip, "vzip.$n $d, $e" },
	{ OP_a32_vuzp, "vuzp.$n $d, $e" },
	{ OP_a32_vswp, "vswp $g1, $h0" },
	{ OP_a32_vrev, "vrev$x.$n $d, $a" },
	{ OP_a32_xrev, "rev $d, $a" },
	{ OP_a32_xand, "and $d, $a, #$y" },
	{ OP_a32_xmla, "mla $d, $b, $c, $a" },
};
//.. and the memory rows' and the others'
static bool text(sbuf& b, const nfn& f, const u16* ids, u32 k, const xv_at& m)
{
	const u32 id = ids[0], x = f.aux[id], el = xv_el(f.n[id].ty);
	const irn& n = f.n[id];
	const opnd d = mk_val(id, 0);
	const char* u = x & XVA_U ? "u" : "s";
	const char* rn = m.rn < 16 ? a32_gname[m.rn] : "?";
	b.n = 0;
	for (const auto& t : kT)
		if (t.op == n.op)
		{
			for (const char* c = t.t; *c; c++)
			{
				if (*c != '$')
				{
					sp(b, "%c", *c);
					continue;
				}
				switch (*++c)
				{
				case 'd':
					s_val(b, f, d, el);
					break;
				case 'e':
					s_val(b, f, mk_val(id, 1), el);
					break;
				case 'a':
				case 'b':
				case 'c':
					s_val(b, f, n.a[*c - 'a'], el);
					break;
				case 'f':
					sp(b, "d%u", dreg(f, d) + x);
					break;
				case 'g':
					if (n.op == OP_a32_vswp)
						sp(b, "d%u", dreg(f, d) + *++c - '0');
					else
						sp(b, "%s%u", xv_flt(n.ty) ? "f" : "s", el);
					break;
				case 'h':
					sp(b, "d%u", dreg(f, mk_val(id, 1)) + *++c - '0');
					break;
				case 't':
					sp(b, "%s%u", xv_flt(n.ty) ? "f" : "i", el);
					break;
				case 's':
					sp(b, "%s%u", xv_flt(n.ty) ? "f" : u, el);
					break;
				case 'n':
					sp(b, "%u", el);
					break;
				case 'W':
					sp(b, "%u", el * 2);
					break;
				case 'H':
					sp(b, "%s%u", u, el / 2);
					break;
				case 'x':
					sp(b, "%u", x & 0xFF);
					break;
				case 'y':
					sp(b, "0x%x", x);
					break;
				}
			}
			return true;
		}
	const auto at = [&](u32 al) {
		sp(b, "}, [%s", rn);
		if (al)
			sp(b, ":%u", al);
		sp(b, "]%s", m.wb == XW_SIZE ? "!" : "");
		if (m.wb < 16 && m.wb != XW_NONE && m.wb != XW_SIZE)
			sp(b, ", %s", a32_gname[m.wb]);
	};
	const u32 by = xv_bytes(f, ids, k), al = 8u << m.al;
	switch (n.op)
	{
	case OP_a32_vcvtf:
	case OP_a32_vcvti:
		sp(b, n.op == OP_a32_vcvtf ? "vcvt.f32.%s32 " : "vcvt.%s32.f32 ", u);
		s_val(b, f, d, el);
		sp(b, ", ");
		s_val(b, f, n.a[0], el);
		if (x & 0xFF)
			sp(b, ", #%u", x & 0xFF);
		return true;
	case OP_a32_vqmovn:
		sp(b, "%s%u ", x & XVA_SU ? "vqmovun.s" : x & XVA_U ? "vqmovn.u"
		                                                    : "vqmovn.s",
		   el * 2);
		s_val(b, f, d, el);
		sp(b, ", ");
		s_val(b, f, n.a[0], el);
		return true;
	case OP_a32_vcmp:
	case OP_a32_vcmpz:
	case OP_a32_vcabs: {
		static const char* const c[5] = { "eq", "ge", "gt", "le", "lt" };
		sp(b, "v%sc%s.f32 ", n.op == OP_a32_vcabs ? "a" : "", x < 5 ? c[x] : "?");
		s_val(b, f, d, el);
		sp(b, ", ");
		s_val(b, f, n.a[0], el);
		sp(b, ", ");
		if (n.op == OP_a32_vcmpz)
			sp(b, "#0");
		else
			s_val(b, f, n.a[1], el);
		return true;
	}
	case OP_a32_vimm: {
		const u32 i = xv_imm(x);
		f32 v;
		memcpy(&v, &x, 4);
		sp(b, "%s ", i >> 12 & 1 ? "vmvn.i32" : (i >> 8 & 15) == 14   ? "vmov.i8"
		                                        : (i >> 8 & 15) == 15 ? "vmov.f32"
		                                                              : "vmov.i32");
		s_val(b, f, d, el);
		if (!(i >> 12 & 1) && (i >> 8 & 15) == 15)
			sp(b, ", #%.8f", v);
		else
			sp(b, ", #0x%x", i >> 12 & 1 ? ~x : (i >> 8 & 15) == 14 ? x & 0xFF
			                                                        : x);
		return true;
	}
	case OP_a32_vld1:
	case OP_a32_vst1:
	case OP_a32_vldh: {
		const bool st = n.op == OP_a32_vst1;
		const u32 r = st ? dreg(f, n.a[0]) : dreg(f, d) + (n.op == OP_a32_vldh ? xvm_x(x) : 0);
		sp(b, "%s.%u {d%u", st ? "vst1" : "vld1", st ? 32 : el, r);
		if (by == 16)
			sp(b, ", d%u", r + 1);
		at(al >= by * 8 ? by * 8 : al >= 64 ? 64
		                                    : 0);
		return true;
	}
	case OP_a32_vlda:
		sp(b, "vld1.%u {d%u[]", el, dreg(f, d));
		if (xv_size(n.ty) == 16)
			sp(b, ", d%u[]", dreg(f, d) + 1);
		at(el > 8 && al >= el ? el : 0);
		return true;
	case OP_a32_vldl:
	case OP_a32_vstl: {
		const bool st = n.op == OP_a32_vstl;
		const u32 l = pool_idx(n.a[0]), c = st ? list_len(f, l) : 1, i = xvm_x(x);
		sp(b, "%s%u.%u {", st ? "vst" : "vld", c, el);
		for (u32 j = 0; j < c; j++)
			sp(b, "%sd%u[%u]", j ? ", " : "", dreg(f, st ? list_at(f, l, j) : d) + i / (64 / el), i % (64 / el));
		u32 z = c == 3 ? 0 : c * el;
		if (z == 128 && al == 64)
			z = 64;
		at(z > 8 && al >= z ? z : 0);
		return true;
	}
	case OP_a32_vldc:
		if (k == 1 && m.wb == XW_NONE)
		{
			for (u32 i = 0; i < by / 8; i++)
				sp(b, "%svldr d%u, [%s, #%d]", i ? "\n" : "", dreg(f, d) + i, rn, m.ofs + (s32)i * 8);
			return true;
		}
		sp(b, "vldmia %s%s, {", rn, m.wb == XW_SIZE ? "!" : "");
		for (u32 i = 0; i < by / 8; i++)
			sp(b, "%sd%u", i ? ", " : "", dreg(f, d) + i);
		sp(b, "}");
		return true;
	case OP_a32_vspl:
	case OP_a32_vfil:
		for (u32 i = 0; i < by / 8; i++)
			sp(b, "%s%s d%u, [%s, #%d]", i ? "\n" : "", n.op == OP_a32_vspl ? "vstr" : "vldr", dreg(f, n.op == OP_a32_vspl ? n.a[0] : d) + i, rn, m.ofs + (s32)i * 8);
		return true;
	case OP_a32_xld:
		if (k > 1)
		{
			sp(b, "ldm %s%s, {", rn, m.wb == XW_SIZE ? "!" : "");
			for (u32 i = 0; i < k; i++)
				sp(b, "%s%s", i ? ", " : "", a32_gname[hr_reg(f.hreg[ids[i]][0])]);
			sp(b, "}");
			return true;
		}
		//fall through
	case OP_a32_xldc:
	case OP_a32_xldb:
	case OP_a32_xldh:
	case OP_a32_xst:
		sp(b, "%s %s, [%s, #%d]", n.op == OP_a32_xldb ? "ldrb" : n.op == OP_a32_xldh  ? "ldrh"
		                                                         : n.op == OP_a32_xst ? "str"
		                                                                              : "ldr",
		   a32_gname[hr_reg(n.op == OP_a32_xst ? f.hreg[val_id(n.a[0])][0] : f.hreg[id][0])], rn, m.ofs);
		return true;
	case OP_a32_xpld:
		sp(b, "pld [%s, #%d]", rn, m.ofs);
		return true;
	case OP_a32_xadd:
		sp(b, "add ");
		s_val(b, f, d, 0);
		sp(b, ", ");
		s_val(b, f, n.a[0], 0);
		sp(b, ", ");
		s_val(b, f, n.a[1], 0);
		if (x)
			sp(b, ", lsl #%u", x);
		return true;
	}
	return false;
}
static void add_text(const sbuf& b, const u8* p, u32 len)
{
	u32 lines = 1;
	for (const char* c = b.s; *c; c++)
		lines += *c == '\n';
	if (lines * 4 != len)
	{
		fails++;
		printf("FAIL %u bytes for %s\n", len, b.s);
		return;
	}
	if (tx->n + lines > VB_N || tx->len + b.n + 2 > sizeof(tx->s))
	{
		fails++;
		printf("FAIL no room for the texts\n");
		return;
	}
	for (u32 i = 0; i < lines; i++, p += 4)
		tx->w[tx->n++] = p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24;
	memcpy(tx->s + tx->len, b.s, b.n);
	tx->len += b.n;
	tx->s[tx->len++] = '\n';
}

//---- a random form of row op : its node , behind the ones its operands come from
static u32 rtype(u32 z)
{
	return (z == 16 ? (u32)T_V4F32 : (u32)T_D2F32) + rnd(4);
}
static u32 raux(u32 op, u32 ty)
{
	const u32 el = xv_el(ty) ? xv_el(ty) : 8, l = xv_size(ty) * 8 / el, U = rnd(2) ? XVA_U : 0;
	switch (op)
	{
	case OP_a32_vmin:
	case OP_a32_vmax:
		return xv_flt(ty) ? 0 : U;
	case OP_a32_vmovl:
	case OP_a32_vmull:
	case OP_a32_vaddw:
	case OP_a32_vqadd:
	case OP_a32_vshlv:
		return U;
	case OP_a32_vqmovn:
		return rnd(3) * XVA_U;
	case OP_a32_vcvtf:
	case OP_a32_vcvti:
		return U | rnd(33);
	case OP_a32_vcmp:
		return rnd(3);
	case OP_a32_vcmpz:
		return rnd(5);
	case OP_a32_vcabs:
		return 1 + rnd(2);
	case OP_a32_vorri:
	case OP_a32_vbici:
		return (1 + rnd(255)) << rnd(4) * 8;
	case OP_a32_vimm: {
		const u32 b = rnd(256), s = rnd(4) * 8;
		switch (rnd(6))
		{
		case 0:
			return b << s;
		case 1:
			return ~(b << s);
		case 2:
			return b * 0x01010101;
		case 3:
			return (b >> 7) << 31 | (b & 64 ? 0x3E000000 : 0x40000000) | (b & 63) << 19;
		case 4:
			return rnd(2) ? b << 8 | 0xFF : b << 16 | 0xFFFF;
		}
		return ~(rnd(2) ? b << 8 | 0xFF : b << 16 | 0xFFFF);
	}
	case OP_a32_vins:
		return rnd(2);
	case OP_a32_vshl:
	case OP_a32_vsli:
		return rnd(el);
	case OP_a32_vshr:
	case OP_a32_vsra:
		return U | (1 + rnd(el));
	case OP_a32_vshrn:
		return 1 + rnd(el);
	case OP_a32_vrev:
		return 16u << rnd(3);
	case OP_a32_vldh:
		return XVM(0, rnd(2));
	case OP_a32_vldl:
	case OP_a32_vstl:
		return XVM(0, rnd(l));
	case OP_a32_vspl:
	case OP_a32_vfil:
		return rnd(XV_SLOTS);
	case OP_a32_xand:
		return (1 + rnd(255)) << rnd(13) * 2;
	case OP_a32_xadd:
		return rnd(32);
	}
	return 0;
}
static u8 rreg(u32 c)
{
	static const u8 g[14] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14 };
	return mk_hr(c, c == A32C_G ? g[rnd(14)] : rnd(c == A32C_Q ? 16 : 32));
}
//its ids , how many
static u32 form(nfn& f, u32 op, u32 ty, u16* ids)
{
	xv_begin(f, ar);
	const u32 z = xv_size(ty);
	const u16 p = nb_add(f, OP_a32_xarg, T_PTR, 0, 0, 0, XVM(16, 0), NIR_NOGI), i0 = nb_add(f, OP_a32_xld, T_I32, mk_val(p, 0), 0, 0, 4, NIR_NOGI), i1 = nb_add(f, OP_a32_xldc, T_I32, 0, 0, 0, 0, NIR_NOGI);
	opnd a[3] = {};
	u32 k = 0;
	const auto val = [&](u32 z) {
		const u16 v = nb_add(f, OP_a32_vld1, (u8)rtype(z), mk_val(p, 0), 0, 0, 0, NIR_NOGI);
		f.hreg[v][0] = rreg(z == 16 ? A32C_Q : A32C_D);
		return mk_val(v, 0);
	};
	const auto half = [&](u32 z) {
		const u32 s = z == 8 ? rnd(3) : 0;
		return s ? mk_sel(val(16), s) : val(z);
	};
	const auto lane = [&](u32 el) {
		const u32 z = 8u << rnd(2);
		//(a lane has 3 bits)
		const opnd v = val(z);
		return mk_lane(v, rnd(z * 8 / el) & 7);
	};
	for (const char* s = xvi(op).shape; *s && *s != '>'; s++)
	{
		if (*s == ' ' || *s == '?')
			continue;
		const u32 q = k;
		k++;
		if (s[1] == '?' && rnd(2))
			continue;
		switch (*s)
		{
		case 'p':
			a[q] = mk_val(p, 0);
			break;
		case 'r':
			a[q] = mk_val(q == 1 ? i1 : i0, 0);
			break;
		case 'L': {
			opnd l[4];
			const u32 c = 1 + rnd(4);
			for (u32 i = 0; i < c; i++)
			{
				const u16 v = nb_add(f, OP_a32_vld1, (u8)ty, mk_val(p, 0), 0, 0, 0, NIR_NOGI);
				l[i] = mk_val(v, 0);
				f.hreg[v][0] = i ? f.hreg[v - 1][0] + (hr_reg(f.hreg[v - 1][0]) < (z == 16 ? 15 : 31)) : rreg(z == 16 ? A32C_Q : A32C_D);
			}
			a[q] = mk_pool(nir_list(f, l, c));
			break;
		}
		case 'n':
			a[q] = half(z / 2);
			break;
		case 'w':
			a[q] = val(z == 8 ? 16 : 8);
			break;
		case 'q':
			a[q] = val(16);
			break;
		case 's':
			a[q] = xv_el(ty) == 32 && rnd(2) ? lane(32) : half(z);
			break;
		case 'l':
			a[q] = lane(xv_el(ty));
			break;
		case 'a':
			a[q] = half(8u << rnd(2));
			break;
		default: {
			bool tied = false;
			for (u32 r = 0; r < kOps[op].nr; r++)
				tied |= hopi(op).r[r].k == HK_TIED && hopi(op).r[r].reg == q;
			a[q] = tied ? val(z) : half(z);
		}
		}
	}
	f.hreg[p][0] = rreg(A32C_G);
	f.hreg[i0][0] = rreg(A32C_G);
	f.hreg[i1][0] = rreg(A32C_G);
	u32 n = 1;
	if (op == OP_a32_vldc || op == OP_a32_xld)
		n = 1 + rnd(4);
	const u32 x = raux(op, ty), rc = ty == T_NONE ? 0 : hd_cls(kA32, ty);
	for (u32 i = 0; i < n; i++)
	{
		ids[i] = nb_add(f, (u16)op, (u8)ty, a[0], a[1], a[2], n > 1 ? XVM((s32)(i * (op == OP_a32_xld ? 4 : z)), 7) : x, NIR_NOGI);
		for (u32 r = 0; r < kOps[op].nr; r++)
			f.hreg[ids[i]][r] = i ? f.hreg[ids[i] - 1][r] + 1 : hopi(op).r[r].k == HK_TIED && a[hopi(op).r[r].reg] ? f.hreg[val_id(a[hopi(op).r[r].reg])][0]
			                                                                                                       : rreg(rc);
	}
	nb_end(f);
	f.props |= P_RA;
	return n;
}
static xv_at rat(const nfn& f, const u16* ids, u32 n)
{
	xv_at m = { (u8)hr_reg(rreg(A32C_G)), XW_NONE, (u8)rnd(6), 0 };
	const u32 op = f.n[ids[0]].op;
	if (op == OP_a32_vspl || op == OP_a32_vfil)
	{
		m.rn = A_SP;
		m.ofs = (s32)f.aux[ids[0]] * 16;
	}
	else if (n == 1 && op >= OP_a32_vldc && op != OP_a32_vst1 && op != OP_a32_vstl)
		m.ofs = op == OP_a32_xldh ? (s32)rnd(511) - 255 : op == OP_a32_vldc ? ((s32)rnd(500) - 250) * 4
		                                                                    : (s32)rnd(8191) - 4095;
	else if (op < OP_a32_vldc || op == OP_a32_vst1 || op == OP_a32_vstl)
	{
		m.wb = rnd(3) ? rnd(2) ? XW_NONE : XW_SIZE : (u8)hr_reg(rreg(A32C_G));
		if (m.wb == m.rn)
			m.wb = XW_NONE;
	}
	else if (rnd(2))
		m.wb = XW_SIZE;
	return m;
}
#define VB_SUM 0x6619329Cu
#define VB_RSUM 0xCDEE349Bu
//does the row make this type at all
static bool v_type_ok(u32 op, u32 ty)
{
	const char* s = strchr(xvi(op).shape, '>') + 1;
	while (*s == ' ')
		s++;
	return *s == 'p' ? ty == T_PTR : *s == 'r'                   ? ty == T_I32
	                                 : *s == 'x'                 ? ty == T_I32 || ty == T_PTR
	                                   : *s || op == OP_a32_vstl ? xv_size(ty) != 0
	                                                             : ty == T_NONE;
}
static void t_enc()
{
	static u32 cnt[XV_LAST - XV_FIRST + 1][2];
	memset(cnt, 0, sizeof(cnt));
	u32 sum = 0;
	char err[256];
	for (u32 op = XV_FIRST; op <= XV_LAST; op++)
		for (u32 t = 0; t < 4000 && op != OP_a32_xarg; t++)
		{
			nfn f;
			u16 ids[8];
			const u32 ty = rnd(8) ? T_V4F32 + rnd(8) : rnd(3) ? rnd(2) ? T_I32 : T_PTR
			                                                  : T_NONE;
			if (!v_type_ok(op, ty))
				continue;
			const u32 n = form(f, op, ty, ids);
			xv_at m = rat(f, ids, n);
			const bool ok = xv_valid(f, err, sizeof(err));
			u32 l = 0;
			for (u32 i = 0; i < n && n > 1 && op == OP_a32_xld; i++)
				l |= 1u << hr_reg(f.hreg[ids[i]][0]);
			if (l >> m.rn & 1)
				m.wb = XW_NONE;
			u8 b[32];
			cbuf c;
			cb_init(c, b, sizeof(b), 0);
			const bool e = xv_emit(c, f, ids, n, m) && !c.oflow;
			cnt[op - XV_FIRST][e]++;
			//(sp in an ldm's list : the check has no place for it , a random list's neighbours may go there)
			const bool sp_ = l >> 13 & 1 || l >> 15;
			if (e != ok && !(sp_ && !e))
			{
				if (fails++ < 20)
				{
					printf("FAIL %s : %s , the check says %s\n", op_name(op), e ? "encoded" : "no insn", ok ? "ok" : err);
					nir_dump(f, stdout);
				}
				continue;
			}
			if (!e)
				continue;
			for (u32 i = 0; i < c.len; i++)
				sum = sum * 16777619 + b[i];
			sbuf s;
			if (!text(s, f, ids, n, m))
			{
				fails++;
				printf("FAIL no text for %s\n", op_name(op));
				break;
			}
			add_text(s, b, c.len);
		}
	for (u32 op = XV_FIRST; op <= XV_LAST; op++)
		if (op != OP_a32_xarg && cnt[op - XV_FIRST][1] < 100)
		{
			fails++;
			printf("FAIL %s : %u forms\n", op_name(op), cnt[op - XV_FIRST][1]);
		}
	printf("  words' sum %08X\n", sum);
	//(llvm-mc said they're right when this was written)
	CHECK(sum == VB_SUM);
}
static void t_oracle()
{
#if VB_POPEN
	const char* mc = jit_llvm_mc();
	if (!mc)
	{
		printf("  llvm-mc not found , only the sum was checked\n");
		return;
	}
	char src[64], cmd[320], efn[80];
	const char* td = getenv("TMPDIR");
	snprintf(src, sizeof(src), "%s/ngc_vb_XXXXXX", td && strlen(td) < 45 ? td : "/tmp");
	const int fd = mkstemp(src);
	if (fd < 0)
		return;
	CHECK(write(fd, tx->s, tx->len) == (ssize_t)tx->len);
	close(fd);
	snprintf(efn, sizeof(efn), "%s.err", src);
	snprintf(cmd, sizeof(cmd), "%s --triple=armv7a-linux-gnueabihf -mattr=+neon,+vfp3 --show-encoding %s 2> %s", mc, src, efn);
	FILE* p = popen(cmd, "r");
	u32 k = 0, bad = 0, err = 0;
	static char line[1024];
	while (p && fgets(line, sizeof(line), p))
	{
		const char* e = strstr(line, "encoding: [");
		if (!e)
			continue;
		u32 w = 0, n = 0;
		for (const char* q = e + 11; *q && *q != ']' && n < 4;)
			if (q[0] == '0' && q[1] == 'x')
				w |= (u32)strtoul(q, (char**)&q, 16) << 8 * n++;
			else
				q++;
		if (k < tx->n && w != tx->w[k] && ++bad <= 16)
			printf("  llvm-mc %08X , ours %08X :%s", w, tx->w[k], line);
		k++;
	}
	if (p)
		pclose(p);
	FILE* ef = fopen(efn, "r");
	while (ef && fgets(line, sizeof(line), ef))
		if (strstr(line, ": error") && ++err <= 8)
		{
			printf("  %s", line);
			if (fgets(line, sizeof(line), ef))
				printf("  %s", line);
		}
	if (ef)
		fclose(ef);
	unlink(efn);
	unlink(src);
	CHECK(!err && !bad && k == tx->n);
	printf("  %u words against %s : %u differ , %u errors\n", k, mc, bad, err);
#endif
}
//registers and numbers out of a field : a lane past d15 , an odd list , too far
static void t_no()
{
	nfn f;
	xv_begin(f, ar);
	const u16 a = nb_add(f, OP_a32_vimm, T_V4F32, 0, 0, 0, 0, NIR_NOGI), b = nb_add(f, OP_a32_vimm, T_D2F32, 0, 0, 0, 0, NIR_NOGI);
	const u16 m = nb_add(f, OP_a32_vmul, T_V4F32, mk_val(a, 0), mk_lane(mk_val(b, 0), 1), 0, 0, NIR_NOGI);
	const u16 k = nb_add(f, OP_a32_vldc, T_D2F32, 0, 0, 0, 0, NIR_NOGI);
	nb_end(f);
	f.hreg[a][0] = f.hreg[m][0] = mk_hr(A32C_Q, 15);
	f.hreg[k][0] = mk_hr(A32C_D, 31);
	u8 p[64];
	cbuf c;
	cb_init(c, p, sizeof(p), 0);
	const xv_at no = { 0, XW_NONE, 0, 0 };
	for (u32 d = 0; d < 32; d++)
	{
		f.hreg[b][0] = mk_hr(A32C_D, d);
		c.len = 0;
		CHECK(xv_emit(c, f, &m, 1, no) == (d < 16) && c.len == (d < 16 ? 4u : 0u));
	}
	f.hreg[b][0] = HR_NONE;
	CHECK(!xv_emit(c, f, &m, 1, no));
	xv_at t = { 2, XW_NONE, 0, 1020 };
	CHECK(xv_emit(c, f, &k, 1, t));
	t.ofs = 1024;
	CHECK(!xv_emit(c, f, &k, 1, t));
	t.ofs = 2;
	CHECK(!xv_emit(c, f, &k, 1, t));
	t = { A_SP, XW_NONE, 0, 0 };
	CHECK(!xv_emit(c, f, &k, 1, t));
	for (s32 v = -1200; v <= 1200; v++)
	{
		c.len = 0;
		const u32 n = xv_move(c, 4, 4, v);
		CHECK(n <= 2 && c.len == n * 4);
		s32 g = 0;
		for (u32 i = 0; i < n; i++)
		{
			const u32 w = cb_get32(c, i * 4), r = (w >> 8 & 15) * 2, x = w & 0xFF, y = r ? x >> r | x << (32 - r) : x;
			g += (w >> 21 & 15) == AD_SUB ? -(s32)y : (s32)y;
		}
		CHECK(g == v);
	}
	//the jit's passes don't take one
	char err[256];
	CHECK(!pm_run(f, *jit_profile_find("irint"), err, sizeof(err)) && strstr(err, "a vertex kernel"));
	CHECK(!ra_run(f, kA32) && strstr(nir_fail_msg(f), "a vertex kernel"));
	nfn_init(f, ar);
	CHECK(nir_parse(f, "rgn @80003100 mtag=0x0000 props=0x80 host=a32\nb0 @80003100 succ=-,-\n  %0:v4f32 = a32_vimm aux=0x0\n", err, sizeof(err)));
	nb_begin(f);
	nb_at(f, 0);
	nb_keep(f, 0);
	nb_add(f, OP_h_exit, T_NONE, mk_imm(0), 0, 0, 0, NIR_NOGI);
	nb_end(f);
	CHECK(!nir_validate(f, err, sizeof(err)) && strstr(err, "a vertex kernel"));
	printf("  %s\n", err);
}

//---- random regions through the back end . on an arm : against each row on its own w/ all values in memory
#define RO_STEP 1024
static nir_arena* ar2;
struct rgen
{
	nfn& f;
	opnd v[2][600];//d , q
	u32 nv[2];
	bool used[1200], inl[1200];
	opnd p[8], i[8];
	u32 np, ni, lim;
	//(in braces : from left to right w/ every compiler , the random numbers in it too)
	struct row
	{
		u32 op, ty;
		opnd a, b, c;
		u32 aux;
	};
	opnd add(const row& r_)
	{
		const u32 op = r_.op, ty = r_.ty, aux = r_.aux;
		const opnd a = r_.a, b = r_.b, c = r_.c;
		const opnd o = mk_val(nb_add(f, (u16)op, (u8)ty, a, b, c, aux, NIR_NOGI), 0);
		for (u32 r = 0; r < kOps[op].nr && xv_size(ty) && op != OP_a32_vstl; r++)
			v[xv_size(ty) == 16][nv[xv_size(ty) == 16]++] = o | (r ? OV_RES1 : 0);
		return o;
	}
	opnd use(opnd o)
	{
		used[val_id(o) * 2 + val_res(o)] = true;
		return o;
	}
	opnd vec(u32 z)
	{
		const u32 q = z == 16, n = nv[q], w = rnd(5) ? 10 : n;
		return use(v[q][n - 1 - rnd(n < w ? n : w)]);
	}
	void push(opnd* l, u32& n, opnd o)
	{
		if (n == lim)
			memmove(l, l + 1, (lim - 1) * sizeof(opnd)), n--;
		l[n++] = o;
	}
};
//what it reads : 4 pointers into a stream (-512 .. 511 of each) , 1024 bytes of constants
static void region(nfn& f)
{
	static rgen g = { f, {}, {}, {}, {}, {}, {}, 0, 0, 3 };
	rgen& G = *new (&g) rgen{ f, {}, {}, {}, {}, {}, {}, 0, 0, 3 };
	xv_begin(f, ar);
	const opnd s = G.add({ OP_a32_xarg, T_PTR, 0, 0, 0, XVM(16, XK_AS) });
	//(many core registers : the count is on the stack)
	const u32 more = rnd(3) == 0 ? 1 + rnd(4) : 0;
	G.lim = more ? 2 + rnd(4) : 3;
	opnd out[10];
	u32 no = 0;
	static const u16 step[5] = { 0, RO_STEP, 64, 16, 8 };
	for (u32 a = XK_AO; a <= XK_AINS; a++)
		if (a == XK_AO || rnd(2))
			out[no++] = G.add({ OP_a32_xarg, T_PTR, 0, 0, 0, XVM(step[a], a) });
	for (u32 k = more ? more : rnd(3) == 0; k--;)
		out[no++] = G.add({ OP_a32_xarg, T_PTR, 0, 0, 0, XVM(RO_STEP, XK_AO) });
	u32 x = 1;
	const bool one = rnd(4) == 0;
	for (u32 k = 0; k < 4; k++)
		G.push(G.p, G.np, G.add({ OP_a32_xld, T_PTR, s, 0, 0, XVM((s32)k * 4, one ? 0 : x) }));
	const auto consts = [&] {
		const u32 n = 1 + rnd(5);
		u32 at = rnd(100) * 8;
		x = x == 9 ? 1 : x + 1;//(numbers come again)
		//(one w/ the same number right before it is another vldm's)
		G.add({ OP_a32_vimm, T_V4I32, 0, 0, 0, rnd(256) });
		for (u32 k = 0, z = 0; k < n; k++)
		{
			//(a q where it can be one)
			const bool q = !(z & 1) && rnd(3) == 0;
			if (z + q > 6)
				break;
			G.add({ OP_a32_vldc, rtype(q ? 16 : 8), 0, 0, 0, XVM((s32)at, x) });
			at += q ? 16 : 8;
			z += 1 + q;
		}
	};
	consts();
	for (u32 k = 0; k < 3; k++)
		G.add({ OP_a32_vld1, rtype(k ? 8 : 16), G.p[rnd(G.np)], 0, 0, XVM((s32)rnd(900) - 480, 0) });
	const u32 n = 5 + rnd(rnd(4) ? 60 : 180);
	for (u32 t = 0; t < n; t++)
	{
		const u32 c = rnd(24);
		if (c == 0)
			consts();
		if (c == 1)
		{
			//an index and a pointer from it
			const u32 op = rnd(2) ? OP_a32_xldb : OP_a32_xldh;
			opnd i = G.add({ op, T_I32, G.p[rnd(G.np)], 0, 0, XVM((s32)rnd(400) - 200, 0) });
			if (rnd(2))
				i = G.add({ OP_a32_xrev, T_I32, i, 0, 0, 0 });
			i = G.add({ OP_a32_xand, T_I32, i, 0, 0, 7 });
			G.push(G.i, G.ni, i);
			const opnd b = G.p[rnd(G.np)];
			//(a pointer from that one again would go past the stream)
			if (f.n[val_id(b)].op == OP_a32_xld)
				G.push(G.p, G.np, rnd(2) ? G.add({ OP_a32_xadd, T_PTR, b, i, 0, rnd(3) }) : G.add({ OP_a32_xmla, T_PTR, b, i, i, 0 }));
			else if (rnd(2))
				G.push(G.i, G.ni, G.add({ OP_a32_xldc, T_I32, 0, 0, 0, rnd(256) * 4 }));
		}
		if (c == 2 && G.ni)
			G.add({ OP_a32_xst, T_NONE, G.i[rnd(G.ni)], out[0], 0, XVM((s32)rnd(100) * 4, 0) });
		if (c == 3)
			G.add({ OP_a32_xpld, T_NONE, G.p[rnd(G.np)], 0, 0, XVM((s32)rnd(200) - 100, 0) });
		if (c == 4)
		{
			//a list , some of its lanes
			const u32 ty = rtype(rnd(3) ? 16 : 8), el = xv_el(ty), q = xv_size(ty) == 16;
			opnd l[4];
			u32 k = 0;
			const u32 w = q && el == 8 ? 1 : 1 + rnd(4);
			for (u32 i = G.nv[q]; i-- && k < w;)
			{
				const opnd o = G.v[q][i];
				if (res_ty(f.n[val_id(o)], val_res(o)) == ty && !G.inl[val_id(o) * 2 + val_res(o)] && rnd(3))
					G.inl[val_id(o) * 2 + val_res(o)] = true, l[k++] = G.use(o);
			}
			if (k)
			{
				const u32 a = rnd(no), st = (u32)xvm_ofs(f.aux[val_id(out[a])]), r = 1 + rnd(4), at = rnd(st / 32 + 1) * 4;
				const u32 L = nir_list(f, l, k);
				for (u32 i = 0; i < r; i++)
				{
					const u32 of = at + i * (st > 64 ? 28 : 0);
					if (of + el / 8 * k <= st)
						G.add({ OP_a32_vstl, ty, mk_pool(rnd(2) ? L : nir_list(f, l, k)), out[a], 0, XVM((s32)of, rnd(xv_size(ty) * 8 / el)) });
				}
			}
		}
		if (c < 5)
			continue;
		//a row as form() makes them , w/ values of here
		nfn h;
		u16 ids[8];
		nir_arena* const a0 = ar;
		char err[128];
		const u32 op = XV_FIRST + rnd(OP_a32_vldc - XV_FIRST), ty = T_V4F32 + rnd(8);
		if (!v_type_ok(op, ty))
			continue;
		ar = ar2;
		form(h, op, ty, ids);
		ar = a0;
		h.props &= ~P_RA;
		if (!xv_valid(h, err, sizeof(err)))
			continue;
		const irn& m = h.n[ids[0]];
		opnd a[3];
		bool ok = true;
		for (u32 k = 0; k < 3; k++)
		{
			a[k] = m.a[k];
			if (!a[k])
				continue;
			const u32 t = h.n[val_id(a[k])].ty;
			if (t == T_PTR)
				a[k] = G.p[rnd(G.np)];
			else if (t == T_I32)
				a[k] = G.ni ? G.i[rnd(G.ni)] : 0, ok &= a[k] != 0;
			else
				a[k] = mk_sel(G.vec(xv_size(t)), val_sel(a[k]));
		}
		if (ok && !a[0] && (op == OP_a32_vins || op == OP_a32_vldh || op == OP_a32_vldl))
		{
			//what isn't there is anything : all of it is made before somebody reads it
			const u32 l = op == OP_a32_vldl ? xv_size(ty) * 8 / xv_el(ty) : 2, x0 = rnd(l), q = xv_size(ty) == 16;
			for (u32 k = 0; k < l; k++)
			{
				const u32 x = (x0 + k) % l;
				a[0] = G.add({ op, ty, a[0], a[1], 0, op == OP_a32_vins ? x : XVM((s32)rnd(900) - 480, x) });
				if (k + 1 < l)
					G.nv[q]--;
			}
			continue;
		}
		if (ok)
			G.add({ op, ty, a[0], a[1], a[2], op >= OP_a32_vld1 ? XVM((s32)rnd(900) - 480, xvm_x(h.aux[ids[0]])) : h.aux[ids[0]] });
	}
	//all that nobody read
	u32 at = 0;
	for (u32 q = 0; q < 2; q++)
		for (u32 i = 0; i < G.nv[q] && at < 63; i++)
			if (!G.used[val_id(G.v[q][i]) * 2 + val_res(G.v[q][i])])
				G.add({ OP_a32_vst1, T_NONE, G.v[q][i], out[rnd(2) && f.aux[val_id(out[no - 1])] == f.aux[val_id(out[0])] ? no - 1 : 0], 0, XVM((s32)at++ * 16, 0) });
	nb_end(f);
}
#if VB_RUN
//void (u8 *values , void** arguments) , a round
static void naive(nfn& f, cbuf& c)
{
	const u32 ns = f.nseq;
	a_push(c, 0x43F0);
	const auto at = [&](u32 v) { a_movk(c, 12, v * 16); a_add(c, 12, 0, a_reg(12)); };
	const auto dummy = [&](opnd o, u32 k) {
		const u32 t = res_ty(f.n[val_id(o)], val_res(o));
		const u16 d = nir_node(f, OP_a32_vimm, (u8)t, 0, 0, 0, 0, NIR_NOGI);
		at(val_id(o) * 2 + val_res(o));
		if (!xv_size(t))
		{
			f.hreg[d][0] = mk_hr(A32C_G, 4 + k);
			a_ldr(c, 4 + k, 12, 0);
			return mk_val(d, 0);
		}
		const bool q = xv_size(t) == 16;
		f.hreg[d][0] = k < 3 ? mk_hr(q ? A32C_Q : A32C_D, q ? k : k * 2) : mk_hr(q ? A32C_Q : A32C_D, q ? 5 + k : 13 + k);
		const u32 r = hr_reg(f.hreg[d][0]) << q;
		a_vldr(c, r, 12, 0);
		if (q)
			a_vldr(c, r + 1, 12, 8);
		return mk_sel(mk_val(d, 0), val_sel(o));
	};
	for (u32 i = 0; i < ns; i++)
	{
		const u32 id = f.seq[i];
		const irn n = f.n[id];
		if (n.op == OP_a32_xarg)
		{
			a_ldr(c, 7, 1, (s32)xvm_x(f.aux[id]) * 4);
			at(id * 2);
			a_str(c, 7, 12, 0);
			continue;
		}
		opnd a[3] = {};
		for (u32 k = 0; k < 3; k++)
			if (okind(n.a[k]) == K_VAL)
				a[k] = dummy(n.a[k], k);
			else if (n.a[k])
			{
				opnd l[4];
				const u32 p = pool_idx(n.a[k]);
				for (u32 j = 0; j < list_len(f, p); j++)
					l[j] = dummy(list_at(f, p, j), 3 + j);
				a[k] = mk_pool(nir_list(f, l, list_len(f, p)));
			}
		const u16 m = nir_node(f, n.op, n.ty, a[0], a[1], a[2], f.aux[id], NIR_NOGI);
		const bool vec = xv_size(n.ty) && n.op != OP_a32_vstl, q = xv_size(n.ty) == 16;
		for (u32 r = 0; r < kOps[n.op].nr && (vec || n.ty != T_NONE) && n.op != OP_a32_vstl; r++)
		{
			const hcon& h = hopi(n.op).r[r];
			f.hreg[m][r] = h.k == HK_TIED && a[h.reg] ? f.hreg[val_id(a[h.reg])][0] : !vec ? mk_hr(A32C_G, 7)
			                                                                          : q  ? mk_hr(A32C_Q, 3)
			                                                                               : mk_hr(A32C_D, 6);
		}
		xv_at t = { 8, XW_NONE, 0, 0 };
		if (n.op >= OP_a32_vld1 && n.op != OP_a32_xrev && n.op != OP_a32_xand && n.op != OP_a32_xadd && n.op != OP_a32_xmla)
		{
			const bool k = n.op == OP_a32_vldc || n.op == OP_a32_xldc;
			const u32 r = n.op == OP_a32_vldh || n.op == OP_a32_vldl || n.op == OP_a32_vst1 || n.op == OP_a32_vstl || n.op == OP_a32_xst ? 5 : 4;
			if (k)
				a_ldr(c, 4, 1, 5 * 4);
			a_movk(c, 12, (u32)xvm_ofs(f.aux[id]));
			a_add(c, 8, r, a_reg(12));
		}
		CHECK(xv_emit(c, f, &m, 1, t));
		for (u32 r = 0; r < kOps[n.op].nr && n.op != OP_a32_vstl && n.ty != T_NONE; r++)
		{
			at(id * 2 + r);
			const u32 h = hr_reg(f.hreg[m][r]) << q;
			if (!vec)
			{
				a_str(c, 7, 12, 0);
				continue;
			}
			a_vstr(c, h, 12, 0);
			if (q)
				a_vstr(c, h + 1, 12, 8);
		}
	}
	a_pop(c, 0x83F0);
	CHECK(!c.oflow && !f.oflow);
}
#define VB_CODE (256 * 1024)
#define VB_R 3
struct rout
{
	alignas(16) u8 o[RO_STEP * VB_R], p[64 * VB_R], xy[16 * VB_R], ins[8 * VB_R + 8];
};
static bool same_bits(xk_fn* fn, const u8* nv, bool say)
{
	static rout r[2];
	alignas(16) static u8 strm[4096], k[1024], val[32 * 1200];
	const u8* s[VB_R * 4];
	for (u32 i = 0; i < sizeof(strm); i++)
		strm[i] = (u8)rnd(256);
	//(mostly numbers one can count with)
	for (u32 i = 0; i + 4 <= sizeof(strm); i += 4)
		if (rnd(4))
		{
			const f32 x = ((s32)rnd(20000) - 10000) / 64.0f;
			memcpy(strm + i, &x, 4);
		}
	for (u32 i = 0; i < sizeof(k); i += 4)
	{
		const f32 x = ((s32)rnd(2000) - 1000) / 256.0f;
		memcpy(k + i, &x, 4);
	}
	for (auto& x : s)
		x = strm + 600 + rnd(2800);
	memset(r, 0xA5, sizeof(r));
	const void* a[6] = { s, r[0].o, r[0].p, r[0].xy, r[0].ins, k };
	for (u32 q = 0; q < VB_R; q++)
	{
		static const u32 step[6] = { 16, RO_STEP, 64, 16, 8, 0 };
		((void (*)(u8*, const void**))(void*)nv)(val, a);
		for (u32 i = 0; i < 6; i++)
			a[i] = (const u8*)a[i] + step[i];
	}
	const xk_out o = { r[1].o, (f32*)(void*)r[1].p, (u32*)(void*)r[1].xy, (u16*)(void*)r[1].ins };
	fn(s, VB_R * 4 - (s32)rnd(4), k, &o);
	const bool ok = !memcmp(&r[0], &r[1], sizeof(rout));
	for (u32 i = 0, m = 0; say && i < sizeof(rout) && m < 8; i++)
		if (((u8*)&r[0])[i] != ((u8*)&r[1])[i])
			m++, printf("    byte %u : %02X , %02X\n", i, ((u8*)&r[0])[i], ((u8*)&r[1])[i]);
	return ok;
}
#endif
static void t_rnd()
{
	xk_bw* w = (xk_bw*)malloc(xk_bw_size);
	static char txt[1 << 17];
	const char* e = getenv("NGC_VB_N");
	const u32 N = e ? (u32)atoi(e) : 300;
	u32 ok = 0, cant = 0, copies = 0, spills = 0, caught = 0, harmless = 0, most = 0, sum = 0;
#if VB_RUN
	u8* mem = (u8*)mmap(0, VB_CODE * 2, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(mem != MAP_FAILED);
#else
	static u8 mem[65536];
#endif
	for (u32 t = 0; t < N; t++)
	{
		rs = (t + 1) * 2654435761u;
		nfn f;
		char err[256];
		region(f);
		if (!nir_validate(f, err, sizeof(err)))
		{
			printf("  region %u : %s\n", t, err);
			CHECK(!"a valid region");
			break;
		}
		nir_print(f, txt, sizeof(txt));
		const auto make = [&](cbuf& c, xk_bres* r) {
			nfn_init(f, ar);
			if (!nir_parse(f, txt, err, sizeof(err)))
			{
				printf("  region %u : %s\n", t, err);
				CHECK(!"text that is read");
			}
			cb_init(c, mem, 65536, 0);
			const qs_par p = { 8, t % 3 ? 0u : 300u, t + 1 };
			return xk_back(f, &p, c, r, w);
		};
		cbuf c;
		xk_bres r;
		if (!make(c, &r))
		{
			cant++;
			if (e)
				printf("  region %u : %s\n", t, r.why);
			continue;
		}
		ok++;
		copies += r.copies;
		spills += r.spills;
		most = r.ins > most ? r.ins : most;
		for (u32 i = 0; i < c.len; i++)
			sum = sum * 16777619 + mem[i];
#if VB_RUN
		nfn g;
		nfn_init(g, ar2);
		CHECK(nir_parse(g, txt, err, sizeof(err)));
		cbuf d;
		cb_init(d, mem + VB_CODE, VB_CODE, 0);
		naive(g, d);
		__builtin___clear_cache((char*)mem, (char*)mem + VB_CODE * 2);
		const u32 r0 = rs;
		if (!same_bits((xk_fn*)(void*)mem, mem + VB_CODE, true))
		{
			printf("  region %u : other bits\n", t);
			CHECK(!"the same bits");
			if (e)
				printf("%s", txt), nir_dump(f, stdout);
			break;
		}
#endif
#if VB_POPEN
		//a fault in it : it stops , or it was none
		for (u32 q = 0; q < 2 && t % 2 == 0; q++)
		{
			fflush(stdout);
			const pid_t p = fork();
			if (p < 0)
				break;
			if (!p)
			{
				//(no core files)
				for (const s32 x : { SIGILL, SIGABRT, SIGTRAP, SIGSEGV, SIGBUS })
					signal(x, [](int) { _exit(5); });
				if (!freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr))
					_exit(3);
				xk_fault = t * 4 + q * 3 + 1;
				if (!make(c, &r))
					_exit(3);
#if VB_RUN
				__builtin___clear_cache((char*)mem, (char*)mem + VB_CODE);
				rs = r0;
				if (!same_bits((xk_fn*)(void*)mem, mem + VB_CODE, false))
					_exit(4);
#endif
				_exit(0);
			}
			int st = 0;
			waitpid(p, &st, 0);
			const bool stop = WIFEXITED(st) && WEXITSTATUS(st) == 5;
			caught += stop;
			harmless += st == 0;
			if (!stop && st)
			{
				printf("  region %u , fault %u : not seen\n", t, t * 4 + q * 3 + 1);
				CHECK(!"a fault that is seen");
			}
		}
#endif
	}
	printf("  %u random regions : %u to code (%u insns at most , %u copies , %u spills) , %u can't ; faults : %u seen , %u were none ; code's sum %08X\n", N, ok, most, copies, spills, cant, caught, harmless, sum);
	CHECK(ok > N * 3 / 4 && caught > harmless);
	//(another one : other orders , not wrong ones)
	CHECK(e || sum == VB_RSUM);
#if VB_RUN
	munmap(mem, VB_CODE * 2);
#endif
	free(w);
}

static int t_vback()
{
	fails = 0;
	rs = 0x1234567;
	ar = nir_arena_new();
	tx = (vtxt*)calloc(1, sizeof(vtxt));
	t_enc();
	t_oracle();
	t_no();
	free(tx);
	ar2 = nir_arena_new();
	t_rnd();
	nir_arena_free(ar2);
	nir_arena_free(ar);
	return fails;
}
UNIT_TEST(gx_vback, t_vback);
