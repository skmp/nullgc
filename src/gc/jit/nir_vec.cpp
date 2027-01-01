#include "nir_vec.h"
#include "a32_regs.h"
#include "gc/gx/xf/xk_poll.h"
#include <stdarg.h>

const xv_row kXv[XV_LAST - XV_FIRST + 1] = {
#define HV(n, s, f, c, sh, q, iq, id, z) { sh, XVQ_##q, iq, id },
#include "ops_a32_vec.def"
#undef HV
};

u32 xv_imm_orr(u32 v)
{
	for (u32 k = 0; k < 4; k++)
		if (v && !(v & ~(0xFFu << k * 8)))
			return (k * 2 + 1) << 8 | (v >> k * 8);
	return ~0u;
}
u32 xv_imm(u32 v)
{
	for (u32 op = 0; op < 2; op++, v = ~v)
	{
		const u32 o = op << 12;
		for (u32 k = 0; k < 4; k++)
			if (!(v & ~(0xFFu << k * 8)))
				return o | (k * 2) << 8 | (v >> k * 8);
		if ((v & 0xFFFF00FF) == 0xFF)
			return o | 12 << 8 | (v >> 8);
		if ((v & 0xFF00FFFF) == 0xFFFF)
			return o | 13 << 8 | (v >> 16);
		if (op)
			break;
		if (v == (v & 0xFF) * 0x01010101)
			return 14 << 8 | (v & 0xFF);
		//sign , not b , b x 5 , 6 bits , zeros
		const u32 e = v >> 25 & 0x3F;
		if (!(v & 0x7FFFF) && (e == 0x20 || e == 0x1F))
			return 15 << 8 | (v >> 24 & 0x80) | (e & 1) << 6 | (v >> 19 & 0x3F);
	}
	return ~0u;
}

void xv_begin(nfn& f, nir_arena* a)
{
	nfn_init(f, a);
	f.props = P_HIR | P_VEC;
	f.hd = &kA32;
	nb_begin(f);
	nb_at(f, nir_blk(f, 0));
}

struct xvs
{
	const nfn* f;
	char* err;
	u32 cap;
	bool bad;
	u32 id;
};
static void ve(xvs& v, const char* fmt, ...) NGC_PRINTF(2, 3);
static void ve(xvs& v, const char* fmt, ...)
{
	if (v.bad)
		return;
	v.bad = true;
	int n = snprintf(v.err, v.cap, "%%%u %s: ", v.id, op_name(v.f->n[v.id].op));
	if (n < 0 || (u32)n >= v.cap)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(v.err + n, v.cap - (u32)n, fmt, ap);
	va_end(ap);
}
//the next word of a shape , 0 : its end
static char v_tok(const char*& s, bool* opt)
{
	while (*s == ' ')
		s++;
	const char c = *s;
	if (!c || c == '>')
		return 0;
	*opt = s[1] == '?';
	s += 1 + *opt;
	return c;
}
//a value : its type (T_NONE : an error was said)
static u32 v_val(xvs& v, opnd o, const u16* pos, u32 at)
{
	const nfn& f = *v.f;
	const u32 d = val_id(o);
	if (okind(o) != K_VAL)
		ve(v, "an operand isn't a value");
	else if (d >= f.nn || pos[d] >= at)
		ve(v, "uses %%%u , not made before it", d);
	else if (val_res(o) >= kOps[f.n[d].op].nr)
		ve(v, "uses result %u of %%%u", val_res(o), d);
	return v.bad ? (u32)T_NONE : res_ty(f.n[d], val_res(o));
}
static u32 v_reg(const nfn& f, opnd o)
{
	const u32 h = f.hreg[val_id(o)][val_res(o)];
	return hr_cls(h) == A32C_Q ? hr_reg(h) * 2 : hr_reg(h);
}
//the bytes shape word c wants , of a row's type w/ sz ; z : it has
static u32 v_size(char c, u32 sz, u32 z)
{
	switch (c)
	{
	case 'n':
		return sz / 2;
	case 'w':
		return sz * 2;
	case 'd':
		return 8;
	case 'q':
		return 16;
	case 'a':
		return z;
	}
	return sz;
}
//the type of a row w/ result word r
static bool v_ty(const irn& n, char r)
{
	switch (r)
	{
	case 0:
		return n.op == OP_a32_vstl ? xv_size(n.ty) != 0 : n.ty == T_NONE;
	case 'p':
		return n.ty == T_PTR;
	case 'r':
		return n.ty == T_I32;
	case 'x':
		return n.ty == T_I32 || n.ty == T_PTR;
	}
	return xv_size(n.ty) != 0;
}
static void v_arg(xvs& v, u32 k, char c, opnd o, const u16* pos, u32 at)
{
	const nfn& f = *v.f;
	const irn& n = f.n[v.id];
	const u32 sz = xv_size(n.ty), ty = v_val(v, o, pos, at), sel = val_sel(o);
	if (v.bad)
		return;
	u32 z = xv_size(ty);
	if (c == 'p' || c == 'r')
	{
		if (ty != (c == 'p' ? T_PTR : T_I32) || sel)
			ve(v, "operand %u is %s", k, nir_ty_name(ty));
		return;
	}
	if (!z)
		return ve(v, "operand %u is %s , no vector", k, nir_ty_name(ty));
	const bool lane = sel >= XS_LANE;
	if (lane && ((c != 's' && c != 'l') || (sel - XS_LANE + 1) * xv_el(n.ty) > z * 8))
		return ve(v, "operand %u : no lane there", k);
	if (c == 'l' && !lane)
		return ve(v, "operand %u wants a lane", k);
	if (lane)
	{
		if (c == 's' && xv_el(n.ty) != 32)
			ve(v, "operand %u : a lane of %s", k, nir_ty_name(n.ty));
		else if (c == 's' && f.props & P_RA && v_reg(f, o) + (sel - XS_LANE) / 2 > 15)
			ve(v, "operand %u : a lane past d15", k);
		return;
	}
	if (sel == 3 || (sel && z != 16))
		return ve(v, "operand %u : no half there", k);
	z = sel ? 8 : z;
	const u32 want = v_size(c, sz, z);
	if (z != want)
		return ve(v, "operand %u has %u bytes , wants %u", k, z, want);
	for (u32 r = 0; r < kOps[n.op].nr; r++)
		if (hopi(n.op).r[r].k == HK_TIED && hopi(n.op).r[r].reg == k)
		{
			if (sel)
				ve(v, "operand %u is tied , no half", k);
			else if (f.props & P_RA && f.hreg[v.id][r] != f.hreg[val_id(o)][val_res(o)])
				ve(v, "result %u isn't in operand %u's register", r, k);
		}
}
//1 .. XV_LIST values of the node's type's size , no other list has one of them . in : a value's list + 1
static void v_list(xvs& v, opnd o, u16* in, const u16* pos, u32 at)
{
	const nfn& f = *v.f;
	if (okind(o) != K_POOL || pool_idx(o) >= f.npool)
		return ve(v, "no list");
	const u32 l = pool_idx(o), n = list_len(f, l);
	if (!n || n > XV_LIST || l + 1 + n > f.npool)
		return ve(v, "a list of %u", n);
	u32 same = 0;
	for (u32 k = 0; k < n && !v.bad; k++)
	{
		const opnd x = list_at(f, l, k);
		const u32 ty = v_val(v, x, pos, at);
		if (v.bad)
			return;
		//(its size , as any operand's)
		if (!xv_size(ty) || xv_size(ty) != xv_size(f.n[v.id].ty) || val_sel(x))
			return ve(v, "%%%u in the list is %s", val_id(x), nir_ty_name(ty));
		for (u32 j = 0; j < k; j++)
			if (!((list_at(f, l, j) ^ x) & (0xFFFF | OV_RES1)))
				return ve(v, "%%%u is in the list twice", val_id(x));
		u16& q = in[val_id(x) * 2 + val_res(x)];
		if (!k)
			same = q;
		const u32 p = same ? same - 1 : 0;
		if (q != same || (same && (list_len(f, p) != n || (list_at(f, p, k) ^ x) & (0xFFFF | OV_RES1))))
			return ve(v, "%%%u is in another list too", val_id(x));
		if (!same)
			q = (u16)(l + 1);
		if (f.props & P_RA && v_reg(f, x) != v_reg(f, list_at(f, l, 0)) + k * xv_size(ty) / 8)
			return ve(v, "%%%u isn't its neighbour's neighbour", val_id(x));
	}
}
static bool v_aux(xvs& v)
{
	const nfn& f = *v.f;
	const irn& n = f.n[v.id];
	const u32 x = f.aux[v.id], el = xv_el(n.ty), sz = xv_size(n.ty), k = x & 0xFF;
	const bool u = !(x & ~(0xFF | XVA_U)), i32 = el == 32;
	switch (n.op)
	{
	case OP_a32_vadd:
	case OP_a32_vsub:
	case OP_a32_vand:
	case OP_a32_vorr:
	case OP_a32_veor:
	case OP_a32_vbic:
	case OP_a32_vmvn:
	case OP_a32_vbsl:
	case OP_a32_vmov:
	case OP_a32_vdup:
	case OP_a32_vdupr:
	case OP_a32_vtrn:
	case OP_a32_vmovn:
	case OP_a32_xrev:
		return !x;
	case OP_a32_vmul:
	case OP_a32_vmla:
	case OP_a32_vneg:
	case OP_a32_vabs:
		return !x;
	case OP_a32_vrecpe:
	case OP_a32_vrecps:
	case OP_a32_vrsqrte:
	case OP_a32_vrsqrts:
		return !x && xv_flt(n.ty);
	//(d registers : the same as vtrn , and no such insn)
	case OP_a32_vzip:
	case OP_a32_vuzp:
		return !x && !(sz == 8 && i32);
	case OP_a32_vswp:
		return !x && sz == 16;
	case OP_a32_vmin:
	case OP_a32_vmax:
		return !k && u && !(x && xv_flt(n.ty));
	case OP_a32_vqadd:
		return !k && u && !xv_flt(n.ty);
	case OP_a32_vaddw:
	case OP_a32_vmovl:
	case OP_a32_vmull:
		return !k && u && !xv_flt(n.ty) && el > 8;
	case OP_a32_vqmovn:
		return !k && !(x & ~(XVA_U | XVA_SU)) && x != (XVA_U | XVA_SU) && !xv_flt(n.ty);
	case OP_a32_vcvtf:
		return u && k <= 32 && xv_flt(n.ty);
	case OP_a32_vcvti:
		return u && k <= 32 && i32 && !xv_flt(n.ty);
	case OP_a32_vcmp:
		return x <= XVC_GT && i32 && !xv_flt(n.ty);
	case OP_a32_vcmpz:
		return x <= XVC_LT && i32 && !xv_flt(n.ty);
	case OP_a32_vcabs:
		return (x == XVC_GE || x == XVC_GT) && i32 && !xv_flt(n.ty);
	case OP_a32_vimm:
		return xv_imm(x) != ~0u;
	case OP_a32_vorri:
	case OP_a32_vbici:
		return xv_imm_orr(x) != ~0u;
	case OP_a32_vins:
		return x < 2 && sz == 16;
	case OP_a32_vshl:
		return x == k && k < el && !xv_flt(n.ty);
	case OP_a32_vsli:
		return x == k && k < el;
	case OP_a32_vshr:
	case OP_a32_vsra:
		return u && k && k <= el && !xv_flt(n.ty);
	case OP_a32_vshlv:
		return !k && u && !xv_flt(n.ty);
	case OP_a32_vshrn:
		return x == k && k && k <= el && !xv_flt(n.ty) && sz == 8;
	case OP_a32_vrev:
		return (x == 16 || x == 32 || x == 64) && x > el;
	case OP_a32_vld1:
	case OP_a32_vlda:
	case OP_a32_vst1:
	case OP_a32_xldb:
	case OP_a32_xldh:
	case OP_a32_xst:
	case OP_a32_xpld:
		return !xvm_x(x);
	case OP_a32_vldh:
		return xvm_x(x) < 2 && sz == 16;
	case OP_a32_vldl:
		return xvm_x(x) < sz * 8 / el;
	//(bytes of qs : only one's)
	case OP_a32_vstl:
		return xvm_x(x) < sz * 8 / el && (el > 8 || sz == 8 || list_len(f, pool_idx(n.a[0])) == 1);
	case OP_a32_vldc:
		return !(x & 7) && xvm_ofs(x) >= 0;
	case OP_a32_xldc:
		return !(x & 3) && xvm_ofs(x) >= 0;
	case OP_a32_xld:
		//(an ldr alone can be anywhere)
		return !xvm_x(x) || !(x & 3);
	case OP_a32_vspl:
	case OP_a32_vfil:
		return x < XV_SLOTS;
	case OP_a32_xarg:
		return true;
	case OP_a32_xand:
		return x != 0;
	case OP_a32_xadd:
		return x < 32;
	case OP_a32_xmla:
		return !x;
	}
	return false;
}

bool xv_valid(const nfn& f, char* err, u32 errcap)
{
	xvs v = { &f, err, errcap, false, 0 };
	if (errcap)
		err[0] = 0;
	const char* w = 0;
	if (!(f.props & P_HIR) || f.hd != &kA32)
		w = "not a region of the a32's rows";
	else if (f.oflow)
		w = "the arena is full";
	else if (f.nb != 1 || f.b[0].seq_beg || f.b[0].seq_len != f.nseq)
		w = "not one block";
	else if (f.nn > NIR_JIT_MAXN)
		w = "too many nodes";
	if (w)
	{
		snprintf(err, errcap, "%s", w);
		return false;
	}
	u16 pos[NIR_JIT_MAXN], in[NIR_JIT_MAXN * 2];
	xk_fill(pos, 0xFF, f.nn * sizeof(pos[0]));
	xk_fill(in, 0, f.nn * 2 * sizeof(in[0]));
	u32 gn = 0;//registers of the vldm / ldm so far
	for (u32 i = 0; i < f.nseq && !v.bad; i++)
	{
		if (!(i & 1))
			xk_poll();
		const u32 id = f.seq[i];
		if (id >= f.nn || pos[id] != 0xFFFF)
		{
			snprintf(err, errcap, "seq %u : %%%u again , or no node", i, id);
			return false;
		}
		v.id = id;
		const irn& n = f.n[id];
		if (!is_xv(n.op))
		{
			ve(v, "not a vector kernel's row");
			break;
		}
		const op_info& o = kOps[n.op];
		const char* s = xvi(n.op).shape;
		bool opt;
		u32 k = 0;
		for (char c; (c = v_tok(s, &opt)) && !v.bad; k++)
		{
			if (!n.a[k] && opt)
				continue;
			if (c == 'L')
				v_list(v, n.a[k], in, pos, i);
			else
				v_arg(v, k, c, n.a[k], pos, i);
		}
		for (; k < 3; k++)
			if (n.a[k])
				ve(v, "operand %u past the row's", k);
		s += *s == '>';
		const char r = v_tok(s, &opt);
		const u32 sz = xv_size(n.ty);
		if (!v_ty(n, r))
			ve(v, "type %s", nir_ty_name(n.ty));
		else if (!v.bad && !v_aux(v))
			ve(v, "aux 0x%X w/ type %s", f.aux[id], nir_ty_name(n.ty));
		if (n.op == OP_a32_vldc || n.op == OP_a32_xld)
		{
			const u32 a = f.aux[id], q = i ? f.seq[i - 1] : 0, b = n.op == OP_a32_vldc ? sz : 4, l = i ? n.op == OP_a32_vldc ? xv_size(f.n[q].ty) : 4u : 0u;
			if (xvm_x(a) && i && f.n[q].op == n.op && xvm_x(f.aux[q]) == xvm_x(a))
			{
				gn += b == 16 ? 2 : 1;
				if (xvm_ofs(a) != xvm_ofs(f.aux[q]) + (s32)l || f.n[q].a[0] != n.a[0])
					ve(v, "isn't behind %%%u , w/ the same number", q);
				else if (gn > XV_LDM)
					ve(v, "more than %u registers w/ one number", XV_LDM);
				else if (f.props & P_RA && (n.op == OP_a32_vldc ? v_reg(f, mk_val(id, 0)) != v_reg(f, mk_val(q, 0)) + l / 8 : f.hreg[id][0] <= f.hreg[q][0]))
					ve(v, "its register isn't behind %%%u's", q);
			}
			else
				gn = b == 16 ? 2 : 1;
		}
		for (u32 q = 0; q < o.nr && f.props & P_RA && !v.bad; q++)
		{
			const u32 h = f.hreg[id][q], c = hd_cls(kA32, n.ty);
			if (h == HR_NONE || hr_cls(h) != c || hr_reg(h) >= kA32.cls[c].nregs)
				ve(v, "result %u has no register of its class", q);
		}
		pos[id] = (u16)i;
	}
	return !v.bad;
}
