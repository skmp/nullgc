#pragma once
//vertex kernels made at run time (docs/dynarec/VERTEX-KERNELS.md) : the back end , nir -> code , and the table of them
#include "xk_gen.h"
#include "xk_sched.h"
#include "gc/jit/cbuf.h"

//---- the back end (xk_back.cpp) : a region of nir_vec.h's rows -> qs_in -> order and registers -> bytes . no heap , host independent
struct xk_bres
{
	const char* why;//xk_back false : it can't yet (no registers , more ops than the scheduler takes) , a constant string
	u32 ins;//of a round
	s32 cyc;//of a round , the model's , tenths
	u32 spills, copies;
};
struct xk_bw;//its memory
extern const u32 xk_bw_size;
//a whole kernel (xk_fn) from c.len on : the frame , the loop , the pointers' moves . f : then has the order it's in and the
//registers (P_RA , nir_dump) . false : r->why , nothing in c . what is wrong (an invalid region , a register w/ another value in
//it , no encoding , c full) stops here , loudly (xk_die)
bool xk_back(nfn& f, const qs_par* p, cbuf& c, xk_bres* r, xk_bw* w);
//tests : not 0 , a fault (which one) goes into the plan in front of its check
extern u32 xk_fault;
//says what , the region too (0 : none) , and stops
[[noreturn]] void xk_die(const nfn* f, const char* fmt, ...) NGC_PRINTF(2, 3);

//---- key -> code (xk_make.cpp) , who ever makes one : the maker , the file's builder , tests
struct xk_mem;//what it needs : an arena , the region , the back end's
xk_mem* xk_mem_new();//0 : no memory
void xk_mem_free(xk_mem* m);
extern const qs_par xk_par_run, xk_par_file;//how long it looks for an order : while it runs , for a file

//---- the table (xk_run.cpp) , all of it the gx thread's but the making
#define XK_ENTS 256//types , for as long as the xf is there (xf_init .. xf_term : a reset leaves them , nothing in a kernel is of the state)
#define XK_CODE (1 << 20)//bytes of all kernels (2 KB each , about) , the file's first
#define XK_ROOM 16384//one can take that many
enum : u8
{
	XKS_WAIT,//for the maker , or it is at it
	XKS_OK,
	XKS_CANT//why
};
struct xk_ent
{
	xk_key key;
	xk_fn* fn;//0 : not yet (__atomic , release : after it all of the rest here is there)
	u8 st;//XKS_* , the same way , after fn
	bool file;//from the .ngcaot , there before the first draw
	const char* why;
	u32 np, kb;//its constants
	xk_pc pc[XK_PCS];
	u32 bytes, us;
	xk_bres r;
	alignas(64) u64 vtx[2];//vertices drawn w/ it , w/ today's kernels (the gx thread's ; the maker looks who has the most of the latter)
};
enum : u8
{
	XKM_OFF,//no kernels
	XKM_ON,
	XKM_SYNC//tests : xk_get makes it before it returns
};
extern u8 xk_mode;//before xf_init
bool xk_mode_by(const char* v);//--gx-kernels , false : no such value
//the generator and the back end : code to c (its first byte is at c.len 0) , the constants to e , false : e->why . c.at is in no byte of it :
//a kernel runs wherever it is copied to (64 aligned)
bool xk_make_as(xk_ent* e, cbuf& c, const qs_par* p, xk_mem* m);
typedef bool xk_make_fn(xk_ent* e, cbuf& c);
xk_make_fn xk_make;//.. as the table's maker does , w/ its memory
extern xk_make_fn* xk_by;//tests : another maker , 0 : none
bool xk_init();//false : no memory , a file's kernels that aren't right , said why
void xk_term();//nobody draws any more . the kernel that's being made is dropped , xk_log
//key's entry , a new one is to be made . 0 : off , no room (counted) . for the entry's life : until xk_term
xk_ent* xk_get(const xk_key* k);
static INLINE xk_fn* xk_ready(const xk_ent* e)
{
	return e ? __atomic_load_n(&e->fn, __ATOMIC_ACQUIRE) : 0;
}
static INLINE u32 xk_state(const xk_ent* e)
{
	return __atomic_load_n(&e->st, __ATOMIC_ACQUIRE);
}
//bytes of a piece , XKC_*
u32 xk_pc_size(u32 k);
//what was made , how long it took , each type that has no kernel : its name , why , its vertices . then a line for the config of each one made (NGC_AOT_RUN)
void xk_log();

//---- the making in idle time (docs/dynarec/VERTEX-KERNELS.md 5.1 ; the maker's side : xk_poll.h)
//who waits runs a piece of it , any thread , one at a time (the other one gets false and waits as ever)
extern u32 xk_todo;//types that wait to be made (__atomic)
static INLINE bool xk_work()
{
	return __builtin_expect(__atomic_load_n(&xk_todo, __ATOMIC_RELAXED) != 0, 0);
}
//the maker goes on until w(p) is false (asked at each xk_poll : true , the caller still waits) or nothing is left . false : it
//didn't run (nothing to do , the other thread has it) . w is called on the maker's stack , in the caller's thread
typedef bool xk_wait_fn(void* p);
bool xk_idle(xk_wait_fn* w, void* p);
//once a field , a thread that may lose XK_SHARE us : what xk_idle did less than that since the last one is done now
#define XK_SHARE 250
void xk_field();

//---- kernels in a file (xk_file.cpp , docs/dynarec/AOT-FILE.md 1.5) : the section VERT of a .ngcaot , nothing here knows the rest of it
//head , n records in the config's order , their xk_pc one behind the other , zeros up to 64 , the code . little endian
struct xkf_head
{
	char id[4];//"XKRN"
	u32 n, npc;
	u32 code;//bytes
};
struct xkf_rec
{
	xk_key key;
	u32 at, len;//its code , 64 aligned from where that begins . len 0 : there can't be one for it , it stays on today's kernels
	u32 pc;//the first of its np
	u16 np, kb;
	s32 cyc;//(xk_bres , for the log)
	u16 ins, spills;
	u32 sum;//of all of it (0 here) , its constants and its code : the ones that were made together
};
static_assert(sizeof(xkf_head) == 16 && sizeof(xkf_rec) == 192 && sizeof(xk_pc) == 4, "the file's records");
#define XKF_TYPES 192//at most : the table has room for others too
#define XKF_CODE (XK_CODE / 4 * 3)
u32 xk_file_cap(u32 n);//bytes xk_file_make wants for n types
//all of the section for the n keys to o , its bytes . 0 : err . said : each one when it's done (st , why , us)
typedef void xk_said_fn(void* p, u32 i, const xk_ent* e);
u32 xk_file_make(const xk_key* k, u32 n, u8* o, xk_said_fn* said, void* p, char* err, u32 cap);
//everything about it that can be seen , a key and its constants' places too . false : err . p 4 aligned
bool xk_file_check(const u8* p, u32 n, char* err, u32 cap);
//before xf_init : these are in the table from the start . p stays the caller's , and there until xf_term . 0 0 : none
void xk_file_use(const u8* p, u32 n);
//type i of a checked one to e (not fn) , its code
const u8* xk_file_get(const u8* p, u32 i, xk_ent* e);
