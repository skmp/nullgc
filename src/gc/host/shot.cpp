//screenshots (shot.h) , after minicast's mister_support.cpp (the png writer is stb_image_write , NOTICE)
#include "shot.h"
#include "pad_in.h"
#include "gc/gc_config.h"
#include "gc/bootrom/boot.h"
#include "gc/gx/clipper/cb_stats.h"
#include "gc/mem/gmem.h"
#include "platform/plat.h"
#include <errno.h>
#include <stdio.h>
#include <time.h>
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "deps/stb/stb_image_write.h"

//shot_st : off , the thread gets ready , it waits for the picture , it has it
#define SHOT_OFF 0
#define SHOT_PREP 1
#define SHOT_TAKEN 3
u32 shot_st;
bool (*shot_lock_hook)(bool on);
bool (*shot_row_hook)(u8* d, u32 pa, u32 n);
const u8* shot_band;

static plat_mutex* sm;//the requests' , never the emulation thread's (but for the script's)
static plat_thread* sthr;
static bool quit;
//the picture : rows packed , each in the host's byte order (gptr's)
static u8* raw;
#define RAW_SZ (VO_MAX_W * 2 * VO_MAX_H)
//behind it the band's , guest order
#define BAND_SZ (CB_BAND_W * 2 * CB_BAND_H)
static bool band;
static shot_pic pic;
static bool board;
static u8 disc_id[6];
static u32 looks;

static INLINE u32 st_get()
{
	return __atomic_load_n(&shot_st, __ATOMIC_ACQUIRE);
}
static INLINE void st_set(u32 v)
{
	__atomic_store_n(&shot_st, v, __ATOMIC_RELEASE);
}

bool shot_pick(shot_pic* p, const vo_field* f, bool weave, bool last)
{
	memset(p, 0, sizeof(*p));
	if (!f->width || !f->height)
		return true;
	p->xfb = f->xfb;
	p->stride = f->stride;
	p->width = f->width;
	p->lines = f->height;
	p->rep = f->height * 2 <= VO_MAX_H ? 2 : 1;
	u32 line = f->stride / 2;
	if (!f->interlaced || !weave || f->height * 2 > VO_MAX_H || f->width * 2 > line || !f->xfb2)
		return true;
	if (f->xfb2 != f->xfb + line && f->xfb2 + line != f->xfb)
		return last;
	p->xfb = f->xfb < f->xfb2 ? f->xfb : f->xfb2;
	p->stride = line;
	p->lines *= 2;
	p->rep = 1;
	return true;
}

static INLINE u8 clamp8(s32 v)
{
	return v < 0 ? 0 : v > 255 ? 255
	                           : (u8)v;
}

void shot_board_rgb(u8* d, const u8* s, u32 w)
{
	for (u32 x = 0; x < w; x += 2, s += 4)
	{
		s32 u = s[1] - 128, v = s[3] - 128;
		for (u32 k = 0; k < 2; k++)
		{
			s32 y = 298 * (s[k * 2] - 16) + 128;
			*d++ = clamp8((y + 409 * v) / 256);
			*d++ = clamp8((y - 100 * u - 208 * v) / 256);
			*d++ = clamp8((y + 516 * u) / 256);
		}
	}
}

//the write combining view isn't cached : 64 bytes a load on the a9 , not a word
static void shot_copy(u8* d, const u8* s, u32 n)
{
#if defined(__arm__) && defined(__ARM_NEON)
	for (; n && ((unat)s & 31); n--)
		*d++ = *s++;
	for (; n >= 64; n -= 64)
		__asm__ __volatile__("vldmia %0!, {d0-d7}\n\tvst1.8 {d0-d3}, [%1]!\n\tvst1.8 {d4-d7}, [%1]!"
		                     : "+r"(s), "+r"(d) : : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "memory");
#endif
	memcpy(d, s, n);
}

void shot_field(const vo_field* f, u32 n)
{
	//(the script's picture is that field's : its thread waited for)
	if (pad_script_shot(n) && shot_request())
		while (st_get() == SHOT_PREP)
			plat_sleep_ms(1);
	if (st_get() != SHOT_ARMED)
		return;
	if (!shot_pick(&pic, f, !gc_cfg.no_weave, looks++ != 0))
		return;
	//what the guest flushed (the xfb a cpu drew) , as g_copy_out
	if (gmem_uc)
		gmem_cm_flush();
	u32 nb = pic.width * 2;
	u8* d = raw;
	bool hk = pic.lines && shot_lock_hook && shot_lock_hook(true);
	for (u32 y = 0; y < pic.lines; y++, d += nb)
	{
		u32 pa = pic.xfb + y * pic.stride;
		if (pa >= RAM_SIZE || nb > RAM_SIZE - pa)
			memset(d, 0, nb);
		else if (!hk || !shot_row_hook(d, pa, nb))
			shot_copy(d, gptr_uc(pa, nb), nb);
	}
	if (hk)
		shot_lock_hook(false);
	for (u32 i = 0; i < 6; i++)
		disc_id[i] = g_r8(OSG_DISC_ID + i);
	band = shot_band && pic.lines;
	if (band)
		memcpy(raw + RAW_SZ, shot_band, BAND_SZ);
	//(a scan out of its own : the clipper's)
	board = vo_post_hook != 0;
	st_set(SHOT_TAKEN);
}

//<date>_<time>-<id> , of now
static void shot_name(char* o, u32 sz)
{
	char id[64];
	u32 n = 0;
	const char* s = gc_cfg.dol_file;
	if (s)
	{
		const char* b = strrchr(s, '/');
		s = b ? b + 1 : s;
		const char* e = strrchr(s, '.');
		n = e && e != s ? (u32)(e - s) : (u32)strlen(s);
		n = n < sizeof(id) ? n : sizeof(id) - 1;
		memcpy(id, s, n);
	}
	else
		for (; n < 6 && disc_id[n]; n++)
			id[n] = (char)disc_id[n];
	//a name every file system takes
	for (u32 i = 0; i < n; i++)
	{
		char c = id[i];
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.'))
			id[i] = '_';
	}
	id[n] = 0;
	time_t t = time(0);
	tm lt;
	memset(&lt, 0, sizeof(lt));
	localtime_r(&t, &lt);
	snprintf(o, sz, "%04d-%02d-%02d_%02d-%02d-%02d-%s", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min,
	         lt.tm_sec, n ? id : "game");
}

static bool shot_put(const char* tmp, const u8* p, u32 n)
{
	plat_file* o = plat_file_open(tmp, PLAT_FILE_CREATE);
	if (!o)
		return false;
	errno = 0;
	bool ok = plat_file_write(o, 0, p, n) == n && plat_file_sync(o);
	int e = errno;
	plat_file_close(o);
	if (!ok)
		plat_file_delete(tmp);
	errno = e;
	return ok;
}

static void shot_save(const u8* png, u32 n, u32 w, u32 h)
{
	const char* dir = gc_cfg.shot_dir;
	char name[128], path[1200], tmp[1204];
	if (!plat_dir_make(dir))
	{
		printf("screenshot : can't make %s (%s)\n", dir, strerror(errno));
		return;
	}
	shot_name(name, sizeof(name));
	for (u32 k = 1;; k++)
	{
		if (k == 1)
			snprintf(path, sizeof(path), "%s/%s.png", dir, name);
		else
			snprintf(path, sizeof(path), "%s/%s-%u.png", dir, name, k);
		if (!plat_file_exists(path))
			break;
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	if (!shot_put(tmp, png, n))
		printf("screenshot : can't write %s (%s)\n", path, strerror(errno));
	else if (!plat_file_rename(tmp, path))
	{
		printf("screenshot : can't write %s (%s)\n", path, strerror(errno));
		plat_file_delete(tmp);
	}
	else
		printf("screenshot : %s (%ux%u)\n", path, w, h);
}

static void shot_rgb(u8* d, const u8* row, u32 w)
{
	if (board)
	{
		shot_board_rgb(d, row, w);
		return;
	}
	u32 x32[VO_MAX_W];
	vo_yuyv_to_xrgb(x32, row, w, 1);
	for (u32 x = 0; x < w; x++, d += 3)
	{
		d[0] = (u8)(x32[x] >> 16);
		d[1] = (u8)(x32[x] >> 8);
		d[2] = (u8)x32[x];
	}
}

static void shot_write()
{
	u32 w = pic.width, h = pic.lines * pic.rep, nb = w * 2;
	if (!h)
	{
		printf("screenshot : the video is off , no picture\n");
		return;
	}
	//the png : the band's lines , then the picture's , the narrower one in the middle
	u32 bh = band ? CB_BAND_H : 0, pw = band && w < CB_BAND_W ? CB_BAND_W : w, ph = h + bh, pb = pw * 3;
	u8* rgb = (u8*)calloc(ph, pb);
	u8 row[VO_MAX_W * 2];
	for (u32 y = 0; rgb && y < bh; y++)
	{
		u8* d = rgb + y * pb;
		u32 x0 = (pw - CB_BAND_W) / 2;
		shot_rgb(d + x0 * 3, raw + RAW_SZ + y * CB_BAND_W * 2, CB_BAND_W);
		//(its ground to the edges)
		for (u32 x = 0; x < pw; x++)
			if (x < x0 || x >= x0 + CB_BAND_W)
				memcpy(d + x * 3, d + x0 * 3, 3);
	}
	for (u32 y = 0; rgb && y < h; y++)
	{
		u8* d = rgb + (bh + y) * pb + (pw - w) / 2 * 3;
		if (y % pic.rep)
		{
			memcpy(d, d - pb, w * 3);
			continue;
		}
		const u8* s = raw + y / pic.rep * nb;
#if HOST_BIG_ENDIAN
		memcpy(row, s, nb);
#else
		for (u32 i = 0; i < nb; i++)
			row[i] = s[nb - 1 - i];
#endif
		shot_rgb(d, row, w);
	}
	int n = 0;
	u8* png = rgb ? stbi_write_png_to_mem(rgb, pb, pw, ph, 3, &n) : 0;
	free(rgb);
	if (png)
		shot_save(png, (u32)n, pw, ph);
	else
		printf("screenshot : no memory\n");
	free(png);
}

static u32 shot_thread(void*)
{
	plat_thread_background();
	raw = (u8*)malloc(RAW_SZ + BAND_SZ);
	if (raw)
	{
		//(the pages are there before the emulation thread writes them)
		memset(raw, 0, RAW_SZ + BAND_SZ);
		looks = 0;
		st_set(SHOT_ARMED);
		//(no lock and no wake up for the emulation thread to pay)
		while (st_get() == SHOT_ARMED && !__atomic_load_n(&quit, __ATOMIC_RELAXED))
			plat_sleep_ms(5);
		if (st_get() == SHOT_TAKEN)
			shot_write();
	}
	else
		printf("screenshot : no memory\n");
	fflush(stdout);
	free(raw);
	raw = 0;
	st_set(SHOT_OFF);
	return 0;
}

bool shot_request()
{
	if (!gc_cfg.shot_dir)
	{
		printf("screenshot : no --screenshot-dir , none taken\n");
		return false;
	}
	plat_mutex_lock(sm);
	bool ok = st_get() == SHOT_OFF;
	if (ok)
	{
		if (sthr)
			plat_thread_join(sthr);
		st_set(SHOT_PREP);
		sthr = plat_thread_create(shot_thread, 0);
		if (!sthr)
		{
			st_set(SHOT_OFF);
			printf("screenshot : no thread\n");
			ok = false;
		}
	}
	else
		printf("screenshot : the last one isn't written yet , none taken\n");
	plat_mutex_unlock(sm);
	return ok;
}

void shot_wait()
{
	while (st_get() != SHOT_OFF)
		plat_sleep_ms(1);
}

void shot_init()
{
	sm = plat_mutex_create();
	quit = false;
}

void shot_term()
{
	__atomic_store_n(&quit, true, __ATOMIC_RELAXED);
	if (sthr)
		plat_thread_join(sthr);
	sthr = 0;
	if (sm)
		plat_mutex_destroy(sm);
	sm = 0;
}
