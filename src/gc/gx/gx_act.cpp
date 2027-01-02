//the threads' activity , sampled (gx_act.h)
#include "gx_act.h"
#include "gc/gc_config.h"
#include "platform/plat.h"

gx_act_t gx_act;

static gx_act_cnt cnt;//the sampler's
static plat_thread* thr;
static u32 quit;
bool gx_act_rt;
u32 gx_n_xfb;

static INLINE u32 look(u32* p)
{
	return __atomic_load_n(p, __ATOMIC_RELAXED);
}
static INLINE void inc(u32* p, u32 v)
{
	__atomic_store_n(p, *p + v, __ATOMIC_RELAXED);
}

static u32 sampler(void* param)
{
	//w/o it the sampler gets a core when one of the two yields , that is while it waits : the waits read far too high
	__atomic_store_n(&gx_act_rt, plat_thread_urgent(), __ATOMIC_RELAXED);
	while (!look(&quit))
	{
		plat_sleep_us(GX_ACT_US);
		u32 c = look(&gx_act.cpu);
		inc(&cnt.room, c == ACTC_ROOM);
		inc(&cnt.sync, c == ACTC_SYNC);
		inc(&cnt.idle, look(&gx_act.idle) != 0);
		inc(&cnt.core, look(&gx_act.core) != 0);
		inc(&cnt.n, 1);
	}
	return 0;
}

void gx_act_start()
{
	if (thr || (!gc_cfg.speed_log && !gc_cfg.stats_band))
		return;
	quit = 0;
	thr = plat_thread_create(sampler, 0);
}

void gx_act_stop()
{
	if (!thr)
		return;
	__atomic_store_n(&quit, 1, __ATOMIC_RELAXED);
	plat_thread_join(thr);
	thr = 0;
}

gx_act_cnt gx_act_since(gx_act_cnt* last)
{
	gx_act_cnt c = { look(&cnt.n), look(&cnt.room), look(&cnt.sync), look(&cnt.idle), look(&cnt.core) };
	gx_act_cnt d = { c.n - last->n, c.room - last->room, c.sync - last->sync, c.idle - last->idle, c.core - last->core };
	*last = c;
	return d;
}
