//ai : AISCNT rate (computed from the clock) , play/stop , SCRESET , AIIT match -> AIINT -> pi ,
//AIINTVLD hold , w1c , rate bits
#include "unit.h"
#include "gc/gc.h"
#include "gc/sched.h"
#include "gc/pi/pi.h"
#include "gc/ai/ai.h"
#include "gc/ai/ai_stream.h"
#include "gc/di/di.h"
#include "gc/host/audio_out.h"
#include "gc/mem/gmem.h"
#include "gc/mem/mem.h"
#include <unistd.h>
#include <vector>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define AIR(o) (0xCC006C00 + (o))

static void run(u64 n)
{
	u64 t = sched_now() + n;
	while (sched_next <= t)
	{
		if (sched_next > sched_cyc)
			sched_cyc = sched_next;
		sched_run_due();
	}
	sched_cyc = t;
	sched_run_due();
}

static u32 cnt()
{
	return ReadMem32(AIR(AI_SCNT));
}

static void t_counter()
{
	gc_reset(0x80003100);
	CHECK(ReadMem32(AIR(AI_CR)) == 0);
	CHECK(ai_dma_rate() == 48000 && ai_stream_rate() == 32000);
	//stopped : no count
	run(1000000);
	CHECK(cnt() == 0);
	//48 khz : 10125 cycles a sample
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_SCRESET);
	CHECK(ReadMem32(AIR(AI_CR)) == (AI_CR_PSTAT | AI_CR_AISFR));
	run(10125 * 100 - 1);
	CHECK(cnt() == 99);
	run(1);
	CHECK(cnt() == 100);
	//other cr writes keep the phase
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_AIINTMSK);
	run(10125 * 100);
	CHECK(cnt() == 200);
	//writes to the counter are ignored
	WriteMem32(AIR(AI_SCNT), 5);
	CHECK(cnt() == 200);
	//stop holds it
	WriteMem32(AIR(AI_CR), AI_CR_AISFR);
	run(10125 * 100);
	CHECK(cnt() == 200);
	//32 khz : 15187.5 cycles a sample
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_SCRESET);
	CHECK(cnt() == 0);
	CHECK(ai_stream_rate() == 32000);
	run(30375 - 1);
	CHECK(cnt() == 1);
	run(1);
	CHECK(cnt() == 2);
	run(15187 * 1000);
	CHECK(cnt() == 1001 || cnt() == 1002);
	//volume
	WriteMem32(AIR(AI_VR), 0x12345678);
	CHECK(ReadMem32(AIR(AI_VR)) == 0x5678);
	WriteMem32(AIR(AI_CR), AI_CR_AFR);
	CHECK(ai_dma_rate() == 32000);
}

static void t_aiit()
{
	gc_reset(0x80003100);
	WriteMem32(0xCC003004, PI_INT_AI);
	WriteMem32(AIR(AI_IT), 50);
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_SCRESET | AI_CR_AIINTMSK);
	run(10125 * 50 - 1);
	CHECK(!(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT));
	CHECK(pi_irq_active() == 0);
	run(1);
	CHECK(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT);
	CHECK(pi_irq_active() == PI_INT_AI);
	//narrow write elsewhere does not ack it
	WriteMem8(AIR(AI_CR + 2), 0);
	CHECK(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT);
	//w1c
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_AIINTMSK | AI_CR_AIINT);
	CHECK(!(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT));
	CHECK(pi_irq_active() == 0);
	//the match is a step onto AIIT : setting AIIT to the current count does nothing until it wraps
	WriteMem32(AIR(AI_IT), cnt());
	run(10125 * 10);
	CHECK(!(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT));
	//masked : status , no line
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR);
	WriteMem32(AIR(AI_IT), cnt() + 3);
	run(10125 * 4);
	CHECK(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT);
	CHECK(pi_irq_active() == 0);
	//AIINTVLD : AIINT holds , matches are ignored
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_AIINT | AI_CR_AIINTVLD | AI_CR_AIINTMSK);
	WriteMem32(AIR(AI_IT), cnt() + 3);
	run(10125 * 4);
	CHECK(!(ReadMem32(AIR(AI_CR)) & AI_CR_AIINT));
	WriteMem32(0xCC003004, 0);
}

//dvd streaming audio : a disc w/ two tracks of flat blocks
static std::vector<s16> cap;
static u32 cap_rate;
static void cap_sink(const s16* lr, u32 frames, u32 rate)
{
	cap.insert(cap.end(), lr, lr + frames * 2);
	cap_rate = rate;
}

static u32 di_cmd(u32 c0, u32 c1, u32 c2)
{
	WriteMem32(0xCC006008, c0);
	WriteMem32(0xCC00600C, c1);
	WriteMem32(0xCC006010, c2);
	WriteMem32(0xCC00601C, DI_CR_TSTART);
	while (ReadMem32(0xCC00601C) & DI_CR_TSTART)
		run(1000);
	return ReadMem32(0xCC006020);
}

#define TICK (224 * 10125ull)
//silence ahead of a track w/o an ai dma
#define LEAD 768

//all frames of [a , b) are l , r
static bool flat(size_t a, size_t b, s16 l, s16 r)
{
	for (size_t i = a; i < b; i++)
		if (i * 2 + 1 >= cap.size() || cap[i * 2] != l || cap[i * 2 + 1] != r)
			return false;
	return true;
}

static void dma_flat(s16 l, s16 r)
{
	for (u32 i = 0; i < 8; i++)
	{
		g_w16(0x4000 + i * 4, (u16)r);
		g_w16(0x4000 + i * 4 + 2, (u16)l);
	}
}

static void t_stream()
{
	char path[] = "/tmp/ngc_unit_aisXXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	std::vector<u8> d(0x20000);
	//A , 16 blocks at 0x8000 : l 4096 , r -8192 . B , 8 at 0x10000 : l 512 (shift 3) , r 0x7000
	//C , 0x18000 .. 0x20000 : A's blocks
	for (u32 i = 0; i < 24 + 1024; i++)
	{
		bool isb = i >= 16 && i < 24;
		u8* b = &d[i < 16 ? 0x8000 + i * 32 : isb ? 0x10000 + (i - 16) * 32
		                                          : 0x18000 + (i - 24) * 32];
		b[0] = b[2] = isb ? 3 : 0;
		memset(b + 4, isb ? 0x71 : 0xE1, 28);
	}
	CHECK(write(fd, d.data(), d.size()) == (ssize_t)d.size());
	close(fd);
	gc_reset(0x80003100);
	CHECK(di_insert(path));
	audio_sink_set(cap_sink);
	cap.clear();
	WriteMem32(0xCC003024, 7);
	WriteMem32(AIR(AI_VR), 0xFFFF);
	CHECK(di_cmd(0xE2000000, 0, 0) == 0);
	//stopped until PSTAT
	di_cmd(0xE1000000, 0x8000 >> 2, 16 * 32);
	CHECK(di_cmd(0xE2000000, 0, 0) == 1);
	CHECK(di_cmd(0xE2010000, 0, 0) == 0x8000 >> 2);
	CHECK(di_cmd(0xE2020000, 0, 0) == 0x8000 >> 2);
	CHECK(di_cmd(0xE2030000, 0, 0) == 16 * 32);
	run(TICK * 4);
	CHECK(cap.empty());
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR);
	run(TICK);
	//the volume , left the low byte
	WriteMem32(AIR(AI_VR), 0x0040);
	run(TICK);
	//it loops ; B follows at A's end , then the end
	WriteMem32(AIR(AI_VR), 0xFFFF);
	run(TICK);
	di_cmd(0xE1000000, 0x10000 >> 2, 8 * 32);
	CHECK(di_cmd(0xE2020000, 0, 0) == 0x8000 >> 2);
	run(TICK * 2);
	CHECK(di_cmd(0xE2020000, 0, 0) == 0x10000 >> 2);
	di_cmd(0xE1000000, 0, 0);
	CHECK(di_cmd(0xE2000000, 0, 0) == 1);
	run(TICK * 2);
	CHECK(di_cmd(0xE2000000, 0, 0) == 0);
	CHECK(cap_rate == 48000 && flat(0, LEAD, 0, 0));
	CHECK(flat(LEAD, LEAD + 224, 4096, -8192) && flat(LEAD + 224, LEAD + 448, 1024, 0));
	CHECK(flat(LEAD + 448, LEAD + 896, 4096, -8192) && flat(LEAD + 896, LEAD + 1120, 512, 0x7000));
	//(the tick that finds the end is silent) , nothing after
	CHECK(flat(LEAD + 1120, LEAD + 1344, 0, 0) && cap.size() == (LEAD + 1344) * 2);
	run(TICK * 4);
	CHECK(cap.size() == (LEAD + 1344) * 2);

	//w/ the ai dma , both rates of both : its sound has no hole and is as long as the time , over starts and stops
	WriteMem32(0xCC005030, 0x4000);
	for (u32 m = 0; m < 4; m++)
	{
		u32 cr = (m & 1 ? AI_CR_AISFR : 0) | (m & 2 ? AI_CR_AFR : 0);
		WriteMem32(AIR(AI_CR), cr);
		dma_flat(100, 200);
		cap.clear();
		WriteMem16(0xCC005036, 0x8001);
		u64 t = sched_now();
		run(TICK * 8);
		for (u32 i = 0; i < 10; i++)
		{
			di_cmd(0xE1000000, 0x8000 >> 2, 16 * 32);
			WriteMem32(AIR(AI_CR), cr | AI_CR_PSTAT);
			run(TICK * 20);
			di_cmd(0xE1010000, 0, 0);
			CHECK(di_cmd(0xE2000000, 0, 0) == 0);
			run(TICK * 20);
		}
		u32 bad = 0, both = 0;
		//(the first ones are on the way up from 0)
		for (size_t i = 2; i < cap.size(); i += 2)
		{
			bool a = cap[i] == 100 && cap[i + 1] == 200, b = cap[i] >= 100 && cap[i] <= 4196 && cap[i + 1] <= 200;
			bad += !a && !b;
			both += cap[i] == 4196 && cap[i + 1] == -7992;
		}
		CHECK(!bad);
		CHECK(both > 10 * 224 * 19 && both < 10 * 224 * 21 * 3 / 2);
		s64 dt = (s64)((sched_now() - t) / 10125) - (s64)(cap.size() / 2);
		CHECK(dt >= 0 && dt <= 384);
		CHECK(cap_rate == 48000);
		WriteMem16(0xCC005036, 1);
	}
	//a long track over a 32 khz dma : no drift , no gap in it
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_AFR);
	WriteMem16(0xCC005036, 0x8001);
	di_cmd(0xE1000000, 0x8000 >> 2, 16 * 32);
	run(TICK * 10);
	u32 bad = 0;
	for (u32 i = 0; i < 100; i++)
	{
		cap.clear();
		run((u64)TICK * 200);
		for (size_t k = 0; k < cap.size(); k += 2)
			bad += cap[k] != 4196 || cap[k + 1] != -7992;
	}
	CHECK(!bad);
	WriteMem16(0xCC005036, 1);
	di_cmd(0xE1010000, 0, 0);

	//PSTAT off holds it
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR);
	di_cmd(0xE1000000, 0x8000 >> 2, 16 * 32);
	run(TICK);
	WriteMem32(AIR(AI_CR), AI_CR_AISFR);
	cap.clear();
	run(TICK * 8);
	CHECK(cap.empty() && di_cmd(0xE2000000, 0, 0) == 1);
	//the drive's reset stops it
	WriteMem32(0xCC003024, 3);
	WriteMem32(0xCC003024, 7);
	CHECK(di_cmd(0xE2000000, 0, 0) == 0);

	//where it is stays inside the track (32 kb , up to the next 32 kb)
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR);
	di_cmd(0xE1000000, 0x18000 >> 2, 0x8000);
	bad = 0;
	for (u32 i = 0; i < 1000; i++)
	{
		run(TICK / 4);
		bad += di_cmd(0xE2010000, 0, 0) != 0x18000 >> 2;
	}
	CHECK(!bad);
	//no such command , past the disc (a queued one too) : errors , the track goes on
	di_cmd(0xE1020000, 0x8000 >> 2, 16 * 32);
	CHECK(di_cmd(0xE0000000, 0, 0) == DI_ERR_AUDIO);
	di_cmd(0xE1000000, 0x3FFFFFFF, 0x40);
	CHECK(di_cmd(0xE0000000, 0, 0) == DI_ERR_LBA);
	run(TICK * 200);
	CHECK(di_cmd(0xE2020000, 0, 0) == 0x18000 >> 2);
	audio_sink_set(0);
	di_eject();
	di_cmd(0xE1000000, 0x8000 >> 2, 16 * 32);
	CHECK((di_cmd(0xE0000000, 0, 0) & 0xFFFFFF) == DI_ERR_NO_MEDIA);
	CHECK(di_cmd(0xE2000000, 0, 0) == 0);
	unlink(path);

	//the predictors : filter 1 , 60 / 64 of the last one . full scale stays in range
	u8 b[32] = { 0x10, 0x20 };
	ais_hist h[2] = {};
	s16 o[56];
	b[4] = 0x71;
	ais_decode(b, h, o);
	CHECK(o[0] == 4096 && o[2] == 3840 && o[4] == 3600 && o[12] == 2780);
	CHECK(o[1] == 28672 && o[3] == 32767);
	memset(b + 4, 0x77, 28);
	for (u32 i = 0; i < 4; i++)
		ais_decode(b, h, o);
	CHECK(o[54] == 32767 && o[55] == 32767);
}

static int ai_tests()
{
	fails = 0;
	t_counter();
	t_aiit();
	t_stream();
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(ai, ai_tests);
