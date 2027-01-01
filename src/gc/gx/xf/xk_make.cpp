//key -> code (xk.h) : the generator , then the back end . what a .ngcaot has comes from here too : no heap , the same bytes on every host
#include "xk.h"
#include "xk_poll.h"
#include "gc/jit/nir_vec.h"
#include "platform/plat.h"

//while it runs : 10 to 25 ms on an a9 . for a file some seconds , the model's cycles are 2 to 26 % less (docs/dynarec/VERTEX-KERNELS.md 5.2) . to : one or two
//values on the stack are what the common types gain by , the ones w/ many lights would like some more
const qs_par xk_par_run = { 8, 3000, 1, { 29 } };
const qs_par xk_par_file = { 200, 1000000, 1, { 28, 29, 255 } };

struct xk_mem
{
	nfn f;
	nir_arena* ar;
	xk_bw* bw;
	u8 best[XK_ROOM];
};
xk_mem* xk_mem_new()
{
	xk_mem* m = (xk_mem*)plat_page_alloc(sizeof(xk_mem));
	if (!m)
		return 0;
	//(there from now on : no page faults while somebody waits)
	memset((void*)m, 0, sizeof(xk_mem));
	m->ar = nir_arena_new();
	m->bw = (xk_bw*)plat_page_alloc(xk_bw_size);
	if (m->ar && m->bw)
	{
		memset(m->bw, 0, xk_bw_size);
		return m;
	}
	xk_mem_free(m);
	return 0;
}
void xk_mem_free(xk_mem* m)
{
	if (!m)
		return;
	if (m->ar)
		nir_arena_free(m->ar);
	if (m->bw)
		plat_page_free(m->bw, xk_bw_size);
	plat_page_free(m, sizeof(xk_mem));
}
bool xk_make_as(xk_ent* e, cbuf& c, const qs_par* p, xk_mem* m)
{
	char b[XK_NAME];
	if (const char* const w = xk_bad(&e->key))
		xk_die(0, "%s : %s", xk_name(&e->key, b), w);
	xk_poll();
	e->why = xk_cant(&e->key);
	xk_poll();
	if (e->why)
		return false;
	e->np = xk_consts(&e->key, e->pc, &e->kb);
	xk_poll();
	//(the code is the same at every place)
	const u32 at = c.len;
	u32 n = 0;
	for (u32 i = 0; i < 4 && (!i || p->to[i]); i++)
	{
		qs_par q = *p;
		q.to[0] = p->to[i];
		xk_bres r;
		c.len = at;
		xk_gen(m->f, m->ar, &e->key);
		bool ok = xk_back(m->f, &q, c, &r, m->bw);
		if (!ok && q.to[0] && !n && (i == 3 || !p->to[i + 1]))
		{
			//no room for that many on the stack : only what has to be there
			q.to[0] = 0;
			c.len = at;
			xk_gen(m->f, m->ar, &e->key);
			ok = xk_back(m->f, &q, c, &r, m->bw);
		}
		if (!ok)
			e->r = n ? e->r : r;
		if (!ok || (n && r.cyc >= e->r.cyc))
			continue;
		e->r = r;
		n = c.len - at;
		if (n > sizeof(m->best))
			return true;//(more than anyone has room for)
		xk_copy(m->best, c.p + at, n);
		if (!r.spills)
			break;//(fewer at once than any of them : the others are the same)
	}
	e->why = n ? 0 : e->r.why;
	if (!n)
		return false;
	c.len = at + n;
	xk_copy(c.p + at, m->best, n);
	return true;
}
