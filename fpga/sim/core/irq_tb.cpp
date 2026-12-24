//core_irq_sim : the interrupt path on the verilated core w/o a gx : one thread queues FENCEs (each w/ FLAGS bit 0 or not) , the
//other waits for the signals (gc/host/fpga_irq.h) and reads FENCE_DONE : every fence w/ the flag is seen after its signal , w/o
//a poll ; none w/o the flag makes one ; then an error's interrupt
#include "core_io.h"
#include "gc/gc_config.h"
#include "gc/host/fpga_irq.h"
#include "platform/plat.h"

#define N 3000
static u32 fails;
#define CHECK(c) do { if (!(c) && fails++ < 20) printf("core_irq_sim: FAIL: line %d : %s\n", __LINE__, #c); } while (0)

static clipper_drv d;
static std::atomic<u32> want, seen;

static void fence(u32 v, bool irq)
{
	u32 w[2] = { GV_CMD_HDR(GV_OP_FENCE, irq ? 1 : 0, 1), v };
	clipper_ring_cmd(&d, w, 2);
}

//the gx thread's part : bursts , some w/o the flag in between , now and then all of it seen before the next
static u32 t_gx(void*)
{
	u32 r = 1;
	for (u32 i = 1; i <= N; i++)
	{
		r = r * 1103515245 + 12345;
		bool irq = (r >> 16 & 3) || i == N;
		fence(i, irq);
		if (irq)
			want = i;
		if (irq && (r >> 20 & 7) == 0)
			while (seen < i)
				plat_thread_yield();
	}
	return 0;
}

int main(int argc, char** argv)
{
	tb_ddr3::cfg dc;
	core_who = "core_irq_sim";
	core_init(argc, argv, dc);
	clipper_io* io = core_io();
	clipper_drv_init(&d, io, "core_irq_sim");
	clipper_start(&d);
	gc_cfg.fpga_irq = true;
	CHECK(fpga_irq_open(FPGA_IRQ_GX, io));
	//w/o the flag : nothing
	io->wr(CLIPPER_CTRL, clipper_ctrl(&d) | CLIPPER_CTRL_RUN);
	fence(0xFFFF0000, false);
	clipper_wait_idle(&d);
	CHECK(io->rd(CLIPPER_FENCE_DONE) == 0xFFFF0000 && !fpga_irq_flags);
	fence(0, false);
	clipper_wait_idle(&d);
	plat_thread* t = plat_thread_create(t_gx, 0);
	u64 t0 = clipper_ns();
	while (seen < N)
	{
		if (!fpga_irq_wait(1u << FPGA_IRQ_GX, 1000000))
		{
			//(the sim's wait is wall time : a fence asked for can be on its way)
			if (clipper_ns() - t0 > 100000000000ull)
			{
				CHECK(!"a lost interrupt");
				printf("core_irq_sim: saw %u , asked for %u , FENCE_DONE %u\n", seen.load(), want.load(), io->rd(CLIPPER_FENCE_DONE));
				fflush(stdout);
				_Exit(1);
			}
			continue;
		}
		CHECK(fpga_irq_take(FPGA_IRQ_GX));
		u32 v = io->rd(CLIPPER_FENCE_DONE);
		CHECK(v >= seen && v <= N);
		seen = v;
	}
	plat_thread_join(t);
	mem_wc_irq_stat s = {};
	CHECK(io->irq_stat(FPGA_IRQ_GX, &s) && s.armed && s.n_irq && s.n_irq < N && s.n_sig == s.n_irq);
	//an error's : ERROR in STATUS , the line down again
	fpga_irq_take(FPGA_IRQ_GX);
	u32 bad = 0xFF000000;
	clipper_ring_cmd(&d, &bad, 1);
	CHECK(fpga_irq_wait(1u << FPGA_IRQ_GX, 10000000000ull) && fpga_irq_take(FPGA_IRQ_GX));
	CHECK((io->rd(CLIPPER_STATUS) & CLIPPER_ST_ERROR) && !io->rd(CLIPPER_IRQ_STATUS));
	fpga_irq_close(FPGA_IRQ_GX);
	printf("core_irq_sim: %u fences , %llu interrupts , %llu clocks , %u failures\n", N, (unsigned long long)s.n_irq, (unsigned long long)core_t->clk, fails);
	core_term();
	return fails != 0;
}
