//per guest pc hints (jit_hint.h) , core . open addressing , (pc , kind) -> a count , linear probing , full : the
//oldest go (all of them : a clear , the next compiles bump them again)
#include "jit_hint.h"

#define HT_SIZE 16384
static u64 ht[HT_SIZE];//kind << 62 | 1 << 61 | count << 32 | pc , 0 : empty
static u32 ht_n;

static INLINE u64 ht_key(u32 pc, u32 kind)
{
	return ((u64)kind << 62) | (1ull << 61) | pc;
}
static INLINE u32 ht_h(u64 k)
{
	return (u32)((k * 0x9E3779B97F4A7C15ull) >> 50) & (HT_SIZE - 1);
}
#define HT_KMASK 0xE0000000FFFFFFFFull

static u64* ht_find(u32 pc, u32 kind, bool add)
{
	u64 k = ht_key(pc, kind);
	for (u32 i = ht_h(k), n = 0; n < HT_SIZE; i = (i + 1) & (HT_SIZE - 1), n++)
	{
		if ((ht[i] & HT_KMASK) == k)
			return &ht[i];
		if (!ht[i])
		{
			if (!add)
				return 0;
			if (ht_n >= HT_SIZE * 3 / 4)
			{
				hint_clear();
				return ht_find(pc, kind, true);
			}
			ht_n++;
			ht[i] = k;
			return &ht[i];
		}
	}
	return 0;
}

u32 hint_bump(u32 pc, u32 kind)
{
	u64* e = ht_find(pc, kind, true);
	u32 n = (u32)(*e >> 32) & 0x1FFFFFFF;
	if (n < 0x1FFFFFFF)
		n++;
	*e = (*e & HT_KMASK) | ((u64)n << 32);
	return n;
}

u32 hint_count(u32 pc, u32 kind)
{
	u64* e = ht_find(pc, kind, false);
	return e ? (u32)(*e >> 32) & 0x1FFFFFFF : 0;
}

bool hint_has(u32 pc, u32 kind, u32 min)
{
	return hint_count(pc, kind) >= min;
}

void hint_clear()
{
	memset(ht, 0, sizeof(ht));
	ht_n = 0;
}

u32 hint_used()
{
	return ht_n;
}
