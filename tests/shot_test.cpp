//screenshots (gc/host/shot.h) : which picture a field gives (shot_pick) , the board's conversion against its reference ,
//the pngs read back (a small inflate here) and compared w/ the xfb : both fields , one field , progressive , low
//progressive , a row outside ram , the write combining view ; names that are taken , directories that can't be made , a disk
//that is full (RLIMIT_FSIZE) , one request at a time , nothing w/o one ; the --input script's shot lines
//readdir : a 32 bit one w/o this gives nothing on ext4 under qemu (64 bit d_off)
#define _FILE_OFFSET_BITS 64
#include "unit.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/bootrom/boot.h"
#include "gc/gx/clipper/cb_stats.h"
#include "gc/mem/gmem.h"
#include "gc/host/pad_in.h"
#include "gc/host/shot.h"
#include "platform/plat.h"
#include "../fpga/sim/board/board_vi.h"
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <string>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//---- png : IHDR , IDATs , inflate (stored , fixed , dynamic) , the 5 filters , the crcs ; rgb 8 only
struct bits
{
	const std::vector<u8>& d;
	size_t p = 0;
	bool bad = false;
	u32 get(u32 n)
	{
		u32 v = 0;
		for (u32 i = 0; i < n; i++, p++)
		{
			if (p / 8 >= d.size())
			{
				bad = true;
				return 0;
			}
			v |= (u32)(d[p / 8] >> (p & 7) & 1) << i;
		}
		return v;
	}
};
struct huff
{
	u16 cnt[16], sym[288];
	void make(const u8* l, u32 n)
	{
		memset(cnt, 0, sizeof(cnt));
		for (u32 i = 0; i < n; i++)
			cnt[l[i]]++;
		cnt[0] = 0;
		u16 o[16] = { 0 };
		for (u32 i = 1; i < 16; i++)
			o[i] = o[i - 1] + cnt[i - 1];
		for (u32 i = 0; i < n; i++)
			if (l[i])
				sym[o[l[i]]++] = (u16)i;
	}
	u32 get(bits& b)
	{
		s32 code = 0, first = 0, idx = 0;
		for (u32 i = 1; i < 16; i++)
		{
			code |= (s32)b.get(1);
			if (code - cnt[i] < first)
				return sym[idx + code - first];
			idx += cnt[i];
			first = (first + cnt[i]) << 1;
			code <<= 1;
		}
		b.bad = true;
		return 256;
	}
};
static bool inflate(const std::vector<u8>& z, std::vector<u8>& o)
{
	static const u16 lb[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const u8 le[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const u16 db[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	bits b = { z };
	if ((b.get(8) * 256 + b.get(8)) % 31)
		return false;
	for (u32 last = 0; !last && !b.bad;)
	{
		last = b.get(1);
		//the writer's blocks are fixed ones
		if (b.get(2) != 1)
			return false;
		u8 l[288];
		for (u32 i = 0; i < 288; i++)
			l[i] = i < 144 ? 8 : i < 256   ? 9
			                     : i < 280 ? 7
			                               : 8;
		huff hl, hd;
		hl.make(l, 288);
		memset(l, 5, 30);
		hd.make(l, 30);
		for (;;)
		{
			u32 s = hl.get(b);
			if (b.bad)
				return false;
			if (s == 256)
				break;
			if (s < 256)
			{
				o.push_back((u8)s);
				continue;
			}
			s -= 257;
			if (s >= 29)
				return false;
			u32 n = lb[s] + b.get(le[s]), d = hd.get(b);
			if (d >= 30)
				return false;
			d = db[d] + b.get(d < 2 ? 0 : d / 2 - 1);
			if (d > o.size())
				return false;
			while (n--)
				o.push_back(o[o.size() - d]);
		}
	}
	u32 a1 = 1, a2 = 0;
	for (u8 v : o)
	{
		a1 = (a1 + v) % 65521;
		a2 = (a2 + a1) % 65521;
	}
	b.p = (b.p + 7) & ~(size_t)7;
	u32 ad = 0;
	for (u32 i = 0; i < 4; i++)
		ad = ad << 8 | b.get(8);
	return !b.bad && ad == (a2 << 16 | a1);
}
static u32 be32(const u8* p)
{
	return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
static bool png_read(const std::string& fn, u32* w, u32* h, std::vector<u8>& rgb)
{
	std::vector<u8> f, z, r;
	FILE* i = fopen(fn.c_str(), "rb");
	if (!i)
		return false;
	for (int c; (c = fgetc(i)) != EOF;)
		f.push_back((u8)c);
	fclose(i);
	if (f.size() < 8 || memcmp(&f[0], "\x89PNG\r\n\x1a\n", 8))
		return false;
	*w = *h = 0;
	bool end = false;
	for (size_t p = 8; p + 12 <= f.size() && !end;)
	{
		u32 n = be32(&f[p]);
		if (n > f.size() - p - 12 || vo_crc32(0, &f[p + 4], n + 4) != be32(&f[p + 8 + n]))
			return false;
		const u8* d = &f[p + 8];
		if (!memcmp(&f[p + 4], "IHDR", 4))
		{
			*w = be32(d);
			*h = be32(d + 4);
			if (d[8] != 8 || d[9] != 2 || d[12])
				return false;
		}
		else if (!memcmp(&f[p + 4], "IDAT", 4))
			z.insert(z.end(), d, d + n);
		end = !memcmp(&f[p + 4], "IEND", 4);
		p += 12 + n;
	}
	u32 nb = *w * 3;
	if (!end || !inflate(z, r) || r.size() != (size_t)(nb + 1) * *h)
		return false;
	rgb.assign((size_t)nb * *h, 0);
	for (u32 y = 0; y < *h; y++)
	{
		u32 t = r[(size_t)y * (nb + 1)];
		for (u32 x = 0; x < nb; x++)
		{
			size_t o = (size_t)y * nb + x;
			s32 a = x >= 3 ? rgb[o - 3] : 0, b = y ? rgb[o - nb] : 0, c = x >= 3 && y ? rgb[o - nb - 3] : 0;
			s32 pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
			s32 pr = t == 0 ? 0 : t == 1                     ? a
			                      : t == 2                   ? b
			                        : t == 3                 ? (a + b) / 2
			                          : pa <= pb && pa <= pc ? a
			                            : pb <= pc           ? b
			                                                 : c;
			rgb[o] = (u8)(r[(size_t)y * (nb + 1) + 1 + x] + pr);
		}
	}
	return true;
}

//----
#define XFB 0x00500000
static char dir[] = "/tmp/shot_test_XXXXXX";

static std::vector<std::string> files(const std::string& d)
{
	std::vector<std::string> v;
	DIR* p = opendir(d.c_str());
	while (dirent* e = p ? readdir(p) : 0)
		if (e->d_name[0] != '.')
			v.push_back(d + "/" + e->d_name);
	if (p)
		closedir(p);
	return v;
}
static void clean(const std::string& d)
{
	for (const std::string& s : files(d))
		remove(s.c_str());
}

static u8 px(u32 x, u32 y)
{
	return (u8)(16 + (x * 7 + y * 13 + (x * y >> 5)) % 220);
}
//w pixels , lines from pa on
static void fill(u32 pa, u32 stride, u32 w, u32 h)
{
	for (u32 y = 0; y < h; y++)
		for (u32 x = 0; x < w * 2; x++)
			g_w8(pa + y * stride + x, px(x, y));
}

static vo_field field(u32 xfb, u32 stride, u32 w, u32 h, u32 xfb2, bool i)
{
	vo_field f;
	memset(&f, 0, sizeof(f));
	f.xfb = xfb;
	f.stride = stride;
	f.width = w;
	f.height = h;
	f.xfb2 = xfb2;
	f.interlaced = i;
	f.rate_mhz = 59940;
	return f;
}

static void armed()
{
	for (u32 i = 0; i < 20000 && __atomic_load_n(&shot_st, __ATOMIC_ACQUIRE) != SHOT_ARMED; i++)
		plat_sleep_ms(1);
	CHECK(shot_st == SHOT_ARMED);
}

//one file more , lines of the xfb's at pa , rep times each
static void check_png(u32 pa, u32 stride, u32 w, u32 lines, u32 rep, bool brd)
{
	std::vector<std::string> v = files(gc_cfg.shot_dir);
	CHECK(v.size() == 1);
	if (v.size() != 1)
		return;
	CHECK(v[0].size() > 4 && v[0].compare(v[0].size() - 4, 4, ".png") == 0);
	u32 pw = 0, ph = 0;
	std::vector<u8> rgb;
	bool ok = png_read(v[0], &pw, &ph, rgb);
	CHECK(ok);
	CHECK(ok && pw == w && ph == lines * rep);
	if (ok && pw == w && ph == lines * rep)
	{
		u32 bad = 0;
		std::vector<u8> row(w * 2), want(w * 3);
		std::vector<u32> x32(w);
		for (u32 y = 0; y < ph; y++)
		{
			u32 a = pa + y / rep * stride;
			for (u32 x = 0; x < w * 2; x++)
				row[x] = a + w * 2 <= RAM_SIZE ? g_r8(a + x) : 0;
			vo_yuyv_to_xrgb(&x32[0], &row[0], w, 1);
			for (u32 x = 0; x < w; x++)
				for (u32 k = 0; k < 3; k++)
					want[x * 3 + k] = (u8)(x32[x] >> (16 - k * 8));
			if (brd)
				board_yuyv_line(&row[0], w, &want[0]);
			bad += memcmp(&want[0], &rgb[(size_t)y * w * 3], w * 3) != 0;
		}
		CHECK(bad == 0);
	}
	clean(gc_cfg.shot_dir);
}

static void t_pick()
{
	shot_pic p;
	vo_field f = field(XFB, 2560, 640, 240, XFB + 1280, true);
	CHECK(shot_pick(&p, &f, true, false) && p.xfb == XFB && p.stride == 1280 && p.lines == 480 && p.rep == 1 && p.width == 640);
	f = field(XFB + 1280, 2560, 640, 240, XFB, true);
	CHECK(shot_pick(&p, &f, true, false) && p.xfb == XFB && p.stride == 1280 && p.lines == 480 && p.rep == 1);
	//--deinterlace off
	CHECK(shot_pick(&p, &f, false, false) && p.xfb == XFB + 1280 && p.stride == 2560 && p.lines == 240 && p.rep == 2);
	//the other field elsewhere : the next field , then the lines twice
	f.xfb2 = 0x700000;
	CHECK(!shot_pick(&p, &f, true, false));
	CHECK(shot_pick(&p, &f, true, true) && p.xfb == XFB + 1280 && p.lines == 240 && p.rep == 2);
	f.xfb2 = 0;
	CHECK(shot_pick(&p, &f, true, false) && p.lines == 240 && p.rep == 2);
	//pal : 288 a field
	f = field(XFB, 2560, 640, 288, XFB + 1280, true);
	CHECK(shot_pick(&p, &f, true, false) && p.lines == 576 && p.rep == 1);
	//progressive
	f = field(XFB, 1280, 640, 480, 0, false);
	CHECK(shot_pick(&p, &f, true, false) && p.lines == 480 && p.rep == 1 && p.stride == 1280);
	f.height = 240;
	CHECK(shot_pick(&p, &f, true, false) && p.lines == 240 && p.rep == 2);
	//off
	f.width = f.height = 0;
	CHECK(shot_pick(&p, &f, true, false) && p.lines == 0);
}

static void t_conv()
{
	u32 bad = 0;
	for (u32 y = 0; y < 256; y++)
		for (u32 u = 0; u < 256; u += 5)
			for (u32 v = 0; v < 256; v += 3)
			{
				u8 s[4] = { (u8)y, (u8)u, (u8)(255 - y), (u8)v }, a[6], b[6];
				shot_board_rgb(a, s, 2);
				board_yuyv_line(s, 2, b);
				bad += memcmp(a, b, 6) != 0;
			}
	CHECK(bad == 0);
}

static void hook0(const vo_field*)
{
}

//a backend w/ rows elsewhere : one lock a picture , no row outside it
static bool hk_has;
static u32 hk_lock, hk_unlock, hk_rows, hk_out;
static bool hook_lock(bool on)
{
	if (on)
		hk_lock++;
	else
		hk_unlock++;
	return hk_has;
}
static bool hook_row(u8* d, u32 pa, u32 n)
{
	hk_rows++;
	hk_out += hk_lock != hk_unlock + 1;
	if (pa >= XFB + 1280 * 100)
		return false;
	memcpy(d, gptr(pa + 0x100000, n), n);
	return true;
}

static void t_hook()
{
	fill(XFB, 1280, 640, 480);
	memcpy(gptr(XFB + 0x100000, 1280 * 100), gptr(XFB, 1280 * 100), 1280 * 100);
	vo_field f = field(XFB, 1280, 640, 480, 0, false);
	shot_lock_hook = hook_lock;
	shot_row_hook = hook_row;
	for (u32 i = 0; i < 2; i++)
	{
		//the first 100 lines are only elsewhere ; then all of it is in gmem
		hk_has = !i;
		hk_lock = hk_unlock = hk_rows = hk_out = 0;
		if (!i)
			memset(gptr(XFB, 1280 * 100), 0x55, 1280 * 100);
		CHECK(shot_request());
		armed();
		vo_post(&f);
		shot_wait();
		fill(XFB, 1280, 640, 480);
		check_png(XFB, 1280, 640, 480, 1, false);
		CHECK(hk_lock == 1 && hk_unlock == (i ? 0u : 1u) && hk_rows == (i ? 0u : 480u) && !hk_out);
	}
	shot_lock_hook = 0;
	shot_row_hook = 0;
}

static void t_png()
{
	//nothing asked : nothing happens
	vo_field f = field(XFB, 2560, 640, 240, XFB + 1280, true);
	fill(XFB, 1280, 640, 480);
	CHECK(!shot_due());
	vo_post(&f);
	CHECK(files(dir).empty() && shot_st == 0);
	//both fields ; asked again before the picture and while it's written : dropped
	CHECK(shot_request());
	CHECK(!shot_request());
	armed();
	CHECK(shot_due() && !shot_request());
	vo_post(&f);
	vo_post(&f);
	shot_wait();
	check_png(XFB, 1280, 640, 480, 1, false);
	//the board's conversion
	void (*h)(const vo_field*) = vo_post_hook;
	vo_post_hook = hook0;
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	check_png(XFB, 1280, 640, 480, 1, true);
	vo_post_hook = h;
	//two frame buffers : the second field posted , its lines twice , no flat picture
	f = field(XFB, 2560, 640, 240, XFB + 0x80000, true);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	CHECK(shot_st == SHOT_ARMED);
	f = field(XFB + 1280, 2560, 640, 240, XFB + 0x80000, true);
	vo_post(&f);
	shot_wait();
	check_png(XFB + 1280, 2560, 640, 240, 2, false);
	//(a stride w/ no room for the other field's lines : at once)
	f = field(XFB, 1280, 640, 240, XFB + 0x80000, true);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	check_png(XFB, 1280, 640, 240, 2, false);
	//a width that isn't 16's , a start that isn't a line's (XOF)
	f = field(XFB + 6, 1280, 634, 480, 0, false);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	check_png(XFB + 6, 1280, 634, 480, 1, false);
	//the largest , past ram's end
	f = field(RAM_SIZE - 1440 * 300, 1440, 720, 576, 0, false);
	fill(f.xfb, 1440, 720, 300);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	check_png(f.xfb, 1440, 720, 576, 1, false);
	//off
	f = field(0, 0, 0, 0, 0, false);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	CHECK(files(dir).empty());
	//window mode : what the board scans out is the write combining view's
	std::vector<u8> uc(RAM_SIZE);
	fill(XFB, 1280, 640, 480);
	memcpy(&uc[0] + (gptr(XFB, 1280 * 480) - gmem_ram_lo()), gptr(XFB, 1280 * 480), 1280 * 480);
	gmem_views(&uc[0]);
	memset(gptr(XFB, 1280 * 480), 0x55, 1280 * 480);
	f = field(XFB, 1280, 640, 480, 0, false);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	gmem_views(0);
	fill(XFB, 1280, 640, 480);
	check_png(XFB, 1280, 640, 480, 1, false);
}

//the stats band above the picture : its pixels , its ground to the edges , black sides of a narrow picture , the picture whole ;
//none w/ the video off
static void t_band()
{
	static u8 b[CB_BAND_W * CB_BAND_H * 2];
	cb_stats_band("SPEED 100%", "MAX WAIT", "GX IDLE", b);
	void (*h)(const vo_field*) = vo_post_hook;
	vo_post_hook = hook0;
	shot_band = b;
	const u32 ws[4] = { 640, 720, 634, 64 };
	for (u32 k = 0; k < 4; k++)
	{
		u32 w = ws[k], rep = k == 1 ? 2 : 1, lines = 480 / rep, pw = w < 640 ? 640 : w, px0 = (pw - w) / 2, bx0 = (pw - 640) / 2;
		fill(XFB, 1440, w, lines);
		vo_field f = field(XFB, 1440, w, lines, 0, false);
		CHECK(shot_request());
		armed();
		vo_post(&f);
		shot_wait();
		std::vector<std::string> v = files(dir);
		CHECK(v.size() == 1);
		u32 iw = 0, ih = 0;
		std::vector<u8> rgb;
		bool ok = v.size() == 1 && png_read(v[0], &iw, &ih, rgb) && iw == pw && ih == 480 + CB_BAND_H;
		CHECK(ok);
		std::vector<u8> want(pw * 3), row(w * 2);
		u32 bad = 0, ink = 0;
		for (u32 y = 0; ok && y < ih; y++)
		{
			if (y < CB_BAND_H)
			{
				board_yuyv_line(b + y * CB_BAND_W * 2, CB_BAND_W, &want[bx0 * 3]);
				for (u32 x = 0; x < pw; x++)
				{
					if (x < bx0 || x >= bx0 + 640)
						memcpy(&want[x * 3], &want[bx0 * 3], 3);
					ink += want[x * 3] > 200;
				}
			}
			else
			{
				for (u32 x = 0; x < w * 2; x++)
					row[x] = g_r8(XFB + (y - CB_BAND_H) / rep * 1440 + x);
				memset(&want[0], 0, pw * 3);
				board_yuyv_line(&row[0], w, &want[px0 * 3]);
			}
			bad += memcmp(&want[0], &rgb[(size_t)y * pw * 3], pw * 3) != 0;
		}
		CHECK(bad == 0 && ink > 100);
		clean(dir);
	}
	vo_field f = field(0, 0, 0, 0, 0, false);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
	CHECK(files(dir).empty());
	shot_band = 0;
	vo_post_hook = h;
}

static void shoot()
{
	vo_field f = field(XFB, 1280, 64, 480, 0, false);
	CHECK(shot_request());
	armed();
	vo_post(&f);
	shot_wait();
}

static void t_names()
{
	//the names of the next seconds taken : -2 , theirs untouched
	time_t t = time(0);
	u32 n = 60;
	for (u32 i = 0; i < n; i++)
	{
		time_t k = t + i;
		tm lt;
		localtime_r(&k, &lt);
		char b[64];
		strftime(b, sizeof(b), "%Y-%m-%d_%H-%M-%S", &lt);
		FILE* o = fopen((std::string(dir) + "/" + b + "-my_game_1.png").c_str(), "wb");
		CHECK(o != 0);
		if (o)
		{
			fputs("mine", o);
			fclose(o);
		}
	}
	gc_cfg.dol_file = "/some/where.d/my game 1.dol";
	shoot();
	u32 two = 0, mine = 0;
	for (const std::string& s : files(dir))
	{
		struct stat st;
		CHECK(stat(s.c_str(), &st) == 0);
		if (s.find("-my_game_1-2.png") != std::string::npos)
			two++;
		else if (st.st_size == 4)
			mine++;
	}
	CHECK(two == 1 && mine == n);
	clean(dir);
	//the disc's id ; none
	gc_cfg.dol_file = 0;
	for (u32 i = 0; i < 6; i++)
		g_w8(OSG_DISC_ID + i, "GAFE/1"[i]);
	shoot();
	std::vector<std::string> v = files(dir);
	CHECK(v.size() == 1 && v[0].size() == strlen(dir) + 1 + 19 + 1 + 6 + 4 && v[0].find("-GAFE_1.png") != std::string::npos);
	clean(dir);
	for (u32 i = 0; i < 6; i++)
		g_w8(OSG_DISC_ID + i, 0);
	shoot();
	v = files(dir);
	CHECK(v.size() == 1 && v[0].find("-game.png") != std::string::npos);
	clean(dir);
}

static void t_bad()
{
	//made when it isn't there , w/ the ones above
	std::string d = std::string(dir) + "/a", e = d + "/b";
	gc_cfg.shot_dir = e.c_str();
	shoot();
	CHECK(files(e).size() == 1);
	clean(e);
	CHECK(rmdir(e.c_str()) == 0 && rmdir(d.c_str()) == 0);
	//a file in the way
	FILE* o = fopen(d.c_str(), "wb");
	CHECK(o != 0);
	if (o)
		fclose(o);
	shoot();
	CHECK(files(dir).size() == 1);
	clean(dir);
	//read only (root writes anyway)
	gc_cfg.shot_dir = dir;
	if (geteuid())
	{
		CHECK(chmod(dir, 0500) == 0);
		shoot();
		CHECK(chmod(dir, 0700) == 0);
		CHECK(files(dir).empty());
	}
	//full after 100 bytes : no half file , no .tmp
	struct rlimit r0, r1;
	CHECK(getrlimit(RLIMIT_FSIZE, &r0) == 0);
	r1 = r0;
	r1.rlim_cur = 100;
	void (*s0)(int) = signal(SIGXFSZ, SIG_IGN);
	fflush(stdout);
	CHECK(setrlimit(RLIMIT_FSIZE, &r1) == 0);
	bool lim = false;
	{
		//(qemu-user keeps the limit to itself in some versions)
		std::string p = std::string(dir) + "/lim";
		plat_file* t = plat_file_open(p.c_str(), PLAT_FILE_CREATE);
		u8 b[200] = { 0 };
		lim = t && plat_file_write(t, 0, b, 200) < 200;
		plat_file_close(t);
		remove(p.c_str());
	}
	if (lim)
	{
		//(stdout may be a file past the limit : what's printed meanwhile is lost)
		shoot();
	}
	CHECK(setrlimit(RLIMIT_FSIZE, &r0) == 0);
	signal(SIGXFSZ, s0);
	clearerr(stdout);
	if (lim)
		CHECK(files(dir).empty());
	else
		printf("shot : no RLIMIT_FSIZE here , the full disk isn't tested\n");
	//and it goes on
	shoot();
	CHECK(files(dir).size() == 1);
	clean(dir);
	//off
	gc_cfg.shot_dir = 0;
	CHECK(!shot_request() && shot_st == 0);
	gc_cfg.shot_dir = dir;
}

static void t_script()
{
	pad_script_load("inline:3 a/5 shot/5 b/9 shot");
	pad_in_reset();
	CHECK(pad_shots == 2 && shot_due());
	CHECK(!pad_script_shot(4) && pad_script_shot(5) && !pad_script_shot(6) && pad_script_shot(12) && !pad_script_shot(13));
	CHECK(pad_shots == 0 && !shot_due());
	CHECK(!pad_script_load("inline:3 shot p1") && !pad_script_load("inline:shot"));
	//the picture of that field , no waiting outside
	pad_in_reset();
	vo_reset();
	vo_field f = field(XFB, 1280, 640, 480, 0, false);
	for (u32 i = 0; i < 6; i++)
	{
		f.xfb = XFB + i * 1280;
		vo_post(&f);
	}
	shot_wait();
	fill(XFB, 1280, 640, 500);
	check_png(XFB + 5 * 1280, 1280, 640, 480, 1, false);
	pad_shots = 0;
}

static int shot_tests()
{
	fails = 0;
	gc_config c0 = gc_cfg;
	gc_reset(0x80003100);
	CHECK(mkdtemp(dir) != 0);
	gc_cfg.shot_dir = dir;
	gc_cfg.no_weave = false;
	t_pick();
	t_conv();
	t_png();
	t_hook();
	t_band();
	t_names();
	t_bad();
	fill(XFB, 1280, 640, 500);
	t_script();
	clean(dir);
	CHECK(rmdir(dir) == 0);
	//the script gone (the other tests' pads)
	pad_in_term();
	gc_cfg = c0;
	pad_in_init();
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(shot, shot_tests);
