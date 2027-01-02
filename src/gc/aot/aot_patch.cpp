//the stubs of accesses that aren't ram (aot_patch.h) . in the order a stub looks (a store that met the pipe first : 2 in front of 1)
//  1  all of it in ram : the access itself , with its own registers (one that wants its address aligned : one that doesn't)
//  2  a store to 0xCC008000 : as a32_emit_mem.cpp's gst* , the bytes behind gp_fill . up to gp_lim is C's
//  3  C , by ap_common : the fault handler's way w/o the fault
//registers the access has no use for are kept on the stack meanwhile , the flags in one of them if somebody wants them : mrs and msr
//are some 25 ns on a Pi 4 , more than all the rest
#include "aot_patch.h"
#include "aot_run.h"
#include "gc/gc_context.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/a32_regs.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/mem.h"

ap_acc ap_decode(u32 w)
{
	ap_acc a = {};
	const u32 rt = w >> 12 & 15, t = w >> 8 & 15, vd = rt | (w >> 22 & 1) << 4;
	a.k = 1;
	a.n = 4;
	a.r = (u8)rt;
	a.rn = w >> 16 & 15;
	a.ld = w >> 20 & 1;
	a.up = w >> 23 & 1;
	if (const u32 n = t == 7 ? 1u : t == 10    ? 2u
	                                : t == 6   ? 3u
	                                  : t == 2 ? 4u
	                                           : 0u;
	    n && (w & 0xFF900000) == 0xF4000000)
	{
		//vld1 , vst1 {d ..} , [rn] : one to four
		a.fp = true;
		a.ld = w >> 21 & 1;
		a.k = (u8)(2 * n);
		a.r = (u8)(2 * vd);
		a.up = true;
		a.ok = (w & 15) == 15;
	}
	else if ((w & 0xFF900300) == 0xF4800000 && (w >> 10 & 3) == 2)
	{
		//.. a lane , a word
		a.fp = true;
		a.ld = w >> 21 & 1;
		a.r = (u8)(2 * vd + (w >> 7 & 1));
		a.up = true;
		a.ok = (w & 15) == 15;
	}
	else if ((w & 0xFFB00FC0) == 0xF4A00C80)
	{
		//.. a word in both lanes
		a.fp = a.ld = a.dup = true;
		a.r = (u8)(2 * vd);
		a.up = true;
		a.ok = (w & 63) == 15;
	}
	else if (w >> 28 != 0xE)
		return a;
	else if ((w & 0x0F200E00) == 0x0D000A00)
	{
		//vldr , vstr
		const bool d = w >> 8 & 1;
		a.fp = true;
		a.k = d ? 2 : 1;
		a.r = (u8)(d ? 2 * vd : 2 * rt | (w >> 22 & 1));
		a.imm = (w & 0xFF) << 2;
		a.ok = true;
	}
	else if ((w & 0x0D200000) == 0x05000000)
	{
		//ldr str ldrb strb
		a.x = w >> 25 & 1;
		a.rm = w & 15;
		a.sh = w >> 7 & 31;
		a.imm = w & 0xFFF;
		a.n = w >> 22 & 1 ? 1 : 4;
		a.ok = !a.x || !(w & 0x70);
	}
	else if ((w & 0x0F200090) == 0x01000090 && (w & 0x60))
	{
		//the halfwords' , and ldrd strd
		const u32 op = w >> 5 & 3;
		a.x = !(w >> 22 & 1);
		a.rm = w & 15;
		a.imm = (w >> 4 & 0xF0) | (w & 15);
		if (!a.ld && op != 1)
		{
			a.ld = op == 2;
			a.k = 2;
		}
		else
		{
			a.n = op == 2 ? 1 : 2;
			a.sx = op != 1;
		}
		a.ok = true;
	}
	return a;
}

bool ap_dead(const u8* p, const u8* e, const u8* sb)
{
	for (u32 i = 0; i < 32 && p + 4 <= e; i++, p += 4)
	{
		u32 w;
		memcpy(&w, p, 4);
		const u32 op = w >> 21 & 15, rd = w >> 12 & 15;
		const bool s = w >> 20 & 1, rrx = (w & 0xFF0) == 0x60;//(ror #0)
		if (w >> 28 == 15)
		{
			//neon's sums , loads and stores , pld
			if ((w & 0xFE000000) == 0xF2000000 || (w & 0xFF100000) == 0xF4000000 || (w & 0xFF70F000) == 0xF550F000)
				continue;
			return false;
		}
		if (w >> 28 != 14)
			return false;
		switch (w >> 25 & 7)
		{
		case 0:
			if ((w & 0x90) == 0x90)
			{
				//a product , ldrh and so on
				if (((w & 0x60) == 0 && s) || rd == 15)
					return false;
				continue;
			}
			if (rrx)
				return false;
			//fall through
		case 1:
			if (op >= 8 && op < 12 && !s)
			{
				if ((w & 0x0FB00000) == 0x03000000 || (w & 0x0FFF0FF0) == 0x016F0F10)//movw , movt , clz
					continue;
				return false;
			}
			if ((op >= 5 && op < 8) || (rd == 15 && (op < 8 || op > 11)))
				return false;
			if (!s)
				continue;
			//(the others keep v)
			return op == 2 || op == 3 || op == 4 || op == 10 || op == 11;
		case 2:
			if (s && rd == 15)
				return false;
			continue;
		case 3:
			//(sxtb , ubfx .. : not sel , nor what is unknown)
			if (w & 0x10 ? (w & 0x0F8000F0) != 0x06800070 && (w & 0x0FA00070) != 0x07A00050 && (w & 0x0FE00070) != 0x07C00010 : rrx || (s && rd == 15))
				return false;
			continue;
		case 4:
			if (s && w & 0x8000)
				return false;
			continue;
		case 5: {
			const u8* const to = p + 8 + ((s32)(w << 8) >> 6);
			if (w >> 24 & 1 || to < sb)
				return false;
			continue;
		}
		default:
			if (w == 0xEEF1FA10)//vmrs apsr , fpscr
				return true;
			if ((w & 0x0F000000) == 0x0F000000 || (w & 0xE00) != 0xA00)
				return false;
		}
	}
	return false;
}
//d = s + k
static void add_k(cbuf& c, u32 d, u32 s, s32 k)
{
	const u32 v = (u32)(k < 0 ? -k : k), op = k < 0 ? AD_SUB : AD_ADD;
	if (v & ~0xFFu)
	{
		a_dp(c, op, 0, d, s, a_imm(v & ~0xFFu));
		s = d;
	}
	if (v & 0xFF || s != d)
		a_dp(c, op, 0, d, s, a_imm(v & 0xFF));
}
bool ap_stub(cbuf& c, const ap_acc& a, const ap_site& s)
{
	const u32 at = c.len, n = a.n * a.k;
	//(pc , sp : nobody makes one)
	if (!a.ok || a.rn == A_SP || a.rn == A_PC || (a.x && (a.rm == A_SP || a.rm == A_PC)) || (!a.fp && a.r + a.k - 1u >= A_SP && a.r != A_LR))
		return false;
	u32 slow[2], nslow = 0;
	if (!s.c)
	{
		const u32 nt = s.dead ? 3 : 4;
		u32 used = 1u << a.rn | (a.x ? 1u << a.rm : 0) | (a.fp ? 0 : ((1u << a.k) - 1) << a.r), t[4] = {}, l = 0;
		for (u32 r = 0, i = 0; i < nt; r++)
			if (!(used >> r & 1))
			{
				l |= 1u << r;
				t[i++] = r;
			}
		const auto back = [&]() {
			if (!s.dead)
				a_msr(c, t[3]);
			a_pop(c, l);
		};
		const auto count = [&](u32 k) {
			a_movw(c, t[0], s.cnt & 0xFFFF);
			a_movt(c, t[0], s.cnt >> 16);
			a_ldr(c, t[1], t[0], 4 * (s32)k);
			a_add(c, t[1], t[1], a_imm(1));
			a_str(c, t[1], t[0], 4 * (s32)k);
		};
		a_push(c, l);
		if (!s.dead)
			a_mrs(c, t[3]);
		//how far below the window's guest address 0 its last byte's end is : the guest address w/o bit 31
		u32 o = t[0];
		s32 k = 4 - (s32)n;
		if (!a.x)
		{
			a_sub(c, o, A32_BASE, a_reg(a.rn));
			k += a.up ? -(s32)a.imm : (s32)a.imm;
		}
		else if (a.rn == A32_BASE && !a.up && !a.sh && !k)
			o = a.rm;
		else if (a.rn == A32_BASE && !a.up)
			a_mov(c, o, a_reg(a.rm, AS_LSL, a.sh));
		else
		{
			a_dp(c, a.up ? AD_ADD : AD_SUB, 0, o, a.rn, a_reg(a.rm, AS_LSL, a.sh));
			a_sub(c, o, A32_BASE, a_reg(o));
		}
		if (k)
			add_k(c, o, o, k);
		const bool pipe = s.pipe && !a.ld && (a.k == 1 || (a.fp && a.k == 2));
		for (u32 q = 0; q < 2; q++)
		{
			if ((q == 0) == (pipe && s.first))
			{
				if (!pipe)
					continue;
				a_eor(c, t[1], o, a_imm(0x4C000000));
				a_cmp(c, t[1], a_imm(0x8000));
				const u32 no = a_b_fwd(c, AC_NE);
				a_ldr(c, t[1], A32_BASE, CTX_OFS(gp_fill));
				a_ldr(c, t[2], A32_BASE, CTX_OFS(gp_lim));
				a_add(c, t[0], t[1], a_imm(n));
				a_cmp(c, t[0], a_reg(t[2]));
				slow[nslow++] = a_b_fwd(c, AC_CS);
				//(gp_ptr)
				const s32 g = CTX_OFS(gp_buf) + GP_BUF_SIZE - (s32)n, lo = a.fp ? 0 : g & 0xFF;
				a_sub(c, t[1], A32_BASE, a_reg(t[1]));
				add_k(c, t[1], t[1], g - lo);
				if (a.fp)
					a.k == 2 ? a_vst1(c, a.r / 2, t[1]) : a_vst1x(c, a.r, t[1]);
				else
					a.n == 4 ? a_str(c, a.r, t[1], lo) : a.n == 2 ? a_strh(c, a.r, t[1], lo)
					                                              : a_strb(c, a.r, t[1], lo);
				a_str(c, t[0], A32_BASE, CTX_OFS(gp_fill));
				count(0);
				back();
				a_b(c, s.on);
				a_bind(c, no);
			}
			else
			{
				add_k(c, t[1], o, (s32)n);
				a_cmp(c, t[1], a_imm(RAM_SIZE));
				const u32 no = a_b_fwd(c, AC_HI);
				//(vldr , vstr , ldrd , strd fault where the address isn't a multiple of 4 too : maybe that was why)
				const bool any = (a.k == 1 && !a.fp) || s.w >> 28 == 15;
				if (!any)
				{
					a_sub(c, t[2], A32_BASE, a_reg(o));
					add_k(c, t[2], t[2], 4 - (s32)n);
				}
				count(1);
				if (!any && a.fp && a.k == 2)
					a.ld ? a_vld1(c, a.r / 2, t[2]) : a_vst1(c, a.r / 2, t[2]);
				else if (!any && a.fp && a.ld)
				{
					a_ldr(c, t[2], t[2], 0);
					a_vmov_sr(c, a.r, t[2]);
				}
				else if (!any && a.fp)
					a_vst1x(c, a.r, t[2]);
				for (u32 i = 0; i < a.k && !any && !a.fp; i++)
					a.ld ? a_ldr(c, a.r + i, t[2], 4 * (s32)i) : a_str(c, a.r + i, t[2], 4 * (s32)i);
				back();
				if (any)
					cb_u32(c, s.w);
				a_b(c, s.on);
				a_bind(c, no);
			}
		}
		for (u32 i = 0; i < nslow; i++)
			a_bind(c, slow[i]);
		back();
	}
	a_str_pre(c, A_LR, A_SP, -8);
	a_bl(c, s.common);
	a_ldr_post(c, A_LR, A_SP, 8);
	a_b(c, s.on);
	return !c.oflow && c.len - at <= AP_SLOT;
}
void ap_common(cbuf& c, u32 fn)
{
	const s32 sz = sizeof(an_regs);
	a_sub(c, A_SP, A_SP, a_imm((u32)sz));
	a_stm(c, A_SP, AM_IA, false, 0x1FFF);
	a_ldr(c, A_R1, A_SP, sz);
	a_str(c, A_R1, A_SP, 4 * A_LR);
	a_str(c, A_LR, A_SP, sz + 4);
	a_mrs(c, A_R0);
	a_str(c, A_R0, A_SP, 64);
	a_add(c, A_R0, A_SP, a_imm(72));
	a_vstm(c, A_R0, AM_IA, true, 0, 16);
	a_vstm(c, A_R0, AM_IA, false, 16, 16);
	a_mov(c, A_R1, a_reg(A_LR));
	a_mov(c, A_R0, a_reg(A_SP));
	a_movw(c, A32_IP, fn & 0xFFFF);
	a_movt(c, A32_IP, fn >> 16);
	a_blx(c, A32_IP);
	a_ldr(c, A_R0, A_SP, 64);
	a_msr(c, A_R0);
	a_add(c, A_R0, A_SP, a_imm(72));
	a_vldm(c, A_R0, AM_IA, true, 0, 16);
	a_vldm(c, A_R0, AM_IA, false, 16, 16);
	//(lr : the stub takes it from where it put it)
	a_ldr(c, A_R0, A_SP, 4 * A_LR);
	a_str(c, A_R0, A_SP, sz);
	a_ldr(c, A_LR, A_SP, sz + 4);
	a_ldm(c, A_SP, AM_IA, false, 0x1FFF);
	a_add(c, A_SP, A_SP, a_imm((u32)sz));
	a_bx(c, A_LR);
}
