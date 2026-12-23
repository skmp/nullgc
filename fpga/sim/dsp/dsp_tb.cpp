//dsp_tb : crl_dsp (docs/fpga/DSP.md) vs the c++ lle core , src/gc/dsp
//--single part/parts : every opcode by itself , random registers and memory , --iters cases each
//--random : random memories full of instructions , run from anywhere for --len of them , --iters times
//--vectors file : one instruction a case , a wii's results (tests/data/dsp_wii_ops.bin)
//--programs : our own , w/ the cpu side : boot , dma , mails , interrupts , the accelerator , cycles
//--replay file : what dsp_rec wrote , local only . --rom , --coef : the images it needs , if any
//--lat n : clocks of the memories , up to twice that . --cover : what ran
#include "dsp_dut.h"
#include <unistd.h>

FILE* out;
std::vector<u16> ref_wr;
u64 ref_wr_n;

extern "C" void __real__Z11dsp_dmem_wrR13dsp_lle_statett(dsp_lle_state& s, u16 a, u16 v);
extern "C" void __wrap__Z11dsp_dmem_wrR13dsp_lle_statett(dsp_lle_state& s, u16 a, u16 v)
{
	ref_wr.push_back(a);
	ref_wr_n++;
	__real__Z11dsp_dmem_wrR13dsp_lle_statett(s, a, v);
}

int main(int argc, char** argv)
{
	out = fdopen(dup(1), "w");
	setvbuf(out, 0, _IOLBF, 1 << 12);
	if (!freopen("/dev/null", "w", stdout))
		return 1;
	tb_args a;
	const char *mode = "", *arg = "";
	u32 len = 200, lat = 20, part = 0, parts = 1, chk = 0;
	bool cover = false;
	gc_config_init(&gc_cfg);
	std::vector<char*> rest = { argv[0] };
	for (int i = 1; i < argc; i++)
	{
		bool more = i + 1 < argc;
		if (!strcmp(argv[i], "--random") || !strcmp(argv[i], "--programs"))
			mode = argv[i];
		else if (more && (!strcmp(argv[i], "--single") || !strcmp(argv[i], "--vectors") || !strcmp(argv[i], "--replay")))
			mode = argv[i], arg = argv[i + 1], i++;
		else if (more && !strcmp(argv[i], "--len"))
			len = (u32)atoi(argv[++i]);
		else if (more && !strcmp(argv[i], "--lat"))
			lat = (u32)atoi(argv[++i]);
		else if (more && !strcmp(argv[i], "--check"))
			chk = (u32)atoi(argv[++i]);
		else if (more && !strcmp(argv[i], "--rom"))
			gc_cfg.dsp_rom = argv[++i];
		else if (more && !strcmp(argv[i], "--coef"))
			gc_cfg.dsp_coef = argv[++i];
		else if (!strcmp(argv[i], "--cover"))
			cover = true;
		else
			rest.push_back(argv[i]);
	}
	if (!tb_parse(&a, (int)rest.size(), rest.data()))
		return 1;
	//roms of our own : random words , the c++ core takes them from files
	char rn[64] = "", cn[64] = "";
	tb_rng r(a.seed ^ 0x40u);
	auto rom = [&](char* n, const char* t, u32 words) {
		snprintf(n, 64, "%s", t);
		int fd = mkstemp(n);
		std::vector<u8> b(words * 2);
		for (u8& x : b)
			x = (u8)r.next();
		return fd >= 0 && write(fd, b.data(), b.size()) == (ssize_t)b.size() && close(fd) == 0;
	};
	bool ours = !gc_cfg.dsp_rom && strcmp(mode, "--replay");
	if (ours)
	{
		if (!rom(rn, "dsp_tb_rom.XXXXXX", DSP_IROM_N) || !rom(cn, "dsp_tb_coef.XXXXXX", DSP_COEF_N))
			return 1;
		gc_cfg.dsp_rom = rn;
		gc_cfg.dsp_coef = cn;
	}
	gc_cfg.dsp_lle = true;
	gc_set_cpu_core(GC_CPU_INTERPRETER);
	if (!gc_init())
		return 1;
	gc_reset(0x80003100);
	if (ours)
	{
		unlink(rn);
		unlink(cn);
	}
	dsp_isa_init();
	CPU_DSP.csr = 0;
	CPU_DSP.booted = 1;
	int f;
	{
		dsp_dut d(a.seed);
		d.stall = a.stall;
		d.lat = lat;
		std::vector<u16> ir(DSP_IROM_N), cf(DSP_COEF_N);
		for (u32 i = 0; i < DSP_IROM_N; i++)
			ir[i] = dsp_imem_rd((u16)(0x8000 + i));
		for (u32 i = 0; i < DSP_COEF_N; i++)
			cf[i] = dsp_dmem_rd(REF, (u16)(0x1000 + i));
		d.rom(ir.data(), cf.data());
		if (!strcmp(mode, "--single"))
		{
			sscanf(arg, "%u/%u", &part, &parts);
			f = dsp_single(d, a.iters, part, parts);
		}
		else if (!strcmp(mode, "--random"))
			f = dsp_random(d, a.iters, len);
		else if (!strcmp(mode, "--vectors"))
			f = dsp_vectors(d, arg);
		else if (!strcmp(mode, "--programs"))
			f = dsp_programs(d);
		else if (!strcmp(mode, "--replay"))
			f = dsp_replay(d, arg, chk);
		else
			return 1;
		fprintf(out, "dsp%s: %d failures\n", mode + 1, f);
	}
	if (cover)
		dsp_cover(out);
	fflush(out);
	return f != 0;
}
