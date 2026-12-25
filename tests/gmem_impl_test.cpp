//implementation tests : host layout , stream , mmio lanes , dol loader , xfb snapshot
//the black box spec checks are in gmem_spec_test.cpp
#include "unit.h"
#include "gc/gc.h"
#include "gc/mem/mem.h"
#include "gc/mem/gpipe.h"
#include "gc/gc_context.h"
#include "gc/gekko/regs.h"
#include "gc/gc_config.h"
#include "gc/pi/pi.h"
#include "gc/cp/cp.h"
#include "gc/bootrom/boot.h"
#include "gc/host/video_out.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//host byte of guest pa
static u8* host_byte(u32 pa)
{
#if HOST_BIG_ENDIAN
	return mem_base + pa;
#else
	return mem_base + 3 - pa;
#endif
}

static void t_layout()
{
	//le : fully reversed below base , be : forward from base
	g_w32(0x100, 0x11223344);
	CHECK(*host_byte(0x100) == 0x11 && *host_byte(0x103) == 0x44);
	CHECK(gptr(0x100, 4) == (HOST_BIG_ENDIAN ? mem_base + 0x100 : mem_base - 0x100));
	CHECK(gptr(0x100, 1) == host_byte(0x100));
	CHECK(gptr(0x100, 8) + (HOST_BIG_ENDIAN ? 0 : 7) == host_byte(0x100));

	//context right above guest word 0 (le) / ending at base (be)
	CHECK((u8*)gc_ctx() == mem_base + GC_CTX_OFS);
	CHECK((u8*)&gpr[0] > (u8*)&fpr[31] && (u8*)&pc < (u8*)&lr);

	//cr bytes are in bit order
	set_cr(0x80000001);
	CHECK(cr[0].bit0 == 1 && cr[7].bit3 == 1 && cr[3].bit2 == 0);
	CHECK(get_cr() == 0x80000001);
	set_cr(0);
}

static void t_stream()
{
	static const u8 src[13] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
	g_copy_in(0x2001, src, 13);
	g_stream s;
	s.init(0x2001);
	CHECK(s.r8() == 1);
	CHECK(s.r16() == 0x0203);
	CHECK(s.r32() == 0x04050607);
	CHECK(s.r64() == 0x08090A0B0C0D0000ull);
	s.init(0x2001);
	s.skip(5);
	CHECK(s.r32() == 0x06070809);
	u8 back[13];
	g_copy_out(back, 0x2001, 13);
	CHECK(memcmp(back, src, 13) == 0);
}

static void t_mmio_lanes()
{
	//32 bit block (pi fifo base) : 16/8 bit reads are lanes , narrow writes merge
	WriteMem32(0xCC00300C, 0x01234560);
	CHECK(ReadMem16(0xCC00300C) == 0x0123);
	CHECK(ReadMem16(0xCC00300E) == 0x4560);
	CHECK(ReadMem8(0xCC00300D) == 0x23);
	WriteMem16(0xCC00300C, 0x0055);
	CHECK(ReadMem32(0xCC00300C) == 0x00554560);
	CHECK(gc_ctx()->pi.fifo_base == 0x00554560);
	//16 bit block (cp fifo base , lo half at the lower offset) : a 32 bit access is the pair
	//(the halves keep & 0xFFE0 / & CP_F_HI_MASK)
	WriteMem32(0xCC000020, 0xAAA0BBBB);
	CHECK(ReadMem16(0xCC000020) == 0xAAA0);
	CHECK(ReadMem16(0xCC000022) == (0xBBBB & CP_F_HI_MASK));
	CHECK(gc_ctx()->cp.fifo[CP_F_BASE] == ((0xBBBB & CP_F_HI_MASK) << 16 | 0xAAA0));
	WriteMem8(0xCC000020, 0x11);
	CHECK(ReadMem32(0xCC000020) == (0x11A00000 | (0xBBBB & CP_F_HI_MASK)));
	//cp idle bits always read set
	CHECK((ReadMem16(0xCC000000) & (CP_SR_RD_IDLE | CP_SR_CMD_IDLE)) == (CP_SR_RD_IDLE | CP_SR_CMD_IDLE));
	cp_reset();
	pi_reset();
}

static void t_ram_edge()
{
	//straddling the end of ram goes through the slow path a byte at a time
	g_w32(RAM_SIZE - 4, 0xA1A2A3A4);
	CHECK(ReadMem32(0x80000000 + RAM_SIZE - 2) == 0xA3A4D3D3);
	CHECK(ReadMem16(0xC0000000 + RAM_SIZE - 1) == 0xA4D3);
	WriteMem32(0x80000000 + RAM_SIZE - 2, 0x01020304);
	CHECK(g_r32(RAM_SIZE - 4) == 0xA1A20102);
	g_w32(RAM_SIZE - 8, 0x55667788);
	CHECK(ReadMem64(0x80000000 + RAM_SIZE - 8) == 0x55667788A1A20102ull);
	CHECK(ReadMem64(0x80000000 + RAM_SIZE - 4) == 0xA1A20102D3D3D3D3ull);
}

static void t_gather64()
{
	WriteMem32(0xCC00300C, 0x00400000);
	WriteMem32(0xCC003010, 0x00400020);
	WriteMem32(0xCC003014, 0x00400000);
	u32 b0 = gc_ctx()->gp_bursts;
	CHECK(gc_ctx()->gp_fill == 0);
	for (u32 i = 0; i < 4; i++)
		WriteMem64(0xCC008000, 0x1011121314151617ull + i * 0x0808080808080808ull);
	CHECK(gc_ctx()->gp_bursts == b0 + 1);
	CHECK(g_r64(0x400000) == 0x1011121314151617ull);
	CHECK(g_r64(0x400018) == 0x28292A2B2C2D2E2Full);
	CHECK(ReadMem32(0xCC003014) == 0x00400020);
	//physical alias of the pipe
	for (u32 i = 0; i < 8; i++)
		mem_slow_w32(0x0C008000, 0x30313233 + i * 0x04040404);
	CHECK(g_r32(0x400020) == 0x30313233);
	//back to base , wrap bit set
	CHECK(ReadMem32(0xCC003014) == (0x00400000 | PI_FIFO_WRAP));
}

#if NGC_FASTMEM_WINDOW && defined(__linux__)
//perms of the host mapping holding p
static bool map_perms(const void* p, char* perms)
{
	FILE* f = fopen("/proc/self/maps", "r");
	if (!f)
		return false;
	char line[512];
	bool rv = false;
	while (fgets(line, sizeof(line), f))
	{
		unsigned long long lo, hi;
		char pr[8];
		if (sscanf(line, "%llx-%llx %4s", &lo, &hi, pr) != 3)
			continue;
		if ((unsigned long long)(size_t)p >= lo && (unsigned long long)(size_t)p < hi)
		{
			strcpy(perms, pr);
			rv = true;
			break;
		}
	}
	fclose(f);
	return rv;
}

//host byte of any pa in the 512mb window (gptr only covers ram)
static u8* win_byte(u32 pa)
{
#if HOST_BIG_ENDIAN
	return mem_base + pa;
#else
	return mem_base + 3 - pa;
#endif
}
#endif

static void t_window()
{
#if NGC_FASTMEM_WINDOW
	//a silent fallback to ram only isn't a pass
	CHECK(gmem_has_window());
#ifdef __linux__
	if (!gmem_has_window())
		return;
	char pr[8];
	CHECK(map_perms(win_byte(0), pr) && pr[0] == 'r' && pr[1] == 'w');
	CHECK(map_perms(win_byte(RAM_SIZE - 1), pr) && pr[0] == 'r' && pr[1] == 'w');
	CHECK(map_perms(gc_ctx(), pr) && pr[0] == 'r' && pr[1] == 'w');
	//efb , mmio , the end of the window : reserved , PROT_NONE
	const u32 none_pa[] = { RAM_SIZE, 0x08000000, 0x0C008000, gmem_window_size() - 1 };
	for (u32 i = 0; i < sizeof(none_pa) / sizeof(none_pa[0]); i++)
	{
		bool ok = map_perms(win_byte(none_pa[i]), pr);
		CHECK(ok && strncmp(pr, "---", 3) == 0);
		if (!ok || strncmp(pr, "---", 3) != 0)
			printf("  window pa %08X : %s\n", none_pa[i], ok ? pr : "unmapped");
	}
	//2 gb of a 3 gb address space may not be free in one piece : half
	u32 win = gmem_window_size();
	CHECK(win == GMEM_WINDOW_SIZE || win == GMEM_WINDOW_MIN);
#if !HOST_BIG_ENDIAN
	//the guard under the window (an 8 byte access at its last pa reaches 7 bytes past it) , and no pa of the window
	//reaches the context (fastmem's ea fold : any pa < its size)
	CHECK(map_perms(win_byte(win - 1) - 8, pr) && strncmp(pr, "---", 3) == 0);
	CHECK(map_perms(win_byte(win - 1) - GMEM_GUARD + 8, pr) && strncmp(pr, "---", 3) == 0);
	CHECK(win_byte(0) < (u8*)gc_ctx());
#endif
#endif
#else
	CHECK(!gmem_has_window());
#endif
}

static void t_dol()
{
	//2 text sections , 1 data , bss , entry
	static u8 dol[0x200];
	memset(dol, 0, sizeof(dol));
#define DOLW(o, v) do { dol[o]=(u8)((v)>>24); dol[o+1]=(u8)((v)>>16); dol[o+2]=(u8)((v)>>8); dol[o+3]=(u8)(v); } while(0)
	DOLW(0x00, 0x100);
	DOLW(0x48, 0x80003100);
	DOLW(0x90, 0x20);
	DOLW(0x04, 0x120);
	DOLW(0x4C, 0x80004001);
	DOLW(0x94, 0x07);
	DOLW(0x1C, 0x140);
	DOLW(0x64, 0x81000000);
	DOLW(0xAC, 0x10);
	DOLW(0xD8, 0x80005000);
	DOLW(0xDC, 0x100);
	DOLW(0xE0, 0x80003100);
	for (u32 i = 0x100; i < 0x150; i++)
		dol[i] = (u8)i;

	g_fill(0x5000, 0xCC, 0x200);
	char path[] = "/tmp/ngc_unit_dolXXXXXX";
	char path2[] = "/tmp/ngc_unit_dolXXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	FILE* f = fdopen(fd, "wb");
	fwrite(dol, 1, sizeof(dol), f);
	fclose(f);

	u32 entry = 0;
	CHECK(LoadDol(path, &entry));
	remove(path);
	CHECK(entry == 0x80003100);
	CHECK(g_r32(0x3100) == 0x00010203);
	CHECK(g_r32(0x311C) == 0x1C1D1E1F);
	CHECK(g_r32(0x4001) == 0x20212223);
	CHECK(g_r8(0x4007) == 0x26);
	CHECK(g_r32(0x100000C) == 0x4C4D4E4F);
	CHECK(g_r32(0x5000) == 0 && g_r32(0x50FC) == 0);
	CHECK(g_r8(0x5100) == 0xCC);

	//sdk layout , a data section inside the bss range survives
	memset(dol, 0, sizeof(dol));
	DOLW(0x00, 0x100);
	DOLW(0x48, 0x80003100);
	DOLW(0x90, 0x20);
	DOLW(0x1C, 0x120);
	DOLW(0x64, 0x80010000);
	DOLW(0xAC, 0x10);
	DOLW(0xD8, 0x8000F000);
	DOLW(0xDC, 0x2000);
	DOLW(0xE0, 0x80003100);
	memset(&dol[0x120], 0xAA, 0x10);
	g_fill(0xF000, 0xCC, 0x2000);
	fd = mkstemp(path2);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	f = fdopen(fd, "wb");
	fwrite(dol, 1, sizeof(dol), f);
	fclose(f);
	CHECK(LoadDol(path2, &entry));
	remove(path2);
	CHECK(g_r32(0x10000) == 0xAAAAAAAA && g_r32(0x1000C) == 0xAAAAAAAA);
	CHECK(g_r32(0xF000) == 0 && g_r32(0xFFFC) == 0 && g_r32(0x10010) == 0 && g_r32(0x10FFC) == 0);
}

static void t_xfb()
{
	//vo_post snapshots the field's lines (stride apart) in guest byte order , crc over them
	const u32 xfb = 0x500000, w = 8, h = 3, stride = 64;
	u8 exp[w * 2 * h];
	for (u32 y = 0; y < h; y++)
		for (u32 x = 0; x < w * 2; x++)
		{
			exp[y * w * 2 + x] = (u8)(y * 37 + x * 5 + 1);
			g_w8(xfb + y * stride + x, exp[y * w * 2 + x]);
		}
	vo_enable(true);
	vo_field f = { xfb, stride, w, h, 0, 0, 59940 };
	u32 n = vo_field_count();
	vo_post(&f);
	CHECK(vo_field_count() == n + 1);
	const vo_frame* fr = vo_take();
	CHECK(fr && fr->f.width == w && fr->f.height == h && fr->seq == n + 1);
	CHECK(fr && memcmp(fr->yuyv, exp, sizeof(exp)) == 0);
	CHECK(vo_take() == 0);
	vo_enable(false);
	//zlib crc32("123456789")
	CHECK(vo_crc32(0, (const u8*)"123456789", 9) == 0xCBF43926);
	//bt.601 limited : black , white , a saturated red-ish pair
	u8 px[12] = { 16, 128, 16, 128, 235, 128, 235, 128, 81, 90, 81, 240 };
	u32 rgb[6];
	vo_yuyv_to_xrgb(rgb, px, 6, 1);
	CHECK(rgb[0] == 0xFF000000 && rgb[1] == 0xFF000000);
	CHECK(rgb[2] == 0xFFFFFFFF && rgb[3] == 0xFFFFFFFF);
	CHECK((rgb[4] >> 16 & 0xFF) >= 0xFC && (rgb[4] >> 8 & 0xFF) <= 4 && (rgb[4] & 0xFF) <= 4);
}

static int gmem_impl_tests()
{
	fails = 0;
	mem_reset();
	t_layout();
	t_window();
	t_stream();
	t_mmio_lanes();
	t_ram_edge();
	t_gather64();
	t_dol();
	t_xfb();
	mem_reset();
	return fails;
}
UNIT_TEST(gmem_impl, gmem_impl_tests);
