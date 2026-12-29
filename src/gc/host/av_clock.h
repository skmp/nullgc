#pragma once
#include "types.h"
#include "platform/plat.h"

//the board's sound clock as the clock of the guest's time : the 48 khz frames its FPGA has sent (AUD_CNT) are the time , a guest
//second is 48000 of them . it is what plays the sound , and the picture's clock comes from the same crystal , so what
//is held at real time by it (time_rec , the limit's pacing) makes just the sound that is played and just the fields that are shown
//a read of the counter goes over the bridge , and it moves every 20.8 us : it is read every AVC_LOOK , host time (the a9's
//timer) fills in between . that one is only steered : where the counter says it is off (not anywhere within the
//counter's step) it runs a little faster or slower , it neither jumps nor goes back
//a counter that stands still or jumps isn't one : the host's time alone from there on , at the rate it had (said once)
#define AVC_LOOK 10000//us
//a guest's cycles in a 48 khz frame , in a us
#define AVC_FRAME (486000000 / 48000)
#define AVC_CYC 486

//the arithmetic alone (tests)
struct avc_clk
{
	u64 h0, t0;//the line : host us -> our time , us / 65536
	s64 rate, slope;//ours a host us , 1 << 32 : the same . rate : as learned , slope : w/ what is to be made up
	u64 n, n0, b0, hn;//frames counted (64 bits) , the first and our time there , the host's us at the last good look
	u32 bad;//looks in a row that don't fit
	bool dead;
	u64 looks, late;//(late : the host was away in the middle of one , it only counts the frames)
};
void avc_start(avc_clk* k, u64 h, u32 cnt);
//our time at host us h , us / 65536
u64 avc_at(const avc_clk* k, u64 h);
//the counter read between host us h1 and h2
void avc_read(avc_clk* k, u64 h1, u32 cnt, u64 h2);
//when the counter got to cnt (within +- 2^31 of the last look) , us / 65536
u64 avc_when(const avc_clk* k, u32 cnt);

//the board's , cpu thread . open : time_rec's and the sound's clock are it from here on
void avc_open(u32 (*cnt)());
void avc_close();
extern bool avc_on;
//the counter is good (not : the host's time went on)
bool avc_good();
u64 avc_us();
//in guest cycles , avc_us * 486 ; a counter value's (a frame's middle)
u64 avc_cyc();
u64 avc_cnt_cyc(u32 cnt);
//host's against ours , ppb (--speed-log)
s32 avc_ppb();

//the picture is locked to the guest's fields (cb_sync.h) : time that is given up (a slow host) goes by that many cycles , so
//the fields stay where they are against the screen's . 0 : by any
extern u64 avc_q;
//--speed-log's line of it , 0 : none
extern void (*avc_log_hook)();
//host time (tests)
extern u64 (*avc_host)();
