#pragma once
#include "types.h"
#include "clipper_regs.h"
#include "gc/gx/sw/sw_gold_fmt.h"
#include "../../mister/mem_wc/mem_wc_abi.h"

//the ARM's driver for clipper-rtl-lite (COMMANDS.md 4 , 11 , 12) w/o the golden vectors : the io , the start registers ,
//the ring , the waits , SOFT_RESET . clipper.cpp's vector run (core_sim , clipper-dumpload) and nullGC's clipper backend
//(src/gc/gx/clipper/) sit on it

//the two interrupts as signals (irq_on) : crl_core's (a FENCE w/ FLAGS bit 0 , an error) , the audio dsp's
enum
{
	CLIPPER_IRQ_GX,
	CLIPPER_IRQ_DSP,
	CLIPPER_IRQ_N
};
//what mem_wc.ko is asked for (mem_wc_abi.h : line , st , st_mask , ack , ack_val ; sig , tid not set)
extern const mem_wc_irq clipper_irq_def[CLIPPER_IRQ_N];

//the core's bus : registers (byte offsets , clipper_regs.h) and ddr3 phys . clk counts core clocks (the board : the
//wall clock at --mhz) , wait lets n of them pass
struct clipper_io
{
	virtual ~clipper_io()
	{
	}
	virtual u32 rd(u32 r) = 0;
	//before any access after it , and after whatever was written to memory before it : the doorbells' , and what a read comes after
	virtual void wr(u32 r, u32 v) = 0;
	//posted : not waited for . after the wr_post and wr before it , before the next wr (same thread) ; NOT after what was written to
	//memory , and a rd after it may be there first . each one is made
	virtual void wr_post(u32 r, u32 v)
	{
		wr(r, v);
	}
	virtual void mwr(u32 pa, const void* s, u32 n) = 0;
	virtual void mrd(u32 pa, void* d, u32 n) = 0;
	//ddr3 [pa , pa + n) to write directly (aligned words or more at a time , in order : it's write combining at best) , 0 :
	//only mwr . posted : a register write (wr) after them is the barrier
	virtual void* map(u32, u32)
	{
		return 0;
	}
	virtual void wait(u32 n) = 0;
	virtual u64 clk() = 0;
	//time as the fpga has it (the sim's : its clocks)
	virtual u64 ns();
	//the core's irq (f2h_irq[1]) up , within n clocks
	virtual bool irq_wait(u32 n) = 0;
	//interrupt line (CLIPPER_IRQ_*) as signal sig of the calling thread , from now on (the board : mem_wc.ko , abi 2 ; the
	//sims : clipper_irq_sw) . each time : the cause taken back (IRQ_STATUS 3 / DSP_DMBL written , nobody else has to) , then
	//the signal . again while it's on : the caller is the thread now , unmasked (irq_arm) . false : why
	virtual bool irq_on(u32, int, char* why, u32 nwhy)
	{
		snprintf(why, nwhy, "this io has no interrupts");
		return false;
	}
	//the same w/o a signal : in the interrupt the bits are or'ed into *flag , then 0 is stored to *zero (0 : none) , a full
	//barrier before each (the board : mem_wc.ko , abi 4) . again while it's on : these words now ; irq_on and this replace
	//each other . false : why , a line that was on is as it was
	virtual bool irq_on_mem(u32, u32*, u32, u32*, char* why, u32 nwhy)
	{
		snprintf(why, nwhy, "this io has signals only");
		return false;
	}
	//no signal is made after it returned (one may be pending still) , no word written
	virtual void irq_off(u32)
	{
	}
	//unmasked again if it was masked (the thread gone , a level that never went down) , a level that is up comes at once
	virtual bool irq_arm(u32)
	{
		return false;
	}
	virtual bool irq_stat(u32, mem_wc_irq_stat*)
	{
		return false;
	}
	//in a loop that waits for a signal : a sim's clocks go on (the board's do by themselves)
	virtual void irq_spin()
	{
	}
	//a sim's lines , a bit each (clipper_irq_sw)
	virtual u32 irq_up()
	{
		return 0;
	}
	//guest ram in the window (nullGC's window mode , docs/de10/DE10.md 3.1) : the n host bytes at lo (page aligned ,
	//their contents kept) become ddr3 [pa , pa + n) , cached ; returns a write combining view of the same bytes , 0 :
	//not (why , lo as it was)
	virtual u8* gram(u8* lo, u32 pa, u32 n, char* why, u32 nwhy)
	{
		snprintf(why, nwhy, "this io has no window mode");
		return 0;
	}
	//cache maintenance of the cached view (mem_wc_abi.h : va , len , op) , in order ; false : failed (a line said why)
	virtual bool cm(const mem_wc_range*, u32)
	{
		return true;
	}
	//the core's clock moved (clipper_set_clock) : clk / wait / irq_wait count at it
	virtual void set_mhz(double)
	{
	}
	bool board = false;//crl_board's registers (0x100-0x1FC) are there
	u64 n_irq = 0;//interrupts taken
};

//mem_wc.ko's interrupts for an io w/o a kernel (the sims , the tests) , the same order : the io calls run after whatever
//may have moved the lines , under its lock (rd , wr and irq_up are called back) ; the signals go out by tgkill , the words
//(on_mem) are written by the thread that called
struct clipper_irq_sw
{
	struct
	{
		bool on, armed;
		int sig, tid;
		u32 *flag, *zero;//flag 0 : the signal
		u32 bits;
		u32 run;
		mem_wc_irq_stat s;
	} l[CLIPPER_IRQ_N] = {};
	bool in = false;
	bool on(u32 line, int sig);
	bool on_mem(u32 line, u32* flag, u32 bits, u32* zero);
	void off(u32 line);
	bool arm(u32 line);
	bool stat(u32 line, mem_wc_irq_stat* s);
	void run(clipper_io* io);
};

//the driver's state (a vector run's first part , clipper_run)
struct clipper_drv
{
	clipper_io* io;
	const char* who;//the lines' prefix
	bool fwd;//GUEST_FWD
	bool err_reset;//an error or a hang : the state printed
	bool quiet;//no hang or state lines (a caller that printed one already)
	u64 max_clk;
	u32 gtop, gsize;
	u32 nmis;//mismatches , hangs (one each)
	u32 wp, rp;//the ring's pointers as the ARM knows them
	bool pend;//commands queued since the last idle
	bool stop;//an error or a hang : the ARM stopped
	bool csync;//clipper_ask_hdmi : 15 kHz w/ composite sync
	void (*waits)();//called now and then in the waits , 0 : nothing
};

//the state's defaults (the memory map of clipper_regs.h , GUEST_FWD 0)
void clipper_drv_init(clipper_drv* d, clipper_io* io, const char* who);
//CTRL's bits but RUN and SOFT_RESET (FWD , IRQ_EN)
u32 clipper_ctrl(const clipper_drv* d);
//start (COMMANDS.md 12.1) : the registers (ring , fence , guest ram , tmem , efb) , CTRL w/o RUN , IRQ_MASK , then idle
void clipper_start(clipper_drv* d);
//STATUS.IDLE or ERROR , polled ; returns STATUS . 200 M clocks w/o : a hang (stop)
u32 clipper_wait_idle(clipper_drv* d);
//FENCE_DONE at v or past it (the difference signed) ; false : ERROR , or it stood still for 200 M clocks (stop)
bool clipper_wait_fence(clipper_drv* d, u32 v);
//what a core does w/ a list record (COMMANDS.md 5.4.2) , before anything is drawn or loaded (it writes set 0's arenas and the
//ring) : a SEGMENT of one tile , the record's triangle in another . the error it stops w/ : GV_ERR_TILE one that has them (*ed :
//ERR_DATA right too) , 0x04 one that doesn't , 0 none , CLIPPER_PROBE_* . SOFT_RESET before and after , RUN off
#define CLIPPER_PROBE_HANG 0x100//no answer
#define CLIPPER_PROBE_RST 0x101//a SOFT_RESET that never finished
u32 clipper_probe(clipper_drv* d, bool* ed);
//the prims the core takes : GV_VERSION_RECORDS , _COMPACT , _RECS , by its VERSION ; one that says 2 is asked (clipper_probe) : the
//first trial bitstreams w/ strips and lists say so too and are taken for one that says 3 . 0 : not to be started (why : what it is ,
//what to do) . on (--clipper-strips on) : a core w/o them is refused
u32 clipper_kind(clipper_drv* d, bool on, char* why, u32 n);
//--gx-prims' name for it
const char* clipper_kind_name(u32 kind);
//SOFT_RESET , then IDLE ; false if it never finishes
bool clipper_soft_reset(clipper_drv* d);
//one command into the ring (a JUMP / NOP at its end , room from RPTR) , the doorbell
void clipper_ring_cmd(clipper_drv* d, const u32* w, u32 n);
//the state line : STATUS , RPTR , WPTR , ERR_INFO , ERR_DATA , FENCE_DONE , PERF 0 , then the other PERF counters
void clipper_diag(clipper_drv* d);
//the core clock (crl_board's CLK , BOARD_REV 2 , BOARD.md 9.4) : sel 0 the base , 1 the overclock . khz : the clock's
//kHz , 0 w/o a switch (an older bitstream , the sim)
u32 clipper_clock_khz(clipper_drv* d, u32 sel);
//the clock running : 0 / 1 , -1 w/o a switch
int clipper_get_clock(clipper_drv* d);
//CLK written , the switch awaited (crl_board_lw's switching bit : crl_core was reset , so the start registers again ,
//the ring empty , RUN off) , the io's clock moved . false : no switch , or it never finished (50 ms)
bool clipper_set_clock(clipper_drv* d, u32 sel);
//the board's HDMI output (HDMI_MODE , CAPS_HDMI , BOARD.md 9.9) : CLIPPER_1080P .. , -1 : this bitstream has 1080p only
#define CLIPPER_1080P 0
#define CLIPPER_480P 1
#define CLIPPER_576P 2
#define CLIPPER_480I 3//15 kHz , CAPS_15K : 480i , or 240p by the totals
#define CLIPPER_576I 4//576i , 288p
int clipper_get_hdmi(clipper_drv* d);
//w/ a field's half lines : 480i / 240p , 576i / 288p (0 : the mode's own)
const char* clipper_hdmi_name(u32 mode, u32 vt = 0);
static INLINE bool clipper_hdmi_15k(u32 mode)
{
	return mode >= CLIPPER_480I;
}
//this bitstream has the mode
bool clipper_hdmi_can(clipper_drv* d, u32 mode);
//no signal on the HDMI out (the ADV7513 powered down , the mode 1080p behind it) till a mode is set again : how a 15 kHz run ends ,
//what comes next can't reach its display . nothing w/o CAPS_15K
void clipper_hdmi_off(clipper_drv* d);
//a mode's totals (pixels a line , lines a frame) that the board can have instead of the standard's (858 x 525 , 864 x 625) :
//480p 856 - 860 x 524 - 528 , 576p 862 - 866 x 623 - 627 . 1080p has the standard's only . 480i , 576i :
//as 480p , 576p , pixels at 13.5 MHz x half lines a field (odd : interlaced , even : 240p , 288p)
bool clipper_hdmi_total(u32 mode, u32 ht, u32 vt);
//HDMI_MODE written , nothing waited for : another mode switches (under a ms w/o a picture) , other totals of the one that runs
//are the next frame's , nothing else happens . ht 0 , or totals it can't have : the standard's
void clipper_ask_hdmi(clipper_drv* d, u32 mode, u32 ht, u32 vt);
//as well , the standard's totals , the switch awaited ; any time . false : it can't , or it never finished (50 ms)
bool clipper_set_hdmi(clipper_drv* d, u32 mode);
//how nl lines (576 at most) go on the screen : line double or not , and how many of the first ones to skip so that the
//middle is shown (*nl then what's left) . frame : both fields' lines , never doubled . 1080p : doubled up to 270 , all of
//them given to the vi (it shows the first 540) ; 480p , 576p : a line is a line , a field's (up to 288) two , 480 / 240 shown ,
//576p : all
u32 clipper_vi_fit(u32 mode, bool frame, u32* nl, bool* dbl);
//15 kHz : a picture of nl lines from pa on , st apart , on the two fields : more than a field has (288) : every other line on each ,
//else all of them on both ; more than it shows : the middle . the vi on
void clipper_vi_15k(clipper_io* io, u32 mode, u32 pa, u32 w, u32 nl, u32 st);
u64 clipper_ns();

//the board : the lightweight bridge and the ddr3 window through /dev/mem (uncached : O_SYNC) or /dev/mem_wc (mister-utils'
//mem_wc.ko , write combining) when it's there ; irq 0 , /dev/uioN (uio_pdrv_genirq on GIC 73) , /dev/mem_wc (nullGC's mem_wc.ko , abi 2 : SIGUSR1) or /dev/polly2
//(polly2-rtl's driver : SIGUSR1) , for irq_wait ; wr_post through /dev/mem_dev (abi 3) when it's there , a line says which ; mhz the core's clock . 0 if it can't (a line on stderr , clipper_hw_who's prefix)
clipper_io* clipper_hw_open(const char* irq, double mhz);
extern const char* clipper_hw_who;
//the board w/ a clipper bitstream loaded and running , w/o touching the lw bridge : a cyclone v soc , the fpga in user
//mode , gpi 0 (a MiSTer core drives its id there) , lwhps2fpga out of reset , the core released (gpo 31:30 = 10) .
//false : why
bool clipper_hw_ready(char* why, u32 n);
