#pragma once
//a quick order and registers for a straight piece of neon , for a cortex a9 : list scheduling w/ a model of the pipe as its clock , many times w/
//other weights , then moves of single insns . no heap , no floats , no exceptions : for a jit's thread
//the input is made to be filled from a list of nodes : a value is an index (nir : node * 2 + result) , an op's class and times come from a
//table by op , a tied operand is in rw (its register is the result's) , what has to be in registers one behind the other is a group
#include "types.h"
#define QS_OPS 1024
#define QS_VALS 768
#define QS_ARM 48//values that aren't neon's : core registers (they are given) , slots of the stack , memory
#define QS_DEPS 8192
#define QS_GRPS 64
#define QS_U 10//cycles are tenths
enum
{
	QC_FP,
	QC_MLA,
	QC_INT,
	QC_SH,
	QC_MULL,
	QC_TRN,
	QC_DUP,
	QC_LD,
	QC_ST,
	QC_ARM
};
struct qs_op
{
	u8 c, iss, lat, st, nw, nr, nrw;
	u16 v[12];
};//v : written , read , tied
struct qs_in
{
	u32 nv, ng, no;
	u8 sz[QS_VALS], low[QS_VALS];
	u8 gn[QS_GRPS], gl[QS_GRPS];//gl : its values are written by more than one op (a list of a store) , 0 : by one (a vldm)
	u16 g[QS_GRPS][8];
	qs_op op[QS_OPS];
};
struct qs_par
{
	u32 lists, moves, seed;
	u8 to[4];//(xk_back's) so many values at once before the first order , the rest on the stack , 0 , 255 : as they are . each one there is tried
};
struct qs_out
{
	u16 ord[QS_OPS];
	u8 reg[QS_VALS];
	s32 cyc, first;
	u32 fit, lists, moves;
};//first : of the first list that fits , fit : lists that did
struct qs_work;
extern const u32 qs_work_size;
//false : no order found that fits the registers
bool qs_run(const qs_in* in, const qs_par* p, qs_out* o, qs_work* w);
