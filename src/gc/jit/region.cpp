//region former : guest code -> G-IR
#include "region.h"
#include "rt.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/mem/mem.h"
#if NGC_AOT_RUN
#include "gc/aot/aot_run.h"
#endif

#define I_B_SELF 0x48000000

u32 rgn_blk_at(const nfn& f, u32 pc)
{
	for (u32 b = 0; b < f.nb; b++)
		if ((f.b[b].fl & BF_GHEAD) && f.b[b].gpc == pc)
			return b;
	return NIR_NOBLK;
}

//---- followed calls (profile.calls) ----
//a bl to a small leaf : its blocks are in the region , per call (the return address names them , rb[b] , 0 : not in a
//callee) . lr holds the return address all along , so its blr is a branch there
static u32 rb[NIR_MAXB];
//(two ways out of each block)
#if NGC_AOT
#define RGN_MAXQ (2 * NIR_MAXB)
#else
#define RGN_MAXQ NIR_MAXB
#endif
static u32 blk_at(const nfn& f, u32 pc, u32 ret)
{
	for (u32 b = 0; b < f.nb; b++)
		if (f.b[b].gpc == pc && rb[b] == ret)
			return b;
	return NIR_NOBLK;
}
//pc is inside a formed block , past its head
static bool in_blk(const nfn& f, u32 pc, u32 ret)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		const irb& x = f.b[b];
		if (rb[b] == ret && pc > x.gpc && pc < x.gpc + 4 * x.ng)
			return true;
	}
	return false;
}
//the code from pc on up to its blrs : a few blocks w/o calls , lr writes or anything else that ends a block but b / bc
#define LEAF_MAXB 12
#define LEAF_MAXI 72
static bool is_leaf(u32 pc)
{
	u32 q[LEAF_MAXB], n = 1, ni = 0;
	bool ret = false;
	q[0] = pc;
	for (u32 i = 0; i < n; i++)
		for (u32 a = q[i];; a += 4)
		{
			if (++ni > LEAF_MAXI || mem_ram_pa(a, 4) == 0xFFFFFFFF)
				return false;
			u32 w = g_fetch32(a), g = gisa::decode(w);
			if (g >= gisa::GOP_INVALID)
				return false;
			if (!gisa::ends_block(g, w))
			{
				if (gisa::ud(g, w).def.xs & gisa::XS_LR)
					return false;
				continue;
			}
			u32 t[2] = { 0, 0 };
			if ((g == gisa::GOP_bx || g == gisa::GOP_bcx) && !(w & 1))
			{
				t[0] = rgn_br_target(g, w, a);
				t[1] = g == gisa::GOP_bcx ? a + 4 : 0;
			}
			else if (g == gisa::GOP_bclrx && !(w & 1))
			{
				ret = true;
				t[1] = (w >> 21 & 0x14) == 0x14 ? 0 : a + 4;
			}
			else
				return false;
			for (u32 k = 0; k < 2; k++)
			{
				u32 j = 0;
				while (t[k] && j < n && q[j] != t[k])
					j++;
				if (!t[k] || j < n)
					continue;
				if (n == LEAF_MAXB)
					return false;
				q[n++] = t[k];
			}
			break;
		}
	return ret;
}

//(a fetch outside of ram may be an mmio read)
static bool in_ram(u32 pc)
{
	return mem_ram_pa(pc, 4) != 0xFFFFFFFF;
}
//insns of the guest block at bpc (to its block ending op , the cap , or a test mode 'b .')
static u32 blk_len(u32 bpc, u32 pc, u32 cap, u32 flags)
{
	u32 n = 0;
	for (u32 a = bpc; n < cap && in_ram(a); a += 4)
	{
		u32 w = g_fetch32(a);
		if ((flags & RF_STOPB) && w == I_B_SELF && a != pc)
			break;
		n++;
		if (gisa::ends_block(gisa::decode(w), w))
			break;
	}
	return n;
}

u32 rgn_br_target(u32 gop, u32 word, u32 pc)
{
	u32 aa = (word >> 1) & 1;
	u32 disp = 0;
	if (gop == gisa::GOP_bx)
		disp = gisa::field(gop, gisa::K_LI, word) << 2;
	else if (gop == gisa::GOP_bcx)
		disp = gisa::field(gop, gisa::K_BD, word) << 2;
	return (aa ? 0 : pc) + disp;
}

//---- idle loops (RF_IDLE) ----
#define IDLE_MAXI 16

//an idle loop's insn : the gprs it reads / writes , the cr fields it reads / writes (bit masks) , false if it can't
//be in one
static bool idle_op(u32 w, u32* rg, u32* wg, u32* rc, u32* wc)
{
	u32 po = w >> 26, d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
	u32 ra = a ? 1u << a : 0u;
	*rg = *wg = *rc = *wc = 0;
	switch (po)
	{
	case 32://lwz
	case 34://lbz
	case 40://lhz
	case 42://lha
		*rg = ra;
		*wg = 1u << d;
		return true;
	case 10://cmpli
	case 11://cmpi
		*rg = 1u << a;
		*wc = 1u << (d >> 2);
		return true;
	case 21://rlwinm
		*rg = 1u << d;
		*wg = 1u << a;
		*wc = (w & 1) ? 1u : 0u;
		return true;
	case 28://andi.
	case 29://andis.
		*rg = 1u << d;
		*wg = 1u << a;
		*wc = 1;
		return true;
	case 31:
		switch ((w >> 1) & 0x3FF)
		{
		case 23://lwzx
		case 87://lbzx
		case 279://lhzx
		case 343://lhax
			*rg = ra | 1u << b;
			*wg = 1u << d;
			return true;
		case 0://cmp
		case 32://cmpl
			*rg = 1u << a | 1u << b;
			*wc = 1u << (d >> 2);
			return true;
		}
		return false;
	}
	return false;
}

u32 rgn_idle_len(u32 pc)
{
	u32 rg[IDLE_MAXI], wg[IDLE_MAXI], rc[IDLE_MAXI], wc[IDLE_MAXI];
	u32 n = 0, allg = 0, allc = 0;
	for (;; n++)
	{
		if (n == IDLE_MAXI)
			return 0;
		u32 a = pc + 4 * n, w = g_fetch32(a);
		u32 po = w >> 26;
		//the back edge : b / bc w/o aa , lk , to pc . bc's bo w/ 4 set (no ctr decrement) , w/o 16 it reads cr bit bi
		if ((po == 18 && (w & 3) == 0) || (po == 16 && (w & 3) == 0 && (w & (4 << 21))))
		{
			if (rgn_br_target(po == 18 ? gisa::GOP_bx : gisa::GOP_bcx, w, a) != pc)
				return 0;
			rg[n] = wg[n] = wc[n] = 0;
			rc[n] = (po == 16 && !(w & (16 << 21))) ? 1u << (((w >> 16) & 31) >> 2) : 0u;
			n++;
			break;
		}
		if (!idle_op(w, &rg[n], &wg[n], &rc[n], &wc[n]))
			return 0;
		allg |= wg[n];
		allc |= wc[n];
	}
	//a register the loop writes is read only after it was written in the same iteration
	u32 defg = 0, defc = 0;
	for (u32 i = 0; i < n; i++)
	{
		if ((rg[i] & allg & ~defg) || (rc[i] & allc & ~defc))
			return 0;
		defg |= wg[i];
		defc |= wc[i];
	}
	return n;
}

void rgn_form(nfn& f, u32 pc, const jit_profile& p, u32 flags)
{
	nfn_init(f, f.ar);
	if ((u32)p.max_insns < NIR_JIT_MAXG)
		nir_limits_jit(f);
	f.pc0 = pc;
	f.mtag = gc_ctx()->mtag;
	f.props = P_GIR;
	nb_begin(f);
	u32 cap = (flags & RF_EXACT) ? 1 : GISA_BLK_CAP;
	u32 maxi = p.max_insns ? p.max_insns : 1;
	u32 maxb = p.max_blocks ? p.max_blocks : 1;
	if (maxi > f.maxg)
		maxi = f.maxg;
	//guest block heads to form , fifo (region order)
	u32 work[RGN_MAXQ], wret[RGN_MAXQ];
	u32 qh = 0, qt = 0;
	wret[qt] = 0;
	work[qt++] = pc;
	while (qh < qt && f.nb < maxb && f.ng < maxi)
	{
		u32 ret = wret[qh], bpc = work[qh++];
		if (blk_at(f, bpc, ret) != NIR_NOBLK || in_blk(f, bpc, ret))
			continue;
		//a way that was never taken may lead anywhere
		if (bpc != pc && !in_ram(bpc))
			continue;
		//test mode : a 'b .' at a block head out of the entry stays out (the dispatcher stops there)
		if ((flags & RF_STOPB) && bpc != pc && g_fetch32(bpc) == I_B_SELF)
			continue;
		//an idle loop is a region of its own (its back edge goes to C , idle_exit)
		if ((flags & RF_IDLE) && bpc != pc && rgn_idle_len(bpc))
			continue;
#if NGC_AOT_RUN
		//the aot's
		if (bpc != pc && aot_stop_at(bpc, f.mtag))
			continue;
#endif
		//a block that doesn't fit whole stays out : cut short it would end where the interpreter's doesn't
		if (f.nb && f.ng + blk_len(bpc, pc, cap, flags) > maxi)
			continue;
		u16 b = nir_blk(f, bpc);
		rb[b] = ret;
		u32 tret = ret, fret = ret;//what the taken / fall through blocks belong to
		nb_at(f, b);
		irb& x = f.b[b];
		x.fl = BF_GHEAD;
		x.g0 = f.ng;
		bool ran = maxb > 1 && ((bpc == pc && (flags & RF_RAN)) || rt_ran(bpc, f.mtag));
		u32 a = bpc;
		for (;;)
		{
			if (x.ng >= cap || f.ng >= maxi || (x.ng && maxb > 1 && !in_ram(a)))
			{
				x.fl |= BF_CAP;
				x.fpc = a;
				break;
			}
			u32 w = g_fetch32(a);
			if ((flags & RF_STOPB) && w == I_B_SELF && a != pc)
			{
				x.fl |= BF_STOPB;
				x.fpc = a;
				break;
			}
#if NGC_AOT_RUN
			aot_seen(a, w);
#endif
			u32 gop = gisa::decode(w);
			u16 gi = f.ng++;
			ginsn& g = f.g[gi];
			g.gpc = a;
			g.word = w;
			g.gop = (u16)gop;
			g.ofs = (u8)x.ng;
			g.gfl = ran ? GF_RAN : 0;
			nb_add(f, (u16)gop, T_NONE, 0, 0, 0, w, gi);
			x.ng++;
			a += 4;
			if (gisa::ends_block(gop, w))
			{
				//direct branches w/o lk : the target , bc also falls through . calls , indirect branches and the other
				//block enders end the region path here
				bool lk = (w & 1) != 0;
				if (gop == gisa::GOP_bx && !lk)
					x.tpc = rgn_br_target(gop, w, a - 4);
				else if (gop == gisa::GOP_bcx && !lk)
				{
					x.tpc = rgn_br_target(gop, w, a - 4);
					x.fpc = a;
				}
				else if (p.calls && gop == gisa::GOP_bx && !ret && is_leaf(rgn_br_target(gop, w, a - 4)))
				{
					x.tpc = rgn_br_target(gop, w, a - 4);
					tret = a;
				}
				else if (p.calls && gop == gisa::GOP_bclrx && !lk)
				{
					if ((w >> 21 & 0x14) != 0x14)
						x.fpc = a;
					x.tpc = ret;
					tret = 0;
					if (!ret && x.fpc)
						x.fl |= BF_OUT;
				}
				if ((flags & RF_IDLE) && x.tpc == bpc && !(x.fl & BF_CAP) && rgn_idle_len(bpc) == x.ng)
					x.fl |= BF_IDLE;
				break;
			}
		}
		if (maxb > 1)
		{
			if (x.tpc && qt < (nir_big(f) ? RGN_MAXQ : NIR_JIT_MAXB))
			{
				wret[qt] = tret;
				work[qt++] = x.tpc;
			}
			if (x.fpc && !(x.fl & BF_STOPB) && qt < (nir_big(f) ? RGN_MAXQ : NIR_JIT_MAXB))
			{
				wret[qt] = fret;
				work[qt++] = x.fpc;
			}
		}
		x.ann = tret == ret ? 0 : tret ? 1
		                               : 2;//(the taken edge calls , returns)
	}
	nb_end(f);
	//edges into the region : forward only w/o loops , one pred per block w/o merges
	u8 npr[NIR_MAXB];
	memset(npr, 0, sizeof(npr));
	for (u32 b = 0; b < f.nb; b++)
	{
		irb& x = f.b[b];
		u32 t[2] = { (x.fl & BF_IDLE) ? 0 : x.tpc, (x.fl & BF_STOPB) ? 0 : x.fpc };
		for (u32 s = 0; s < 2; s++)
		{
			u32 r = s || !x.ann ? rb[b] : x.ann == 1 ? f.g[x.g0 + x.ng - 1].gpc + 4
			                                         : 0;
			u32 to = t[s] ? blk_at(f, t[s], r) : NIR_NOBLK;
			if (to != NIR_NOBLK && !p.loops && to <= b)
				to = NIR_NOBLK;
			if (to != NIR_NOBLK && !p.merges && npr[to])
				to = NIR_NOBLK;
			if (to != NIR_NOBLK)
				npr[to]++;
			x.succ[s] = (u16)to;
		}
		x.ann = 0;
	}
}
