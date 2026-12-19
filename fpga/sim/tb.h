#pragma once
#include "types.h"
#include "verilated.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//helpers for the per-module lockstep benches (docs/fpga/RTL.md 7) : a verilated top w/ clk / rst , one clock a tick ,
//and a small rng for inputs and back pressure . a bench drives the dut and the c model function w/ the same inputs
//and compares the bits ; random stalls on every stream must not change a bit (polly2-rtl's tb rule)
//rst is optional (a ram has none)
template<class V>
static INLINE auto tb_rst(V* v, u8 r, int) -> decltype(v->rst = r, void())
{
	v->rst = r;
}
template<class V>
static INLINE void tb_rst(V*, u8, long)
{
}

//the args a tb's context takes (+verilator+rand+reset+2 for a model built w/ --x-initial unique) , when set
static int tb_argc;
static char** tb_argv;

template<class V>
struct tb
{
	VerilatedContext* ctx;
	V* v;
	u64 clk;
	tb() : tb([](V*) {})
	{
	}
	//init : the bench's inputs at rest (valids low) before the reset , for a model w/ random initial inputs
	template<class F>
	explicit tb(F init)
	{
		ctx = new VerilatedContext;
		if (tb_argc)
			ctx->commandArgs(tb_argc, tb_argv);
		v = new V(ctx);
		init(v);
		v->clk = 0;
		tb_rst(v, 1, 0);
		v->eval();
		for (u32 i = 0; i < 4; i++)
			tick();
		tb_rst(v, 0, 0);
		v->eval();
		clk = 0;
	}
	~tb()
	{
		v->final();
		delete v;
		delete ctx;
	}
	//inputs set before , outputs sampled after : the dut's state moves one clock
	void tick()
	{
		v->clk = 1;
		v->eval();
		clk++;
		v->clk = 0;
		v->eval();
	}
};

//xorshift64*
struct tb_rng
{
	u64 s;
	explicit tb_rng(u64 seed) : s(seed * 0x9E3779B97F4A7C15ull + 1)
	{
	}
	u64 next()
	{
		s ^= s >> 12;
		s ^= s << 25;
		s ^= s >> 27;
		return s * 0x2545F4914F6CDD1Dull;
	}
	u32 u32n(u32 n)//0 .. n - 1
	{
		return (u32)((next() >> 32) % n);
	}
	bool pct(u32 p)//true p % of the time
	{
		return u32n(100) < p;
	}
};

//the common bench arguments : --iters n , --seed s , --stall p (back pressure % on every stream) , -v
struct tb_args
{
	u32 iters = 1000, seed = 1, stall = 25;
	bool verbose = false;
};
static INLINE bool tb_parse(tb_args* a, int argc, char** argv)
{
	for (int i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "-v"))
			a->verbose = true;
		else if (i + 1 < argc && !strcmp(argv[i], "--iters"))
			a->iters = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--seed"))
			a->seed = (u32)strtoul(argv[++i], 0, 0);
		else if (i + 1 < argc && !strcmp(argv[i], "--stall"))
			a->stall = (u32)strtoul(argv[++i], 0, 0);
		//+verilator+rand+reset+2 +verilator+seed+n : random initial registers (a model built w/ --x-initial unique)
		else if (!strncmp(argv[i], "+verilator+", 11))
		{
			tb_argc = argc;
			tb_argv = argv;
		}
		else
		{
			fprintf(stderr, "usage: %s [--iters n] [--seed s] [--stall pct] [-v] [+verilator+...]\n", argv[0]);
			return false;
		}
	}
	return true;
}
