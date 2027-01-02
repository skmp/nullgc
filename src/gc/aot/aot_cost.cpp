//what each row of an A32 ir takes : the insns the encoder makes of it (a dry run , a32_row) , what they are for , an estimate of
//the Cortex-A9's cycles . the rows' notes in the final ir , lines per block for tools/aot_weigh.py (docs/dynarec/AOT.md)
//the estimate : issue cycles + half of what the result takes longer than that (some of it is hidden by the insns
//between) . one insn at a time (the A9 can do two) , every load hits the first level cache , branches are predicted . the
//numbers are the A9's and its fpu's reference manuals' as remembered : nothing in here was measured on the board but how long neon waits for the vfp
#include "aot_opt.h"
#include "aot_nat.h"
#include "aot_a32_dec.h"
#include "gc/jit/passes.h"
#include "gc/jit/jit.h"
#include "gc/jit/a32_enc.h"
#include "gc/jit/cbuf.h"
#include "gc/gekko/gisa.h"
#include <algorithm>

static const char* const kKind[AK_COUNT] = { "ctxld", "ctxst", "name", "pipe", "hptr", "const", "spill", "fill", "conv", "call", "ret", "time", "check", "cr", "ramld", "ramst", "alu", "fp", "move", "branch", "ccall", "exit", "disp", "frame" };
const char* aot_kind_name(u32 k)
{
	return kKind[k];
}

//---- cycles ---- in halves : 2 * issue + (latency - issue)
#define CY(i, l) (2 * (i) + ((l) > (i) ? (l) - (i) : 0))
static u32 bits(u32 m)
{
	return (u32)__builtin_popcount(m);
}
static u32 c_fp(u32 w)
{
	const u32 op = w >> 20 & 0xB, o2 = w >> 16 & 15, o3 = w >> 6 & 3;
	const bool d = (w >> 8 & 15) == 11;
	switch (op)
	{
	case 0://vmla vmls
	case 1://vnmla vnmls
		return d ? CY(2, 9) : CY(1, 8);
	case 2://vmul vnmul
		return d ? CY(2, 6) : CY(1, 5);
	case 3://vadd vsub
		return CY(1, 4);
	case 8:
		return d ? CY(20, 25) : CY(10, 15);
	}
	if (o2 == 1 && o3 == 3)//vsqrt
		return d ? CY(28, 32) : CY(13, 17);
	//vmov vabs vneg vcmp ; vcvt
	return o2 < 2 || o2 == 4 || o2 == 5 || !(o3 & 1) ? CY(1, 2) : CY(1, 4);
}
u32 aot_a9_cyc(u32 w)
{
	const u32 g = w >> 25 & 7;
	const bool ld = w >> 20 & 1;
	if (w >> 28 == 15)
	{
		//neon by a lane : as by a register
		if (g == 1 && (w & 0x00800350) == 0x00800140 && (w >> 20 & 3) == 2)
			return w & 0x800 ? CY(1, 5) : CY(1, 8);
		if (g == 1)//neon
			return (w >> 8 & 15) != 13 || !(w & 0x10) ? CY(1, 4) : w >> 24 & 1 ? CY(1, 5)
			                                                                   : CY(1, 8);
		if ((w >> 24 & 15) != 4)
			return 2;
		if (w >> 23 & 1)
			return CY(1, 3);
		//vld1 vst1 {d ..} : two registers a cycle , one more as nothing is said about the alignment
		const u32 t = w >> 8 & 15, n = t == 7 ? 1 : t == 10  ? 2
		                                            : t == 6 ? 3
		                                                     : 4;
		return CY((n + 1) / 2 + 1, (n + 1) / 2 + 1 + ((w >> 21 & 1) ? 2 : 0));
	}
	switch (g)
	{
	case 0:
		if ((w & 0x90) == 0x90)
		{
			if (w & 0x60)//ldrh .. strh
				return ld ? CY(1, 4) : CY(1, 1);
			return w >> 24 & 1 ? CY(3, 3) : w >> 23 & 1 ? CY(3, 5)
			                                            : CY(2, 4);
		}
		if ((w & 0x0FFFFFD0) == 0x012FFF10)//bx blx
			return CY(2, 2);
		if (w & 0x10)
			return CY(1, 3);
		return w & 0xF80 ? CY(1, 2) : CY(1, 1);
	case 1:
		return CY(1, 1);
	case 3:
		if (w & 0x10)//ubfx bfi sxtb rev ..
			return CY(1, 2);
		//fall through
	case 2:
		return !ld ? CY(1, 1) : w >> 22 & 1 ? CY(1, 4)
		                                    : CY(1, 3);
	case 4: {
		const u32 n = (bits(w & 0xFFFF) + 1) / 2;
		return ld ? CY(n, n + 2) : CY(n, n);
	}
	case 5:
		return CY(1, 1);
	case 6: {
		if ((w & 0x0FE00000) == 0x0C400000)//vmov , two core registers
			return CY(1, 3);
		const bool one = (w >> 24 & 1) && !(w >> 21 & 1);
		const u32 n = one ? 1 : ((w & 0xFF) + 1) / 2;
		return ld ? CY(n, n + 2) : CY(n, n);
	}
	}
	//vmov to / from a core register , vmrs , vdup ; the rest is arithmetic
	return w & 0x10 ? CY(1, 3) : c_fp(w);
}

//---- the vfp's results ---- neon gets one , whole or a half , 8 cycles later than neon's own (measured : one in a chain 12.1
//against 4.1) , what stands between the two counts . not so what vldr loads . from one branch to the next
#define VN_WAIT 16//halves
static struct
{
	u32 now, at[64];//halves gone , when each single was made + 1 (0 : not by the vfp)
} vn;
static void vn_clear()
{
	memset(&vn, 0, sizeof(vn));
}
static u32 vn_add(u32 w, u32 cy)
{
	ad_insn i;
	u32 rd[3][2] = {}, wr[2] = {}, wait = 0;//first single , how many
	bool neon = true, vfp = false;
	const auto D = [](u32(&x)[2], u32 d, u32 n) { x[0] = 2 * d, x[1] = 2 * n; };
	if (ad_decode(w, &i))
		switch (i.op)
		{
		case AI_N3:
			D(rd[0], i.n, 1), D(rd[1], i.m, 1), D(wr, i.d, 1);
			if (i.x == AN_MLA || i.x == AN_MLS || i.x == AN_BSL)
				D(rd[2], i.d, 1);
			break;
		case AI_NX:
			D(rd[0], i.n, 1), D(wr, i.d, 1);
			rd[1][0] = i.m, rd[1][1] = 1;
			if (i.x != AN_MUL)
				D(rd[2], i.d, 1);
			break;
		case AI_NDUP:
			rd[0][0] = i.m, rd[0][1] = 1;
			D(wr, i.d, 1);
			break;
		case AI_NSLI:
		case AI_NSRI:
			D(rd[1], i.d, 1);
			//fall through
		case AI_N2:
		case AI_NCVT:
			D(rd[0], i.m, 1), D(wr, i.d, 1);
			break;
		case AI_NEXT:
			D(rd[0], i.n, 1), D(rd[1], i.m, 1), D(wr, i.d, 1);
			break;
		case AI_NMOVL:
			D(rd[0], i.m, 1), D(wr, i.d, 2);
			break;
		case AI_NQMOVN:
			D(rd[0], i.m, 2), D(wr, i.d, 1);
			break;
		case AI_NIMM:
		case AI_NLDD:
			D(wr, i.d, 1);
			break;
		case AI_NLD:
			D(wr, i.d, i.x);
			break;
		case AI_NLD1:
			wr[0] = i.d, wr[1] = 1;
			break;
		case AI_VLDR:
			neon = false;
			wr[0] = i.f64 ? 2 * i.d : i.d, wr[1] = 1 + i.f64;
			break;
		case AI_V3:
		case AI_V2:
		case AI_VMOVI:
		case AI_VCVTF:
		case AI_VCVTI:
		case AI_VCVTR:
		case AI_VCVTX: {
			//(a double : .. into a single by vcvt , f64 is what it's of)
			const bool d = i.op == AI_VCVTF ? !i.f64 : i.op == AI_VCVTR ? false
			                                                            : i.f64 != 0;
			neon = false, vfp = true;
			wr[0] = d ? 2 * i.d : i.d, wr[1] = 1 + d;
			break;
		}
		}
	for (u32 k = 0; k < 3 && neon; k++)
		for (u32 s = rd[k][0]; s < rd[k][0] + rd[k][1] && s < 64; s++)
			if (vn.at[s] && vn.now - (vn.at[s] - 1) < VN_WAIT)
				wait = std::max(wait, VN_WAIT - (vn.now - (vn.at[s] - 1)));
	vn.now += wait + cy;
	for (u32 s = wr[0]; s < wr[0] + wr[1] && s < 64; s++)
		vn.at[s] = vfp ? vn.now + 1 : 0;
	return wait;
}

//---- the runtime's sites ---- a word each in the dry run (a32_emit.cpp e_site) : what the jit's have (rt_a32.cpp) , but for the
//calls and rets . stub : the shared code it goes through
struct csite
{
	u8 n;
	u16 c, stub, sc;
};
static const csite kSite[9] = {
	{ 1, CY(1, 1), 0, 0 },//time : sub , at a block's head a branch too
	{ 6, CY(8, 8), 0, 0 },//interp : the record's number , dc stored and loaded , bl , the way out tested
	{ 2, CY(3, 3), 0, 0 },//exit to a known pc (linked) : add , b
	{ 5, CY(6, 6), 14, CY(26, 26) },//.. to npc : then the dispatch stub (s_dispf , its bx is a guess)
	{ 4, CY(5, 5), 14, CY(26, 26) },//.. to a register
	{ 5, CY(6, 6), 0, 0 },//C : its arguments are rows of their own
	{ 3, CY(4, 4), 0, 0 },//call : bl , at the return one test , one branch (AOT.md) . a guess until frames are made
	{ 1, CY(1, 1), 0, 0 },//ret : a branch , the frame is apart (aot_frame)
	{ 4, CY(5, 5), 0, 0 },//chk_npc : ldr cmp bne , msr's bits
};
//the fp rows' C form : str lr , bl , a word ; the stub saves and restores every register
static const csite kEvall = { 3, CY(3, 3), 38, CY(110, 110) };
//mtmsr : the usual ways inline (rt_a32_interp)
static const csite kMsr = { 13, CY(16, 16), 0, 0 };

//a native function's : a bl , and what the shared stub takes (aot_nat.cpp) . every register saved and restored , C ; the table of guest
//addresses ; the late one's usual way (nothing to do)
static const csite kNatC = { 1, CY(1, 1), 38, CY(110, 110) };
static const csite kNatI = { 1, CY(1, 1), 7, CY(7, 9) };
static const csite kNatS = { 1, CY(1, 1), 16, CY(30, 32) };
//C by its bl (what the function does isn't in it) ; memcpy , memset (aot_hle.h) , the C too : its insns counted , a guess for the
//host's own . by length : aot_weigh.py
static const csite kNatE = { 1, CY(1, 1), 0, 0 };
static const csite kNatL = { 1, CY(87, 87), 0, 0 };

static aot_row rows[NIR_MAXN];

static u8 k_slot(const irn& n, u8 k)
{
	return slot_of(n.a[0]) >= S_SYN0 ? (u8)AK_NAME : k;
}
static u8 k_of(const nfn& f, const irn& n)
{
	const u32 op = n.op;
	if (op >= OP_a32_fpev2 && op <= OP_a32_fpev1)
		return AK_CCALL;
	switch (op)
	{
	case OP_h_ldctx:
		return k_slot(n, AK_CTXLD);
	case OP_h_stctx:
	case OP_a32_fpst:
		return k_slot(n, AK_CTXST);
	case OP_a32_ltst:
	case OP_a32_ltmk:
		return AK_CTXST;
	case OP_a32_divs:
	case OP_a32_divu:
		return AK_ALU;
	case OP_h_copy:
	case OP_h_pinrd:
	case OP_h_pinwr:
		return AK_MOVE;
	case OP_h_const:
	case OP_a32_fclean:
	case OP_a32_pflg:
		return AK_CONST;
	case OP_h_fill:
	case OP_a32_ldm:
		return AK_FILL;
	case OP_h_spill:
	case OP_a32_stm:
		return AK_SPILL;
	case OP_h_gblk:
	case OP_h_gchg:
	case OP_a32_gcyc:
	case OP_a32_rdtime:
	case OP_a32_gblk:
	case OP_a32_gchg:
	case OP_a32_fchg:
		return AK_TIME;
	case OP_a32_stk:
	case OP_a32_prol:
		return AK_FRAME;
	case OP_h_interp:
	case OP_a32_evcall:
	case OP_a32_evcallv:
		return AK_CCALL;
	case OP_h_br:
	case OP_a32_bcc:
		return AK_BRANCH;
	case OP_h_exit:
	case OP_h_exit_npc:
	case OP_h_exit_ind:
		return AK_EXIT;
	case OP_a32_sw:
		return AK_BRANCH;
	case OP_h_call:
	case OP_h_call_ind:
	case OP_a32_call:
	case OP_a32_calli:
	case OP_a32_tail:
	case OP_a32_taili:
		return AK_CALL;
	case OP_h_ret:
	case OP_a32_fret:
		return AK_RET;
	case OP_h_chk_npc:
	case OP_a32_accis:
	case OP_a32_al4:
	case OP_a32_al4g:
	case OP_a32_flchk:
	case OP_a32_ltlk:
	case OP_a32_ltall:
		return AK_CHECK;
	case OP_a32_setcc:
	case OP_a32_crf:
	case OP_a32_crpack:
	case OP_a32_crunpk:
	case OP_a32_fcrw:
		return AK_CR;
	case OP_a32_mld8:
	case OP_a32_mld16:
	case OP_a32_mld16s:
	case OP_a32_mld32:
		return AK_RAMLD;
	case OP_a32_mst8:
	case OP_a32_mst16:
	case OP_a32_mst32:
		return AK_RAMST;
	case OP_a32_gst8:
	case OP_a32_gst16:
	case OP_a32_gst32:
	case OP_a32_gpw8:
	case OP_a32_gpw16:
	case OP_a32_gpw32:
	case OP_a32_gptst:
	case OP_a32_gpopen:
	case OP_a32_gpp8:
	case OP_a32_gpp16:
	case OP_a32_gpp32:
	case OP_a32_gppf32:
	case OP_a32_gpclose:
	case OP_a32_gpos:
	case OP_a32_gps8:
	case OP_a32_gps16:
	case OP_a32_gps32:
	case OP_a32_gpadv:
	case OP_a32_gpchk:
	case OP_a32_gpdone:
	case OP_a32_gpend:
	case OP_a32_gpcp:
	case OP_a32_gpcpw:
	case OP_a32_gpcps:
	case OP_a32_ntopen:
	case OP_a32_ntput:
	case OP_a32_ntend:
		return AK_PIPE;
	case OP_a32_hptr:
	case OP_a32_hpea:
	case OP_a32_ahead:
	case OP_a32_pld:
		return AK_HPTR;
	case OP_a32_fld8:
	case OP_a32_fld16:
	case OP_a32_fld16s:
	case OP_a32_fld32:
	case OP_a32_hld8:
	case OP_a32_hld16:
	case OP_a32_hld16s:
	case OP_a32_hld32:
	case OP_a32_hld64:
	case OP_a32_fmld:
	case OP_a32_fmld2:
		return AK_RAMLD;
	case OP_a32_fst8:
	case OP_a32_fst16:
	case OP_a32_fst32:
	case OP_a32_hst8:
	case OP_a32_hst16:
	case OP_a32_hst32:
	case OP_a32_hst64:
	case OP_a32_fmst:
	case OP_a32_fmst2:
		return AK_RAMST;
	//a form into another : f64 f32 , ints , quantized , the fpr's word
	case OP_a32_fsts:
	case OP_a32_flds:
	case OP_a32_fldd:
	case OP_a32_fld:
	case OP_a32_fctiw:
	case OP_a32_fword:
	case OP_a32_ffctiw:
	case OP_a32_fflds:
	case OP_a32_ffsts:
	case OP_a32_ffldd:
	case OP_a32_ffldq:
	case OP_a32_ffstq:
	case OP_a32_ffcvs:
	case OP_a32_ffcvd:
	case OP_a32_fsctiw:
	case OP_a32_fsbits:
	case OP_a32_fsldq:
	case OP_a32_fsstq:
	case OP_a32_fpldq:
	case OP_a32_fpstq:
	case OP_a32_fppk:
	case OP_a32_fppkd:
	case OP_a32_fppn:
	case OP_a32_fpin:
	case OP_a32_fsci:
	case OP_a32_ffci:
		return AK_CONV;
	}
	return op > OP_a32_al4g ? (u8)AK_FP : (u8)AK_ALU;
}
static u16 pipe_bytes(const nfn& f, u32 id)
{
	switch (f.n[id].op)
	{
	case OP_a32_gst8:
	case OP_a32_gpw8:
	case OP_a32_gps8:
		return 1;
	case OP_a32_gst16:
	case OP_a32_gpw16:
	case OP_a32_gps16:
		return 2;
	case OP_a32_gst32:
	case OP_a32_gpw32:
	case OP_a32_gps32:
		return 4;
	case OP_a32_gpclose:
		return (u16)f.aux[id];
	case OP_a32_gpcp:
	case OP_a32_gpcpw:
	case OP_a32_gpcps:
		return (u16)(8 * gpcp_n(f.aux[id]));
	}
	return 0;
}

void aot_rows_clear(const nfn& f)
{
	vn_clear();
	memset(rows, 0, f.nn * sizeof(rows[0]));
}
void aot_row_add(const nfn& f, u32 id, const cbuf& c, u32 l0, u32 l1, bool cold)
{
	aot_row& r = rows[id];
	const irn& n = f.n[id];
	r.kind = k_of(f, n);
	r.pipe = pipe_bytes(f, id);
	bool by = false;
	for (u32 i = l0; i < l1; i += 4)
	{
		const u32 w = cb_get32(c, i);
		const bool cc = f.fr.on && (w & 0xFFF00000) == ANB_CALL;
		if (cc || (f.fr.on && (w & 0x0EFFFFF0) == (ANB_STUB & 0x0EFFFFF0)))
		{
			const u32 k = w & 15, cf = w & 0xFFFFF;
			//(only if the time is up)
			if (w >> 28 != 14)
			{
				r.n++;
				r.c += CY(1, 1);
				continue;
			}
			const csite& s = cc ? cf == ACF_aot_hcpy || cf == ACF_aot_hset ? kNatL : kNatE : k == 9    ? kNatI
			                                                                                 : k == 10 ? kNatS
			                                                                                           : kNatC;
			if (cold || by)
			{
				r.cold += s.n;
				continue;
			}
			r.n += s.n;
			r.c += s.c;
			r.sn += s.stub;
			r.sc += s.sc;
			r.incc |= cc;
			continue;
		}
		if ((w & 0xFFF000F0) != 0xE7F000F0)//(udf)
		{
			(cold || by ? r.cold : r.n)++;
			if (!cold && !by)
			{
				const u32 cy = aot_a9_cyc(w);
				r.c += (u16)(cy + vn_add(w, cy));
			}
			//(an access in C whose ram way is inline , mtmsr : a branch over it)
			by |= f.fr.on && (n.op == OP_h_interp || n.op == OP_a32_evcall || n.op == OP_a32_evcallv) && w >> 24 == 0xEA;
			continue;
		}
		const u32 k = w & 15;
		const bool msr = k == 1 && f.gidx[id] < f.ng && f.g[f.gidx[id]].gop == gisa::GOP_mtmsr;
		const csite& s = k < 9 ? (msr ? kMsr : kSite[k]) : kEvall;
		//(an access in C whose ram way is inline : a branch over the call)
		if (cold || (i > l0 && cb_get32(c, i - 4) >> 24 == 0xEA))
		{
			r.cold += s.n;
			continue;
		}
		const bool head = n.op == OP_h_gblk;
		r.n += s.n + head;
		r.c += s.c + (head ? CY(1, 1) : 0);
		r.sn += s.stub;
		r.sc += s.sc;
		r.incc |= !msr && (k == 1 || k == 5 || &s == &kEvall);
	}
	if (!cold && (kOps[n.op].fl & (OF_TERM | OF_CALL)))
		vn_clear();
}
//(blocks nothing leads to : a branch to itself , no code)
void aot_rows_end(const nfn& f)
{
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b) && f.rpoi[b] == NIR_NOBLK; i++)
			memset(&rows[f.seq[i]], 0, sizeof(rows[0]));
}
const aot_row& aot_row_at(u32 id)
{
	return rows[id];
}
//nir_print's : behind the row
void aot_row_note(const nfn& f, u32 id, char* b, u32 cap)
{
	const aot_row& r = rows[id];
	b[0] = 0;
	if (!r.n && !r.cold)
		return;
	u32 l = (u32)snprintf(b, cap, " ; a9 %s n=%u", kKind[r.kind], r.n);
	if (r.cold)
		l += (u32)snprintf(b + l, cap - l, "+%u", r.cold);
	l += (u32)snprintf(b + l, cap - l, " c=%u%s", r.c / 2, r.c & 1 ? ".5" : "");
	if (r.sc)
		l += (u32)snprintf(b + l, cap - l, " stub=%u", r.sc / 2);
	if (r.incc)
		l += (u32)snprintf(b + l, cap - l, " C");
	if (r.pipe)
		snprintf(b + l, cap - l, " pipe=%u", r.pipe);
}

//---- lines for the tool ----
//what makes the context's f32s f64s , or leaves some (aot_late.h) , in order : a look , a mark , a call , a ret , C that sees them
static void late_out(FILE* o, const nfn& f, u32 id)
{
	const irn& n = f.n[id];
	const u32 r = kOps[n.op].na && okind(n.a[0]) == K_SLOT ? slot_of(n.a[0]) - S_PS0 : 0u;
	switch (n.op)
	{
	case OP_a32_ltlk:
		fprintf(o, " l=k%u", r);
		break;
	case OP_a32_ltmk:
		fprintf(o, " l=m%u.%u.%u", r, f.aux[id] & 15, (f.aux[id] >> 4) != 0);
		break;
	case OP_a32_call:
	case OP_a32_tail:
		fprintf(o, " l=c%08X.%u", f.aux[id], f.eff[opay(n.a[h_effk(n.op)]) & 0xFFFF].var);
		break;
	case OP_a32_fret:
		fprintf(o, " l=r");
		break;
	case OP_a32_calli:
	case OP_a32_ltall:
		fprintf(o, " l=z");
		break;
	case OP_h_interp:
		fprintf(o, an_sees(n.op, f.aux[id]) ? " l=z" : "");
		break;
	case OP_a32_evcall:
	case OP_a32_evcallv:
		fprintf(o, an_sees((u32)(f.pool[f.aux[id]] >> 32), 0) ? " l=z" : "");
		break;
	}
}
void aot_rows_out(FILE* o, const nfn& f, aot_ksum* t)
{
	static aot_ksum none;
	if (!t)
		t = &none;
	memset(t, 0, sizeof(*t));
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		const irb& x = f.b[b];
		aot_ksum k;
		memset(&k, 0, sizeof(k));
		u32 last = 0;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const aot_row& r = rows[id];
			last = f.gidx[id] < f.ng ? f.g[f.gidx[id]].gpc : last;
			k.cold += r.cold;
			k.pipe += r.pipe;
			k.incc += r.incc;
		}
		const auto suc = [&](u32 s) {
			return x.succ[s] == NIR_NOBLK ? -1 : (s32)x.succ[s];
		};
		fprintf(o, "b %u %08X %08X %d %d %X %u %u %u", b, x.gpc, last, suc(0), suc(1), x.fl, k.cold, k.pipe, k.incc);
		//by the guest block in it they belong to (h= , each has its time ; what comes before the first is its too)
		u32 n[AK_COUNT], c[AK_COUNT];
		memset(n, 0, sizeof(n));
		memset(c, 0, sizeof(c));
		const auto flush = [&]() {
			for (u32 j = 0; j < AK_COUNT; j++)
			{
				if (n[j] | c[j])
					fprintf(o, " %s=%u,%u", kKind[j], n[j], c[j]);
				k.n[j] += n[j];
				k.c[j] += c[j];
				n[j] = c[j] = 0;
			}
		};
		bool first = true;
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			const irn& x = f.n[id];
			const aot_row& r = rows[id];
			if (h_was(x.op) == OP_h_gblk || h_was(x.op) == OP_h_gchg)
			{
				if (!first)
					flush();
				first = false;
				fprintf(o, " h=%08X+%u", f.aux[id], jit_blen(f, f.gidx[id]));
				//(of an inlined function : @ the call , whose , outwards)
				for (const aot_in* y = &aot_in_of(f.gidx[id]); y->fn != AOT_NONE && y->up != AOT_NONE; y = &aot_cur.in[y->up])
					fprintf(o, "@%08X:%08X.%u", y->at, aot_cur.p->fn[y->fn].pc, aot_cur.p->fn[y->fn].var);
			}
			n[r.kind] += r.n;
			c[r.kind] += r.c;
			n[AK_DISP] += r.sn;
			c[AK_DISP] += r.sc;
			late_out(o, f, id);
			if (x.op == OP_h_exit || x.op == OP_h_exit_npc || x.op == OP_h_exit_ind)
				fprintf(o, " x=%u:%08X", (u32)imm_val(x.a[x.op == OP_h_exit_ind]), x.op == OP_h_exit ? f.aux[id] : 0);
		}
		flush();
		fprintf(o, "\n");
		for (u32 j = 0; j < AK_COUNT; j++)
		{
			t->n[j] += k.n[j];
			t->c[j] += k.c[j];
		}
		t->cold += k.cold;
		t->pipe += k.pipe;
		t->incc += k.incc;
	}
}
//what a function's frame would take , a guess until it is made : push and pop of what it saves w/ lr (d registers apart) , the
//place on the stack , the time looked at on entry
void aot_frame(const aot_a32& s, aot_frm* o)
{
	memset(o, 0, sizeof(*o));
	if (s.nat)
		return;//(rows)
	const u32 g = bits((u32)s.save & 0xFFFF) + 1, d = bits((u32)(s.save >> 16));
	const bool sp = s.nspill || s.names;
	o->in = 1 + (d != 0) + sp + 2;
	o->ci = CY((g + 1) / 2, 0) + 2 * d + 2 * sp + CY(2, 2);
	o->out = 1 + (d != 0) + sp;
	o->co = CY((g + 1) / 2, (g + 1) / 2 + 2) + 2 * d + 2 * sp;
}
