//A32 words taken apart (aot_a32_dec.h) , by the tables of the arm arm (armv7-a , ch. A5 A7 A8) . a form nobody makes is refused ,
//unpredictable ones too
#include "aot_a32_dec.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static INLINE u32 fld(u32 w, u32 lo, u32 n)
{
	return w >> lo & ((1u << n) - 1);
}
//a vfp register : four bits at lo and one at x , of a double that one on top , of a single below
static u8 vreg(u32 w, u32 lo, u32 x, bool dbl)
{
	const u32 v = fld(w, lo, 4), b = fld(w, x, 1);
	return (u8)(dbl ? b << 4 | v : v << 1 | b);
}
static INLINE u32 rotr(u32 v, u32 n)
{
	return n ? v >> n | v << (32 - n) : v;
}
//an immediate shift's type and number
static void shift(u32 w, ad_insn* o)
{
	const u32 n = fld(w, 7, 5), t = fld(w, 5, 2);
	o->sh = (u8)(t == AH_ROR && !n ? (u32)AH_RRX : t);
	o->imm = n ? n : t == AH_LSR || t == AH_ASR ? 32
	                                            : 0;
}
//dp and what else begins with 000 or 001
static bool dp(u32 w, ad_insn* o)
{
	const bool im = fld(w, 25, 1);
	const u32 x = fld(w, 21, 4), s = fld(w, 20, 1);
	o->n = (u8)fld(w, 16, 4);
	o->d = (u8)fld(w, 12, 4);
	o->m = (u8)fld(w, 0, 4);
	if (!s && x >= 8 && x <= 11)
	{
		//(the compares' places w/o an s are others)
		if (im)
		{
			if (x == 9)
			{
				o->op = AI_NOP;
				return (w & 0x0FFFFFFF) == 0x0320F000;
			}
			o->op = x == 8 ? AI_MOVW : AI_MOVT;
			o->imm = fld(w, 16, 4) << 12 | fld(w, 0, 12);
			return (x == 8 || x == 10) && o->d != 15;
		}
		if ((w & 0x0FFFFFD0) == 0x012FFF10)
		{
			o->op = fld(w, 5, 1) ? AI_BLX : AI_BX;
			return o->m != 15;
		}
		if ((w & 0x0FFF0FF0) == 0x016F0F10)
		{
			o->op = AI_CLZ;
			return o->d != 15 && o->m != 15;
		}
		if ((w & 0x0FFF0FFF) == 0x010F0000)
		{
			o->op = AI_MRS;
			return o->d != 15;
		}
		if ((w & 0x0FFFFFF0) == 0x0128F000)
		{
			o->op = AI_MSR;
			o->n = o->m;
			return o->n != 15;
		}
		return false;
	}
	o->op = AI_DP;
	o->x = (u8)x;
	o->s = (u8)s;
	if (im)
	{
		o->sh = AH_IMM;
		o->rot = (u8)fld(w, 8, 4);
		o->imm = rotr(fld(w, 0, 8), 2 * o->rot);
	}
	else if (fld(w, 4, 1))
	{
		o->sh = (u8)(AH_RSR | fld(w, 5, 2));
		o->a = (u8)fld(w, 8, 4);
		if (o->a == 15 || o->m == 15 || o->d == 15 || o->n == 15)
			return false;
	}
	else
		shift(w, o);
	//(who has no first operand , or no result , has 0 there)
	return (x != 13 && x != 15 ? true : !o->n) && (x < 8 || x > 11 ? o->d != 15 : !o->d);
}
//multiplies and the loads of halves , bytes w/ a sign and pairs : bits 7 and 4 are on
static bool mul_misc(u32 w, ad_insn* o)
{
	const u32 k = fld(w, 5, 2);
	if (!k)
	{
		const u32 x = fld(w, 21, 4);
		if (fld(w, 24, 1) || (x != 0 && x != 1 && x != 4 && x != 6))
			return false;
		o->op = x == 0 ? AI_MUL : x == 1   ? AI_MLA
		                          : x == 4 ? AI_UMULL
		                                   : AI_SMULL;
		o->s = (u8)fld(w, 20, 1);
		o->n = (u8)fld(w, 0, 4);
		o->m = (u8)fld(w, 8, 4);
		//(the long ones have the low word where the others have what they add)
		o->d = (u8)fld(w, x < 2 ? 16 : 12, 4);
		o->a = (u8)fld(w, x < 2 ? 12 : 16, 4);
		if (o->n == 15 || o->m == 15 || o->d == 15 || (x ? o->a == 15 : o->a != 0))
			return false;
		return x < 2 || o->d != o->a;
	}
	if (!fld(w, 22, 1))
		return false;
	const bool ld = fld(w, 20, 1);
	o->op = ld || k == 2 ? AI_LDR : AI_STR;
	o->x = k == 1 ? 2 : ld ? (k == 2 ? 1 : 2)
	                       : 8;
	o->s = ld && k != 1;
	o->n = (u8)fld(w, 16, 4);
	o->d = (u8)fld(w, 12, 4);
	o->sh = AH_IMM;
	o->imm = fld(w, 8, 4) << 4 | fld(w, 0, 4);
	const u32 p = fld(w, 24, 1), wb = fld(w, 21, 1);
	o->am = (u8)((p ? AU_PRE : 0) | (fld(w, 23, 1) ? AU_UP : 0) | (!p || wb ? AU_WB : 0));
	if (!p && wb)
		return false;
	if ((o->am & AU_WB) && (o->n == 15 || o->n == o->d))
		return false;
	return o->x == 8 ? !(o->d & 1) && o->d != 14 && !((o->am & AU_WB) && o->n == o->d + 1) : o->d != 15;
}
static bool ldst(u32 w, ad_insn* o)
{
	const bool r = fld(w, 25, 1), ld = fld(w, 20, 1);
	o->op = ld ? AI_LDR : AI_STR;
	o->x = fld(w, 22, 1) ? 1 : 4;
	o->n = (u8)fld(w, 16, 4);
	o->d = (u8)fld(w, 12, 4);
	const u32 p = fld(w, 24, 1), wb = fld(w, 21, 1);
	o->am = (u8)((p ? AU_PRE : 0) | (fld(w, 23, 1) ? AU_UP : 0) | (!p || wb ? AU_WB : 0));
	if (!p && wb)
		return false;
	if (r)
	{
		o->m = (u8)fld(w, 0, 4);
		shift(w, o);
		if (o->m == 15)
			return false;
	}
	else
	{
		o->sh = AH_IMM;
		o->imm = fld(w, 0, 12);
	}
	if ((o->am & AU_WB) && (o->n == 15 || o->n == o->d))
		return false;
	return o->d != 15 || (ld && o->x == 4);
}
//the space of 011 w/ bit 4
static bool media(u32 w, ad_insn* o)
{
	o->d = (u8)fld(w, 12, 4);
	o->n = o->m = (u8)fld(w, 0, 4);
	if ((w & 0xFFF000F0) == 0xE7F000F0)
	{
		o->op = AI_UDF;
		o->imm = fld(w, 8, 12) << 4 | fld(w, 0, 4);
		return true;
	}
	if (o->d == 15)
		return false;
	const u32 k = fld(w, 20, 7);
	if ((w & 0x0FBF0FF0) == 0x06AF0070 || (w & 0x0FBF0FF0) == 0x06BF0070)
	{
		o->op = AI_EXT;
		o->x = (u8)(fld(w, 22, 1) << 1 | fld(w, 20, 1));
		return o->m != 15;
	}
	if ((k & 0x7A) == 0x6A && fld(w, 4, 2) == 1)//(ssat , usat)
	{
		o->op = AI_SAT;
		o->s = !fld(w, 22, 1);
		o->x = (u8)(fld(w, 16, 5) + o->s);
		const u32 n = fld(w, 7, 5);
		o->sh = fld(w, 6, 1) ? AH_ASR : AH_LSL;
		o->imm = fld(w, 6, 1) && !n ? 32 : n;
		return o->n != 15;
	}
	if ((k & 0x7A) == 0x7A && fld(w, 4, 3) == 5)
	{
		o->op = AI_BFX;
		o->s = !fld(w, 22, 1);
		o->imm = fld(w, 7, 5);
		o->x = (u8)(fld(w, 16, 5) + 1);
		return o->n != 15 && o->imm + o->x <= 32;
	}
	if ((k & 0x7E) == 0x7C && fld(w, 4, 3) == 1)
	{
		o->op = AI_BFI;
		o->imm = fld(w, 7, 5);
		if (fld(w, 16, 5) < o->imm)
			return false;
		o->x = (u8)(fld(w, 16, 5) + 1 - o->imm);
		return true;
	}
	return false;
}
//an eight bit float
static u32 fimm(u32 v)
{
	return (v & 0x80) << 24 | (v & 0x40 ? 0x3E000000u : 0x40000000u) | (v & 0x3F) << 19;
}
//coprocessors 10 , 11 : loads and stores , two core registers
static bool vldst(u32 w, ad_insn* o)
{
	const bool dbl = fld(w, 8, 1), ld = fld(w, 20, 1);
	const u32 p = fld(w, 24, 1), u = fld(w, 23, 1), wb = fld(w, 21, 1);
	o->f64 = dbl;
	if ((w & 0x0FE00000) == 0x0C400000)
	{
		o->op = AI_VCORE2;
		o->x = ld;
		o->m = vreg(w, 0, 5, true);
		o->d = (u8)fld(w, 12, 4);
		o->n = (u8)fld(w, 16, 4);
		return dbl && fld(w, 6, 2) == 0 && fld(w, 4, 1) && o->d != 15 && o->n != 15 && !(ld && o->d == o->n);
	}
	o->n = (u8)fld(w, 16, 4);
	o->d = vreg(w, 12, 22, dbl);
	if (p && !wb)
	{
		o->op = ld ? AI_VLDR : AI_VSTR;
		o->imm = 4 * fld(w, 0, 8);
		o->am = (u8)(AU_PRE | (u ? AU_UP : 0));
		return true;
	}
	//(several : up from there , or down and it is moved)
	o->op = ld ? AI_VLDM : AI_VSTM;
	o->x = (u8)(fld(w, 0, 8) / 2);
	o->am = (u8)((p ? AU_PRE : 0) | (u ? AU_UP : 0) | (wb ? AU_WB : 0));
	return dbl && !(w & 1) && p != u && (u || wb) && o->x && o->x <= 16 && o->d + o->x <= 32 && o->n != 15;
}
static bool vdp(u32 w, ad_insn* o)
{
	const bool dbl = fld(w, 8, 1);
	const u32 a = fld(w, 20, 4) & 0xB, lo = fld(w, 6, 1), n7 = fld(w, 7, 1);
	o->f64 = dbl;
	o->d = vreg(w, 12, 22, dbl);
	o->n = vreg(w, 16, 7, dbl);
	o->m = vreg(w, 0, 5, dbl);
	if (a != 11)
	{
		static const u8 t[4][2] = { { AV_MLA, AV_MLS }, { AV_NMLS, AV_NMLA }, { AV_MUL, 0xFF }, { AV_ADD, AV_SUB } };
		o->op = AI_V3;
		o->x = a == 8 ? (lo ? 0xFF : (u32)AV_DIV) : a < 4 ? t[a][lo]
		                                                  : 0xFF;
		return o->x != 0xFF;
	}
	const u32 k = fld(w, 16, 4);
	if (!lo)
	{
		o->op = AI_VMOVI;
		o->x = (u8)(k << 4 | fld(w, 0, 4));
		o->imm = fimm(o->x);
		return !dbl && !fld(w, 4, 4);
	}
	switch (k)
	{
	case 0:
	case 1:
		o->op = AI_V2;
		o->x = k ? (n7 ? AW_SQRT : AW_NEG) : (n7 ? AW_ABS : AW_MOV);
		return true;
	case 4:
	case 5:
		o->op = AI_VCMP;
		o->s = k == 5;
		return !n7 && (k == 4 || !fld(w, 0, 6));
	case 7:
		o->op = AI_VCVTF;
		o->d = vreg(w, 12, 22, !dbl);
		return n7;
	case 8:
		o->op = AI_VCVTI;
		o->s = (u8)n7;
		o->m = vreg(w, 0, 5, false);
		return true;
	case 12:
	case 13:
		o->op = AI_VCVTR;
		o->s = k == 13;
		o->x = (u8)n7;
		o->d = vreg(w, 12, 22, false);
		return true;
	case 10:
	case 14: {
		o->op = AI_VCVTX;
		o->x = k == 14;
		o->s = 1;
		const u32 v = fld(w, 0, 4) << 1 | fld(w, 5, 1);
		o->imm = 32 - v;
		return !dbl && n7;
	}
	}
	return false;
}
//.. moves to and from a core register
static bool vcore(u32 w, ad_insn* o)
{
	const bool dbl = fld(w, 8, 1), rd = fld(w, 20, 1);
	const u32 a = fld(w, 21, 3);
	o->n = (u8)fld(w, 12, 4);
	if ((w & 0x0FEF0FFF) == 0x0EE10A10)
	{
		o->op = rd ? AI_VMRS : AI_VMSR;
		o->d = o->n;
		return rd || o->n != 15;
	}
	if (o->n == 15 || fld(w, 0, 4))
		return false;
	o->x = rd;
	if (!dbl)
	{
		o->op = AI_VCORE1;
		o->d = vreg(w, 16, 7, false);
		return !a && !fld(w, 5, 2);
	}
	const u8 d = vreg(w, 16, 7, true);
	if (a == 4)//(.32 , a double)
	{
		o->op = AI_VDUPC;
		o->d = d;
		return !rd && !fld(w, 5, 2);
	}
	o->op = AI_VCORE1;
	o->f64 = 1;
	o->d = (u8)(2 * d + a);
	return a < 2 && !fld(w, 5, 2);
}
static bool neon(u32 w, ad_insn* o)
{
	const u32 u = fld(w, 24, 1), c = fld(w, 8, 4), k = fld(w, 20, 2), q = fld(w, 6, 1), b4 = fld(w, 4, 1);
	o->d = vreg(w, 12, 22, true);
	o->n = vreg(w, 16, 7, true);
	o->m = vreg(w, 0, 5, true);
	if (!fld(w, 23, 1))
	{
		o->op = AI_N3;
		if (q)
			return false;
		if (c == 13)
		{
			o->x = !u     ? (b4 ? (k == 0 ? (u32)AN_MLA : k == 2 ? (u32)AN_MLS
			                                                     : 0xFF)
			                    : (k == 0 ? (u32)AN_ADD : k == 2 ? (u32)AN_SUB
			                                                     : 0xFF))
			       : k    ? 0xFF
			         : b4 ? (u32)AN_MUL
			              : (u32)AN_PADD;
			return o->x != 0xFF;
		}
		o->x = AN_BSL;
		return u && c == 1 && k == 1 && b4;
	}
	if (!b4)
	{
		if (k == 3 && !u)
		{
			//(vext : by four bytes)
			o->op = AI_NEXT;
			return c == 4 && !q;
		}
		if (k == 2 && !u)
		{
			if (!q || (c != 9 && c != 1 && c != 5))
				return false;
			o->op = AI_NX;
			o->x = c == 9 ? AN_MUL : c == 1 ? AN_MLA
			                                : AN_MLS;
			//(a single of the first sixteen)
			o->m = (u8)(2 * fld(w, 0, 4) + fld(w, 5, 1));
			return true;
		}
		if (k != 3)
			return false;
		if (c == 12)
		{
			o->op = AI_NDUP;
			o->m = (u8)(2 * o->m + fld(w, 19, 1));
			return !q && !fld(w, 7, 1) && fld(w, 16, 3) == 4;
		}
		const u32 sz = fld(w, 18, 2), a = fld(w, 16, 2), y = fld(w, 6, 5);
		if (a == 2 && !fld(w, 11, 1) && fld(w, 8, 3) == 2)
		{
			o->op = AI_NQMOVN;
			o->x = (u8)(2 << sz);
			//(y & 3 : 1 to unsigned of signed , 2 signed , 3 unsigned)
			o->s = (y & 3) != 3;
			o->a = (y & 3) == 2;
			return sz < 2 && (y & 3) && !(o->m & 1);
		}
		o->op = AI_N2;
		if (sz != 2)
			return false;
		if (a == 3)
		{
			o->op = AI_NCVT;
			o->s = 1;
			o->x = c == 7;
			return (c == 7 || c == 6) && !fld(w, 6, 2);
		}
		if (a == 1 && (c == 7 || c == 4))
		{
			if (q)
				return false;
			o->x = c == 4 ? (u32)AN_GE0 : fld(w, 7, 1) ? (u32)AN_NEG
			                                           : (u32)AN_ABS;
			return c == 7 || fld(w, 7, 1);
		}
		o->x = AN_REV;
		return !a && !c && !fld(w, 6, 2);
	}
	//(shifts by an immediate , or one)
	const u32 i6 = fld(w, 16, 6), l = fld(w, 7, 1);
	if (!l && !(i6 >> 3))
	{
		o->op = AI_NIMM;
		o->x = (u8)(u << 7 | fld(w, 16, 3) << 4 | fld(w, 0, 4));
		o->s = (u8)fld(w, 5, 1);//(the other way round)
		o->imm = c == 15 ? fimm(o->x) : o->s ? ~(u32)o->x
		                                     : o->x;
		return !q && (c == 15 ? !o->s : !c);
	}
	if (l)
	{
		//(a double as one number , by 32)
		o->op = c == 5 ? AI_NSLI : AI_NSRI;
		return u && !q && i6 == 32 && (c == 5 || c == 4);
	}
	if (c == 14 || c == 15)
	{
		o->op = AI_NCVT;
		o->s = !u;
		o->x = c == 15;
		o->imm = 64 - i6;
		return !u && !q && i6 >= 32;
	}
	if (c == 10)
	{
		o->op = AI_NMOVL;
		o->s = !u;
		o->x = i6 == 8 ? 1 : i6 == 16 ? 2
		                              : 0;
		return !q && o->x && !(o->d & 1);
	}
	return false;
}
static bool nldst(u32 w, ad_insn* o)
{
	const u32 t = fld(w, 8, 4), l = fld(w, 21, 1);
	o->d = vreg(w, 12, 22, true);
	o->n = (u8)fld(w, 16, 4);
	if (fld(w, 20, 1) || o->n == 15 || fld(w, 0, 4) != 15)
		return false;
	if (!fld(w, 23, 1))
	{
		o->op = l ? AI_NLD : AI_NST;
		o->x = t == 7 ? 1 : t == 10    ? 2
		                    : t == 6   ? 3
		                      : t == 2 ? 4
		                               : 0;
		return o->x && fld(w, 4, 4) == 8 && o->d + o->x <= 32;
	}
	if (t == 12)
	{
		o->op = AI_NLDD;
		return l && fld(w, 4, 4) == 8;
	}
	o->op = l ? AI_NLD1 : AI_NST1;
	o->d = (u8)(2 * o->d + fld(w, 7, 1));
	return t == 8 && !fld(w, 4, 3);
}
static bool pld(u32 w, ad_insn* o)
{
	o->op = AI_PLD;
	o->n = (u8)fld(w, 16, 4);
	o->sh = AH_IMM;
	o->imm = fld(w, 0, 12);
	o->am = (u8)(AU_PRE | (fld(w, 23, 1) ? AU_UP : 0));
	return (w & 0xFF70F000) == 0xF550F000 && o->n != 15;
}
bool ad_decode(u32 w, ad_insn* o)
{
	memset(o, 0, sizeof(*o));
	o->cc = (u8)(w >> 28);
	bool ok = false;
	if (o->cc == 15)
	{
		o->cc = 14;
		ok = fld(w, 25, 3) == 1 ? neon(w, o) : fld(w, 24, 4) == 4 ? nldst(w, o)
		                                                          : pld(w, o);
	}
	else
		switch (fld(w, 25, 3))
		{
		case 0:
			ok = (w & 0x90) == 0x90 ? mul_misc(w, o) : dp(w, o);
			break;
		case 1:
			ok = dp(w, o);
			break;
		case 2:
			ok = ldst(w, o);
			break;
		case 3:
			ok = fld(w, 4, 1) ? media(w, o) : ldst(w, o);
			break;
		case 4: {
			const u32 p = fld(w, 24, 1), u = fld(w, 23, 1);
			o->op = fld(w, 20, 1) ? AI_LDM : AI_STM;
			o->n = (u8)fld(w, 16, 4);
			o->regs = (u16)w;
			o->am = (u8)((p ? AU_PRE : 0) | (u ? AU_UP : 0) | (fld(w, 21, 1) ? AU_WB : 0));
			//(w/ its own register among them : unknown , or not what one would think)
			ok = !fld(w, 22, 1) && o->regs && o->n != 15 && !((o->am & AU_WB) && (o->regs >> o->n & 1));
			break;
		}
		case 5:
			o->op = fld(w, 24, 1) ? AI_BL : AI_B;
			o->imm = (u32)((s32)(w << 8) >> 6) + 8;
			ok = true;
			break;
		case 6:
			ok = fld(w, 9, 3) == 5 && vldst(w, o);
			break;
		case 7:
			ok = !fld(w, 24, 1) && fld(w, 9, 3) == 5 && (fld(w, 4, 1) ? vcore(w, o) : vdp(w, o));
			break;
		}
	if (!ok)
		memset(o, 0, sizeof(*o));
	return ok;
}

//---- as text ----
struct txt
{
	char* t;
	u32 n, cap;
};
static void put(txt& t, const char* fmt, ...) NGC_PRINTF(2, 3);
static void put(txt& t, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	if (t.n < t.cap)
		t.n += (u32)vsnprintf(t.t + t.n, t.cap - t.n, fmt, a);
	va_end(a);
}
static const char* const rn[16] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "sl", "fp", "ip", "sp", "lr", "pc" };
static const char* const cn[15] = { "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "" };
static const char* const sn[4] = { "lsl", "lsr", "asr", "ror" };
static void shifted(txt& t, const ad_insn& i)
{
	put(t, "%s", rn[i.m]);
	if (i.sh & AH_RSR)
		put(t, ", %s %s", sn[i.sh & 3], rn[i.a]);
	else if (i.sh == AH_RRX)
		put(t, ", rrx");
	else if (i.imm)
		put(t, ", %s #%u", sn[i.sh], i.imm);
}
static void op2(txt& t, const ad_insn& i)
{
	if (i.sh != AH_IMM)
		return shifted(t, i);
	//(one that would be made another way is told by its two parts)
	const u32 v = i.rot ? i.imm << 2 * i.rot | i.imm >> (32 - 2 * i.rot) : i.imm;
	u32 r = 0;
	while (r < 16 && (r ? i.imm << 2 * r | i.imm >> (32 - 2 * r) : i.imm) > 255)
		r++;
	if (r == i.rot)
		put(t, "#%d", (s32)i.imm);
	else
		put(t, "#%u, %u", v, 2 * i.rot);
}
static void addr(txt& t, const ad_insn& i)
{
	put(t, "[%s", rn[i.n]);
	if (!(i.am & AU_PRE))
		put(t, "]");
	const char* const sg = i.am & AU_UP ? "" : "-";
	if (i.sh == AH_IMM || i.op == AI_VLDR || i.op == AI_VSTR)
	{
		if (i.imm || !(i.am & AU_UP) || (i.am & AU_WB))
			put(t, ", #%s%u", sg, i.imm);
	}
	else
	{
		put(t, ", %s", sg);
		shifted(t, i);
	}
	if (i.am & AU_PRE)
		put(t, "]%s", i.am & AU_WB ? "!" : "");
}
static void list(txt& t, u32 r)
{
	put(t, "{");
	for (u32 i = 0, k = 0; i < 16; i++)
		if (r >> i & 1)
			put(t, "%s%s", k++ ? ", " : "", rn[i]);
	put(t, "}");
}
u32 ad_text(const ad_insn& i, u32 pc, char* out, u32 cap)
{
	txt t = { out, 0, cap };
	const char* const c = i.op ? cn[i.cc] : "";
	const char v = i.f64 ? 'd' : 's';
	static const char* const dn[16] = { "and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn" };
	const char* const sf = i.f64 ? "f64" : "f32";
	switch (i.op)
	{
	case AI_DP:
		if (i.x == 13 && i.sh != AH_IMM && (i.sh != AH_LSL || i.imm))
		{
			//(a shift's own name)
			put(t, "%s%s%s\t%s, %s", i.sh == AH_RRX ? "rrx" : sn[i.sh & 3], i.s ? "s" : "", c, rn[i.d], rn[i.m]);
			if (i.sh & AH_RSR)
				put(t, ", %s", rn[i.a]);
			else if (i.sh != AH_RRX)
				put(t, ", #%u", i.imm);
			break;
		}
		put(t, "%s%s%s\t", dn[i.x], i.s && (i.x < 8 || i.x > 11) ? "s" : "", c);
		if (i.x < 8 || i.x > 11)
			put(t, "%s, ", rn[i.d]);
		if (i.x != 13 && i.x != 15)
			put(t, "%s, ", rn[i.n]);
		op2(t, i);
		break;
	case AI_MOVW:
	case AI_MOVT:
		put(t, "%s%s\t%s, #%u", i.op == AI_MOVW ? "movw" : "movt", c, rn[i.d], i.imm);
		break;
	case AI_MUL:
		put(t, "mul%s%s\t%s, %s, %s", i.s ? "s" : "", c, rn[i.d], rn[i.n], rn[i.m]);
		break;
	case AI_MLA:
		put(t, "mla%s%s\t%s, %s, %s, %s", i.s ? "s" : "", c, rn[i.d], rn[i.n], rn[i.m], rn[i.a]);
		break;
	case AI_UMULL:
	case AI_SMULL:
		put(t, "%s%s%s\t%s, %s, %s, %s", i.op == AI_UMULL ? "umull" : "smull", i.s ? "s" : "", c, rn[i.d], rn[i.a], rn[i.n], rn[i.m]);
		break;
	case AI_CLZ:
		put(t, "clz%s\t%s, %s", c, rn[i.d], rn[i.m]);
		break;
	case AI_EXT:
		put(t, "%cxt%c%s\t%s, %s", i.x & 2 ? 'u' : 's', i.x & 1 ? 'h' : 'b', c, rn[i.d], rn[i.m]);
		break;
	case AI_BFX:
		put(t, "%cbfx%s\t%s, %s, #%u, #%u", i.s ? 's' : 'u', c, rn[i.d], rn[i.n], i.imm, i.x);
		break;
	case AI_BFI:
		if (i.n == 15)
			put(t, "bfc%s\t%s, #%u, #%u", c, rn[i.d], i.imm, i.x);
		else
			put(t, "bfi%s\t%s, %s, #%u, #%u", c, rn[i.d], rn[i.n], i.imm, i.x);
		break;
	case AI_SAT:
		put(t, "%csat%s\t%s, #%u, %s", i.s ? 's' : 'u', c, rn[i.d], i.x, rn[i.n]);
		if (i.imm || i.sh)
			put(t, ", %s #%u", i.sh ? "asr" : "lsl", i.imm & 31);
		break;
	case AI_LDR:
	case AI_STR:
		if (i.n == 13 && i.x == 4 && i.sh == AH_IMM && i.imm == 4 && i.am == (i.op == AI_LDR ? AU_UP | AU_WB : AU_PRE | AU_WB))
		{
			put(t, "%s%s\t{%s}", i.op == AI_LDR ? "pop" : "push", c, rn[i.d]);
			break;
		}
		put(t, "%s%s%s%s\t%s, ", i.op == AI_LDR ? "ldr" : "str", i.s ? "s" : "", i.x == 1 ? "b" : i.x == 2   ? "h"
		                                                                                          : i.x == 8 ? "d"
		                                                                                                     : "",
		    c, rn[i.d]);
		addr(t, i);
		break;
	case AI_LDM:
	case AI_STM: {
		const bool ld = i.op == AI_LDM, one = !(i.regs & (i.regs - 1));
		if (i.n == 13 && i.am == (ld ? AU_UP | AU_WB : AU_PRE | AU_WB) && !one)
			put(t, "%s%s\t", ld ? "pop" : "push", c);
		else
		{
			static const char* const am[4] = { "da", "db", "ia", "ib" };
			const char* const a = am[(i.am & AU_UP ? 2 : 0) + (i.am & AU_PRE)];
			put(t, "%s%s%s\t%s%s, ", ld ? "ldm" : "stm", (i.am & 7) == AU_UP ? "" : (i.am & 3) == AU_UP ? (ld && i.n != 13 ? "" : "ia")
			                                                                                            : a,
			    c, rn[i.n], i.am & AU_WB ? "!" : "");
		}
		list(t, i.regs);
		break;
	}
	case AI_B:
	case AI_BL:
		put(t, "b%s%s\t0x%x", i.op == AI_BL ? "l" : "", c, pc + i.imm);
		break;
	case AI_BX:
	case AI_BLX:
		put(t, "b%sx%s\t%s", i.op == AI_BLX ? "l" : "", c, rn[i.m]);
		break;
	case AI_PLD:
		put(t, "pld\t");
		addr(t, i);
		break;
	case AI_NOP:
		put(t, "nop%s\t{0}", c);
		break;
	case AI_UDF:
		put(t, "udf\t#%u", i.imm);
		break;
	case AI_MRS:
		put(t, "mrs%s\t%s, CPSR", c, rn[i.d]);
		break;
	case AI_MSR:
		put(t, "msr%s\tCPSR_f, %s", c, rn[i.n]);
		break;
	case AI_VMRS:
		put(t, "vmrs%s\t%s, fpscr", c, i.d == 15 ? "APSR_nzcv" : rn[i.d]);
		break;
	case AI_VMSR:
		put(t, "vmsr%s\tfpscr, %s", c, rn[i.d]);
		break;
	case AI_VLDR:
	case AI_VSTR:
		put(t, "v%s%s\t%c%u, ", i.op == AI_VLDR ? "ldr" : "str", c, v, i.d);
		addr(t, i);
		break;
	case AI_VLDM:
	case AI_VSTM:
		if (i.n == 13 && i.am == (i.op == AI_VLDM ? AU_UP | AU_WB : AU_PRE | AU_WB))
			put(t, "%s%s\t", i.op == AI_VLDM ? "vpop" : "vpush", c);
		else
			put(t, "v%s%s%s\t%s%s, ", i.op == AI_VLDM ? "ldm" : "stm", i.am & AU_UP ? "ia" : "db", c, rn[i.n], i.am & AU_WB ? "!" : "");
		put(t, i.x > 1 ? "{d%u-d%u}" : "{d%u}", i.d, i.d + i.x - 1);
		break;
	case AI_VMOVI:
		put(t, "vmov%s.f32\ts%u, #%u @ 0x%08x", c, i.d, i.x, i.imm);
		break;
	case AI_V3: {
		static const char* const n[] = { "vadd", "vsub", "vmul", "vdiv", "vmla", "vmls", "vnmla", "vnmls" };
		put(t, "%s%s.%s\t%c%u, %c%u, %c%u", n[i.x], c, sf, v, i.d, v, i.n, v, i.m);
		break;
	}
	case AI_V2: {
		static const char* const n[] = { "vmov", "vabs", "vneg", "vsqrt" };
		put(t, "%s%s.%s\t%c%u, %c%u", n[i.x], c, sf, v, i.d, v, i.m);
		break;
	}
	case AI_VCMP:
		put(t, "vcmp%s.%s\t%c%u, ", c, sf, v, i.d);
		if (i.s)
			put(t, "#0.0");
		else
			put(t, "%c%u", v, i.m);
		break;
	case AI_VCVTF:
		put(t, i.f64 ? "vcvt%s.f32.f64\ts%u, d%u" : "vcvt%s.f64.f32\td%u, s%u", c, i.d, i.m);
		break;
	case AI_VCVTI:
		put(t, "vcvt%s.%s.%c32\t%c%u, s%u", c, sf, i.s ? 's' : 'u', v, i.d, i.m);
		break;
	case AI_VCVTR:
		put(t, "vcvt%s%s.%c32.%s\ts%u, %c%u", i.x ? "" : "r", c, i.s ? 's' : 'u', sf, i.d, v, i.m);
		break;
	case AI_VCVTX:
		put(t, i.x ? "vcvt%s.s32.f32\ts%u, s%u, #%u" : "vcvt%s.f32.s32\ts%u, s%u, #%u", c, i.d, i.d, i.imm);
		break;
	case AI_VCORE1: {
		char a[16];
		snprintf(a, sizeof(a), i.f64 ? "d%u[%u]" : "s%u", i.f64 ? i.d / 2u : i.d, i.d & 1u);
		if (i.x)
			put(t, "vmov%s%s\t%s, %s", c, i.f64 ? ".32" : "", rn[i.n], a);
		else
			put(t, "vmov%s%s\t%s, %s", c, i.f64 ? ".32" : "", a, rn[i.n]);
		break;
	}
	case AI_VCORE2:
		if (i.x)
			put(t, "vmov%s\t%s, %s, d%u", c, rn[i.d], rn[i.n], i.m);
		else
			put(t, "vmov%s\td%u, %s, %s", c, i.m, rn[i.d], rn[i.n]);
		break;
	case AI_VDUPC:
		put(t, "vdup%s.32\td%u, %s", c, i.d, rn[i.n]);
		break;
	case AI_N3: {
		static const char* const n[] = { "vadd.f32", "vsub.f32", "vmul.f32", "vmla.f32", "vmls.f32", "vbsl", "vpadd.f32" };
		put(t, "%s\td%u, d%u, d%u", n[i.x], i.d, i.n, i.m);
		break;
	}
	case AI_NX:
		put(t, "%s.f32\td%u, d%u, d%u[%u]", i.x == AN_MUL ? "vmul" : i.x == AN_MLA ? "vmla"
		                                                                           : "vmls",
		    i.d, i.n, i.m / 2u, i.m & 1u);
		break;
	case AI_N2:
		put(t, i.x == AN_GE0 ? "vcge.f32\td%u, d%u, #0" : i.x == AN_REV   ? "vrev64.32\td%u, d%u"
		                                                  : i.x == AN_NEG ? "vneg.f32\td%u, d%u"
		                                                                  : "vabs.f32\td%u, d%u",
		    i.d, i.m);
		break;
	case AI_NDUP:
		put(t, "vdup.32\td%u, d%u[%u]", i.d, i.m / 2u, i.m & 1u);
		break;
	case AI_NEXT:
		put(t, "vext.8\td%u, d%u, d%u, #4", i.d, i.n, i.m);
		break;
	case AI_NSLI:
	case AI_NSRI:
		put(t, "%s.64\td%u, d%u, #32", i.op == AI_NSLI ? "vsli" : "vsri", i.d, i.m);
		break;
	case AI_NIMM:
		if (i.s || i.imm < 256)
			put(t, "%s.i32\td%u, #%u @ 0x%08x", i.s ? "vmvn" : "vmov", i.d, i.x, i.x);
		else
		{
			f32 v;
			memcpy(&v, &i.imm, 4);
			put(t, "vmov.f32\td%u, #%.9g @ 0x%08x", i.d, (f64)v, i.imm);
		}
		break;
	case AI_NCVT:
		put(t, i.x ? "vcvt.s32.f32\td%u, d%u" : "vcvt.f32.s32\td%u, d%u", i.d, i.m);
		if (i.imm)
			put(t, ", #%u", i.imm);
		break;
	case AI_NMOVL:
		put(t, "vmovl.%c%u\tq%u, d%u", i.s ? 's' : 'u', 8 * i.x, i.d / 2u, i.m);
		break;
	case AI_NQMOVN:
		put(t, "vqmov%sn.%c%u\td%u, q%u", i.s && !i.a ? "u" : "", i.s ? 's' : 'u', 8 * i.x, i.d, i.m / 2u);
		break;
	case AI_NLD:
	case AI_NST:
		put(t, "v%s1.32\t{d%u", i.op == AI_NLD ? "ld" : "st", i.d);
		if (i.x > 1)
			put(t, "-d%u", i.d + i.x - 1);
		put(t, "}, [%s]", rn[i.n]);
		break;
	case AI_NST1:
	case AI_NLD1:
		put(t, "v%s1.32\t{d%u[%u]}, [%s]", i.op == AI_NLD1 ? "ld" : "st", i.d / 2u, i.d & 1u, rn[i.n]);
		break;
	case AI_NLDD:
		put(t, "vld1.32\t{d%u[]}, [%s]", i.d, rn[i.n]);
		break;
	default:
		put(t, "?");
	}
	return t.n;
}
