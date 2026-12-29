//the a9's global timer , plat_a9_timer.h
//(the address is past 2 GB)
#define _FILE_OFFSET_BITS 64
#include "plat_a9_timer.h"

u64 gt_us(const gt_line& l, u64 raw)
{
	return l.us + ((raw - l.raw) * l.mult >> 32);
}

gt_line gt_next(const gt_line& o, u64 praw, u64 pus, u64 raw, u64 us)
{
	gt_line n;
	u64 dt = us - pus, at = gt_us(o, raw);
	n.raw = raw;
	n.us = us;
	n.mult = (dt << 32) / (raw - praw);
	if (at > us)
	{
		//(half the speed at least)
		u64 a = at - us, d = a < GT_SYNC / 2 ? GT_SYNC - a : GT_SYNC / 2;
		n.us = at;
		n.mult = n.mult * d / GT_SYNC;
	}
	return n;
}

#if defined(__arm__) && defined(__linux__)
#include <atomic>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define GT_PHYS 0xFFFEC000u//the a9's private peripherals
#define GT_LO (0x200 / 4)
#define GT_HI (0x204 / 4)
#define GT_CTRL (0x208 / 4)//bit 0 : counts
//a rate that can be one (400 MHz .. 1.6 GHz / 4)
#define GT_MIN 100
#define GT_MAX 400

static volatile u32* gt;
//the line in use is ln[idx & 1] , a new one goes to the other , then idx . read by any thread , w/o a lock
static struct
{
	std::atomic<u64> raw, us, mult;
} ln[2];
static std::atomic<u32> idx;
static std::atomic_flag busy = ATOMIC_FLAG_INIT;
static u64 praw, pus;//the last sample (w/ busy)

static u64 raw_now()
{
	u32 h = gt[GT_HI];
	for (;;)
	{
		u32 l = gt[GT_LO], h2 = gt[GT_HI];
		if (h == h2)
			return (u64)h << 32 | l;
		h = h2;
	}
}

static u64 sys_us()
{
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u64)ts.tv_sec * 1000000 + (u64)ts.tv_nsec / 1000;
}

//both at the same time , the closest of a few (the thread may be scheduled out between the two)
static void sample(u64* raw, u64* us)
{
	u64 best = ~0ull;
	for (u32 i = 0; i < 4; i++)
	{
		u64 a = raw_now(), t = sys_us(), b = raw_now();
		if (b - a >= best)
			continue;
		best = b - a;
		*raw = a + (b - a) / 2;
		*us = t;
	}
}

static void line_set(const gt_line& l)
{
	u32 i = idx.load(std::memory_order_relaxed) + 1;
	ln[i & 1].raw.store(l.raw, std::memory_order_relaxed);
	ln[i & 1].us.store(l.us, std::memory_order_relaxed);
	ln[i & 1].mult.store(l.mult, std::memory_order_relaxed);
	idx.store(i, std::memory_order_release);
}

static gt_line line_get()
{
	for (;;)
	{
		gt_line l;
		u32 i = idx.load(std::memory_order_acquire);
		l.raw = ln[i & 1].raw.load(std::memory_order_relaxed);
		l.us = ln[i & 1].us.load(std::memory_order_relaxed);
		l.mult = ln[i & 1].mult.load(std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_acquire);
		if (idx.load(std::memory_order_relaxed) == i)
			return l;
	}
}

bool plat_a9_time_us(u64* us)
{
	if (!gt)
		return false;
	gt_line l = line_get();
	u64 raw = raw_now();
	//(another thread's line may be from just after this read)
	*us = raw < l.raw ? l.us : gt_us(l, raw);
	if (*us - l.us < GT_SYNC || busy.test_and_set(std::memory_order_acquire))
		return true;
	l = line_get();
	u64 r, t;
	sample(&r, &t);
	if (t - pus >= GT_SYNC / 2 && r > praw)
	{
		l = gt_next(l, praw, pus, r, t);
		line_set(l);
		praw = r;
		pus = t;
	}
	busy.clear(std::memory_order_release);
	return true;
}

//the soc by its device tree : elsewhere something else is at that address
static bool is_cv()
{
	char b[256];
	int f = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return false;
	ssize_t n = read(f, b, sizeof(b) - 1);
	close(f);
	//(strings , a 0 after each)
	for (ssize_t i = 0; i < n; i++)
		if (!b[i])
			b[i] = ' ';
	b[n < 0 ? 0 : n] = 0;
	return strstr(b, "altr,socfpga-cyclone5") != 0;
}

bool plat_a9_timer_init()
{
	if (gt)
		return true;
	if (!is_cv())
		return false;
	int f = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	void* m = f < 0 ? MAP_FAILED : mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, f, (off_t)GT_PHYS);
	int e = errno;
	if (f >= 0)
		close(f);
	if (m == MAP_FAILED)
	{
		printf("time : the a9's timer : /dev/mem : %s , the system's clock is used (slower)\n", strerror(e));
		return false;
	}
	gt = (volatile u32*)m;
	//(linux has it on already)
	if (!(gt[GT_CTRL] & 1))
		gt[GT_CTRL] = gt[GT_CTRL] | 1;
	u64 r, t;
	sample(&praw, &pus);
	do
		sample(&r, &t);
	while (t - pus < 5000);
	u64 mhz = (r - praw + (t - pus) / 2) / (t - pus);
	if (r <= praw || mhz < GT_MIN || mhz > GT_MAX)
	{
		printf("time : the a9's timer counts %llu in %llu us , the system's clock is used (slower)\n", (unsigned long long)(r - praw), (unsigned long long)(t - pus));
		gt = 0;
		munmap(m, 0x1000);
		return false;
	}
	line_set({ r, t, ((t - pus) << 32) / (r - praw) });
	praw = r;
	pus = t;
	printf("time : the a9's global timer , %u MHz\n", (u32)mhz);
	return true;
}
#else
bool plat_a9_timer_init()
{
	return false;
}
bool plat_a9_time_us(u64*)
{
	return false;
}
#endif
