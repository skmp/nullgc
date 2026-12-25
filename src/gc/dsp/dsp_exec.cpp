//lle dsp core : the instructions (docs/hw/DSP.md)
#include "dsp_lle.h"
#include "dsp_isa.h"

static INLINE s64 sx40(s64 v)
{
	return (s64)((u64)v << 24) >> 24;
}
static INLINE u64 u40(s64 v)
{
	return (u64)v & 0xFFFFFFFFFFull;
}

s64 dsp_prod(const dsp_lle_state& s)
{
	return sx40(((s64)s.ph << 32) + ((s64)(s.pm1 + s.pm2) << 16) + s.pl);
}

//the multiplier leaves its last carries in m2 . only the sum is modelled here , not which bits are in which half ,
//except that a product >= 0 has h = 0xFF and carries out of the 40 bits when m1 and m2 are added (movp's carry)
static void set_mul(dsp_lle_state& s, s64 v)
{
	s.pl = (u16)v;
	s.pm1 = (u16)(v >> 16);
	s.ph = (u16)((v >> 32) & 0xFF);
	s.pm2 = 0;
	if (v >= 0 && v < 0xFFF00000)
	{
		s.pm2 = (u16)(s.pm1 + 0x10);
		s.pm1 = 0xFFF0;
		s.ph = 0xFF;
	}
}
static void set_prod(dsp_lle_state& s, s64 v)
{
	s.pl = (u16)v;
	s.pm1 = (u16)(v >> 16);
	s.ph = (u16)((v >> 32) & 0xFF);
	s.pm2 = 0;
}

//stacks : rings of 8 / 4 values , the top is st[n] , sp[n] of them are in use .
//one more or a pop of none is exception 1 , nothing masks that one
static const u8 stack_max[4] = { 8, 4, 4, 4 };

static void stovf(dsp_lle_state& s)
{
	if (!(s.exc >> DEXC_STOVF & 1))
		s.exc_wait = 2;
	s.exc |= 1 << DEXC_STOVF;
}

static void push(dsp_lle_state& s, u32 n, u16 v)
{
	u32 m = stack_max[n] - 1;
	s.stk[n][s.pt[n]] = s.st[n];
	s.pt[n] = (s.pt[n] + 1) & m;
	s.st[n] = v;
	if (s.sp[n] > m)
		stovf(s);
	else
		s.sp[n]++;
	if (s.sp[n] > dsp_stats.depth[n])
		dsp_stats.depth[n] = s.sp[n];
}

static u16 pop(dsp_lle_state& s, u32 n)
{
	u32 m = stack_max[n] - 1;
	u16 v = s.st[n];
	s.stk[n][s.pt[n]] = v;
	s.pt[n] = (s.pt[n] - 1) & m;
	s.st[n] = s.stk[n][s.pt[n]];
	if (s.sp[n])
		s.sp[n]--;
	else if (n != 2)
		stovf(s);
	return v;
}

u16 dsp_pop_pc(dsp_lle_state& s)
{
	return pop(s, 0);
}

//circular buffers : wr + 1 words up to the end of a block of the next power of 2 (2 at least) .
//up : around when the step carries out of the block , down : when it ends below the buffer or in a lower block
static u16 ar_step(u16 ar, u16 wr, u16 ix, u32 cin)
{
	u32 m = wr | 1;
	m |= m >> 1;
	m |= m >> 2;
	m |= m >> 4;
	m |= m >> 8;
	u16 r = (u16)(ar + ix + cin);
	bool carry = (ar & m) + (ix & m) + cin > m;
	if (!(ix & 0x8000))
		return carry ? (u16)(r - wr - 1) : r;
	return !carry || (r & m) < m - wr ? (u16)(r + wr + 1) : r;
}
static void ar_inc(dsp_lle_state& s, u32 i)
{
	s.ar[i] = ar_step(s.ar[i], s.wr[i], 0, 1);
}
static void ar_dec(dsp_lle_state& s, u32 i)
{
	s.ar[i] = ar_step(s.ar[i], s.wr[i], 0xFFFF, 0);
}
static void ar_ix(dsp_lle_state& s, u32 i, u32 x)
{
	s.ar[i] = ar_step(s.ar[i], s.wr[i], s.ix[x], 0);
}

//flags of a 40 bit result
static void flags(dsp_lle_state& s, s64 v, bool c, bool o)
{
	u32 f = s.sr & ~DSR_ARITH;
	if (c)
		f |= DSR_C;
	if (o)
		f |= DSR_O | DSR_OS;
	if (v == 0)
		f |= DSR_Z;
	if (v < 0)
		f |= DSR_S;
	if (v != (s32)v)
		f |= DSR_AS;
	if (((v >> 31) & 1) == ((v >> 30) & 1))
		f |= DSR_TB;
	s.sr = (u16)f;
}

//a + b , a - b w/ flags , the carry is a carry (not a borrow) for both
static s64 add(dsp_lle_state& s, s64 a, s64 b)
{
	s64 r = sx40(a + b);
	flags(s, r, u40(r) < u40(a), (a < 0) == (b < 0) && (r < 0) != (a < 0));
	return r;
}
static s64 sub(dsp_lle_state& s, s64 a, s64 b)
{
	s64 r = sx40(a - b);
	flags(s, r, u40(a) >= u40(b), (a < 0) != (b < 0) && (r < 0) != (a < 0));
	return r;
}

//the product as an operand is two : h:m1:l and m2 << 16 . each addition's carry and overflow flips the flag
struct prod_flags
{
	bool c, o;
};
static prod_flags prod_co(const dsp_lle_state& s)
{
	s64 a = sx40((s64)s.ph << 32 | (s64)s.pm1 << 16 | s.pl), b = (s64)s.pm2 << 16;
	s64 r = sx40(a + b);
	return { u40(r) < u40(a), a >= 0 && r < 0 };
}

static bool cond(const dsp_lle_state& s, u32 cc)
{
	bool o = s.sr & DSR_O, sg = s.sr & DSR_S, z = s.sr & DSR_Z, c = s.sr & DSR_C;
	bool as = s.sr & DSR_AS, tb = s.sr & DSR_TB, lz = s.sr & DSR_LZ;
	bool r = true;
	switch (cc >> 1)
	{
	case 0:
		r = o == sg;
		break;
	case 1:
		r = o == sg && !z;
		break;
	case 2:
		r = !z;
		break;
	case 3:
		r = !c;
		break;
	case 4:
		r = !as;
		break;
	case 5:
		r = (as || tb) && !z;
		break;
	case 6:
		r = !lz;
		break;
	case 7:
		//o , always
		return cc == 15 || o;
	}
	return r != (cc & 1);
}

u16 dsp_acm_sat(const dsp_lle_state& s, u32 i)
{
	s64 v = s.ac[i];
	if ((s.sr & DSR_SXM) && v != (s32)v)
		return v < 0 ? 0x8000 : 0x7FFF;
	return (u16)(v >> 16);
}

//the 32 registers , as moves and stores read them
static u16 reg_rd(dsp_lle_state& s, u32 r)
{
	switch (r)
	{
	case DR_AR0 ... DR_AR0 + 3:
		return s.ar[r];
	case DR_IX0 ... DR_IX0 + 3:
		return s.ix[r & 3];
	case DR_WR0 ... DR_WR0 + 3:
		return s.wr[r & 3];
	case DR_ST0 ... DR_ST0 + 3:
		return pop(s, r & 3);
	case DR_AC0H:
	case DR_AC1H:
		return (u16)(s.ac[r & 1] >> 32);
	case DR_CR:
		return s.cr;
	case DR_SR:
		return s.sr;
	case DR_PRODL:
		return s.pl;
	case DR_PRODM1:
		return s.pm1;
	case DR_PRODH:
		return s.ph;
	case DR_PRODM2:
		return s.pm2;
	case DR_AX0L:
	case DR_AX1L:
		return (u16)s.ax[r & 1];
	case DR_AX0H:
	case DR_AX1H:
		return (u16)(s.ax[r & 1] >> 16);
	case DR_AC0L:
	case DR_AC1L:
		return (u16)s.ac[r & 1];
	default:
		return dsp_acm_sat(s, r & 1);
	}
}

static void reg_wr(dsp_lle_state& s, u32 r, u16 v)
{
	u32 i = r & 1;
	switch (r)
	{
	case DR_AR0 ... DR_AR0 + 3:
		s.ar[r] = v;
		break;
	case DR_IX0 ... DR_IX0 + 3:
		s.ix[r & 3] = v;
		break;
	case DR_WR0 ... DR_WR0 + 3:
		s.wr[r & 3] = v;
		break;
	case DR_ST0 ... DR_ST0 + 3:
		//only bloop writes the loop address stack
		if (r != DR_ST0 + 2)
			push(s, r & 3, v);
		break;
	case DR_AC0H:
	case DR_AC1H:
		s.ac[i] = (s64)(s8)v * (1ll << 32) | (s.ac[i] & 0xFFFFFFFF);
		break;
	case DR_CR:
		s.cr = v & 0xFF;
		break;
	case DR_SR:
		//bit 8 isn't there
		s.sr = v & 0xFEFF;
		break;
	case DR_PRODL:
		s.pl = v;
		break;
	case DR_PRODM1:
		s.pm1 = v;
		break;
	case DR_PRODH:
		s.ph = v & 0xFF;
		break;
	case DR_PRODM2:
		s.pm2 = v;
		break;
	case DR_AX0L:
	case DR_AX1L:
		s.ax[i] = (s.ax[i] & 0xFFFF0000) | v;
		break;
	case DR_AX0H:
	case DR_AX1H:
		s.ax[i] = (s.ax[i] & 0xFFFF) | (u32)v << 16;
		break;
	case DR_AC0L:
	case DR_AC1L:
		s.ac[i] = (s.ac[i] & ~0xFFFFll) | v;
		break;
	default:
		//40 bit mode : the whole accumulator
		if (s.sr & DSR_SXM)
			s.ac[i] = (s64)(s16)v * 0x10000;
		else
			s.ac[i] = (s.ac[i] & ~0xFFFF0000ll) | (s64)v << 16;
	}
}

static INLINE s64 axh(const dsp_lle_state& s, u32 i)
{
	return (s16)(s.ax[i] >> 16);
}
//ax0/ax1.l/h (0x18 + r) as a signed 16 bit number
static INLINE s64 ax_part(const dsp_lle_state& s, u32 r)
{
	return (s16)(r & 2 ? s.ax[r & 1] >> 16 : s.ax[r & 1]);
}

//multiplier : 16 x 16 , doubled unless AM
static s64 mul(const dsp_lle_state& s, s64 a, s64 b)
{
	s64 p = a * b;
	return s.sr & DSR_AM ? p : p * 2;
}
static INLINE s64 acm(const dsp_lle_state& s, u32 i)
{
	return (s16)(s.ac[i] >> 16);
}

//shifts , n : bit 6 clear left by bits 5:0 , set right by 64 - bits 5:0 (0 : no shift)
static s64 shift(s64 v, u32 n, bool arith)
{
	if (!(n & 0x40))
		return sx40((s64)((u64)v << (n & 63)));
	n = (64 - (n & 63)) & 63;
	return arith ? v >> n : sx40((s64)(u40(v) >> n));
}

//drops the low half , to the nearest , halves to even
static s64 round_l(s64 v, bool* c, bool* o)
{
	s64 r = sx40(v + (v & 0x10000 ? 0x8000 : 0x7FFF));
	*c = u40(r) < u40(v);
	*o = v >= 0 && r < 0;
	return r & ~0xFFFFll;
}

//acD = the product , rounded or not
static void movp(dsp_lle_state& s, u32 d, bool round)
{
	prod_flags f = prod_co(s);
	bool c = false, o = false;
	s64 v = dsp_prod(s);
	if (round)
		v = round_l(v, &c, &o);
	s.ac[d] = v;
	flags(s, v, f.c != c, f.o != o);
}

static void addp(dsp_lle_state& s, u32 d)
{
	prod_flags f = prod_co(s);
	s64 a = s.ac[d], b = dsp_prod(s), r = sx40(a + b);
	s.ac[d] = r;
	flags(s, r, (u40(r) < u40(a)) != f.c, ((a < 0) == (b < 0) && (r < 0) != (a < 0)) != f.o);
}

//acD.m op , zero and sign are the 16 bits' , above s32 the whole accumulator's
static void logic(dsp_lle_state& s, u32 d, u16 v)
{
	s.ac[d] = (s.ac[d] & ~0xFFFF0000ll) | (s64)v << 16;
	flags(s, s.ac[d], false, false);
	s.sr &= ~(DSR_Z | DSR_S);
	if (v == 0)
		s.sr |= DSR_Z;
	if (v & 0x8000)
		s.sr |= DSR_S;
}

//parallel half : reads (registers and memory) before the main op , writes after it
struct ext_wr
{
	u32 n;
	u8 reg[2];
	u16 v[2];
};

static void ext_run(dsp_lle_state& s, u8 x, ext_wr* w)
{
	u32 id = dsp_ext_of[x];
	dsp_stats.ext[id]++;
	w->n = 0;
	auto load = [&](u32 r, u32 a) {
		w->reg[w->n] = (u8)r;
		w->v[w->n++] = dsp_dmem_rd(s, s.ar[a]);
	};
	switch (id)
	{
	case DEX_NOP:
		return;
	case DEX_DR:
		ar_dec(s, x & 3);
		return;
	case DEX_IR:
		ar_inc(s, x & 3);
		return;
	case DEX_NR:
		ar_ix(s, x & 3, x & 3);
		return;
	case DEX_MV:
		w->reg[0] = DR_AX0L + ((x >> 2) & 3);
		w->v[0] = reg_rd(s, DR_AC0L + (x & 3));
		w->n = 1;
		return;
	case DEX_S:
	case DEX_SN:
		dsp_dmem_wr(s, s.ar[x & 3], reg_rd(s, DR_AC0L + ((x >> 3) & 3)));
		if (id == DEX_S)
			ar_inc(s, x & 3);
		else
			ar_ix(s, x & 3, x & 3);
		return;
	case DEX_L:
	case DEX_LN:
		load(DR_AX0L + ((x >> 3) & 7), x & 3);
		if (id == DEX_L)
			ar_inc(s, x & 3);
		else
			ar_ix(s, x & 3, x & 3);
		return;
	case DEX_LS:
	case DEX_LSN:
	case DEX_LSM:
	case DEX_LSNM:
	case DEX_SL:
	case DEX_SLN:
	case DEX_SLM:
	case DEX_SLNM: {
		//l : the load at ar0 , the store at ar3 , s : the other way around
		u32 ld = x & 2 ? 3 : 0;
		u16 v = dsp_acm_sat(s, x & 1);
		load(DR_AX0L + ((x >> 4) & 3), ld);
		dsp_dmem_wr(s, s.ar[3 - ld], v);
		if (x & 4)
			ar_ix(s, 0, 0);
		else
			ar_inc(s, 0);
		if (x & 8)
			ar_ix(s, 3, 3);
		else
			ar_inc(s, 3);
		return;
	}
	default: {
		//two loads , ar3's is the second . in the same 1k words of the memory there is one access , at the first's address
		u32 a = x & 3;
		if (id >= DEX_LDAX && id <= DEX_LDAXNM)
		{
			a = (x >> 5) & 1;
			load(DR_AX0H + ((x >> 4) & 1), a);
			load(DR_AX0L + ((x >> 4) & 1), 3);
		}
		else
		{
			load(DR_AX0L + ((x >> 5) & 1) * 2, a);
			load(DR_AX1L + ((x >> 4) & 1) * 2, 3);
		}
		if (s.ar[a] >> 10 == s.ar[3] >> 10)
			w->v[1] = w->v[0];
		if (x & 4)
			ar_ix(s, a, a);
		else
			ar_inc(s, a);
		if (x & 8)
			ar_ix(s, 3, 3);
		else
			ar_inc(s, 3);
	}
	}
}

//main op's accumulator writes : bit d . a parallel load of the same half is or'd in . sxm : 40 bit mode before the op
static void ext_apply(dsp_lle_state& s, const ext_wr& w, u32 acs, bool sxm)
{
	for (u32 i = 0; i < w.n; i++)
	{
		u32 r = w.reg[i], d = r & 1;
		u16 v = w.v[i];
		if (r < DR_AC0L)
		{
			reg_wr(s, r, v);
			continue;
		}
		bool both = acs >> d & 1;
		if (r < DR_AC0M)
			s.ac[d] = both ? s.ac[d] | v : (s.ac[d] & ~0xFFFFll) | v;
		else
		{
			//40 bit mode : the low half goes , the top is the sign's unless the main op writes it
			s64 m = both ? (s64)v << 16 | (s.ac[d] & 0xFFFF0000) : (s64)v << 16;
			s64 a = s.ac[d] & ~0xFFFF0000ll;
			if (sxm)
				a = both ? a & ~0xFFFFll : (s64)(s16)v * 0x10000 & ~0xFFFF0000ll;
			s.ac[d] = a | m;
		}
	}
}

//instructions w/o a parallel half , pc is past the first word
static void exec_ctl(dsp_lle_state& s, u32 id, u16 op, u32* cyc)
{
	u32 d = (op >> 8) & 1;
	u16 imm = 0;
	if (dsp_ops[id].words == 2)
	{
		imm = dsp_imem_rd(s.pc);
		s.pc++;
		*cyc = 2;
	}
	switch (id)
	{
	case DOP_NOP:
		return;
	case DOP_DAR:
		ar_dec(s, op & 3);
		return;
	case DOP_IAR:
		ar_inc(s, op & 3);
		return;
	case DOP_SUBARN:
		s.ar[op & 3] = ar_step(s.ar[op & 3], s.wr[op & 3], (u16)~s.ix[op & 3], 1);
		return;
	case DOP_ADDARN:
		ar_ix(s, op & 3, (op >> 2) & 3);
		return;
	case DOP_HALT:
		dsp_lle_halt();
		return;
	case DOP_LOOP:
	case DOP_LOOPI: {
		u16 n = id == DOP_LOOP ? reg_rd(s, op & 31) : op & 0xFF;
		s.rep = n;
		//none : skips a word . a 2 word instruction doesn't repeat right on the hardware either , nothing does that
		if (n == 0)
		{
			s.pc++;
			s.stall++;
		}
		return;
	}
	case DOP_BLOOP:
	case DOP_BLOOPI: {
		u16 n = id == DOP_BLOOP ? reg_rd(s, op & 31) : op & 0xFF;
		if (n == 0)
		{
			s.pc = imm + 1;
			s.stall += 2;
		}
		else
		{
			push(s, 0, s.pc);
			push(s, 2, imm);
			push(s, 3, n);
			//too late for the instruction after this one to be the block's end
			s.lp_new = 2;
		}
		return;
	}
	case DOP_LRI:
		reg_wr(s, op & 31, imm);
		return;
	case DOP_LR:
		reg_wr(s, op & 31, dsp_dmem_rd(s, imm));
		return;
	case DOP_SR:
		dsp_dmem_wr(s, imm, reg_rd(s, op & 31));
		return;
	case DOP_ADDI:
		s.ac[d] = add(s, s.ac[d], (s64)(s16)imm * 0x10000);
		return;
	case DOP_CMPI:
		sub(s, s.ac[d], (s64)(s16)imm * 0x10000);
		return;
	case DOP_ADDIS:
		s.ac[d] = add(s, s.ac[d], (s64)(s8)op * 0x10000);
		return;
	case DOP_CMPIS:
		sub(s, s.ac[d], (s64)(s8)op * 0x10000);
		return;
	case DOP_XORI:
		logic(s, d, (u16)(acm(s, d) ^ imm));
		return;
	case DOP_ANDI:
		logic(s, d, (u16)(acm(s, d) & imm));
		return;
	case DOP_ORI:
		logic(s, d, (u16)(acm(s, d) | imm));
		return;
	case DOP_ANDF:
	case DOP_ANDCF:
		if ((acm(s, d) & imm) == (id == DOP_ANDF ? 0 : imm))
			s.sr |= DSR_LZ;
		else
			s.sr &= ~DSR_LZ;
		return;
	case DOP_ILRR:
	case DOP_ILRRD:
	case DOP_ILRRI:
	case DOP_ILRRN:
		reg_wr(s, DR_AC0M + d, dsp_imem_rd(s.ar[op & 3]));
		s.stall += 2;
		if (id == DOP_ILRRD)
			ar_dec(s, op & 3);
		else if (id == DOP_ILRRI)
			ar_inc(s, op & 3);
		else if (id == DOP_ILRRN)
			ar_ix(s, op & 3, op & 3);
		return;
	case DOP_LSRN:
	case DOP_ASRN:
		//these two count to the right
		s.ac[0] = shift(s.ac[0], (u32)-acm(s, 1), id == DOP_ASRN);
		flags(s, s.ac[0], false, false);
		return;
	case DOP_LSL:
	case DOP_LSR:
	case DOP_ASL:
	case DOP_ASR:
		s.ac[d] = shift(s.ac[d], op & 0x7F, id == DOP_ASR);
		flags(s, s.ac[d], false, false);
		return;
	case DOP_IFCC:
		//skips a word , not an instruction
		if (!cond(s, op & 15))
		{
			s.pc++;
			s.stall++;
		}
		return;
	case DOP_JCC:
		if (cond(s, op & 15))
			s.pc = imm;
		else
			s.stall++;
		return;
	case DOP_CALLCC:
		if (cond(s, op & 15))
		{
			push(s, 0, s.pc);
			s.pc = imm;
		}
		else
			s.stall++;
		return;
	case DOP_JRCC:
	case DOP_CALLRCC:
		s.stall++;
		if (cond(s, op & 15))
		{
			u16 a = reg_rd(s, (op >> 5) & 7);
			if (id == DOP_CALLRCC)
				push(s, 0, s.pc);
			s.pc = a;
		}
		return;
	case DOP_RETCC:
		s.stall++;
		if (cond(s, op & 15))
			s.pc = pop(s, 0);
		return;
	case DOP_RTICC:
		s.stall++;
		if (cond(s, op & 15))
		{
			reg_wr(s, DR_SR, pop(s, 1));
			s.pc = pop(s, 0);
		}
		return;
	case DOP_LRIS:
		reg_wr(s, DR_AX0L + ((op >> 8) & 7), (u16)(s8)op);
		return;
	case DOP_SBCLR:
		//all but AM , m0 / m2 are for that
		reg_wr(s, DR_SR, (u16)(s.sr & ~((1 << ((op & 7) + 6)) & ~DSR_AM)));
		return;
	case DOP_SBSET:
		reg_wr(s, DR_SR, (u16)(s.sr | ((1 << ((op & 7) + 6)) & ~DSR_AM)));
		return;
	case DOP_SI:
		dsp_dmem_wr(s, 0xFF00 | (op & 0xFF), imm);
		return;
	case DOP_LRR:
	case DOP_LRRD:
	case DOP_LRRI:
	case DOP_LRRN:
	case DOP_SRR:
	case DOP_SRRD:
	case DOP_SRRI:
	case DOP_SRRN: {
		u32 a = (op >> 5) & 3, at = s.ar[a];
		//the store's value first , the load last : the address step doesn't show in either
		u16 v = op & 0x0200 ? reg_rd(s, op & 31) : dsp_dmem_rd(s, (u16)at);
		switch ((op >> 7) & 3)
		{
		case 1:
			ar_dec(s, a);
			break;
		case 2:
			ar_inc(s, a);
			break;
		case 3:
			ar_ix(s, a, a);
			break;
		}
		if (op & 0x0200)
			dsp_dmem_wr(s, (u16)at, v);
		else
			reg_wr(s, op & 31, v);
		return;
	}
	case DOP_MRR:
		reg_wr(s, (op >> 5) & 31, reg_rd(s, op & 31));
		return;
	case DOP_LRS:
		reg_wr(s, DR_AX0L + ((op >> 8) & 7), dsp_dmem_rd(s, (u16)(s.cr << 8 | (op & 0xFF))));
		return;
	case DOP_SRSH:
		dsp_dmem_wr(s, (u16)(s.cr << 8 | (op & 0xFF)), reg_rd(s, DR_AC0H + d));
		return;
	case DOP_SRS:
		dsp_dmem_wr(s, (u16)(s.cr << 8 | (op & 0xFF)), reg_rd(s, DR_AC0L + ((op >> 8) & 3)));
		return;
	}
	dsp_lle_unknown(s, op);
}

//the arithmetic ones , w/ their parallel half
static void exec_alu(dsp_lle_state& s, u32 id, u16 op)
{
	ext_wr w;
	u8 x = dsp_ext_byte(op);
	w.n = 0;
	if (dsp_ext_of[x] != DEX_NOP)
		ext_run(s, x, &w);
	u32 d = (op >> 8) & 1;
	u32 b9 = (op >> 9) & 1, b11 = (op >> 11) & 1, b12 = (op >> 12) & 1;
	u32 acs = 1 << d;//accumulators written
	s64 p = dsp_prod(s);
	bool sxm = s.sr & DSR_SXM;
	switch (id)
	{
	case DOP_XORR:
		logic(s, d, (u16)(acm(s, d) ^ axh(s, b9)));
		break;
	case DOP_ANDR:
		logic(s, d, (u16)(acm(s, d) & axh(s, b9)));
		break;
	case DOP_ORR:
		logic(s, d, (u16)(acm(s, d) | axh(s, b9)));
		break;
	case DOP_ANDC:
		logic(s, d, (u16)(acm(s, d) & acm(s, 1 - d)));
		break;
	case DOP_ORC:
		logic(s, d, (u16)(acm(s, d) | acm(s, 1 - d)));
		break;
	case DOP_XORC:
		logic(s, d, (u16)(acm(s, d) ^ acm(s, 1 - d)));
		break;
	case DOP_NOT:
		logic(s, d, (u16)~acm(s, d));
		break;
	case DOP_LSRNRX:
	case DOP_ASRNRX:
		s.ac[d] = shift(s.ac[d], (u32)axh(s, b9), id == DOP_ASRNRX);
		flags(s, s.ac[d], false, false);
		break;
	case DOP_LSRNR:
	case DOP_ASRNR:
		s.ac[d] = shift(s.ac[d], (u32)acm(s, 1 - d), id == DOP_ASRNR);
		flags(s, s.ac[d], false, false);
		break;
	case DOP_ADDR:
		s.ac[d] = add(s, s.ac[d], ax_part(s, (op >> 9) & 3) * 0x10000);
		break;
	case DOP_ADDAX:
		s.ac[d] = add(s, s.ac[d], (s32)s.ax[b9]);
		break;
	case DOP_ADD:
		s.ac[d] = add(s, s.ac[d], s.ac[1 - d]);
		break;
	case DOP_ADDP:
		addp(s, d);
		break;
	case DOP_SUBR:
		s.ac[d] = sub(s, s.ac[d], ax_part(s, (op >> 9) & 3) * 0x10000);
		break;
	case DOP_SUBAX:
		s.ac[d] = sub(s, s.ac[d], (s32)s.ax[b9]);
		break;
	case DOP_SUB:
		s.ac[d] = sub(s, s.ac[d], s.ac[1 - d]);
		break;
	case DOP_SUBP: {
		//a borrow here , unlike the other subtractions
		prod_flags f = prod_co(s);
		s64 a = s.ac[d], r = sx40(a - p);
		s.ac[d] = r;
		flags(s, r, (u40(a) < u40(p)) != f.c, ((a < 0) != (p < 0) && (r < 0) != (a < 0)) != f.o);
		break;
	}
	case DOP_MOVR:
		s.ac[d] = ax_part(s, (op >> 9) & 3) * 0x10000;
		flags(s, s.ac[d], false, false);
		break;
	case DOP_MOVAX:
		s.ac[d] = (s32)s.ax[b9];
		flags(s, s.ac[d], false, false);
		break;
	case DOP_MOV:
		s.ac[d] = s.ac[1 - d];
		flags(s, s.ac[d], false, false);
		break;
	case DOP_MOVP:
	case DOP_MOVPZ:
		movp(s, d, id == DOP_MOVPZ);
		break;
	case DOP_MOVNP: {
		prod_flags f = prod_co(s);
		s.ac[d] = sx40(-p);
		flags(s, s.ac[d], (p != 0) != f.c, (p < 0 && s.ac[d] < 0) != f.o);
		break;
	}
	case DOP_ADDPAXZ: {
		//the sum is rounded
		prod_flags f = prod_co(s);
		bool c, o;
		s64 b = axh(s, b9) * 0x10000, t = sx40(p + b), r = round_l(t, &c, &o);
		s.ac[d] = r;
		flags(s, r, ((u40(t) < u40(p)) != c) != f.c, (((p < 0) == (b < 0) && (t < 0) != (p < 0)) != o) != f.o);
		break;
	}
	case DOP_ADDAXL:
		s.ac[d] = add(s, s.ac[d], (u16)s.ax[b9]);
		break;
	case DOP_INCM:
		s.ac[d] = add(s, s.ac[d], 0x10000);
		break;
	case DOP_INC:
		s.ac[d] = add(s, s.ac[d], 1);
		break;
	case DOP_DECM:
		s.ac[d] = sub(s, s.ac[d], 0x10000);
		break;
	case DOP_DEC:
		s.ac[d] = sub(s, s.ac[d], 1);
		break;
	case DOP_NEG:
		s.ac[d] = sub(s, 0, s.ac[d]);
		break;
	case DOP_NX:
		acs = 0;
		break;
	case DOP_CLR:
		acs = 1 << b11;
		s.ac[b11] = 0;
		flags(s, 0, false, false);
		break;
	case DOP_CMP:
		acs = 0;
		sub(s, s.ac[0], s.ac[1]);
		break;
	case DOP_CMPAXH:
		acs = 0;
		sub(s, s.ac[b11], axh(s, b12) * 0x10000);
		break;
	case DOP_CLRP:
		//what the multiplier leaves for 0
		acs = 0;
		s.pl = 0;
		s.pm1 = 0xFFF0;
		s.ph = 0xFF;
		s.pm2 = 0x10;
		break;
	case DOP_TSTPROD: {
		acs = 0;
		prod_flags f = prod_co(s);
		flags(s, p, f.c, f.o);
		break;
	}
	case DOP_TSTAXH:
		acs = 0;
		flags(s, axh(s, d) * 0x10000, false, false);
		break;
	case DOP_TST:
		acs = 0;
		flags(s, s.ac[b11], false, false);
		break;
	case DOP_M2:
		acs = 0;
		s.sr &= ~DSR_AM;
		break;
	case DOP_M0:
		acs = 0;
		s.sr |= DSR_AM;
		break;
	case DOP_CLR15:
		acs = 0;
		s.sr &= ~DSR_SU;
		break;
	case DOP_SET15:
		acs = 0;
		s.sr |= DSR_SU;
		break;
	case DOP_SET16:
		acs = 0;
		s.sr &= ~DSR_SXM;
		break;
	case DOP_SET40:
		acs = 0;
		s.sr |= DSR_SXM;
		break;
	case DOP_ASR16:
		acs = 1 << b11;
		s.ac[b11] >>= 16;
		flags(s, s.ac[b11], false, false);
		break;
	case DOP_ABS:
		acs = 1 << b11;
		if (s.ac[b11] < 0)
			s.ac[b11] = sx40(-s.ac[b11]);
		flags(s, s.ac[b11], false, false);
		break;
	case DOP_LSL16:
		s.ac[d] = sx40(s.ac[d] * 0x10000);
		flags(s, s.ac[d], false, false);
		break;
	case DOP_LSR16:
		s.ac[d] = (s64)(u40(s.ac[d]) >> 16);
		flags(s, s.ac[d], false, false);
		break;
	case DOP_CLRL: {
		bool c, o;
		s.ac[d] = round_l(s.ac[d], &c, &o);
		flags(s, s.ac[d], c, o);
		break;
	}
	case DOP_MULAXH:
		acs = 0;
		set_mul(s, mul(s, axh(s, 0), axh(s, 0)));
		break;
	case DOP_MADDX:
		acs = 0;
		set_prod(s, p + mul(s, ax_part(s, b9 * 2), ax_part(s, 1 + d * 2)));
		break;
	case DOP_MSUBX:
		acs = 0;
		set_prod(s, p - mul(s, ax_part(s, b9 * 2), ax_part(s, 1 + d * 2)));
		break;
	case DOP_MADDC:
		acs = 0;
		set_prod(s, p + mul(s, acm(s, b9), axh(s, d)));
		break;
	case DOP_MSUBC:
		acs = 0;
		set_prod(s, p - mul(s, acm(s, b9), axh(s, d)));
		break;
	case DOP_MADD:
		acs = 0;
		set_prod(s, p + mul(s, ax_part(s, d), axh(s, d)));
		break;
	case DOP_MSUB:
		acs = 0;
		set_prod(s, p - mul(s, ax_part(s, d), axh(s, d)));
		break;
	default: {
		//multiply , w/ the last product moved or added to acD
		s64 m;
		if ((op >> 13) == 5)
		{
			//mulx.. : the only ones SU changes , it makes the low halves unsigned
			s64 a = ax_part(s, b12 * 2), b = ax_part(s, 1 + b11 * 2);
			if (s.sr & DSR_SU)
			{
				if (!b12)
					a = (u16)a;
				if (!b11)
					b = (u16)b;
			}
			m = mul(s, a, b);
		}
		else if ((op >> 13) == 6)
			m = mul(s, acm(s, b12), axh(s, b11));//mulc..
		else
			m = mul(s, ax_part(s, b11), axh(s, b11));//mul..
		switch ((op >> 9) & 3)
		{
		case 0:
			acs = 0;
			break;
		case 1:
			movp(s, d, true);
			break;
		case 2:
			addp(s, d);
			break;
		case 3:
			movp(s, d, false);
			break;
		}
		set_mul(s, m);
	}
	}
	ext_apply(s, w, acs, sxm);
}

//a cycle per word , and what else it took in s.stall
u32 dsp_exec(dsp_lle_state& s)
{
	//exceptions , between instructions , not inside a loop / loopi
	if (s.exc && !s.rep)
	{
		if (s.exc_wait)
			s.exc_wait--;
		for (u32 n = 1; n < 8; n++)
		{
			u32 en = n == DEXC_INT ? DSR_EIE : DSR_IE;
			if (!(s.exc >> n & 1) || (n == DEXC_STOVF ? s.exc_wait != 0 : !(s.sr & en)))
				continue;
			//these pushes don't raise the stack one again
			u16 was = s.exc;
			push(s, 0, s.pc);
			push(s, 1, s.sr);
			s.exc = (u16)(was & ~(1 << n));
			s.pc = (u16)(n * 2);
			dsp_stats.exc[n]++;
			break;
		}
	}
	u16 pc = s.pc;
	dsp_op_pc = pc;
	u16 op = dsp_imem_rd(pc);
	u32 id = dsp_op_of[op];
	u32 cyc = 1;
	bool rep = s.rep != 0;
	dsp_stats.op[id]++;
	s.pc++;
	if (dsp_has_ext(op))
		exec_alu(s, id, op);
	else
		exec_ctl(s, id, op, &cyc);
	//loop / loopi : the same one again
	if (rep && --s.rep)
	{
		s.pc = pc;
		return cyc;
	}
	//the last word of a block : around , or out of it . a word skipped by if / loop 0 counts as run ,
	//a jump , call or return there counts the turn but goes where it goes (or on) , the first word after a bloop is too early
	bool jump = id == DOP_JCC || id == DOP_CALLCC || id == DOP_JRCC || id == DOP_CALLRCC || id == DOP_RETCC || id == DOP_RTICC;
	bool skip = id == DOP_IFCC || id == DOP_LOOP || id == DOP_LOOPI;
	u16 end = skip ? (u16)(s.pc - 1) : (u16)(pc + cyc - 1);
	bool fresh = s.lp_new == 1 && cyc == 1;
	s.lp_new = s.lp_new == 2;
	if (s.sp[2] && s.st[2] == end && !fresh && (!s.rep || skip) && id != DOP_BLOOP && id != DOP_BLOOPI)
	{
		if (--s.st[3])
		{
			if (!jump)
				s.pc = s.st[0];
		}
		else
		{
			pop(s, 0);
			pop(s, 2);
			pop(s, 3);
		}
	}
	return cyc;
}
