#pragma once
//the side that runs native code (docs/dynarec/AOT-FILE.md) : what is here is there with NGC_AOT_RUN alone too , w/o the analyser and
//the ir's sizes (nothing of aot.h)
#include "types.h"

struct an_regs//what the stub an_c is called by saves
{
	u32 r[16];
	u32 psr, fpscr;
	u64 d[32];
};
//time is up : runs what is due ; true : out to the dispatcher (an interrupt , a stop) . the tests have their own
extern bool (*an_time)();
enum : u32//why a slice's end came to C , the first of these that is so
{
	ANLW_EVENT,//one is due , or the sound's next look ..
	ANLW_IDLE,//an idle loop
	ANLW_WANT,//a stop , code written to
	ANLW_IRQ,//an interrupt , or somebody has or may soon have one (AN_QUIET)
	ANLW_PIPE,
	ANLW_REST,
	ANLW_COUNT
};
struct an_stat
{
	u64 time, exits, frames, slots, nocode, twice, late;//twice : a slot two frames wrote on one way out (a wrong map) , late : an_late.s
	u64 saves;//words of guest saves written on the way out
	u64 deep;//.. seen on one way out , at most
	u64 why[ANLW_COUNT];//of time
};
extern an_stat an_st;

//---- words of the context ---- of its spr array , no spr uses them
//lets a function look whether the host stack has room (a32_stk)
#define AN_SP_LIM spr[2]
//gmem_fast , a copy : gmem.cpp writes both , once more behind gc_reset
#define AN_FAST spr[3]
//who goes on without the dispatcher (ANT_GO , an_go) : 4 words , aot_run's
#define AN_GO spr[4]
//how fN is there (LT_* , aot_late.h) , a byte each
#define AN_LATE spr[32]
//side blocks' spills , 8 doubles
#define AN_SIDE spr[40]
//the time for a32_rdtime , by aot_clk_out : aot_dcref less a tick's cycle ; the decrementer and the time base (2 words , low first) as
//of that tick
#define AN_TCYC spr[63]
#define AN_TDEC spr[64]
#define AN_TTB spr[65]
//aot_dcref , 2 words
#define AN_DCREF spr[57]
//the scheduler's sched_slice , sched_free , 2 words each
#define AN_SSLICE spr[CTX_SSLICE]
#define AN_SFREE spr[CTX_SFREE]
//slices ANT_TIME booked by itself , a count
#define AN_SLICES spr[59]
//1 : AN_SFREE is an event's time (a slice may be cut there) , 0 : of something C looks at behind a slice
#define AN_SEVENT spr[56]
//1 : no other thread and no device has something for the guest's interrupts (gx_poll_irq found nothing left , --gx-sync relaxed) . who
//has says so : an_busy
#define AN_QUIET spr[60]
//where gmem_code is
#define AN_GCODE spr[61]
//another thread wants the cpu loop for something that is no interrupt (a stop , code written to) : an_want . taken back by an_c , that looks
//for both then . (AN_DCREF to here are one line of 32 bytes , AN_TCYC to AN_SSLICE the next : what ANT_TIME needs)
#define AN_WANT spr[62]
struct an_go//as ANT_GO loads them
{
	u32 mtag;//in this mode
	u32 lo, n;//guest code [lo , lo + n)
	u32 tab;//its host address by word , 0 : the dispatcher knows
};
void an_busy();//any thread , a signal's handler too , behind what it is about
void an_idle();//gx_poll_irq , before it looks
void an_want();//as an_busy , there may be no context yet
#define LT_N 14//f0 .. f13 : those a call may change . the others are stored (by the callee's stfd) more often than they are left
enum
{
	LT_F64,
	LT_PAIR,//ps0 , ps1
	LT_ONE//both are the first
};

//---- what the code calls ---- (aot_ccall.cpp)
//f32s in the context -> f64s : before C looks at it
void an_late();
//the ones in C , by themselves : linked code calls them , no site , nothing of the context is looked at . 0 : not done
u32 aot_hcpy(u32 d, u32 s, u32 n);
u32 aot_hset(u32 d, u32 v, u32 n);
//what an_ccall may call (aot_cfn.def) , by name in the file
enum : u8
{
	ACC_P,
	ACC_X,
	ACC_T,
	ACC_S
};
enum
{
#define AN_CFN(n, c) ACF_##n,
#include "aot_cfn.def"
#undef AN_CFN
	ACF_COUNT
};
struct an_cfn
{
	const char* name;
	void (*fn)();
	u8 cls;//ACC_*
};
extern const an_cfn an_cfns[ACF_COUNT];
const an_cfn* an_cfn_find(const char* name);//0 : none
#define AN_LEFT 0x80000000u//a T function's r1 : it leaves , scyc npc are the context's

//---- the clock ---- the guest cycle is aot_dcref - r10 while the code runs
#define aot_dcref (*(u64*)&gc_ctx()->AN_DCREF)
//out of scyc and snext : r10 for a place w/ rem cycles charged and not run , sets aot_dcref
s32 aot_clk_out(s32 rem);
//the cycles the look at the time has charged whose bl returns to p , by its code (it isn't a site's record : ANT_TIME finds them so) :
//the r10 -= n in front of the bl , or of the branch to the cold tail it is in ; none : 0
u32 an_charged(const u8* p);

//---- the dispatcher ---- (aot_run.cpp , AOT-FILE.md 6 , 7)
struct aot_mod;
//a file for the program that is about to start : its code into the tcb , relocated , the tables . armed later , at its entry pc .
//m stays until aot_stop . false : err
bool aot_start(const aot_mod* m, char* err, u32 cap);
void aot_stop();//.. gone
bool aot_say();//what it counted , after a run . false : it never ran , or it was stopped (exit code 3)
bool aot_armed();
bool aot_arm(bool look);//now . look : the program in ram has to be the file's
const u8* aot_image();
u32 aot_image_at(uintptr_t pc);//host address pc as an offset in the image , all ones : no code of it . signal safe
struct aot_pcs;
const aot_pcs* aot_pieces();//its cold area
#define AOT_SIDE_MIN (1u << 20)//bytes for side entries there have to be (or for all) , unless --aot-side-room says less
void aot_disarm();//a reset : until the entry pc comes again
extern u8 aot_act;//1 : there is one , 2 : armed
bool aot_place(u32 pc, u32 mtag);
//the jit ends a region in front of pc and never links to it (0 w/o one)
static INLINE bool aot_stop_at(u32 pc, u32 mtag)
{
	return aot_act && aot_place(pc, mtag);
}
//the jit makes code of insn w at pc , or the interpreter does it : one that isn't the program's may call any of its functions w/ anything
void aot_other(u32 pc, u32 w);
static INLINE void aot_seen(u32 pc, u32 w)
{
	if (aot_act == 2)
		aot_other(pc, w);
}
bool aot_takes(u32 pc);//.. and the dispatcher would go in there now : no handler runs , nor was it just left there w/ nothing done
enum : u32
{
	AOW_PC,//a pc that isn't native , or an unknown place
	AOW_TIME,
	AOW_EXC,//an exception was taken , or the mode changed
	AOW_ROOM,//the host's stack is used up
	AOW_MISS//a function that isn't here
};
//what lr an_c finds , off af_info.back : a function is back , a jump by a side block (ANT_GO) . 0 : a jump to what isn't here
#define AN_BACK_RET 16
#define AN_BACK_GO 20
extern bool an_on;//(tests) false : each time by the dispatcher
//in at ctx.pc and out again , the context whole . 0 : no way in there , nothing ran ; 1 : *why
u32 aot_run(u32* why);
//who else ran , for the counts
enum : u32
{
	AOJ_HANDLER,//in the jit : an interrupt handler
	AOJ_FP,//.. msr[fp] is off
	AOJ_MODE,//.. another mode
	AOJ_REST,//.. no way in
	AOJ_INT,//a guest block by the interpreter
	AOJ_COUNT
};
//how its code was left
enum : u32
{
	AOL_CALL,
	AOL_PTR,
	AOL_RET,
	AOL_EXIT,
	AOL_TIME,
	AOL_EXC,
	AOL_ROOM,
	AOL_COUNT
};
//since aot_start
struct aot_counts
{
	u64 in[2], out[AOL_COUNT];//in : at a function , at a place
	u64 cyc, nofp, fpon;//guest cycles in there , entered w/ msr[fp] off : w/o a float in it , by --aot-fp-on
	u64 again, noplace;//left where it was entered w/ nothing done , back from an interrupt to no place
	u64 jn[AOJ_COUNT], jc[AOJ_COUNT];//the others , their cycles
	u64 faults, met;//accesses that weren't ram : by a fault (the first time) , by their stub and C
	u64 ocyc, oshut;//other code than the program's : since when , ways in that are nobody's since
	u64 pfirst, pcs, pbytes, pns, pmax;//side entries on their first use , what was loaded for them , how long that took
};
extern aot_counts aot_n;
u32 aot_jit_kind();
void aot_jit_ran(u32 kind, u64 cyc);
//ram [pa , pa + len) may have other code now : it is the same or this stops (who : icbi , ..)
void aot_code_changed(u32 pa, u32 len, const char* who);
//its code's pages are looked at (again behind each rt_flush)
void aot_mark();
void aot_back(u32 pc);//an rfi to there , counted when it has no way in
u32 aot_crc_w(u32 crc, u32 w);
u32 aot_text_crc(u32 lo, u32 bytes);//of ram , as af_text has it

//---- faults ---- (4)
struct aot_flt_at
{
	u32 gpc;
	s32 rem;
	u8 pos;//the gpr w/ the pipe's position , 0xFF none
	u8 go;
	bool ord;
	u8 w[8];//(ord) the k-th word the guest reads
	u8 said;//it has to be ram (AFS_* , aot_file.h)
};
//the record of the access at host address pc , 0 : none . signal safe
const aot_flt_at* aot_fault_at(uintptr_t pc);
//the handler's : 0 it isn't the aot's code , else where to go on . a place w/o a record : says so and is the end
uintptr_t aot_on_fault(uintptr_t pc, uintptr_t addr);
//from the fault stub , frame its save area (an_regs) : where to go on
uintptr_t aot_c_fault(u8* frame);
//from an access' stub (aot_patch.h) , ret its call's return address
void aot_c_met(u8* frame, uintptr_t ret);
extern u32 aot_met_max;//(tests) stubs there is room for
//an access that has to be ram (said : why) went to ea , its pc is the context's : the end (aot_ccall.cpp)
[[noreturn]] void aot_said_ram(u32 ea, u32 said);
extern void (*aot_wrong_fn)(const char* t);//(tests) gets what is said and doesn't come back

//---- the way out ----
struct af_fn;
struct af_hs;
struct af_hst;
//a word of the guest's stack a restore will load : a frame further up may know a newer value
struct an_hole
{
	s32 at;//from r1 in the first frame
	u8 slot;
	u64 v;
};
//what the frames so far have said : slots written , those that are some frame's own (a bit each) , the words that wait for one
struct an_out
{
	u64 w[2], own[2];
	an_hole* hole;
	u32 n, cap;
	bool on;//r1 is known (r1 : the first frame's) , else the context has it
	s32 sp;//this frame's , from there
	u32 r1;
};
//map e (aot_file.h , 0 : none) to the context , registers and frame as R and sp say , o : of the frames below . h : where the function
//is w/ its saves hs
void an_store(const u32* e, const an_regs& R, const u8* sp, const af_fn& f, u32 ret, an_out* o, const af_hst* h, const af_hs* hs);
#define AN_STK 4096//bytes off r1 a way in reads at most
const u8* an_stk(u32 a);//ANT_STK's
void an_note(u32 pos, u32 passes, u32 pass, u32 rest);//a32_ntopen's , the pipe's position in a register
u32 an_c(an_regs* R);//the stub's : 0 on in the code , else the dispatcher's sp
