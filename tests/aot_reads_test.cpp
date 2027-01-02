//reads that aren't any (docs/dynarec/AOT.md : kept , varargs , halves) : random programs of a few threads that save and load each
//other's registers , a handler that goes on w/ somebody else , functions w/ floats among their arguments if cr1 says so , ones that
//stop for good , floats of two halves of which one is wanted . by the interpreter as they are and w/ junk in all that is said not to be
//read (aot_jstep.h) , their finished code through the validators ; and w/ each rule made wrong : both have to find it .
//NGC_RD_N=<n> programs , NGC_RD_SEED=<n> only that one
#include "unit.h"
#if NGC_AOT
#include "aot_jstep.h"
#include "jit_fuzz.h"
#include "gc/gekko/mtag.h"
#include "gc/gekko/spr.h"
#include "gc/jit/passes.h"
#include "gc/jit/rt.h"
#include "gc/aot/aot_opt.h"
#include "gc/aot/aot_nat.h"

#define P_CODE 0x80004000u
#define P_CTX 0x80100000u//the threads' registers
#define P_VAR 0x80101000u//r13
#define P_LOG 0x80102000u
#define P_TAB 0x80103000u//pointers to functions
#define P_SP 0x80300000u
#define STK 0x10000u//a thread's stack
#define LOG 0x1000u
#define NTH 3u
#define PA(a) ((a)&0x01FFFFFF)
#define DAB(po, d, a, b, xo) ((po) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (xo) << 1)
#define DI(po, d, a, i) ((po) << 26 | (d) << 21 | (a) << 16 | ((i)&0xFFFF))

static u32 pc_;
static void w(u32 x)
{
	g_w32(PA(pc_), x);
	pc_ += 4;
}
static u32 rn(u32 n)
{
	return fz_rnd() % n;
}
static void li(u32 d, u32 i)
{
	w(DI(14, d, 0, i));
}
static void la(u32 d, u32 a)
{
	w(DI(15, d, 0, (a + 0x8000) >> 16));
	w(DI(14, d, d, a));
}
static void go(u32 to, u32 lk)
{
	w(0x48000000 | ((to - pc_) & 0x3FFFFFC) | lk);
}
static u32 later()
{
	pc_ += 4;
	return pc_ - 4;
}
static void aim(u32 at, u32 op)
{
	g_w32(PA(at), op | (pc_ - at));
}
#define BNE 0x40820000u
#define BEQ 0x41820000u
#define BLR 0x4E800020u

//---- the program ----
//the handler's end : somebody else goes on , it loops over a scheduler that may come back , it does nothing until the next interrupt
enum
{
	H_NEXT,
	H_SCHED,
	H_IDLE
};
static u32 how_ = H_NEXT, idle_, irq_;
//yield : it waits for good (w/ its caller's address as the pc it goes on at : who loads that comes back behind the call) , how
enum
{
	Y_SAVE,//saves , and returns when it is loaded
	Y_LR,//the lr it was called w/
	Y_ARG,//.. by another function
	Y_TAIL,//.. and goes on in one that saves the rest
	Y_IN,//w/ a frame : the address of its own end
	Y_UP,//the one that saves looks in its caller's frame
	Y_COUNT
};
static u32 wait_ = Y_SAVE, half_;
static u32 sv_, ld_, yield_, trap_, h_, exit_, stop_, say_, vec_, main_[NTH], entry_, ld_end_;
static std::vector<u32> fn_;
static std::vector<bool> own_;//.. that never give the cpu away : what they leave is theirs
static bool pure_;//the one being made
//abi_fprs , result_last : functions written by hand among them , that write f14-f31 and bring nothing back , who calls them saves
//them all . nobody reads r3 r4 f1 but who a call comes back to and the next one
static bool hand_;
static std::vector<u32> safe_;
//something into the log , r : who . the place goes around
static void put(u32 r, bool fp)
{
	w(DI(32, 12, 13, 4));
	w(DI(fp ? 52 : 36, r, 12, 0));//stfs , stw
	w(DI(14, 12, 12, 4));
	w(DAB(21, 12, 12, 0, 0) | 20 << 6 | 31 << 1);//clrlwi 20 : in 4 kb
	w(DI(25, 12, 12, P_LOG >> 16));
	w(DI(24, 12, 12, P_LOG));
	w(DI(36, 12, 13, 4));
}
//ints in r3-r10 and the saved ones from low on , two lanes in f0-f7 and the saved ones from flow on
static void work(u32 low, u32 flow, u32 n)
{
	const auto r = [&] { return rn(3) || low > 30 ? 3 + rn(7) : low + rn(31 - low); };
	const auto f = [&] { return rn(3) || flow > 31 ? rn(8) : flow + rn(32 - flow); };
	while (n--)
	{
		const u32 a = r(), b = r(), c = r(), d = f(), e = f(), g = f(), h = f();
		switch (rn(14))
		{
		case 0:
		case 1:
			w(DAB(31, a, b, c, 266));
			break;
		case 2:
			w(DAB(31, b, a, c, 316));//xor
			break;
		case 3:
			w(DI(14, a, b, rn(64)));
			break;
		case 4: {
			//a cr field , one bit of it used
			const u32 k = rn(8);
			if (k == 1)
				break;
			w(DI(11, k << 2, b, rn(64)));
			const u32 at = later();
			w(DI(14, a, c, 1));
			aim(at, (rn(2) ? 0x40800000u : 0x41800000u) | (4 * k + rn(3)) << 16);
			break;
		}
		case 5:
			//bits of one
			w(DAB(19, 24 + rn(4), 24 + rn(4), 24 + rn(4), 193));
			break;
		case 6:
			w(DAB(4, d, e, g, 10) | h << 6);//ps_sum0 : d.1 is h.1
			break;
		case 7:
			w(DAB(4, d, e, g, 11) | h << 6);
			break;
		case 8:
			w(DAB(4, d, e, g, 528 + 32 * rn(4)));//merges
			break;
		case 9:
			w(DAB(4, d, e, 0, 12 + rn(2)) | h << 6);//ps_muls0 1
			break;
		case 10:
			w(DAB(4, d, e, g, 21));
			break;
		case 11:
			w(DAB(59, d, e, g, 21));//fadds
			break;
		case 12:
			put(a, false);
			break;
		case 13:
			put(d, true);
			break;
		}
	}
}
static u32 low_, flow_, fr_;
static void enter(u32 low, u32 flow)
{
	low_ = low;
	flow_ = flow;
	fr_ = 160 + 8 * (32 - flow) + 4 * ((33 - low) & ~1u);
	w(0x7C0802A6);
	w(DI(37, 1, 1, 0 - fr_));
	w(DI(36, 0, 1, fr_ + 4));
	if (low < 32)
		w(DI(47, low, 1, fr_ - 4 * (32 - low)));
	for (u32 f = flow; f < 32; f++)
		w(DI(54, f, 1, 152 + 8 * (f - flow)));
}
static void leave()
{
	w(DI(32, 0, 1, fr_ + 4));
	if (low_ < 32)
		w(DI(46, low_, 1, fr_ - 4 * (32 - low_)));
	for (u32 f = flow_; f < 32; f++)
		w(DI(50, f, 1, 152 + 8 * (f - flow_)));
	w(0x7C0803A6);
	w(DI(14, 1, 1, fr_));
	w(BLR);
}
//all lanes the function may look at : only the first is saved
static void floats(u32 flow)
{
	for (u32 f = 0; f < 8; f++)
		w(DAB(4, f, 1 + rn(3), 1 + rn(3), 528));
	for (u32 f = flow; f < 32; f++)
		w(DAB(4, f, rn(8), rn(8), 528));
}
static void call(u32 low)
{
	const u32 k = rn(10);
	bool same = false;
	const auto args = [&] {
		for (u32 r = 3; r < 9; r++)
			w(DAB(31, 3 + rn(6), r, 0, 444) | (low < 31 && rn(2) ? low : 3 + rn(6)) << 11);
	};
	args();
	if (k < 3)
		go(yield_, 1);
	else if (k < 5)
	{
		//(as a printf : floats only if bit 6 says so)
		if (rn(2))
			w(0x4CC63182);//crclr 6
		else
		{
			w(DAB(4, 1, rn(8), rn(8), 528));
			w(DAB(4, 2, rn(8), rn(8), 528));
			w(0x4CC63242);//creqv 6
		}
		go(say_, 1);
		same = true;
	}
	else if (k == 5)
		go(trap_, 1);
	else if (k == 6)
	{
		//something that can't be , then it stops
		w(DI(11, 0, 1, 0));
		const u32 at = later();
		li(3, rn(100));
		if (rn(2))
			w(0x4CC63182);
		go(stop_, 1);
		aim(at, BNE);
	}
	else if (hand_ && rn(2))
	{
		go(safe_[rn((u32)safe_.size())], 1);
		same = true;
	}
	else if (fn_.empty())
		same = true;
	else
	{
		const u32 to = rn((u32)fn_.size());
		same = own_[to];
		if (rn(4))
			go(fn_[to], 1);
		else
		{
			la(12, P_TAB);
			w(DI(32, 12, 12, 4 * to));
			w(DAB(31, 12, 9, 0, 467));
			w(0x4E800421);
		}
	}
	pure_ &= same || k == 6;
	//(somebody else's may be there)
	if (!same || hand_)
	{
		for (u32 f = 1; f < 4; f++)
			w(DI(48, f, 13, 28 + 4 * f));
		for (u32 r = 3; r < 5; r++)
			li(r, rn(200));
		w(0x7C6C7120);//mtcrf cr0 cr1 cr5-cr7 , r3
	}
	floats(32);
	for (u32 r = 5; r < 11; r++)
		li(r, rn(200));
}
//f(fmt , ..) : f1-f8 to the stack by cr1.eq , two of them wanted in the same case
static u32 varargs(bool back)
{
	const u32 pc = pc_;
	enter(31 - rn(2), 32);
	const u32 at = later();
	for (u32 f = 1; f < 9; f++)
		w(DI(54, f, 1, 56 + 8 * f));
	aim(at, 0x40860000);//bne cr1
	w(DI(36, 3, 1, 8));
	w(DI(36, 4, 1, 12));
	w(0x7FE00026);//mfcr r31
	w(DAB(21, 31, 31, 7, 0) | 31 << 6 | 31 << 1);//cr1.eq
	w(DI(11, 0, 31, 0));
	const u32 no = later();
	w(DI(50, 9, 1, 64));
	put(9, true);
	w(DI(50, 9, 1, 72));
	put(9, true);
	aim(no, BEQ);
	w(DI(32, 9, 1, 8));
	put(9, false);
	if (back)
		leave();
	else
		w(0x48000000);
	return pc;
}
static void by_hand()
{
	safe_.clear();
	u32 leaf[3];
	for (u32& l : leaf)
	{
		l = pc_;
		const u32 at = (w(DI(11, 0, 3, rn(4))), later());
		for (u32 n = 1 + rn(5); n--;)
			w(DAB(4, 14 + rn(6), 1 + rn(3), 1 + rn(3), 528 + 32 * rn(4)));
		aim(at, rn(2) ? BNE : BEQ);
		w(DAB(4, 20, 1 + rn(3), 1 + rn(3), 528));
		w(DAB(4, 21 + rn(11), 20, 1 + rn(3), 21));
		w(DAB(4, 1, 20, 1 + rn(3), 21));
		li(3, rn(99));
		w(BLR);
	}
	const u32 none = pc_;
	li(9, rn(99));
	w(BLR);
	const auto fp = [] { w(DI(48, 1, 13, 32)), w(DI(48, 2, 13, 36)), w(DI(48, 3, 13, 40)); };
	//what it asks for , in a register the abi has others keep
	const auto ask = [&](u32 to) {
		const u32 pc = pc_;
		enter(32, 14);
		fp();
		floats(14);
		work(32, 14, rn(5));
		fp();
		li(3, rn(4));
		go(to, 1);
		put(3, false);
		put(1, true);
		put(20, true);
		w(DAB(4, 0, 20, 20, 624));
		put(0, true);
		floats(14);
		work(32, 14, rn(5));
		leave();
		return pc;
	};
	safe_.push_back(ask(leaf[0]));
	//one that keeps f14-f31 , or one that doesn't
	const u32 way = pc_;
	enter(32, 32);
	w(DI(11, 0, 3, 0));
	const u32 at = later();
	go(leaf[1], 1);
	const u32 o = later();
	aim(at, BEQ);
	go(safe_[0], 1);
	aim(o, 0x48000000);
	leave();
	for (u32 k = 0; k < 2; k++)
	{
		safe_.push_back(pc_);
		enter(32, 14);
		fp();
		floats(14);
		li(3, k);
		go(way, 1);
		if (k)
		{
			fp();
			floats(14);
		}
		for (u32 f = 14; f < 32; f += 1 + rn(4))
			put(f, true);
		leave();
	}
	//r3 f1 : what the last but one left , nobody's
	const u32 two = pc_;
	enter(32, 32);
	fp();
	go(leaf[2], 1);
	go(none, 1);
	leave();
	safe_.push_back(pc_);
	enter(32, 14);
	go(two, 1);
	fp();
	floats(14);
	work(32, 14, 3);
	leave();
}
//f14-f31 at r3 : stfd psq_st , psq_l lfd
static void both_halves(u32 a, u32 b)
{
	for (u32 f = 14; f < 32; f++)
	{
		w(DI(a, f, 3, (a < 56 ? 128 : 272) + 8 * (f - 14)));
		w(DI(b, f, 3, (b < 56 ? 128 : 272) + 8 * (f - 14)));
	}
}
static void gen()
{
	g_fill(PA(P_CODE), 0, 0x10000);
	pc_ = P_CODE;
	fn_.clear();
	own_.clear();
	//sv(ctx) -> 0 , 1 when it is loaded
	sv_ = pc_;
	w(DI(47, 14, 3, 56));
	w(DI(36, 1, 3, 4));
	w(0x7C0802A6);
	w(DI(36, 0, 3, 0));
	w(0x7C000026);
	w(DI(36, 0, 3, 8));
	both_halves(54, 60);
	li(3, 0);
	w(BLR);
	//ld(ctx) : never back
	ld_ = pc_;
	w(DI(32, 0, 3, 8));
	w(0x7C0FF120);//mtcrf 0xFF
	both_halves(56, 50);
	w(DI(46, 14, 3, 56));
	w(DI(32, 1, 3, 4));
	w(DI(32, 0, 3, 0));
	w(0x7C0803A6);
	li(3, 1);
	ld_end_ = pc_;
	w(BLR);
	//who is next : r3 his registers , of those that aren't done
	const u32 next = pc_;
	w(DI(32, 9, 13, 0));
	const u32 l = pc_;
	w(DI(14, 9, 9, 1));
	w(DI(11, 0, 9, NTH));
	const u32 k = later();
	li(9, 0);
	aim(k, BNE);
	w(DAB(21, 9, 10, 2, 0) | 29 << 1);
	w(DAB(31, 10, 10, 13, 266));
	w(DI(32, 10, 10, 16));
	w(DI(11, 0, 10, 0));
	w(BNE | ((l - pc_) & 0xFFFC));
	w(DI(36, 9, 13, 0));
	w(DAB(21, 9, 9, 10, 0) | 21 << 1);
	la(3, P_CTX);
	w(DAB(31, 3, 3, 9, 266));
	w(BLR);
	const auto mine = [] {
		w(DI(32, 9, 13, 0));
		w(DAB(21, 9, 9, 10, 0) | 21 << 1);
		la(3, P_CTX);
		w(DAB(31, 3, 3, 9, 266));
	};
	if (wait_ == Y_SAVE)
	{
		yield_ = pc_;
		enter(32, 32);
		mine();
		go(sv_, 1);
		w(DI(11, 0, 3, 0));
		const u32 o = later();
		go(next, 1);
		go(ld_, 1);
		aim(o, BNE);
		leave();
	}
	else
	{
		//(every other time nobody is ready)
		const u32 find = pc_;
		enter(32, 32);
		w(DI(32, 9, 13, 44));
		w(DI(26, 9, 9, 1));
		w(DI(36, 9, 13, 44));
		w(DI(11, 0, 9, 0));
		const u32 z = later();
		go(next, 1);
		go(ld_, 1);
		aim(z, BNE);
		leave();
		//a saved register used and brought back before the rest is saved
		const u32 in = pc_, x = 14 + rn(18);
		enter(32, 32);
		w(DI(36, x, 1, 16));
		li(x, rn(99));
		w(DAB(31, 6, x, 1, 266));
		w(DI(32, x, 1, 16));
		leave();
		const u32 regs = pc_;
		w(DI(47, 14, 3, 56));
		both_halves(54, 60);
		if (wait_ == Y_UP)
		{
			w(DI(32, 5, 1, 0));
			w(DI(32, 6, 5, 4));
			w(DI(36, 5, 3, 4));
			w(DI(36, 6, 3, 0));
		}
		w(BLR);
		const u32 pc = pc_;
		if (wait_ == Y_ARG)
		{
			w(DI(36, 4, 3, 0));
			w(BLR);
		}
		const auto rest = [&] {
			w(DI(36, 3, 1, 8));
			go(in, 1);
			w(DI(32, 3, 1, 8));
			go(regs, 1);
			const u32 l1 = pc_;
			go(find, 1);
			go(l1, 0);
		};
		const u32 more = pc_;
		if (wait_ == Y_TAIL)
			rest();
		yield_ = pc_;
		if (wait_ == Y_IN || wait_ == Y_UP)
			enter(32, 32);
		else if (wait_ != Y_ARG)
			w(0x7C0802A6);
		mine();
		w(0x7D800026);//mfcr r12
		w(DI(36, 12, 3, 8));
		half_ = ~0u;
		if (wait_ == Y_LR || wait_ == Y_TAIL)
			w(DI(36, 0, 3, 0));
		if (wait_ == Y_ARG)
		{
			w(DI(36, 1, 3, 4));
			w(0x7C8802A6);//mflr r4
			go(pc, 1);
		}
		else if (wait_ != Y_UP)
			w(DI(36, 1, 3, 4));
		const u32 to = pc_;
		if (wait_ == Y_IN)
			pc_ += 12;
		if (wait_ != Y_IN && wait_ != Y_UP)
			w(DI(37, 1, 1, -32));
		if (wait_ == Y_TAIL)
			go(more, 0);
		else
			rest();
		if (wait_ == Y_IN)
		{
			half_ = pc_;
			pc_ = to;
			la(4, half_);
			w(DI(36, 4, 3, 0));
			pc_ = half_;
			leave();
		}
	}
	u32 sched = 0;
	idle_ = irq_ = ~0u;
	if (how_ == H_SCHED)
	{
		//(every other time there is nobody)
		sched = pc_;
		enter(32, 32);
		w(DI(32, 9, 13, 44));
		w(DI(26, 9, 9, 1));
		w(DI(36, 9, 13, 44));
		w(DI(11, 0, 9, 0));
		const u32 z = later();
		go(next, 1);
		go(ld_, 1);
		aim(z, BNE);
		leave();
	}
	else if (how_ == H_IDLE)
	{
		irq_ = pc_;
		la(13, P_VAR);
		w(DI(37, 1, 1, -32));
		go(next, 1);
		go(ld_, 1);
	}
	//the handler : r3 whose registers , r14-r31 f14-f31 are still his . somebody else goes on
	h_ = pc_;
	w(DI(37, 1, 1, -32));
	const bool two = rn(2);
	if (two)
	{
		w(DI(36, 3, 1, 8));
		w(DI(32, 5, 3, 0));
		w(DI(32, 6, 3, 4));
		go(sv_, 1);
		//(he goes on where he was)
		w(DI(32, 3, 1, 8));
		w(DI(36, 5, 3, 0));
		w(DI(36, 6, 3, 4));
	}
	else
	{
		w(DI(47, 14, 3, 56));
		both_halves(54, 60);
	}
	if (how_ == H_SCHED)
	{
		const u32 l1 = pc_;
		go(sched, 1);
		go(l1, 0);
	}
	else if (how_ == H_IDLE)
	{
		idle_ = pc_;
		w(0x48000000);
	}
	else
	{
		go(next, 1);
		go(ld_, 1);
	}
	//.. who it is called by , as an exception's first insns : a saved register used and brought back
	vec_ = pc_;
	w(DI(37, 1, 1, -32));
	if (rn(2))
	{
		const u32 x = 14 + rn(18);
		w(DI(36, x, 1, 8));
		li(x, rn(99));
		put(x, false);
		w(DI(32, x, 1, 8));
	}
	go(h_, 1);
	trap_ = pc_;
	w(0x7C0802A6);
	w(DAB(31, 0, 11, 0, 444));
	mine();
	w(DI(36, 11, 3, 0));
	w(DI(36, 1, 3, 4));
	w(0x7C000026);
	w(DI(36, 0, 3, 8));
	la(12, P_TAB + 0x100);
	w(DI(32, 12, 12, 0));
	w(DAB(31, 12, 9, 0, 467));
	w(0x4E800420);
	stop_ = varargs(false);
	say_ = varargs(true);
	//the end of a thread : somebody else , or nobody's left
	exit_ = pc_;
	w(DI(37, 1, 1, -32));
	w(DI(32, 9, 13, 0));
	w(DAB(21, 9, 9, 2, 0) | 29 << 1);
	w(DAB(31, 9, 9, 13, 266));
	li(10, 1);
	w(DI(36, 10, 9, 16));
	w(DI(32, 9, 13, 12));
	w(DI(13, 9, 9, -1));
	w(DI(36, 9, 13, 12));
	const u32 m = later();
	w(0x4CC63182);
	li(3, 77);
	go(stop_, 1);
	aim(m, BNE);
	go(next, 1);
	go(ld_, 1);
	if (hand_)
		by_hand();
	for (u32 n = 2 + rn(5); n--;)
	{
		const u32 pc = pc_, low = rn(4) ? 14 + rn(18) : 32, flow = rn(3) ? 32 : 32 - 1 - rn(4);
		enter(low, flow);
		pure_ = true;
		floats(flow);
		for (u32 r = low; r < 32; r++)
			w(DAB(31, r, 3 + rn(8), 3 + rn(8), 266));
		for (u32 r = 4; r < 11; r++)
			li(r, rn(99));
		for (u32 c = rn(3); c--;)
		{
			work(low, flow, 1 + rn(8));
			call(low);
		}
		work(low, flow, 1 + rn(8));
		leave();
		fn_.push_back(pc);
		own_.push_back(pure_);
	}
	for (u32 t = 0; t < NTH; t++)
	{
		const u32 low = 15 + rn(16), flow = rn(2) ? 32 : 32 - 1 - rn(4);
		main_[t] = pc_;
		w(DI(37, 1, 1, -64));
		li(3, 1);
		w(DI(48, 1, 13, 32));
		w(DI(48, 2, 13, 36));
		w(DI(48, 3, 13, 40));
		for (u32 r = 3; r < 11; r++)
			li(r, rn(1000));
		floats(flow);
		for (u32 r = low; r < 32; r++)
			li(r, rn(1000));
		li(31, 1 + rn(3));
		const u32 l2 = pc_;
		for (u32 c = 1 + rn(4); c--;)
		{
			work(low, flow, rn(8));
			call(low);
		}
		for (u32 r = low; r < 32; r += 1 + rn(3))
			put(r, false);
		if (flow < 32)
			put(flow, true);
		w(DI(13, 31, 31, -1));
		w(BNE | ((l2 - pc_) & 0xFFFC));
		//(nobody gets his registers back from one that stops all)
		if (rn(3))
			go(exit_, 1);
		else
			w(0x48000000);
	}
	entry_ = pc_;
	la(1, P_SP);
	la(13, P_VAR);
	w(DI(37, 1, 1, -32));
	for (u32 t = 1; t < NTH; t++)
	{
		la(3, P_CTX + 0x400 * t);
		la(4, main_[t]);
		w(DI(36, 4, 3, 0));
		la(4, P_SP - STK * t);
		w(DI(36, 4, 3, 4));
	}
	go(main_[0], 1);
	w(0x48000000);
	verify(pc_ < P_CODE + 0x10000);
}

//---- run ----
struct end_s
{
	u32 log[LOG / 4];
	u32 at, n;
	bool ok;
};
static jstep J;
static u32 msr_;
static u32 from_[LOG / 4], who_[2][LOG / 4];//(who wrote it)
static void run(const aot_prog& p, bool junk, u64 seed, end_s& e)
{
	gc_context* c = gc_ctx();
	g_fill(PA(P_CTX), 0, 0x3000);
	g_fill(PA(P_SP) - NTH * STK, 0, NTH * STK);
	g_w32(PA(P_VAR) + 4, P_LOG);
	g_w32(PA(P_VAR) + 12, NTH);
	g_w32(PA(P_VAR) + 32, 0x3FC00000);
	g_w32(PA(P_VAR) + 36, 0xBF000000);
	g_w32(PA(P_VAR) + 40, 0x3E800000);
	for (u32 s = 0; s < S_CR + 8; s++)
		slot_st(s, 0);
	c->pc = c->npc = entry_;
	//(the one before may have gone wrong into an exception)
	c->msr = msr_;
	mtag_update();
	fz_seed(seed);
	J.start(p, aot_fn_at(p, entry_));
	J.on = junk;
	//each thread's calls , as they were when it was left ; who it comes back from then
	static std::vector<jstep::fr> was[NTH];
	static jstep::fr from[NTH];
	static bool left[NTH];
	for (u32 t = 0; t < NTH; t++)
		left[t] = false, was[t].clear();
	u32 cur = 0;
	e.n = 0;
	e.ok = false;
	for (; e.n < 400000; e.n++)
	{
		const u32 pc = c->pc;
		if (pc < P_CODE || pc >= pc_)
			break;
		if (pc == idle_)
		{
			c->pc = irq_;
			J.st.clear();
			J.st.push_back({ aot_fn_at(p, irq_), ~0u, false });
			continue;
		}
		if (g_r32(PA(pc)) == 0x48000000)
		{
			e.ok = true;
			break;
		}
		//(it has gone wrong already)
		if (J.st.empty() || (wait_ != Y_SAVE && e.n > 8 && (c->gpr[13] != P_VAR || P_SP - c->gpr[1] >= NTH * STK || ((pc == yield_ || pc == ld_) && g_r32(PA(P_VAR)) >= NTH) || (pc == ld_ && c->gpr[3] - P_CTX >= 0xC00))))
			break;
		if (pc == yield_ && wait_ != Y_SAVE)
		{
			cur = g_r32(PA(P_VAR));
			was[cur] = J.st;
			from[cur] = J.st.back();
			//(its own end is nobody's function)
			if (wait_ == Y_IN)
				was[cur].back().mute = true;
			else
				was[cur].pop_back();
		}
		if (pc == trap_ || pc == sv_)
		{
			//(the handler saves for whom it was called , he has gone already)
			const u32 t = g_r32(PA(P_VAR));
			if (pc == trap_ || !left[t] || J.st.size() < 2 || p.fn[J.st[J.st.size() - 2].f].pc != h_)
			{
				cur = t;
				was[t] = J.st;
				from[t] = J.st.back();
				was[t].pop_back();
				left[t] = pc == trap_;
			}
		}
		const u32 lg = g_r32(PA(P_VAR) + 4);
		J.step();
		if (g_r32(PA(P_VAR) + 4) != lg)
			from_[(lg - P_LOG) / 4 % (LOG / 4)] = pc;
		if (pc == ld_end_)
		{
			//(whose stack it is)
			cur = (P_SP - c->gpr[1]) / STK;
			if (cur >= NTH || (was[cur].empty() && c->pc != main_[cur]))
				break;
			left[cur] = false;
			J.st = was[cur];
			if (c->pc == main_[cur] && was[cur].empty())
				J.st.push_back({ aot_fn_at(p, c->pc), ~0u, false });
			else if (c->pc != half_)
				J.back(from[cur]);
			was[cur].clear();
		}
	}
	e.at = g_r32(PA(P_VAR) + 4);
	memcpy(who_[junk], from_, sizeof(from_));
	for (u32 i = 0; i < LOG; i += 4)
		e.log[i / 4] = g_r32(PA(P_LOG) + i);
}
static nir_arena* ar;
static char err[512];
//the finished code of all of it , 0 : right
static const char* made(aot_prog& p, u32* at)
{
	static u8 buf[1 << 20];
	static char say[512];
	an_mod m;
	an_init(m, buf, sizeof(buf), 0);
	const char* r = 0;
	for (u32 i = 0; i < p.fn.n && !r; i++)
	{
		nfn f;
		f.ar = ar;
		if (!aot_ir(f, p, p.fn[i].base, p.fn[i].var, AIR_AFTER, err, sizeof(err)) || !aot_ir_final(f, err, sizeof(err), p.cfg->nopass))
			r = err;
		else if (!an_add(m, f, p.fn[i].var))
			r = nir_fail_msg(f);
		*at = p.fn[i].pc;
	}
	if (r)
	{
		snprintf(say, sizeof(say), "%s", r);
		r = say;
	}
	an_free(m);
	return r;
}
static u32 nkept, nva, nfill, nbits, ncall, nhalt;
//0 right , 1 the validator says so , 2 it runs another way
static u32 one(u32 seed, u32 plant, const char* as, u64 nopass, bool tell)
{
	fz_seed(seed);
	hand_ = strstr(as, "abi_fprs") != 0;
	gen();
	char cfg[512];
	snprintf(cfg, sizeof(cfg), "gqr 0 = 0\nfn %08X noreturn\nfn %08X in r1 r3 r13 out *\nfn %08X carries\n%s", ld_, ld_, sv_, as);
	//(both save and come back once , when they are loaded : w/o a word they are as setjmp)
	if (wait_ == Y_SAVE && (seed & 1))
		snprintf(cfg + strlen(cfg), sizeof(cfg) - strlen(cfg), "\nfn %08X once\nfn %08X once\n", sv_, trap_);
	//(who waits for good : what loads him reads all , as it would be w/o a line)
	if (wait_ != Y_SAVE && (seed & 2))
		snprintf(cfg, sizeof(cfg), "gqr 0 = 0\nfn %08X noreturn\n%s", ld_, as);
	for (u32 i = 0; i < fn_.size(); i++)
		g_w32(PA(P_TAB) + 4 * i, fn_[i]);
	g_w32(PA(P_TAB) + 0x100, vec_);
	g_w32(PA(P_TAB) + 0x104, how_ == H_IDLE ? irq_ : vec_);
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	verify(aot_config_parse(c, cfg, err, sizeof(err)));
	c.nopass |= nopass;
	if (const char* const t = getenv("NGC_RD_NOPASS"))
		c.nopass = strtoull(t, 0, 0);
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	aot_sect& d = av_add(p.sect);
	d.addr = P_TAB;
	d.size = 0x108;
	d.kind = AX_DATA;
	p.entry = entry_;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_reads_plant = plant;
	aot_find(p);
	aot_graph(p);
	aot_prove(p);
	u32 r = 0, at = 0;
	const char* const say = made(p, &at);
	for (u32 i = 0; i < p.fn.n; i++)
		nhalt += !plant && (p.fn[i].fl & AFN_HALT);
	//(NGC_RD_DUMP=<file> : the code)
	if (const char* t = getenv("NGC_RD_DUMP"))
		if (FILE* o = fopen(t, "wb"))
		{
			for (u32 i = P_CODE; i < pc_; i++)
				fputc(g_r8(PA(i)), o);
			fclose(o);
		}
	if (say)
	{
		r |= 1;
		if (tell)
			printf("  aot_reads : program %u , plant %u : %08X : %s\n", seed, plant, at, say);
	}
	//(a later call may read what one leaves : not sibling_private , only whether it is proven)
	if (strstr(as, "sibling"))
	{
		aot_reads_plant = 0;
		aot_prog_free(p);
		aot_config_free(c);
		return r;
	}
	static end_s a, b;
	run(p, false, seed, a);
	J.calls = J.fills = J.kept = J.va = J.bits = 0;
	run(p, true, seed + 1, b);
	if (!a.ok)
	{
		if (!plant)
			printf("  aot_reads : program %u : no end , at %08X after %u insns\n", seed, gc_ctx()->pc, a.n);
		r |= 4;
	}
	if (!b.ok || a.n != b.n || a.at != b.at || memcmp(a.log, b.log, LOG))
	{
		r |= 2;
		if (tell)
			printf("  aot_reads : program %u , plant %u : w/ junk %u insns , log to %08X ; w/o %u , %08X\n", seed, plant, b.n, b.at, a.n, a.at);
		for (u32 i = 0, k = 0; i < LOG / 4 && tell && k < 6; i++)
			if (a.log[i] != b.log[i])
				printf("    +%X : %08X by %08X , w/o %08X by %08X\n", 4 * i, b.log[i], who_[1][i], a.log[i], who_[0][i]), k++;
	}
	if (!plant)
	{
		nkept += (u32)J.kept;
		nva += (u32)J.va;
		nfill += (u32)J.fills;
		nbits += (u32)J.bits;
		ncall += (u32)J.calls;
	}
	aot_reads_plant = 0;
	aot_prog_free(p);
	aot_config_free(c);
	return r;
}
//two that are part of who calls , the one goes on in the other w/ what it made in r3 : it hasn't come back there
static const char* into()
{
	g_fill(PA(P_CODE), 0, 0x10000);
	pc_ = P_CODE;
	const u32 st = pc_;
	w(DI(36, 5, 3, 0));
	w(DI(36, 5, 3, 4));
	w(BLR);
	const u32 mk = pc_;
	la(3, P_LOG);
	go(st, 0);
	entry_ = pc_;
	la(1, P_SP);
	la(13, P_VAR);
	w(DI(37, 1, 1, -32));
	li(5, 1);
	go(mk, 1);
	li(3, 0);
	li(5, 2);
	go(mk, 1);
	w(0x48000000);
	char cfg[128];
	snprintf(cfg, sizeof(cfg), "fn %08X inline\nfn %08X inline\nassume result_last\n", st, mk);
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	verify(aot_config_parse(c, cfg, err, sizeof(err)));
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	p.entry = entry_;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_find(p);
	aot_graph(p);
	aot_reads_plant = 0;
	aot_prove(p);
	u32 at = 0;
	const char* const r = made(p, &at);
	aot_prog_free(p);
	aot_config_free(c);
	return r;
}
//a result made in front of who gives the registers back , _restgpr's shape or from a place of its own ; nobody knows who calls
static const char* past(u32 how, u32 plant, bool* kept)
{
	g_fill(PA(P_CODE), 0, 0x10000);
	pc_ = P_CODE;
	const u32 rest = pc_;
	w(DI(32, 30, 11, -8));
	w(DI(32, 31, 11, -4));
	w(BLR);
	const u32 get = pc_;
	w(DI(32, 30, 13, 0x40));
	w(DI(32, 31, 13, 0x44));
	w(BLR);
	const u32 f = pc_;
	w(0x7C0802A6);
	w(DI(37, 1, 1, -32));
	w(DI(36, 0, 1, 36));
	w(DI(36, 30, 1, 24));
	w(DI(36, 31, 1, 28));
	w(DI(36, 30, 13, 0x40));
	w(DI(36, 31, 13, 0x44));
	li(30, 5);
	li(31, 6);
	w(DAB(31, 3, 30, 31, 266));
	if (how)
		go(get, 1);
	else
	{
		w(DI(14, 11, 1, 32));
		go(rest, 1);
	}
	w(DI(32, 0, 1, 36));
	w(0x7C0803A6);
	w(DI(14, 1, 1, 32));
	w(BLR);
	entry_ = pc_;
	la(1, P_SP);
	la(13, P_VAR);
	la(12, P_TAB);
	w(DI(32, 12, 12, 0));
	w(0x7D8903A6);
	w(0x4E800421);
	w(0x48000000);
	g_w32(PA(P_TAB), f);
	char cfg[128];
	snprintf(cfg, sizeof(cfg), "fn %08X abi\nassume result_last\n", f);
	aot_config c;
	aot_prog p;
	aot_config_init(c);
	verify(aot_config_parse(c, cfg, err, sizeof(err)));
	aot_prog_init(p, &c);
	aot_sect& s = av_add(p.sect);
	s.addr = P_CODE;
	s.size = pc_ - P_CODE;
	s.kind = AX_TEXT;
	aot_sect& d = av_add(p.sect);
	d.addr = P_TAB;
	d.size = 8;
	d.kind = AX_DATA;
	p.entry = entry_;
	p.mtag = gc_ctx()->mtag & ~MT_QID;
	p.gqr_boot = 1;
	aot_find(p);
	aot_graph(p);
	aot_reads_plant = plant;
	aot_prove(p);
	u32 at = 0;
	const char* const r = made(p, &at);
	const u32 i = aot_fn_at(p, f);
	*kept = i != AOT_NONE && ss_has(p.fn[i].sum.live_out, S_GPR + 3);
	aot_reads_plant = 0;
	aot_prog_free(p);
	aot_config_free(c);
	return r;
}
//sj(buf) keeps r1 and where it goes back to , nothing else : less than a whole context . it isn't called again , and returns once more
static const char* twice()
{
	const char* r = 0;
	for (u32 k = 0; k < 10 && !r; k++)
	{
		g_fill(PA(P_CODE), 0, 0x10000);
		pc_ = P_CODE;
		//(4 , 5 : r1 by who it calls . 6 : waits for good , the address in halves : only the config knows . 7 : by a jump to one . 8 : r1 by
		//a loop that puts up more stack each time : it has to come to an end . 9 : waits for
		//good , and gives away one that loads a context : whose is another's business)
		const u32 h = pc_;
		w(DI(36, 1, 3, 4));
		w(BLR);
		const u32 to = pc_;
		if (k == 7)
		{
			w(0x7C0802A6);
			w(DI(36, 0, 3, 0));
			w(DI(36, 1, 3, 4));
			li(3, 0);
			w(BLR);
		}
		if (k == 9)
		{
			w(DI(32, 0, 3, 0));
			w(DI(32, 1, 3, 4));
			w(0x7C0803A6);
			w(BLR);
		}
		const u32 sj = pc_;
		if (k == 9)
		{
			la(4, to);
			w(DI(36, 4, 3, 0));
			w(0x48000000);
		}
		else if (k == 7)
			go(to, 0);
		else if (k == 8)
		{
			//r1 from r31 in the end
			enter(31, 32);
			w(DI(36, 3, 1, 8));
			w(0x7C3F0B78);//mr r31 , r1
			w(0x7C21216E);//stwux r1 , r1 , r4
			const u32 l = pc_;
			w(DI(37, 1, 1, -32));
			w(DI(37, 1, 1, -32));
			w(DI(13, 3, 3, -1));//addic. r3 , r3 , -1
			go(l, 0);
			pc_ -= 4;
			w(0x4082FFF4);//bne l
			w(0x7FE1FB78);//mr r1 , r31
			leave();
		}
		else if (k < 4)
		{
			w(0x7C0802A6);
			w(DI(36, 0, 3, 0));
			w(DI(36, k == 3 ? 4 : 1, 3, 4));//(3 : the address alone , that is no context)
			li(3, 0);
			w(BLR);
		}
		else if (k == 6)
		{
			w(0x7C0802A6);
			w(DI(44, 0, 3, 2));
			w(0x5400843E);//srwi r0 , r0 , 16
			w(DI(44, 0, 3, 0));
			w(0x48000000);
		}
		else
		{
			enter(32, 32);
			w(DI(36, 0, 3, 0));
			go(h, 1);
			li(3, 0);
			leave();
		}
		entry_ = pc_;
		la(1, P_SP);
		la(13, P_VAR);
		w(DI(37, 1, 1, -32));
		la(3, P_CTX);
		li(20, 7);
		go(sj, 1);
		w(DI(36, 20, 13, 0));
		w(DI(36, 3, 13, 4));
		w(0x48000000);
		char cfg[64];
		snprintf(cfg, sizeof(cfg), k == 2 ? "fn %08X once\n" : k == 6 ? "fn %08X context_switch\n"
		                                                              : "",
		         sj);
		aot_config c;
		aot_prog p;
		aot_config_init(c);
		verify(aot_config_parse(c, cfg, err, sizeof(err)));
		aot_prog_init(p, &c);
		aot_sect& s = av_add(p.sect);
		s.addr = P_CODE;
		s.size = pc_ - P_CODE;
		s.kind = AX_TEXT;
		p.entry = entry_;
		p.mtag = gc_ctx()->mtag & ~MT_QID;
		p.gqr_boot = 1;
		aot_reads_plant = k == 1 || k == 5 ? (u32)ARP_AGAIN : 0u;
		aot_find(p);
		aot_graph(p);
		aot_prove(p);
		const aot_fn& f = p.fn[aot_fn_at(p, sj)];
		u32 at = 0;
		const bool is = (f.fl & AFN_AGAIN) && (f.fl & AFN_CTXSW), ok = !made(p, &at);
		static const char* const say[] = { "not seen", "not missed", "said not to", "the address alone", "not seen , by who it calls", "not missed , by who it calls", "the config's", "not seen , by a jump", "a loop w/ r1", "who loads one given away" };
		if (is != (k == 0 || k == 4 || k == 6 || k == 7) || ok != (k != 1 && k != 5))
			r = say[k];
		aot_reads_plant = 0;
		aot_prog_free(p);
		aot_config_free(c);
	}
	return r;
}
static int t_reads()
{
	const gc_context keep = *gc_ctx();
	const bool fast0 = jit_fp_fast, loose0 = jit_fp_loose, val0 = jit_debug.validate, board0 = jit_board;
	const u8 fm0 = rt_fm_on;
	jit_board = true;
	rt_fm_on = 1;
	jit_debug.validate = true;
	jit_fp_set(FP_FAST);
	gc_ctx()->fpscr = 0;
	gc_ctx()->msr |= 0x2000;
	msr_ = gc_ctx()->msr;
	for (u32 i = 0; i < 8; i++)
		gc_ctx()->spr_gqr[i] = 0;
	mtag_gqr_changed();
	mtag_update();
	ar = nir_arena_new();
	const char *const en = getenv("NGC_RD_N"), *const es = getenv("NGC_RD_SEED");
	const u32 n = en ? (u32)atoi(en) : 60, from = es ? (u32)atoi(es) : 1;
	u32 bad = 0;
	nkept = nva = nfill = nbits = ncall = nhalt = 0;
	static const u64 off[] = { 0, 0, 0, ANP_KEPT, ANP_VARARGS, ANP_HALVES, ANP_KEPT | ANP_VARARGS | ANP_HALVES };
	static const char obs[] = "assume as_observed\n";
	u32 left = 0;//refused w/o these rules too (the proof's limits , AOT.md)
	//(once wrong : an old f1 handed to one that doesn't read it then , who was left with it there ; what one of a pointer's only keeps)
	static const u32 again[] = { 435, 1475, 665, 669 };
	for (u32 k = from; k < from + (es ? 1 : n) + (en || es ? 0 : 4); k++)
	{
		const u32 i = k < from + n || es ? k : again[k - from - n];
		const char* const as = i % 5 == 4 ? "noassume lr_paired\n" : i & 1 ? obs
		                                                                   : "";
		u32 x = one(i, 0, as, off[i % 7], bad < 6);
		if (x == 1 && one(i, 0, as, off[6], false) == 1)
			left++, x = 0;
		bad += x != 0;
	}
	printf("  aot_reads : %u programs , %u bad , %u not proven w/o the rules either ; junk in %u slots at %u calls : %u only kept , %u of varargs functions , %u fields of some bits ; %u functions that stop\n", es ? 1 : n, bad, left, nfill, ncall, nkept, nva, nbits, nhalt);
	int fails = bad || left > n / 10 || (!es && n >= 60 && !(nkept && nva && nbits && nhalt));
	static const char* const pn[] = { "kept registers of somebody else", "floats whatever cr1 says", "a half for the other", "who a pointer leads to" };
	for (u32 k = 0; k < 4; k++)
	{
		u32 v = 0, r = 0, both = 0, only = 0;
		for (u32 i = from; i < from + (es ? 1 : n); i++)
		{
			const u32 x = one(i, 1u << k, obs, 0, es != 0);
			v += x & 1;
			r += x >> 1 & 1;
			both += (x & 3) == 3;
			if ((x & 3) == 2 && !only++)
				printf("  aot_reads : program %u , plant %u : only the junk shows it\n", i, 1u << k);
		}
		printf("  aot_reads : planted , %s : found by the validator in %u , by the junk in %u , by both %u , by the junk alone %u\n", pn[k], v, r, both, only);
		fails += !es && n >= 60 && (!v || !r || only);
	}
	//the handlers that end in a loop
	for (how_ = H_SCHED; how_ <= H_IDLE; how_++)
	{
		u32 wr = 0, no = 0, v = 0, r = 0, only = 0;
		for (u32 i = from; i < from + (es ? 1 : n); i++)
		{
			const char* const as = i & 1 ? obs : "";
			if (const u32 x = one(i, 0, as, 0, wr < 6))
				x == 1 && one(i, 0, as, off[6], false) == 1 ? no++ : wr++;
			const u32 x = one(i, ARP_MAIN, as, 0, es != 0);
			v += x & 1;
			r += x >> 1 & 1;
			if ((x & 3) == 2 && !only++)
				printf("  aot_reads : program %u , a handler that ends in a loop (%u) : only the junk shows it\n", i, how_);
		}
		printf("  aot_reads : handlers that end in a loop (%u) : %u bad , %u not proven w/o the rules either ; taken for the program's start : found by the validator in %u , by the junk in %u , by the junk alone %u\n", how_, wr, no, v, r, only);
		fails += wr || no > n / 10 || (!es && n >= 60 && (!v || !r || only));
	}
	how_ = H_NEXT;
	//who comes back by a context
	for (wait_ = Y_LR; wait_ < Y_COUNT; wait_++)
	{
		u32 wr = 0, no = 0, v = 0, r = 0, only = 0, held = 0;
		for (u32 i = from; i < from + (es ? 1 : n); i++)
		{
			const char* const as = i & 1 ? obs : "";
			if (const u32 x = one(i, 0, as, 0, wr < 6))
				x == 1 && one(i, 0, as, off[6], false) == 1 ? no++ : wr++;
			held += one(i, ARP_HELD, as, 0, false) & 1;
			const u32 x = one(i, ARP_AGAIN, as, 0, es != 0);
			v += x & 1;
			r += x >> 1 & 1;
			if ((x & 2) && !(x & 1) && !only++)
				printf("  aot_reads : program %u , one that waits for good (%u) : only the junk shows it\n", i, wait_);
		}
		printf("  aot_reads : comes back by a context (%u) : %u bad , %u not proven w/o the rules either ; taken for one that doesn't : found by the validator in %u , by the junk in %u , by the junk alone %u ; who is called not told : in %u\n", wait_, wr, no, v, r, only, held);
		fails += wr || no > n / 10 || v < (es ? 1 : n) || only || held < (es ? 1 : n);
	}
	wait_ = Y_SAVE;
	if (const char* const t = twice())
	{
		printf("  aot_reads : one that returns twice : %s\n", t);
		fails++;
	}
	//the same w/ what is written by hand
	static const char hand[] = "assume as_observed\nassume abi_fprs\nassume result_last\n";
	u32 hb = 0, hl = 0;
	for (u32 i = from; i < from + (es ? 1 : n); i++)
	{
		const char* const as = i % 3 ? hand : hand + 19;
		u32 x = one(i, 0, as, off[i % 7], hb < 6);
		if (x == 1 && one(i, 0, as, off[6], false) == 1)
			hl++, x = 0;
		hb += x != 0;
	}
	if (const char* const t = into())
	{
		printf("  aot_reads : one goes on in another : %s\n", t);
		hb++;
	}
	for (u32 k = 0; k < 2; k++)
	{
		bool kept;
		const char* t = past(k, 0, &kept);
		if (t || !kept)
			printf("  aot_reads : a result in front of who gives the registers back (%u) : %s\n", k, t ? t : "it is nobody's"), hb++;
		t = past(k, ARP_THRU, &kept);
		if (!t)
			printf("  aot_reads : .. planted (%u) : the validator takes it\n", k), hb++;
	}
	printf("  aot_reads : abi_fprs , result_last : %u bad , %u not proven w/o the rules either\n", hb, hl);
	fails += hb || hl > n / 10;
	static const char* const hn[] = { "f14-f31 of who saves them", "what an insn reads behind a call", "who makes a result" };
	static const u32 hp[] = { ARP_SAVED, ARP_TAKEN, ARP_MADE };
	for (u32 k = 0; k < 3; k++)
	{
		u32 v = 0, r = 0, only = 0;
		for (u32 i = from; i < from + (es ? 1 : n); i++)
		{
			const u32 x = one(i, hp[k], hand, 0, es != 0);
			v += x & 1;
			r += x >> 1 & 1;
			if ((x & 3) == 2 && !only++)
				printf("  aot_reads : program %u , plant %u : only the junk shows it\n", i, hp[k]);
		}
		printf("  aot_reads : planted , %s : found by the validator in %u , by the junk in %u , by the junk alone %u\n", hn[k], v, r, only);
		//(a result that is forgotten is nobody's only where nobody knows who calls)
		fails += !es && n >= 60 && (!v || (!r && hp[k] != ARP_MADE) || only);
	}
	static const char sib[] = "assume as_observed\nassume sibling_private\n";
	u32 no = 0, lim = 0, pl[4] = { 0, 0, 0, 0 };
	for (u32 i = from; i < from + (es ? 1 : n); i++)
	{
		if (one(i, 0, sib, 0, no < 6))
			one(i, 0, sib, off[6], false) ? lim++ : no++;
		for (u32 k = 0; k < 4; k++)
			pl[k] += one(i, 1u << k, sib, 0, es != 0);
	}
	printf("  aot_reads : sibling_private : %u refused , %u w/o the rules too ; planted , found %u %u %u %u\n", no, lim, pl[0], pl[1], pl[2], pl[3]);
	fails += no || lim > n / 10 || (!es && n >= 60 && !(pl[0] && pl[1] && pl[2] && pl[3]));
	nir_arena_free(ar);
	jit_fp_fast = fast0;
	jit_fp_loose = loose0;
	jit_debug.validate = val0;
	jit_board = board0;
	rt_fm_on = fm0;
	*gc_ctx() = keep;
	mtag_gqr_changed();
	mtag_update();
	return fails;
}
UNIT_TEST(aot_reads, t_reads);
#endif
