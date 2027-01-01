//what the back ends make of a fixed corpus , as hashes (the emitted A32 words , the x86-64 H ir) : a change that must not
//touch the jit's code (the ir's capacities , ops only the aot uses : NGC_AOT) gives the same ones , compared by hand
//between two builds . the corpus is made here from fixed seeds (jit_fuzz.h)
#include "unit.h"
#include "jit_fuzz.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/a32.h"
#include "gc/jit/jit.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"

bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode);
static char err[512];
static u64 hs;
static u32 nreg, nfail, nwords;
static void hb(const void* p, u32 n)
{
	for (u32 i = 0; i < n; i++)
		hs = (hs ^ ((const u8*)p)[i]) * 0x100000001B3ull;
}
static void one(const jit_target& t, bool words, u32 n)
{
	static char txt[1 << 20];
	static u8 code[256 * 1024];
	static rt_bld B;
	gc_ctx()->pc = FZ_PC;
	nfn* f = 0;
	nreg++;
	if (!jit_lower(t, FZ_PC, 0, &f, err, sizeof(err)))
	{
		//(the message , not its numbers)
		nfail++;
		hb("fail", 4);
		return;
	}
	u32 l = nir_print(*f, txt, sizeof(txt));
	hb(txt, l < sizeof(txt) ? l : sizeof(txt));
	if (!words)
		return;
	memset(&B, 0, sizeof(B));
	cb_init(B.cb, code, sizeof(code), 0x10000000);
	B.f = f;
	bool ok = a32_emit_t(*f, B, 1) && !B.cb.oflow;
	hb(&ok, 1);
	if (ok)
	{
		hb(code, B.cb.len);
		nwords += B.cb.len / 4;
	}
}
static void put(const u32* w, u32 n)
{
	for (u32 i = 0; i < n; i++)
		g_w32((FZ_PC & 0x01FFFFFF) + i * 4, w[i]);
}
static u32 rnd_word(const u32* ops, u32 n)
{
	for (;;)
	{
		u32 w = fz_word(ops[fz_rnd() % n]);
		if (w)
			return w;
	}
}

static int t_hash()
{
	static u32 ops[gisa::GOP_COUNT], w[1024];
	u32 n = 0;
	for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		if (fz_safe(g) && !(gisa::desc(g).flags & (gisa::F_BRANCH | gisa::F_TRAP)))
			ops[n++] = g;
	//seeds fz_rnd
	fz_cfg c;
	fz_default(c);
	c.iters = 1;
	c.verbose = 0;
	fz_op(gisa::GOP_addi, c);
	fz_state();
	gc_ctx()->msr |= 0x2000;
	mtag_update();
	bool fast0 = jit_fp_fast, loose0 = jit_fp_loose, val0 = jit_debug.validate;
	u8 fm0 = rt_fm_on;
	jit_debug.validate = false;
	//exact and safe , w/ fast memory too ; then fpscr as programs have it , all three (a random one's enables and rounding leave
	//the arithmetic to the interpreter : no fp rows before) . the random words of the first four are what they were
	for (u32 m = 0; m < 7; m++)
	{
		static const u8 tier[7] = { FP_EXACT, FP_SAFE, FP_EXACT, FP_SAFE, FP_EXACT, FP_SAFE, FP_FAST };
		jit_fp_set(tier[m]);
		rt_fm_on = m > 1;
		if (m == 4)
		{
			gc_ctx()->fpscr = 0;
			mtag_update();
		}
		//one op , sequences
		hs = 0xCBF29CE484222325ull;
		nreg = nfail = nwords = 0;
		for (u32 g = 0; g < gisa::GOP_COUNT; g++)
			for (u32 k = 0; k < 8; k++)
			{
				w[0] = fz_word(g);
				w[1] = 0x4E800020;
				if (!w[0])
					continue;
				put(w, 2);
				one(kJitA32, true, 1);
				one(kJitX64, false, 1);
			}
		for (u32 k = 0; k < 300; k++)
		{
			u32 l = 2 + fz_rnd() % 60;
			for (u32 i = 0; i < l; i++)
				w[i] = rnd_word(ops, n);
			w[l] = 0x4E800020;
			put(w, l + 1);
			one(kJitA32, true, l);
			one(kJitX64, false, l);
		}
		printf("  jit_hash fp %s fm %u : light  %016llX , %u regions , %u failed , %u words\n", jit_fp_name(), rt_fm_on, (unsigned long long)hs, nreg, nfail, nwords);
		//regions : blocks of random insns , branches between them , loops , calls to leaves
		hs = 0xCBF29CE484222325ull;
		nreg = nfail = nwords = 0;
		for (u32 k = 0; k < 400; k++)
		{
			u32 nb = 2 + fz_rnd() % 20, beg[32], p = 0;
			for (u32 b = 0; b < nb; b++)
			{
				beg[b] = p;
				p += 1 + fz_rnd() % 12;
			}
			beg[nb] = p;
			bool ints = (k & 3) != 0;
			for (u32 b = 0; b < nb; b++)
			{
				for (u32 i = beg[b]; i + 1 < beg[b + 1]; i++)
					do
						w[i] = rnd_word(ops, n);
					while (ints && (gisa::desc(gisa::decode(w[i])).flags & (gisa::F_PRIV | gisa::F_SPR | gisa::F_CACHE)));
				u32 e = beg[b + 1] - 1, t = beg[fz_rnd() % nb];
				s32 d = ((s32)t - (s32)e) * 4;
				u32 q = fz_rnd() % 10;
				w[e] = b + 1 == nb || q == 0 ? 0x4E800020 : q < 6      ? 0x40820000 | ((fz_rnd() & 31) << 16) | ((fz_rnd() & 1) << 24) | (d & 0xFFFC)
				                                            : q == 6   ? 0x42000000 | (d & 0xFFFC)
				                                              : q == 7 ? 0x48000001 | (((s32)beg[nb - 1] - (s32)e) * 4 & 0x3FFFFFC)
				                                                       : 0x48000000 | (d & 0x3FFFFFC);
			}
			put(w, p);
			one(kJitA32Rgn, true, p);
		}
		printf("  jit_hash fp %s fm %u : region %016llX , %u regions , %u failed , %u words\n", jit_fp_name(), rt_fm_on, (unsigned long long)hs, nreg, nfail, nwords);
	}
	jit_fp_fast = fast0;
	jit_fp_loose = loose0;
	jit_debug.validate = val0;
	rt_fm_on = fm0;
	return 0;
}
UNIT_TEST(jit_hash, t_hash);
