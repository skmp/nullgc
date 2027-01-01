//the recorder (gx_rec.h) , all of it on the gx thread (or the cpu's w/ the gx side idle)
#include "gx_rec.h"
#if NGC_GX_REC
#include "gc/gc_config.h"
#include "gc/gx/gx_stream.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/gx/backend.h"
#include "gc/gx/clipper/clipper.h"
#include "gc/mem/gmem.h"
#include "gc/host/video_out.h"
#include "platform/plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/vfs.h>
#endif

const char *gxr_file, *gxr_go = "/tmp/gxrec.go";
u32 gxr_skip, gxr_count = 30, gxr_max_mb = 120;
bool gxr_on, gxr_xfb;
static u32 fl0;

//the ring's bytes so far , in one record : written downwards , as ram is
#define CB 65536
#define CB_CLOSE 8192//a record at least
#define C_RUNS 2048
#define C_PEND 64
static u8* cb;
static u32 c_at, c_n;//the first one's place , how many
static u32 c_run[C_RUNS], c_nr;
//the write pointer each time a command wasn't all there , since the last one that was done
static u32 c_pend[C_PEND], c_np;
static u32 r_base, r_size, r_rd;//the ring , the next command's place
static u32 x_rd;//the one's that runs
static bool x_draw;
static u8 *shd, *known;//what the file has of ram , a bit a line
static FILE* f;
static u64 f_n;
static bool f_bad;
static u32 lim_mb;//gxr_max_mb , or what there's room for
static u32 nf, nf_max, seen;//frames recorded , wanted ; xfb copies since the start
static u64 t0, n_ring, n_mem, n_runs, n_lost;
static gx_stats_t s0;
static char name[256];

static void put(const void* p, u32 n)
{
	f_bad = f_bad || fwrite(p, 1, n, f) != n;
	f_n += n;
}
static void rec(u32 kind, u32 n, u32 a = 0, u32 b = 0)
{
	const gxr_rec r = { kind, n, a, b };
	put(&r, sizeof(r));
}

static INLINE u32 wrap(u32 a)
{
	return a >= r_base + r_size ? a - r_size : a;
}

static void run_to(u32 w)
{
	if (c_nr && c_run[c_nr - 1] == w)
		return;
	c_run[c_nr++] = w;
}

//what is there goes out , the thread has done all of it
static void c_close()
{
	if (!c_n && !c_nr)
		return;
	run_to(r_rd);
	const u32 n0 = r_base + r_size - c_at, k = c_n < n0 ? c_n : n0;
	if (k)
	{
		rec(GXR_DATA, k, c_at, k);
		put(cb + CB - k, k);
	}
	if (c_n > k)
	{
		rec(GXR_DATA, c_n - k, r_base, c_n - k);
		put(cb + CB - c_n, c_n - k);
	}
	rec(GXR_RUN, c_nr * 4);
	put(c_run, c_nr * 4);
	n_ring += c_n;
	n_runs += c_nr;
	c_at = r_rd;
	c_n = c_nr = 0;
}

void gxr_ring(u32 base, u32 size, u32 rd)
{
	if (base == r_base && size == r_size && rd == r_rd)
		return;
	c_close();
	c_np = 0;
	r_base = base;
	r_size = size;
	r_rd = c_at = rd;
	rec(GXR_RING, 4, base, size);
	put(&rd, 4);
}

void gxr_pre(u32 rd, bool draw)
{
	x_rd = rd;
	x_draw = draw;
}

void gxr_exec(u32 n, u32 w, bool draw)
{
	if (!n)
	{
		if (c_np && c_pend[c_np - 1] == w)
			return;
		if (c_np == C_PEND)
		{
			//(only its tries are lost , not a cut)
			c_np--;
			n_lost++;
		}
		c_pend[c_np++] = w;
		return;
	}
	//(never more at once than a small ring has)
	const u32 cap = CB < r_size / 2 ? CB : r_size / 2;
	if (c_n + n > cap || c_nr + C_PEND + 4 > C_RUNS)
		c_close();
	for (u32 i = 0; i < c_np; i++)
		run_to(c_pend[i]);
	c_np = 0;
	u32 a = x_rd, l = n;
	if (n > cap)
	{
		//a long draw's : on its own
		while (l)
		{
			u32 k = r_base + r_size - a;
			k = k < l ? k : l;
			rec(GXR_DATA, k, a, k);
			put(gptr(a, k), k);
			l -= k;
			a = wrap(a + k);
		}
		n_ring += n;
	}
	else
		while (l)
		{
			u32 k = r_base + r_size - a;
			k = k < l ? k : l;
			memcpy(cb + CB - c_n - k, gptr(a, k), k);
			c_n += k;
			l -= k;
			a = wrap(a + k);
		}
	r_rd = wrap(x_rd + n);
	//a piece of a draw that isn't its last : it ends here again
	//(the first one comes w/ the draw's command , 3 bytes)
	if ((draw && (x_draw || n > 3)) || n > cap)
		run_to(r_rd);
	if (c_n >= CB_CLOSE || n > cap)
		c_close();
}

void gxr_idle()
{
	if (c_n || c_nr)
		run_to(r_rd);
}

void gxr_mem(u32 lo, u32 hi, bool once)
{
	hi = hi > RAM_SIZE ? RAM_SIZE : hi;
	if (lo >= hi)
		return;
	lo &= ~31u;
	hi = (hi + 31) & ~31u;
	u32 at = 0, n = 0;
	for (u32 a = lo; a <= hi; a += 32)
	{
		const u32 l = a >> 5;
		if (a < hi && (!(known[l >> 3] >> (l & 7) & 1) || (!once && memcmp(shd + RAM_SIZE - 32 - a, gptr(a, 32), 32))))
		{
			//(once from ram : the cpu may write there now)
			memcpy(shd + RAM_SIZE - 32 - a, gptr(a, 32), 32);
			known[l >> 3] |= (u8)(1 << (l & 7));
			at = n ? at : a;
			n += 32;
			continue;
		}
		if (!n)
			continue;
		//before the command that reads it
		c_close();
		rec(GXR_MEM, n, at, n);
		put(shd + RAM_SIZE - at - n, n);
		n_mem += n;
		n = 0;
	}
}

void gxr_arrays(const vtx_plan* p, const gx_stream* s, u32 n)
{
	u32 ofs = 0;
	for (u32 i = 0; i < p->nops; i++)
	{
		const vtx_op* o = &p->op[i];
		if (o->mode >= GX_VA_INDEX8)
		{
			const u32 b = gx_cpr.array_base[o->arr], sd = gx_cpr.array_stride[o->arr], nb = o->kind == VOP_CLR ? o->csz : (u32)o->cnt * o->csz;
			const u32 ib = o->mode == GX_VA_INDEX8 ? 1 : 2;
			u32 last = ~0u;
			for (u32 v = 0; v < n; v++)
				for (u32 k = 0; k < (o->nidx == 3 ? 3u : 1u); k++)
				{
					const u8* q = s->p - v * p->size - ofs - k * ib;
					u32 x = q[-1];
					if (ib == 2)
						x = x << 8 | q[-2];
					if (x == last)
						continue;
					last = x;
					const u32 pa = (b + x * sd) & GX_PA_MASK;
					gxr_mem(pa, pa + nb);
				}
		}
		ofs += vtx_op_size(o);
	}
}

void gxr_efb(u32 a)
{
	c_close();
	rec(GXR_EFB, 0, a);
}

void gxr_abort()
{
	c_close();
	c_np = 0;
	rec(GXR_ABORT, 0);
}

void gxr_sync()
{
	c_close();
	rec(GXR_SYNC, 0);
}

//mb the open file may get : what its file system has , on a ram disk what linux has left too
#define FREE_MB 24
static u32 room_mb()
{
	u64 r = 1u << 20;
#ifdef __linux__
	struct statfs s;
	struct stat t;
	if (fstatfs(fileno(f), &s) || fstat(fileno(f), &t) || !S_ISREG(t.st_mode))
		return (u32)r;
	r = (u64)s.f_bavail * (u64)s.f_bsize >> 20;
	unsigned long long k;
	char l[100];
	FILE* m = s.f_type == 0x01021994 ? fopen("/proc/meminfo", "r") : 0;
	while (m && fgets(l, sizeof(l), m))
		if (sscanf(l, "MemAvailable: %llu", &k) == 1 && k >> 10 < r)
			r = k >> 10;
	if (m)
		fclose(m);
#endif
	return r > FREE_MB ? (u32)(r - FREE_MB) : 0;
}

//a file that is no good doesn't stay (a ram disk's is ram) . only a file : not /dev/full
static void drop()
{
	struct stat s;
	if (!stat(name, &s) && (s.st_mode & S_IFMT) == S_IFREG)
		remove(name);
}

static void finish()
{
	c_close();
	rec(GXR_END, 0);
	const gxr_head h = { GXR_MAGIC, GXR_VERSION, sizeof(gxr_state), nf };
	rewind(f);
	const u64 n = f_n;
	put(&h, sizeof(h));
	f_bad = fclose(f) || f_bad;
	f = 0;
	gxr_on = false;
	free(shd);
	free(known);
	free(cb);
	shd = known = cb = 0;
	printf("gx rec: %u frames in %s , %.1f MB (ring %.1f , ram %.1f) , %llu runs , tape at %llu%s\n", nf, name, n / 1048576.0, n_ring / 1048576.0,
	       n_mem / 1048576.0, (unsigned long long)n_runs, (unsigned long long)gx_clipper_tape(), f_bad ? " : WRITING FAILED , the file is deleted" : "");
	if (f_bad)
		drop();
	if (n_lost)
		printf("gx rec: %llu looks at a command that wasn't there yet left out\n", (unsigned long long)n_lost);
	fflush(stdout);
}

static void start(u32 rd, u32 base, u32 size, u32 n)
{
	if (gx_be != &gx_be_clipper || HOST_BIG_ENDIAN)
	{
		printf("gx rec: only w/ --gx-backend clipper , on a little endian host\n");
		return;
	}
	f = fopen(name, "wb");
	lim_mb = f ? room_mb() : 0;
	if (f && lim_mb < 8)
	{
		printf("gx rec: no room for %s\n", name);
		fclose(f);
		f = 0;
		drop();
		return;
	}
	lim_mb = gxr_max_mb < lim_mb ? gxr_max_mb : lim_mb;
	shd = (u8*)calloc(RAM_SIZE, 1);
	known = (u8*)calloc(RAM_SIZE / 256, 1);
	cb = (u8*)malloc(CB);
	if (!f || !shd || !known || !cb)
	{
		printf("gx rec: can't write %s\n", name);
		if (f)
			fclose(f);
		f = 0;
		free(shd);
		free(known);
		free(cb);
		shd = known = cb = 0;
		return;
	}
	f_n = n_ring = n_mem = n_runs = n_lost = 0;
	f_bad = false;
	nf = 0;
	nf_max = n;
	c_n = c_nr = c_np = 0;
	r_size = 0;
	const gxr_head h = {};
	put(&h, sizeof(h));
	static gxr_state s;
	memset((void*)&s, 0, sizeof(s));
	gx_cp_save(&s);
	xf_save(s.sv);
	s.xf_fast = gc_cfg.xf_fast;
	gx_clipper_save(&s.c);
	rec(GXR_STATE, sizeof(s));
	put(&s, sizeof(s));
	gxr_ring(base, size, rd);
	gxr_on = true;
	s0 = gx_stats;
	t0 = plat_time_us();
	fl0 = vo_field_count();
	printf("gx rec: %u frames to %s (%u MB at most) , tape at %llu\n", n, name, lim_mb, (unsigned long long)gx_clipper_tape());
	fflush(stdout);
}

//the go file : what's in it , false : none (or it's still empty)
static bool go(u32* n)
{
	FILE* g = gxr_go ? fopen(gxr_go, "r") : 0;
	if (!g)
		return false;
	char l[300], fn[256] = "/tmp/gxrec.gxr";
	u32 k = 0;
	const bool ok = fgets(l, sizeof(l), g) && strchr(l, '\n') && sscanf(l, "%u %255s", &k, fn) >= 1;
	fclose(g);
	if (!ok)
		return false;
	remove(gxr_go);
	snprintf(name, sizeof(name), "%s", fn);
	*n = k ? k : 30;
	return true;
}

void gxr_frame(u32 rd, u32 base, u32 size)
{
	gxr_xfb = false;
	seen++;
	if (gxr_on)
	{
		c_close();
		gxr_frame_info i;
		i.us = (u32)(plat_time_us() - t0);
		i.fields = vo_field_count() - fl0;
		const u32 *a = (const u32*)&gx_stats, *b = (const u32*)&s0;
		for (u32 k = 0; k < sizeof(i.s) / 4; k++)
			((u32*)&i.s)[k] = a[k] - b[k];
		s0 = gx_stats;
		rec(GXR_FRAME, sizeof(i));
		put(&i, sizeof(i));
		nf++;
		//(as big as the ones so far , another one)
		if (nf >= nf_max || f_bad || f_n + f_n / nf > (u64)lim_mb << 20)
			finish();
		return;
	}
	u32 n;
	if (gxr_file && seen == gxr_skip + 1)
	{
		snprintf(name, sizeof(name), "%s", gxr_file);
		start(rd, base, size, gxr_count);
	}
	else if (go(&n))
		start(rd, base, size, n);
}

void gxr_close()
{
	if (gxr_on)
		finish();
}
#endif
