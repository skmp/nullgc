#pragma once
#include "mdl.h"

//verilator bench (docs/fpga/SIM.md) : the dut (fpga/rtl/pe/crl_tpe.sv : command fifo , tile buffer clear / fill / store ,
//pe) driven through its op stream . sim_dut.cpp wraps the verilated model , sim_main.cpp runs golden vectors through
//the c model w/ the dut as its tile buffer and pe , sim_fuzz.cpp drives the dut w/ random ops vs the model's pe

//ops (crl_tpe.sv) , a 96 bit command : w[0] bits 0-31 , w[1] 32-63 , w[2] 64-95 , op in bits 92-95
enum
{
	OP_NOP,
	OP_BEGIN,
	OP_FILL,
	OP_BP,
	OP_WMASK,
	OP_ZISP,
	OP_PX,
	OP_END
};

struct dut_cmd
{
	u32 w[3];
};
//field setter : bits [lo , lo + n) , n <= 32
static INLINE void dut_set(dut_cmd* c, u32 lo, u32 n, u32 v)
{
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		if (v >> i & 1)
			c->w[b >> 5] |= 1u << (b & 31);
	}
}
static INLINE dut_cmd dut_op(u32 op)
{
	dut_cmd c = { { 0, 0, op << 28 } };
	return c;
}

struct dut;
dut* dut_new();
void dut_free(dut* d);
void dut_push(dut* d, const dut_cmd* c);
//END : the tile back (1024 colour , 1024 z) , returns the status (bit 0 colour written , bit 1 z written)
u32 dut_store(dut* d, u32* c, u32* z);
u64 dut_clocks(const dut* d);
u64 dut_ops(const dut* d, u32 op);

//one pixel / depth op as the dut takes them
dut_cmd dut_px(u32 k, const u8* c, u32 z, u32 f, bool pez);
dut_cmd dut_zisp(u32 k, u32 z, u32 func, bool upd, bool z16);

//sim_fuzz.cpp , returns the failures
u32 sim_fuzz(dut* d, u32 iters, u32 seed, bool verbose);
