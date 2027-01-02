#pragma once
#include "types.h"
#include "gx_types.h"

//gx backend : consumes screen space triangles + bp state , runs the bp operations (efb copy/clear ,
//tmem preload , tlut load , texture invalidate) in stream order , answers the cpu efb aperture
//backend agnostic on purpose : no host gpu objects in here , the efb (fb) and tmem/texture cache (tc)
//are the backend's own (webgpu : unified storage buffers , mister : sdram) , textures are found from
//the bp regs in the snapshot (BP_TX_* , BP_PRELOAD_* , BP_TLUT_*) and guest ram
//
//threads : every call but peek/poke comes from the gx thread (or the cpu thread w/ --gx-inline) ,
//in command stream order , a draw may also come from the cpu thread in gx_sync() (the gx side idle) .
//peek/poke come from the cpu thread after gx_sync() , the gx side is idle then
//
//state : st is the live bp register file (gx_bp) , only valid during the call , a backend that defers work copies it .
//at a draw the same st->seq as at an earlier one : all registers as far as they count are as they were (written and back to what
//they were is no change) . what doesn't count : where a map that isn't preloaded has its cache in tmem (bits 0-14 of IMAGE1 and
//IMAGE2) , these may differ then
struct gx_rs;
//--xf-fast on neon : records of triangles straight from the xf (xf/xf_dir.h) , w/o gx_tri , for a backend that takes the
//clipper's prim records (docs/fpga/COMMANDS.md 5.4)
struct gx_psink
{
	const gx_rs* rs;//the draw's
	u32* w;//the next record goes here , in order , room for one of any size
	u32 hdr;//its state header's offset
	//the record at w (nw words , its first two : the pixels x0 | y0 << 16 , x1 | y1 << 16) is there ; w and hdr of the next one
	void (*put)(gx_psink* s, u32 nw, u32 p0, u32 p1);
	bool cont;//the caller's , after pbegin : the draw had records before (it comes in pieces , a pbegin .. pend each)
};

//the same for compact prims (setup/compact.h , COMMANDS.md 5.4.1 ; xf/xc.h) : the caller lays out the arena's words itself (prims on
//16 bytes , vertices on 8 , any order) and puts the prims in the tile lists
//a tile's references : the next one goes to p , e the end of its last chunk
struct gx_tlist
{
	u32 *p, *e, *w;
	u32 cap;
};
#define GX_CS_ROOM 2304//words between two puts , at most
struct gx_csink
{
	u32 st;//the state header's offset , as in a prim's word 1
	u32 at;//words in the segment's prim arena (even)
	u32* w;//the next ones go here (its place in a 32 byte line is at's)
	gx_tlist* tl;
	u32 atm, cl;//words , chunks the arenas hold / have left
	u32 seg;//another number : another segment , the vertices so far are gone
	//room for n words and r references (every one may start a chunk) , closes the segment if there isn't (gx_cs_room)
	void (*room)(gx_csink* s, u32 n, u32 r);
	//n words at w are there , w/ np prims (triangles that are drawn , in records of 8 too) and nr references ; w moves
	void (*put)(gx_csink* s, u32 n, u32 np, u32 nr);
	void (*chunk)(gx_csink* s, gx_tlist* l);
	bool cont;//as gx_psink's
	bool recs;//records of 8 triangles , their references (COMMANDS.md 5.4.2)
};
static INLINE void gx_cs_room(gx_csink* s, u32 n, u32 r)
{
	if (__builtin_expect(s->at + n > s->atm || r > s->cl, 0))
		s->room(s, n, r);
}
//the prim at word o in tile t's list
static INLINE void gx_cs_ref(gx_csink* s, u32 t, u32 o)
{
	gx_tlist* l = &s->tl[t];
	if (__builtin_expect(l->p == l->e, 0))
		s->chunk(s, l);
	*l->p++ = o;
}

struct gx_backend
{
	const char* name;
	bool (*init)();
	void (*reset)();//gc_reset , the efb/tmem contents are cleared
	void (*term)();

	//n triangles , all drawn w/ the state in st
	void (*draw)(const gx_snap* st, const gx_tri* t, u32 n);

	//a bp write that is an operation , st already has it stored
	//BP_COPY (efb -> xfb / texture , clear) , BP_PRELOAD , BP_TLUT_LOAD , BP_TEX_INVAL
	void (*op)(const gx_snap* st, u32 reg);

	//draw done / token : everything submitted before must be done (or at least ordered before anything
	//the cpu can observe : efb copies in guest ram , peek) when this returns , the pe irq follows
	void (*sync)();

	//cpu efb aperture , x 0-1023 , y 0-1023 , z : the z buffer instead of color
	//color values are argb8 (pe alpha read mode , PE_CFG) , z 24 bit
	u32 (*peek)(u32 x, u32 y, bool z);
	void (*poke)(u32 x, u32 y, bool z, u32 v);

	//pe bounding box (gx_bbox.cpp has the rule) : the backend widens it w/ the pixels it counts
	//set : BP_BBOX0 (i 0 : left , right) / BP_BBOX1 (1 : top , bottom) , in stream order (after the draws before)
	//get : left right top bottom , cpu thread after gx_sync , as peek
	void (*bbox_set)(u32 i, u32 lo, u32 hi);
	void (*bbox_get)(u16 v[4]);

	//triangles as records (0 : only draw()) , the ones queued for draw() are there already (gx_tri_flush) . pbegin : before a
	//draw's first one , 0 : nothing is drawn w/ this state (then no pend) ; pend : after its last
	gx_psink* (*pbegin)(const gx_snap* st);
	void (*pend)();
	//or as compact prims , nt | nc << 4 : their texcoords and colors , flags : SUC_QO ; pend after the last one too
	gx_csink* (*cbegin)(const gx_snap* st, u32 cnt, u32 flags);

	bool nodraw;//draws end at the cp : their vertices are stepped over , no loader , no xf

	//sync's work done later (--fpga-irq async : while fpga_irq_on(FPGA_IRQ_GX) , gx_fifo.cpp) , 0 : only sync()
	//fence : as sync w/o the wait , the number of the fence behind everything so far (+ 1 each , it wraps ; the last one's
	//again when nothing came since) , irq : an interrupt when it retires
	u32 (*fence)(bool irq);
	//cpu thread , the gx side idle : commands behind the last fence , or that one w/o an interrupt : one more w/ it ; false : none
	bool (*fence_rest)(u32* v);
	//the last one that retired , any thread , never waits (nor for the gx thread)
	u32 (*fence_done)();
	//any thread : waits for fence v . an error , a hang : recovered , every fence so far counts as retired
	void (*fence_wait)(u32 v);
	//the same look w/o the wait , now and then from a loop that waits for an interrupt
	void (*fence_watch)();
};

//the backends , gc_cfg.gx_backend picks one (--gx-backend name) , default sw
extern gx_backend gx_be_null;//the xf runs , its triangles are dropped
extern gx_backend gx_be_nodraw;
extern gx_backend gx_be_sw;
extern gx_backend gx_be_clipper;//clipper/ : clipper-rtl-lite , the de10-nano's fpga (--clipper-io)
#ifdef NGC_GX_WEBGPU
extern gx_backend gx_be_webgpu;//webgpu/
extern gx_backend gx_be_cmp;//sw+webgpu
#endif

//the active one , set by gx_init
extern gx_backend* gx_be;
//a backend hit a host error it can't recover from (webgpu : uncaptured error , device lost) , message printed ,
//emulation goes on but the output is suspect : the headless run exits w/ 3
extern bool gx_be_failed;
