//vectors in nir (jit/nir_vec.h) : every row printed , read back and printed again , with halves , lanes , ties and lists ; what the
//check lets through and what it doesn't
#include "unit.h"
#include "gc/jit/nir_vec.h"
#include "gc/jit/a32_regs.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

static nir_arena* ar;
static char b0[1 << 16], b1[1 << 16], err[256];

static bool trip(const nfn& f)
{
	nfn g;
	nir_print(f, b0, sizeof(b0));
	nfn_init(g, ar);
	if (!nir_parse(g, b0, err, sizeof(err)))
	{
		printf("  %s\n%s", err, b0);
		return false;
	}
	nir_print(g, b1, sizeof(b1));
	return !strcmp(b0, b1) && nir_validate(g, err, sizeof(err));
}

//an aux the row takes w/ this type , 0 mostly
static u32 aux_of(u32 op, u32 ty)
{
	switch (op)
	{
	case OP_a32_vcabs:
		return XVC_GE;
	case OP_a32_vcvtf:
		return 12 | XVA_U;
	case OP_a32_vcvti:
		return 32;
	case OP_a32_vshl:
	case OP_a32_vsli:
	case OP_a32_vshr:
	case OP_a32_vsra:
	case OP_a32_vshrn:
		return xv_el(ty) / 2;
	case OP_a32_vrev:
		return 64;
	case OP_a32_vorri:
	case OP_a32_vbici:
		return 0xFF000000;
	case OP_a32_vimm:
		return 0x3F800000;
	case OP_a32_vldh:
	case OP_a32_vldl:
	case OP_a32_vstl:
		return XVM(-28, 1);
	case OP_a32_vld1:
	case OP_a32_vst1:
	case OP_a32_xld:
		return XVM(-12, 0);
	case OP_a32_xarg:
		return XVM(96, 1);
	case OP_a32_xand:
		return 63;
	}
	return 0;
}
//a value of each type is there , then the row w/ operands as its shape says : does the check take it
static bool one(nfn& f, u32 op, u32 ty, bool sel)
{
	xv_begin(f, ar);
	opnd v[T_COUNT][3] = {};
	const u16 p = nb_add(f, OP_a32_xarg, T_PTR, 0, 0, 0, XVM(16, 0), NIR_NOGI);
	const u16 r = nb_add(f, OP_a32_xld, T_I32, mk_val(p, 0), 0, 0, 4, NIR_NOGI);
	for (u32 t = T_V4F32; t <= T_D8I8; t++)
		for (u32 k = 0; k < 3; k++)
			v[t][k] = mk_val(nb_add(f, OP_a32_vld1, (u8)t, mk_val(p, 0), 0, 0, k * 16, NIR_NOGI), 0);
	const char* s = xvi(op).shape;
	opnd a[3] = {};
	u32 k = 0;
	const bool q = xv_size(ty) == 16;
	for (; *s != '>'; s++)
	{
		if (*s == ' ' || *s == '?')
			continue;
		const u32 x = ty ? ty : (u32)T_V4F32;
		const opnd d = v[T_D4I16][k];
		switch (*s)
		{
		case 'p':
			a[k] = mk_val(p, 0);
			break;
		case 'r':
			a[k] = mk_val(r, 0);
			break;
		case 'L': {
			const opnd l[3] = { v[ty][0], v[ty][1], v[ty][2] };
			a[k] = mk_pool(nir_list(f, l, 3));
			break;
		}
		case 'n':
			a[k] = q ? sel ? mk_sel(v[T_V8I16][k], XS_HI) : d : 0;
			break;
		case 'w':
			a[k] = q ? 0 : v[T_V8I16][k];
			break;
		case 'q':
			a[k] = v[T_V4I32][k];
			break;
		case 's':
			a[k] = sel ? mk_lane(v[T_D2F32][k], 1) : v[x][k];
			break;
		case 'l':
			a[k] = mk_lane(v[T_D8I8][k], sel ? 0 : 1);
			break;
		case 'a':
			a[k] = sel ? mk_sel(v[T_V16I8][k], XS_LO) : v[T_D4I16][k];
			break;
		default:
			a[k] = v[x][k];
		}
		k++;
	}
	nb_add(f, (u16)op, (u8)ty, a[0], a[1], a[2], aux_of(op, ty), NIR_NOGI);
	nb_end(f);
	return nir_validate(f, err, sizeof(err));
}
static void t_rows()
{
	nfn f;
	u32 n = 0;
	for (u32 op = XV_FIRST; op <= XV_LAST; op++)
	{
		u32 ok = 0;
		for (u32 ty = 0; ty < T_ANY; ty++)
			for (u32 s = 0; s < 2; s++)
				if (one(f, op, ty, s))
				{
					ok++;
					CHECK(trip(f));
				}
		if (!ok)
			printf("  %s : no type for it (%s)\n", op_name(op), err);
		CHECK(ok);
		n += ok;
	}
	printf("  nir_vec : %u rows , %u forms\n", XV_LAST - XV_FIRST + 1, n);
}

//what a kernel looks like , and one thing in it wrong at a time
static const char* const kGood = "rgn @00000000 mtag=0x0000 props=0x1080 host=a32\n"
                                 "b0 @00000000 succ=-,-\n"
                                 "  %0:ptr = a32_xarg aux=0x100000\n"
                                 "  %1:ptr = a32_xarg aux=0x600001\n"
                                 "  %2:ptr = a32_xld %0 aux=0x10000\n"
                                 "  %3:ptr = a32_xld %0 aux=0x10004\n"
                                 "  %4:v4f32 = a32_vld1 %2 aux=0xFFF4\n"
                                 "  %5:v4f32 = a32_vld1 %3 aux=0xFFF4\n"
                                 "  %6:v4f32,v4f32 = a32_vtrn %4, %5\n"
                                 "  %7:d2f32 = a32_vldc aux=0x10000\n"
                                 "  %8:d2f32 = a32_vldc aux=0x10008\n"
                                 "  %9:v4f32 = a32_vmul %6, %7[1]\n"
                                 "  %10:v4f32 = a32_vmla %9, %6.1, %8[0]\n"
                                 "  %11:v8i16 = a32_vmull %10.lo, %10.hi\n"
                                 "  %12:v4f32 = a32_vldh _, %2 aux=0xFFE0\n"
                                 "  %13:v4f32 = a32_vldh %12, %3 aux=0x1FFE0\n"
                                 "  %14:v4f32 = a32_vstl [%10, %13], %1 aux=0x10018\n"
                                 "  %15 = a32_vst1 %11.lo, %1\n";
static void t_bad()
{
	static const struct
	{
		const char *a, *b;
	} w[] = {
		{ "vmul %6, %7[1]", "vmul %6, %7" },//a d for a q
		{ "vmul %6, %7[1]", "vmul %6, %7[2]" },//past a d
		{ "vmul %6, %7[1]", "vmul %6[0], %7[1]" },
		{ "%8[0]", "%11" },//before it's there
		{ "%10.lo, %10.hi", "%10, %10" },
		{ "%10.lo, %10.hi", "%7.lo, %10.hi" },
		{ "a32_vtrn %4, %5", "a32_vtrn %4, %5.lo" },
		{ "a32_vld1 %2", "a32_vld1 %4" },
		{ "aux=0x10008", "aux=0x10010" },//no neighbours in memory
		{ "[%10, %13]", "[%10, %10]" },
		{ "[%10, %13]", "[%10, %7]" },
		{ "%15 = a32_vst1 %11.lo, %1", "%15:v4f32 = a32_vstl [%13, %10], %1" },//two lists
		{ "aux=0x1FFE0", "aux=0x2FFE0" },
		{ "%15 = a32_vst1 %11.lo, %1", "%15:v4f32 = a32_vimm aux=0x12345678" },
		{ "%15 = a32_vst1 %11.lo, %1", "%15:v4i32 = a32_vshl %10 aux=0x20" },
		{ "%15 = a32_vst1 %11.lo, %1", "%15:i32 = a32_add %3, %3" },//the jit's row
		{ "a32_vmla %9, %6.1", "a32_vmla %9, %6.1[0]" },
	};
	nfn f;
	nfn_init(f, ar);
	const bool ok = nir_parse(f, kGood, err, sizeof(err)) && nir_validate(f, err, sizeof(err)) && trip(f);
	if (!ok)
		printf("  %s\n", err);
	CHECK(ok && !strcmp(b0, kGood));
	for (const auto& x : w)
	{
		const char* at = strstr(kGood, x.a);
		CHECK(at);
		if (!at)
			continue;
		snprintf(b0, sizeof(b0), "%.*s%s%s", (int)(at - kGood), kGood, x.b, at + strlen(x.a));
		nfn_init(f, ar);
		const bool p = nir_parse(f, b0, err, sizeof(err)), v = p && nir_validate(f, err, sizeof(err));
		if (!p || v)
			printf("  %s : %s\n", x.b, p ? "taken" : err);
		CHECK(p && !v);
	}
	//w/ registers : a tie , a list's neighbours , a lane past d15 , a class
	static const u8 hr[16] = { mk_hr(A32C_G, 0), mk_hr(A32C_G, 1), mk_hr(A32C_G, 4), mk_hr(A32C_G, 5), mk_hr(A32C_Q, 8), mk_hr(A32C_Q, 9), mk_hr(A32C_Q, 8), mk_hr(A32C_D, 0), mk_hr(A32C_D, 1), mk_hr(A32C_Q, 10), mk_hr(A32C_Q, 10), mk_hr(A32C_Q, 12), mk_hr(A32C_Q, 11), mk_hr(A32C_Q, 11), HR_NONE, HR_NONE };
	static const u8 bad[][2] = { { 6, mk_hr(A32C_Q, 9) }, { 10, mk_hr(A32C_Q, 11) }, { 7, mk_hr(A32C_D, 16) }, { 4, mk_hr(A32C_D, 8) }, { 8, mk_hr(A32C_D, 2) }, { 3, mk_hr(A32C_G, 3) }, { 2, HR_NONE } };
	for (u32 t = 0; t <= sizeof(bad) / 2; t++)
	{
		nfn_init(f, ar);
		CHECK(nir_parse(f, kGood, err, sizeof(err)));
		f.props |= P_RA;
		for (u32 i = 0; i < 16; i++)
			f.hreg[i][0] = hr[i];
		f.hreg[6][1] = mk_hr(A32C_Q, 9);
		if (t)
			f.hreg[bad[t - 1][0]][0] = bad[t - 1][1];
		const bool v = nir_validate(f, err, sizeof(err));
		if (v != !t)
			printf("  registers %u : %s\n", t, err);
		CHECK(v == !t);
		CHECK(t || trip(f));
	}
	//a lane has no place in the jit's regions
	nfn_init(f, ar);
	CHECK(nir_parse(f, "rgn @80003100 mtag=0x0000 props=0x2\nb0 @80003100 succ=-,-\n  %0:i32 = const aux=0x1\n  %1:i32 = add %0, %0[1]\n  %2 = exit #0\n", err, sizeof(err)));
	CHECK(!nir_validate(f, err, sizeof(err)) && strstr(err, "a half or a lane"));
}

static void t_imm()
{
	CHECK(xv_imm(0) == 0 && xv_imm(136) == 136 && xv_imm(0x800000) == (4 << 8 | 0x80) && xv_imm(0x35000000) == (6 << 8 | 0x35));
	CHECK(xv_imm(0x3FFF) == (12 << 8 | 0x3F) && xv_imm(0xFFFFFF) == (13 << 8 | 0xFF) && xv_imm(0xFFFFFF35) == (1 << 12 | 0xCA) && xv_imm(0x01010101) == (14 << 8 | 1));
	CHECK(xv_imm(0x3F800000) == (15 << 8 | 0x70) && xv_imm(0x41400000) == (15 << 8 | 0x28) && xv_imm(0xBF800000) == (15 << 8 | 0xF0));
	CHECK(xv_imm(0x12345678) == ~0u && xv_imm(0x3F800001) == ~0u && xv_imm(0x3F000001) == ~0u);
	CHECK(xv_imm_orr(0xFF000000) == (7 << 8 | 0xFF) && xv_imm_orr(0xF800) == (3 << 8 | 0xF8) && xv_imm_orr(0) == ~0u && xv_imm_orr(0x101) == ~0u);
}

static int t_vec()
{
	fails = 0;
	ar = nir_arena_new();
	t_rows();
	t_bad();
	t_imm();
	nir_arena_free(ar);
	return fails;
}
UNIT_TEST(nir_vec, t_vec);
