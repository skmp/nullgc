//per guest pc hints (jit_hint.h)
#include "jit_hint.h"

//pc << 2 | kind (pcs are word aligned) , 0 empty
#define HINT_N 16384
static u32 hk[HINT_N];
static u16 hc[HINT_N];
static u32 hn;
static bool lost;

static INLINE u32 hint_key(u32 pc, u32 kind)
{
	//(kinds past 3 : a segment w/o code)
	return ((pc & ~3u) | (kind & 3)) ^ ((kind >> 2) << 29);
}
static INLINE u32 hint_h(u32 k)
{
	return (k * 0x9E3779B1u) >> 18;
}

u32 hint_bump(u32 pc, u32 kind)
{
	u32 k = hint_key(pc, kind);
	for (u32 i = hint_h(k), n = 0; n < HINT_N; i = (i + 1) & (HINT_N - 1), n++)
	{
		if (hk[i] == k)
		{
			if (hc[i] != 0xFFFF)
				hc[i]++;
			return hc[i];
		}
		if (!hk[i])
		{
			//half full (probes stay short) : all go , what still matters bumps again . a bump always sticks (rt_c_fmslow
			//retires the block on it : the recompile has to see the hint)
			if (hn >= HINT_N / 2)
			{
				hint_clear();
				lost = true;
				return hint_bump(pc, kind);
			}
			hk[i] = k;
			hc[i] = 1;
			hn++;
			return 1;
		}
	}
	return 0;
}

bool hint_has(u32 pc, u32 kind, u32 min)
{
	if (!hn)
		return false;
	u32 k = hint_key(pc, kind);
	for (u32 i = hint_h(k), n = 0; n < HINT_N && hk[i]; i = (i + 1) & (HINT_N - 1), n++)
		if (hk[i] == k)
			return hc[i] >= min;
	return false;
}

void hint_clear()
{
	memset(hk, 0, sizeof(hk));
	memset(hc, 0, sizeof(hc));
	hn = 0;
	lost = false;
}
bool hint_lost()
{
	return lost;
}

u32 hint_count(u32 kind)
{
	u32 n = 0;
	for (u32 i = 0; i < HINT_N; i++)
		n += hk[i] && (hk[i] & 3) == (kind & 3) && ((hk[i] >> 29) & 1) == (kind >> 2);
	return n;
}
