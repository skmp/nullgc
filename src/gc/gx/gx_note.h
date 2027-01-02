#pragma once
#include "types.h"
#include "gc/gc_context.h"

//notes : a copy loop of the guest (a number from a list , base + number * size , the bytes there into the gather pipe) tells the
//gx thread the numbers it has loaded anyway . in one run of such a loop the same number is the same bytes , so a list draw's equal
//vertices needn't be looked for in its bytes (xf/xc_list.h) . beside the fifo : no byte , pointer or fill level of it changes , and
//who knows nothing of notes is right w/o them . a missing note costs time , a wrong one would be a wrong picture
//
//---- a note
//in a ring of its own (gx_nt.b , w and r count bytes ever used / given back , both threads') : a gx_note , then max numbers of 16
//bits , together a multiple of 16 bytes , never across the ring's end (a gx_note w/ pass 0 : goes on at the ring's start)
//  key   the place in the fifo of pass 0's first byte : its physical address | the fifo's lap << NT_LAP , a lap is one way round
//        the cp's ring . later in the fifo : a higher key (modulo 2^32)
//  pass  bytes a pass writes , all passes the same , [key + i * pass , + pass) is pass i's
//  rest  a bit for each 4 bytes of a pass , from its first on : not (or not all) by the number , the gx thread compares these . 0 :
//        the number says it all . what's the same in all passes of this run (a register from outside of the loop) is by the number
//  n     passes that hold , max at the start
//  ix[i] pass i's number , NT_NONE till it is stored (and for good if somebody else wrote the pass's bytes)
//
//---- who may note
//a loop that in each pass loads one number of 16 bits or less from a list (only its low 16 bits are stored : a wider one isn't
//for a note) , has base and size from outside , writes pass bytes (4 .. NT_PASS) to the pipe on every way through it and stores
//nowhere else . how often it goes round is known in front : at most NT_MAX , less than NT_MIN isn't worth it (the gx thread
//doesn't look for short draws' notes , strips have few vertices twice and are short : no note for them either)
//
//---- the cpu thread's side , in this order
//1  before the loop's first byte : ix = gx_note_open(gp_fill , passes , pass , rest) . 0 : no note now (nobody reads them , no
//   room , the pipe goes elsewhere) , the loop must not store then
//2  in pass i : ix[i] = the number , anywhere before the pass's bytes can be published (the pass's look at gp_lim , or whatever
//   else may send bursts) , after the event head if there is one in the loop . a plain store , no barrier
//3  nothing at the end of a loop that went round as often as it said (more than it did : those have no number) . one that can
//   leave early : gx_note_end(gp_fill) before anything else is written to the pipe
//4  who leaves it in the middle or lets anything else run there (an event , an exit , a slow access , the jit goes on w/ it) :
//   gp_settle w/ gp_fill right does it , else gx_note_end . too few passes is never wrong , so an old gp_fill isn't either . the
//   loop doesn't store any more then : other guest code may have run , a device may have written what it copies
//aot code (gc/aot/aot_note.cpp) goes by NT_CTX : where the next number goes , 0 : nowhere . gx_note_loop sets it , each pass stores
//there and moves it on , the loop's end and gx_note_end make it 0 : who gets into such a loop from elsewhere stores nothing
//(the jit , the interpreter : no notes)
//
//---- the order in memory
//cpu : key , pass , rest , max , n , NT_NONE in all of ix ; dmb ; w . then ix[i] , no barrier : the bytes of pass i are published by a store
//      to the cp's wptr w/ a dmb in front (gx_fifo_written_n , s_gpb) , that is the one for ix[i] and for a lower n too
//gx  : wptr w/ acquire (gx_drain_run) , then it may read ix[i] of each pass whose bytes are all before that wptr , and n : n only
//      counts when it was read after the wptr that let in the bytes it is asked for , so it's read again for each piece of a
//      draw . w w/ acquire : the notes before it are whole (walking over them needs no wptr)
//      r w/ release once it won't look at the bytes before it again
//cpu : r w/ acquire , then it may write over what is before r + NT_SIZE
//
//---- when a note is used
//a list draw's vertices (triangles , quads , from the fifo , not from a display list) start at key , their size is pass , each
//number there (gx_note_take) . the next pieces of the draw and draws go on where the last ended . anything else : the search
//a note is dropped when the gx thread asks for a place behind it , when it goes round the ring , and all of them when the cp's
//config or pointers change , at a fifo reset , when the pipe moves w/ bytes of a note in it (gx_note_unsent) . a pass across the
//ring's end is still its note's , the ones after it aren't
//the cpu's place and the cp's have to be the same fifo (on) , one the cpu waits for room in (RING_MIN_BLOCK) : looked at whenever
//the pipe's place changes (gx_note_pos)

#define NT_SIZE 16384//bytes , 2^n
#define NT_MAX 3072//passes of a note
#define NT_MIN 12
#define NT_PASS 128
#define NT_NONE 0xFFFFu
#define NT_LAP 25//(ram is less than that)

struct gx_note
{
	u32 key;
	u32 rest;
	u16 n;
	u16 max;
	u16 pass;
	u16 rsvd;
};
static_assert(sizeof(gx_note) == 16, "gx_note");

struct gx_notes
{
	//the cpu thread writes these
	alignas(64) u32 w;
	u32 on;//the pipe writes the cp's fifo
	u32 k;//+ gp_fill : the key of the pipe's place
	u32 lap;//<< NT_LAP
	gx_note* last;//the one that may still be written , 0 : none
	u32 made;
	u32 tkey;//the last one made : its key , the bytes of its passes that hold
	u32 tlen;
	//the gx thread these
	alignas(64) u32 r;
	u32 rlap;
	u32 wr;//w as it was last seen
	gx_note* cur;//where the last ones were taken
	u32 at;//.. passes of it , the key behind them
	u32 next;
	u32 salt;
	u32 used;//vertices w/ a number
	//
	alignas(64) u8 b[NT_SIZE];
};
extern gx_notes gx_nt;

//the cpu thread's
u16* gx_note_open(u32 fill, u32 passes, u32 pass, u32 rest);
void gx_note_end(u32 fill);
#define NT_CTX spr[CTX_NOTE]
void gx_note_loop(u32 fill, u32 passes, u32 pass, u32 rest);//open , for who goes by NT_CTX
void gx_note_put(u16 x);//.. a pass's store (irint)
//the pipe's place , or which fifo it is , may be another one (mem.cpp , after each change but a full burst's that stays in the ring)
void gx_note_pos();
//behind a gp_settle : a note has bytes the pipe still holds . who drops them or sends them elsewhere parks the gx thread and resets
//the notes (wpar_write , the pi's wptr) : others would come to their place
bool gx_note_unsent();
//the gx thread is parked : none is left , both are in the same lap
void gx_note_reset();

//the gx thread's . the numbers of n vertices of sz bytes from key on , w/ the note's own bits above them (the same word : the same
//bytes) , false : not for all of them . rest : | the notes' rest
bool gx_note_take(u32 key, u32 n, u32 sz, u32* o, u32* rest);
//round the ring
void gx_note_lap();
//the key of the vertices xf_piece_raw and xf_join get , 0 : not from the fifo
extern u32 gx_nt_key;
#if NGC_GX_REC
//gxreplay : hears of all that is asked for
extern void (*gx_note_spy)(u32 key, u32 n, u32 sz);
#define NT_SPY (gx_note_spy != 0)
#else
#define NT_SPY false
#endif
//behind a load of wptr : a note may be there for the bytes before it . none (the jit , no such loop) : no draw looks for one
static INLINE bool gx_note_any()
{
	return __atomic_load_n(&gx_nt.w, __ATOMIC_RELAXED) != gx_nt.r || NT_SPY;
}
