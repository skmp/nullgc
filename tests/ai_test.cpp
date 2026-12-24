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

#define TICK (224 * 10125)

static void t_stream()
{
	char path[] = "/tmp/ngc_unit_aisXXXXXX";
	int fd = mkstemp(path);
	CHECK(fd >= 0);
	std::vector<u8> d(0x20000);
	//A , 16 blocks at 0x8000 : l 4096 , r -8192 . B , 8 at 0x10000 : l 512 (shift 3) , r 0x7000
	for (u32 i = 0; i < 24; i++)
	{
		u8* b = &d[i < 16 ? 0x8000 + i * 32 : 0x10000 + (i - 16) * 32];
		b[0] = b[2] = i < 16 ? 0 : 3;
		memset(b + 4, i < 16 ? 0xE1 : 0x71, 28);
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
	CHECK(cap.size() == 448 && cap_rate == 48000 && cap[0] == 4096 && cap[1] == -8192 && cap[447] == -8192);
	//the volume , left the low byte
	WriteMem32(AIR(AI_VR), 0x0040);
	run(TICK);
	CHECK(cap.size() == 896 && cap[448] == 1024 && cap[449] == 0);
	//it loops
	WriteMem32(AIR(AI_VR), 0xFFFF);
	run(TICK);
	CHECK(cap.size() == 1344 && cap[896] == 4096);
	//B follows at A's end , then the end
	di_cmd(0xE1000000, 0x10000 >> 2, 8 * 32);
	CHECK(di_cmd(0xE2020000, 0, 0) == 0x8000 >> 2);
	run(TICK * 2);
	CHECK(cap[1344] == 4096 && cap[1792] == 512 && cap[1793] == 0x7000);
	CHECK(di_cmd(0xE2020000, 0, 0) == 0x10000 >> 2);
	di_cmd(0xE1000000, 0, 0);
	CHECK(di_cmd(0xE2000000, 0, 0) == 1);
	run(TICK * 2);
	CHECK(di_cmd(0xE2000000, 0, 0) == 0);
	size_t n = cap.size();
	run(TICK * 4);
	CHECK(cap.size() == n);
	//w/ the ai dma (32 khz , l 100 r 200) : both , all of the dma's , then the dma alone
	for (u32 i = 0; i < 8; i++)
	{
		g_w16(0x4000 + i * 4, 200);
		g_w16(0x4000 + i * 4 + 2, 100);
	}
	cap.clear();
	di_cmd(0xE1000000, 0x8000 >> 2, 16 * 32);
	WriteMem32(AIR(AI_CR), AI_CR_PSTAT | AI_CR_AISFR | AI_CR_AFR);
	WriteMem32(0xCC005030, 0x4000);
	WriteMem16(0xCC005036, 0x8001);
	run(TICK * 20);
	CHECK(cap_rate == 48000 && cap.size() == 20 * 448);
	u32 bad = 0;
	for (size_t i = 16 * 448; i < cap.size(); i += 2)
		bad += cap[i] != 4096 + 100 || cap[i + 1] != -8192 + 200;
	CHECK(!bad);
	//stop now
	di_cmd(0xE1010000, 0, 0);
	CHECK(di_cmd(0xE2000000, 0, 0) == 0);
	cap.clear();
	run(121500 * 32);
	CHECK(cap_rate == 32000 && cap.size() == 512 && cap[0] == 100 && cap[1] == 200);
	WriteMem16(0xCC005036, 1);
	//PSTAT off holds it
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
	audio_sink_set(0);
	di_eject();
	unlink(path);

	//the predictors : filter 1 , 60 / 64 of the last one . full scale stays in range
	u8 b[32] = { 0x10, 0x20 };
	ais_hist h[2] = {};
	s16 o[56];
	b[4] = 0x71;
	ais_decode(b, h, o);
	CHECK(o[0] == 4096 && o[2] == 3840 && o[4] == 3600);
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
