//a recording of dsp_rec's (dsp_env.h) through the rtl , the c++ core along w/ it (dsp_tb.cpp) . first the c++ core alone ,
//for its own cycle count . what came from outside comes at the same instruction , so neither waits for the cpu : the
//turns of idle loops are taken off both counts , those that wait for a dma are counted by themselves
#include "dsp_dut.h"
#include <algorithm>
#include <map>
#include <string>

struct rec
{
	dr_ev e;
	std::vector<u8> d;
};
struct count
{
	u64 busy, dma, ins;//clocks , clocks waiting for a dma , instructions
};
static std::vector<rec> ev;
static dr_idle id;
static dsp_lle_state was;
static size_t dma_ref, dma_rtl;//the next dma , of both
static u64 out_words, clk_seen, dma_seen, wr_seen;
static count now, mark;
static std::vector<count> bufs[2];
static u32 took_seen;

static u32 dma_n()
{
	u32 n = 0;
	for (u64 k : dsp_stats.dma_n)
		n += (u32)k;
	return n;
}

//after the c++ core's instruction at pc : a dma's data (from the recording , the bus isn't there) , idle turns
static int after(u64 clk, bool dma, u32 mails)
{
	int bad = 0;
	dsp_lle_state& s = REF;
	u16 pc = was.pc;//where it was before an exception , as dsp_rec takes it
	if (dma_n() != dma_seen)
	{
		dma_seen = dma_n();
		while (dma_ref < ev.size() && ev[dma_ref].e.kind != DR_DMA)
			dma_ref++;
		if (dma_ref < ev.size())
		{
			const rec& r = ev[dma_ref++];
			//a poll that finds the dma over at once or not makes the count differ by a turn : back in step
			id.seen_n += r.e.n - id.n;
			id.n = r.e.n;
			u16* m = r.e.b & 0x20000 ? dsp_iram : dsp_dram;
			for (u32 i = 0; i < r.d.size() / 2; i++)
			{
				u16 w = (u16)(r.d[i * 2] << 8 | r.d[i * 2 + 1]);
				u16& q = m[((s.ifx[0xCD] & 0xFFFE) + i) & 0xFFF];
				if ((r.e.b & 0x10000) && q != w)
					bad++;
				q = w;
			}
		}
	}
	if (dr_side(was, s) || ref_wr_n != wr_seen || mails != took_seen)
		id.side++;
	wr_seen = ref_wr_n;
	took_seen = mails;
	now.ins++;
	u64 r = id.step(s, pc, CPU_DSP.cmb_valid | CPU_DSP.dmb_valid << 1);
	if (r)
	{
		(dma ? now.dma : mark.dma) += clk - clk_seen;
		now.busy -= std::min(now.busy, clk - clk_seen);
		now.ins -= r;
	}
	if (s.pc <= pc && !s.rep)
		clk_seen = clk;
	was = s;
	return bad;
}
static void cut(std::vector<count>& b, count& last)
{
	b.push_back({ now.busy - last.busy, now.dma - last.dma, now.ins - last.ins });
	last = now;
}

static u64 clk_last;
//the rtl's clocks past the c++ core's cycles , by the instruction and the one before it (NGC_DSP_COST)
static std::map<std::pair<u16, u16>, std::pair<s64, u64>> over;
static u16 op_last;
static s64 ref_last;
static std::string op_name(u16 w)
{
	std::string s = dsp_ops[dsp_op_of[w]].name;
	if (getenv("NGC_DSP_REGS") && w < 0x3000)
	{
		char b[128];
		dsp_dis(w, 0, b, sizeof(b));
		return b;
	}
	if (dsp_has_ext(w))
		s += std::string("'") + dsp_exts[dsp_ext_of[dsp_ext_byte(w)]].name;
	return s;
}
static void costs()
{
	std::map<std::string, std::pair<s64, u64>> m;
	s64 all = 0;
	for (const auto& k : over)
	{
		auto& q = m[op_name(k.first.first) + " , " + op_name(k.first.second)];
		q.first += k.second.first, q.second += k.second.second, all += k.second.first;
	}
	std::vector<std::pair<s64, std::string>> v;
	for (const auto& k : m)
	{
		char b[32];
		snprintf(b, sizeof(b), "  (%llu times)", (unsigned long long)k.second.second);
		v.push_back({ k.second.first, k.first + b });
	}
	std::sort(v.rbegin(), v.rend());
	fprintf(out, "%lld clocks more than the c++ core's cycles :\n", (long long)all);
	for (size_t i = 0; i < v.size() && i < 40; i++)
		fprintf(out, "%8lld %5.2f%%  %s\n", (long long)v[i].first, 100.0 * (double)v[i].first / (double)now.ins, v[i].second.c_str());
}
static void on_step(dsp_dut& d, u16 pc)
{
	u16 op = dsp_imem_rd(pc);
	auto& q = over[{ op_last, op }];
	q.first += (s64)d.cost - ref_last;//from the one before it to this one , against that one's cycles
	q.second++;
	ref_last = d.ref_cost;
	op_last = op;
	now.busy += d.t.clk - clk_last;
	clk_last = d.t.clk;
	if (after(d.t.clk, d.dma(), d.took_mail))
		d.fail("dma out of the c++ core", 0, 0);
}
static void on_dma(dsp_dut& d, bool start)
{
	if (start)
	{
		while (dma_rtl < ev.size() && ev[dma_rtl].e.kind != DR_DMA)
			dma_rtl++;
		if (dma_rtl < ev.size())
		{
			const rec& r = ev[dma_rtl];
			if (!(r.e.b & 0x10000) && r.e.a + r.d.size() <= d.ram.size())
				memcpy(d.ram.data() + r.e.a, r.d.data(), r.d.size());
		}
		return;
	}
	if (dma_rtl >= ev.size())
		return;
	const rec& r = ev[dma_rtl++];
	if (r.e.b & 0x10000)
	{
		out_words += r.d.size() / 2;
		if (r.e.a + r.d.size() > d.ram.size() || memcmp(d.ram.data() + r.e.a, r.d.data(), r.d.size()))
			d.fail("dma to main memory", r.e.a, r.e.b);
		if (getenv("NGC_DSP_EV") && d.fails)
			for (size_t i = 0; i < r.d.size(); i++)
				if (d.ram[r.e.a + i] != r.d[i])
					fprintf(out, "  byte %zu of %zu differs\n", i, r.d.size());
	}
}

int dsp_replay(dsp_dut& d, const char* name, u32 check)
{
	FILE* f = fopen(name, "rb");
	dr_head h;
	static dsp_lle_state s0;
	static u16 im[0x1000], dm[0x1000], ir[DSP_IROM_N], cf[DSP_COEF_N];
	std::vector<u8> ar(ARAM_SIZE);
	if (!f || fread(&h, sizeof(h), 1, f) != 1 || h.magic != DR_MAGIC || h.state_n != sizeof(s0) || fread(&s0, sizeof(s0), 1, f) != 1 ||
	    fread(im, 1, sizeof(im), f) != sizeof(im) || fread(dm, 1, sizeof(dm), f) != sizeof(dm) || fread(ir, 1, sizeof(ir), f) != sizeof(ir) ||
	    fread(cf, 1, sizeof(cf), f) != sizeof(cf) || fread(ar.data(), 1, ar.size(), f) != ar.size())
		return 1;
	for (;;)
	{
		rec r;
		if (fread(&r.e, sizeof(r.e), 1, f) != 1)
			break;
		r.d.resize(r.e.kind == DR_DMA ? r.e.b & 0xFFFF : r.e.kind == DR_ARAM ? r.e.b
		                                                                     : 0);
		if (!r.d.empty() && fread(r.d.data(), 1, r.d.size(), f) != r.d.size())
			break;
		ev.push_back(r);
		if (r.e.kind == DR_END)
			break;
	}
	fclose(f);
	for (u32 i = 0; i < DSP_IROM_N; i++)
		if (dsp_imem_rd((u16)(0x8000 + i)) != ir[i])
		{
			fprintf(out, "the recording was made w/ other roms (--rom , --coef)\n");
			return 1;
		}
	d.what = "replay";
	d.up();
	d.rom(ir, cf);
	for (u32 rtl = 0; rtl < 2; rtl++)
	{
		REF = s0;
		was = s0;
		memcpy(dsp_iram, im, sizeof(im));
		memcpy(dsp_dram, dm, sizeof(dm));
		memcpy(dspif_aram_rw(), ar.data(), ar.size());
		CPU_DSP.cmb = h.cmb, CPU_DSP.cmb_valid = h.cmb_valid, CPU_DSP.dmb = h.dmb, CPU_DSP.dmb_valid = h.dmb_valid;
		CPU_DSP.csr = 0;
		id = dr_idle();
		now = mark = count();
		dma_ref = dma_rtl = 0;
		dma_seen = dma_n();
		wr_seen = ref_wr_n;
		took_seen = 0;
		count last = {};
		u64 top = 0, turns = 0;
		size_t top_p = 0;
		u64 cyc = 0;
		if (rtl)
		{
			d.aram = ar;
			d.load(true);
			d.on_step = on_step;
			d.on_dma = on_dma;
			d.took_mail = 0;
			clk_last = d.t.clk;
		}
		clk_seen = rtl ? d.t.clk : 0;
		for (size_t p = 0; p < ev.size() && !d.fails;)
		{
			const rec& r = ev[p];
			if (r.e.kind == DR_DMA)
			{
				p++;
				continue;
			}
			bool due = r.e.n <= id.n;
			//a poll that nothing ends : the count isn't the recording's
			if (id.n > top || p != top_p)
				top = id.n, top_p = p, turns = 0;
			else if (++turns > 4000000)
			{
				fprintf(out, "event %zu (%u) at %llu\n", p, r.e.kind, (unsigned long long)r.e.n);
				d.fail("it waits forever", id.n, REF.pc);
				d.trail();
				break;
			}
			if (rtl)
			{
				if (!due && r.e.n > id.n + d.pend)
				{
					d.hlt(false);
					d.v->eval();
					d.tick();
					if (check && d.r.u32n(check) == 0 && !d.dma())
					{
						d.drain();
						while (d.dma())
							d.tick();
						d.compare(true);
					}
					continue;
				}
				//there , once the last one is over
				d.drain();
				if (r.e.n > id.n)
					continue;
				if (getenv("NGC_DSP_EV") && r.e.kind != DR_AID)
					fprintf(out, "event %zu kind %u at %llu : id %llu , pc %04X , mail out %u in %u\n", p, r.e.kind, (unsigned long long)r.e.n, (unsigned long long)id.n, REF.pc, (u32)d.P(u_hw__DOT__d_v), (u32)d.P(u_hw__DOT__c_v));
				switch (r.e.kind)
				{
				case DR_CMB:
					d.cpu_w(0, (u16)(r.e.a >> 16));
					d.cpu_w(1, (u16)r.e.a);
					CPU_DSP.cmb = r.e.a;
					break;
				case DR_DMB:
				{
					u16 hi = d.cpu_r(2), lo = d.cpu_r(3);
					d.eq("mail", CPU_DSP.dmb & 0x7FFFFFFF, (u32)(hi & 0x7FFF) << 16 | lo);
					break;
				}
				case DR_INT:
					d.posted7 = 1;
					d.cpu_w(5, 0x0802);
					break;
				case DR_ARAM:
					memcpy(dspif_aram_rw() + r.e.a, r.d.data(), r.d.size());
					memcpy(d.aram.data() + r.e.a, r.d.data(), r.d.size());
					{
						u32 n = (u32)(((r.e.a & 63) + r.d.size() + 63) >> 6);
						d.inval(r.e.a, n > 255 ? 0 : n);
					}
					break;
				case DR_AID:
					cut(bufs[1], last);
					break;
				}
				p++;
				continue;
			}
			if (due)
			{
				if (r.e.kind == DR_CMB)
					CPU_DSP.cmb = r.e.a, CPU_DSP.cmb_valid = 1;
				else if (r.e.kind == DR_DMB)
					CPU_DSP.dmb_valid = 0;
				else if (r.e.kind == DR_INT)
					REF.exc |= 0x80;
				else if (r.e.kind == DR_ARAM)
					memcpy(dspif_aram_rw() + r.e.a, r.d.data(), r.d.size());
				else if (r.e.kind == DR_AID)
					cut(bufs[0], last);
				p++;
				continue;
			}
			static u32 mails;
			u32 cv = CPU_DSP.cmb_valid;
			u32 k = dsp_exec(REF);
			k += REF.stall;
			REF.stall = 0;
			REF.cyc += k;
			cyc += k;
			mails += cv != CPU_DSP.cmb_valid;
			now.busy += k;
			bool dma = REF.cyc < REF.dma_end;
			if (after(cyc, dma, mails))
				d.fail("the c++ core's own dma out", 0, 0);
			CPU_DSP.csr = 0;
		}
		fprintf(out, "%s : %llu instructions , busy %llu , waiting for dma %llu , for the cpu %llu\n", rtl ? "rtl" : "c++", (unsigned long long)now.ins, (unsigned long long)now.busy,
		        (unsigned long long)now.dma, (unsigned long long)mark.dma);
	}
	fprintf(out, "%llu words to main memory\n", (unsigned long long)out_words);
	//ai buffers : each core's clocks , w/ the dma waits
	double worst = 0, wmhz = 0, cmhz = 0;
	for (size_t i = 1; i < bufs[0].size() && i < bufs[1].size(); i++)
	{
		double a = (double)(bufs[0][i].busy + bufs[0][i].dma), b = (double)(bufs[1][i].busy + bufs[1][i].dma);
		if (a > 0)
			worst = std::max(worst, b / a);
		cmhz = std::max(cmhz, a);
		wmhz = std::max(wmhz, b);
	}
	fprintf(out, "ai buffers %zu : the busiest %.0f cycles c++ , %.0f clocks rtl ; worst ratio %.3f\n", bufs[0].size() ? bufs[0].size() - 1 : 0, cmhz, wmhz, worst);
	fprintf(out, "accelerator : %llu lines read , %llu lookups , %llu of them not there yet , %llu clocks\n", (unsigned long long)d.n_line, (unsigned long long)d.n_need, (unsigned long long)d.n_late,
	        (unsigned long long)d.clk_need);
	if (getenv("NGC_DSP_COST"))
		costs();
	return (int)d.fails;
}
