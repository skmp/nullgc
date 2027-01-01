#include "a32_vec.h"
#include "gc/gx/xf/xk_poll.h"
#include "a32_enc.h"

//an operand's d register , a lane's number in it
static u32 dr(const nfn& f, opnd o)
{
	const u32 h = f.hreg[val_id(o)][val_res(o)], c = hr_cls(h);
	if (okind(o) != K_VAL || h == HR_NONE || (c != A32C_Q && c != A32C_D))
		return ~0u;
	const u32 s = val_sel(o);
	return c == A32C_Q ? hr_reg(h) * 2 + (s == XS_HI) : hr_reg(h);
}
static u32 gr(const nfn& f, opnd o)
{
	const u32 h = f.hreg[val_id(o)][val_res(o)];
	return okind(o) != K_VAL || h == HR_NONE || hr_cls(h) != A32C_G ? ~0u : hr_reg(h);
}
#define QB (1u << 6)
//the word w/ its registers . q : bit 0 .. 2 , d n m has to be even
struct vw
{
	cbuf& c;
	bool put(u32 w, u32 d, u32 n, u32 m, u32 even = 0)
	{
		if (d > 31 || n > 31 || m > 31 || (even & 1 && d & 1) || (even & 2 && n & 1) || (even & 4 && m & 1))
			return false;
		cb_u32(c, w | (d & 15) << 12 | (d >> 4) << 22 | (n & 15) << 16 | (n >> 4) << 7 | (m & 15) | (m >> 4) << 5);
		return true;
	}
};
static bool gok(u32 r)
{
	return r < A_PC && r != A_SP;
}

u32 xv_bytes(const nfn& f, const u16* ids, u32 n)
{
	const irn& x = f.n[ids[0]];
	switch (x.op)
	{
	case OP_a32_vld1:
	case OP_a32_vfil:
		return xv_size(x.ty);
	case OP_a32_vldc: {
		u32 z = 0;
		for (u32 i = 0; i < n; i++)
			z += xv_size(f.n[ids[i]].ty);
		return z;
	}
	case OP_a32_vldh:
		return 8;
	case OP_a32_vldl:
	case OP_a32_vlda:
		return xv_el(x.ty) / 8;
	case OP_a32_vstl:
		return xv_el(x.ty) / 8 * list_len(f, pool_idx(x.a[0]));
	case OP_a32_vst1:
	case OP_a32_vspl:
		return val_sel(x.a[0]) ? 8 : xv_size(res_ty(f.n[val_id(x.a[0])], val_res(x.a[0])));
	case OP_a32_xldb:
		return 1;
	case OP_a32_xldh:
		return 2;
	case OP_a32_xld:
	case OP_a32_xldc:
	case OP_a32_xst:
		return 4 * n;
	}
	return 0;
}

bool xv_ofs_ok(const nfn& f, u32 id, u32 n, s32 o)
{
	switch (f.n[id].op)
	{
	case OP_a32_vldc:
		return n == 1 && !(o & 3) && o >= -1020 && o + (s32)xv_size(f.n[id].ty) - 8 <= 1020;
	case OP_a32_vspl:
	case OP_a32_vfil:
		return !(o & 3) && o >= 0 && o <= 1012;
	case OP_a32_xld:
	case OP_a32_xldc:
	case OP_a32_xst:
	case OP_a32_xldb:
	case OP_a32_xpld:
		return n == 1 && o >= -4095 && o <= 4095;
	case OP_a32_xldh:
		return o >= -255 && o <= 255;
	}
	return !o;
}

//vld1 .. vst4
static bool e_mem(vw& v, const nfn& f, const u16* ids, const xv_at& m)
{
	const u32 id = ids[0];
	const irn& n = f.n[id];
	const u32 el = xv_el(n.ty), sz = el == 8 ? 0 : el / 16, x = xvm_x(f.aux[id]);
	const bool st = n.op == OP_a32_vst1 || n.op == OP_a32_vstl;
	if (!gok(m.rn) || m.ofs || (m.wb != XW_NONE && m.wb != XW_SIZE && (!gok(m.wb) || m.wb == m.rn)))
		return false;
	u32 w = 0xF4000000 | (st ? 0 : 1u << 21) | (u32)m.rn << 16 | m.wb, d, nd = 1;
	switch (n.op)
	{
	case OP_a32_vld1:
	case OP_a32_vst1:
	case OP_a32_vldh: {
		if (n.op == OP_a32_vldh && (xv_size(n.ty) != 16 || x > 1))
			return false;
		d = st ? dr(f, n.a[0]) : dr(f, mk_val(id, 0)) + (n.op == OP_a32_vldh ? x : 0);
		//(a store's elements : any , words)
		nd = xv_bytes(f, ids, 1) / 8;
		w |= (nd == 2 ? 10u : 7u) << 8 | (st ? 2 : sz) << 6 | (m.al >= 4 && nd == 2 ? 2u : m.al >= 3 ? 1u
		                                                                                             : 0u)
		                          << 4;
		break;
	}
	case OP_a32_vlda:
		d = dr(f, mk_val(id, 0));
		nd = xv_size(n.ty) / 8;
		w |= 1u << 23 | 12u << 8 | sz << 6 | (nd - 1) << 5 | (sz && m.al >= sz ? 1u : 0u) << 4;
		break;
	case OP_a32_vldl:
	case OP_a32_vstl: {
		const u32 l = st ? pool_idx(n.a[0]) : 0, k = st ? list_len(f, l) : 1, per = 64 / el, i = x % per;
		const bool q = xv_size(n.ty) == 16;
		if (!k || k > 4 || (q && k > 1 && !sz))
			return false;
		d = (st ? dr(f, list_at(f, l, 0)) : dr(f, mk_val(id, 0))) + x / per;
		for (u32 j = 1; j < k; j++)
			if (dr(f, list_at(f, l, j)) + x / per != d + j * (q ? 2 : 1))
				return false;
		nd = (k - 1) * (q ? 2 : 1) + 1;
		//the place , how far apart , aligned
		u32 a = i << (sz + 1);
		if (k > 1 && q)
			a |= sz == 1 ? 2 : 4;
		if (k == 1)
			a |= sz == 2 && m.al >= 2 ? 3 : sz == 1 && m.al >= 1 ? 1
			                                                     : 0;
		else if (k == 2)
			a |= m.al >= sz + 1;
		else if (k == 4)
			a |= sz == 2 && m.al >= 4 ? 2 : m.al >= (sz == 2 ? 3 : sz + 2) ? 1
			                                                               : 0;
		w |= 1u << 23 | sz << 10 | (k - 1) << 8 | a << 4;
		break;
	}
	default:
		return false;
	}
	if (d > 31 || d + nd > 32)
		return false;
	cb_u32(v.c, w | (d & 15) << 12 | (d >> 4) << 22);
	return true;
}

//core registers , the constants , the stack
static bool e_core(cbuf& c, const nfn& f, const u16* ids, u32 k, const xv_at& m)
{
	const u32 id = ids[0], x = f.aux[id];
	const irn& n = f.n[id];
	const u32 rd = n.ty != T_NONE && !xv_size(n.ty) ? gr(f, mk_val(id, 0)) : 0;
	const bool sp = n.op == OP_a32_vspl || n.op == OP_a32_vfil;
	if (!gok(rd))
		return false;
	switch (n.op)
	{
	case OP_a32_xrev: {
		const u32 r = gr(f, n.a[0]);
		if (!gok(r))
			return false;
		cb_u32(c, 0xE6BF0F30 | rd << 12 | r);
		return true;
	}
	case OP_a32_xand:
		return gok(gr(f, n.a[0])) && a32_modimm(x) >= 0 && a_and(c, rd, gr(f, n.a[0]), a_imm(x));
	case OP_a32_xadd:
		return gok(gr(f, n.a[0])) && gok(gr(f, n.a[1])) && x < 32 && a_add(c, rd, gr(f, n.a[0]), a_reg(gr(f, n.a[1]), AS_LSL, x));
	case OP_a32_xmla:
		if (!gok(gr(f, n.a[0])) || !gok(gr(f, n.a[1])) || !gok(gr(f, n.a[2])))
			return false;
		a_mla(c, rd, gr(f, n.a[1]), gr(f, n.a[2]), gr(f, n.a[0]));
		return true;
	}
	//memory
	if (sp ? m.rn != A_SP : !gok(m.rn))
		return false;
	if (k > 1 || m.wb != XW_NONE)
	{
		if (m.ofs || k > XV_LDM || (m.wb != XW_NONE && m.wb != XW_SIZE))
			return false;
		if (n.op == OP_a32_vldc)
		{
			const u32 d = dr(f, mk_val(id, 0));
			u32 t = d;
			for (u32 i = 0; i < k; i++)
			{
				if (t > 31 || dr(f, mk_val(ids[i], 0)) != t)
					return false;
				t += xv_size(f.n[ids[i]].ty) / 8;
			}
			return t <= 32 && a_vldm(c, m.rn, AM_IA, m.wb == XW_SIZE, d, t - d);
		}
		if (n.op != OP_a32_xld || k < 2)
			return false;
		u32 l = 0;
		for (u32 i = 0; i < k; i++)
		{
			const u32 r = gr(f, mk_val(ids[i], 0));
			if (!gok(r) || l >> r)
				return false;
			l |= 1u << r;
		}
		//(w/ its own pointer in it : not moved)
		return !(m.wb == XW_SIZE && l >> m.rn & 1) && a_ldm(c, m.rn, AM_IA, m.wb == XW_SIZE, l);
	}
	if (!xv_ofs_ok(f, id, 1, m.ofs))
		return false;
	switch (n.op)
	{
	case OP_a32_vldc:
	case OP_a32_vfil:
	case OP_a32_vspl: {
		const bool st = n.op == OP_a32_vspl;
		const u32 d = dr(f, st ? n.a[0] : mk_val(id, 0)), z = xv_bytes(f, ids, 1);
		if (d > 31 || (z == 16 && d & 1))
			return false;
		for (u32 i = 0; i < z / 8; i++)
		{
			xk_poll();
			if (!(st ? a_vstr(c, d + i, m.rn, m.ofs + (s32)i * 8) : a_vldr(c, d + i, m.rn, m.ofs + (s32)i * 8)))
				return false;
		}
		return true;
	}
	case OP_a32_xld:
	case OP_a32_xldc:
		return a_ldr(c, rd, m.rn, m.ofs);
	case OP_a32_xldb:
		return a_ldrb(c, rd, m.rn, m.ofs);
	case OP_a32_xldh:
		return a_ldrh(c, rd, m.rn, m.ofs);
	case OP_a32_xst:
		return gok(gr(f, n.a[0])) && a_str(c, gr(f, n.a[0]), m.rn, m.ofs);
	case OP_a32_xpld:
		cb_u32(c, (m.ofs < 0 ? 0xF550F000 : 0xF5D0F000) | (u32)m.rn << 16 | (u32)(m.ofs < 0 ? -m.ofs : m.ofs));
		return true;
	}
	return false;
}

bool xv_emit(cbuf& c, const nfn& f, const u16* ids, u32 k, const xv_at& m)
{
	const u32 id = ids[0];
	const irn& n = f.n[id];
	if (!is_xv(n.op) || !k || (k > 1 && n.op != OP_a32_vldc && n.op != OP_a32_xld))
		return false;
	vw v = { c };
	if ((n.op >= OP_a32_vld1 && n.op <= OP_a32_vlda) || n.op == OP_a32_vst1 || n.op == OP_a32_vstl)
		return e_mem(v, f, ids, m);
	if (n.op >= OP_a32_vldc)
		return e_core(c, f, ids, k, m);

	const u32 x = f.aux[id], el = xv_el(n.ty), ks = kOps[n.op].na, d = dr(f, mk_val(id, 0));
	const u32 a = ks > 0 && n.a[0] && n.op != OP_a32_vdupr ? dr(f, n.a[0]) : 0, b = ks > 1 ? dr(f, n.a[1]) : 0, e = ks > 2 ? dr(f, n.a[2]) : 0;
	const bool fl = xv_flt(n.ty), q = xv_size(n.ty) == 16;
	const u32 Q = q ? QB : 0, sz = el == 8 ? 0 : el / 16, s20 = sz << 20, s18 = sz << 18, U = x & XVA_U ? 1u << 24 : 0, k8 = x & 0xFF;
	const u32 ev = q ? 7 : 0;
	//lanes are the shapes' to allow
	auto lane = [&](opnd o) { return val_sel(o) >= XS_LANE; };
	auto r3 = [&](u32 w) { return v.put(w | Q, d, a, b, ev); };
	auto r2 = [&](u32 w) { return v.put(w | Q, d, 0, a, q ? 5 : 0); };
	//by a lane of d0-d15 , tied : the accumulator is d
	auto rl = [&](u32 w, u32 n_, opnd o) {
		const u32 l = val_sel(o) - XS_LANE, m_ = dr(f, o) + l / 2;
		return el == 32 && m_ < 16 && v.put(w | (q ? 1u << 24 : 0) | (l & 1) << 5, d, n_, m_, q ? 3 : 0);
	};
	//shifts by a number , imm6 (its high bits say the size)
	auto sh = [&](u32 w, u32 s, u32 i6, u32 ev_) { return i6 < 64 && v.put(w | i6 << 16, d, 0, s, ev_); };
	if (fl ? el != 32 : el != 8 && el != 16 && el != 32)
		return false;
	//rows of ints only
	switch (fl ? n.op : 0)
	{
	case OP_a32_vshl:
	case OP_a32_vshr:
	case OP_a32_vsra:
	case OP_a32_vshlv:
	case OP_a32_vqmovn:
	case OP_a32_vshrn:
	case OP_a32_vmovl:
	case OP_a32_vmull:
	case OP_a32_vaddw:
	case OP_a32_vqadd:
		return false;
	}
	//a tied one is there
	for (u32 r = 0; r < kOps[n.op].nr; r++)
		if (hopi(n.op).r[r].k == HK_TIED && n.a[hopi(n.op).r[r].reg] && f.hreg[id][r] != f.hreg[val_id(n.a[hopi(n.op).r[r].reg])][val_res(n.a[hopi(n.op).r[r].reg])])
			return false;
	switch (n.op)
	{
	case OP_a32_vadd:
		return r3(fl ? 0xF2000D00 : 0xF2000800 | s20);
	case OP_a32_vsub:
		return r3(fl ? 0xF2200D00 : 0xF3000800 | s20);
	case OP_a32_vmul:
		if (lane(n.a[1]))
			return rl(fl ? 0xF2A00940 : 0xF2A00840, a, n.a[1]);
		return r3(fl ? 0xF3000D10 : 0xF2000910 | s20);
	case OP_a32_vmla:
		if (lane(n.a[2]))
			return rl(fl ? 0xF2A00140 : 0xF2A00040, b, n.a[2]);
		return v.put((fl ? 0xF2000D10 : 0xF2000900 | s20) | Q, d, b, e, ev);
	case OP_a32_vneg:
		return r2(fl ? 0xF3B90780 : 0xF3B10380 | s18);
	case OP_a32_vabs:
		return r2(fl ? 0xF3B90700 : 0xF3B10300 | s18);
	case OP_a32_vmin:
		return r3(fl ? 0xF2200F00 : 0xF2000610 | s20 | U);
	case OP_a32_vmax:
		return r3(fl ? 0xF2000F00 : 0xF2000600 | s20 | U);
	case OP_a32_vrecpe:
		return fl && r2(0xF3BB0500);
	case OP_a32_vrecps:
		return fl && r3(0xF2000F10);
	case OP_a32_vrsqrte:
		return fl && r2(0xF3BB0580);
	case OP_a32_vrsqrts:
		return fl && r3(0xF2200F10);
	case OP_a32_vcvtf:
	case OP_a32_vcvti: {
		const u32 to = n.op == OP_a32_vcvti;
		if (el != 32 || k8 > 32 || fl == !!to)
			return false;
		return k8 ? sh(0xF2800E10 | to << 8 | U | Q, a, 64 - k8, q ? 5 : 0) : r2(0xF3BB0600 | to << 8 | (U ? 0x80 : 0));
	}
	case OP_a32_vcmp: {
		static const u32 w[3] = { 0xF2000E00, 0xF3000E00, 0xF3200E00 };
		return el == 32 && !fl && x < 3 && r3(w[x]);
	}
	case OP_a32_vcmpz: {
		//eq ge gt le lt
		static const u32 w[5] = { 0xF3B90500, 0xF3B90480, 0xF3B90400, 0xF3B90580, 0xF3B90600 };
		return el == 32 && !fl && x < 5 && r2(w[x]);
	}
	case OP_a32_vcabs:
		return el == 32 && !fl && (x == XVC_GE || x == XVC_GT) && r3(x == XVC_GE ? 0xF3000E10 : 0xF3200E10);
	case OP_a32_vand:
		return r3(0xF2000110);
	case OP_a32_vorr:
		return r3(0xF2200110);
	case OP_a32_veor:
		return r3(0xF3000110);
	case OP_a32_vbic:
		return r3(0xF2100110);
	case OP_a32_vmvn:
		return r2(0xF3B00580);
	case OP_a32_vbsl:
		return v.put(0xF3100110 | Q, d, b, e, ev);
	case OP_a32_vorri:
	case OP_a32_vbici:
	case OP_a32_vimm: {
		const bool or_ = n.op != OP_a32_vimm;
		const u32 i = or_ ? xv_imm_orr(x) : xv_imm(x);
		if (i == ~0u)
			return false;
		const u32 op = or_ ? n.op == OP_a32_vbici : i >> 12;
		return v.put(0xF2800010 | (i & 0x80) << 17 | (i & 0x70) << 12 | (i & 15) | (i & 0xF00) | op << 5 | Q, d, 0, 0, q ? 1 : 0);
	}
	case OP_a32_vdup: {
		const u32 l = val_sel(n.a[0]) - XS_LANE, per = 64 / el, i = l % per;
		return lane(n.a[0]) && v.put(0xF3B00C00 | Q | (i << (sz + 1) | 1u << sz) << 16, d, 0, a + l / per, q ? 1 : 0);
	}
	case OP_a32_vdupr: {
		const u32 r = gr(f, n.a[0]);
		if (!gok(r) || d > 31 || (q && d & 1))
			return false;
		cb_u32(c, 0xEE800B10 | (q ? 1u << 21 : 0) | (el == 8 ? 1u << 22 : el == 16 ? 1u << 5
		                                                                           : 0) |
		          (d & 15)
		          << 16 | (d >> 4) << 7 | r << 12);
		return true;
	}
	case OP_a32_vmov:
		return v.put(0xF2200110 | Q, d, a, a, ev);
	case OP_a32_vins:
		return x < 2 && q && v.put(0xF2200110, d + x, b, b);
	case OP_a32_vshl:
		return x < el && sh(0xF2800510 | Q, a, el + x, q ? 5 : 0);
	case OP_a32_vsli:
		return x < el && sh(0xF3800510 | Q, b, el + x, q ? 5 : 0);
	case OP_a32_vshr:
		return k8 && k8 <= el && sh(0xF2800010 | U | Q, a, 2 * el - k8, q ? 5 : 0);
	case OP_a32_vsra:
		return k8 && k8 <= el && sh(0xF2800110 | U | Q, b, 2 * el - k8, q ? 5 : 0);
	case OP_a32_vshlv:
		//(vn is how far)
		return v.put(0xF2000400 | s20 | U | Q, d, b, a, ev);
	case OP_a32_vmovn:
		return !q && v.put(0xF3B20200 | s18, d, 0, a, 4);
	case OP_a32_vqmovn:
		return !q && v.put(0xF3B20200 | s18 | (x & XVA_SU ? 1u : U ? 3u
		                                                           : 2u)
		                   << 6,
		                   d, 0, a, 4);
	case OP_a32_vshrn:
		return !q && x && x <= el && sh(0xF2800810, a, 2 * el - x, 4);
	case OP_a32_vmovl:
		return q && el > 8 && sh(0xF2800A10 | U, a, el / 2, 1);
	case OP_a32_vmull:
		return q && el > 8 && v.put(0xF2800C00 | U | (sz - 1) << 20, d, a, b, 1);
	case OP_a32_vaddw:
		return q && el > 8 && v.put(0xF2800100 | U | (sz - 1) << 20, d, a, b, 3);
	case OP_a32_vqadd:
		return r3(0xF2000010 | s20 | U);
	case OP_a32_vtrn:
		return v.put(0xF3B20080 | s18 | Q, d, 0, b, q ? 5 : 0);
	case OP_a32_vzip:
	case OP_a32_vuzp:
		return (q || el != 32) && v.put((n.op == OP_a32_vzip ? 0xF3B20180 : 0xF3B20100) | s18 | Q, d, 0, b, q ? 5 : 0);
	case OP_a32_vswp:
		return q && !(d & 1) && !(b & 1) && v.put(0xF3B20000, d + 1, 0, b);
	case OP_a32_vrev:
		return (x == 16 || x == 32 || x == 64) && x > el && r2(0xF3B00000 | s18 | (x == 64 ? 0u : x == 32 ? 1u
		                                                                                                  : 2u)
		                                                       << 7);
	}
	return false;
}

u32 xv_move(cbuf& c, u32 rd, u32 rn, s32 v)
{
	if (!v)
	{
		if (rd != rn)
			a_mov(c, rd, a_reg(rn));
		return rd != rn;
	}
	const u32 op = v < 0 ? AD_SUB : AD_ADD, u = v < 0 ? -(u32)v : (u32)v;
	if (a32_modimm(u) >= 0)
	{
		a_dp_i(c, op, 0, rd, rn, u);
		return 1;
	}
	const u32 k = __builtin_ctz(u) & ~1u, lo = u & 0xFFu << k;
	if (a32_modimm(u & ~lo) < 0)
		return ~0u;
	a_dp_i(c, op, 0, rd, rn, lo);
	a_dp_i(c, op, 0, rd, rd, u & ~lo);
	return 2;
}
