#pragma once
#include "types.h"

//time reconciliation (--time-rec , after minicast's freerunning)
//video (default , always w/ the deterministic modes) : guest time is the executed cycles , nothing here runs
//audio : guest time is the wall clock's . a run of blocks still counts its cycles (mftb , the vi's position) , between two runs
//(cpu_events) the scheduler's clock is put where the wall clock is :
//  behind (the host is slower) : forward by what is missing , event by event , so each sees its own time ; it stops at the
//    first that interrupts , the guest gets that one first
//  ahead (an idle loop skipped , a fast host) : waits . an idle loop is skipped a timeslice at a time then (idle.cpp)
//so it only ever goes forward . not counted : the jit's compiling , while the audio queue is nearly full (the sound's own
//clock is the slower one then) . forward by 1/60 s at once at most ; a stall (a vblank that waits for the gx , a disc read)
//is made up over several steps , 4/60 s of it , what is missing past that is lost
//the picture locked to the guest's fields (av_clock.h , avc_q) : only whole fields may go missing . what is lost is that , and
//compiling counts : made up as a stall is , but for a field of it now and then
//
//a slow host must get somewhere : a guest whose interrupt handlers take longer than their period would only run these . so
//  no time is added while a handler runs , from the interrupt until a run ends w/ them on again
//  the rest of the guest earns it : at most TREC_X cycles are added for each it executed (and all of a long wait for the gx)
//with nothing earned time is the executed cycles , as w/ video , where the same guest gets along . the slowest host that
//keeps up runs 1 / (TREC_X + 1) of the console's cycles , below that the sound is late too
#define TREC_X 7
//looked at after that many cycles : the clock is a system call (~1 us on the a9) where its
//timer can't be mapped (plat_a9_timer.h)
#define TREC_LOOK 8192
//that far ahead it waits , till it's even
#define TREC_AHEAD 48600//100 us
#define TREC_MAX (486000000 / 60)//a step
#define TREC_KEEP (4 * TREC_MAX)

extern bool trec_on;
//set when the guest took an interrupt
extern bool trec_irq;

//the arithmetic alone , no clock , no scheduler (tests)
struct trec_clk
{
	u64 us, cyc, comp;//at the last step : the wall clock , the guest's , the time compiled so far (us)
	s64 lag;//the guest is that many cycles behind , < 0 ahead
	u64 credit;//cycles it may be put forward
	u64 q, cq;//lost by that many cycles , 0 : by any ; compiled since the last one lost for it
	//since the start
	u64 exec, lost, held;//cycles executed (skipped ones too) , not made up , us the audio queue was full
};
void trec_start(trec_clk* t, u64 us, u64 cyc, u64 comp);
//the guest ran till cyc , game of these not in a handler . the cycles to go forward by (trec_moved says how many it were)
u64 trec_step(trec_clk* t, u64 us, u64 cyc, u64 comp, u64 game, bool full);
void trec_moved(trec_clk* t, u64 n);

//--time-rec / --fps-target as asked for -> cfg . det : a deterministic mode . *why : what was asked for doesn't go
struct gc_config;
void trec_mode(gc_config* c, bool audio, u32 fps, bool det, const char** why);
//cpu reset , takes gc_cfg.time_rec_audio
void trec_reset();
//cpu thread , between runs
void trec_look();
//the clock (cycles) - the guest's time , as they should be : moves only w/ what is lost . false : not started
bool trec_off(u64* o);
//the rest of --speed-log's line , dt us since the last
void trec_log(u64 dt);

//the clock and the sleep , the tests have their own
extern u64 (*trec_time)();
extern void (*trec_sleep)(u32 us);
