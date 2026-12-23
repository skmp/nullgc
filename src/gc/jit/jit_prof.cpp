//NGC_JIT_PROF (jit_prof.h)
#include "jit_prof.h"
#include "jit.h"
#include "rt.h"
#include <time.h>

#define JP_WORDS (64 * 1024)
#define JP_CNTS (1u << 20)

bool jp_on, jp_cnt;
static FILE* jf;
static jp_tag* tg;
static u32* cnt;
static u32 ncnt, cnt0, hi = JP_WORDS;//hi : the words the block before used

//a record : its kind and bytes , then them
static void rec(const char* k, u32 n)
{
	fwrite(k, 1, 4, jf);
	fwrite(&n, 4, 1, jf);
}

void jp_init()
{
	const char* e = getenv("NGC_JIT_PROF");
	if (jf || !e || !*e)
		return;
	jf = fopen(e, "wb");
	tg = (jp_tag*)malloc(JP_WORDS * sizeof(jp_tag));
	if (!jf || !tg)
		return;
	jp_on = true;
	const char* c = getenv("NGC_JIT_PROF_CNT");
	if (c && *c && *c != '0')
	{
		cnt = (u32*)calloc(JP_CNTS, 4);
		jp_cnt = cnt != 0;
	}
	//the ops' names
	u32 n = 0;
	for (u32 i = 0; i < OP_COUNT; i++)
		n += (u32)strlen(kOps[i].name) + 1;
	rec("OPS ", n);
	for (u32 i = 0; i < OP_COUNT; i++)
		fwrite(kOps[i].name, 1, strlen(kOps[i].name) + 1, jf);
}

void jp_term()
{
	if (!jp_on)
		return;
	rec("CNT ", ncnt * 4);
	if (ncnt)
		fwrite(cnt, 4, ncnt, jf);
	fclose(jf);
	free(tg);
	free(cnt);
	jf = 0;
	tg = 0;
	cnt = 0;
	ncnt = 0;
	jp_on = jp_cnt = false;
}

void jp_begin()
{
	memset((void*)tg, 0xFF, hi * sizeof(jp_tag));
	hi = 0;
	cnt0 = ncnt;
}

void jp_node(const nfn& f, u32 id, u32 blk, u32 l0, u32 l1, bool cold)
{
	const irn& n = f.n[id];
	jp_tag t = { n.op, f.gidx[id], (u8)blk, cold, 0 };
	if (n.op == OP_h_ldctx || n.op == OP_h_stctx)
		t.x = (u16)slot_of(n.a[0]);
	else if (n.op == OP_h_gblk || n.op == OP_h_gchg)
		t.x = (u16)jit_blen(f, f.gidx[id]);
	else if (n.op == OP_a32_evcall || n.op == OP_a32_evcallv)
		t.x = (u16)(f.pool[f.aux[id]] >> 32);
	for (u32 i = l0 / 4; i < l1 / 4 && i < JP_WORDS; i++)
		tg[i] = t;
	hi = l1 / 4 > hi ? (l1 / 4 < JP_WORDS ? l1 / 4 : JP_WORDS) : hi;
}

void jp_mark(u32 op, u32 blk, u32 l0, u32 l1)
{
	const jp_tag t = { (u16)op, NIR_NOGI, (u8)blk, 0, 0 };
	for (u32 i = l0 / 4; i < l1 / 4 && i < JP_WORDS; i++)
		tg[i] = t;
}

u32* jp_counter(u32 blk)
{
	if (cnt0 + blk >= JP_CNTS)
		return 0;
	if (ncnt < cnt0 + blk + 1)
		ncnt = cnt0 + blk + 1;
	return cnt + cnt0 + blk;
}

void jp_end(const nfn& f, const jblock& j)
{
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const u64 ns = (u64)ts.tv_sec * 1000000000u + (u64)ts.tv_nsec;
	const u32 hw = (j.pre + j.len) / 4 < JP_WORDS ? (j.pre + j.len) / 4 : JP_WORDS;
	const u32 h[12] = { (u32)ns, (u32)(ns >> 32), j.gpc, j.mtag, j.rgn, (u32)(uintptr_t)(j.code - j.pre), j.pre, hw, f.ng, f.nb, jp_cnt ? cnt0 : 0xFFFFFFFF, 0 };
	rec("BLK ", (u32)sizeof(h) + 8 * f.ng + hw * (4 + (u32)sizeof(jp_tag)));
	fwrite(h, sizeof(h), 1, jf);
	for (u32 i = 0; i < f.ng; i++)
	{
		const u32 g[2] = { f.g[i].gpc, f.g[i].word };
		fwrite(g, 8, 1, jf);
	}
	fwrite(j.code - j.pre, 4, hw, jf);
	fwrite((const void*)tg, sizeof(jp_tag), hw, jf);
}
