//the a9's global timer as the clock (platform/plat_a9_timer.h) , its arithmetic : the timer itself is the board's
#include "unit.h"
#include "platform/plat_a9_timer.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

//mhz from raw 0 / us 0 , a sync every 'every' us with err[] us of error in the sample : the time never goes back , how far
//it is off at the end
static s64 run(u64 mhz, u64 every, const s32* err, u32 n, u64 mhz2 = 0)
{
	gt_line l = { 0, 1000000, (1ull << 32) / mhz };
	u64 raw = 0, us = 1000000, praw = 0, pus = us, last = us;
	for (u32 i = 0; i < 40; i++)
	{
		if (mhz2 && i == 10)
			mhz = mhz2;
		for (u32 k = 0; k < 100; k++)
		{
			raw += every / 100 * mhz;
			us += every / 100;
			u64 t = gt_us(l, raw);
			CHECK(t >= last);
			last = t;
		}
		u64 s = us + (i < 30 && n ? err[i % n] : 0);
		l = gt_next(l, praw, pus, raw, s);
		praw = raw;
		pus = s;
		CHECK(gt_us(l, raw) >= last);
	}
	return (s64)(gt_us(l, raw) - us);
}

static int plat_a9_timer()
{
	fails = 0;
	static const s32 jit[] = { 3, -2, 0, 40, -1, 900, 0 };
	s64 e = run(200, GT_SYNC, 0, 0);
	CHECK(e >= -1 && e <= 1);
	e = run(200, GT_SYNC, jit, 7);
	CHECK(e >= -2 && e <= 2);
	//the cpu's clock changes , up and down
	e = run(200, GT_SYNC, 0, 0, 300);
	CHECK(e >= -2 && e <= 2);
	e = run(250, GT_SYNC, 0, 0, 100);
	CHECK(e >= -2 && e <= 2);
	//not asked for ten minutes
	e = run(200, 600000000ull, jit, 7);
	CHECK(e >= -40 && e <= 40);
	//here it is the system's clock
	u64 us;
	CHECK(plat_a9_timer_init() || !plat_a9_time_us(&us));
	return fails;
}
UNIT_TEST(plat_a9_timer, plat_a9_timer);
