#include "sched.h"

//few events (cpu timers , vi , devices) , a flat array scanned for the minimum is plenty
struct sched_ev
{
	u64 when;
	sched_cb* cb;
	u32 param;
	u64 id;//0 = free
};

static sched_ev sched_evs[SCHED_MAX];
static u64 sched_gen;
static u32 sched_top;//slots ever used , the scans stop there
static u32 slice_len;

//id = gen<<8 | slot+1 , gen counts adds (56 bits , no wrap) , so a stale id never matches a reused slot
//and ids grow in add order (same cycle ties run fifo)
u64 sched_add(u64 when, sched_cb* cb, u32 param)
{
	for (u32 i = 0; i < SCHED_MAX; i++)
	{
		sched_ev* e = &sched_evs[i];
		if (e->id)
			continue;
		if (i >= sched_top)
			sched_top = i + 1;
		sched_gen++;
		e->id = (sched_gen << 8) | (i + 1);
		e->when = when;
		e->cb = cb;
		e->param = param;
		if (when < sched_next)
			sched_next = when;
		if (when < sched_free)
			sched_free = when;
		return e->id;
	}
	die("sched: out of event slots");
	return 0;
}

static sched_ev* sched_find(u64 id)
{
	u32 i = (u32)(id & 0xFF) - 1;
	if (id == 0 || i >= SCHED_MAX || sched_evs[i].id != id)
		return 0;
	return &sched_evs[i];
}

bool sched_cancel(u64 id)
{
	sched_ev* e = sched_find(id);
	if (!e)
		return false;
	e->id = 0;
	//sched_next may now be early , that only costs an empty sched_run_due
	return true;
}

bool sched_pending(u64 id)
{
	return sched_find(id) != 0;
}

u64 sched_first()
{
	u64 n = ~(u64)0;
	for (u32 i = 0; i < sched_top; i++)
	{
		if (sched_evs[i].id && sched_evs[i].when < n)
			n = sched_evs[i].when;
	}
	return n;
}

void sched_slices(u32 cycles)
{
	slice_len = cycles;
	sched_slice = sched_cyc + cycles;
	if (sched_slice < sched_next)
		sched_next = sched_slice;
}

void sched_run_due()
{
	if (sched_slice <= sched_cyc)
		sched_slice = slice_len ? sched_cyc + slice_len : ~(u64)0;
	for (;;)
	{
		sched_ev* f = 0;
		u64 now = sched_cyc, n = ~(u64)0;
		for (u32 i = 0; i < sched_top; i++)
		{
			sched_ev* e = &sched_evs[i];
			if (!e->id)
				continue;
			if (e->when > now)
			{
				if (e->when < n)
					n = e->when;
			}
			else if (!f || e->when < f->when || (e->when == f->when && e->id < f->id))
				f = e;
		}
		if (!f)
		{
			sched_free = n;
			sched_next = n < sched_slice ? n : sched_slice;
			return;
		}
		//free the slot first , the callback may re add itself
		sched_cb* cb = f->cb;
		u32 param = f->param;
		u32 late = (u32)(sched_cyc - f->when);
		f->id = 0;
		cb(param, late);
	}
}

void sched_reset()
{
	memset(sched_evs, 0, sizeof(sched_evs));
	sched_top = 0;
	sched_cyc = 0;
	sched_next = sched_slice = sched_free = ~(u64)0;
}
