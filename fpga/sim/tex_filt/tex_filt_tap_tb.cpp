//crl_tex_filt's decode a tap at a time (tb_tex_filt_tap : crl_tex_filt_dec + crl_tex_filt_dec2) vs mdl_tex_dec
//(docs/fpga/RTL.md 6.6) : random lines , every format (bad ones too) , tmem or ram , ram groups in guest order or
//byte reversed (GUEST_FWD 0 , COMMANDS.md 3.3) , every texel place , TLUT formats , palette entries , levels outside
//ram . CI14X2 isn't supported (r0) : its texels must be 0
#include "mdl.h"
#include "mdl_unit.h"
#include "tb.h"
#include "Vtb_tex_filt_tap.h"

static u64 grp(const u8* l, u32 g)
{
	u64 v = 0;
	for (u32 j = 0; j < 8; j++)
		v |= (u64)l[g * 8 + j] << (j * 8);
	return v;
}

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	static const u8 fm[] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 14, 7, 10, 11, 12, 13, 15 };
	tb_rng r(a.seed);
	mdl* m = new mdl;
	mdl_cfg c;
	mdl_cfg_default(&c);
	mdl_init(m, &c, 1 << 20);
	auto* v = new Vtb_tex_filt_tap;
	u32 fails = 0;
	u64 cov[16] = {}, revs = 0;
	for (u32 it = 0; it < a.iters; it++)
	{
		u32 fmt = fm[r.pct(90) ? r.u32n(10) : 10 + r.u32n(6)];
		bool tm = r.pct(40), fwd = r.pct(50), ok = !r.pct(5);
		u32 wl = fmt == 0 || fmt == 8 || fmt == 1 || fmt == 9 || fmt == 2 || fmt == 14 ? 3 : 2;
		u32 hl = fmt == 0 || fmt == 8 || fmt == 14 ? 3 : 2;
		mdl_map mp;
		memset(&mp, 0, sizeof(mp));
		mp.fmt = fmt;
		mp.tmem = tm;
		u32 base = r.u32n(256);
		mp.tlut = 0x80000 + (base << 9);
		mp.tlut_fmt = r.u32n(4);
		u8 l[32], l2[32];
		bool flat = r.pct(10);
		for (u32 b = 0; b < 32; b++)
			l[b] = flat ? (u8)(r.pct(50) ? 0 : 0xFF) : (u8)r.next(), l2[b] = (u8)r.next();
		mdl_taddr ta;
		memset(&ta, 0, sizeof(ta));
		ta.bx = r.u32n(1 << wl);
		ta.by = r.u32n(1 << hl);
		ta.n = ta.by << wl | ta.bx;
		ta.tm = tm;
		ta.ok = ok;
		//tex_l1's group (crl_tex_l1.sv pg)
		u32 g = fmt == 0 || fmt == 8 ? ta.n >> 4 : fmt == 1 || fmt == 2 || fmt == 9 ? ta.n >> 3
		                                           : fmt == 14                      ? (ta.n >> 5 & 1) * 2 + (ta.n >> 2 & 1)
		                                                                            : (ta.n >> 2) & 7;
		bool rv = !fwd && !tm;
		revs += rv;
		u64 g0 = grp(l, g), g1 = grp(l2, g);
		v->fmt = fmt;
		v->tm = tm;
		v->rv = rv;
		v->tf = mp.tlut_fmt;
		v->ok = ok;
		v->g = rv ? __builtin_bswap64(g0) : g0;
		v->g2 = rv ? __builtin_bswap64(g1) : g1;
		v->n = ta.n;
		v->e = 0;
		v->eval();
		//the palette entry at the index the dut reads , 16 copies (a tlut load) in the model's tmem
		u16 e = (u16)(r.pct(10) ? (r.pct(50) ? 0 : 0xFFFF) : r.next());
		u32 ln = ((base << 4) | v->ix) & 0xFFF;
		for (u32 i = 0; i < 16; i++)
		{
			u8* d = &m->tmem[0x80000 + ln * 32 + i * 2];
			d[0] = (u8)(e >> 8);
			d[1] = (u8)e;
		}
		v->e = e;
		v->eval();
		u8 o[4] = {};
		if (ok)
			mdl_tex_dec(m, &mp, &ta, ta.bx, ta.by, l, l2, o);
		if (fmt == 10)
			memset(o, 0, 4);//CI14X2 (r0)
		u32 x = o[0] | o[1] << 8 | o[2] << 16 | (u32)o[3] << 24;
		cov[fmt]++;
		if (v->o != x && fails++ < 10)
			printf("tex_filt_tap: fmt %u tm %u rv %u tf %u ok %u n %u : %08x/%08x\n", fmt, tm, rv, mp.tlut_fmt, ok, ta.n, v->o, x);
	}
	if (a.verbose)
	{
		printf("taps by format :");
		for (u32 f = 0; f < 16; f++)
			printf(" %u:%llu", f, (unsigned long long)cov[f]);
		printf("\n");
	}
	printf("tex_filt_tap: %u taps , %llu reversed , seed %u : %u failures\n", a.iters, (unsigned long long)revs, a.seed, fails);
	delete v;
	mdl_term(m);
	delete m;
	return fails != 0;
}
