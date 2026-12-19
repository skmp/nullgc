//the dut (fpga/rtl/pe/crl_tpe.sv) under verilator : one clock a tick , commands pushed through the valid / ready handshake ,
//the store port read back after END
#include "sim.h"
#include "Vcrl_tpe.h"
#include "verilated.h"

struct dut
{
	VerilatedContext* ctx;
	Vcrl_tpe* v;
	u64 clk;
	u64 ops[16];
	u32 n_st;
	u32 st[2049];
	bool last;
};

static void tick(dut* d)
{
	d->v->clk = 1;
	d->v->eval();
	d->clk++;
	if (d->v->st_v)
	{
		if (d->v->st_last)
			d->last = true;
		if (d->n_st < 2049)
			d->st[d->n_st++] = d->v->st_d;
	}
	d->v->clk = 0;
	d->v->eval();
}

dut* dut_new()
{
	dut* d = new dut();
	d->ctx = new VerilatedContext;
	d->v = new Vcrl_tpe(d->ctx);
	d->v->clk = 0;
	d->v->rst = 1;
	d->v->cmd_v = 0;
	d->v->eval();
	for (u32 i = 0; i < 4; i++)
		tick(d);
	d->v->rst = 0;
	d->v->eval();
	d->clk = 0;
	return d;
}

void dut_free(dut* d)
{
	d->v->final();
	delete d->v;
	delete d->ctx;
	delete d;
}

void dut_push(dut* d, const dut_cmd* c)
{
	d->v->cmd_v = 1;
	for (u32 i = 0; i < 3; i++)
		d->v->cmd[i] = c->w[i];
	d->v->eval();
	while (!d->v->cmd_rdy)
	{
		tick(d);
		d->v->eval();
	}
	tick(d);
	d->v->cmd_v = 0;
	d->v->eval();
	d->ops[c->w[2] >> 28]++;
}

u32 dut_store(dut* d, u32* c, u32* z)
{
	d->n_st = 0;
	d->last = false;
	dut_cmd e = dut_op(OP_END);
	dut_push(d, &e);
	for (u32 i = 0; i < 10000 && !d->last; i++)
		tick(d);
	if (!d->last || d->n_st != 2049)
		return ~0u;
	memcpy(c, d->st, 4096);
	memcpy(z, d->st + 1024, 4096);
	return d->st[2048];
}

u64 dut_clocks(const dut* d)
{
	return d->clk;
}

u64 dut_ops(const dut* d, u32 op)
{
	return d->ops[op & 15];
}

dut_cmd dut_px(u32 k, const u8* c, u32 z, u32 f, bool pez)
{
	dut_cmd o = dut_op(OP_PX);
	dut_set(&o, 0, 10, k);
	dut_set(&o, 10, 32, (u32)c[0] | (u32)c[1] << 8 | (u32)c[2] << 16 | (u32)c[3] << 24);
	dut_set(&o, 42, 24, z);
	dut_set(&o, 66, 9, f);
	dut_set(&o, 75, 1, pez);
	return o;
}

dut_cmd dut_zisp(u32 k, u32 z, u32 func, bool upd, bool z16)
{
	dut_cmd o = dut_op(OP_ZISP);
	dut_set(&o, 0, 10, k);
	dut_set(&o, 10, 24, z);
	dut_set(&o, 34, 3, func);
	dut_set(&o, 37, 1, upd);
	dut_set(&o, 38, 1, z16);
	return o;
}
