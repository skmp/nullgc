//a function's A32 ir : select and registers , what it costs , its header
//lines . nothing here runs , the emitter only says how many bytes it would be . whatever says no here stops the compilation
#include "aot_opt.h"
#include "aot_a32_valid.h"
#include "aot_alloc.h"
#include "aot_nat.h"
#include "aot_conv.h"
#include "aot_hsave.h"
#include "aot_late.h"
#include <stdarg.h>
#include "gc/gc_config.h"
#include "gc/jit/passes.h"
#include "gc/jit/a32.h"
#include "gc/jit/pins.h"
#include "gc/jit/ra.h"
#include "gc/jit/rt.h"

bool a32_emit_t(nfn& f, rt_bld& b, u32 tmode);

//w/ nopass alloc : kJitA32RgnProf's passes from P_ossa on w/o the pins , the slots are in memory over blocks
static const jit_pass* const pipe_s[] = { &P_ossa, &P_pipe_off, &P_a32_legal, &P_a32_sel, &P_a32_mem, &P_ra };
static const jit_pass* const pipe_p[] = { &P_a32_peep };
static const jit_pass* const pipe_a[] = { &P_alloc };
#define PIPE(p) p, (u8)(sizeof(p) / sizeof(p[0]))
static const jit_pass* const pipe_l[] = { &P_late_old };
static const jit_pass* const pipe_f[] = { &P_frame, &P_charge };
const jit_profile kAotHProf = { "aot_a32", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, PIPE(pipe_s), true, true };
static const jit_profile kAlloc = { "aot_alloc", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, PIPE(pipe_a), true, true };
static const jit_profile kPeep = { "aot_peep", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, PIPE(pipe_p), true, true };
static const jit_profile kLateOld = { "aot_late", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, PIPE(pipe_l), true, true };
static const jit_profile kFrame = { "aot_frame", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, PIPE(pipe_f), true, true };
static const jit_profile kFrame1 = { "aot_frame", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, pipe_f, 1, true, true };

//---- cost ----
static void c_add(aot_cnt& c, u32 w)
{
	c.n++;
	c.w += w;
}
static void c_emit(nfn& f, aot_a32& s)
{
	static rt_bld B;
	static u8 code[2 << 20];
	if (f.fr.on)
	{
		//as it is linked , but for the stubs all functions share
		static an_mod m;
		an_init(m, code, sizeof(code), 0x10000000);
		aot_rows_clear(f);
		a32_row = aot_row_add;
		s.emitted = an_add(m, f, 0);
		a32_row = 0;
		aot_rows_end(f);
		if (!s.emitted)
			nir_fail(f, "more code than there is room for");
		if (s.emitted)
		{
			s.bytes = m.c.len;
			s.hot = m.fn[0].hot;
			s.data = an_data(m);
			s.sites = m.site.n;
			char e[256];
			if (const aot_prog* p = aot_cur.p; p && !p->fn[aot_cur.fn].var && !an_sides(m, *p, AIR_AFTER, aot_cur.fn, e, sizeof(e)))
			{
				nir_fail(f, "%s", e);
				s.emitted = false;
			}
			s.ways = m.st;
		}
		an_free(m);
		return;
	}
	memset(&B, 0, sizeof(B));
	cb_init(B.cb, code, sizeof(code), 0x10000000);
	B.f = &f;
	aot_rows_clear(f);
	a32_row = aot_row_add;
	s.emitted = a32_emit_t(f, B, 1) && !B.cb.oflow;
	a32_row = 0;
	aot_rows_end(f);
	s.bytes = B.cb.len;
	s.sites = a32_emit_sites();
	if (!s.emitted)
		nir_fail(f, "more code than there is room for");
}
void aot_a32_stats(nfn& f, aot_a32* o, bool emit)
{
	static u32 w[NIR_MAXB];
	aot_a32& s = *o;
	memset(&s, 0, sizeof(s));
	if (!(f.props & P_CFG))
		cfg_build(f);
	pins_weights(f, w);
	const hdesc& d = kA32;
	static u8 nm[S_SYN_END - S_SYN0];
	memset(nm, 0, sizeof(nm));
	u64 used[HB_MAX] = { 0, 0, 0, 0 }, rets = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		const u32 b0 = blk_beg(f, b), b1 = blk_lim(f, b);
		for (u32 i = b0; i < b1; i++)
		{
			const u32 id = f.seq[i];
			const irn& n = f.n[id];
			for (u32 r = 0; r < 2; r++)
				if (f.hreg[id][r] != HR_NONE)
					used[hr_bank(d, f.hreg[id][r])] |= hr_units(d, f.hreg[id][r]);
			bool code = true;
			switch (h_was(n.op))
			{
			case OP_h_ldctx:
			case OP_h_stctx:
			case OP_a32_fpst: {
				const u32 x = slot_of(n.a[0]);
				const bool ld = n.op == OP_h_ldctx;
				if (x >= S_SYN0)
					nm[x - S_SYN0] = 1;
				c_add(x >= S_SYN0 ? (ld ? s.name_ld : s.name_st) : (ld ? s.ctx_ld : s.ctx_st), w[b]);
				s.cost += ld ? w[b] : 0;
				break;
			}
			case OP_h_fill:
				c_add(s.fill, w[b]);
				s.cost += w[b];
				break;
			case OP_h_spill:
				c_add(s.spill, w[b]);
				break;
			case OP_h_const:
				if (n.fl & NF_RA)
					c_add(s.remat, w[b]);
				code = f.hreg[id][0] != HR_NONE;
				break;
			case OP_h_copy:
				code = okind(n.a[0]) != K_VAL || f.hreg[id][0] != f.hreg[val_id(n.a[0])][val_res(n.a[0])];
				if (code)
					c_add(s.move, w[b]);
				break;
			case OP_h_phi:
			case OP_a32_fclean:
				code = false;
				break;
			case OP_h_br:
				code = false;
				break;
			case OP_h_ret:
				rets += w[b];
				break;
			case OP_h_call:
			case OP_h_call_ind:
				c_add(s.call, w[b]);
				if (f.smap[id] != NIR_NOSMAP)
					for (u32 j = 0; j < f.pool[f.smap[id]]; j++)
					{
						s.keep++;
						s.keep_wb += sm_kind(f.pool[f.smap[id] + 1 + j]) != SMK_HOME;
					}
				break;
			}
			if (code)
			{
				c_add(s.all, w[b]);
				s.cost += w[b];
			}
		}
	}
	//its callee saved registers : stored on entry , loaded at the rets (two at a time)
	s.save = used[0] & d.bank[0].callee;
	for (u32 k = 8; k < 16; k++)
		s.save |= (used[1] >> (2 * k)) & 3 ? 1ull << (16 + k) : 0;
	for (u64 m = s.save; m; m &= m - 1)
		s.cost += (64 + rets) / 2;
	for (u32 k = 0; k < sizeof(nm); k++)
		s.names += nm[k];
	s.nspill = f.nspill;
	s.nat = f.fr.on;
	if (emit)
		c_emit(f, s);
}

//---- registers ----
//registers calls leave alone : all of them , or none (a function entered often that calls little)
static const u32 kKept[][2] = { { 6, 8 }, { 2, 8 }, { 0, 0 } };
static bool alloc_try(nfn& f, const nir_snap& h, u32 i, char* err, u32 errcap)
{
	memcpy(alloc_kept, kKept[i], sizeof(alloc_kept));
	aot_alloc_try();
	for (u32 k = 0; k < 6; k++)
	{
		if (pm_run(f, kAlloc, err, errcap))
			return true;
		if (!alloc_again)
			break;
		nir_restore(f, h);
	}
	return false;
}
//slots as values , to H
static bool vals(nfn& f, u64 nopass, char* err, u32 errcap)
{
	static const struct
	{
		const jit_pass* p;
		u64 no;//out w/ all of these
	} all[] = { { &P_conv, 0 }, { &P_promote, 0 }, { &P_dce, 0 }, { &P_fp, ANP_FCTIW | ANP_ROOT }, { &P_dce, ANP_ROOT }, { &P_ftemp, ANP_FTEMP }, { &P_dce, ANP_FTEMP }, { &P_root, ANP_ROOT }, { &P_dce, ANP_ROOT }, { &P_bits, ANP_BITS }, { &P_cmpk, ANP_CMPK }, { &P_sink, ANP_SINK }, { &P_dce, ANP_SINK | ANP_BITS }, { &P_fuse, ANP_FUSE }, { &P_dce, ANP_FUSE }, { &P_late, ANP_FCONV }, { &P_dce, ANP_FCONV }, { &P_a32_legal, 0 }, { &P_a32_sel, 0 }, { &P_a32_mem, 0 }, { &P_copies, ANP_COPIES }, { &P_known, ANP_KNOWN }, { &P_fold, ANP_FOLD }, { &P_hback, 0 }, { &P_early, ANP_EARLY }, { &P_unit, ANP_UNIT }, { &P_mapk, 0 } };
	const jit_pass* ps[sizeof(all) / sizeof(all[0])];
	u32 n = 0;
	nopass |= aot_late_on(nopass) ? 0u : (u64)ANP_FCONV;
	for (u32 i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		if (!all[i].no || (~nopass & all[i].no))
			ps[n++] = all[i].p;
	const jit_profile m = { "aot_vals", AOT_MAXI, NIR_MAXB, true, true, false, false, 2, ps, (u8)n, true, true };
	return pm_run(f, m, err, errcap);
}
//one allocator (aot_alloc.h)
static bool one_alloc(nfn& f, u64 nopass, char* err, u32 errcap)
{
	static nir_snap h;
	alloc_st.fns++;
	if (!vals(f, nopass, err, errcap))
		return false;
	nir_save(h, f);
	aot_alloc_fresh();
	u32 best = 0, last = 0;
	u64 bc = ~0ull;
	for (u32 i = 0; i < sizeof(kKept) / sizeof(kKept[0]); i++)
	{
		if (i)
			nir_restore(f, h);
		if (!alloc_try(f, h, i, err, errcap))
			return false;
		aot_a32 s;
		aot_a32_stats(f, &s, false);
		last = i;
		//(a load is two cycles)
		const u64 c = s.cost + s.fill.w + s.ctx_ld.w;
		if (c < bc)
		{
			best = i;
			bc = c;
		}
		if (!s.save)
			break;
	}
	if (best != last)
	{
		nir_restore(f, h);
		if (!alloc_try(f, h, best, err, errcap))
			return false;
	}
	nfn was;
	nir_view(was, h);
	char e[256];
	if (aot_alloc_validate(f, was, e, sizeof(e)))
		return true;
	snprintf(err, errcap, "after alloc: its values: %s", e);
	return false;
}
bool aot_ir_final(nfn& f, char* err, u32 errcap, u64 nopass)
{
	const bool old = (nopass & ANP_ALLOC) != 0, il = gc_cfg.gx_inline;
	const u8 hp = a32_mem_hp;
	gc_cfg.gx_inline |= (nopass & ANP_GPRUNS) != 0;
	a32_mem_hp = nopass & ANP_HPTR ? 0 : hp;
	a32_mem_near = !old && !(nopass & ANP_NEAR);
	a32_time_ctx = !(nopass & ANP_FRAME);
	cb_carry = !(nopass & ANP_CARRY);
	alloc_high = !(nopass & ANP_HIGH);
	f.hd = &kA32;
	bool ok = old ? pm_run(f, kAotHProf, err, errcap) : one_alloc(f, nopass, err, errcap);
	gc_cfg.gx_inline = il;
	a32_mem_hp = hp;
	a32_mem_near = false;
	ok = ok && (!old || !aot_late_on(nopass) || pm_run(f, kLateOld, err, errcap));
	if (!ok)
		return false;
	//the rows as the allocator has left them : what is made of them from here on is checked against these
	static nir_snap r;
	if (jit_debug.validate)
		nir_save(r, f);
	if (!(nopass & ANP_PEEP) && !pm_run(f, kPeep, err, errcap))
		return false;
	if (!(nopass & ANP_FRAME) && !pm_run(f, nopass & ANP_CHARGE ? kFrame1 : kFrame, err, errcap))
		return false;
	if (!jit_debug.validate)
		return true;
	nfn was;
	nir_view(was, r);
	return av_rows(was, f, err, errcap) && aot_ftemp_valid(f, err, errcap) && (!aot_cur.lines || aot_lines_valid(f, *aot_cur.p, err, errcap));
}

//---- the header ----
struct hbuf
{
	char* p;
	u32 cap, len;
};
static void hp(hbuf& b, const char* fmt, ...) NGC_PRINTF(2, 3);
static void hp(hbuf& b, const char* fmt, ...)
{
	va_list a;
	va_start(a, fmt);
	const u32 room = b.len < b.cap ? b.cap - b.len : 0;
	const int n = vsnprintf(room ? b.p + b.len : 0, room, fmt, a);
	va_end(a);
	b.len += n > 0 ? (u32)n : 0;
}
static void hp_cnt(hbuf& b, const char* n, const aot_cnt& c)
{
	hp(b, "  %s %u(%u)", n, c.n, (u32)((c.w + 32) / 64));
}
void aot_a32_head(const nfn& f, const aot_a32& s, char* buf, u32 cap)
{
	hbuf b = { buf, cap, 0 };
	if (cap)
		buf[0] = 0;
	char in[256], out[256];
	cv_str(f.fr.cv.in, f.fr.cv.ni, in, sizeof(in));
	cv_str(f.fr.cv.out, f.fr.cv.no, out, sizeof(out));
	hp(b, "  conv     in:%s  out:%s  saves:", f.fr.cv.ni ? in : " ctx", f.fr.cv.no ? out : " ctx");
	for (u32 k = 0; k < 32; k++)
		if ((s.save >> k) & 1)
			hp(b, k < 16 ? " r%u" : " d%u", k < 16 ? k : k - 16);
	//static , and in brackets a call's estimated runs of them
	hp(b, "\n  regs    ");
	hp_cnt(b, "ctx ld", s.ctx_ld);
	hp_cnt(b, "st", s.ctx_st);
	hp_cnt(b, "names ld", s.name_ld);
	hp_cnt(b, "st", s.name_st);
	hp_cnt(b, "fills", s.fill);
	hp_cnt(b, "spills", s.spill);
	hp_cnt(b, "remats", s.remat);
	hp_cnt(b, "moves", s.move);
	hp(b, "\n  calls   ");
	hp_cnt(b, "sites", s.call);
	hp(b, "  kept %u , to write back %u\n  code    ", s.keep, s.keep_wb);
	hp_cnt(b, "insns", s.all);
	hp(b, s.nat ? "  bytes %u , sites %u" : "  bytes %u , sites %u of them a word", s.bytes, s.sites);
	hp(b, "  frame: spill slots %u names %u\n", s.nspill, s.names);
	if (s.nat && s.emitted)
		hp(b, "  native   cold %u bytes , records %u\n", s.bytes - s.hot, s.data);
	if (const aot_ways& w = s.ways; w.places)
	{
		hp(b, "  entries  %u = joined %u + side %u + start %u ; recipes %u values ; side blocks %u , bytes %u ; shared %u", w.places, w.joined, w.places - w.joined - w.std, w.std, w.vals, w.parts, w.side, w.shared);
		hp(b, " ; tests %u , left out %u ; bytes %u ; loop heads %u , by side blocks %u\n", w.tests, w.left, w.way, w.heads, w.slow);
	}
}
