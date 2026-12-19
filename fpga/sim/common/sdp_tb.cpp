//crl_sdp : random writes and reads vs an array , the registered read's old-word rule
#include "tb.h"
#include "Vcrl_sdp.h"
#include <vector>

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb<Vcrl_sdp> t;
	tb_rng r(a.seed);
	std::vector<u32> mem(512, 0);
	std::vector<bool> ok(512, false);
	u32 fail = 0;
	for (u32 i = 0; i < a.iters; i++)
	{
		bool we = r.pct(50), re = r.pct(70);
		u32 wa = r.u32n(512), ra = r.pct(20) ? wa : r.u32n(512), wd = (u32)r.next() & 0xFFFFFF;
		t.v->we = we;
		t.v->wa = wa;
		t.v->wd = wd;
		t.v->re = re;
		t.v->ra = ra;
		//the read sees the memory before this clock's write
		u32 rv = mem[ra];
		bool rok = ok[ra];
		t.tick();
		if (re && rok && t.v->rd != rv && fail++ < 10)
			printf("read %03x : %06x , expected %06x\n", ra, t.v->rd, rv);
		if (we)
		{
			mem[wa] = wd;
			ok[wa] = true;
		}
	}
	printf("common_sdp: %u clocks : %u failures\n", a.iters, fail);
	return fail != 0;
}
