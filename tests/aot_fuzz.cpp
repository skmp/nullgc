//random programs of functions , see aot_fuzz.h
#include "aot_fuzz.h"
#if NGC_AOT
#include "aot_jstep.h"
#include "jit_fuzz.h"
#include "aot_hle_test.h"
#include "gc/aot/aot_hle.h"
#include "gc/gc_context.h"
#include "gc/gc_config.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/mem/gpipe.h"
#include "gc/pi/pi.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/spr.h"
#undef spr
#undef lr
#undef ctr
#include "gc/gekko/mtag.h"
#include "gc/jit/irint.h"
#include "gc/jit/cpu_irint.h"
#include "gc/jit/passes.h"
#include "gc/jit/ra.h"
#include "gc/jit/region.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_alloc.h"
#include "gc/aot/aot_conv.h"
#include "gc/aot/aot_nat.h"
#include "gc/aot/aot_hsave.h"
#include <cfenv>
#include <vector>
#include <algorithm>
#include <sys/mman.h>
#if NGC_JIT_A32
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#endif

#define P_CODE 0x80004000u
#define P_STOP 0x80003F00u//where the entry returns to
#define P_SP 0x80500000u
#define P_SDA 0x80300000u//r13 , the fuel word is there
#define P_TAB 0x80310000u//jump tables
#define P_WIN (FZ_WIN + 0x10000)
#define STK 0x8000u
#define P_FIFO 0x00600000u
#define FIFO 0x4000u
#define MAXF 11
#define MAXV 256//w/ the variants
#define FUEL 40//functions entered
af_stat af_st;
static char err[512];

//---- words ----
static u32 pc_;
static u8 save_[0x20000 / 4];//insns that save (1) or restore (2) a register
static void w(u32 x)
{
	g_w32(pc_ & 0x01FFFFFF, x);
	pc_ += 4;
}
static void ws(u32 x, u8 k)
{
	save_[(pc_ - P_CODE) / 4] = k;
	w(x);
}
#define DAB(po, d, a, b, xo) ((po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))
static u32 rn(u32 n)
{
	return fz_rnd() % n;
}
//r3-r10 , the saved ones in use (r26 down) ; r11 r12 : temporaries ; r25 r26 : loop counts when they are saved
struct gfn
{
	u32 ns, nf;//saved gprs (r27 - ns ..) , fprs (f32 - nf ..)
	u32 fr;//frame , 0 : a leaf w/o one
	u32 depth, cnt;//loops open , counts used
	bool ctr;//in use by a bdnz
	u32 self;
};
static u32 ncal_;//the functions anybody calls ; one after them takes a local's address
static bool wild_;//.. or the saved registers' places
static u32 kind, nfn_, fpc_[MAXF + 12], tab_;
static u32 loc_;//functions before those of gen_hle
static bool odd_, args_;//saves of other shapes (gen_odd) , .. w/ arguments on the stack
static bool leaky_;//some of those don't give all back . else some keep lr or r1 in one (never both : they'd return elsewhere)
static u32 res_;//what every function surely writes : 1 r3 , 2 r4 , 4 f1
static u32 leave_ = 3;//every how many looks at the time a run is left
static bool hle_;
static bool leaf_;
static u32 lv_;//(leaf_) the first of gen_leaves'
void af_leaf(bool on)
{
	leaf_ = on;
}
static u32 pipe_;//every how many insns a few writes to the pipe , 0 : none
#define F_FPR 64
#define F_PSQ 96
#define F_GPR 128
#define F_SIZE 208
struct fixup
{
	u32 pc, fn;
	u8 k;//0 bl , 1 bc (nop when it's too far) , 2 lis ori
};
static fixup fix_[4096];
static u32 nfix, njt;
struct tjt
{
	u32 pc, tab, n, t[8];
};
static tjt jt_[512];
static u32 r_wr(const gfn& g)
{
	const u32 fre = g.ns > 2 ? g.ns - 2 : 0, k = rn(9 + fre);
	return k < 8 ? 3 + k : k == 8 ? 0
	                              : 24 - (k - 9);
}
static u32 r_rd(const gfn& g)
{
	if (odd_ && !rn(10))
		return 14 + rn(9);
	return rn(12) ? r_wr(g) : 27 + rn(5);
}
static u32 f_any(const gfn& g)
{
	if (odd_ && !rn(4))
		return 8 + rn(6);
	const u32 k = rn(8 + g.nf);
	return k < 8 ? k : 31 - (k - 8);
}
static u32 int_ops[gisa::GOP_COUNT], nint;
static const u16 fpx_ops[] = { gisa::GOP_faddsx, gisa::GOP_fsubsx, gisa::GOP_fmulsx, gisa::GOP_fmaddsx, gisa::GOP_fnmsubsx, gisa::GOP_frspx, gisa::GOP_ps_add, gisa::GOP_ps_mul, gisa::GOP_ps_madd, gisa::GOP_ps_muls0, gisa::GOP_ps_madds1, gisa::GOP_ps_sum0, gisa::GOP_ps_sum1, gisa::GOP_ps_merge01, gisa::GOP_ps_merge10, gisa::GOP_ps_neg, gisa::GOP_fmrx, gisa::GOP_fnegx, gisa::GOP_faddx, gisa::GOP_fmulx, gisa::GOP_fcmpu, gisa::GOP_ps_cmpo0, gisa::GOP_fctiwzx, gisa::GOP_lfs, gisa::GOP_stfs, gisa::GOP_lfd, gisa::GOP_stfd, gisa::GOP_lfsu, gisa::GOP_stfdx, gisa::GOP_mffsx, gisa::GOP_fsubx, gisa::GOP_fdivsx, gisa::GOP_fselx };
//(singles only , no fmadds : one rounding or two , or a double operand's own , depends on which operands the lifter knows to be
//singles , and it knows more in a whole function . AF_FPX has the doubles)
static const u16 fast_ops[] = { gisa::GOP_faddsx, gisa::GOP_fsubsx, gisa::GOP_fmulsx, gisa::GOP_frspx, gisa::GOP_ps_add, gisa::GOP_ps_sub, gisa::GOP_ps_mul, gisa::GOP_ps_madd, gisa::GOP_ps_muls0, gisa::GOP_ps_muls1, gisa::GOP_ps_sum0, gisa::GOP_ps_sum1, gisa::GOP_ps_merge00, gisa::GOP_ps_merge01, gisa::GOP_ps_merge10, gisa::GOP_ps_merge11, gisa::GOP_ps_neg, gisa::GOP_ps_abs, gisa::GOP_ps_mr, gisa::GOP_ps_sel, gisa::GOP_fselx, gisa::GOP_fmrx, gisa::GOP_fnegx, gisa::GOP_fabsx, gisa::GOP_fcmpu, gisa::GOP_ps_cmpo0, gisa::GOP_ps_cmpu1, gisa::GOP_lfs, gisa::GOP_lfs, gisa::GOP_stfs, gisa::GOP_stfd, gisa::GOP_lfsu, gisa::GOP_lfsx, gisa::GOP_stfsx, gisa::GOP_fctiwzx, gisa::GOP_psq_l, gisa::GOP_psq_l, gisa::GOP_psq_lx, gisa::GOP_psq_lu, gisa::GOP_psq_st, gisa::GOP_psq_st, gisa::GOP_psq_stu, gisa::GOP_psq_stx };

//--fp fast : what an int store , a quantized one , a double's leaves is no single to load (a nan , where the fast rows and the
//interpreter's psq part) : ints and quantized at r28 r29 , doubles at r30 , singles at r31 . loads of ints : any
static u32 base_of(const gisa::op_desc& d, u32 gop, u32 gqr)
{
	if (kind != AF_FAST || ((d.flags & gisa::F_LOAD) && !(d.flags & gisa::F_FPU)))
		return 28 + rn(4);
	if (!(d.flags & gisa::F_FPU))
		return 28 + rn(2);
	if (d.flags & gisa::F_PS)
		return gqr ? 28 + rn(2) : 31;
	return (d.mem & gisa::MF_SIZE) == 8 ? 30 : 31;
}
static u32 fld(u32 x, u32 lo, u32 n, u32 v)
{
	const u32 m = ((1u << n) - 1) << lo;
	return (x & ~m) | ((v << lo) & m);
}
//one insn of op : registers this function may use , memory inside the window , aligned
static void op(const gfn& g, u32 gop)
{
	const gisa::op_desc& d = gisa::desc(gop);
	const bool mem = (d.flags & (gisa::F_LOAD | gisa::F_STORE | gisa::F_CACHE)) || d.mem, upd = (d.mem & gisa::MF_UPD) != 0;
	u32 x = fz_word(gop);
	if (!x)
		return;
	const u32 gqr = rn(4), base = base_of(d, gop, gqr);
	for (u32 i = 0; i < d.nopr; i++)
	{
		const u32 k = d.opr[i].kind, lo = d.opr[i].lo;
		u32 v;
		switch (k)
		{
		case gisa::K_rD:
		case gisa::K_rA:
			v = mem && k == gisa::K_rA ? (upd ? 11 : base) : r_wr(g);
			break;
		case gisa::K_rS:
			v = r_rd(g);
			break;
		case gisa::K_rA0:
			v = mem ? (upd ? 11 : base) : r_rd(g);
			break;
		case gisa::K_rB:
			v = mem ? 27 : r_rd(g);
			break;
		case gisa::K_fD:
		case gisa::K_fS:
		case gisa::K_fA:
		case gisa::K_fB:
		case gisa::K_fC:
			v = f_any(g);
			break;
		case gisa::K_i:
			v = gqr;
			break;
		default:
			continue;
		}
		x = fld(x, lo, 5 - 2 * (k == gisa::K_i), v);
	}
	if (gisa::has(gop, gisa::K_d))
		x = fld(x, 0, 16, rn(64) * 8);
	if (gisa::has(gop, gisa::K_d12))
		x = fld(x, 0, 12, rn(64) * 8);
	//(cr1 through the interpreter)
	if ((d.flags & gisa::F_FPU) && gisa::has(gop, gisa::K_Rc) && rn(16))
		x &= ~1u;
	if (gisa::decode(x) != gop)
		return;
	if (upd)
		w(DI(14, 11, base, rn(16) * 8));
	w(x);
}
static bool exc_;
void af_exc(bool on)
{
	exc_ = on;
}
//what leaves in the middle of a block : an access that isn't aligned , a trap , a syscall (exc goes on behind them) , msr[ee] on
//and off
static void leaves(const gfn& g)
{
	const u32 k = rn(4);
	if (k < 2)
	{
		//(--fp fast : no alignment exceptions)
		if (kind == AF_FPX && rn(2))
			w(DI(k ? 54 : 48, f_any(g), 28 + rn(4), 2 + 8 * rn(8)));//stfd , lfs
		else
			w(k ? 0x44000002 : DAB(31, rn(32), r_rd(g), r_rd(g), 4));//sc , tw
		return;
	}
	w(DAB(31, 12, 0, 0, 83));
	w(k == 2 ? DAB(21, 12, 12, 0, 0) | 17 << 6 | 15 << 1 : DI(24, 12, 12, 0x8000));
	w(DAB(31, 12, 0, 0, 146));
}
static void use_args(const gfn& g);
//the pipe's address , out of memory now and then : nobody knows it there , the config has to say something of the stores
static u32 said_[4096], nsaid;
static bool pipe_ptr(const gfn& g)
{
	w(DI(15, 12, 0, 0xCC01));
	if (rn(4) || nsaid + 32 > sizeof(said_) / 4)
		return false;
	const u32 b = 28 + rn(4), o = 8 * rn(8);
	w(DI(36, 12, b, o));
	w(DI(32, 12, b, o));
	return true;
}
static void to_pipe(u32 x, bool say)
{
	if (say)
		said_[nsaid++] = pc_;
	w(x);
}
//a single from memory into the pipe , once or a few times : it is only moved
static void put_single(const gfn& g)
{
	const u32 f = f_any(g), b = 28 + rn(4), o = 8 * rn(8);
	w(DI(15, 12, 0, 0x3F00 + rn(0x600) + 0x8000 * rn(2)));
	w(DI(36, 12, b, o));
	w(DI(48, f, b, o));
	const bool say = pipe_ptr(g);
	for (u32 n = 1 + rn(4); n--;)
		to_pipe(DI(52, f, 12, 0x8000), say);
}
//words from memory into the pipe , some wanted elsewhere too , one of them maybe not the next , another value for one
static void put_words(const gfn& g)
{
	const u32 b = 28 + rn(4), o = 4 * rn(16), n = 3 + rn(8), fl = rn(2) ? 0 : fz_rnd() & 0xFF;
	//(the ones an fpr moves are singles)
	for (u32 k = 0; k < n; k++)
		if (fl >> k & 1)
			w(DI(15, 12, 0, 0x3F00 + rn(0x600))), w(DI(36, 12, b, o + 4 * k));
	w(DI(15, 12, 0, 0xCC01));
	for (u32 k = 0; k < n; k++)
	{
		if (fl >> k & 1)
		{
			const u32 s = f_any(g);
			w(DI(48, s, b, o + 4 * k));
			w(DI(52, s, 12, 0x8000));
			continue;
		}
		const u32 d = r_wr(g);
		if (d == 12 || d == b)
			continue;
		w(DI(32, d, b, o + 4 * k));
		//(the next ones are written before they are read)
		if (!rn(12))
		{
			//(or by a register nobody knows to be the same)
			const u32 x = r_rd(g), at = rn(3) ? 11 : b;
			if (at == 11)
				w(DAB(31, b, 11, x, 316)), w(DAB(31, 11, 11, x, 316));//xor
			w(DI(36, r_rd(g), at, o + 4 * (k + rn(4))));
		}
		w(DI(36, rn(8) ? d : r_rd(g), 12, 0x8000));
	}
}
//vertices by a list of their numbers (P_note) : one word maybe the number's own or a register's
static void put_list(const gfn& g)
{
	u32 r[4];
	for (u32 i = 0; i < 4;)
	{
		r[i] = r_wr(g);
		bool no = r[i] == 0 || r[i] == 11 || r[i] == 12 || r[i] >= 28;
		for (u32 k = 0; k < i; k++)
			no |= r[i] == r[k];
		i += !no;
	}
	const u32 l = r[0], x = r[1], n = r[2], v = r[3], nw = 2 + rn(6), odd = rn(3) ? ~0u : rn(nw), b = 28 + rn(4);
	w(DI(15, 12, 0, 0xCC01));
	w(DI(14, n, 0, 12 + rn(8)));
	w(DI(14, l, 28 + rn(4), 8 * rn(8)));
	const u32 top = pc_;
	w(DI(40, x, l, 0));
	w(21u << 26 | x << 21 | x << 16 | 29 << 6 | 31 << 1);//rlwinm x , x , 0 , 29 , 31
	w(DI(7, 11, x, 4 * nw));
	w(DAB(31, 11, 11, b, 266));
	for (u32 i = 0; i < nw; i++)
		if (i == odd)
			w(DI(36, rn(2) ? x : b, 12, 0x8000));
		else
			w(DI(32, v, 11, 4 * i)), w(DI(36, v, 12, 0x8000));
	w(DI(14, l, l, 2));
	w(DI(13, n, n, 0xFFFF));
	w(0x40820000 | ((top - pc_) & 0xFFFC));
}
static void puts(const gfn& g)
{
	if (!rn(12))
		return put_list(g);
	if (!rn(3))
		return put_words(g);
	if (!rn(4))
		return put_single(g);
	const bool say = pipe_ptr(g);
	for (u32 n = 1 + rn(rn(8) ? 6 : 30); n--;)
		to_pipe(DI(rn(2) ? 36 : rn(2) ? 38
		                              : 44,
		           r_rd(g), 12, 0x8000),
		        say);
}
//a shift only the insn behind it wants , either operand of it
static void shifted(const gfn& g)
{
	static const u16 xo[] = { 266, 40, 28, 444, 316, 60 };//add subf and or xor andc
	const u32 k = rn(3), sh = 1 + rn(31), s = r_rd(g), x = r_rd(g), o = xo[rn(6)], a = rn(2) ? 12 : x, b = a == 12 ? x : 12;
	w(k == 2 ? DAB(31, s, 12, sh, 824) : k ? DAB(21, s, 12, 32 - sh, 0) | sh << 6 | 31 << 1
	                                       : DAB(21, s, 12, sh, 0) | (31 - sh) << 1);//srawi srwi slwi
	const u32 d = r_wr(g);
	if (!rn(4))
		w(DAB(31, rn(3) << 2, a, b, rn(2) ? 0 : 32));//cmpw cmplw
	else
		w(o == 266 || o == 40 ? DAB(31, d, a, b, o) : DAB(31, a, d, b, o));
	w(DI(14, 12, 0, rn(100)));
}
//a bit of x , or !!(x & a bit) , put into a field of another (P_idiom) . some of them aren't what they look like
static void truths(const gfn& g)
{
	const u32 x = r_rd(g), o = r_rd(g), k = rn(32), to = rn(32), w1 = rn(4) ? 1 : 1 + rn(4), bit = rn(6) ? k : 0, hi = to + w1 > 32 ? 31 : to + w1 - 1;
	w(DAB(21, x, 12, k, 0) | (31 - k) << 6 | (31 - bit) << 1);//rlwinm r12 , x , k , 31 - k , 31 - k
	if (rn(4))
	{
		w(DAB(31, 12, 12, 0, 104));//neg
		w(DI(12, 11, 12, rn(8) ? 0xFFFF : rn(3)));//addic r11 , r12 , -1
		if (!rn(6))
			w(DI(12, r_wr(g), r_rd(g), 0xFFFF));
		w(DAB(31, 12, 11, 12, 136));//subfe r12 , r11 , r12
	}
	if (!rn(6))
		w(DAB(31, x, 12, 12, 444));//more than the field has room for
	w(DAB(21, 12, 12, to, 0) | (rn(3) ? 0 : 31 - hi) << 6 | (31 - to) << 1);//slwi , or its bits only
	const u32 d = r_wr(g);
	w(DAB(21, o, 11, 0, 0) | ((32 - to) & 31) << 6 | (30 - hi) % 32 << 1);//all of o but hi .. to
	w(rn(2) ? DAB(31, 11, d, 12, 444) : DAB(31, 12, d, 11, 444));
	w(DI(14, 12, 0, rn(100)));
	w(DI(14, 11, 0, rn(100)));
}
//what matrix code does : the same to two to four floats behind each other , in any order , by one that all have , through one
//pointer or three , r12 : maybe over the others (P_share's pairs)
static bool vec_;
static void vectors(const gfn& g)
{
	const u32 n = 2 + rn(3), what = rn(6), o1 = 4 * rn(12), o2 = rn(3) ? 4 * rn(12) : o1, to = rn(3) ? 4 * rn(12) : o1 + 4 * rn(4), b1 = 31, b2 = rn(3) ? 31 : 12, bt = rn(2) ? 31 : 12;
	if (b2 == 12 || bt == 12)
		w(rn(2) ? DAB(31, 12, 31, 27, 266) : DI(14, 12, 31, 4 * rn(24)));//add addi
	w(DI(48, 8, 31, 4 * rn(24)));
	//(a power of two : an fmadds is the same w/ one rounding and w/ two)
	const u32 two = 0x100 + 4 * rn(8);
	w(DI(15, 11, 0, 0x3E80 + 0x80 * rn(5) + 0x8000 * rn(2)));
	w(DI(36, 11, 31, two));
	w(DI(48, 9, 31, two));
	u32 q[4][5], at[4] = { 0, 0, 0, 0 }, m = 0;
	for (u32 i = 0; i < n; i++)
	{
		const u32 a = 2 * i, b = a + 1, i1 = rn(16) ? i : rn(4), sw = rn(2);
		q[i][0] = DI(48, a, b1, o1 + 4 * i1);
		q[i][1] = DI(48, b, b2, o2 + 4 * i);
		const auto mul = [&](u32 d, u32 x, u32 y) { return DAB(59, d, sw ? y : x, 0, 25) | (sw ? x : y) << 6; };
		const auto madd = [&](u32 d, u32 x, u32 y, u32 z) { return DAB(59, d, sw ? y : x, z, 29) | (sw ? x : y) << 6; };
		q[i][2] = what == 0 ? DAB(59, a, a, b, 21) : what == 1   ? DAB(59, a, a, b, 20)
		                                             : what == 2 ? mul(a, a, b)
		                                                         : mul(a, a, 8);//fadds fsubs fmuls
		q[i][3] = what == 3 ? DAB(59, a, a, b, 21) : what == 4   ? madd(a, b, 9, a)
		                                             : what == 5 ? DAB(63, a, 0, a, rn(8) ? 40 : 264)
		                                                         : madd(a, a, 9, b);//fmadds fneg fabs
		q[i][4] = DI(52, a, bt, to + 4 * i);
	}
	for (u32 left = 5 * n; left; left--)
	{
		for (m = rn(8) ? m : rn(n); at[m] == 5;)
			m = (m + 1) % n;
		w(q[m][at[m]++]);
		m = (m + (rn(3) != 0)) % n;
	}
	w(DI(14, 12, 0, rn(100)));
}
//a neg of either operand of a sum , or of a product or what is added to it (P_idiom) , of floats that are small numbers . a
//double's rounded after it (P_sink)
static void signs()
{
	const u32 t = 0x120, a = rn(5), k = rn(5);
	w(DI(15, 11, 0, 0x3F80 + 0x40 * rn(9) + 0x8000 * rn(2)));
	w(DI(36, 11, 31, t));
	w(DI(15, 11, 0, 0x3FC0 + 0x20 * rn(9) + 0x8000 * rn(2)));
	w(DI(36, 11, 31, t + 4));
	w(DI(48, a, 31, t));
	w(DI(48, a + 1, 31, t + 4));
	w(DI(48, a + 2, 31, t));
	const u32 n = a + rn(3);
	w(DAB(63, n, 0, n, 40));
	if (!rn(3))
		w(DAB(63, a, 0, a, 40));
	if (k < 2)
		w(DAB(rn(4) ? 59 : 63, a + 3, a, a + 1, 20 + k));
	else
		w(DAB(59, a + 3, a, a + 2, k == 4 ? 30 : 26 + k) | (a + 1) << 6);
	if (!rn(3))
		w(DAB(63, a + 3, 0, a + 3, 12));
	w(DI(52, a + 3, 31, 4 * rn(48)));
}
//a single that goes round a loop : a sum , a product and a sum (b's few bits : no rounding) , a double's that is rounded behind it ,
//compared (P_sink)
static bool round_;
static void rounds()
{
	const u32 t = 0x128, a = rn(5), b = 5 + rn(4), k = rn(6);
	w(DI(15, 11, 0, 0x3F80 + 0x10 * rn(9)));
	w(DI(36, 11, 31, t));
	w(DI(15, 11, 0, 0x3FC0 + 0x10 * rn(9) + 0x8000 * rn(2)));
	w(DI(36, 11, 31, t + 4));
	w(DI(48, a, 31, t));
	w(DI(48, b, 31, t + 4));
	w(DI(14, 12, 0, 2 + rn(4)));
	const u32 l = pc_;
	if (k < 2)
		w(DAB(59, a, a, b, 20 + k));//fsubs fadds
	else if (k < 4)
		w(DAB(59, a, b, a, 26 + k) | b << 6);//fmsubs fmadds
	else
	{
		w(DAB(63, a, k == 4 ? b : a, k == 4 ? a : b, 20 + rn(2)));
		w(DAB(63, a, 0, a, 12));
	}
	if (rn(2))
		w(DAB(63, 4 * (1 + rn(7)), rn(2) ? a : b, a, 0));//fcmpu
	w(DI(13, 12, 12, 0xFFFF));
	w(DI(16, 4, 2, l - pc_));//bne
	w(DI(52, a, 31, 4 * rn(48)));
}
static void ops(const gfn& g, u32 n)
{
	for (u32 i = 0; i < n; i++)
	{
		if (round_ && !rn(8))
			rounds();
		if (pipe_ && !rn(pipe_))
			puts(g);
		if (vec_ && !rn(10))
			rn(3) ? vectors(g) : signs();
		if (exc_ && !rn(12))
		{
			leaves(g);
			continue;
		}
		const u32 k = rn(44);
		//(as long as so many others)
		if (k >= 42)
			truths(g), i += 9;
		else if (k >= 40)
			shifted(g), i += 3;
		else if (k == 0)
			w(DAB(31, r_wr(g), 0, 0, 19));//mfcr
		else if (k == 1)
			w(DAB(31, r_rd(g), 0, 0, 144) | (fz_rnd() & 0xFF) << 12);//mtcrf
		else if (k == 2)
			w(DAB(31, r_wr(g), 1, 0, 339));//mfxer
		else if (k == 3)
			w(DAB(31, r_rd(g), 1, 0, 467));//mtxer
		else if (k == 4 && g.fr)
			w(DI(36, r_rd(g), 1, 8 + rn(6) * 4));
		else if (k <= 7 && g.fr)
			w(DI(32, r_wr(g), 1, 8 + rn(6) * 4));
		else if (k == 8 && rn(2))
			use_args(g);
		else if (k == 8 && !rn(2))
		{
			//the same mode again : ends a guest block , the function goes on
			w(DAB(31, 12, 0, 0, 83));
			w(DAB(31, 12, 0, 0, 146));
		}
		else if (k >= 9 && k <= 11 && kind == AF_FAST)
		{
			//a gqr : gqr1 , of one kind here , another there
			const u32 v = rn(3) ? 0x00040004 : 0x0C070C07;
			w(DI(15, 12, 0, v >> 16));
			w(DI(24, 12, 12, v));
			w(DAB(31, 12, 17, 28, 467));
		}
		else if (kind != AF_INT && k < 28)
			op(g, kind == AF_FPX ? fpx_ops[rn(sizeof(fpx_ops) / 2)] : fast_ops[rn(sizeof(fast_ops) / 2)]);
		else if (k < 32)
			w(rn(2) ? DI(11, rn(8) << 2, r_rd(g), rn(3) ? rn(16) : fz_rnd()) : DAB(31, rn(8) << 2, r_rd(g), r_rd(g), 32));
		else
			op(g, int_ops[rn(nint)]);
	}
}

//---- structure ----
static u32 bc_at()//a conditional branch , patched by to_here
{
	const u32 at = pc_;
	w((rn(2) ? 0x40800000u : 0x41800000u) | rn(32) << 16);
	return at;
}
static void patch(u32 at, u32 to)
{
	const u32 x = g_r32(at & 0x01FFFFFF);
	//(a function of more than 32 KB : no branch)
	if ((x >> 26) != 18 && to - at + 0x8000 >= 0x10000)
	{
		g_w32(at & 0x01FFFFFF, 0x60000000);
		return;
	}
	g_w32(at & 0x01FFFFFF, (x >> 26) == 18 ? (x & ~0x3FFFFFCu) | ((to - at) & 0x3FFFFFC) : (x & ~0xFFFCu) | ((to - at) & 0xFFFC));
}
static void add_fix(u32 fn, u8 k)
{
	verify(nfix < 4096);
	fix_[nfix++] = { pc_, fn, k };
}
//constants in r3-r7 and cr1.eq , a few kinds : the same from everybody , or not
static void args()
{
	const u32 m = fz_rnd() & fz_rnd();
	for (u32 r = 3; r < 7; r++)
		if (m >> r & 1)
			w(rn(3) ? DI(14, r, 0, rn(4) - 1) : DI(15, r, 0, 0x7FFF + rn(2)));
	if (m & 1)
		w(DI(14, 7, 0, 8 * rn(6)));
	if (m & 2)
		w(rn(2) ? 0x4CC63182 : 0x4CC63242);//crclr , creqv 6
}
//what they are good for : a branch on one , an address made of r7
static void use_args(const gfn& g)
{
	if (rn(2))
	{
		const u32 r = 3 + rn(4);
		w(DI(rn(2) ? 11 : 10, rn(2) << 2, r, rn(3)));
		const u32 at = pc_;
		w((rn(2) ? 0x40800000u : 0x41800000u) | ((g_r32((at - 4) & 0x01FFFFFF) >> 21 & 28) + rn(3)) << 16);
		for (u32 n = 1 + rn(3); n--;)
			w(DI(14, r_wr(g), r_rd(g) | 1, rn(100)));
		g_w32(at & 0x01FFFFFF, g_r32(at & 0x01FFFFFF) | (pc_ - at));
		return;
	}
	w(DAB(21, 7, 12, 0, 0) | 24 << 6 | 28 << 1);//rlwinm r12 , r7 , 0 , 24 , 28
	w(DI(15, 11, 0, P_WIN >> 16));
	w(DI(24, 11, 11, P_WIN));
	w(DAB(31, 12, 11, 12, 266));
	w(DI(rn(2) ? 32 : 36, r_wr(g), 12, 4 * rn(4)));
}
//---- functions we do ourselves ---- after the others : sqrt , memcpy , memset , two that end in a jump to one
static void hle_args(u32 k)
{
	if (k == 0 || k == 3)
	{
		//(any double's bits)
		w(DI(50, 1, 28 + rn(4), 8 * rn(32)));
		return;
	}
	//to where ints may be , from anywhere , the two on each other sometimes
	w(DI(14, 3, 28 + rn(2), rn(3) ? 4 * rn(64) : rn(256)));
	w(k == 2 ? DI(14, 4, 27 + rn(5), rn(256)) : DI(14, 4, 28 + rn(4), rn(3) ? 4 * rn(64) : rn(256)));
	w(DI(14, 5, 0, rn(8) ? rn(40) : rn(4) ? rn(256)
	                                      : 0x1800 * rn(2)));
}
static void hle_call(const gfn& g)
{
	const u32 k = rn(5);
	hle_args(k);
	//(what comes back : new values in all it may leave something in , or in most)
	const u32 miss = rn(3) ? 99 : rn(16);
	add_fix(loc_ + k, rn(6) ? 0 : 1);
	w(fix_[nfix - 1].k ? 0x40800001u | rn(32) << 16 | rn(2) << 24 : 0x48000001);
	if (k == 0 || k == 3)
	{
		//(a double may not go on : AF_FAST has singles)
		w(DI(54, 1, 28, 8 * rn(32)));
		w(DI(48, 1, 31, 4 * rn(64)));
	}
	for (u32 r = 0; r < 13; r++)
		if (r != miss && r != 1 && r != 2 && !(r == 3 && k == 1))
			w(DI(14, r, 27 + rn(5), rn(100)));
	if (miss != 13)
		w(DI(12, 0, 0, rn(2) - 1));//ca
	if (miss != 14)
		w(0x7C0FF120 | 28 << 21);//mtcrf 0xFF , r28
	if (miss != 15 && !g.ctr)
		w(DAB(31, 28, 9, 0, 467));
}
static void gen_hle(u32& cyc)
{
	hle_fns h;
	hle_put(pc_, h);
	fpc_[nfn_++] = h.sqrt;
	fpc_[nfn_++] = h.memcpy;
	fpc_[nfn_++] = h.memset;
	pc_ = h.end;
	cyc = h.cyc;
	for (u32 k = 0; k < 2; k++)
	{
		fpc_[nfn_++] = pc_;
		for (u32 n = rn(3); n--;)
			w(DI(14, 6 + rn(4), 28, rn(50)));
		add_fix(loc_ + k, 0);
		w(0x48000000);
	}
}
//---- small functions , part of whoever calls them ---- after all others : a few insns , w/ ways around some and back early , one that is
//given a pointer into its caller's frame , one that ends in a jump to one of the first two
static void leaf_call(const gfn& g)
{
	const u32 k = rn(4);
	if (rn(3))
		args();
	if (k == 2)
		w(g.fr ? DI(14, 3, 1, 8 + 4 * rn(4)) : DI(14, 3, 28 + rn(2), 8 * rn(8)));
	const bool c = !rn(12);
	add_fix(lv_ + k, c);
	w(c ? 0x40800001u | rn(32) << 16 | rn(2) << 24 : 0x48000001u);
}
static void gen_leaves()
{
	gfn g;
	memset(&g, 0, sizeof(g));
	lv_ = nfn_;
	const bool e = exc_;
	for (u32 k = 0; k < 4; k++)
	{
		//(one that raises something now and then : it stays a call)
		exc_ = e && !rn(8);
		fpc_[nfn_++] = pc_;
		if (k == 2)
			for (u32 n = 1 + rn(3); n--;)
				w(rn(2) ? DI(36, 4 + rn(7), 3, 4 * rn(3)) : DI(32, 4 + rn(7), 3, 4 * rn(3)));
		ops(g, 1 + rn(5));
		if (k == 1 || !rn(4))
		{
			const u32 a = bc_at();
			ops(g, 1 + rn(3));
			patch(a, pc_);
			if (rn(2))
				w((rn(2) ? 0x4C800020u : 0x4D800020u) | rn(32) << 16);
			ops(g, rn(3));
		}
		if (k == 3)
			add_fix(lv_ + rn(2), 0);
		w(k == 3 ? 0x48000000 : 0x4E800020);
	}
	exc_ = e;
}
static void call_(const gfn& g)
{
	if (leaf_ && rn(2))
	{
		leaf_call(g);
		return;
	}
	if (hle_ && rn(2))
	{
		hle_call(g);
		return;
	}
	if (rn(3))
		args();
	if (ncal_ < loc_ && !rn(4))
	{
		if (wild_ && g.fr && g.ns > 2)
			w(DI(14, 3, 1, F_GPR + 4 * (7 - g.ns + rn(g.ns - 2))));
		else
			w(DI(14, 3, 1, 8 + 4 * rn(4)));
		add_fix(ncal_, 0);
		w(0x48000001);
		return;
	}
	const u32 to = rn(4) ? rn(ncal_) : g.self, k = rn(8);
	if (k < 5)
	{
		add_fix(to, 0);
		w(0x48000001);
	}
	else if (k == 5)
	{
		add_fix(to, 1);
		w((rn(2) ? 0x40800001u : 0x41800001u) | rn(32) << 16);//bcl
	}
	else
	{
		const bool c = k == 6 && !g.ctr;
		add_fix(to, 2);
		w(DI(15, 12, 0, 0));
		w(DI(24, 12, 12, 0));
		w(DAB(31, 12, c ? 9 : 8, 0, 467));
		w((c ? 0x4C000421u : 0x4C000021u) | (rn(3) ? 0x02800000u : (rn(2) ? 0x00800000u : 0x01800000u) | rn(32) << 16));
	}
}
//functions that leave a single , both lanes or one . who calls them reads one behind it , or both , then the register is written again
#define N_LANE 3
static u32 lane_, lb_[N_LANE];
static void gen_lanes()
{
	for (u32 k = 0; k < N_LANE; k++)
	{
		const u32 b = lb_[k], a = k ? rn(14) : b + 1;
		fpc_[nfn_++] = pc_;
		w(DI(48, a, 31, 4 * rn(24)));
		if (a != b)
			w(!k || rn(3) ? DAB(63, b, 0, a, 72) : DAB(59, b, a, a, 21));//fmr fadds
		w(0x4E800020);
	}
}
static void lanes()
{
	const u32 k = rn(N_LANE), b = lb_[k];
	add_fix(lane_ + k, 0);
	w(0x48000001);
	if (k < 2)
		w(DI(54, b, 31, 8 * rn(12)));//stfd
	if (k)
		w(DAB(4, 13, b, b, 21));//ps_add
	w(DI(48, b, 31, 4 * rn(24)));
}
static bool low_;
void af_low(bool on)
{
	low_ = on;
}
static u32 far_;
void af_far(u32 on)
{
	far_ = on;
}
static void call(const gfn& g)
{
	if (vec_ && !rn(3))
		lanes();
	call_(g);
	if (far_)
		w(DI(14, 3, 3, 1));
}
//what P_share is for (docs/dynarec/AOT-STAGES.md stage 5) : the same loads and i * m + b in blocks of a loop , a store to the same
//bytes , near them or through another pointer in some , pointers that go up and down (over 0x100 of them) , a value the loop
//doesn't change , calls between . r3 r4 the pointers (halfwords r3 , words r4) , r5 the count , r6-r10 r12 values
static void sh_load(u32 n)
{
	const u32 o = 4 * rn(3);
	for (; n--;)
		switch (rn(9))
		{
		case 0:
		case 1:
		case 2:
			w(DI(rn(2) ? 40 : 42, 6, 3, 0));//lhz / lha r6 , 0(r3)
			w(DAB(21, 6, 6, 0, 0) | 27 << 6 | 31 << 1);//& 31
			w(DI(7, 7, 6, 12 * (1 + rn(3))));//mulli
			w(DAB(31, 7, 7, 29, 266));//add r7 , r7 , r29
			w(DI(32, 8 + rn(3), 7, 4 * rn(4)));
			break;
		case 3:
		case 4:
			w(DI(32, 8 + rn(3), 4, o));
			break;
		case 5:
			w(DI(7, 10, 5, 20 + 4 * rn(2)));//the count's
			w(DAB(31, 10, 10, 28, 266));
			w(DI(rn(3) ? 32 : 36, 9, 10, 4 * rn(3)));
			break;
		case 6:
			w(rn(2) ? DI(36, 8, 4, o + 4 * rn(2)) : DI(44, 8, 3, 2 * rn(2)));//the bytes themselves , or next to them
			break;
		case 7:
			w(DI(36, 9, 28 + rn(2), 0x78 + 4 * rn(16)));//where the pointers go
			break;
		case 8:
			w(DI(7, 9, 27, 1 + rn(9)));//the same every time
			w(DAB(31, 9, 9, 28, 235));//mullw r9 , r9 , r28
			w(DAB(31, 8, 8, 9, 266));
			break;
		}
}
static void shared(gfn& g)
{
	const s32 s3 = 2 * (s32)rn(5) - 4, s4 = 4 * (s32)rn(5) - 8;
	const bool lp = rn(4) != 0;
	const u32 p3 = DI(14, 3, 28, 0x80 + 2 * rn(8)), p4 = DI(14, 4, 29, 0x80 + 4 * rn(8));
	w(p3);
	w(p4);
	//(0xC : ram too , not to the test for it)
	if (!rn(4))
	{
		const u32 r = 3 + rn(2);
		w(DI(low_ ? 24 : 25, r, r, low_ ? 0 : 0x4000));//oris
	}
	const u32 p5 = DI(14, 5, 0, 1 + rn(5));
	w(p5);
	const u32 top = pc_;
	sh_load(1 + rn(2));
	for (u32 k = 1 + rn(3); k--;)
	{
		const u32 a = bc_at();
		sh_load(1 + rn(2));
		if (rn(2))
		{
			const u32 b = pc_;
			w(0x48000000);
			patch(a, pc_);
			sh_load(rn(2));
			patch(b, pc_);
		}
		else
			patch(a, pc_);
		if (g.fr && !lp && !rn(3))
		{
			call(g);
			w(p3);
			w(p4);
			w(p5);
		}
		sh_load(1 + rn(2));
		w(DI(11, rn(8) << 2, 8 + rn(3), rn(16)));
	}
	if (!lp)
		return;
	w(DI(14, 3, 3, s3));
	w(DI(14, 4, 4, s4));
	w(DI(13, 5, 5, 0xFFFF));
	w(0x40820000 | ((top - pc_) & 0xFFFC));
}
//a table looked through w/ a call each time around , a saved register that only steps , up or down (r24) , r23 the count : entered again behind
//the call the pointer's key is made of the slot
static void walk(const gfn& g)
{
	w(DI(14, 24, 28 + rn(2), 0x80 + 4 * rn(8)));
	if (rn(2))
		w(DI(14, 23, 0, 1 + rn(5)));
	else
	{
		w(DAB(21, r_rd(g), 23, 0, 0) | 30 << 6 | 31 << 1);
		w(DI(14, 23, 23, 1));
	}
	const u32 top = pc_;
	for (u32 k = 1 + rn(3); k--;)
	{
		static const u8 op[15] = { 36, 38, 44, 32, 32, 32, 32, 32, 32, 34, 34, 34, 40, 42, 40 };//words , bytes , halfwords
		const u32 o = op[rn(15)];
		w(DI(o, 3 + rn(8), 24, 4 * rn(3)));
	}
	if (rn(4))
		call(g);
	if (exc_ && rn(2))
		leaves(g);
	if (rn(2))
		w(DI(32, 3 + rn(8), 24, 4 * rn(3)));
	const s32 s = 4 * (s32)rn(8) - 16;
	w(DI(14, 24, 24, s < 0 ? s : s + 4));
	w(DI(13, 23, 23, 0xFFFF));
	w(0x40820000 | ((top - pc_) & 0xFFFC));
}
static void body(gfn& g, u32 n);
static void part(gfn& g)
{
	//(a pointer that somebody writes over goes anywhere , linked code has no fault records yet)
	if (g.fr && g.ns > 3 && !rn(14) && !wild_)
		walk(g);
	switch (rn(g.depth < 2 ? 10 : 6))
	{
	case 9:
		shared(g);
		return;
	case 0:
	case 1:
		ops(g, 1 + rn(10));
		return;
	case 2:
	case 3: {
		//if , w/ an else
		const u32 a = bc_at();
		body(g, 1 + rn(2));
		if (rn(2))
		{
			const u32 b = pc_;
			w(0x48000000);
			patch(a, pc_);
			body(g, 1);
			patch(b, pc_);
		}
		else
			patch(a, pc_);
		return;
	}
	case 4:
		if (g.fr)
			call(g);
		return;
	case 5: {
		//a switch : 2 , 4 or 8 cases
		const u32 l = 1 + rn(3), nc = 1u << l;
		if (g.ctr || njt == 512)
			return;
		tjt& t = jt_[njt++];
		t.n = nc;
		t.tab = tab_;
		tab_ += 4 * nc;
		w(DAB(21, r_rd(g), 12, 2, 0) | (30 - l) << 6 | 29 << 1);//rlwinm r12 , rX , 2 , 30 - l , 29
		w(DI(15, 11, 0, t.tab >> 16));
		w(DI(24, 11, 11, t.tab));
		w(DAB(31, 12, 11, 12, 23));//lwzx
		w(DAB(31, 12, 9, 0, 467));
		t.pc = pc_;
		w(0x4E800420);
		u32 e[8], ne = 0;
		for (u32 i = 0; i < nc; i++)
		{
			t.t[i] = i && !rn(4) ? t.t[i - 1] : pc_;
			g_w32((t.tab + 4 * i) & 0x01FFFFFF, t.t[i]);
			if (t.t[i] != pc_)
				continue;
			ops(g, 1 + rn(4));
			if (rn(4))
			{
				e[ne++] = pc_;
				w(0x48000000);
			}
		}
		//(the last one falls out)
		for (u32 i = 0; i < ne; i++)
			patch(e[i], pc_);
		return;
	}
	default: {
		//a loop : counted in ctr , a saved register or the frame
		const u32 c = 1 + rn(4);
		g.depth++;
		if (!g.ctr && !rn(3))
		{
			g.ctr = true;
			w(DI(14, 12, 0, c));
			w(DAB(31, 12, 9, 0, 467));
			const u32 top = pc_, fr = g.fr;
			g.fr = 0;//(no calls : they may use ctr)
			ops(g, 1 + rn(6));
			if (rn(2))
				body(g, 1);
			g.fr = fr;
			w(0x42000000 | ((top - pc_) & 0xFFFC));
			g.ctr = false;
		}
		else if (g.ns > g.cnt && g.cnt < 2)
		{
			const u32 r = 26 - g.cnt++;
			w(DI(14, r, 0, c));
			const u32 top = pc_;
			body(g, 1 + rn(2));
			w(DI(13, r, r, 0xFFFF));
			w(0x40820000 | ((top - pc_) & 0xFFFC));
			g.cnt--;
		}
		else if (g.fr)
		{
			const u32 o = 32 + 4 * g.depth;
			w(DI(14, 12, 0, c));
			w(DI(36, 12, 1, o));
			const u32 top = pc_;
			body(g, 1 + rn(2));
			w(DI(32, 12, 1, o));
			w(DI(13, 12, 12, 0xFFFF));
			w(DI(36, 12, 1, o));
			w(0x40820000 | ((top - pc_) & 0xFFFC));
		}
		g.depth--;
		return;
	}
	}
}
static void body(gfn& g, u32 n)
{
	for (u32 i = 0; i < n; i++)
	{
		ops(g, 1 + rn(4));
		part(g);
	}
}
//what r3 points at : three words of the caller's
static void gen_ptr(u32 i)
{
	gfn g;
	memset(&g, 0, sizeof(g));
	g.self = i;
	fpc_[i] = pc_;
	for (u32 k = 1 + rn(4); k--;)
		w(rn(2) ? DI(36, 4 + rn(7), 3, 4 * rn(3)) : DI(32, 4 + rn(7), 3, 4 * rn(3)));
	ops(g, rn(6));
	w(0x4E800020);
}
//every function's first insns : its results , out of fuel : back at once (every loop of calls ends , a conditional return)
static void gen_top()
{
	if (res_ & 1)
		w(DI(14, 3, 3, 1));
	if (res_ & 2)
		w(DAB(31, 4, 4, 3, 316));//xor
	if (res_ & 4)
	{
		w(DAB(63, 1, 0, 1, 40));//fneg
		w(DAB(59, 1, 1, 2, 21));//fadds
	}
	w(DI(32, 11, 13, 0));
	w(DI(13, 11, 11, 0xFFFF));
	w(DI(36, 11, 13, 0));
	w(0x4C810020);//blelr
}
static void gen_fn(u32 i, u32 size)
{
	gfn g;
	memset(&g, 0, sizeof(g));
	g.self = i;
	fpc_[i] = pc_;
	gen_top();
	if (!rn(4) && (i || !hle_))
	{
		body(g, 1 + rn(3));
		if (rn(2))
		{
			w((rn(2) ? 0x4C800020u : 0x4D800020u) | rn(32) << 16);
			ops(g, 1 + rn(4));
		}
		if (!rn(3))
		{
			add_fix(rn(ncal_), 1);
			w((rn(2) ? 0x40800000u : 0x41800000u) | rn(32) << 16);
			ops(g, 1 + rn(3));
		}
		w(0x4E800020);
		return;
	}
	g.fr = F_SIZE;
	g.ns = rn(3) ? 1 + rn(7) : 0;
	g.nf = kind == AF_INT ? 0 : rn(4);
	const bool multi = g.ns && !rn(3), psq = kind == AF_FAST && rn(3);//(ps1 too)
	w(0x7C0802A6);
	w(DI(37, 1, 1, -F_SIZE));
	ws(DI(36, 0, 1, F_SIZE + 4), 1);
	//(stmw takes r27 .. r31 too)
	if (multi)
		ws(DI(47, 27 - g.ns, 1, F_GPR + 4 * (27 - g.ns - 20)), 1);
	else
		for (u32 k = 0; k < g.ns; k++)
			ws(DI(36, 26 - k, 1, F_GPR + 4 * (6 - k)), 1);
	for (u32 k = 0; k < g.nf; k++)
	{
		ws(DI(54, 31 - k, 1, F_FPR + 8 * k), 1);
		if (psq)
			ws(DI(60, 31 - k, 1, F_PSQ + 8 * k), 1);
	}
	for (u32 k = 0; k < 6; k++)
		w(DI(36, 3 + rn(8), 1, 8 + 4 * k));
	for (u32 k = 0; k < g.ns; k++)
		w(DAB(31, 3 + rn(8), 26 - k, 0, 444) | (3 + rn(8)) << 11);
	if (!rn(3))
	{
		//(varargs : f1 f2 , if cr1.eq says there are any)
		w(0x4086000C);//bne cr1 , +12
		w(DI(54, 1, 1, 8));
		w(DI(54, 2, 1, 16));
	}
	if (rn(2))
		use_args(g);
	//(the entry's surely run)
	for (u32 k = hle_ ? rn(3) + !i : 0; k--;)
		hle_call(g);
	const u32 early = rn(3) ? 0 : (body(g, 1), bc_at());
	body(g, 1 + rn(size));
	if (early)
		patch(early, pc_);
	w(DI(32, 0, 1, F_SIZE + 4));
	if (multi)
		ws(DI(46, 27 - g.ns, 1, F_GPR + 4 * (27 - g.ns - 20)), 2);
	else
		for (u32 k = 0; k < g.ns; k++)
			ws(DI(32, 26 - k, 1, F_GPR + 4 * (6 - k)), 2);
	for (u32 k = 0; k < g.nf; k++)
	{
		if (psq)
			ws(DI(56, 31 - k, 1, F_PSQ + 8 * k), 2);
		ws(DI(50, 31 - k, 1, F_FPR + 8 * k), 2);
	}
	w(DI(14, 1, 1, F_SIZE));
	const bool tail = !rn(4);
	if (far_ && i && !tail && rn(2))
		w(DI(12, 0, 0, 4));//(over the insn behind the call)
	w(0x7C0803A6);
	if (far_ > 1 && i && !tail && !rn(4))
	{
		//(as a longjmp : the caller's frame goes too , it never gets there)
		w(DI(32, 11, 1, 0));
		w(DI(32, 0, 11, 4));
		w(DAB(31, 11, 1, 11, 444));
		w(0x7C0803A6);
	}
	if (tail)
	{
		add_fix(rn(ncal_), rn(3) ? 0 : 2);
		if (fix_[nfix - 1].k)
		{
			w(DI(15, 12, 0, 0));
			w(DI(24, 12, 12, 0));
			w(DAB(31, 12, 9, 0, 467));
			w(0x4E800420);
		}
		else
			w(0x48000000);
	}
	else
		w(0x4E800020);
}

//---- saves of other shapes ---- r14-r22 , f14-f27 , in any order , given back in the middle and saved again , on some ways only ,
//into another register ; frames that grow by a register (stwux) , r1's copy , lr in a saved register , cr
#define O_FR 0x90//its frame : 8.. locals , 0x28 cr , 0x30.. gprs , 0x58.. fprs
struct ofn
{
	u32 r[4], n, f[3], nf;
	bool fr, lr, cr, dyn;//a frame , calls , cr saved , the frame has grown
	u32 depth;
	u8 fp;//r1's copy , 0 none
};
static void odd_save(const ofn& v)
{
	for (u32 k = 0; k < v.n; k++)
		w(DI(36, v.r[k], 1, 0x30 + 4 * k));
	for (u32 k = 0; k < v.nf; k++)
	{
		w(DI(54, v.f[k], 1, 0x58 + 16 * k));
		if (kind == AF_FAST && (v.f[k] & 1))
			w(DI(60, v.f[k], 1, 0x60 + 16 * k));
	}
}
//cross : each gets its neighbour's
static void odd_rest(const ofn& v, u32 b, bool cross)
{
	const u32 st = rn(v.n);
	for (u32 q = 0; q < v.n; q++)
	{
		const u32 k = (q + st) % v.n;
		w(DI(32, v.r[k], b, 0x30 + 4 * (cross ? (k + 1) % v.n : k)));
	}
	for (u32 k = 0; k < v.nf; k++)
	{
		if (kind == AF_FAST && (v.f[k] & 1))
			w(DI(56, v.f[k], b, 0x60 + 16 * k));
		w(DI(50, v.f[k], b, 0x58 + 16 * k));
	}
}
static u32 odd_any(const ofn& v)
{
	return rn(2) ? v.r[rn(v.n)] : 3 + rn(8);
}
static u32 odd_bc(u32 crs)
{
	const u32 a = pc_;
	w((rn(2) ? 0x40800000u : 0x41800000u) | rn(crs) << 16);
	return a;
}
static void odd_work(ofn& v, u32 n)
{
	gfn g;
	memset(&g, 0, sizeof(g));
	g.self = rn(ncal_);
	g.ctr = true;
	for (; n--;)
	{
		if (args_ && !rn(5))
		{
			//(the seventh argument and on : its caller's 8.. , written before a call)
			if (!v.fr || (!v.fp && !v.dyn))
				w(DI(32, odd_any(v), 1, (v.fr ? O_FR : 0) + 8 + 4 * rn(6)));
			if (v.fr && v.lr)
			{
				w(DI(36, odd_any(v), 1, 8 + 4 * rn(6)));
				call_(g);
				w(DI(32, odd_any(v), 1, 8 + 4 * rn(6)));
			}
		}
		if (v.nf && !rn(10))
		{
			//a double , over a call or a branch , stored , a single again
			const u32 f = v.f[rn(v.nf)];
			w(DAB(63, f, rn(14), rn(14), rn(2) ? 21 : 20));//fadd fsub
			if (v.lr && rn(3))
				call_(g);
			w(DI(54, f, 30, 8 * rn(32)));
			w(DAB(63, f, 0, f, 12));//frsp
		}
		switch (rn(v.fr ? 17 : 11))
		{
		case 0:
			w(DI(14, v.r[rn(v.n)], odd_any(v), rn(200) - 100));
			break;
		case 1:
			w(DAB(31, odd_any(v), odd_any(v), odd_any(v), rn(2) ? 444 : 266));
			break;
		case 2: {
			const u32 x = odd_any(v);
			w(DAB(31, x, v.r[rn(v.n)], x, 444));//mr
			break;
		}
		case 3:
			w(DI(rn(2) ? 32 : 36, odd_any(v), 28 + rn(2), 4 * rn(32)));
			break;
		case 4:
			if (v.nf)
			{
				const u32 f = v.f[rn(v.nf)], b = rn(2) ? f : 1 + rn(13);
				w(rn(3) ? DAB(59, f, b, rn(14), 21) : rn(2) ? DAB(63, b, 0, f, 72)
				                                            : DAB(63, f, 0, b, 72));//fadds fmr
				if (rn(2))
					w(DI(rn(2) ? 52 : 48, f, 31, 4 * rn(32)));
				break;
			}
			[[fallthrough]];
		case 5:
			w(DI(11, rn(v.cr ? 5 : 2) << 2, odd_any(v), rn(9)));
			break;
		case 6:
		case 7:
			if (v.depth < 2)
			{
				v.depth++;
				const u32 a = odd_bc(v.cr ? 20 : 8);
				odd_work(v, 1 + rn(3));
				const u32 b = rn(2) ? pc_ : 0;
				if (b)
					w(0x48000000);
				patch(a, pc_);
				if (b)
				{
					odd_work(v, 1 + rn(2));
					patch(b, pc_);
				}
				v.depth--;
			}
			break;
		case 8:
			ops(g, 1 + rn(3));
			break;
		case 9:
			if (exc_ && rn(2))
				leaves(g);
			break;
		case 10:
			if (v.depth < 2 && v.n > 1)
			{
				//a loop , its count in the last of them
				const u32 c = v.r[--v.n];
				v.depth++;
				w(DI(14, c, 0, 1 + rn(4)));
				const u32 top = pc_;
				odd_work(v, 1 + rn(4));
				w(DI(13, c, c, 0xFFFF));
				w(0x40820000 | ((top - pc_) & 0xFFFC));
				v.n++;
				v.depth--;
			}
			break;
		case 11:
			//its saved words : read , rarely changed , a byte of one
			if (!rn(3))
				w(DI(32, 3 + rn(8), v.fp && rn(2) ? v.fp : 1, 0x30 + 4 * rn(v.n)));
			else if (!rn(12))
				w(DI(rn(2) ? 38 : 36, 3 + rn(8), 1, 0x30 + 4 * rn(v.n)));
			else
				w(DI(rn(2) ? 32 : 36, odd_any(v), 1, 8 + 4 * rn(6)));
			break;
		default:
			if (v.lr)
				call_(g);
			break;
		}
	}
}
static void gen_odd(u32 i)
{
	ofn v;
	memset(&v, 0, sizeof(v));
	fpc_[i] = pc_;
	gen_top();
	const u32 r0 = 14 + rn(6), s = rn(12), shape = (leaky_ ? s == 3 || s == 4 : !s) ? 6 : s;
	v.n = 1 + rn(4);
	for (u32 k = 0; k < v.n; k++)
		v.r[k] = r0 + k;
	v.nf = kind == AF_INT ? 0 : rn(4);
	for (u32 k = 0; k < v.nf; k++)
		v.f[k] = 14 + (i * 3 + k) % 14;
	v.cr = !rn(3);
	if (!shape)
	{
		//no saves : what it makes of them stays
		odd_work(v, 2 + rn(6));
		w(0x4E800020);
		return;
	}
	if (!rn(3))
	{
		//(a way out before the frame)
		w(DI(11, 0, 3 + rn(4), rn(4)));
		w((rn(2) ? 0x4C800020u : 0x4D800020u) | rn(3) << 16);
	}
	//lr : not saved (a leaf) , on the stack , in the first of them
	const bool st = shape > 3;
	const u32 keep = shape == 3 && v.n > 1 ? v.r[0] : 0;
	if (st)
		w(0x7C0802A6);
	if (!rn(3))
	{
		w(DI(14, 12, 0, -O_FR));
		w(DAB(31, 1, 1, 12, 183));//stwux
	}
	else
		w(DI(37, 1, 1, -O_FR));
	if (st)
		w(DI(36, 0, 1, O_FR + 4));
	odd_save(v);
	const ofn all = v;
	if (keep)
	{
		w(0x7C0802A6 | keep << 21);
		v.n--;
		memmove(v.r, v.r + 1, 4 * v.n);
	}
	if (v.cr)
	{
		w(DAB(31, 12, 0, 0, 19));
		w(DI(36, 12, 1, 0x28));
	}
	for (u32 k = 0; k < 6; k++)
		w(DI(36, 3 + k, 1, 8 + 4 * k));
	v.fr = true;
	v.lr = st || keep;
	u32 fp = 0;
	if (shape == 4 && v.n > 1)
	{
		//r1's copy in the last , more stack
		fp = v.fp = v.r[--v.n];
		w(DAB(31, 1, fp, 1, 444));
		if (rn(2))
		{
			w(DAB(21, odd_any(v), 12, 0, 0) | 26 << 6 | 27 << 1);//rlwinm r12 , r , 0 , 26 , 27
			w(DAB(31, 12, 12, 0, 104));//neg
			w(DI(14, 12, 12, -O_FR));
			w(DI(32, 11, 1, 0));
			w(DAB(31, 11, 1, 12, 183));
			v.fp = 0;
			v.dyn = true;
			//(its locals are the new frame's)
			for (u32 k = 0; k < 16; k++)
				w(DI(36, 3 + rn(8), 1, 8 + 4 * k));
		}
	}
	odd_work(v, 2 + rn(8));
	if (shape == 5)
	{
		//given back , used once more , saved once more
		odd_rest(all, 1, false);
		odd_work(v, rn(3));
		if (rn(2))
			odd_save(all);
		odd_work(v, 1 + rn(4));
	}
	const u32 two = !rn(3) ? odd_bc(8) : 0;
	for (u32 e = 0; e < (two ? 2u : 1u); e++)
	{
		if (e)
		{
			patch(two, pc_);
			odd_work(v, 1 + rn(3));
		}
		if (v.cr)
		{
			w(DI(32, 12, fp ? fp : 1, 0x28));
			w(0x7C000120 | 12 << 21 | (rn(2) ? 0x38 : 0xFF) << 12);//mtcrf
		}
		if (keep)
			w(0x7C0803A6 | keep << 21);
		const u32 b = fp ? 11 : 1;
		if (fp)
			w(DAB(31, fp, 11, fp, 444));
		const u32 miss = leaky_ && !rn(10) ? odd_bc(8) : 0;//(only on one way)
		odd_rest(all, b, leaky_ && all.n > 1 && !rn(8));
		if (miss)
			patch(miss, pc_);
		if (st)
		{
			w(DI(32, 0, b, O_FR + 4));
			w(0x7C0803A6);
		}
		w(fp ? DI(14, 1, 11, O_FR) : rn(3) ? DI(14, 1, 1, O_FR)
		                                   : DI(32, 1, 1, 0));
		if (rn(4))
			w(0x4E800020);
		else
		{
			add_fix(rn(ncal_), 0);
			w(0x48000000);
		}
	}
}
//f0 calls f1(deep) , that itself w/ one less : r14-r26 and lr saved in each frame , late : changed behind the call only (all the
//saves wait for the outermost frame)
static void gen_deep(u32 deep, bool late)
{
	for (u32 i = 0; i < 2; i++)
	{
		const u32 fr = i ? 64 : 16;
		fpc_[i] = pc_;
		if (i)
		{
			w(DI(11, 0, 3, 0));
			w(0x4D820020);//beqlr
		}
		w(0x7C0802A6);
		w(DI(37, 1, 1, -fr));
		w(DI(36, 0, 1, fr + 4));
		for (u32 r = 14; i && r < 27; r++)
			w(DI(36, r, 1, 8 + 4 * (r - 14)));
		for (u32 r = 14; i && !late && r < 27; r++)
			w(DI(14, r, 3, r));
		w(i ? DI(14, 3, 3, -1) : DI(14, 3, 0, deep));
		add_fix(1, 0);
		w(0x48000001);
		for (u32 r = 14; i && late && r < 27; r++)
			w(DI(14, r, 3, r));
		for (u32 r = 14; i && r < 27; r++)
			w(DAB(31, 3, 3, r, 266));
		for (u32 r = 14; i && r < 27; r++)
			w(DI(32, r, 1, 8 + 4 * (r - 14)));
		w(DI(32, 0, 1, fr + 4));
		w(DI(14, 1, 1, fr));
		w(0x7C0803A6);
		w(0x4E800020);
	}
}

//---- its tables ----
static u32 fn_of(u32 pc)
{
	for (u32 i = 0; i < nfn_; i++)
		if (fpc_[i] == pc)
			return i;
	return AOT_NONE;
}
//the target of the bctr / bctrl at pc , from the fixup before it
static u32 ind_of(u32 pc)
{
	for (u32 i = 0; i < nfix; i++)
		if (fix_[i].k == 2 && fix_[i].pc + 12 == pc)
			return fix_[i].fn;
	return AOT_NONE;
}
static void tables(aot_prog& p, u32 end)
{
	static u8 head[0x20000 / 4];
	static u16 no[0x20000 / 4];
	memset(head, 0, sizeof(head));
#define AT(a) (((a)-P_CODE) / 4)
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = end - P_CODE;
	s.kind = AX_TEXT;
	//(the tables)
	aot_sect& d = av_add(p.sect);
	d.addr = P_TAB;
	d.size = tab_ - P_TAB;
	d.kind = AX_DATA;
	p.entry = fpc_[0];
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	for (u32 i = 0; i < nfn_; i++)
	{
		const u32 lo = fpc_[i], hi = i + 1 < nfn_ ? fpc_[i + 1] : end;
		head[AT(lo)] = 1;
		for (u32 a = lo; a < hi; a += 4)
		{
			const u32 x = g_r32(a & 0x01FFFFFF), g = gisa::decode(x);
			if (!gisa::ends_block(g, x))
				continue;
			head[AT(a + 4)] = 1;
			if (g == gisa::GOP_bx || g == gisa::GOP_bcx)
			{
				const u32 t = rgn_br_target(g, x, a);
				if (!(x & 1) && t > lo && t < hi)
					head[AT(t)] = 1;
			}
		}
	}
	for (u32 i = 0; i < njt; i++)
		for (u32 k = 0; k < jt_[i].n; k++)
			head[AT(jt_[i].t[k])] = 1;
	for (u32 i = 0; i < nfn_; i++)
	{
		const u32 lo = fpc_[i], hi = i + 1 < nfn_ ? fpc_[i + 1] : end, b0 = p.blk.n;
		aot_fn& f = av_add(p.fn);
		f.pc = lo;
		f.end = hi;
		f.found = i ? AF_CALL : AF_ENTRY;
		f.ni = (hi - lo) / 4;
		f.b0 = b0;
		f.s0 = p.site.n;
		for (u32 a = lo; a < hi; a += 4)
		{
			if (head[AT(a)] || p.blk[p.blk.n - 1].ng == GISA_BLK_CAP)
			{
				aot_blk& b = av_add(p.blk);
				b.pc = a;
				b.taken = b.fall = b.site = b.jt = AOT_NONE;
			}
			no[AT(a)] = (u16)(p.blk.n - 1 - b0);
			p.blk[p.blk.n - 1].ng++;
		}
		f.nb = p.blk.n - b0;
		for (u32 k = 0; k < f.nb; k++)
		{
			aot_blk& b = p.blk[b0 + k];
			const u32 a = b.pc + 4 * (b.ng - 1), x = g_r32(a & 0x01FFFFFF), g = gisa::decode(x);
			const bool br = g == gisa::GOP_bx || g == gisa::GOP_bcx || g == gisa::GOP_bclrx || g == gisa::GOP_bcctrx, lk = x & 1;
			const bool cond = br && g != gisa::GOP_bx && (x >> 21 & 0x14) != 0x14;
			if ((!br || lk || cond) && a + 4 < hi)
				b.fall = no[AT(a + 4)];
			if (!br)
				continue;
			u32 to = AOT_NONE, kd = LE_CALL;
			if (g == gisa::GOP_bx || g == gisa::GOP_bcx)
			{
				const u32 t = rgn_br_target(g, x, a);
				if (!lk && t > lo && t < hi)
				{
					b.taken = no[AT(t)];
					continue;
				}
				to = fn_of(t);
				kd = lk ? LE_CALL : LE_TAIL;
			}
			else if (lk)
			{
				to = ind_of(a);
				kd = LE_IND;
			}
			else if (g == gisa::GOP_bclrx)
			{
				b.fl |= AB_RET;
				continue;
			}
			else
			{
				b.fl |= AB_LEAVE;
				u32 q = 0;
				while (q < njt && jt_[q].pc != a)
					q++;
				if (q < njt)
				{
					b.jt = p.jt.n;
					aot_jt& t = av_add(p.jt);
					t.pc = a;
					t.table = jt_[q].tab;
					t.count = jt_[q].n;
					t.t0 = p.tgt.n;
					t.all = true;
					for (u32 j = 0; j < jt_[q].n; j++)
					{
						const u32 n = no[AT(jt_[q].t[j])];
						bool dup = false;
						for (u32 y = t.t0; y < p.tgt.n; y++)
							dup |= p.tgt[y] == n;
						if (!dup)
							av_add(p.tgt) = n;
					}
					t.nt = p.tgt.n - t.t0;
					continue;
				}
				to = ind_of(a);
				kd = LE_ITAIL;
			}
			b.fl |= AB_CALL;
			b.site = p.site.n;
			aot_site& t = av_add(p.site);
			t.pc = a;
			t.fn = i;
			t.kind = (u8)kd;
			t.cond = cond;
			t.t0 = p.tgt.n;
			t.nt = 1;
			t.all = true;
			verify(to != AOT_NONE);
			av_add(p.tgt) = to;
			f.ns++;
		}
	}
#undef AT
	aot_graph(p);
	aot_sums(p);
	aot_lines(p);
	aot_vars_none(p);
}

void af_seed(u32 seed)
{
	fz_cfg fc;
	fz_default(fc);
	//(the rng is the harness's : seeded by a dummy run)
	fc.iters = 0;
	fc.verbose = 0;
	fc.seed = seed;
	fz_op(gisa::GOP_addi, fc);
}
static void line(af_prog& a, u32 pc, const char* what)
{
	char t[64];
	snprintf(t, sizeof(t), "access %08X %s", pc, what);
	verify(aot_config_parse(a.c, t, err, sizeof(err)));
	af_st.lines++;
}
void af_gen(af_prog& a, u32 k, u32 seed, u32 deep)
{
	leave_ = deep ? 100 : 3;
	hle_ = k & AF_HLE;
	a.pipe = (k & 3) == AF_PIPE;
	a.nconv = 0;
	a.own = false;
	kind = a.kind = a.pipe ? (u32)AF_INT : k & 3;
	a.fp = kind == AF_FPX ? FP_EXACT : seed & 1 ? FP_FAST
	                                            : FP_SAFE;
	vec_ = kind == AF_FAST && seed % 3 == 0 && seed % 20;
	round_ = vec_ && seed % 10 == 5;
	af_seed(seed * 7 + k);
	if (!nint)
		for (u32 g = 0; g < gisa::GOP_COUNT; g++)
		{
			const gisa::op_desc& d = gisa::desc(g);
			if (fz_safe(g) && !(d.flags & (gisa::F_FPU | gisa::F_PS | gisa::F_PRIV | gisa::F_SPR | gisa::F_BRANCH | gisa::F_TRAP | gisa::F_TIME)) && !(d.mem & (gisa::MF_MULTI | gisa::MF_STR | gisa::MF_EC)))
				int_ops[nint++] = g;
		}
	memset(save_, 0, sizeof(save_));
	pc_ = P_CODE;
	tab_ = P_TAB;
	nfix = njt = nsaid = 0;
	//(a few of some thousand insns a function)
	const bool big = seed % 20 == 0;
	pipe_ = !a.pipe ? 0 : big ? 16
	                          : 4;//(room in the ir)
	nfn_ = big ? 2 + rn(2) : 2 + rn(MAXF - 2);
	const u32 size = big ? 150 : 2 + rn(6);
	ncal_ = nfn_;
	nfn_ += rn(2);
	wild_ = nfn_ > ncal_ && !rn(3);
	odd_ = !big && !rn(3);
	args_ = odd_ && !rn(3);
	res_ = rn(4) ? rn(8) & (kind == AF_INT ? 3 : 7) : 0;
	if (deep)
	{
		nfn_ = ncal_ = 2;
		gen_deep(deep, seed & 1);
	}
	leaky_ = rn(2);
	a.wild = wild_ || odd_;
	loc_ = nfn_;
	lv_ = loc_ + (hle_ ? 5 : 0);
	lane_ = lv_ + (leaf_ ? 4 : 0);
	for (u32 k = 0; k < N_LANE && vec_; k++)
		lb_[k] = 1 + (k + seed) % 12;
	for (u32 i = 0; i < ncal_ && !deep; i++)
		odd_ && i && rn(3) ? gen_odd(i) : gen_fn(i, size);
	if (nfn_ > ncal_)
		gen_ptr(ncal_);
	res_ = 0;
	u32 cyc = 0;
	if (hle_)
		gen_hle(cyc);
	if (leaf_)
		gen_leaves();
	if (vec_)
		gen_lanes();
	verify(pc_ < P_CODE + 0x20000);
	for (u32 i = 0; i < nfix; i++)
	{
		const fixup& x = fix_[i];
		const u32 t = fpc_[x.fn], o = x.pc & 0x01FFFFFF;
		if (x.k == 2)
		{
			g_w32(o, g_r32(o) | t >> 16);
			g_w32(o + 4, g_r32(o + 4) | (t & 0xFFFF));
		}
		else
			patch(x.pc, t);
	}
	a.ncode = (pc_ - P_CODE) / 4;
	aot_config_init(a.c);
	a.c.assume &= ~(u32)AA_DIV_DEFINED;//(the programs divide by anything)
	aot_prog_init(a.p, &a.c);
	//gqr0 is known , gqr2 to some , gqr3 to nobody
	a.c.gqr_set = (u8)(1 | (rn(2) ? 4 : 0));
	a.c.gqr[0] = 0;
	a.c.gqr[2] = 0x05060506;
	a.c.vars_all = seed & 1;
	if (hle_)
	{
		char t[256];
		hle_lines({ fpc_[loc_], fpc_[loc_ + 1], fpc_[loc_ + 2], cyc, 0 }, t, sizeof(t));
		verify(aot_config_parse(a.c, t, err, sizeof(err)));
	}
	//(small enough to be part of who calls them : calls some of the times)
	for (u32 k = 0; k < N_LANE && vec_ && (seed & 2); k++)
	{
		char t[32];
		snprintf(t, sizeof(t), "fn %08X noinline\n", fpc_[lane_ + k]);
		verify(aot_config_parse(a.c, t, err, sizeof(err)));
	}
	for (u32 i = 0; i < nsaid; i++)
		line(a, said_[i], rn(3) ? "mmio pipe" : rn(2) ? "mixed"
		                                              : "mmio");
	//(NGC_AF_VARS=<n> : at most , to find whether it's them)
	if (const char* t = getenv("NGC_AF_VARS"))
		a.c.variants = (u32)atoi(t);
	tables(a.p, pc_);
	a.want = ss_all();
	//(some fprs aren't left as f32s)
	a.p.f64s = vec_ && (seed & 1) ? seed * 0x9E3779B1u >> 18 : 0u;
}
void af_free(af_prog& a)
{
	aot_prog_free(a.p);
	aot_config_free(a.c);
}

//---- summaries ---- liveness over the insns , not the analyser's (gc/aot) : another way to the same sets
static void rs_set(const gisa::regset& r, sset& s, bool all)
{
	s = ss_none();
	s.m[0] = r.gprs | (u64)r.fps0 << 32;
	s.m[1] = r.fps1;
	for (u32 c = 0; c < 8; c++)
	{
		const u32 m = (r.crbits >> (28 - 4 * c)) & 15;
		if (all ? m == 15 : m != 0)
			ss_add(s, S_CR + c);
	}
	static const u32 xs[][2] = { { S_CA, gisa::XS_CA }, { S_OV, gisa::XS_OV }, { S_SO, gisa::XS_SO }, { S_LR, gisa::XS_LR }, { S_CTR, gisa::XS_CTR }, { S_FPSCR, gisa::XS_FPSCR }, { S_MSR, gisa::XS_MSR }, { S_HID2, gisa::XS_HID2 }, { S_XERBC, gisa::XS_BC } };
	for (u32 i = 0; i < sizeof(xs) / sizeof(xs[0]); i++)
		if (r.xs & xs[i][1])
			ss_add(s, xs[i][0]);
	for (u32 i = 0; i < 8; i++)
		if (r.xs & ((u32)gisa::XS_GQR0 << i))
			ss_add(s, S_GQR + i);
}
static sset fn_live(const aot_prog& p, u32 i, const sset& ret, bool down, aot_prog* q)
{
	const aot_fn& f = p.fn[i];
	static sset in[4096];
	for (u32 b = 0; b < f.nb; b++)
		in[b] = ss_none();
	sset back = ss_none();//brought back for a tail call's target to read : what it was entered w/
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 b = f.nb; b-- > 0;)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			sset l = ss_none();
			if (k.fall != AOT_NONE)
				l = in[k.fall];
			if (k.taken != AOT_NONE)
				ss_or(l, in[k.taken]);
			if (k.jt != AOT_NONE)
				for (u32 j = 0; j < p.jt[k.jt].nt; j++)
					ss_or(l, in[p.tgt[p.jt[k.jt].t0 + j]]);
			if (k.fl & AB_RET)
				ss_or(l, ret);
			if (k.site != AOT_NONE)
			{
				const aot_site& s = p.site[k.site];
				const bool tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
				aot_sum& t = q->fn[p.tgt[s.t0]].sum;
				if (down)
					ss_or(t.live_out, tail ? ret : l);
				ss_or(l, t.in);
				if (tail)
					ss_or(l, ret);
			}
			for (u32 j = k.ng; j-- > 0;)
			{
				const u32 a = k.pc + 4 * j, x = g_r32(a & 0x01FFFFFF), g = gisa::decode(x);
				gisa::defuse d = gisa::ud(g, x);
				if (d.fpx0 && !(p.mtag & MT_FPX0))
					d.def.fps0 = d.def.fps1 = 0;
				sset u, w1;
				rs_set(d.use, u, false);
				rs_set(d.def, w1, true);
				const u8 sv = save_[(a - P_CODE) / 4];
				//a save reads nothing for the function , what it restores was never gone
				if (sv == 1)
				{
					u = ss_none();
					ss_add(u, s_gpr(1));
					if ((x >> 21 & 31) == 0)
						ss_add(u, s_gpr(0));
					if (g == gisa::GOP_psq_st)
						ss_add(u, S_GQR);
				}
				for (u32 y = 0; sv == 2 && y < S_GUEST_END; y++)
					if (ss_has(l, y) && ss_has(w1, y))
						ss_add(back, y);
				ss_andn(l, w1);
				ss_or(l, u);
				if (sv == 2 && (g == gisa::GOP_lfd))
					ss_del(l, s_ps0(x >> 21 & 31));
			}
			if (!ss_eq(l, in[b]))
			{
				in[b] = l;
				chg = true;
			}
		}
	}
	ss_or(back, in[0]);
	return back;
}
//the memory an insn gets to : its function's own frame (and maybe what it was called w/ on the stack) , r13's window , or through a
//pointer , anything : who calls it may have said where in the frame something is to go
static void mem_set(u32 x, u8* rd, u8* wr)
{
	const gisa::op_desc& d = gisa::desc(gisa::decode(x));
	const u32 b = x >> 16 & 31;
	const bool st = (d.flags & gisa::F_STORE) != 0, own = b == 1 && !(d.mem & gisa::MF_X);
	if (!st && !(d.flags & gisa::F_LOAD))
		return;
	(st ? *wr : *rd) |= own ? 1u << AMC_STACK | (st ? 0u : 1u << AMC_UNK) : b == 13 && !(d.mem & gisa::MF_X) ? 1u << AMC_SDA
	                                                                                                         : AMC_ALL & ~(1u << AMC_STACK);
}
//an address of its frame gets somewhere (r1 read by more than an access off it , the frame's own steps) : a callee may write in there
static bool sp_out(const aot_prog& p, const aot_fn& f)
{
	bool r = false;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 j = 0; j < p.blk[f.b0 + b].ng; j++)
		{
			const u32 x = g_r32((p.blk[f.b0 + b].pc + 4 * j) & 0x01FFFFFF), g = gisa::decode(x), fl = gisa::desc(g).flags;
			const gisa::defuse d = gisa::ud(g, x);
			if (!(d.use.gprs & 2))
				continue;
			if (fl & (gisa::F_LOAD | gisa::F_STORE))
				r |= (fl & gisa::F_STORE) && !(fl & gisa::F_FPU) && (x >> 21 & 31) == 1 && g != gisa::GOP_stwu;
			else
				r |= d.def.gprs != 2;
		}
	return r;
}
void af_sums(af_prog& a)
{
	aot_prog& p = a.p;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		aot_sum& s = p.fn[i].sum;
		s.ok = true;
		s.in = s.out = s.chg = s.live_out = s.saves = ss_none();
		s.mrd = s.mwr = 0;
		p.fn[i].fa.ins = false;//(nothing of it is the analyser's)
		p.fn[i].fl |= sp_out(p, p.fn[i]) ? (u32)AFN_ESC : 0u;
	}
	for (bool chg = true; chg;)
	{
		chg = false;
		for (u32 i = 0; i < p.fn.n; i++)
		{
			aot_fn& f = p.fn[i];
			sset o = ss_none(), t = ss_none();//t : what a tail call changes , behind the restores
			u8 rd = 0, wr = 0;
			f.sum.saves = ss_none();
			for (u32 b = 0; b < f.nb; b++)
			{
				const aot_blk& k = p.blk[f.b0 + b];
				for (u32 j = 0; j < k.ng; j++)
				{
					const u32 pc = k.pc + 4 * j, x = g_r32(pc & 0x01FFFFFF);
					sset d;
					mem_set(x, &rd, &wr);
					rs_set(gisa::ud(gisa::decode(x), x).def, d, false);
					if (save_[(pc - P_CODE) / 4] == 2)
						ss_or(f.sum.saves, d);
					else
						ss_or(o, d);
				}
				if (k.site != AOT_NONE)
				{
					const aot_site& c = p.site[k.site];
					const aot_sum& q = p.fn[p.tgt[c.t0]].sum;
					ss_or(c.kind == LE_TAIL || c.kind == LE_ITAIL ? t : o, q.out);
					rd |= q.mrd & ~(1u << AMC_STACK);
					wr |= q.mwr & ~(1u << AMC_STACK);
				}
			}
			sset w = o;
			ss_or(w, f.sum.saves);
			ss_or(w, t);
			for (u32 b = 0; b < f.nb; b++)
				if (p.blk[f.b0 + b].site != AOT_NONE)
					ss_or(w, p.fn[p.tgt[p.site[p.blk[f.b0 + b].site].t0]].sum.chg);
			ss_andn(o, f.sum.saves);
			ss_or(o, t);
			ss_del(o, s_gpr(1));
			const sset in = fn_live(p, i, ss_none(), false, &p);
			chg |= !ss_eq(o, f.sum.out) || !ss_eq(in, f.sum.in) || !ss_eq(w, f.sum.chg) || rd != f.sum.mrd || wr != f.sum.mwr;
			f.sum.mrd = rd;
			f.sum.mwr = wr;
			f.sum.out = o;
			f.sum.chg = w;
			f.sum.in = in;
		}
	}
	//what is looked at in the end : some of it
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (rn(2) && s != s_gpr(1))
			ss_del(a.want, s);
	p.fn[0].sum.live_out = a.want;
	for (u32 n = 0; n <= p.fn.n; n++)
		for (u32 i = 0; i < p.fn.n; i++)
			fn_live(p, i, p.fn[i].sum.live_out, true, &p);
	//(one that is brought back , but nobody needs it : the ret doesn't look at it , it may be anything)
	for (u32 i = 0; i < p.fn.n; i++)
	{
		sset x = p.fn[i].sum.saves;
		ss_andn(x, p.fn[i].sum.live_out);
		ss_or(p.fn[i].sum.out, x);
	}
}

//other conventions than those aot_conv_make took (some of the times) , w/ its rules : a function's arguments are among what it reads , in any
//register calls don't keep , both if it brings them back ; the results in the same places in all functions , told or not in all
static void conv_mix(aot_prog& p)
{
	if (!p.conv.n || rn(4) == 0)
		return;
	const u32 g0 = rn(4), d0 = rn(8), no = rn(16), told = rn(4);
	static const u8 o[] = { 3, 4, S_PS0 + 1, S_PS1 + 1 };
	for (u32 i = 0; i < p.fn.n; i++)
	{
		nir_conv& c = p.conv[i];
		const aot_sum& s = p.fn[i].sum;
		const nir_conv was = c;
		if (!s.ok || !(was.ni | was.no))
			continue;
		memset(&c, 0, sizeof(c));
		u32 g = rn(4), d = rn(8), ng = 0, nd = 0;
		const u32 few = rn(3);
		//(a told lr has its place : who goes on in here tells it too)
		u32 room = CV_IN;
		for (u32 k = 0; k < was.ni; k++)
			room -= (was.in[k].fl & CVF_TOLD) && told;
		for (u32 x = 0; x < S_FPSCR; x++)
		{
			const cv_pl* q = 0;
			for (u32 k = 0; k < was.ni; k++)
				q = was.in[k].slot == x ? &was.in[k] : q;
			cv_pl y = { (u8)x, HR_NONE, 0, 0, 0 };
			if (q && (q->fl & (CVF_TOLD | CVF_KNOWN)))
			{
				if ((q->fl & CVF_TOLD) ? told != 0 : rn(4) != 0)
					if ((q->fl & CVF_TOLD) || c.ni < room)
						c.in[c.ni++] = *q;
				continue;
			}
			const bool r = x < S_GPR + 32 || x == S_LR, f = x >= S_PS0 && x < S_PS1 + 32;
			if (c.ni == room || !ss_has(s.in, x) || (!r && !f) || (r ? ng == 4 : nd == 8) || rn(few + 1))
				continue;
			y.hr = r ? mk_hr(A32C_G, (g + ng++) & 3) : mk_hr(A32C_D, (d + nd++) & 7);
			y.fl = (ss_has(s.chg, x) && !ss_has(s.out, x)) || !rn(6) ? CVF_BOTH : 0;
			c.in[c.ni++] = y;
		}
		for (u32 k = 0; k < was.no; k++)
			for (u32 j = 0; j < 4; j++)
				if (was.out[k].slot == o[j] && (no >> j & 1))
				{
					c.out[c.no] = was.out[k];
					c.out[c.no++].hr = j < 2 ? mk_hr(A32C_G, (g0 + j) & 3) : mk_hr(A32C_D, (d0 + j) & 7);
				}
	}
}
//some of the calls through pointers may go anywhere , whoever they reach is called by anybody , a few more besides (a third of the times
//all is known) . as_observed : true of all of them
static void open_edges(af_prog& a)
{
	aot_prog& p = a.p;
	//(the ones of the time before)
	for (u32 i = 0; i < p.site.n; i++)
		if (aot_site& s = p.site[i]; !s.nt)
		{
			s.nt = 1;
			s.all = true;
		}
	a.c.junk = false;
	aot_graph(p);
	if (!rn(3))
		return;
	const u32 few = 1 + rn(3);
	for (u32 i = 0; i < p.site.n; i++)
	{
		aot_site& s = p.site[i];
		if ((s.kind != LE_IND && s.kind != LE_ITAIL) || !s.nt || rn(few))
			continue;
		aot_fn& c = p.fn[p.tgt[s.t0]];
		c.fl = (c.fl & ~(u32)AFN_CALLERS) | AFN_TAKEN;
		s.nt = 0;
		s.all = false;
		af_st.open++;
	}
	for (u32 i = 1; i < p.fn.n; i++)
		if (!rn(12))
			p.fn[i].fl = (p.fn[i].fl & ~(u32)AFN_CALLERS) | AFN_TAKEN;
	aot_graph(p);
	a.c.junk = rn(3) != 0;
	a.c.assume |= a.c.junk ? (u32)AA_OBSERVED : 0u;
}
//the analyser's (aot_facts , aot_sums) for the same want
bool af_gst;
void af_own(af_prog& a, u32 assume)
{
	aot_prog& p = a.p;
	jit_fp_set(a.fp);
	//(who calls reads all there is)
	a.c.assume = assume & ~(u32)(AA_HLE_ABI | AA_DIV_DEFINED);
	if (a.kind != AF_FAST)
		a.c.assume &= ~(u32)AA_PS1_SINGLE;
	//(some of the passes left out , half of the times . NGC_AF_NOPASS=<bits> : those)
	a.c.nopass = rn(2) ? fz_wide(fz_rnd()) & aot_pass_all() : 0;
	if (const char* t = getenv("NGC_AF_NOPASS"))
		a.c.nopass = strtoull(t, 0, 0);
	p.want = a.want;
	p.gqr_boot = 1;//(start_state)
	aot_vars_none(p);
	for (u32 i = 1; i < p.fn.n; i++)
		p.fn[i].fl |= AFN_CALLERS;
	open_edges(a);
	aot_prove(p);
	//(what goes through pointers goes to ram : said of some)
	if (rn(2))
	{
		avec<u32> at;
		memset(&at, 0, sizeof(at));
		for (u32 i = 0; i < p.acc.n; i++)
		{
			const gisa::op_desc& d = gisa::desc(gisa::decode(g_fetch32(p.acc[i].pc)));
			if (p.acc[i].cls == AMC_PTR && !(p.acc[i].fl & AAC_LINE) && (d.flags & (gisa::F_LOAD | gisa::F_STORE)) && !(d.mem & (gisa::MF_BR | gisa::MF_RESV | gisa::MF_CL | gisa::MF_EC)) && !rn(4))
				av_add(at) = p.acc[i].pc;
		}
		std::sort(at.p, at.p + at.n);
		for (u32 i = 0; i < at.n; i++)
			if (!i || at[i] != at[i - 1])
				line(a, at[i], low_ && !(gisa::desc(gisa::decode(g_fetch32(at[i]))).flags & gisa::F_FPU) && rn(2) ? "ram" : "mixed");
		av_free(at);
		aot_prove(p);
	}
	for (u32 i = 0; i < p.acc.n && af_gst; i++)
		if ((p.acc[i].fl & AAC_WR) && p.acc[i].cls == AMC_PTR)
			av_add(p.gst) = p.acc[i].pc;
	std::sort(p.gst.p, p.gst.p + p.gst.n);
	conv_mix(p);
	a.nconv = p.conv.n;
	a.own = true;
	for (u32 i = 0; i < p.conv.n; i++)
	{
		af_st.cin += p.conv[i].ni;
		af_st.cout += p.conv[i].no;
	}
	af_st.vars += p.fn.n - p.nbase;
	for (u32 i = 0; i < p.site.n; i++)
		af_st.inl += p.site[i].inl;
	af_st.hsp += p.hs.n != 0;
	af_st.hss += p.hs.n;
	for (u32 i = 0; i < p.fn.n; i++)
	{
		af_st.hsf += p.fn[i].nh != 0;
		af_st.hsl += (p.fn[i].fl & AFN_HLR) != 0;
	}
	for (u32 i = 0; i < p.bs0; i++)
	{
		af_st.hle += p.site[i].hle == AHS_ON;
		af_st.hleno += p.site[i].hle == AHS_NO;
	}
	for (u32 i = 0; i < p.nbase; i++)
		af_st.consts += p.fn[i].sum.nk != 0;
	for (u32 i = 0; i < p.var.n; i++)
		af_st.lean += p.var[i].lean;
	for (u32 i = 0; i < p.nbase; i++)
	{
		sset ji, jo;
		aot_junk(p, i, &ji, &jo);
		af_st.junk += ss_any(ji) || ss_any(jo);
	}
}

//---- running ----
struct mstate
{
	u64 s[S_GUEST_END];
	u64 cyc;
	u32 fuel, pc;
	u32 wptr, bursts, fill, sum;//the pipe
};
static mstate m0, m1;
static u8 *win0, *win1, *stk0, *stk1;
static u8* cpu0;
#define CPU_BYTES offsetof(gc_context, cp)
static nir_arena *ar, *ar2;
static irx* X[FUEL + 8];
static nfn F[MAXV];
static void* Fm[MAXV];
static af_prog* cur;
static u32 depth_, way_;

//an empty pipe
static void pipe_start()
{
	gp_reset();
	WriteMem32(0xCC00300C, P_FIFO);
	WriteMem32(0xCC003010, P_FIFO + FIFO - 32);
	WriteMem32(0xCC003014, P_FIFO);
	g_fill(P_FIFO, 0, FIFO);
}
static void pipe_take(mstate& m)
{
	gc_context* c = gc_ctx();
	gp_settle();
	m.wptr = c->pi.fifo_wptr;
	m.bursts = c->gp_bursts;
	m.fill = c->gp_fill;
	m.sum = 0;
	//(past the wptr : what was there before it wrapped , or bytes written ahead)
	const u32 at = (m.wptr & PI_FIFO_ADDR) - P_FIFO, ahead = GP_ARM_MIN + GP_BATCH * GP_BURST;
	for (u32 i = 0; i < FIFO; i++)
		if (i < at || (m.bursts * GP_BURST >= FIFO && i >= at + ahead))
			m.sum = m.sum * 0x01000193 + g_r8(P_FIFO + i);
	for (u32 i = 0; i < m.fill; i++)
		m.sum = m.sum * 0x01000193 + *gp_ptr(c, i, 1);
}
static f64 fval()
{
	return ((s32)(fz_rnd() & 0xFFF) - 2048) / 4.0;
}
static void start_state(const af_prog& a)
{
	gc_context* c = gc_ctx();
	fz_state();
	c->fpscr &= ~(FPSCR_RN | FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE);
	fesetround(FE_TONEAREST);
	c->fpden[0] = c->fpden[1] = 0;
	if (a.kind == AF_FAST)
	{
		for (u32 i = 0; i < 64; i++)
		{
			const f64 v = fval();
			memcpy((i & 1) ? &c->fpr[i >> 1].ps1 : &c->fpr[i >> 1].ps0, &v, 8);
		}
		for (u32 x = 0; x < FZ_WIN_SIZE; x += 4)
			g_w32((FZ_WIN & 0x1FFFFFFF) + x, (g_r32((FZ_WIN & 0x1FFFFFFF) + x) & 0x83FFFFFF) | 0x3C000000);
	}
	c->gpr[1] = P_SP;
	c->gpr[13] = P_SDA;
	c->gpr[27] = 8 * rn(16);
	for (u32 i = 28; i < 32; i++)
		c->gpr[i] = P_WIN + 0x100 * rn(8) + (a.kind == AF_FAST && i > 29 ? 0x2000 * (i - 29) : 0);
	c->spr_lr = P_STOP;
	static const u32 q[8] = { 0, 0x00050005, 0x05060506, 0x3F043F04, 0, 0, 0, 0 };
	for (u32 i = 0; i < 8; i++)
		c->spr_gqr[i] = q[i];
	//(255 sets are known by the mode tag , the random states have filled it : psq would be the interpreter's)
	mtag_reset();
	mtag_update();
	g_fill((P_SP & 0x01FFFFFF) - STK, 0x5A, STK + 64);
	//(who goes back past its caller from the entry : a frame above it)
	g_w32(P_SP & 0x01FFFFFF, P_SP + 16);
	g_w32((P_SP & 0x01FFFFFF) + 20, P_STOP);
	g_w32(P_SDA & 0x01FFFFFF, FUEL);
	c->scyc = 1000;
	c->snext = 1ull << 60;
	c->pc = c->npc = a.p.fn[0].pc;
}
static void st_take(mstate& m, u8* win, u8* stk)
{
	for (u32 s = 0; s < S_GUEST_END; s++)
		m.s[s] = slot_ld(s);
	m.cyc = gc_ctx()->scyc;
	if (cur->pipe)
		pipe_take(m);
	m.pc = gc_ctx()->pc;
	m.fuel = g_r32(P_SDA & 0x01FFFFFF);
	memcpy(win, gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), FZ_WIN_SIZE);
	memcpy(stk, gptr((P_SP & 0x01FFFFFF) - STK, STK), STK);
}
static void st_keep(bool save, u8* win)
{
	if (save)
	{
		memcpy(cpu0, gc_ctx(), CPU_BYTES);
		memcpy(win, gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), FZ_WIN_SIZE);
		return;
	}
	memcpy(gc_ctx(), cpu0, CPU_BYTES);
	memcpy(gptr(FZ_WIN & 0x01FFFFFF, FZ_WIN_SIZE), win, FZ_WIN_SIZE);
	g_fill((P_SP & 0x01FFFFFF) - STK, 0x5A, STK + 64);
	//(who goes back past its caller from the entry : a frame above it)
	g_w32(P_SP & 0x01FFFFFF, P_SP + 16);
	g_w32((P_SP & 0x01FFFFFF) + 20, P_STOP);
	g_w32(P_SDA & 0x01FFFFFF, FUEL);
	mtag_gqr_changed();
	mtag_update();
	fesetround(FE_TONEAREST);
}
//a psq of an unknown gqr goes through the interpreter , nans and such come out as its , not the fast row's : so does the
//reference then
static u8 noq_[0x20000 / 4];
static bool isref_;
static bool noq2_;//all of the function's copies too : made again once it is known where
static lift_fn* psq_fn;
static bool l_refpsq(lctx& L)
{
	return !((isref_ || noq2_) && noq_[(L.gpc - P_CODE) / 4]) && psq_fn(L);
}
static const u16 psq_ops[] = { gisa::GOP_psq_l, gisa::GOP_psq_lu, gisa::GOP_psq_lx, gisa::GOP_psq_lux, gisa::GOP_psq_st, gisa::GOP_psq_stu, gisa::GOP_psq_stx, gisa::GOP_psq_stux };
static bool is_psq(u32 g)
{
	for (u32 i = 0; i < 8; i++)
		if (psq_ops[i] == g)
			return true;
	return false;
}
static void psq_hook(bool on)
{
	lift_init();
	if (on)
		psq_fn = lift_table.f[gisa::GOP_psq_l];
	for (u32 i = 0; i < 8; i++)
		lift_table.f[psq_ops[i]] = on ? l_refpsq : psq_fn;
}
//.. it stays a call where that would be in a function that is part of another : nobody leaves those (the program has no such insn there ,
//its copy knows the gqr) . was : as it is , for after it
static void noq_calls(aot_prog& p, avec<u8>& was)
{
	was.n = 0;
	for (u32 i = 0; i < p.site.n; i++)
		av_add(was) = p.site[i].inl;
	for (bool any = true; any;)
	{
		any = false;
		for (u32 i = 0; i < p.site.n; i++)
		{
			if (!p.site[i].inl)
				continue;
			const aot_fn& f = p.fn[p.tgt[p.site[i].t0]];
			bool out = false;
			for (u32 b = f.b0; b < f.b0 + f.nb; b++)
			{
				for (u32 k = 0; k < p.blk[b].ng; k++)
					out |= noq_[(p.blk[b].pc - P_CODE) / 4 + k] != 0;
				out |= p.blk[b].site != AOT_NONE && !p.site[p.blk[b].site].inl;
			}
			p.site[i].inl = !out;
			any |= out;
		}
	}
}
struct tpt//the reference was here
{
	u64 cyc;
	u32 pc;
};
static std::vector<tpt> trace_;
static bool trc_;
static u64 less_;//passes left out besides
//the exceptions' handler : an lfs that isn't aligned is done (the register has a single then , the code after it knows that) , a
//stfd , a trap skipped
static void exc()
{
	gc_context* c = gc_ctx();
	const u32 v = c->pc & 0xFFFFF;
	//(af_far : the entry's too)
	c->pc = c->pc == P_STOP + 4 ? P_STOP : c->pc;
	if (!exc_ || (c->pc != v && c->pc != (v | 0xFFF00000)) || (v != 0x600 && v != 0x700 && v != 0xC00))
		return;
	const u32 x = g_r32(c->spr_srr0 & 0x01FFFFFF);
	if (v == 0x600 && x >> 26 == 48)
	{
		const u64 y = g_r32((c->gpr[(x >> 16) & 31] + (x & 0xFFFF)) & 0x01FFFFFC) & 0x83FFFFFF;
		u64 d;
		ev_fflds(&d, &y, 0);
		memcpy(&c->fpr[(x >> 21) & 31].ps0, &d, 8);
		memcpy(&c->fpr[(x >> 21) & 31].ps1, &d, 8);
	}
	c->pc = c->npc = c->spr_srr0 + (v == 0xC00 ? 0 : 4);
	c->msr = c->spr_srr1;
	mtag_update();
}
//by the reference from the context on , to the end
static bool ref_run(bool lifters)
{
	gc_context* c = gc_ctx();
	isref_ = true;
	for (u32 n = 0; c->pc != P_STOP; n++)
	{
		if (trc_)
			trace_.push_back({ c->scyc, c->pc });
		exc();
		if (trc_ && trace_.back().pc != c->pc)
			trace_.push_back({ c->scyc, c->pc });
		if (c->pc == P_STOP)
			break;
		if (n > 4000000 || c->pc < P_CODE || c->pc >= P_CODE + 4 * cur->ncode)
		{
			//(a counter overwritten through an address : it goes on for ever , nothing to compare)
			if (cur->wild || n > 4000000)
				af_st.lost++;
			else
				printf("  af : lost at %08X\n", c->pc);
			return false;
		}
		if (lifters)
			irint_region(0);
		else
			irint_interp_blk();
	}
	isref_ = false;
	return true;
}
template<typename T>
static T* cp(u8*& m, const T* s, u32 n)
{
	T* d = (T*)m;
	memcpy((void*)d, s, n * sizeof(T));
	m += (n * sizeof(T) + 15) & ~15u;
	return d;
}
static void freeze(u32 i, const nfn& f)
{
	free(Fm[i]);
	u8* m = (u8*)malloc(f.nn * (sizeof(irn) + 8) + f.nseq * 2 + f.nb * sizeof(irb) + f.npred * 2 + f.npool * 8 + f.ng * sizeof(ginsn) + f.neff * sizeof(ir_eff) + 256);
	verify(m != 0);
	Fm[i] = m;
	nfn& d = F[i];
	memset((void*)&d, 0, sizeof(d));
	d.props = f.props;
	d.fr = f.fr;
	d.pc0 = f.pc0;
	d.mtag = f.mtag;
	d.n = cp(m, f.n, f.nn);
	d.pool = cp(m, f.pool, f.npool);
	d.b = cp(m, f.b, f.nb);
	d.g = cp(m, f.g, f.ng);
	d.aux = cp(m, f.aux, f.nn);
	d.gidx = cp(m, f.gidx, f.nn);
	d.vmap = cp(m, f.vmap, f.nn);
	d.seq = cp(m, f.seq, f.nseq);
	d.pred = cp(m, f.pred, f.npred);
	d.eff = cp(m, f.eff, f.neff);
	d.neff = f.neff;
	d.nn = f.nn;
	d.nseq = f.nseq;
	d.nb = f.nb;
	d.npred = f.npred;
	d.npool = f.npool;
	d.ng = f.ng;
}
//---- as linked code ----
#define NCODE (24u << 20)
static an_mod nm;
static u8* ncode_;
#if NGC_JIT_A32
static u32 nat_pc_;
//a fault in there : where , and the end of it
static void on_segv(int sig, siginfo_t* si, void* uc)
{
	const u32* const r = (const u32*)&((ucontext_t*)uc)->uc_mcontext.arm_r0;
	const u32 at = aot_image_at(r[15]);
	u32 k = 0;
	while (k + 1 < nm.fn.n && nm.fn[k + 1].at <= at)
		k++;
	printf("  af : signal %d , %p : code + %X , in %08X.%u (+ %X) , entered at %08X\n   ", sig, si->si_addr, at, nm.fn[k].pc, nm.fn[k].var, nm.fn[k].at, nat_pc_);
	for (u32 i = 0; i < 15; i++)
		printf(" %X", r[i]);
	printf("\n");
	fflush(stdout);
	_exit(1);
}
static void nat_guard(bool on)
{
	static u8 st[1 << 16];
	//(af_init's is on around all of them)
	static struct sigaction was[2][2];
	static u32 deep;
	if (!on)
	{
		deep--;
		sigaction(SIGSEGV, &was[deep][0], 0);
		sigaction(SIGILL, &was[deep][1], 0);
		return;
	}
	verify(deep < 2);
	stack_t s;
	memset(&s, 0, sizeof(s));
	s.ss_sp = st;
	s.ss_size = sizeof(st);
	sigaltstack(&s, 0);
	struct sigaction a;
	memset(&a, 0, sizeof(a));
	a.sa_sigaction = on_segv;
	a.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigaction(SIGSEGV, &a, &was[deep][0]);
	sigaction(SIGILL, &a, &was[deep][1]);
	deep++;
}
#endif
static bool nat_start()
{
	if (!ncode_)
	{
		void* p = mmap(0, NCODE, PROT_READ | PROT_WRITE | (NGC_JIT_A32 ? PROT_EXEC : 0), MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED)
			return false;
		ncode_ = (u8*)p;
	}
	an_free(nm);
	an_init(nm, ncode_, NCODE, (u64)(uintptr_t)ncode_);
	return true;
}
//its text parsed : the same text , and the validators' word for it
static bool text_ok(const nfn& f)
{
	static char t[2][4 << 20];
	nfn g;
	nfn_init(g, ar2);
	const u32 n = nir_print(f, t[0], sizeof(t[0]));
	if (n >= sizeof(t[0]))
		return true;
	if (!nir_parse(g, t[0], err, sizeof(err)))
		return false;
	cfg_build(g);
	if (!nir_validate(g, err, sizeof(err)) || (!(g.props & P_GRA) && !ra_validate(g, *g.hd, err, sizeof(err))) || !aot_frame_valid(g, err, sizeof(err)))
		return false;
	nir_print(g, t[1], sizeof(t[1]));
	snprintf(err, sizeof(err), "another text");
	return !strcmp(t[0], t[1]);
}
static bool over_;//a function has more ir than there is room for : nullGC skips it (AFN_BIG) , here its whole program
static bool compile(af_prog& a, u32 way, bool say)
{
	over_ = false;
	if ((way & AW_NATIVE) && !nat_start())
		return false;
	if (way & AW_LR)
		a.c.assume &= ~(u32)AA_LR_PAIRED;
	else
		a.c.assume |= AA_LR_PAIRED;
	//(no conventions then)
	a.p.conv.n = way & AW_LR ? 0 : a.nconv;
	//(an lr goes w/ that)
	if (a.own)
		aot_hsaves(a.p);
	verify(a.p.fn.n <= MAXV);
	const u64 np = ((way & AW_SUMS) ? a.c.nopass : 0) | less_;
	for (u32 i = 0; i < a.p.fn.n; i++)
	{
		nfn f;
		f.ar = ar;
		bool ok = aot_ir(f, a.p, a.p.fn[i].base, a.p.fn[i].var, (way & AW_SUMS) ? AIR_AFTER : AIR_BEFORE, err, sizeof(err));
		if (ok && a.pipe)
		{
			bool p = false, h = false;
			for (u32 k = 0; k < f.nseq; k++)
			{
				p |= f.n[f.seq[k]].op == OP_gp_open;
				h |= f.n[f.seq[k]].op == OP_gblk && f.vmap[f.seq[k]] != NIR_NOSMAP;
			}
			af_st.piped += p;
			af_st.held += p && h;
		}
		if (ok && (way & AW_COMPACT))
			ok = nir_compact(f);
		if (ok)
		{
			//(out of ssa it is M still : the values over blocks in names , or in the slots that hold them)
			if (way & AW_OSSA)
			{
				static const jit_pass* const po[] = { &P_ossa };
				const jit_profile pr = { "aot_ossa", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, po, 1, true, true };
				ok = pm_run(f, pr, err, sizeof(err));
			}
			if (way & AW_PROMOTE)
			{
				//(what makes singles of doubles over blocks too : by the ops' own rules here , the final code runs on ARM only)
				static const jit_pass* const po[] = { &P_conv, &P_promote, &P_dce, &P_fp, &P_dce, &P_root, &P_dce, &P_sink, &P_dce, &P_fuse, &P_dce };
				const jit_profile pr = { "aot_promote", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, po, (u8)(np & ANP_SINK ? 7 : np & ANP_FUSE ? 9
				                                                                                                                                    : 11),
				                         true, true };
				ok = pm_run(f, pr, err, sizeof(err));
			}
			cfg_build(f);
			af_st.irfn++;
			if (f.ng > af_st.maxg)
				af_st.maxg = f.ng;
			af_st.nodes += f.nseq;
			for (u32 k = 0; k < f.ng; k++)
				af_st.psq += is_psq(f.g[k].gop);
			for (u32 k = 0; k < f.nseq; k++)
				if (f.n[f.seq[k]].op == OP_interp)
				{
					if (!is_psq(gisa::decode(f.aux[f.seq[k]])))
						continue;
					af_st.psqi++;
					noq_[(f.g[f.gidx[f.seq[k]]].gpc - P_CODE) / 4] = 1;
				}
			freeze(i, f);
			//(--fp exact isn't what the MiSTer runs , its code is bigger than the ids)
			if ((way & AW_FINAL) && (a.kind != AF_FPX || (way & AW_NATIVE)) && !aot_ir_final(f, err, sizeof(err), way & AW_NATIVE ? np & ~(u64)ANP_FRAME : np | ANP_FRAME))
			{
				//(some thousand insns of fp may take more nodes than there are ids : said , no failure)
				ok = strstr(err, "arena overflow") != 0 && f.ng > 3000;
				af_st.big += ok;
			}
			else if ((way & AW_NATIVE) && (!(way & AW_HOLES) || rn(4)))
			{
				ok = rn(4) || text_ok(f);
				if (ok && !an_add(nm, f, a.p.fn[i].var))
				{
					ok = false;
					snprintf(err, sizeof(err), "not encodable : %s", nir_fail_msg(f));
				}
			}
		}
		if (!ok)
		{
			over_ = !strcmp(err, "form: over the ir's capacities");
			af_st.big += over_;
			if (say && !over_)
				printf("  af : function %u of %u : %s\n", i, a.p.fn.n, err);
			return false;
		}
	}
	//(the side blocks alone go by the hints , a word of hardware has no fault of its own there)
	if (way & AW_NATIVE)
	{
		static aot_prog none;
		aot_hints_init(a.p);
		const bool ok = an_sides(nm, a.p, (way & AW_SUMS) ? AIR_AFTER : AIR_BEFORE, AOT_NONE, err, sizeof(err));
		aot_hints_init(none);
		if (!ok && say)
			printf("  af : %s\n", err);
		if (!ok)
			return false;
	}
	if ((way & AW_NATIVE) && !an_link(nm, P_CODE, a.ncode))
	{
		printf("  af : no link : %s\n", nm.why);
		return false;
	}
#if NGC_JIT_A32
	//(the last program's code was there)
	if (way & AW_NATIVE)
		__builtin___clear_cache((char*)ncode_, (char*)ncode_ + nm.c.len);
#endif
	//(NGC_AF_BIN=<file> : the code)
	if (const char* e = getenv("NGC_AF_BIN"))
		if (FILE* h = way & AW_NATIVE ? fopen(e, "wb") : 0)
		{
			fwrite(ncode_, 1, nm.c.len, h);
			fclose(h);
		}
	return true;
}
#if NGC_JIT_A32
static u64 nend_;//it should be done by then
static bool looked_;
static u32 turn_, looks_;//(af_turns) the look it is left at , how many there were
static bool nat_time()
{
	gc_context* c = gc_ctx();
	af_st.looks++;
	if (turn_)
	{
		c->snext = c->scyc;
		return ++looks_ == turn_ || c->scyc > nend_;
	}
	c->snext = c->scyc + (rn(4) ? rn(400) : rn(20));
	looked_ = true;
	return !rn(leave_) || c->scyc > nend_;
}
//each place it is left at the reference has been at , at the same time
static bool on_way(const gc_context* c)
{
	const auto i = std::upper_bound(trace_.begin(), trace_.end(), c->scyc, [](u64 v, const tpt& t) { return v < t.cyc; });
	u64 last = c->scyc;//of the ones before now the latest too
	for (size_t k = (size_t)(i - trace_.begin()); k-- && (last == c->scyc || trace_[k].cyc == last);)
	{
		if (trace_[k].pc + 4 * (u32)(c->scyc - trace_[k].cyc) == c->pc)
			return true;
		last = trace_[k].cyc;
	}
	return false;
}
static bool (*time0_)();//nullGC's own , af_term puts it back
//straight : nothing in between that has code
static bool nat_run(const af_prog& a, bool straight, bool say)
{
	gc_context* c = gc_ctx();
	an_time = nat_time;
	nend_ = 1000 + 4 * m0.cyc + 100000;
	c->snext = turn_ ? c->scyc : straight ? nend_
	                                      : c->scyc + rn(300);
	nm.room = straight || rn(4) ? 256u << 10 : rn(2048);
	bool own = true;//left by the code , not by the interpreter (it stops anywhere)
	for (u32 n = 0; c->pc != P_STOP; n++)
	{
		//(what a handler did goes on behind it , a fault has no place . an sc has)
		own &= (c->pc & 0xFFFFF) == 0xC00 || (c->pc >= P_CODE && c->pc < P_CODE + 4 * a.ncode);
		exc();
		if (c->pc == P_STOP)
			break;
		if (n > 4000000 || c->scyc > nend_ || c->pc < P_CODE || c->pc >= P_CODE + 4 * a.ncode)
		{
			if (say)
				printf("  af : native : lost at %08X\n", c->pc);
			return false;
		}
		const u32 was = c->pc;
		const u64 t = c->scyc;
		const bool mid = fn_of(was) == AOT_NONE;
		nat_pc_ = was;
		if ((straight || rn(4) || n > 100000) && an_run(nm))
		{
			af_st.nat++;
			af_st.res += mid;
			if (a.kind != AF_FAST && !on_way(c))
			{
				if (say)
					printf("  af : native : from %08X at %llu left at %08X , cycle %llu : the reference wasn't there\n", was, (unsigned long long)t, c->pc, (unsigned long long)c->scyc);
				return false;
			}
			own = true;
			//(it may stay where it is : its head looked first)
			if (turn_ || c->scyc != t || c->pc != was)
				continue;
		}
		//(another msr : no code for that)
		else if (turn_ && own && !((c->mtag ^ nm.mtag) & ~MT_QID))
		{
			if (say)
				printf("  af : native : no way in at %08X\n", was);
			return false;
		}
		own = false;
		for (u32 k = straight || rn(4) ? 1 : rn(8); k-- && c->pc != P_STOP;)
		{
			exc();
			if (c->pc == P_STOP)
				break;
			af_st.blks++;
			isref_ = true;
			if (a.kind == AF_FAST)
				irint_region(0);
			else
				irint_interp_blk();
			isref_ = false;
		}
	}
	return true;
}
#endif
static u32 run_fn(u32 i)
{
	verify(depth_ < FUEL + 8);
	if (!X[depth_])
		X[depth_] = irx_new();
	depth_++;
	const u32 k = irint_run(*X[depth_ - 1], F[i]);
	depth_--;
	return k;
}
//a callee : its ir , or the interpreter until it is back
static u32 hook(u32 to, u32 var)
{
	u32 i = fn_of(to);
	if (i == AOT_NONE || var >= cur->p.fn[i].nv || depth_ == FUEL + 8)
		return EK_STOPB;//(a wrong run)
	i = cur->p.var[cur->p.fn[i].v0 + var].at;
	af_st.vcalls += var != 0;
	af_st.calls++;
	if (!(way_ & AW_MIX) || rn(3))
		return run_fn(i);
	irint_args_ctx();
	gc_context* c = gc_ctx();
	const u32 lr = (u32)slot_ld(S_LR) & ~3u, sp = c->gpr[1];
	c->pc = c->npc = to;
	u32 n = 0;
	do
	{
		if (n++ > 4000000 || c->pc < P_CODE || c->pc >= P_CODE + 4 * cur->ncode)
			return EK_STOPB;
		//(--fp fast : its results , not the interpreter's)
		isref_ = true;
		if (cur->kind == AF_FAST)
			irint_region(0);
		else
			irint_interp_blk();
	}
	while (c->pc != lr || c->gpr[1] != sp);
	isref_ = false;
	return EK_RET;
}
static u32 diff(const af_prog& a, const sset& want, bool stack, bool say)
{
	u32 n = 0;
	char t[16];
	for (u32 s = 0; s < S_GUEST_END; s++)
	{
		if (!ss_has(want, s) || m0.s[s] == m1.s[s] || (s == S_FPSCR && a.kind == AF_FAST))
			continue;
		//(--fp fast : a load made a nan quiet)
		if (a.kind != AF_FPX && s >= S_PS0 && s < S_CR && (m0.s[s] ^ m1.s[s]) == 1ull << 51 && (m0.s[s] >> 52 & 0x7FF) == 0x7FF)
			continue;
		if (say && n < 8)
			printf("    %s %llX , ref %llX\n", slot_name(s, t), (unsigned long long)m1.s[s], (unsigned long long)m0.s[s]);
		n++;
	}
	if (m0.cyc != m1.cyc || m0.fuel != m1.fuel)
	{
		if (say)
			printf("    cycles %llu , ref %llu , fuel %u , ref %u\n", (unsigned long long)m1.cyc, (unsigned long long)m0.cyc, m1.fuel, m0.fuel);
		n++;
	}
	if (a.pipe && (m0.wptr != m1.wptr || m0.bursts != m1.bursts || m0.fill != m1.fill || m0.sum != m1.sum))
	{
		if (say)
			printf("    pipe : wptr %X , bursts %u , rest %u , sum %08X , ref %X %u %u %08X\n", m1.wptr, m1.bursts, m1.fill, m1.sum, m0.wptr, m0.bursts, m0.fill, m0.sum);
		n++;
	}
	for (u32 i = 0; i < FZ_WIN_SIZE; i += 4)
		if (memcmp(win0 + i, win1 + i, 4))
		{
			if (say && n < 8)
				printf("    window +%X %02X%02X%02X%02X , ref %02X%02X%02X%02X\n", i, win1[i], win1[i + 1], win1[i + 2], win1[i + 3], win0[i], win0[i + 1], win0[i + 2], win0[i + 3]);
			n++;
		}
	if (stack && memcmp(stk0, stk1, STK))
	{
		if (say)
			printf("    stack\n");
		n++;
	}
	return n;
}
//a nan came out w/ another sign , or another's bits (which operand's it is is up to the code) : a quantized store of it is another end of the range ,
//an integer made of it another one
static bool nan_signs()
{
	for (u32 s = S_PS0; s < S_CR; s++)
		if ((m0.s[s] ^ m1.s[s]) >> 63 && (m0.s[s] >> 51 & 0xFFF) == 0xFFF && (m1.s[s] >> 51 & 0xFFF) == 0xFFF)
			return true;
	for (u32 i = 0; i < FZ_WIN_SIZE; i += 4)
	{
		u32 a, b;
		memcpy(&a, win0 + i, 4);
		memcpy(&b, win1 + i, 4);
		if (a != b && (a & 0x7FC00000) == 0x7FC00000 && (b & 0x7FC00000) == 0x7FC00000)
			return true;
		//(the two ends of an integer's range)
		for (u32 k = 0; k < 6; k++)
		{
			const u32 n = k < 4 ? 8 : 16, m = (1u << n) - 1, at = k < 4 ? 8 * k : 16 * (k - 4), x = a >> at & m, y = b >> at & m, t = m >> 1;
			if ((x ^ y) == m && (x == 0 || y == 0 || x == t || y == t))
				return true;
		}
	}
	return false;
}
static u8* winS;
u32 af_run(af_prog& a, u32 way, bool say)
{
	gc_context* c = gc_ctx();
	cur = &a;
	way_ = way;
	jit_fp_set(a.fp);
	start_state(a);
	st_keep(true, winS);
	if (a.pipe)
		pipe_start();
	const bool fast = a.kind == AF_FAST;
	memset(noq_, 0, sizeof(noq_));
	noq2_ = false;
	if (!compile(a, way, say))
		return over_ ? 0 : 2;
	if (fast && a.p.fn.n > aot_nbase(a.p))
	{
		static avec<u8> was;
		noq_calls(a.p, was);
		noq2_ = true;
		const bool ok = compile(a, way, say);
		noq2_ = false;
		for (u32 i = 0; i < was.n; i++)
			a.p.site[i].inl = was[i];
		if (!ok)
			return over_ ? 0 : 2;
	}
	if (fast)
		irint_cache_drop();
	trace_.clear();
	trc_ = (way & AW_NATIVE) != 0;
	const u32 lost = af_st.lost;
	const bool rr = ref_run(fast);
	trc_ = false;
	if (!rr)
		return af_st.lost == lost;
	trace_.push_back({ c->scyc, c->pc });
	st_take(m0, win0, stk0);
	if (fast && !(way & ~(u32)AW_FINAL))
	{
		st_keep(false, winS);
		if (!ref_run(false))
			return 1;
		st_take(m1, win1, stk1);
		af_st.same += !diff(a, ss_all(), true, false);
	}
	af_st.insns += m0.cyc - 1000;
	st_keep(false, winS);
	if (a.pipe)
		pipe_start();
	if (way & AW_NATIVE)
	{
#if NGC_JIT_A32
		//(--fp fast : nans and such come out of vfp as others , a program where that shows by itself says nothing)
		if (fast)
		{
			const bool ok = nat_run(a, true, false);
			c->snext = 1ull << 60;
			st_take(m1, win1, stk1);
			if (!ok || diff(a, (way & AW_SUMS) ? a.want : ss_all(), !(way & AW_SUMS), getenv("NGC_AF_FP") != 0))
			{
				af_st.fpd++;
				//(but not if it comes of how singles are kept or what is calculated in them : it is right w/o that . other holes , other nans)
				if ((way & AW_HOLES) || (ok && nan_signs()))
					return 0;
				static const u64 sets[] = { ANP_FCONV | ANP_BITS | ANP_PAIRS, ANP_FCONV | ANP_BITS | ANP_PAIRS | ANP_SINK | ANP_IDIOM };
				for (const u64 no : sets)
				{
					st_keep(false, winS);
					less_ = no;
					bool same = compile(a, way, say);
					less_ = 0;
					same = same && nat_run(a, true, false);
					c->snext = 1ull << 60;
					st_take(m1, win1, stk1);
					if (!same || diff(a, (way & AW_SUMS) ? a.want : ss_all(), !(way & AW_SUMS), false))
						continue;
					if (say)
						printf("  af : kind %u way %X : right w/o f32s in the context only and pairs%s\n", a.kind, way, no & ANP_SINK ? " , sink and idiom" : "");
					return 1;
				}
				return 0;
			}
			st_keep(false, winS);
		}
		const bool ok = nat_run(a, false, say);
		if (!ok)
			return 1;
		c->snext = 1ull << 60;
		st_take(m1, win1, stk1);
		const u32 d = diff(a, (way & AW_SUMS) ? a.want : ss_all(), !(way & AW_SUMS), say);
		//(.. here , where the interpreter did other parts of it)
		if (d && fast && nan_signs())
		{
			af_st.fpd++;
			return 0;
		}
		if (d && say)
			printf("  af : kind %u way %X : native , %u differ\n", a.kind, way, d);
		return d ? 1 : 0;
#else
		return 0;
#endif
	}
	irint_call = hook;
	//(NGC_AF_T=<cycles> : the event then , to find where a run goes wrong)
	//(one that never ends is left too)
	c->snext = 1000 + 4 * m0.cyc + 100000;
	if (way & AW_EVENT)
		c->snext = 1000 + fz_rnd() % (m0.cyc - 1000 + 1);
	if (const char* t = getenv("NGC_AF_T"))
		c->snext = 1000 + atoi(t);
	//(NGC_AF_DUMP=<file> : the code there , the ir printed)
	if (const char* t = getenv("NGC_AF_DUMP"))
	{
		FILE* o = fopen(t, "wb");
		for (u32 i = 0; i < 4 * a.ncode && o; i++)
			fputc(g_r8((P_CODE & 0x01FFFFFF) + i), o);
		if (o)
			fclose(o);
		for (u32 i = 0; i < a.p.fn.n; i++)
			nir_dump(F[i], stdout);
	}
	depth_ = 0;
	c->pc = c->npc = a.p.fn[0].pc;
	irint_vm_junk = (way & AW_PROMOTE) != 0;
	const u32 k = run_fn(0);
	irint_vm_junk = false;
	irint_call = 0;
	c->snext = 1ull << 60;
	if (getenv("NGC_AF_T"))
		printf("  af : exit %u at %08X , cycle %llu\n", k, c->pc, (unsigned long long)c->scyc - 1000);
	if (k == EK_RET && irint_paired)
		c->pc = P_STOP;
	else if (k != EK_RET || c->pc != P_STOP)
	{
		if ((k == EK_EVENT && c->scyc > 1000 + 4 * m0.cyc) || k == EK_STOPB)
		{
			if (say)
				printf("  af : kind %u way %X : ran away , at %08X\n", a.kind, way, c->pc);
			return 1;
		}
		//left : the context has all of it (nothing here should leave but an event)
		if (k == EK_EVENT)
			af_st.events++;
		else
		{
			af_st.left++;
			if (say)
				printf("  af : left w/ %u at %08X\n", k, c->pc);
		}
		if (!ref_run(fast))
			return 1;
	}
	st_take(m1, win1, stk1);
	const u32 d = diff(a, (way & AW_SUMS) ? a.want : ss_all(), !(way & AW_SUMS), false);
	//(the pairs' factors the other way around , a neg that isn't there)
	if (d && fast && nan_signs())
	{
		af_st.fpd++;
		return 0;
	}
	if (d && say)
	{
		printf("  af : kind %u way %X : exit %u , %u differ\n", a.kind, way, k, d);
		diff(a, (way & AW_SUMS) ? a.want : ss_all(), !(way & AW_SUMS), true);
	}
	return d ? 1 : 0;
}

u32 af_junk(af_prog& a, bool say)
{
	gc_context* c = gc_ctx();
	static jstep j;
	cur = &a;
	jit_fp_set(a.fp);
	start_state(a);
	st_keep(true, winS);
	if (a.pipe)
		pipe_start();
	const u64 lost = af_st.lost;
	if (!ref_run(false))
		return af_st.lost == lost;
	st_take(m0, win0, stk0);
	st_keep(false, winS);
	if (a.pipe)
		pipe_start();
	j.start(a.p, 0);
	j.on = true;
	j.calls = j.fills = j.kept = j.va = j.bits = 0;
	//(who calls the entry reads want)
	sset keep = a.want;
	ss_andn(keep, a.p.fn[0].fa.def);
	const u32 cr = a.p.fn[0].fa.crb | jstep::cr_of(keep);
	ss_or(keep, a.p.fn[0].sum.in);
	j.fill(keep, cr);
	isref_ = true;
	while (c->pc != P_STOP && c->scyc < 2 * m0.cyc + 1000)
	{
		exc();
		if (c->pc == P_STOP)
			break;
		j.step();
		c->scyc++;
	}
	isref_ = false;
	af_st.jcalls += j.calls;
	af_st.jfills += j.fills;
	af_st.jva += j.va;
	af_st.jbits += j.bits;
	st_take(m1, win1, stk1);
	m1.cyc = m0.cyc;//(nobody counts the same here)
	const u32 d = diff(a, a.want, false, say);
	return d || c->pc != P_STOP;
}

u32 af_turns(af_prog& a, u32 way, u32 most, bool say, u32* n)
{
	*n = 0;
#if NGC_JIT_A32
	gc_context* c = gc_ctx();
	cur = &a;
	way_ = way;
	jit_fp_set(a.fp);
	start_state(a);
	st_keep(true, winS);
	if (a.pipe)
		pipe_start();
	memset(noq_, 0, sizeof(noq_));
	noq2_ = false;
	if (!compile(a, way, say))
		return over_ ? 0 : 2;
	trace_.clear();
	trc_ = true;
	const u32 lost = af_st.lost;
	const bool rr = ref_run(false);
	trc_ = false;
	if (!rr)
		return af_st.lost == lost;
	trace_.push_back({ c->scyc, c->pc });
	st_take(m0, win0, stk0);
	u32 bad = 0, all = 0;
	//(the first : not left at all , it counts them)
	for (u32 i = 0; !bad && i <= std::min(most, all); i++)
	{
		st_keep(false, winS);
		if (a.pipe)
			pipe_start();
		turn_ = i ? (u32)((u64)(i - 1) * all / std::min(most, all)) + 1 : ~0u;
		looks_ = 0;
		nat_guard(true);
		const bool ok = nat_run(a, true, say);
		nat_guard(false);
		all = i ? all : looks_;
		c->snext = 1ull << 60;
		st_take(m1, win1, stk1);
		bad = !ok || diff(a, (way & AW_SUMS) ? a.want : ss_all(), !(way & AW_SUMS), say);
		if (bad && say)
			printf("  af : kind %u way %X : left at look %u of %u\n", a.kind, way, turn_, all);
		*n += i != 0;
	}
	turn_ = 0;
	return bad;
#else
	return 0;
#endif
}
static bool loose0_;
void af_init()
{
	loose0_ = jit_fp_loose;
	ar = nir_arena_new();
	ar2 = nir_arena_new();
	win0 = (u8*)malloc(FZ_WIN_SIZE);
	win1 = (u8*)malloc(FZ_WIN_SIZE);
	winS = (u8*)malloc(FZ_WIN_SIZE);
	stk0 = (u8*)malloc(STK);
	stk1 = (u8*)malloc(STK);
	cpu0 = (u8*)malloc(CPU_BYTES);
	psq_hook(true);
	//(the cache's init reads the switches from the environment again)
	const bool val = jit_debug.validate;
	verify(win0 && win1 && winS && stk0 && stk1 && cpu0 && irint_cache_init());
	jit_debug.validate |= val;
	irint_set_profile(&kIrintNoOpt);
#if NGC_JIT_A32
	//(behind the emulator's own handler : it has the accesses that aren't ram . one tcb for all the programs)
	const u8 fm = rt_fm_on;
	time0_ = an_time;
	//(--cpu jit , or a test before has left it on : the handler is taken off and put in front again)
	const bool up = rt_ready();
	if (up)
		rt_fm_remove();
	nat_guard(true);
	verify(rt_init());
	if (up)
		rt_fm_install();
	rt_fm_on = fm;
#endif
}
void af_term()
{
	jit_fp_loose = loose0_;
	psq_hook(false);
	nir_arena_free(ar);
	nir_arena_free(ar2);
	free(win0);
	free(win1);
	free(winS);
	free(stk0);
	free(stk1);
	free(cpu0);
	for (u32 i = 0; i < FUEL + 8; i++)
	{
		if (X[i])
			irx_free(X[i]);
		X[i] = 0;
	}
	an_free(nm);
#if NGC_JIT_A32
	const u8 fm = rt_fm_on;
	rt_term();
	const bool up = rt_ready();
	if (up)
		rt_fm_remove();
	nat_guard(false);
	if (up)
		rt_fm_install();
	rt_fm_on = fm;
	an_time = time0_;
#endif
	if (ncode_)
		munmap(ncode_, NCODE);
	ncode_ = 0;
	for (u32 i = 0; i < MAXV; i++)
	{
		free(Fm[i]);
		Fm[i] = 0;
	}
	irint_set_profile(0);
	irint_cache_term();
}
#endif
