//vi_sim : crl_board_vi alone (docs/fpga/RTL.md 6.14) , for what board_sim can't show : its config's bits come from another
//clock and may be seen a clock apart . 480p and 576p , the config (the totals , the width) changed around the frame's latch
//(8 clocks before it to 4 after) , each bit then or a clock later : every frame has the totals and the width of before or of
//after , never a mix , what was asked 5 clocks or more before the latch is taken there , what came after it isn't , and
//every line of a frame is as long . 15 kHz too : the picture's place , composite sync and the half lines w/ them ; there a field in
//place of a frame , its lines by the half lines and by which one comes
//the fetch's answers w/ their payload a clock behind the toggle (what the crossing allows) : no line is an underrun
//  vi_sim [--iters frames] [--seed s]
#include "Vcrl_board_vi.h"
#include "tb.h"

typedef Vcrl_board_vi V;

struct cfg
{
	u32 trim, w, dx, cs;
};

static s32 sx3(u32 v)
{
	return (s32)(v << 29) >> 29;
}

//480p , 640 x 480 w/ the band : each request answered 3 - 400 clocks later , done_line's and done_band's bits then or a clock after
//done_t . a line taken wrong isn't its buffer's : urun_t toggles
static u32 done_skew(tb_rng& r, u32 frames)
{
	tb<V> t;
	V* v = t.v;
	v->rst = 1;
	v->mode = 1;
	v->cfg_on = 1;
	v->cfg_band = 1;
	v->cfg_w = 640;
	v->cfg_h = 480;
	for (u32 i = 0; i < 40; i++)
		t.tick();
	v->rst = 0;
	bool rq = v->req_t, un = v->urun_t;
	u32 fails = 0, lines = 0, line = 0, band = 0, at = 0;
	for (u64 i = 0; i < (u64)frames * 858 * 525; i++)
	{
		if (v->req_t != rq)
		{
			rq = v->req_t;
			line = v->req_line;
			band = v->req_band;
			at = 3 + r.u32n(398);
		}
		else if (at && !--at)
		{
			const u32 m = r.u32n(1024);
			v->done_t = !v->done_t;
			v->done_line = (v->done_line & m) | (line & ~m);
			if (r.pct(50))
				v->done_band = band;
			lines++;
		}
		else if (!at)
		{
			v->done_line = line;
			v->done_band = band;
		}
		t.tick();
		//(the first frame's first lines were never asked for : the raster starts at its line 0)
		if (v->urun_t != un && i > 858 * 525 && fails++ < 10)
			printf("vi_sim: clock %llu : an underrun , every line was in time\n", (unsigned long long)i);
		un = v->urun_t;
	}
	if (lines < (frames - 1) * 480 && ++fails)
		printf("vi_sim: %u lines asked for in %u frames\n", lines, frames);
	return fails;
}

int main(int argc, char** argv)
{
	tb_args a;
	a.iters = 80;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb_rng r(a.seed);
	u32 fails = done_skew(r, 4), nold = 0, nnew = 0;
	for (u32 m = 1; m < 5; m++)
	{
		const bool k = m > 2, p = !(m & 1);
		const u32 ht = (p ? 864 : 858) << k, vt = p ? 625 : 525, va = (p ? 1152 : 960) >> k;
		tb<V> t;
		V* v = t.v;
		cfg c = { 0, 640, 0, 0 };
		auto put = [&](const cfg& x) {
			v->cfg_trim = x.trim;
			v->cfg_w = x.w;
			v->cfg_dx = x.dx;
			v->cfg_csync = x.cs;
		};
		v->rst = 1;
		v->mode = 2 * m - 1;
		v->cfg_on = 1;
		v->cfg_h = 480;
		put(c);
		for (u32 i = 0; i < 40; i++)
			t.tick();
		v->rst = 0;
		//the raster starts w/ what was there in reset
		cfg run = c;
		bool low = false;
		for (u32 f = 0; f < a.iters; f++)
		{
			const u32 fh = ht + ((u32)sx3(run.trim & 7) << k), n2 = vt + (u32)sx3(run.trim >> 3);
			const u32 fv = !k ? n2 : n2 / 2 + (n2 & 1 && !low);
			//lat : the counters at (va , 0) , 480p's and 576p's vc two a line ; the first clock samples (0 , 0)
			const u64 n = (u64)fh * fv, lat = (u64)fh * (va / 2);
			const cfg o = c;
			c = { r.u32n(64), r.u32n(321) * 2, r.u32n(64), r.u32n(2) };
			//(the width tells which one was taken)
			if (c.w == o.w)
				c.w ^= 2;
			const u64 at = lat - 8 + r.u32n(13);
			const u32 bt = r.u32n(64), bw = r.u32n(1024), bd = r.u32n(64), bc = r.u32n(2);
			for (u64 i = 0; i < n; i++)
			{
				if (i == at)
					put({ (o.trim & bt) | (c.trim & ~bt), (o.w & bw) | (c.w & ~bw), (o.dx & bd) | (c.dx & ~bd), bc ? o.cs : c.cs });
				else if (i == at + 1)
					put(c);
				if (v->line != i / fh * 2 && fails++ < 10)
					printf("vi_sim: mode %u frame %u clock %llu : line %u , expected %llu (%u x %u)\n", m, f, (unsigned long long)i,
					       (u32)v->line, (unsigned long long)(i / fh * 2), fh, fv);
				t.tick();
			}
			//the width of the next one says what the latch took
			const bool nw = v->w_frm == c.w, od = v->w_frm == o.w;
			if (!nw && !od && fails++ < 10)
				printf("vi_sim: mode %u frame %u : width %u , neither %u nor %u\n", m, f, (u32)v->w_frm, o.w, c.w);
			if (((at + 5 <= lat && !nw) || (at >= lat && !od)) && fails++ < 10)
				printf("vi_sim: mode %u frame %u : asked %d clocks from the latch , the width is %u of %u , %u\n", m, f,
				       (int)((long long)at - (long long)lat), (u32)v->w_frm, o.w, c.w);
			run = nw ? c : o;
			//(the field to come , from the first blank line on)
			low = k && (vt + (u32)sx3(run.trim >> 3)) & 1 && !low;
			if (v->fl != low && fails++ < 10)
				printf("vi_sim: mode %u frame %u : field %u , expected %u\n", m, f, (u32)v->fl, (u32)low);
			nnew += nw;
			nold += !nw;
		}
	}
	printf("vi_sim: %u frames , %u w/ the new config , %u not yet : %u failures\n", nold + nnew, nnew, nold, fails);
	return fails != 0;
}
