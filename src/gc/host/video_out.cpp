#include "video_out.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_act.h"
#include "gc/mem/gmem.h"
#include "platform/plat.h"
#include "gc/sched.h"
#include "gc/cpu_if.h"
#include "gc/jit/idle.h"
#include "gc/host/fpga_irq.h"
#include "gc/host/time_rec.h"
#include "gc/host/av_clock.h"
#include "gc/host/audio_out.h"
#include "gc/host/shot.h"
#include <stdio.h>

#define VO_BUF_SIZE (VO_MAX_W * 2 * VO_MAX_H)

//triple buffer : emu fills wr , publishes it as rdy , the frontend swaps rdy for rd
static vo_frame vo_buf[3];
static vo_frame* vo_wr;
static vo_frame* vo_rdy;
static vo_frame* vo_rd;
static bool vo_new;
static bool vo_enabled;
static plat_mutex* vo_lock;
static u32 vo_fields;
static bool vo_pace;
static u64 vo_pace_t;//us , when the next field is due
static u32* vo_rgb;

static u32 crc_tab[256];

u32 vo_crc32(u32 crc, const u8* p, u32 n)
{
	crc = ~crc;
	while (n--)
		crc = crc_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return ~crc;
}

static INLINE u8 clamp8(s32 v)
{
	return v < 0 ? 0 : v > 255 ? 255
	                           : (u8)v;
}

//16.16 fixed point : r = 1.164(y-16) + 1.596(v-128) , g = 1.164(y-16) - 0.392(u-128) - 0.813(v-128) ,
//b = 1.164(y-16) + 2.017(u-128) , each pixel pair shares u/v
void vo_yuyv_to_xrgb(u32* dst, const u8* src, u32 w, u32 h)
{
	for (u32 i = 0; i < w * h / 2; i++)
	{
		s32 u = src[1] - 128;
		s32 v = src[3] - 128;
		s32 cr = 104595 * v;
		s32 cg = -25690 * u - 53281 * v;
		s32 cb = 132186 * u;
		for (u32 k = 0; k < 2; k++)
		{
			s32 y = 76284 * (src[k * 2] - 16) + 32768;
			*dst++ = 0xFF000000 | (clamp8((y + cr) >> 16) << 16) | (clamp8((y + cg) >> 16) << 8) | clamp8((y + cb) >> 16);
		}
		src += 4;
	}
}

static void vo_snap(vo_frame* d, const vo_field* f)
{
	d->f = *f;
	u32 n = f->width * 2;
	u8* p = d->yuyv;
	for (u32 y = 0; y < f->height; y++, p += n)
	{
		u32 pa = f->xfb + y * f->stride;
		if (pa < RAM_SIZE && n <= RAM_SIZE - pa)
			g_copy_out(p, pa, n);
		else
			memset(p, 0, n);
	}
}

static void vo_dump(const vo_frame* d, const char* file)
{
	u32 w = d->f.width, h = d->f.height;
	plat_file* o = plat_file_open(file, PLAT_FILE_CREATE);
	if (!o)
	{
		printf("vi: can't write %s\n", file);
		return;
	}
	char hdr[32];
	int hl = snprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", w, h);
	u64 ofs = plat_file_write(o, 0, hdr, (u32)hl);
	u8 line[VO_MAX_W * 3];
	for (u32 y = 0; y < h; y++)
	{
		vo_yuyv_to_xrgb(vo_rgb, d->yuyv + y * w * 2, w, 1);
		for (u32 x = 0; x < w; x++)
		{
			line[x * 3 + 0] = (u8)(vo_rgb[x] >> 16);
			line[x * 3 + 1] = (u8)(vo_rgb[x] >> 8);
			line[x * 3 + 2] = (u8)vo_rgb[x];
		}
		ofs += plat_file_write(o, ofs, line, w * 3);
	}
	plat_file_close(o);
	printf("vi: field %u (%ux%u) -> %s\n", d->seq - 1, w, h, file);
}

static void vo_do_pace(u32 rate_mhz)
{
	if (rate_mhz == 0)
		rate_mhz = 59940;
	u64 period = 1000000000ull / rate_mhz;
	u64 now = plat_time_us();
	//far behind (paused , slow host , first field) : restart the clock instead of running fast
	if (vo_pace_t == 0 || now > vo_pace_t + 100000)
		vo_pace_t = now;
	else if (vo_pace_t > now)
		plat_sleep_us((u32)(vo_pace_t - now));
	vo_pace_t += period;
}

//the same by the board's sound clock (av_clock.h) : to the cycle , a guest second is the sound's . before the field is shown , so it
//gets to the screen when it is due however fast the host was . far behind : w/ the picture locked whole fields are given up
#define PACE_KEEP (GEKKO_CLOCK / 10)
static u64 vo_pace_o;
static bool vo_pace_set;
static void vo_do_pace_board(u64 at)
{
	u64 now = avc_cyc();
	s64 late = (s64)(now - at - vo_pace_o);
	if (!vo_pace_set || late < -(s64)GEKKO_CLOCK)
	{
		vo_pace_set = true;
		vo_pace_o = now - at;
	}
	else if (late > PACE_KEEP)
		vo_pace_o += avc_q ? (u64)late / avc_q * avc_q : (u64)late;
	else
		for (; late < 0; late = (s64)(avc_cyc() - at - vo_pace_o))
		{
			//(the sound's queue is looked at in between)
			const u64 us = (u64)-late / AVC_CYC + 1;
#if defined(__arm__)
			//(a sleep there ends late , the picture has 3 ms : it spins at the end)
			if (us <= AUDIO_LOOK_US)
				plat_thread_yield();
			else
				trec_sleep(us < 2 * AUDIO_LOOK_US ? (u32)us - AUDIO_LOOK_US : AUDIO_LOOK_US);
#else
			trec_sleep(us < 2 * AUDIO_LOOK_US ? (u32)us : AUDIO_LOOK_US);
#endif
			audio_wait();
		}
}

bool vo_due_off(u64* o)
{
	if (!avc_on)
		return false;
	if (trec_on)
		return trec_off(o);
	*o = vo_pace_o;
	return vo_pace && vo_pace_set;
}

void (*vo_post_hook)(const vo_field* f);

//--speed-log : guest speed (guest time against wall time) , vi fields , frames (a field w/ another xfb than the last) and
//copies to the xfb (pictures the game finished) a second , the guest time the idle skip jumped over
static void speed_field(const vo_field* f)
{
	static u64 t0, c0, i0;
	static u32 nf, nfr, last_xfb, x0;
	u64 now = plat_time_us();
	if (!t0)
	{
		t0 = now;
		c0 = sched_now();
		i0 = idle_st.cyc;
		x0 = __atomic_load_n(&gx_n_xfb, __ATOMIC_RELAXED);
		return;
	}
	nf++;
	if (f->width && f->xfb != last_xfb)
		nfr++;
	last_xfb = f->width ? f->xfb : 0;
	u64 dt = now - t0;
	if (dt < (u64)gc_cfg.speed_log * 1000000)
		return;
	u64 dc = sched_now() - c0, di = idle_st.cyc - i0;
	u64 khz = dc * 1000 / dt;
	const u32 x1 = __atomic_load_n(&gx_n_xfb, __ATOMIC_RELAXED), nx = x1 - x0;
	printf("speed : %u%% (%u.%u MHz guest) , %u.%u fields/s , %u.%u frames/s , %u.%u copies/s , idle skipped %u%%",
	       (u32)(dc * 100000 / ((u64)GEKKO_CLOCK / 1000 * dt)), (u32)(khz / 1000), (u32)(khz % 1000 / 100),
	       (u32)(nf * 1000000ull / dt), (u32)(nf * 10000000ull / dt % 10), (u32)(nfr * 1000000ull / dt),
	       (u32)(nfr * 10000000ull / dt % 10), (u32)(nx * 1000000ull / dt), (u32)(nx * 10000000ull / dt % 10), dc ? (u32)(di * 100 / dc) : 0u);
	trec_log(dt);
	//the cpu thread's waits for the gx thread (room in the fifo , sync) , the gx thread w/ nothing to do , at the hw
	static gx_act_cnt last;
	gx_act_cnt a = gx_act_since(&last);
	if (a.n)
	{
		f64 k = 100.0 / a.n;
		const char* no = gx_act_rt ? "" : " (no rt priority : the waits read high)";
		if (gx_is_inline())
			printf("threads : gx inline , at the core %.1f%%%s\n", a.core * k, no);
		else
			printf("threads : cpu waits for gx %.1f%% (room %.1f%% , sync %.1f%%) , gx idle %.1f%% , gx at the core %.1f%%%s\n",
			       (a.room + a.sync) * k, a.room * k, a.sync * k, a.idle * k, a.core * k, no);
	}
	if (gx_async())
	{
		static gx_fence_stat fl;
		static u32 il;
		gx_fence_stat s = gx_fst;
		fpga_irq_stat i;
		fpga_irq_get(FPGA_IRQ_GX, &i);
		//(a reset counts from 0 again)
		if (s.n < fl.n || i.n < il)
		{
			fl = {};
			il = 0;
		}
		printf("async : %u fences (%u w/ an interrupt) , %u interrupts , cpu waits at idle %u , %.1f ms (%.1f%%)%s\n", s.n - fl.n,
		       s.nirq - fl.nirq, i.n - il, s.waits - fl.waits, (s.us - fl.us) * 1e-3, (s.us - fl.us) * 100.0 / dt,
		       gx_irq_lost ? " , polled" : "");
		fl = s;
		il = i.n;
	}
	if (avc_log_hook)
		avc_log_hook();
	fflush(stdout);
	t0 = now;
	c0 = sched_now();
	i0 = idle_st.cyc;
	x0 = x1;
	nf = nfr = 0;
}

//the two fields in one frame buffer , line by line : base the frame's first line
static struct
{
	bool on;
	u32 miss;//fields in a row w/ the other address elsewhere
	u32 back;//> 0 : went off , fields to go
	u32 hold;//back's start the next time it goes off , 0 : VO_WEAVE_BACK
	u32 good;//fields on since then
	s32 dir[2];//from field n's xfb to the frame's first line
	u32 stride, width, height;
} wv;

//one line apart , either field on top . the other field's address may be a frame behind (software that writes only the
//next field's each time) : one miss in a row stays , w/ the frame of this field's address
static bool vo_weave(const vo_field* f, u32* base)
{
	u32 line = f->stride / 2;
	if (!f->interlaced || !f->width || !f->height || (f->stride & 63) || f->width * 2 > line || f->height * 2 > VO_MAX_H)
	{
		memset(&wv, 0, sizeof(wv));
		return false;
	}
	if (f->stride != wv.stride || f->width != wv.width || f->height != wv.height)
	{
		memset(&wv, 0, sizeof(wv));
		wv.stride = f->stride;
		wv.width = f->width;
		wv.height = f->height;
	}
	u32 n = f->field & 1;
	if (f->xfb2 && (f->xfb2 == f->xfb + line || f->xfb2 + line == f->xfb))
	{
		bool top = f->xfb2 > f->xfb;
		wv.dir[n] = top ? 0 : -(s32)line;
		wv.dir[n ^ 1] = top ? -(s32)line : 0;
		wv.miss = 0;
		if (wv.back)
			wv.back--;
		wv.on = !wv.back;
		//steady for long : what went before doesn't count
		if (wv.on && ++wv.good >= VO_WEAVE_BACK_MAX)
			wv.hold = 0;
	}
	else if (++wv.miss > 1)
	{
		if (wv.on)
		{
			//off again : twice as long as the last time
			wv.hold = !wv.hold ? VO_WEAVE_BACK : wv.hold < VO_WEAVE_BACK_MAX ? wv.hold * 2
			                                                                 : VO_WEAVE_BACK_MAX;
			wv.good = 0;
		}
		if (wv.on || wv.back)
			wv.back = wv.hold;
		wv.on = false;
	}
	*base = f->xfb + wv.dir[n];
	return wv.on;
}

void vo_scan_out(vo_scan* s, const vo_field* f, bool fields, bool weave, u32 max)
{
	memset(s, 0, sizeof(*s));
	if (!f->width || !f->height)
	{
		memset(&wv, 0, sizeof(wv));
		return;
	}
	s->xfb = f->xfb;
	s->stride = f->stride;
	s->width = f->width;
	s->height = f->height;
	if (fields)
	{
		if (f->interlaced)
			s->lit = f->low ? VO_LIT_LOW : VO_LIT_UP;
		return;
	}
	u32 base;
	if (!weave || !vo_weave(f, &base))
		return;
	s->frame = true;
	s->stride = f->stride / 2;
	s->height = f->height * 2;
	s->xfb = base;
	if (s->height > max)
	{
		s->xfb += (s->height - max) / 2 * s->stride;
		s->height = max;
	}
}

//the last picture's , w/o max
static vo_scan15 s15;

void vo_scan_15k(vo_scan15* s, const vo_field* f, u32 max)
{
	memset(s, 0, sizeof(*s));
	if (!f->width || !f->height)
	{
		memset(&s15, 0, sizeof(s15));
		return;
	}
	vo_scan15 n = { f->xfb, f->xfb, f->stride, f->width, f->height, f->dx };
	if (!f->interlaced && f->height > 288)
	{
		n.low += f->stride;
		n.stride *= 2;
		n.height /= 2;
	}
	else if (f->interlaced)
	{
		const u32 line = f->stride / 2;
		const bool one = f->xfb2 && (f->xfb2 == f->xfb + line || f->xfb2 + line == f->xfb);
		const bool first = !s15.height || s15.stride != n.stride || s15.width != n.width || s15.height != n.height;
		u32& o = f->low ? n.up : n.low;
		if (one || (first && f->xfb2))
			o = f->xfb2;
		else if (!first)
			o = f->low ? s15.up : s15.low;
	}
	s15 = *s = n;
	if (s->height > max)
	{
		const u32 sk = (s->height - max) / 2 * s->stride;
		s->up += sk;
		s->low += sk;
		s->height = max;
	}
}

void vo_post(const vo_field* in)
{
	vo_field f = *in;
	if (f.width > VO_MAX_W)
		f.width = VO_MAX_W;
	if (f.height > VO_MAX_H)
		f.height = VO_MAX_H;
	f.width &= ~1;
	if (vo_pace && !trec_on && avc_on)
		vo_do_pace_board(f.at);
	if (vo_post_hook)
		vo_post_hook(&f);
	if (gc_cfg.speed_log)
		speed_field(&f);
	u32 n = vo_fields++;

	bool dump = gc_cfg.dump_frame == (s64)n && gc_cfg.dump_file;
	if (vo_enabled || gc_cfg.frame_crc || dump)
	{
		vo_snap(vo_wr, &f);
		vo_wr->seq = n + 1;
		if (gc_cfg.frame_crc)
			printf("vi: field %u crc 0x%08X\n", n, vo_crc32(0, vo_wr->yuyv, f.width * 2 * f.height));
		if (dump)
			vo_dump(vo_wr, gc_cfg.dump_file);
		if (vo_enabled)
		{
			plat_mutex_lock(vo_lock);
			vo_frame* t = vo_rdy;
			vo_rdy = vo_wr;
			vo_wr = t;
			vo_new = true;
			plat_mutex_unlock(vo_lock);
		}
	}

	if (shot_due())
		shot_field(&f, n);

	if (gc_cfg.frames && n + 1 >= gc_cfg.frames)
	{
		printf("vi: %u fields , stopping\n", n + 1);
		gc_stop_emu();
	}

	//(prefer audio : the clock paces it already)
	if (vo_pace && !trec_on && !avc_on)
		vo_do_pace(f.rate_mhz);
}

u32 vo_field_count()
{
	return vo_fields;
}

void vo_enable(bool en)
{
	vo_enabled = en;
}

const vo_frame* vo_take()
{
	if (!vo_enabled)
		return 0;
	const vo_frame* rv = 0;
	plat_mutex_lock(vo_lock);
	if (vo_new)
	{
		vo_frame* t = vo_rd;
		vo_rd = vo_rdy;
		vo_rdy = t;
		vo_new = false;
		rv = vo_rd;
	}
	plat_mutex_unlock(vo_lock);
	return rv;
}

void vo_set_pacing(bool on)
{
	vo_pace = on;
	vo_pace_t = 0;
	vo_pace_set = false;
}

bool vo_paced()
{
	return vo_pace;
}

void vo_init()
{
	for (u32 i = 0; i < 256; i++)
	{
		u32 c = i;
		for (u32 k = 0; k < 8; k++)
			c = (c & 1) ? (c >> 1) ^ 0xEDB88320 : c >> 1;
		crc_tab[i] = c;
	}
	vo_lock = plat_mutex_create();
	for (u32 i = 0; i < 3; i++)
		vo_buf[i].yuyv = (u8*)calloc(VO_BUF_SIZE, 1);
	vo_rgb = (u32*)calloc(VO_MAX_W, 4);
	vo_wr = &vo_buf[0];
	vo_rdy = &vo_buf[1];
	vo_rd = &vo_buf[2];
	shot_init();
}

void vo_reset()
{
	vo_fields = 0;
	vo_pace_t = 0;
	vo_pace_set = false;
	vo_new = false;
	memset(&wv, 0, sizeof(wv));
	memset(&s15, 0, sizeof(s15));
}

void vo_term()
{
	shot_term();
	for (u32 i = 0; i < 3; i++)
	{
		free(vo_buf[i].yuyv);
		vo_buf[i].yuyv = 0;
	}
	free(vo_rgb);
	vo_rgb = 0;
	if (vo_lock)
		plat_mutex_destroy(vo_lock);
	vo_lock = 0;
}
