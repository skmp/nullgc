//what the jit makes of a function , to compare with : its regions (tier 2 , kJitA32RgnProf) from every place it is entered at ,
//as they are once the run time hints are in , and what they cost (aot_cost.cpp) . and the hints for AIR_BEFORE
//not in it : tier 1 blocks (regions are 95 % of the time in translated code) , regions started at loop heads by the
//timer , compiling , what C functions take , caches , a pipe or mmio address only the run would show
#include "aot.h"
#include "gc/gc_context.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/passes.h"
#include "gc/jit/region.h"
#include "gc/jit/jit.h"
#include "gc/jit/jit_hint.h"
#include "gc/jit/a32.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include <algorithm>

//---- hints ---- a bit per word of ram : its access goes to the pipe , to mmio
static u32 hb[2][RAM_SIZE / 128];
//.. a region starts there (once for the program)
static u32 rg[RAM_SIZE / 128];
void aot_hints_init(const aot_prog& p)
{
	memset(hb, 0, sizeof(hb));
	memset(rg, 0, sizeof(rg));
	for (u32 i = 0; i < p.acc.n; i++)
	{
		const aot_acc& a = p.acc[i];
		const u32 w = (a.pc & 0x1FFFFFFF) / 4;
		if (a.cls == AMC_GPIPE || a.cls == AMC_MMIO)
			hb[a.cls == AMC_MMIO][w / 32] |= 1u << (w & 31);
	}
}
void aot_hints(nfn& f)
{
	hint_clear();
	for (u32 i = 0; i < f.ng; i++)
	{
		ginsn& g = f.g[i];
		const u32 w = (g.gpc & 0x1FFFFFFF) / 4;
		g.gfl |= GF_RAN;
		for (u32 k = 0; k < 2; k++)
			if (hb[k][w / 32] >> (w & 31) & 1)
			{
				hint_bump(g.gpc, HINT_SLOWMEM);
				if (!k)
					hint_bump(g.gpc, HINT_GP);
			}
	}
}
void aot_gst_hints(const aot_prog& p, nfn& f)
{
	aot_line_hints(p, f);
	for (u32 i = 0; i < f.ng && p.gst.n; i++)
		if (std::binary_search((const u32*)p.gst.p, (const u32*)p.gst.p + p.gst.n, f.g[i].gpc) && !aot_line(p, f.g[i].gpc))
		{
			hint_bump(f.g[i].gpc, HINT_SLOWMEM);
			hint_bump(f.g[i].gpc, HINT_GP);
		}
}

//---- regions ----
//the modes and constants the code runs with : r2 r13 , the gqrs (not known : 0)
struct jstate
{
	u32 r2, r13, q[8], mt;
};
static void st_in(const aot_prog& p, jstate& s)
{
	gc_context* c = gc_ctx();
	s.r2 = c->gpr[2];
	s.r13 = c->gpr[13];
	memcpy(s.q, c->spr_gqr, sizeof(s.q));
	if (p.sda_ok[0])
		c->gpr[2] = p.sda[0];
	if (p.sda_ok[1])
		c->gpr[13] = p.sda[1];
	for (u32 i = 0; i < 8; i++)
		c->spr_gqr[i] = p.gqr_ok >> i & 1 ? p.gqr[i] : p.cfg->gqr_set >> i & 1 ? p.cfg->gqr[i]
		                                                                       : 0;
	mtag_gqr_changed();
}
static void st_out(const jstate& s)
{
	gc_context* c = gc_ctx();
	c->gpr[2] = s.r2;
	c->gpr[13] = s.r13;
	memcpy(c->spr_gqr, s.q, sizeof(s.q));
	mtag_gqr_changed();
}
u32 aot_jit_out(FILE* o, const aot_prog& p, u32 i, nir_arena* ar)
{
	static nfn f;
	const aot_fn& fn = p.fn[i];
	avec<u32> wl;
	memset((void*)&wl, 0, sizeof(wl));
	//(other functions' entries are theirs . a leaf that was only taken in part goes on in one of its own , started here)
	const auto want = [&](u32 pc) {
		const u32 w = (pc & 0x1FFFFFFF) / 4, o = aot_fn_at(p, pc);
		const aot_sect* s = aot_sect_at(p, pc);
		if ((o != AOT_NONE && o != i) || !s || s->kind != AX_TEXT || (rg[w / 32] >> (w & 31) & 1))
			return;
		rg[w / 32] |= 1u << (w & 31);
		av_add(wl) = pc;
	};
	jstate s;
	st_in(p, s);
	const bool val = jit_debug.validate;
	jit_debug.validate = 0;
	want(fn.pc);
	u32 n = 0;
	for (u32 k = 0; k < wl.n; k++)
	{
		char e[256];
		f.ar = ar;
		rgn_form(f, wl[k], kJitA32RgnProf, RF_IDLE);
		f.hd = &kA32;
		aot_hints(f);
		aot_a32 a;
		bool ok = !f.oflow && pm_run(f, kJitA32RgnProf, e, sizeof(e));
		if (ok)
			aot_a32_stats(f, &a, true);
		if (!ok || !a.emitted)
		{
			fprintf(o, "rgn %08X failed\n", wl[k]);
			continue;
		}
		n++;
		fprintf(o, "rgn %08X\n", wl[k]);
		aot_rows_out(o, f, 0);
		//where it goes on : another region . after a call too , one that was taken in when the leaf isn't all there
		for (u32 q = 0; q < f.ng; q++)
			if (f.g[q].gop == gisa::GOP_bx && (f.g[q].word & 1))
				want(f.g[q].gpc + 4);
		for (u32 q = 0; q < f.nseq; q++)
		{
			const u32 id = f.seq[q], gi = f.gidx[id];
			const irn& x = f.n[id];
			const u32 at = gi < f.ng ? f.g[gi].gpc : 0;
			if (x.op == OP_h_exit)
				want(f.aux[id]);
			if (x.op == OP_h_exit_npc && at)
				want(at + 4);
			if (x.op != OP_h_exit && x.op != OP_h_exit_ind)
				continue;
			const u32 ek = (u32)imm_val(x.a[x.op == OP_h_exit_ind]);
			if ((ek == EK_CALL || ek == EK_INDCALL) && at)
				want(at + 4);
			for (u32 b = 0; b < fn.nb && ek == EK_IND; b++)
			{
				const aot_blk& y = p.blk[fn.b0 + b];
				for (u32 j = 0; y.jt != AOT_NONE && y.pc + 4 * (y.ng - 1) == at && j < p.jt[y.jt].nt; j++)
					want(p.blk[fn.b0 + p.tgt[p.jt[y.jt].t0 + j]].pc);
			}
		}
	}
	hint_clear();
	jit_debug.validate = val;
	st_out(s);
	av_free(wl);
	return n;
}
