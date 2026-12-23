//su_rec : nullGC_headless (src/nullGC.cpp) that also writes the triangles the sw backend draws to $NGC_SU_OUT (su_vec.h) .
//$NGC_SU_FRAMES s:n : after s xfb copies , n of them
#include "su_vec.h"
#include "gc/gx/backend.h"
#include "gc/gx/gx_regs.h"

static FILE* sr_f;
static u32 sr_skip, sr_n = ~0u, sr_c;
static void (*sr_draw)(const gx_snap*, const gx_tri*, u32);
static void (*sr_op)(const gx_snap*, u32);

static bool on()
{
	return sr_f && sr_c >= sr_skip && sr_c - sr_skip < sr_n;
}
static void put(const void* p, size_t n)
{
	if (fwrite(p, 1, n, sr_f) != n)
	{
		printf("su_rec : write error\n");
		exit(1);
	}
}
static void draw(const gx_snap* st, const gx_tri* t, u32 n)
{
	if (on())
	{
		gx_rs rs;
		memset((void*)&rs, 0, sizeof(rs));
		gx_rs_setup(&rs, st);
		u32 h = SUV_DRAW;
		put(&h, 4);
		put(&rs, sizeof(rs));
		put(&n, 4);
		for (u32 i = 0; i < n * 3; i++)
		{
			const gx_svtx* v = &t[i / 3].v[i % 3];
			put(v, 16);
			put(v->clr, rs.ncol * 16);
			put(v->tex, rs.ntex * 12);
		}
	}
	sr_draw(st, t, n);
}
static void op(const gx_snap* st, u32 reg)
{
	if (reg == BP_COPY)
	{
		u32 h[2] = { SUV_COPY, st->bp[BP_COPY] >> 14 & 1 };
		if (on())
			put(h, 8);
		sr_c += h[1];
		if (sr_f)
			fflush(sr_f);
	}
	sr_op(st, reg);
}

struct sr_hook
{
	sr_hook()
	{
		const char *p = getenv("NGC_SU_OUT"), *r = getenv("NGC_SU_FRAMES");
		if (!p || !(sr_f = fopen(p, "wb")))
			return;
		u32 m = SUV_MAGIC;
		put(&m, 4);
		if (r)
			sscanf(r, "%u:%u", &sr_skip, &sr_n);
		sr_draw = gx_be_sw.draw;
		sr_op = gx_be_sw.op;
		gx_be_sw.draw = draw;
		gx_be_sw.op = op;
	}
	~sr_hook()
	{
		if (sr_f)
			fclose(sr_f);
	}
};
static sr_hook sr_h;
