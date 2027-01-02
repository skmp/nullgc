#pragma once
#include "types.h"
#include <atomic>

//the fpga's interrupts (clipper's fences , the audio dsp's) for the emulator : mem_wc.ko sets a sticky flag here for each , in
//the interrupt (abi 3 , docs/de10/DE10.md 3.2) ; an older one makes it a signal of the emulation thread , the handler here sets
//the flag and counts , nothing else . either way AN_QUIET (aot_run.h) goes to 0 behind it . the open says which . the flag is the
//truth : who works on it takes it first , then reads what the fpga says (FENCE_DONE , the dsp's mail) , then acts :
//an interrupt after the take sets it again , one before it is in what was read . so none is lost , a take w/ nothing new
//can happen
//the module took the cause back already : IRQ_STATUS and the dsp's CLIPPER_DS_INT read 0 while a line is on , the flag says
//that there was one . several before a take are one
//gc_cfg.fpga_irq (--fpga-irq) : asked for and allowed ; a line is on only if the io can (fpga_irq_open says why not)

//what it asks for is there (the fence retired , the dsp's status) and its flag isn't , that long (the host's time) : it won't
//come . who sees that says so once and polls for the rest of the run
#define FPGA_IRQ_LOST_US 5000

struct clipper_io;

//the lines , as the io's (CLIPPER_IRQ_*)
enum
{
	FPGA_IRQ_GX,
	FPGA_IRQ_DSP,
	FPGA_IRQ_N
};

//bit a line : an interrupt since the last take . one word : what looks often tests it as a whole
extern std::atomic<u32> fpga_irq_flags;

//a line on (at init , any thread) , its flag clear . false : a line said why , the caller stays w/ the old way . it's the
//caller's io , open till the close ; gc_cfg.fpga_irq off : false , nothing said
bool fpga_irq_open(u32 line, clipper_io* io);
//any thread : no signal after it . its counts are printed
void fpga_irq_close(u32 line);
//the emulation thread's start (gc.cpp) : the signals of the lines that are on (w/o signals : the context's word is the one
//there now) come here from now on . every other thread of
//plat_thread_create has them blocked
void fpga_irq_thread();
//on , i.e. interrupts will come (it can go off in fpga_irq_thread only)
bool fpga_irq_on(u32 line);

//the flag , cleared (acquire : what the handler's thread saw before it) . a line that isn't on : false
static INLINE bool fpga_irq_pending(u32 line)
{
	return (fpga_irq_flags.load(std::memory_order_acquire) >> line & 1) != 0;
}
static INLINE bool fpga_irq_take(u32 line)
{
	return fpga_irq_pending(line) && (fpga_irq_flags.fetch_and(~(1u << line), std::memory_order_acq_rel) >> line & 1);
}
//as an interrupt would : looked at again soon (taken , but not dealt w/ yet)
void fpga_irq_raise(u32 line);
//till a flag of lines (bits) is up , not taken : true , or ns went by (the io's time) , or none of them is on : false . it
//spins , never sleeps , no register read . keep ns short (<= 1 ms) and look at what else can end the wait in between : the
//watchdog , gc_stop ; after a false the registers themselves (a level the module masked : it's unmasked here)
bool fpga_irq_wait(u32 lines, u64 ns);

//since the open : interrupts the handler saw (or that set the flag by themselves) , fpga_irq_wait's calls that had to wait and their time
struct fpga_irq_stat
{
	u32 n, waits;
	u64 wait_ns;
};
void fpga_irq_get(u32 line, fpga_irq_stat* s);

//--fpga-irq : asked -1 not given , 0 sync , 1 async . async needs the threaded , relaxed gx on clipper (or --dsp fpga
//alone , simulated) , no --test , lockstep , --frame-crc ; the default where the board is (def) . *why : asked for and not
//possible
struct gc_config;
bool fpga_irq_mode(const gc_config* c, s32 asked, bool def, bool strict, const char** why);
