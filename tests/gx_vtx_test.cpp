//gx vertex loader : hand computed vertices for every attribute/format/mode , then 2048 random (vcd , vat ,
//arrays) cases vs the independent python model (hw-tests/tools/gx_vtx_ref.py -> gx_vtx_ref.h crcs) ,
//plan cache reuse/rebuild , the plan's vertex size vs the cp's , vertex cache invalidate , a fifo draw
#include "unit.h"
#include "gx_util.h"
#include "gc/gc.h"
#include "gc/mem/gmem.h"
#include "gc/host/video_out.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/vtx/vtx.h"
#include "gx_vtx_ref.h"

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

//stream bytes are written here (guest order) and read back in place
#define SPA 0x00080000
static u32 sp;

static void sb(u32 v)
{
	g_w8(SPA + sp++, (u8)v);
}
static void sh(u32 v)
{
	sb(v >> 8);
	sb(v);
}
static void sw(u32 v)
{
	sh(v >> 16);
	sh(v);
}
static void sf(f32 f)
{
	u32 w;
	memcpy(&w, &f, 4);
	sw(w);
}

static void fmt(u32 lo, u32 hi, u32 a, u32 b, u32 c, u32 vat = 0)
{
	gx_cpr.vcd[0] = lo;
	gx_cpr.vcd[1] = hi;
	gx_cpr.vat[vat][0] = a;
	gx_cpr.vat[vat][1] = b;
	gx_cpr.vat[vat][2] = c;
	vtx_cp_changed(CPR_VCD_LO);
	vtx_cp_changed(CPR_VAT_A + vat);
	sp = 0;
}

static void arr(u32 i, u32 base, u32 stride)
{
	gx_cpr.array_base[i] = base;
	gx_cpr.array_stride[i] = stride;
	vtx_cp_changed(CPR_ARRAY_BASE + i);
	vtx_cp_changed(CPR_ARRAY_STRIDE + i);
}

//decodes n vertices of the bytes emitted , checks the stream moved by exactly n * gx_vtx_size
static gx_vtx vo[8];
static void run(u32 n, u32 vat = 0)
{
	CHECK_EQ(sp, n * gx_vtx_size(vat));
	memset(vo, 0xCD, sizeof(vo));
	gx_stream s;
	s.init_ram(SPA, sp ? sp : 1);
	gx_stream e = s;
	if (sp)
		e.skip(sp);
	vtx_begin(vat);
	vtx_load(vat, &s, n, vo);
	CHECK(s.p == e.p);
}

static bool feq(f32 a, f32 b)
{
	return memcmp(&a, &b, 4) == 0;
}
#define CHECK_F(a, b) \
	do { \
		if (!feq(a, b)) \
		{ \
			fails++; \
			printf("FAIL %s:%d : %s == %s : got %.9g want %.9g\n", __FILE__, __LINE__, #a, #b, (double)(a), (double)(b)); \
		} \
	} while (0)
#define CHECK_CLR(c, r, g, b, a) \
	do { \
		CHECK_EQ((c)[0], r); \
		CHECK_EQ((c)[1], g); \
		CHECK_EQ((c)[2], b); \
		CHECK_EQ((c)[3], a); \
	} while (0)

//vat a fields
#define POS(cnt, f, sh) ((cnt) | (f) << 1 | (sh) << 4)
#define NRM(cnt, f) ((cnt) << 9 | (f) << 10)
#define CLR(c, cnt, f) ((cnt) << (13 + (c) * 4) | (f) << (14 + (c) * 4))
#define TEX0(cnt, f, sh) ((cnt) << 21 | (f) << 22 | (sh) << 25)
#define DEQ (1u << 30)
#define IDX3 (1u << 31)

static void t_pos()
{
	//s16 xyz , 8 fraction bits : 0x0180 = 1.5 , 0xFF00 = -1 , 0x7FFF = 127.99609375
	fmt(GX_VA_DIRECT << 9, 0, POS(1, GX_F_S16, 8) | DEQ, 0, 0);
	sh(0x0180);
	sh(0xFF00);
	sh(0x7FFF);
	run(1);
	CHECK_F(vo[0].pos[0], 1.5f);
	CHECK_F(vo[0].pos[1], -1.0f);
	CHECK_F(vo[0].pos[2], 127.99609375f);
	//u8 xy shift 2 : z = 0 , and w/o byte dequant the shift isn't applied to 8 bit formats
	fmt(GX_VA_DIRECT << 9, 0, POS(0, GX_F_U8, 2) | DEQ, 0, 0);
	sb(0xFF);
	sb(0x06);
	run(1);
	CHECK_F(vo[0].pos[0], 63.75f);
	CHECK_F(vo[0].pos[1], 1.5f);
	CHECK_F(vo[0].pos[2], 0.0f);
	fmt(GX_VA_DIRECT << 9, 0, POS(0, GX_F_S8, 2), 0, 0);
	sb(0xFE);
	sb(0x06);
	run(1);
	CHECK_F(vo[0].pos[0], -2.0f);
	CHECK_F(vo[0].pos[1], 6.0f);
	//u16 , shift 31 (smallest scale) , and shift 0
	fmt(GX_VA_DIRECT << 9, 0, POS(0, GX_F_U16, 31) | DEQ, 0, 0);
	sh(0x8000);
	sh(0xFFFF);
	run(1);
	CHECK_F(vo[0].pos[0], 1.0f / 65536.0f);
	CHECK_F(vo[0].pos[1], 65535.0f / 2147483648.0f);
	//f32 : bits as they are , the shift is ignored (a nan payload too)
	fmt(GX_VA_DIRECT << 9, 0, POS(1, GX_F_F32, 5) | DEQ, 0, 0);
	sf(-3.25f);
	sw(0x7FC12345);
	sf(1e-30f);
	run(1);
	CHECK_F(vo[0].pos[0], -3.25f);
	u32 w;
	memcpy(&w, &vo[0].pos[1], 4);
	CHECK_EQ(w, 0x7FC12345);
	CHECK_F(vo[0].pos[2], 1e-30f);
}

static void t_nrm()
{
	//s8 : 6 fraction bits (0x40 = 1 , 0xC0 = -1 , 0x20 = .5) , whatever the pos shift says
	fmt(GX_VA_DIRECT << 11, 0, NRM(0, GX_F_S8) | POS(0, 0, 9) | DEQ, 0, 0);
	sb(0x40);
	sb(0xC0);
	sb(0x20);
	run(1);
	CHECK_F(vo[0].nrm[0], 1.0f);
	CHECK_F(vo[0].nrm[1], -1.0f);
	CHECK_F(vo[0].nrm[2], 0.5f);
	CHECK_F(vo[0].bin[0], 0.0f);
	CHECK_F(vo[0].tan[2], 0.0f);
	//nbt s16 : 14 fraction bits
	fmt(GX_VA_DIRECT << 11, 0, NRM(1, GX_F_S16) | DEQ, 0, 0);
	u16 n[9] = { 0x4000, 0xC000, 0x2000, 0x0001, 0, 0x1000, 0xE000, 0x7FFF, 0x8000 };
	for (u32 i = 0; i < 9; i++)
		sh(n[i]);
	run(1);
	CHECK_F(vo[0].nrm[0], 1.0f);
	CHECK_F(vo[0].nrm[1], -1.0f);
	CHECK_F(vo[0].nrm[2], 0.5f);
	CHECK_F(vo[0].bin[0], 1.0f / 16384.0f);
	CHECK_F(vo[0].bin[2], 0.25f);
	CHECK_F(vo[0].tan[0], -0.5f);
	CHECK_F(vo[0].tan[1], 32767.0f / 16384.0f);
	CHECK_F(vo[0].tan[2], -2.0f);
	//u8 / u16 normals : unsigned , the integer unscaled (measured , wii : u8 255 is 255.0 , u16 1 is 1.0)
	fmt(GX_VA_DIRECT << 11, 0, NRM(0, GX_F_U8), 0, 0);
	sb(0xC0);
	sb(0x01);
	sb(0xFF);
	run(1);
	CHECK_F(vo[0].nrm[0], 192.0f);
	CHECK_F(vo[0].nrm[1], 1.0f);
	CHECK_F(vo[0].nrm[2], 255.0f);
	fmt(GX_VA_DIRECT << 11, 0, NRM(1, GX_F_U16), 0, 0);
	for (u32 i = 0; i < 9; i++)
		sh(i == 4 ? 0xFFFF : i);
	run(1);
	CHECK_F(vo[0].nrm[1], 1.0f);
	CHECK_F(vo[0].bin[1], 65535.0f);
	CHECK_F(vo[0].tan[2], 8.0f);
	//f32 nbt
	fmt(GX_VA_DIRECT << 11, 0, NRM(1, GX_F_F32), 0, 0);
	for (u32 i = 0; i < 9; i++)
		sf((f32)i - 4.0f);
	run(1);
	CHECK_F(vo[0].nrm[0], -4.0f);
	CHECK_F(vo[0].bin[1], 0.0f);
	CHECK_F(vo[0].tan[2], 4.0f);
}

static void t_clr()
{
	//every format , clr0 and clr1 in one vertex each time
	struct
	{
		u32 f;
		u32 bytes;
		u32 v;
		u8 want[4];
	} c[] = {
		//565 : r 11111 g 000001 b 10000 -> ff 04 84
		{ GX_C_RGB565, 2, 0xF830, { 0xFF, 0x04, 0x84, 0xFF } },
		{ GX_C_RGB888, 3, 0x123456, { 0x12, 0x34, 0x56, 0xFF } },
		//888x : the 4th byte is padding
		{ GX_C_RGB888X, 4, 0x123456AB, { 0x12, 0x34, 0x56, 0xFF } },
		//4444 : nibbles x 0x11
		{ GX_C_RGBA4444, 2, 0x1F8A, { 0x11, 0xFF, 0x88, 0xAA } },
		//6666 : 000001 111111 100000 010101 -> 04 ff 82 55
		{ GX_C_RGBA6666, 3, 0x07F815, { 0x04, 0xFF, 0x82, 0x55 } },
		{ GX_C_RGBA8888, 4, 0x89ABCDEF, { 0x89, 0xAB, 0xCD, 0xEF } },
	};
	for (u32 i = 0; i < 6; i++)
		for (u32 ch = 0; ch < 2; ch++)
		{
			u32 o = (c[(i + 1) % 6].f);
			fmt(GX_VA_DIRECT << (13 + ch * 2) | GX_VA_DIRECT << (13 + (ch ^ 1) * 2), 0, CLR(ch, 1, c[i].f) | CLR(ch ^ 1, 1, o), 0, 0);
			//clr0 first in the stream
			for (u32 k = 0; k < 2; k++)
			{
				u32 j = k == ch ? i : (i + 1) % 6;
				for (u32 b = 0; b < c[j].bytes; b++)
					sb(c[j].v >> (8 * (c[j].bytes - 1 - b)));
			}
			run(1);
			CHECK_CLR(vo[0].clr[ch], c[i].want[0], c[i].want[1], c[i].want[2], c[i].want[3]);
			u32 j = (i + 1) % 6;
			CHECK_CLR(vo[0].clr[ch ^ 1], c[j].want[0], c[j].want[1], c[j].want[2], c[j].want[3]);
		}
	//absent : 0 0 0 0
	fmt(0, 0, 0, 0, 0);
	run(1);
	CHECK_CLR(vo[0].clr[0], 0, 0, 0, 0);
	CHECK_CLR(vo[0].clr[1], 0, 0, 0, 0);
}

static void t_tex()
{
	//tex0 s16 st shift 4 in vat a , tex3 u8 s shift 1 in b , tex4 s8 st (fmt/cnt in b , shift 3 in c) ,
	//tex7 f32 in c , each field placed by hand from the vat b/c layout
	u32 b = 0, c = 0;
	b |= 0 << 18 | GX_F_U8 << 19 | 1 << 22;//tex3
	b |= 1u << 27 | (u32)GX_F_S8 << 28;//tex4 cnt/fmt
	c |= 3;//tex4 shift
	c |= 1u << 23 | (u32)GX_F_F32 << 24 | 7u << 27;//tex7
	u32 hi = GX_VA_DIRECT | GX_VA_DIRECT << 6 | GX_VA_DIRECT << 8 | GX_VA_DIRECT << 14;
	fmt(0, hi, TEX0(1, GX_F_S16, 4) | DEQ, b, c);
	sh(0x0018);
	sh(0xFFF0);
	sb(0x03);
	sb(0xF8);
	sb(0x10);
	sf(0.75f);
	sf(-8.5f);
	run(1);
	CHECK_F(vo[0].tex[0][0], 1.5f);
	CHECK_F(vo[0].tex[0][1], -1.0f);
	CHECK_F(vo[0].tex[3][0], 1.5f);
	CHECK_F(vo[0].tex[3][1], 0.0f);
	CHECK_F(vo[0].tex[4][0], -1.0f);
	CHECK_F(vo[0].tex[4][1], 2.0f);
	CHECK_F(vo[0].tex[7][0], 0.75f);
	CHECK_F(vo[0].tex[7][1], -8.5f);
	CHECK_F(vo[0].tex[1][0], 0.0f);
	//tex1 , tex2 , tex5 , tex6 shifts/fmts (u16 , shift 16 / 8 / 2 / 12)
	b = 1 << 9 | GX_F_U16 << 10 | 16 << 13;//tex2
	b |= 1 << 0 | GX_F_U16 << 1 | 8 << 4;//tex1
	c = 1 << 5 | GX_F_U16 << 6 | 2 << 9;//tex5
	c |= 1 << 14 | GX_F_U16 << 15 | 12 << 18;//tex6
	hi = GX_VA_DIRECT << 2 | GX_VA_DIRECT << 4 | GX_VA_DIRECT << 10 | GX_VA_DIRECT << 12;
	fmt(0, hi, DEQ, b, c);
	for (u32 i = 0; i < 4; i++)
	{
		sh(0x8000);
		sh(0x0001);
	}
	run(1);
	CHECK_F(vo[0].tex[1][0], 128.0f);
	CHECK_F(vo[0].tex[1][1], 1.0f / 256.0f);
	CHECK_F(vo[0].tex[2][0], 0.5f);
	CHECK_F(vo[0].tex[5][0], 8192.0f);
	CHECK_F(vo[0].tex[6][1], 1.0f / 4096.0f);
}

static void t_mtx()
{
	//absent : from matidx a/b (6 bits each) , present : the stream byte's low 6 bits
	gx_cpr.matidx[0] = 5 | 30 << 6 | 33 << 12 | 36 << 18 | 39 << 24;
	gx_cpr.matidx[1] = 42 | 45 << 6 | 48 << 12 | 51 << 18;
	fmt(0, 0, 0, 0, 0);
	run(1);
	CHECK_EQ(vo[0].pnmtx, 5);
	u8 want[8] = { 30, 33, 36, 39, 42, 45, 48, 51 };
	for (u32 i = 0; i < 8; i++)
		CHECK_EQ(vo[0].texmtx[i], want[i]);
	CHECK_F(vo[0].pos[0], 0.0f);
	//pnmtx + tex1 + tex6 in the stream
	fmt(1 | 1 << 2 | 1 << 7 | GX_VA_DIRECT << 9, 0, POS(0, GX_F_U8, 0), 0, 0);
	sb(0x49);//-> 9
	sb(12);
	sb(57);
	sb(1);
	sb(2);
	sb(0x03);
	sb(24);
	sb(60);
	sb(3);
	sb(4);
	run(2);
	CHECK_EQ(vo[0].pnmtx, 9);
	CHECK_EQ(vo[0].texmtx[0], 30);
	CHECK_EQ(vo[0].texmtx[1], 12);
	CHECK_EQ(vo[0].texmtx[6], 57);
	CHECK_EQ(vo[0].texmtx[7], 51);
	CHECK_F(vo[0].pos[1], 2.0f);
	CHECK_EQ(vo[1].pnmtx, 3);
	CHECK_EQ(vo[1].texmtx[1], 24);
	CHECK_EQ(vo[1].texmtx[6], 60);
	CHECK_F(vo[1].pos[0], 3.0f);
	gx_cpr.matidx[0] = gx_cpr.matidx[1] = 0;
}

#define ARR 0x00200000

static void t_index()
{
	//pos index8 , f32 xyz , stride 16 (array base not 32 aligned) ; clr0 index16 rgba8888 stride 4 ;
	//tex0 index8 s16 st shift 8 stride 6
	u32 pb = ARR + 4, cb = ARR + 0x1000, tb = ARR + 0x2000;
	for (u32 i = 0; i < 4; i++)
	{
		f32 f[3] = { (f32)i, (f32)i * 2.0f, -(f32)i };
		for (u32 k = 0; k < 3; k++)
		{
			u32 w;
			memcpy(&w, &f[k], 4);
			g_w32(pb + i * 16 + k * 4, w);
		}
	}
	for (u32 i = 0; i < 300; i++)
		g_w32(cb + i * 4, 0x01020300 | (i & 0xFF));
	for (u32 i = 0; i < 4; i++)
	{
		g_w16(tb + i * 6, (u16)(i * 0x80));
		g_w16(tb + i * 6 + 2, (u16)(0x10000 - i * 0x100));
	}
	arr(GX_ARR_POS, pb, 16);
	arr(GX_ARR_CLR0, cb, 4);
	arr(GX_ARR_TEX0, tb, 6);
	fmt(GX_VA_INDEX8 << 9 | GX_VA_INDEX16 << 13, GX_VA_INDEX8, POS(1, GX_F_F32, 0) | CLR(0, 1, GX_C_RGBA8888) | TEX0(1, GX_F_S16, 8) | DEQ, 0, 0);
	sb(3);
	sh(299);
	sb(2);
	sb(1);
	sh(0);
	sb(3);
	run(2);
	CHECK_F(vo[0].pos[0], 3.0f);
	CHECK_F(vo[0].pos[1], 6.0f);
	CHECK_F(vo[0].pos[2], -3.0f);
	CHECK_CLR(vo[0].clr[0], 1, 2, 3, 299 & 0xFF);
	CHECK_F(vo[0].tex[0][0], 1.0f);
	CHECK_F(vo[0].tex[0][1], -2.0f);
	CHECK_F(vo[1].pos[1], 2.0f);
	CHECK_CLR(vo[1].clr[0], 1, 2, 3, 0);
	CHECK_F(vo[1].tex[0][0], 1.5f);
	//array writes after the draw show up at the next one (no stale vertex cache)
	g_w32(pb + 3 * 16, 0x41200000);//10.0
	fmt(GX_VA_INDEX8 << 9, 0, POS(1, GX_F_F32, 0), 0, 0);
	sb(3);
	run(1);
	CHECK_F(vo[0].pos[0], 10.0f);
	//out of ram : zeros (x reads 0 , not the next bytes)
	arr(GX_ARR_POS, RAM_SIZE - 8, 4);
	fmt(GX_VA_INDEX8 << 9, 0, POS(1, GX_F_U8, 0), 0, 0);
	g_w8(RAM_SIZE - 8, 7);
	sb(0);
	sb(2);//[RAM - 4 , RAM - 1) still in
	sb(3);//[RAM - 1 , RAM + 2) leaves ram
	run(3);
	CHECK_F(vo[0].pos[0], 7.0f);
	CHECK_F(vo[2].pos[0], 0.0f);
	CHECK_F(vo[2].pos[2], 0.0f);
	//base above the 64m physical mask wraps (pa & 0x03FFFFFF)
	arr(GX_ARR_POS, 0x04000000 | pb, 16);
	fmt(GX_VA_INDEX8 << 9, 0, POS(1, GX_F_F32, 0), 0, 0);
	sb(1);
	run(1);
	CHECK_F(vo[0].pos[1], 2.0f);
}

static void t_nbt_index()
{
	//s16 nbt records of 18 bytes : record r vector k component j = r * 0x100 + k * 0x10 + j (14 bit fraction)
	u32 nb = ARR + 0x3000;
	for (u32 r = 0; r < 8; r++)
		for (u32 k = 0; k < 3; k++)
			for (u32 j = 0; j < 3; j++)
				g_w16(nb + r * 18 + k * 6 + j * 2, (u16)(r * 0x100 + k * 0x10 + j));
	arr(GX_ARR_NRM, nb, 18);
	const f32 q = 1.0f / 16384.0f;
	//one index : the whole record
	fmt(GX_VA_INDEX8 << 11, 0, NRM(1, GX_F_S16), 0, 0);
	sb(5);
	run(1);
	CHECK_F(vo[0].nrm[1], (f32)0x501 * q);
	CHECK_F(vo[0].bin[0], (f32)0x510 * q);
	CHECK_F(vo[0].tan[2], (f32)0x522 * q);
	//nbt3 index16 : n from record 1 , b from record 6 , t from record 2 , each vector at its own offset
	fmt(GX_VA_INDEX16 << 11, 0, NRM(1, GX_F_S16) | IDX3, 0, 0);
	sh(1);
	sh(6);
	sh(2);
	run(1);
	CHECK_F(vo[0].nrm[0], (f32)0x100 * q);
	CHECK_F(vo[0].bin[1], (f32)0x611 * q);
	CHECK_F(vo[0].tan[2], (f32)0x222 * q);
	//idx3 w/o nbt : one index
	fmt(GX_VA_INDEX8 << 11, 0, NRM(0, GX_F_S16) | IDX3, 0, 0);
	sb(7);
	run(1);
	CHECK_F(vo[0].nrm[2], (f32)0x702 * q);
	CHECK_F(vo[0].bin[0], 0.0f);
	//idx3 direct : the data as plain nbt
	fmt(GX_VA_DIRECT << 11, 0, NRM(1, GX_F_S8) | IDX3, 0, 0);
	for (u32 i = 0; i < 9; i++)
		sb(i * 0x40 / 8);
	run(1);
	CHECK_F(vo[0].tan[2], 1.0f);
}

//all attributes at once , checks the order in the stream
static void t_order()
{
	u32 b = 1 << 0 | GX_F_U8 << 1;//tex1 st u8
	fmt(1 | 1 << 8 | GX_VA_DIRECT << 9 | GX_VA_DIRECT << 11 | GX_VA_DIRECT << 13 | GX_VA_DIRECT << 15, GX_VA_DIRECT << 2,
	    POS(0, GX_F_S8, 0) | NRM(0, GX_F_S8) | CLR(0, 0, GX_C_RGB565) | CLR(1, 1, GX_C_RGBA4444) | DEQ, b, 0);
	sb(11);//pnmtx
	sb(22);//tex7 mtx
	sb(1);//pos
	sb(2);
	sb(0x40);//nrm
	sb(0x40);
	sb(0x40);
	sh(0xFFFF);//clr0
	sh(0x1234);//clr1
	sb(5);//tex1
	sb(6);
	run(1);
	CHECK_EQ(vo[0].pnmtx, 11);
	CHECK_EQ(vo[0].texmtx[7], 22);
	CHECK_F(vo[0].pos[1], 2.0f);
	CHECK_F(vo[0].nrm[2], 1.0f);
	CHECK_CLR(vo[0].clr[0], 255, 255, 255, 255);
	CHECK_CLR(vo[0].clr[1], 0x11, 0x22, 0x33, 0x44);
	CHECK_F(vo[0].tex[1][1], 6.0f);
}

//plan cache : one build per (vcd , vat) , reused across vats and draws , rebuilt on change
static void t_cache()
{
	u32 b0 = vtx_stats.builds;
	fmt(GX_VA_DIRECT << 9, 0, POS(0, GX_F_U8, 0), 0, 0, 1);
	sb(1);
	sb(2);
	run(1, 1);
	CHECK_EQ(vtx_stats.builds, b0 + 1);
	sp = 0;
	sb(3);
	sb(4);
	run(1, 1);
	CHECK_EQ(vtx_stats.builds, b0 + 1);
	CHECK_F(vo[0].pos[0], 3.0f);
	//same words in vat 2 : the same plan
	fmt(GX_VA_DIRECT << 9, 0, POS(0, GX_F_U8, 0), 0, 0, 2);
	sb(5);
	sb(6);
	run(1, 2);
	CHECK_EQ(vtx_stats.builds, b0 + 1);
	//vat 1 changes : rebuilt , decodes the new format
	fmt(GX_VA_DIRECT << 9, 0, POS(0, GX_F_U16, 0), 0, 0, 1);
	sh(0x1234);
	sh(7);
	run(1, 1);
	CHECK_EQ(vtx_stats.builds, b0 + 2);
	CHECK_F(vo[0].pos[0], (f32)0x1234);
	//vcd change w/o a vtx_cp_changed for the vat : the key compare still catches it
	gx_cpr.vcd[0] = GX_VA_DIRECT << 9 | 1;
	vtx_cp_changed(CPR_VCD_LO);
	sp = 0;
	sb(9);
	sh(1);
	sh(2);
	run(1, 1);
	CHECK_EQ(vo[0].pnmtx, 9);
	CHECK_F(vo[0].pos[1], 2.0f);
	u32 i0 = vtx_stats.invals;
	vtx_inval();
	CHECK_EQ(vtx_stats.invals, i0 + 1);
}

//random cases vs gx_vtx_ref.py , the same xorshift32 sequence it describes
static u32 rs;
static u32 rnd()
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return rs;
}

static u8 canon[8 * 128];
static u32 canon_vtx(const gx_vtx* v, u8* p)
{
	u32 n = 0;
	const f32* f[] = { v->pos, v->nrm, v->bin, v->tan };
	u32 w[28];
	for (u32 i = 0; i < 4; i++)
		memcpy(&w[i * 3], f[i], 12);
	memcpy(&w[12], v->tex, 64);
	for (u32 i = 0; i < 28; i++)
		for (u32 k = 0; k < 4; k++)
			p[n++] = (u8)(w[i] >> (8 * k));
	for (u32 c = 0; c < 2; c++)
		for (u32 k = 0; k < 4; k++)
			p[n++] = v->clr[c][k];
	p[n++] = v->pnmtx;
	for (u32 i = 0; i < 8; i++)
		p[n++] = v->texmtx[i];
	return n;
}

static void t_ref()
{
	for (u32 pa = 0x100000; pa < RAM_SIZE; pa += 4)
	{
		u32 w = 0;
		for (u32 k = 0; k < 4; k++)
			w = w << 8 | ((pa + k) * 0x9E3779B1u) >> 24;
		g_w32(pa, w);
	}
	rs = GX_VTX_REF_SEED;
	u32 bad = 0;
	for (u32 k = 0; k < GX_VTX_REF_CASES; k++)
	{
		u32 vat = k & 7;
		gx_cpr.vcd[0] = rnd() & 0x1FFFF;
		gx_cpr.vcd[1] = rnd() & 0xFFFF;
		for (u32 i = 0; i < 3; i++)
			gx_cpr.vat[vat][i] = rnd();
		gx_cpr.matidx[0] = rnd();
		gx_cpr.matidx[1] = rnd();
		for (u32 i = 0; i < 12; i++)
		{
			u32 t = rnd();
			gx_cpr.array_base[i] = (t & 7) == 0 ? RAM_SIZE - (rnd() & 0x3FFF) : 0x100000 + (rnd() & 0xFFFFF);
			gx_cpr.array_stride[i] = rnd() & 0xFF;
		}
		vtx_cp_changed(CPR_VCD_LO);
		vtx_cp_changed(CPR_VAT_A + vat);
		u32 n = 1 + (rnd() & 3);
		u32 size = gx_vtx_size(vat);
		vtx_plan p;
		u32 key[5] = { gx_cpr.vcd[0], gx_cpr.vcd[1], gx_cpr.vat[vat][0], gx_cpr.vat[vat][1], gx_cpr.vat[vat][2] };
		vtx_plan_build(&p, key);
		CHECK_EQ(p.size, size);
		sp = 0;
		for (u32 i = 0; i < n * size; i++)
			sb(rnd());
		run(n, vat);
		u8 sz[4] = { (u8)size, (u8)(size >> 8), (u8)(size >> 16), (u8)(size >> 24) };
		u32 crc = vo_crc32(0, sz, 4);
		for (u32 i = 0; i < n; i++)
		{
			u32 l = canon_vtx(&vo[i], canon);
			crc = vo_crc32(crc, canon, l);
		}
		if (crc != gx_vtx_ref_crc[k])
		{
			if (bad++ < 8)
				printf("FAIL gx_vtx ref case %u : vcd %05X %04X vat %08X %08X %08X n %u size %u crc %08X want %08X\n", k,
				       gx_cpr.vcd[0], gx_cpr.vcd[1], gx_cpr.vat[vat][0], gx_cpr.vat[vat][1], gx_cpr.vat[vat][2], n, size, crc, gx_vtx_ref_crc[k]);
			fails++;
		}
	}
	//the random arrays polluted ram above 1m
	g_fill(0x100000, 0, RAM_SIZE - 0x100000);
}

//through the fifo : vcd/vat via LOAD_CP , a draw w/ an indexed pos , the plan built once for 2 draws
static void t_fifo()
{
	gxt_mode(true);
	u32 b0 = vtx_stats.builds;
	gxt_cp(CPR_VCD_LO, GX_VA_INDEX16 << 9 | GX_VA_DIRECT << 13);
	gxt_cp(CPR_VAT_A + 3, POS(1, GX_F_S16, 4) | CLR(0, 1, GX_C_RGBA8888) | DEQ);
	gxt_cp(CPR_ARRAY_BASE + GX_ARR_POS, ARR);
	gxt_cp(CPR_ARRAY_STRIDE + GX_ARR_POS, 6);
	for (u32 d = 0; d < 2; d++)
	{
		gxt_draw(GX_PRIM_POINTS, 3, 3);
		for (u32 i = 0; i < 3; i++)
		{
			gxt_u16(i);
			gxt_u32(0x11223344);
		}
	}
	gxt_u8(GXC_INVAL_VTX);
	gxt_flush();
	CHECK_EQ(gx_stats.draws, 2);
	CHECK_EQ(gx_stats.vertices, 6);
	CHECK_EQ(vtx_stats.builds, b0 + 1);
	CHECK_EQ(vtx_stats.invals, 1);
	CHECK_EQ(gx_cpr.vat[3][0], POS(1, GX_F_S16, 4) | CLR(0, 1, GX_C_RGBA8888) | DEQ);
}

//the fused loaders vs the generic one , every one of them , at any alignment of the stream
static void t_fused()
{
	u32 fused = 0;
	for (u32 c = 0; c < 12; c++)
		for (u32 al = 0; al < 4; al++)
		{
			u32 nrm = c & 1, clr = c >> 1 & 1, nt = c >> 2;
			fmt(GX_VA_DIRECT << 9 | (nrm ? GX_VA_DIRECT << 11 : 0) | (clr ? GX_VA_DIRECT << 13 : 0), nt == 2 ? 5 : nt, POS(1, GX_F_F32, 3) | NRM(0, GX_F_F32) | CLR(0, 1, GX_C_RGBA8888) | TEX0(1, GX_F_F32, 2), 1 | GX_F_F32 << 1, 0);
			vtx_plan p;
			u32 key[5] = { gx_cpr.vcd[0], gx_cpr.vcd[1], gx_cpr.vat[0][0], gx_cpr.vat[0][1], gx_cpr.vat[0][2] };
			vtx_plan_build(&p, key);
			fused += p.load != vtx_load_generic;
			CHECK_EQ(p.size, 12 + nrm * 12 + clr * 4 + nt * 8);
			for (u32 i = 0; i < 5 * p.size + 8; i++)
				g_w8(SPA + i, (u8)(i * 151 + c * 7 + (i >> 3)));
			static gx_vtx a[5], b[5];
			memset(a, 0xCD, sizeof(a));
			memset(b, 0xAB, sizeof(b));
			vtx_begin(0);
			gx_stream s, t;
			s.init_ram(SPA + al, 5 * p.size);
			t = s;
			p.load(&p, &s, 5, a);
			vtx_load_generic(&p, &t, 5, b);
			CHECK(s.p == t.p);
			for (u32 i = 0; i < 5; i++)
				CHECK(!memcmp(&a[i], &b[i], GX_VTX_USED));
		}
	CHECK_EQ(fused, 48);
}

static int test_gx_vtx()
{
	fails = 0;
	t_fused();
	gxt_mode(true);
	memset(&gx_cpr, 0, sizeof(gx_cpr));
	t_pos();
	t_nrm();
	t_clr();
	t_tex();
	t_mtx();
	t_index();
	t_nbt_index();
	t_order();
	t_cache();
	t_ref();
	t_fifo();
	gxt_mode(true);
	return fails;
}
UNIT_TEST(gx_vtx, test_gx_vtx);
