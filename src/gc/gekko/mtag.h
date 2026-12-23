#pragma once
//mode tag (gc_context.mtag) : the cpu mode bits translated code is compiled against . the dynarec keys blocks by
//(pc , mtag) and checks only the bits a block used (its relmask , design 8) , so a gqr or msr[fp] change
//recompiles just the blocks that depend on it . the interpreter only keeps it up to date
//writers : msr_write / raise_exception (msr) , mtspr hid2 / gqr , fpscr_write (enables) , cpu reset .
//code that pokes msr/hid2/gqr/fpscr directly (tests) calls mtag_update() / mtag_gqr_changed() itself
#include "types.h"

#define MT_FP 0x0001	//msr[fp]
#define MT_PR 0x0002	//msr[pr]
#define MT_IR 0x0004	//msr[ir]
#define MT_DR 0x0008	//msr[dr]
#define MT_PSE 0x0010	//hid2[pse]
#define MT_LSQE 0x0020	//hid2[lsqe]
#define MT_LCE 0x0040	//hid2[lce]
#define MT_FPX0 0x0080	//fpscr ve oe ue ze xe all 0 (fp ops can't trap) and rn = 0 (round to nearest) . ni either way
#define MT_QID 0xFF00	//interned gqr0-7 set , 0 = not interned (table full) , psq must read the gqrs
#define MT_QID_SHIFT 8

//mtag from the current msr , hid2 , fpscr and gqr set id
u32 mtag_calc();
//ctx.mtag = mtag_calc()
void mtag_update();
//gqr written , interns the new set , then mtag_update
void mtag_gqr_changed();
//drops the interned gqr sets (cpu reset , a full dynarec flush) and re interns the current one
void mtag_reset();
//the gqr set behind a quant id (1..255) , 0 if not interned
const u32* mtag_qid_gqrs(u32 qid);
