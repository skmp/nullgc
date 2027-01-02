#pragma once
#include "types.h"
#include "gx_stream.h"

//consumer <-> command processor (gx_fifo.cpp / gx_cp.cpp) , internal

//a window of command bytes at the read position : [0 , avail) are there ,
//a command (or vertex) may only start below lim (breakpoint) , pos/base/top : ring in guest ram
//(a display list is a ring that doesn't wrap)
struct gx_src
{
	u32 pos;//physical address of byte 0
	u32 base;//ring [base , top)
	u32 top;
	u32 avail;
	u32 lim;
	bool dl;//display list : no nested calls
	bool nt;//there are notes (gx_note_any)
	u32 lap;//+ an address of the ring : its key (gx_note.h)
};

//biggest command/vertex read through the bounce buffer (load xf 16 words : 69 , vertex : 129)
#define GX_BOUNCE 256
//rings smaller than this never block the producer (a command could be bigger than the room left)
#define RING_MIN_BLOCK 256

//stream over bytes [off , off+n) , false if they aren't all there
bool gx_src_get(gx_src* s, u32 off, u32 n, gx_stream* out);
//bytes from off readable in place (before the ring end) , <= avail - off
u32 gx_src_contig(gx_src* s, u32 off);

//runs one command , or the next run of vertices of the draw in progress
//returns the bytes consumed , 0 : the command isn't all there yet (nothing consumed)
u32 gx_cp_exec(gx_src* s);
//a draw has started and still waits for vertices
bool gx_cp_draw_pending();
//pi fifo reset : drops the draw in progress (consumer parked)
void gx_cp_abort();
