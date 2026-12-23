//what the translated code costs (developers) , A32 . NGC_JIT_PROF=file : every block emitted goes there as it is made ,
//its host words each w/ the H row , the guest insn and the ir block they come from ; perf's samples (-k CLOCK_MONOTONIC)
//join it by address and time . NGC_JIT_PROF_CNT=1 : a counter at the head of each ir block too (it slows the code :
//another run than the one that is timed) , the counts follow at the end . tools/jit_prof.py reads both
#pragma once
#include "nir.h"

struct jblock;
struct jp_tag
{
	u16 op, gi;//H row , JP_* ; the guest insn (index in the region)
	u8 blk, cold;
	u16 x;//ldctx / stctx the slot , gblk / gchg the guest block's insns , evcalls the M op
};
enum : u16
{
	JP_TAIL = 0xFFFF,//rt's (timeout tails , records)
	JP_CNT = 0xFFFE//the counter's own code
};
extern bool jp_on, jp_cnt;
void jp_init();
void jp_term();
//around the emission of f : begin , the words [l0 , l1) (bytes) of node id's , the block it became
void jp_begin();
void jp_node(const nfn& f, u32 id, u32 blk, u32 l0, u32 l1, bool cold);
void jp_mark(u32 op, u32 blk, u32 l0, u32 l1);
//the address of ir block blk's counter , 0 : none left
u32* jp_counter(u32 blk);
void jp_end(const nfn& f, const jblock& j);
