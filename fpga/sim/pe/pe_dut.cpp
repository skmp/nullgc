//crl_pe4 (fpga/rtl/pe/crl_pe4.sv , docs/fpga/RTL.md 6.8) behind crl_sim's op api (sim.h) : the golden vector flow
//(sim_main.cpp) and the op fuzz (sim_fuzz.cpp) drive it unchanged , through its own ports .
//  BEGIN , FILL  a BEGIN tile command on the other buffer (the plane clears) , the FILL words written w/ tb_* (a beat
//                of 4 pixels a clock) , then an eot word and a SWAP : the tile is the render tile
//  BP , WMASK    the state port : each new state goes to the next of the 4 slots (a copy of the last one , then the
//                changed words) , so quads in flight keep theirs
//  ZISP          the isp's depth test through the z port (zb the render buffer) , as isp_hsr would do it : wait for
//                the late-z drain (pez_rn == the PEZ prims sent) , read the 4x2 block , test in c , write the pixel
//                w/ its mask bit
//  PX            pixels of one quad (same quad , pez , fog factor , state ; a pixel not in it yet) make one quad word ,
//                a PEZ quad a prim (lp)
//  END           an eot word , SWAP , then the tile read back w/ tb_* (TB_LAT 2) and the dirty bits
//random gaps on the input (NGC_PE_STALL % , default 25) ; the summary prints the clocks , quads and stalls , and what
//the quads would wait back to back (a quad a clock offered , 5 clocks between quads on one pixel : RTL.md 6.8)
#include "sim.h"
#include "Vcrl_pe4.h"
#include "verilated.h"
#include <stdlib.h>

struct dut
{
	VerilatedContext* ctx;
	Vcrl_pe4* v;
	u64 clk, ops[16], quads, waits;
	u32 pez_sent;
	//back to back : the clock each pixel's last quad left A , this tile's quads , the clock the next one leaves
	u64 b2b_px[1024], b2b_t, b2b_q, b2b_w;
	u32 rs, stall;
	//state : the shadow of the pe group , the slot in use , a new slot being written
	u32 bp[5], wm, slot;
	bool st_new;
	//the tile : loading (BEGIN seen , FILL words) , an eot owed before the next SWAP
	bool loading, wc, wz, cc, cz, need_eot;
	u32 lc[1024], lz[1024];
	//the quad being collected
	bool qv, qpez;
	u32 qx, qr, qm, qf, qc[4], qz[4];
};

static const u8 pe_regs[5] = { BP_ZMODE, BP_BLEND, BP_CONST_ALPHA, BP_PE_CTRL, BP_FOG_COLOR };

static u32 rnd(dut* d)
{
	d->rs ^= d->rs << 13;
	d->rs ^= d->rs >> 17;
	d->rs ^= d->rs << 5;
	return d->rs;
}

static void tick(dut* d)
{
	d->v->clk = 1;
	d->v->eval();
	d->clk++;
	d->v->clk = 0;
	d->v->eval();
}

//bits [lo , lo + n) of a verilated wide port
template<class W>
static void wset(W& w, u32 lo, u32 n, u32 v)
{
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		if (v >> i & 1)
			w[b >> 5] |= 1u << (b & 31);
		else
			w[b >> 5] &= ~(1u << (b & 31));
	}
}
template<class W>
static u32 wget(const W& w, u32 lo, u32 n)
{
	u32 r = 0;
	for (u32 i = 0; i < n; i++)
	{
		u32 b = lo + i;
		r |= (w[b >> 5] >> (b & 31) & 1) << i;
	}
	return r;
}

dut* dut_new()
{
	dut* d = new dut();
	d->ctx = new VerilatedContext;
	d->v = new Vcrl_pe4(d->ctx);
	const char* e = getenv("NGC_PE_STALL");
	d->stall = e ? (u32)atoi(e) : 25;
	d->rs = 0x1234567u;
	d->v->clk = 0;
	d->v->rst = 1;
	d->v->eval();
	for (u32 i = 0; i < 4; i++)
		tick(d);
	d->v->rst = 0;
	d->v->eval();
	d->clk = 0;
	d->slot = 0;
	d->st_new = false;
	return d;
}

void dut_free(dut* d)
{
	if (d->quads)
	{
		printf("pe_dut: %llu clocks , %llu quads , %llu clocks a quad waited (a pixel in flight)\n", (unsigned long long)d->clk,
		       (unsigned long long)d->quads, (unsigned long long)d->waits);
		printf("pe_dut: back to back : %llu quads in %llu clocks , %llu waited (%.2f %%)\n", (unsigned long long)d->b2b_q,
		       (unsigned long long)d->b2b_t, (unsigned long long)d->b2b_w, d->b2b_t ? 100.0 * d->b2b_w / d->b2b_t : 0.0);
	}
	d->v->final();
	delete d->v;
	delete d->ctx;
	delete d;
}

static void bp_write(dut* d, u32 h, u32 w)
{
	d->v->bp_v = 1;
	d->v->bp_h = h;
	d->v->bp_slot = d->slot;
	d->v->bp_d = w;
	d->v->st_wmask = w & 0xFFFFFF;
	tick(d);
	d->v->bp_v = 0;
	d->v->bp_h = 0;
}

//a quad word on the input , random gaps before it
static void push_quad(dut* d, u32 qx, u32 r, u32 m, const u32* c, const u32* z, u32 f, bool pez, bool eot)
{
	//back to back : the quad leaves A 5 clocks after the last quad on any of its pixels (written at the end of D)
	u64 t = d->b2b_t;
	for (u32 i = 0; i < 4; i++)
		if (m >> i & 1)
		{
			u64 l = d->b2b_px[(r * 2 + (i >> 1)) * 32 + qx * 2 + (i & 1)];
			if (l && l + 4 > t)
				t = l + 4;
		}
	d->b2b_w += t - d->b2b_t;
	for (u32 i = 0; i < 4; i++)
		if (m >> i & 1)
			d->b2b_px[(r * 2 + (i >> 1)) * 32 + qx * 2 + (i & 1)] = t + 1;
	d->b2b_t = t + 1;
	d->b2b_q++;
	if (d->stall && rnd(d) % 100 < d->stall)
		for (u32 n = 1 + rnd(d) % 3; n; n--)
			tick(d);
	Vcrl_pe4* v = d->v;
	v->in_v = 1;
	v->in_prim = 0;
	v->in_slot = d->slot;
	v->in_qx = qx;
	v->in_r = r;
	v->in_m = m;
	for (u32 i = 0; i < 4; i++)
	{
		wset(v->in_c, 32 * i, 32, c[i]);
		wset(v->in_z, 24 * i, 24, z[i]);
	}
	v->in_f = f;
	v->in_pez = pez;
	v->in_lp = pez;
	v->in_eot = eot;
	d->pez_sent += pez;
	v->eval();
	while (!v->in_rdy)
	{
		tick(d);
		d->waits++;
	}
	tick(d);
	v->in_v = 0;
	v->eval();
	d->quads++;
}

static void flush_quad(dut* d)
{
	if (!d->qv)
		return;
	push_quad(d, d->qx, d->qr, d->qm, d->qc, d->qz, d->qf, d->qpez, false);
	d->qv = false;
}

static void tile_cmd(dut* d, bool swap)
{
	Vcrl_pe4* v = d->v;
	v->tc_v = 1;
	v->tc_swap = swap;
	v->tc_cc = !swap && d->cc;
	v->tc_zc = !swap && d->cz;
	v->eval();
	while (!v->tc_rdy)
		tick(d);
	tick(d);
	v->tc_v = 0;
	v->eval();
}

//an eot word if the render tile hasn't had one , then SWAP
static void swap(dut* d)
{
	if (d->need_eot)
	{
		u32 z[4] = {}, c[4] = {};
		push_quad(d, 0, 0, 0, c, z, 0, false, true);
		d->quads--;
	}
	tile_cmd(d, true);
	d->need_eot = true;
	memset(d->b2b_px, 0, sizeof(d->b2b_px));
}

//the FILL words (the planes not cleared) through tb_* , then the tile becomes the render tile
static void finish_load(dut* d)
{
	if (!d->loading)
		return;
	Vcrl_pe4* v = d->v;
	while (v->busy)
		tick(d);
	for (u32 p = 0; p < 2; p++)
	{
		if (!(p ? d->wz : d->wc))
			continue;
		const u32* w = p ? d->lz : d->lc;
		for (u32 a = 0; a < 256; a++)
		{
			v->tb_we = 1;
			v->tb_z = p;
			v->tb_a = a;
			for (u32 j = 0; j < 4; j++)
				wset(v->tb_wd, 32 * j, 32, w[a * 4 + j]);
			tick(d);
		}
		v->tb_we = 0;
	}
	v->eval();
	d->loading = false;
	swap(d);
}

void dut_push(dut* d, const dut_cmd* c)
{
	u32 op = c->w[2] >> 28;
	d->ops[op]++;
	Vcrl_pe4* v = d->v;
	switch (op)
	{
	case OP_BEGIN:
		finish_load(d);
		flush_quad(d);
		d->cc = c->w[1] >> 16 & 1;
		d->cz = c->w[1] >> 17 & 1;
		v->tc_cv = c->w[0] & 0xFFFFFF;
		v->tc_zv = (c->w[0] >> 24 | c->w[1] << 8) & 0xFFFFFF;
		tile_cmd(d, false);
		d->loading = true;
		d->wc = d->wz = false;
		break;
	case OP_FILL: {
		u32 k = c->w[0] & 1023;
		if (c->w[0] >> 10 & 1)
		{
			d->lc[k] = c->w[0] >> 12 | (c->w[1] & 15) << 20;
			d->wc = true;
		}
		if (c->w[0] >> 11 & 1)
		{
			d->lz[k] = c->w[1] >> 4 & 0xFFFFFF;
			d->wz = true;
		}
		break;
	}
	case OP_BP:
	case OP_WMASK: {
		finish_load(d);
		flush_quad(d);
		u32 r = c->w[0] >> 24, i = 0;
		if (op == OP_BP)
		{
			while (i < 5 && pe_regs[i] != r)
				i++;
			if (i == 5)
			{
				//not a pe register : the dut ignores it
				bp_write(d, 0, c->w[0]);
				break;
			}
		}
		if (!d->st_new)
		{
			//a new slot , w/ the last state
			d->slot = (d->slot + 1) & 3;
			for (u32 j = 0; j < 5; j++)
				bp_write(d, 0, (u32)pe_regs[j] << 24 | d->bp[j]);
			bp_write(d, 1, d->wm);
			d->st_new = true;
		}
		if (op == OP_BP)
		{
			d->bp[i] = c->w[0] & 0xFFFFFF;
			bp_write(d, 0, c->w[0]);
		}
		else
		{
			d->wm = c->w[0] & 0xFFFFFF;
			bp_write(d, 1, d->wm);
		}
		break;
	}
	case OP_ZISP: {
		finish_load(d);
		flush_quad(d);
		u32 k = c->w[0] & 1023, x = k & 31, y = k >> 5;
		u32 z = c->w[0] >> 10 | (c->w[1] & 3) << 22, func = c->w[1] >> 2 & 7;
		bool upd = c->w[1] >> 5 & 1, z16 = c->w[1] >> 6 & 1;
		while ((u32)v->pez_rn != (d->pez_sent & 1023))
			tick(d);
		u32 bank = (x & 3) + 4 * (y & 1), a = (y >> 1) * 8 + (x >> 2);
		v->zb = v->rb;
		v->zr_re = 1;
		v->zr_a = a;
		tick(d);
		v->zr_re = 0;
		v->eval();
		u32 old = wget(v->zr_d, 24 * bank, 24), zz = z16 ? z & 0xFFFF00 : z;
		if (mdl_ztest(func, zz, old) && upd)
		{
			v->zw_m = 1u << bank;
			v->zw_a = a;
			wset(v->zw_d, 24 * bank, 24, zz);
			tick(d);
			v->zw_m = 0;
			v->eval();
		}
		break;
	}
	case OP_PX: {
		finish_load(d);
		d->st_new = false;
		u32 k = c->w[0] & 1023, x = k & 31, y = k >> 5, i = (x & 1) + 2 * (y & 1);
		u32 col = c->w[0] >> 10 | (c->w[1] & 1023) << 22, z = c->w[1] >> 10 | (c->w[2] & 3) << 22, f = c->w[2] >> 2 & 511;
		bool pez = c->w[2] >> 11 & 1;
		if (d->qv && (d->qx != x >> 1 || d->qr != y >> 1 || d->qpez != pez || d->qf != f || (d->qm >> i & 1)))
			flush_quad(d);
		if (!d->qv)
		{
			d->qv = true;
			d->qx = x >> 1;
			d->qr = y >> 1;
			d->qpez = pez;
			d->qf = f;
			d->qm = 0;
			memset(d->qc, 0, sizeof(d->qc));
			memset(d->qz, 0, sizeof(d->qz));
		}
		d->qm |= 1u << i;
		d->qc[i] = col;
		d->qz[i] = z;
		break;
	}
	default:
		break;
	}
}

u32 dut_store(dut* d, u32* c, u32* z)
{
	d->ops[OP_END]++;
	finish_load(d);
	flush_quad(d);
	swap(d);
	Vcrl_pe4* v = d->v;
	u32 st = (v->tb_cw ? 1 : 0) | (v->tb_zw ? 2 : 0);
	for (u32 p = 0; p < 2; p++)
	{
		u32* w = p ? z : c;
		v->tb_z = p;
		for (u32 a = 0; a < 258; a++)
		{
			v->tb_re = a < 256;
			v->tb_a = a & 255;
			tick(d);
			if (a >= 1 && a <= 256)
				for (u32 j = 0; j < 4; j++)
					w[(a - 1) * 4 + j] = wget(v->tb_rd, 32 * j, 32);
		}
		v->tb_re = 0;
	}
	v->eval();
	return st;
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
