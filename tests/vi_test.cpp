//vi : timing math from the regs , vct/hct from the scheduler clock , display interrupts , field
//descriptors to video_out , bt.601 yuyv conversion , crc32
#include "unit.h"
#include "gc/gc.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/vi/vi.h"
#include "gc/host/video_out.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/cpu_if.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define VI(o) (0xCC002000 + (o))
#define NTSC_HL 15444//429 samples * 36
#define NTSC_LINE (2 * NTSC_HL)

//runs the events up to cycle c (the cpu would be executing in between)
static void run_to(u64 c)
{
	while (sched_next <= c)
	{
		if (sched_next > sched_cyc)
			sched_cyc = sched_next;
		sched_run_due();
	}
	sched_cyc = c;
}

static void regs(u16* r, u16 vtr, u32 htr0, u32 vto, u32 vte, u16 clk, u16 dcr)
{
	memset(r, 0, 0x80);
	r[VI_VTR >> 1] = vtr;
	r[VI_HTR0 >> 1] = (u16)(htr0 >> 16);
	r[(VI_HTR0 >> 1) + 1] = (u16)htr0;
	r[VI_VTO >> 1] = (u16)(vto >> 16);
	r[(VI_VTO >> 1) + 1] = (u16)vto;
	r[VI_VTE >> 1] = (u16)(vte >> 16);
	r[(VI_VTE >> 1) + 1] = (u16)vte;
	r[VI_CLK >> 1] = clk;
	r[VI_DCR >> 1] = dcr;
}

//vi_raster : the field's time to the cycle , and its numbers
static bool raster(const vi_timing& t, u32 ht, u32 vt)
{
	u32 h, v;
	vi_raster(&t, &h, &v);
	return h == ht && v == vt && (u64)h * v * VI_CYC_27 * (t.hl_even ? 2 : 1) == t.frame_cyc;
}

static void t_math()
{
	u16 r[0x40];
	vi_timing t;
	//ntsc 480i : 525 half lines a field , 59.94 fields/s
	regs(r, 0x0F06, 0x476901AD, 0x00030018, 0x00020019, 0, 1);
	CHECK(vi_calc_timing(r, &t));
	CHECK(t.hlw == 429 && t.spc == 36 && t.hl_cyc == NTSC_HL);
	CHECK(t.hl_odd == 525 && t.hl_even == 525);
	CHECK(t.frame_cyc == 1050ull * NTSC_HL);
	CHECK(GEKKO_CLOCK * 1000ull / (t.hl_odd * t.hl_cyc) == 59940);
	CHECK(raster(t, 858, 525));
	//pal 576i : 625 half lines of 432 samples , exactly 50 fields/s
	regs(r, 0x11F5, 0x4B6A01B0, 0x00010023, 0x00000024, 0, 0x101);
	CHECK(vi_calc_timing(r, &t));
	CHECK(t.hl_odd == 625 && t.hl_even == 625);
	CHECK(t.hl_odd * (u64)t.hl_cyc * 50 == GEKKO_CLOCK);
	CHECK(raster(t, 864, 625));
	//288p : 624 half lines
	regs(r, 0x1205, 0x4B6A01B0, 0x00000021, 0x00000021, 0, 0x105);
	CHECK(vi_calc_timing(r, &t));
	CHECK(t.hl_odd == 624 && raster(t, 864, 624));
	//a field a half line longer than the other : no whole number of lines
	regs(r, 0x0F06, 0x476901AD, 0x00040018, 0x00020019, 0, 1);
	u32 h, v;
	CHECK(vi_calc_timing(r, &t));
	vi_raster(&t, &h, &v);
	CHECK(h == 858 && v == 0);
	//two : their mean
	regs(r, 0x0F06, 0x476901AD, 0x00050018, 0x00020019, 0, 1);
	CHECK(vi_calc_timing(r, &t));
	CHECK(raster(t, 858, 526));
	//240p : progressive , one 526 half line field per frame
	regs(r, 0x0F06, 0x476901AD, 0x00040018, 0x00040018, 0, 5);
	CHECK(vi_calc_timing(r, &t));
	CHECK(t.hl_odd == 526 && t.hl_even == 0 && t.frame_cyc == 526ull * NTSC_HL);
	CHECK(raster(t, 858, 526));
	//480p : 54 mhz , 1050 half lines at twice the sample rate
	regs(r, 0x1E0C, 0x476901AD, 0x00060030, 0x00060030, 1, 5);
	CHECK(vi_calc_timing(r, &t));
	CHECK(t.spc == 18 && t.hl_odd == 1050 && t.frame_cyc == 1050ull * 429 * 18);
	CHECK(raster(t, 858, 525));
	//off , in reset , no half line width
	regs(r, 0x0F06, 0x476901AD, 0x00030018, 0x00020019, 0, 0);
	CHECK(!vi_calc_timing(r, &t));
	regs(r, 0x0F06, 0x476901AD, 0x00030018, 0x00020019, 0, 3);
	CHECK(!vi_calc_timing(r, &t));
	regs(r, 0x0F06, 0x47690000, 0x00030018, 0x00020019, 0, 1);
	CHECK(!vi_calc_timing(r, &t));
}

static void ntsc480i()
{
	WriteMem16(VI(VI_DCR), VI_DCR_RST);
	WriteMem16(VI(VI_VTR), 0x0F06);
	WriteMem32(VI(VI_HTR0), 0x476901AD);
	WriteMem32(VI(VI_VTO), 0x00030018);
	WriteMem32(VI(VI_VTE), 0x00020019);
	WriteMem16(VI(VI_DCR), VI_DCR_ENB);
}

static u32 hook_n;
static u32 hook_f[8];
static void hook(u32 f)
{
	if (hook_n < 8)
		hook_f[hook_n] = f;
	hook_n++;
}

static void t_beam()
{
	gc_reset(0x80003100);
	run_to(1000);
	ntsc480i();
	u64 t0 = sched_now();
	CHECK(ReadMem16(VI(VI_VCT)) == 1 && ReadMem16(VI(VI_HCT)) == 1);
	CHECK(ReadMem32(VI(VI_VCT)) == 0x00010001);
	run_to(t0 + 99 * NTSC_LINE + 5 * 36);
	CHECK(ReadMem16(VI(VI_VCT)) == 100 && ReadMem16(VI(VI_HCT)) == 6);
	//second field starts mid line 263
	run_to(t0 + 525 * NTSC_HL);
	CHECK(ReadMem16(VI(VI_VCT)) == 263 && ReadMem16(VI(VI_HCT)) == 430);
	run_to(t0 + 1050 * NTSC_HL - 1);
	CHECK(ReadMem16(VI(VI_VCT)) == 525 && ReadMem16(VI(VI_HCT)) == 858);
	run_to(t0 + 1050 * NTSC_HL);
	CHECK(ReadMem16(VI(VI_VCT)) == 1 && ReadMem16(VI(VI_HCT)) == 1);
	//read only
	WriteMem16(VI(VI_VCT), 77);
	CHECK(ReadMem16(VI(VI_VCT)) == 1);
	//rewriting the same timing keeps the beam where it is
	run_to(t0 + 1050 * NTSC_HL + 40 * NTSC_LINE + 100);
	u32 b = ReadMem32(VI(VI_VCT));
	WriteMem32(VI(VI_VTO), 0x00030018);
	WriteMem16(VI(VI_VTR), 0x0F06);
	CHECK(ReadMem32(VI(VI_VCT)) == b);
	//reset : frozen , out of reset : top of the odd field
	WriteMem16(VI(VI_DCR), VI_DCR_RST | VI_DCR_ENB);
	run_to(sched_now() + 12345);
	CHECK(ReadMem32(VI(VI_VCT)) == b);
	CHECK(vi_line_cycles() == 0);
	WriteMem16(VI(VI_DCR), VI_DCR_ENB);
	CHECK(ReadMem32(VI(VI_VCT)) == 0x00010001);
	CHECK(vi_line_cycles() == NTSC_LINE && vi_field_lines() == 263);
}

static void t_di()
{
	gc_reset(0x80003100);
	ntsc480i();
	u64 t0 = sched_now();
	//DI0 at line 100 sample 1 , DI1 at 300/430 , not enabled : DI2
	WriteMem32(VI(VI_DI0), 0x10000000 | (100 << 16) | 1);
	WriteMem32(VI(VI_DI1), 0x10000000 | (300 << 16) | 430);
	WriteMem32(VI(VI_DI2), (50 << 16) | 1);
	u64 at0 = t0 + 99 * NTSC_LINE;
	run_to(at0 - 1);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	run_to(at0);
	CHECK(ReadMem32(VI(VI_DI0)) == (0x90000000 | (100 << 16) | 1));
	CHECK(ReadMem32(0xCC003000) & PI_INT_VI);
	CHECK(ReadMem32(VI(VI_DI2)) == ((50 << 16) | 1));
	//writing 1 to the status keeps it , 0 acks
	WriteMem16(VI(VI_DI0), 0x9064);
	CHECK(ReadMem16(VI(VI_DI0)) == 0x9064);
	WriteMem16(VI(VI_DI0), 0x1064);
	CHECK(ReadMem16(VI(VI_DI0)) == 0x1064);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	//DI1 , in the second field
	u64 at1 = t0 + (299 * 858 + 429) * 36ull;
	run_to(at1 - 1);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	run_to(at1);
	CHECK(ReadMem32(VI(VI_DI1)) & 0x80000000);
	CHECK(ReadMem32(0xCC003000) & PI_INT_VI);
	//disabling drops the line , the status stays
	WriteMem16(VI(VI_DI1), 0x8000 | 300);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	WriteMem32(VI(VI_DI1), 0);
	//DI0 again one frame later
	run_to(at0 + 1050 * NTSC_HL - 1);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	run_to(at0 + 1050 * NTSC_HL);
	CHECK(ReadMem32(0xCC003000) & PI_INT_VI);
	WriteMem32(VI(VI_DI0), 0);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	//past the end of the frame : never
	WriteMem32(VI(VI_DI3), 0x10000000 | (600 << 16) | 1);
	run_to(sched_now() + 1050 * NTSC_HL * 2);
	CHECK(!(ReadMem32(0xCC003000) & PI_INT_VI));
	WriteMem32(VI(VI_DI3), 0);
}

static void t_fields()
{
	gc_reset(0x80003100);
	vo_enable(true);
	vi_set_field_hook(hook);
	ntsc480i();
	u64 t0 = sched_now();
	WriteMem32(VI(VI_TFBL), 0x10000000 | (0x00300000 >> 5) | (6 << 24));
	//(poff and xof in TFBL alone : both fields')
	WriteMem32(VI(VI_BFBL), (0x00300000 + 1280) >> 5);
	WriteMem16(VI(VI_HSW), (40 << 8) | 80);
	hook_n = 0;
	u32 n0 = vo_field_count();
	run_to(t0 + 2 * 1050 * NTSC_HL - 1);
	//the one starting at enable , then every 525 half lines
	CHECK(hook_n == 4 && vo_field_count() - n0 == 4);
	CHECK(hook_f[0] == 0 && hook_f[1] == 1 && hook_f[2] == 0 && hook_f[3] == 1);
	const vo_frame* f = vo_take();
	CHECK(f != 0);
	if (f)
	{
		CHECK(f->f.field == 1 && f->f.interlaced == 1);
		CHECK(f->f.xfb == 0x00300000 + 1280 + 12 && f->f.stride == 2560);
		CHECK(f->f.width == 634 && f->f.height == 240 && f->f.rate_mhz == 59940);
		CHECK(f->f.xfb2 == 0x00300000 + 12 && f->f.low == 1);
	}
	run_to(t0 + 2 * 1050 * NTSC_HL);
	f = vo_take();
	CHECK(f && f->f.field == 0 && f->f.xfb == 0x00300000 + 12 && f->f.width == 634);
	CHECK(f && f->f.xfb2 == 0x00300000 + 1280 + 12 && f->f.low == 0);
	//VTO / VTE the other way round (an odd y) : the top field is the lower one
	WriteMem32(VI(VI_VTO), 0x00020019);
	WriteMem32(VI(VI_VTE), 0x00030018);
	run_to(sched_now() + 1050 * NTSC_HL);
	f = vo_take();
	CHECK(f && f->f.interlaced && f->f.low == (f->f.field ^ 1));
	//progressive : every field is field 0 from TFBL
	WriteMem32(VI(VI_VTE), 0x00030018);
	WriteMem16(VI(VI_DCR), VI_DCR_ENB | VI_DCR_NIN);
	hook_n = 0;
	run_to(sched_now() + 525 * NTSC_HL * 3);
	CHECK(hook_n == 3 && hook_f[1] == 0 && hook_f[2] == 0);
	f = vo_take();
	CHECK(f && f->f.interlaced == 0 && f->f.field == 0 && f->f.xfb == 0x00300000 + 12 && !f->f.xfb2 && !f->f.low);
	//off : blank fields keep coming at the ntsc rate
	WriteMem16(VI(VI_DCR), 0);
	hook_n = 0;
	run_to(sched_now() + VI_IDLE_FIELD_CYC * 2);
	CHECK(hook_n == 2);
	f = vo_take();
	CHECK(f && f->f.width == 0 && f->f.height == 0);
	vi_set_field_hook(0);
	vo_enable(false);
}

//the xfb of each field , two buffers flipped every frame , the ways software writes TFBL / BFBL
static void t_xfb()
{
	static const struct
	{
		u32 t, b, top, bot, w;
	} v[] = {
		//past 16 MB : addr>>5 , poff in TFBL only
		{ 0x10000000 | (0x01510000 >> 5), 0x01510500 >> 5, 0x01510000, 0x01510500, 640 },
		{ 0x10000000 | (0x01480000 >> 5), 0x01480500 >> 5, 0x01480000, 0x01480500, 640 },
		//in both
		{ 0x10000000 | (0x01510000 >> 5), 0x10000000 | (0x01510500 >> 5), 0x01510000, 0x01510500, 640 },
		//below : byte addresses , xof in TFBL only
		{ 0x00200000, 0x00200500, 0x00200000, 0x00200500, 640 },
		{ 0x04200000, 0x00200500, 0x00200008, 0x00200508, 636 },
	};
	gc_reset(0x80003100);
	vo_enable(true);
	ntsc480i();
	u64 t0 = sched_now();
	WriteMem16(VI(VI_HSW), (40 << 8) | 80);
	for (u32 i = 0; i < sizeof(v) / sizeof(v[0]); i++)
	{
		WriteMem32(VI(VI_TFBL), v[i].t);
		WriteMem32(VI(VI_BFBL), v[i].b);
		for (u32 k = 0; k < 2; k++)
		{
			run_to(t0 + (i * 1050 + (k + 1) * 525) * NTSC_HL);
			const vo_frame* f = vo_take();
			CHECK(f && f->f.field == (k ^ 1) && f->f.xfb == (k ? v[i].top : v[i].bot) && f->f.width == v[i].w);
		}
	}
	vo_enable(false);
}

//vo_scan_out : 480i to 480p and alternating fields
static vo_field vf(u32 field, u32 xfb, u32 xfb2)
{
	vo_field f = { xfb, 2560, 640, 240, field, 1, 59940, xfb2, field };
	return f;
}

static bool is_frame(const vo_field& f, u32 base, bool fields = false, bool weave = true)
{
	vo_scan s;
	vo_scan_out(&s, &f, fields, weave);
	return s.frame && s.xfb == base && s.stride == f.stride / 2 && s.height == f.height * 2 && s.width == f.width && !s.lit;
}

//as today : the field
static bool is_field(const vo_field& f, u32 lit = VO_LIT_ALL, bool fields = false, bool weave = true)
{
	vo_scan s;
	vo_scan_out(&s, &f, fields, weave);
	return !s.frame && s.xfb == f.xfb && s.stride == f.stride && s.height == f.height && s.width == f.width && s.lit == lit;
}

//15 kHz : what the upper and the lower field show
static void t_scan15()
{
	const u32 A = 0x300000, B = 0x400000, L = 1280;
	vo_scan15 s;
	auto is = [&](vo_field f, u32 up, u32 low, u32 st, u32 h, u32 max = 240) {
		f.low = f.interlaced ? f.field : 0;
		vo_scan_15k(&s, &f, max);
		return s.up == up && s.low == low && s.stride == st && s.height == h && s.width == f.width;
	};
	vo_reset();
	//both fields in one frame buffer , flipped each frame : a frame's two together
	for (u32 i = 0; i < 12; i++)
	{
		const u32 x = i & 2 ? B : A, n = i & 1;
		CHECK(is(vf(n, x + n * L, x + (n ^ 1) * L), x, x + L, 2 * L, 240));
	}
	//a buffer a field (both registers the same one) : each field to its own kind , the other one's stays ; a slow game : the same again and
	//again , nothing moves
	vo_reset();
	CHECK(is(vf(0, A, A), A, A, 2 * L, 240));
	CHECK(is(vf(1, B, B), A, B, 2 * L, 240));
	u32 r[2] = { A, B };
	for (u32 i = 0; i < 40; i++)
	{
		const u32 n = i & 1;
		if (i % 7 < 2)
			r[n] = A + (i + 1) * 0x100000;
		CHECK(is(vf(n, r[n], r[n]), r[0], r[1], 2 * L, 240));
	}
	//(the game a field late : its upper one shown twice in a row)
	CHECK(is(vf(0, A, A), A, r[1], 2 * L, 240) && is(vf(0, B, B), B, r[1], 2 * L, 240));
	//only the next field's address written , a buffer a field
	vo_reset();
	CHECK(is(vf(0, A, B), A, B, 2 * L, 240) && is(vf(1, B, A), A, B, 2 * L, 240) && is(vf(0, A + 0x200000, B), A + 0x200000, B, 2 * L, 240));
	//the bottom field on top (VTO / VTE) : by where its lines are , not by its name
	vo_reset();
	vo_field f = vf(0, A + L, A);
	f.low = 1;
	vo_scan_15k(&s, &f, 240);
	CHECK(s.up == A && s.low == A + L);
	//a mode of another size starts over ; blank
	CHECK(is(vf(0, B, B), B, A + L, 2 * L, 240));
	f = vf(1, B, B);
	f.height = 224;
	CHECK(is(f, B, B, 2 * L, 224));
	f.width = 0;
	vo_scan_15k(&s, &f, 240);
	CHECK(!s.height && !s.up);
	//progressive : 240p the same lines on every field , 480p every other one , 574 the middle of them in 480i
	f = vf(0, A, 0);
	f.interlaced = 0;
	f.dx = -4;
	CHECK(is(f, A, A, 2 * L, 240) && s.dx == -4);
	f.height = 480;
	f.stride = L;
	CHECK(is(f, A, A + L, 2 * L, 240));
	f.height = 574;
	CHECK(is(f, A, A + L, 2 * L, 287, 288) && is(f, A + 23 * 2 * L, A + 23 * 2 * L + L, 2 * L, 240));
	vo_reset();
}

static void t_scan()
{
	const u32 A = 0x300000, B = 0x400000, L = 1280;
	const vo_field blank = {};
	vo_scan s;
	//one frame buffer , the same frame from either field , two buffers flipped each frame or each field
	vo_reset();
	for (u32 i = 0; i < 12; i++)
	{
		u32 x = i & 2 ? B : A, n = i & 1;
		CHECK(is_frame(vf(n, x + n * L, x + (n ^ 1) * L), x));
	}
	for (u32 i = 0; i < 12; i++)
	{
		u32 n = i & 1, x = n ? B : A;
		CHECK(is_frame(vf(n, x + n * L, x + (n ^ 1) * L), x));
	}
	//the bottom field on top
	vo_reset();
	for (u32 i = 0; i < 4; i++)
		CHECK(is_frame(vf(i & 1, A + (i & 1 ? 0 : L), A + (i & 1 ? L : 0)), A));
	//only the next field's address written each time , flipped each frame : the other one is the last frame's at every
	//top field . the frame of the field's own address , no field between
	vo_reset();
	u32 r[2] = { A, A + L };
	CHECK(is_frame(vf(0, r[0], r[1]), A));
	for (u32 i = 1; i < 40; i++)
	{
		u32 n = i & 1, x = i & 2 ? B : A;
		r[n] = x + n * L;
		CHECK(is_frame(vf(n, r[n], r[n ^ 1]), x));
	}
	//two buffers a field each , the same field twice (240 lines) , one missing : the fields , from the second one on
	CHECK(is_frame(vf(0, A, B), A));
	for (u32 i = 1; i < 6; i++)
		CHECK(is_field(vf(i & 1, i & 1 ? B : A, i & 1 ? A : B)));
	vo_reset();
	CHECK(is_field(vf(0, A, A)) && is_field(vf(1, A, A)) && is_field(vf(0, A, 0)) && is_field(vf(1, A, A + 2 * L)));
	//once it went off , VO_WEAVE_BACK fields in one frame buffer before the frame is back : no flapping
	vo_reset();
	CHECK(is_frame(vf(0, A, A + L), A));
	CHECK(is_frame(vf(1, B, A), B - L) && is_field(vf(0, A, B)));
	for (u32 i = 1; i < VO_WEAVE_BACK; i++)
		CHECK(is_field(vf(i & 1, A + (i & 1) * L, A + (i & 1 ? 0 : L))));
	CHECK(is_frame(vf(0, A, A + L), A));
	//twice as many each time it goes off again , up to VO_WEAVE_BACK_MAX ; VO_WEAVE_BACK again after that many on
	vo_reset();
	CHECK(is_frame(vf(0, A, A + L), A));
	for (u32 k = 0; k < 9; k++)
	{
		static const u32 back[9] = { 8, 16, 32, 64, 128, 256, 512, 512, 8 };
		u32 w = back[k];
		for (u32 i = 1; k == 8 && i < VO_WEAVE_BACK_MAX; i++)
			CHECK(is_frame(vf(0, A, A + L), A));
		CHECK(is_frame(vf(1, B, A), B - L) && is_field(vf(0, A, B)));
		for (u32 i = 1; i < w; i++)
			CHECK(is_field(vf(0, A, A + L)));
		CHECK(is_frame(vf(0, A, A + L), A));
	}
	//one address written a field , flipped every 2 fields but for two flips a field apart every 40 ; 20 fields each of a
	//flip every 2 and every field : it settles , was a switch every few fields for good
	for (u32 m = 0; m < 2; m++)
	{
		u32 b = 0, n_sw = 0, late = 0;
		bool was = true;
		vo_reset();
		r[0] = A;
		r[1] = A + L;
		for (u32 i = 0; i < 1200; i++)
		{
			u32 n = i & 1;
			if (!n || (m ? i % 40 >= 20 : i % 40 == 19 || i % 40 == 21))
				b ^= 1;
			r[n] = (b ? B : A) + n * L;
			vo_field f = vf(n, r[n], r[n ^ 1]);
			vo_scan_out(&s, &f, false, true);
			n_sw += s.frame != was;
			late += i >= 300 && s.frame != was;
			was = s.frame;
		}
		CHECK(n_sw && n_sw <= 8);
		CHECK(late == 0);
	}
	//another mode or a blank starts over
	vo_reset();
	CHECK(is_frame(vf(0, A, A + L), A));
	CHECK(is_frame(vf(1, B, A), B - L) && is_field(vf(0, A, B)));
	vo_scan_out(&s, &blank, false, true);
	CHECK(!s.height && !s.frame);
	CHECK(is_frame(vf(0, A, A + L), A));
	//strides : a line's bytes don't fit half of it , half of it not 32 byte aligned
	vo_field f = vf(0, A, A + 640);
	f.stride = 1280;
	CHECK(is_field(f));
	f = vf(0, A, A + 1296);
	f.stride = 2592;
	CHECK(is_field(f));
	//progressive ; the option off ; scanlines
	f = vf(0, A, 0);
	f.interlaced = 0;
	CHECK(is_field(f) && is_field(f, VO_LIT_ALL, true));
	CHECK(is_field(vf(0, A, A + L), VO_LIT_ALL, false, false));
	CHECK(is_field(vf(0, A, A + L), VO_LIT_UP, true) && is_field(vf(1, A + L, A), VO_LIT_LOW, true));
	//pal : 576 lines , 540 fit , the middle ones ; 264 a field all do
	f = vf(0, A, A + L);
	f.height = 288;
	vo_scan_out(&s, &f, false, true);
	CHECK(s.frame && s.xfb == A + 18 * L && s.height == 540 && s.stride == L);
	f.height = 264;
	CHECK(is_frame(f, A));
	vo_reset();
}

static u32 px(u8 y, u8 u, u8 v)
{
	u8 s[4] = { y, u, y, v };
	u32 d[2];
	vo_yuyv_to_xrgb(d, s, 2, 1);
	return d[0];
}

static bool near(u32 c, u32 r, u32 g, u32 b)
{
	s32 dr = (s32)((c >> 16) & 0xFF) - (s32)r, dg = (s32)((c >> 8) & 0xFF) - (s32)g, db = (s32)(c & 0xFF) - (s32)b;
	return (c >> 24) == 0xFF && dr >= -2 && dr <= 2 && dg >= -2 && dg <= 2 && db >= -2 && db <= 2;
}

static void t_yuv()
{
	//limited range : 16 black , 235 white , the primaries
	CHECK(px(16, 128, 128) == 0xFF000000);
	CHECK(px(235, 128, 128) == 0xFFFFFFFF);
	CHECK(near(px(126, 128, 128), 128, 128, 128));
	CHECK(near(px(81, 90, 240), 255, 0, 0));
	CHECK(near(px(145, 54, 34), 0, 255, 0));
	CHECK(near(px(41, 240, 110), 0, 0, 255));
	//clamped
	CHECK(px(0, 128, 128) == 0xFF000000);
	CHECK(px(255, 128, 128) == 0xFFFFFFFF);
	CHECK((px(255, 255, 255) & 0xFFFF00FF) == 0xFFFF00FF);
	//a pair shares u/v , y per pixel
	u8 s[8] = { 16, 128, 235, 128, 81, 90, 41, 240 };
	u32 d[4];
	vo_yuyv_to_xrgb(d, s, 4, 1);
	CHECK(d[0] == 0xFF000000 && d[1] == 0xFFFFFFFF);
	CHECK((d[2] & 0xFF0000) > (d[3] & 0xFF0000));
	//crc32 check value
	CHECK(vo_crc32(0, (const u8*)"123456789", 9) == 0xCBF43926);
	CHECK(vo_crc32(vo_crc32(0, (const u8*)"1234", 4), (const u8*)"56789", 5) == 0xCBF43926);
}

static int vi_tests()
{
	fails = 0;
	t_math();
	t_beam();
	t_di();
	t_fields();
	t_xfb();
	t_scan();
	t_scan15();
	t_yuv();
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(vi, vi_tests);
