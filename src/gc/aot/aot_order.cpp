//the order a native function's blocks stand in , once more (a32_emit.cpp's layout() has put loops together , w/ the head first) : what
//a loop runs through from its head to a branch back there is turned round until it ends w/ a block that has a way out too , so the way
//around is that block's own branch . inner loops first , an outer one isn't cut in one of them . who comes in from before may need a
//branch for it then
#include "aot_opt.h"
#include "aot_alloc.h"
#include "gc/jit/pins.h"
#include <algorithm>
using std::min;

static u32 w[NIR_MAXB];
static aot_loops lp;

//what y right behind x saves : runs of a branch
static u32 link(const nfn& f, u32 x, u32 y)
{
	const irb& b = f.b[x];
	if (y == NIR_NOBLK || !b.seq_len)
		return 0;
	const irn& t = f.n[f.seq[blk_lim(f, x) - 1]];
	if (t.op == OP_h_br)
		return blk_id(t.a[0]) == y ? w[x] : 0;
	//(w/ neither behind it the second of the two takes one more)
	return t.op == OP_a32_bcc && (b.succ[0] == y || b.succ[1] == y) ? min(w[x], w[b.succ[1]]) : 0;
}
void aot_order(nfn& f, u16* ord, u16* pos)
{
	if (aot_cur.nopass & ANP_ORDER)
		return;
	pins_weights(f, w);
	aot_loops_of(f, lp);
	for (u32 r = f.nrpo; r-- > 0;)
	{
		const u32 h = f.rpo[r];
		if (lp.in[h] != h)
			continue;
		//from the head to one that goes back there , w/o a way out of the loop between
		const u32 i = pos[h];
		s64 best = 0;
		u32 at = i, to = i;
		for (u32 j = i; i && j < f.nb && lp.in[ord[j]] != NIR_NOBLK && aot_in_loop(lp, ord[j], h); j++)
		{
			const s64 back = link(f, ord[j], h);
			const u32 pre = ord[i - 1], post = j + 1 < f.nb ? ord[j + 1] : (u32)NIR_NOBLK;
			for (u32 k = i + 1; k <= j && back; k++)
			{
				const u32 x = ord[k - 1], y = ord[k], m = lp.in[x];
				//(both in one further in)
				if (m != h && aot_in_loop(lp, y, m))
					continue;
				const s64 g = (s64)link(f, pre, y) + back + link(f, x, post) - link(f, pre, h) - link(f, x, y) - link(f, ord[j], post);
				if (g > best)
				{
					best = g;
					at = k;
					to = j;
				}
			}
		}
		if (at == i)
			continue;
		std::rotate(ord + i, ord + at, ord + to + 1);
		for (u32 k = i; k <= to; k++)
			pos[ord[k]] = (u16)k;
	}
}
