//region former : guest code -> G-IR
#include "region.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"

#define I_B_SELF 0x48000000

u32 rgn_blk_at(const nfn& f, u32 pc)
{
	for (u32 b = 0; b < f.nb; b++)
		if ((f.b[b].fl & BF_GHEAD) && f.b[b].gpc == pc)
			return b;
	return NIR_NOBLK;
}

//pc is inside a formed block , past its head
static bool in_blk(const nfn& f, u32 pc)
{
	for (u32 b = 0; b < f.nb; b++)
	{
		const irb& x = f.b[b];
		if ((x.fl & BF_GHEAD) && pc > x.gpc && pc < x.gpc + 4 * x.ng)
			return true;
	}
	return false;
}

//insns of the guest block at bpc (to its block ending op , the cap , or a test mode 'b .')
static u32 blk_len(u32 bpc, u32 pc, u32 cap, u32 flags)
{
	u32 n = 0;
	for (u32 a = bpc; n < cap; a += 4)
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
	f.pc0 = pc;
	f.mtag = gc_ctx()->mtag;
	f.props = P_GIR;
	nb_begin(f);
	u32 cap = (flags & RF_EXACT) ? 1 : GISA_BLK_CAP;
	u32 maxi = p.max_insns ? p.max_insns : 1;
	u32 maxb = p.max_blocks ? p.max_blocks : 1;
	if (maxi > NIR_MAXG)
		maxi = NIR_MAXG;
	//guest block heads to form , fifo (region order)
	u32 work[NIR_MAXB];
	u32 qh = 0, qt = 0;
	work[qt++] = pc;
	while (qh < qt && f.nb < maxb && f.ng < maxi)
	{
		u32 bpc = work[qh++];
		if (rgn_blk_at(f, bpc) != NIR_NOBLK || in_blk(f, bpc))
			continue;
		//test mode : a 'b .' at a block head out of the entry stays out (the dispatcher stops there)
		if ((flags & RF_STOPB) && bpc != pc && g_fetch32(bpc) == I_B_SELF)
			continue;
		//an idle loop is a region of its own (its back edge goes to C , idle_exit)
		if ((flags & RF_IDLE) && bpc != pc && rgn_idle_len(bpc))
			continue;
		//a block that doesn't fit whole stays out : cut short it would end where the interpreter's doesn't
		if (f.nb && f.ng + blk_len(bpc, pc, cap, flags) > maxi)
			continue;
		u16 b = nir_blk(f, bpc);
		nb_at(f, b);
		irb& x = f.b[b];
		x.fl = BF_GHEAD;
		x.g0 = f.ng;
		u32 a = bpc;
		for (;;)
		{
			if (x.ng >= cap || f.ng >= maxi)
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
			u32 gop = gisa::decode(w);
			u16 gi = f.ng++;
			ginsn& g = f.g[gi];
			g.gpc = a;
			g.word = w;
			g.gop = (u16)gop;
			g.ofs = (u8)x.ng;
			g.gfl = 0;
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
				if ((flags & RF_IDLE) && x.tpc == bpc && !(x.fl & BF_CAP) && rgn_idle_len(bpc) == x.ng)
					x.fl |= BF_IDLE;
				break;
			}
		}
		if (maxb > 1)
		{
			if (x.tpc && qt < NIR_MAXB)
				work[qt++] = x.tpc;
			if (x.fpc && !(x.fl & BF_STOPB) && qt < NIR_MAXB)
				work[qt++] = x.fpc;
		}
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
			u32 to = t[s] ? rgn_blk_at(f, t[s]) : NIR_NOBLK;
			if (to != NIR_NOBLK && !p.loops && to <= b)
				to = NIR_NOBLK;
			if (to != NIR_NOBLK && !p.merges && npr[to])
				to = NIR_NOBLK;
			if (to != NIR_NOBLK)
				npr[to]++;
			x.succ[s] = (u16)to;
		}
	}
}
