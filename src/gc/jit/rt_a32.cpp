//rt on A32 : the site emitters (rt.h , docs/dynarec/A32.md A.11) . owner : rt module . enc's stub : every site fails
//(b.bad , rt_end refuses the block) until rt lands
#include "rt.h"

void rt_a32_gblk(rt_bld& b, u32 gpc, u32 blen, u32 sm)
{
	b.bad = 1;
}

void rt_a32_exit(rt_bld& b, u32 kind, u32 gpc, u32 rem)
{
	b.bad = 1;
}

void rt_a32_exit_npc(rt_bld& b, u32 kind, u32 rem)
{
	b.bad = 1;
}

void rt_a32_exit_ind(rt_bld& b, u32 kind, u32 r, u32 rem)
{
	b.bad = 1;
}

void rt_a32_evcall(rt_bld& b, u32 op, u32 aux, u32 ty, u32 gi, u32 rem)
{
	b.bad = 1;
}

void rt_a32_interp(rt_bld& b, u32 gi, u32 rem)
{
	b.bad = 1;
}
