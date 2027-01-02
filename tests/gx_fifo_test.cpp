//gx cp fifo consumer : partial commands , ring wrap + bounce buffer , draws bigger than the ring ,
//breakpoint (incl a command across it) , read enable / reconfig , bp mask , display lists , unknown opcodes ,
//pe token/finish (+ the finish latency) , back pressure w/ a producer thread , the same results inline and threaded
#include "unit.h"
#include "gx_util.h"
#include "gc/gc.h"
#include "gc/mem/gpipe.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/mem/mem.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/gx_fifo.h"
#include "gc/gx/gx_act.h"
#include "gc/gx/vtx/vtx.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/backend.h"
#include "gc/cp/cp.h"
#include "gc/pi/pi.h"
#include "gc/pe/pe.h"
#include "gc/sched.h"
#include "platform/plat.h"

static int fails;
#define CHECK GXT_CHECK
#define CHECK_EQ GXT_EQ

#define BASE 0x00400000

//a command is only executed whole , the cp fetches what is there (rptr on wptr , dist 0) and waits inside it
static void t_partial(bool inl)
{
	gxt_mode(inl);
	u32 w[16];
	for (u32 i = 0; i < 16; i++)
		w[i] = 0x11110000 + i;
	//69 bytes : 2 bursts are not enough
	gxt_xf(0x20, 16, w);
	gx_sync();
	CHECK_EQ(gxt_cp_dist(), 0);
	CHECK_EQ(gxt_cp_rptr(), BASE + 64);
	CHECK_EQ(gx_stats.xf_words, 0);
	CHECK_EQ(gxt_cp_sr() & (CP_SR_RD_IDLE | CP_SR_CMD_IDLE), CP_SR_RD_IDLE);
	gxt_flush();
	CHECK_EQ(gx_stats.xf_words, 16);
	CHECK_EQ(gx_xf.mem[0x20], 0x11110000);
	CHECK_EQ(gx_xf.mem[0x2F], 0x1111000F);
	CHECK_EQ(gxt_cp_dist(), 0);
	CHECK_EQ(gxt_cp_rptr(), BASE + 96);
	CHECK_EQ(gxt_cp_wptr(), BASE + 96);
	CHECK((gxt_cp_sr() & (CP_SR_RD_IDLE | CP_SR_CMD_IDLE)) == (CP_SR_RD_IDLE | CP_SR_CMD_IDLE));
	//xf regs , an address w/ nothing there
	u32 r[3] = { 7, 8, 9 };
	gxt_xf(0x103F, 1, r);
	gxt_xf(0x0FFF, 2, r);
	gxt_flush();
	CHECK_EQ(gx_xf.reg[0x3F], 7);
	CHECK_EQ(gx_xf.reg[0], 8);
}

//256 byte ring : xf loads across the end through the bounce buffer , vertex runs across it
static void t_wrap(bool inl)
{
	gxt_mode(inl, BASE, 256);
	u32 w[16];
	for (u32 k = 0; k < 40; k++)
	{
		for (u32 i = 0; i < 16; i++)
			w[i] = k * 100 + i;
		gxt_xf((k & 7) * 16, 16, w);
		gxt_bp(BP_TOKEN, k);
	}
	gxt_flush();
	CHECK_EQ(gx_stats.xf_words, 40 * 16);
	CHECK_EQ(gx_stats.bp_writes, 40);
	for (u32 k = 32; k < 40; k++)
		for (u32 i = 0; i < 16; i++)
			CHECK_EQ(gx_xf.mem[(k & 7) * 16 + i], k * 100 + i);
	CHECK_EQ(ReadMem16(0xCC00100E), 39);
	u32 r = gxt_cp_rptr();
	CHECK(r >= BASE && r < BASE + 256 && r == gxt_cp_wptr());
	//vertices : pos f32 xyz direct (12 bytes , 256 isn't a multiple) , a draw 50x the ring
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VAT_A + 5, 1 | GX_F_F32 << 1);
	//a byte between : the vat write lands before the draw (t_vat_lag)
	gxt_u8(GXC_NOP);
	CHECK_EQ(gx_stats.draws, 0);
	gxt_draw(GX_PRIM_STRIP, 5, 1000);
	for (u32 i = 0; i < 1000; i++)
	{
		gxt_f32((f32)i);
		gxt_f32(1.0f);
		gxt_f32(-2.5f);
	}
	gxt_bp(BP_TOKEN, 0x777);
	gxt_flush();
	CHECK_EQ(gx_stats.draws, 1);
	CHECK_EQ(gx_stats.vertices, 1000);
	CHECK_EQ(ReadMem16(0xCC00100E), 0x777);
	CHECK_EQ(gxt_cp_dist(), 0);
}

//register writes in a row (gx_cp.cpp cp_regs) against a plain model of the regs : masked ones , the same value again , xf runs
//of any length and place , cp regs and ops between them , over the end of a small ring
static void t_reg_rows(bool inl)
{
	gxt_mode(inl, BASE, 4096);
	static u32 bp[256], mem[XF_MEM_SIZE], reg[XF_REG_SIZE], tev[2][8];
	gx_sync();
	memcpy(bp, gx_bp.bp, sizeof(bp));
	memcpy(mem, gx_xf.mem, sizeof(mem));
	memcpy(reg, gx_xf.reg, sizeof(reg));
	memcpy(tev, gx_bp.tevreg, sizeof(tev));
	u32 r = 0x2545F491, mask = 0xFFFFFF, nb = 0, nx = 0;
	const u64 b0 = gx_stats.bp_writes, x0 = gx_stats.xf_words;
	auto rnd = [&]() { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r >> 4; };
	auto wr = [&](u32 a, u32 v) {
		gxt_bp(a, v);
		nb++;
		if (a == BP_MASK)
			bp[a] = mask = v;
		else
		{
			bp[a] = (bp[a] & ~mask) | (v & mask);
			mask = 0xFFFFFF;
			if (a >= BP_TEV_REG_LO && a < BP_TEV_REG_LO + 8)
				tev[bp[a] >> 23][a & 7] = bp[a];
		}
	};
	for (u32 k = 0; k < 20000; k++)
	{
		const u32 what = rnd() % 16;
		if (what < 7)
		{
			//(few values : often the same one again)
			static const u8 a[12] = { 0x00, 0x28, 0x40, 0x41, 0x80, 0x8C, 0x90, 0x94, 0xC0, 0xE0, 0xE1, 0xF3 };
			wr(a[rnd() % 12], (rnd() & 3) * 0x410821 | (rnd() & 1) << 23);
		}
		else if (what == 7)
			wr(BP_MASK, rnd() & 0xFFFFFF);
		else if (what == 8)
			wr(BP_TOKEN, k & 0xFFFF);
		else if (what == 9)
			gxt_cp(CPR_MATIDX_A, rnd() & 0x3F);
		else if (what == 10)
			gxt_u8(GXC_NOP);
		else
		{
			const bool rg = what < 13;
			const u32 n = rnd() % 16 + 1, a = rg ? 0x20 + rnd() % 0x30 : rnd() % (rnd() & 1 ? 0x120 : XF_MEM_SIZE - 16);
			u32 w[16];
			for (u32 i = 0; i < n; i++)
			{
				w[i] = rnd() & 0x01000001;
				const u32 at = xf_load_addr(rg ? XF_REG_BASE + a : a, n, i);
				if (at != ~0u)
					(rg ? reg : mem)[at & (XF_MEM_SIZE - 1)] = w[i];
			}
			gxt_xf((rg ? XF_REG_BASE : 0) + a, n, w);
			nx += n;
		}
		if (!(k % 500))
		{
			gxt_flush();
			CHECK(!memcmp(bp, gx_bp.bp, sizeof(bp)));
			CHECK(!memcmp(tev, gx_bp.tevreg, sizeof(tev)));
			CHECK(!memcmp(mem, gx_xf.mem, sizeof(mem)));
			CHECK(!memcmp(reg, gx_xf.reg, sizeof(reg)));
		}
	}
	gxt_flush();
	CHECK(!memcmp(bp, gx_bp.bp, sizeof(bp)));
	CHECK(!memcmp(tev, gx_bp.tevreg, sizeof(tev)));
	CHECK(!memcmp(mem, gx_xf.mem, sizeof(mem)));
	CHECK(!memcmp(reg, gx_xf.reg, sizeof(reg)));
	CHECK_EQ(gx_stats.bp_writes - b0, nb);
	CHECK_EQ(gx_stats.xf_words - x0, nx);
}

//the number of the bp state at a draw : the last draw's again when the regs are back to what they were , a new one when a draw
//can tell
static void t_draw_state(bool inl)
{
	gxt_mode(inl);
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VAT_A, 1 | GX_F_F32 << 1);
	gxt_u8(GXC_NOP);
	auto draw = [&]() {
		gxt_draw(GX_PRIM_TRIS, 0, 3);
		for (u32 i = 0; i < 9; i++)
			gxt_f32(0);
		gxt_flush();
		return gx_bp.seq;
	};
	const u32 i1 = BP_TX(BP_TX_IMAGE1, 5), i2 = BP_TX(BP_TX_IMAGE2, 5);
	gxt_bp(BP_ZMODE, 0x17);
	gxt_bp(i1, 0x0D8100);
	gxt_bp(i2, 0x0DC200);
	gxt_bp(BP_TEV_REG_LO, 0x000123);
	gxt_bp(BP_TEV_REG_LO, 0x800456);
	u32 q = draw();
	CHECK_EQ(draw(), q);
	//there and back
	gxt_bp(BP_ZMODE, 0x07);
	gxt_bp(BP_ZMODE, 0x17);
	CHECK_EQ(draw(), q);
	gxt_bp(BP_ZMODE, 0x07);
	u32 n = draw();
	CHECK(n != q);
	//back after a draw w/ the other value is a change too , never an old number
	gxt_bp(BP_ZMODE, 0x17);
	u32 m = draw();
	CHECK(m != n && m != q);
	q = m;
	//the color and the konst reg behind one address
	gxt_bp(BP_TEV_REG_LO, 0x000123);
	gxt_bp(BP_TEV_REG_LO, 0x800456);
	CHECK_EQ(draw(), q);
	gxt_bp(BP_TEV_REG_LO, 0x000124);
	gxt_bp(BP_TEV_REG_LO, 0x800456);
	m = draw();
	CHECK(m != q);
	q = m;
	//the tmem regions : only a preloaded map's count , the sizes above them always
	gxt_bp(i1, 0x0D8300);
	gxt_bp(i2, 0x0DC400);
	CHECK_EQ(draw(), q);
	CHECK_EQ(gx_bp.bp[i1], 0x0D8300);
	gxt_bp(i2, 0x0D4400);
	m = draw();
	CHECK(m != q);
	q = m;
	gxt_bp(i1, 0x2D8300);
	m = draw();
	CHECK(m != q);
	q = m;
	gxt_bp(i2, 0x0D4500);
	m = draw();
	CHECK(m != q);
	q = m;
	gxt_bp(i1, 0x2D8301);
	CHECK(draw() != q);
}

//a draw waiting for vertices keeps the cmd idle bit clear
static void t_draw_pending()
{
	gxt_mode(true);
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VAT_A, 1 | GX_F_F32 << 1);
	gxt_flush();
	CHECK_EQ(gx_vtx_size(0), 12);
	//header + 29 bytes : one burst , 2 vertices of 3 in it
	gxt_draw(GX_PRIM_TRIS, 0, 3);
	for (u32 i = 0; i < 7; i++)
		gxt_f32(1.0f);
	gxt_u8(0x3F);
	gx_sync();
	CHECK_EQ(gc_ctx()->gp_fill, 0);
	CHECK_EQ(gxt_cp_dist(), 0);
	CHECK_EQ(gx_stats.vertices, 0);
	CHECK_EQ(gxt_cp_sr() & (CP_SR_RD_IDLE | CP_SR_CMD_IDLE), CP_SR_RD_IDLE);
	gxt_u8(0x80);
	gxt_u16(0);
	gxt_f32(1.0f);
	gxt_bp(BP_TOKEN, 3);
	gxt_flush();
	CHECK((gxt_cp_sr() & CP_SR_CMD_IDLE) != 0);
	CHECK_EQ(gx_stats.vertices, 3);
	CHECK_EQ(gx_stats.draws, 1);
	CHECK_EQ(ReadMem16(0xCC00100E), 3);
}

//vertex sizes : every attribute kind
static void t_vtx_size()
{
	gxt_mode(true);
	gx_sync();
	//direct pos s16 xy (4) , nrm f32 nbt (36) , clr0 rgba6666 (3) , clr1 rgb888x (4) , tex0-7 u8 s .. f32 st
	gx_cpr.vcd[0] = GX_VA_DIRECT << 9 | GX_VA_DIRECT << 11 | GX_VA_DIRECT << 13 | GX_VA_DIRECT << 15;
	gx_cpr.vcd[1] = 0x5555;
	gx_cpr.vat[1][0] = GX_F_S16 << 1 | 1 << 9 | GX_F_F32 << 10 | GX_C_RGBA6666 << 14 | GX_C_RGB888X << 18 | 1 << 21 | GX_F_F32 << 22;
	gx_cpr.vat[1][1] = GX_F_U8 << 1 | 1 << 9 | GX_F_S16 << 10 | GX_F_U16 << 19 | 1 << 27 | GX_F_S8 << 28;
	gx_cpr.vat[1][2] = 1 << 5 | GX_F_F32 << 6 | GX_F_U8 << 15 | 1 << 23 | GX_F_S16 << 24;
	CHECK_EQ(gx_vtx_size(1), 4 + 36 + 3 + 4 + 8 + 1 + 4 + 2 + 2 + 8 + 1 + 4);
	//matrix indices + indices , nbt index3 w/ index16
	gx_cpr.vcd[0] = 0x1FF | GX_VA_INDEX16 << 9 | GX_VA_INDEX16 << 11 | GX_VA_INDEX8 << 13 | GX_VA_INDEX16 << 15;
	gx_cpr.vcd[1] = 0xFFFF;
	gx_cpr.vat[2][0] = 1 << 9 | 1u << 31;
	CHECK_EQ(gx_vtx_size(2), 9 + 2 + 6 + 1 + 2 + 16);
	//nbt w/o index3 : one index
	gx_cpr.vat[2][0] = 1 << 9;
	CHECK_EQ(gx_vtx_size(2), 9 + 2 + 2 + 1 + 2 + 16);
	CHECK_EQ(vat_tex_shift(gx_cpr.vat[2], 7), 0);
	u32 v[3] = { 0x1F << 25, 0x1F << 22, 0x1Fu << 27 };
	CHECK_EQ(vat_tex_shift(v, 0), 31);
	CHECK_EQ(vat_tex_shift(v, 3), 31);
	CHECK_EQ(vat_tex_shift(v, 7), 31);
	CHECK_EQ(vat_tex_shift(v, 4), 0);
}

//breakpoint : at a command edge , inside a command (it runs , the gp stops after it) , the cp irq
static void t_breakpoint(bool inl)
{
	gxt_mode(inl);
	u32 bp = BASE + 64;
	WriteMem32(0xCC00003C, (bp & 0xFFFF) << 16 | bp >> 16);
	gxt_cp_cr(CP_CR_RD_EN | CP_CR_LINK | CP_CR_BP_EN | CP_CR_BP_INT);
	//12 bp writes (60 bytes) , then one across 64 , then 4 more
	for (u32 i = 1; i <= 12; i++)
		gxt_bp(BP_TOKEN, i);
	gxt_bp(BP_TOKEN, 13);
	for (u32 i = 14; i <= 17; i++)
		gxt_bp(BP_TOKEN, i);
	gxt_flush();
	CHECK_EQ(gx_stats.bp_writes, 13);
	CHECK_EQ(ReadMem16(0xCC00100E), 13);
	CHECK((gxt_cp_sr() & CP_SR_BP) != 0);
	CHECK((gxt_cp_sr() & CP_SR_RD_IDLE) != 0);
	CHECK((pi_irq_active() & PI_INT_CP) == 0);
	CHECK((ReadMem32(0xCC003000) & PI_INT_CP) != 0);
	//the line w/ the command over the breakpoint was fetched
	CHECK_EQ(gxt_cp_rptr(), BASE + 96);
	//off : runs the rest , line down
	gxt_cp_cr(CP_CR_RD_EN | CP_CR_LINK);
	gxt_flush();
	CHECK_EQ(gx_stats.bp_writes, 17);
	CHECK_EQ(ReadMem16(0xCC00100E), 17);
	CHECK((gxt_cp_sr() & CP_SR_BP) == 0);
	CHECK((ReadMem32(0xCC003000) & PI_INT_CP) == 0);
	//breakpoint w/o its interrupt enable : sr bit only
	bp = gxt_cp_rptr() + 32 - (gxt_cp_rptr() & 31) + 32;
	WriteMem32(0xCC00003C, (bp & 0xFFFF) << 16 | bp >> 16);
	gxt_cp_cr(CP_CR_RD_EN | CP_CR_LINK | CP_CR_BP_EN);
	for (u32 i = 0; i < 20; i++)
		gxt_bp(BP_TOKEN, 0x100 + i);
	gxt_flush();
	CHECK((gxt_cp_sr() & CP_SR_BP) != 0);
	CHECK((ReadMem32(0xCC003000) & PI_INT_CP) == 0);
	CHECK(gx_stats.bp_writes < 37);
	gxt_cp_cr(CP_CR_RD_EN | CP_CR_LINK);
	gxt_flush();
	CHECK_EQ(gx_stats.bp_writes, 37);
	//at the read pointer : nothing runs
	bp = gxt_cp_rptr();
	WriteMem32(0xCC00003C, (bp & 0xFFFF) << 16 | bp >> 16);
	gxt_cp_cr(CP_CR_RD_EN | CP_CR_LINK | CP_CR_BP_EN);
	gxt_bp(BP_TOKEN, 1);
	gxt_flush();
	CHECK((gxt_cp_sr() & CP_SR_BP) != 0);
	CHECK_EQ(gx_stats.bp_writes, 37);
	gxt_cp_cr(CP_CR_RD_EN | CP_CR_LINK);
	gxt_flush();
	CHECK_EQ(gx_stats.bp_writes, 38);
}

//read enable off : nothing runs , the bytes wait ; link off : bursts don't reach the cp
static void t_reconfig(bool inl)
{
	gxt_mode(inl);
	gxt_cp_cr(CP_CR_LINK);
	for (u32 i = 0; i < 10; i++)
		gxt_bp(BP_TOKEN, i + 1);
	gxt_flush();
	if (!inl)
		plat_sleep_ms(2);
	gx_sync();
	CHECK_EQ(gx_stats.bp_writes, 0);
	CHECK_EQ(gxt_cp_dist(), 64);
	//sr : rptr != wptr (not read idle) , not inside a command
	CHECK_EQ(gxt_cp_sr() & (CP_SR_RD_IDLE | CP_SR_CMD_IDLE), CP_SR_CMD_IDLE);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN);
	gx_sync();
	CHECK_EQ(gx_stats.bp_writes, 10);
	CHECK_EQ(gxt_cp_dist(), 0);
	//unlinked : the pi wptr moves , the cp's doesn't
	gxt_cp_cr(CP_CR_RD_EN);
	u32 w = gxt_cp_wptr();
	gxt_bp(BP_TOKEN, 99);
	gxt_flush();
	CHECK_EQ(gxt_cp_wptr(), w);
	CHECK_EQ(gxt_cp_dist(), 0);
	CHECK_EQ(ReadMem32(0xCC003014), w + 32);
	//the sdk way to run it : wptr/dist written w/ reads off , then reads on (a wptr write leaves dist)
	gxt_cp_cr(0);
	WriteMem32(0xCC000034, ((w + 32) & 0xFFFF) << 16 | (w + 32) >> 16);
	CHECK_EQ(gxt_cp_dist(), 0);
	WriteMem32(0xCC000030, 32 << 16);
	CHECK_EQ(gxt_cp_dist(), 32);
	gxt_cp_cr(CP_CR_RD_EN);
	gx_sync();
	CHECK_EQ(ReadMem16(0xCC00100E), 99);
	CHECK_EQ(gxt_cp_rptr(), w + 32);
	//a read pointer outside the ring w/ bytes queued : nothing runs , cpu syncs don't wait on it
	gxt_cp_cr(CP_CR_LINK);
	u32 r = BASE - 64;
	WriteMem32(0xCC000038, (r & 0xFFFF) << 16 | r >> 16);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN);
	gx_sync();
	CHECK_EQ(gxt_cp_rptr(), r);
	CHECK((gxt_cp_sr() & CP_SR_RD_IDLE) == 0);
}

//the pe lines at the pi
static u32 pe_lines()
{
	return ReadMem32(0xCC003000) & (PI_INT_PE_TOKEN | PI_INT_PE_FINISH);
}

//bp mask , pe ops , display lists , unknown opcodes , cp regs
static void t_commands(bool inl)
{
	gxt_mode(inl);
	gc_cfg.pe_finish_delay = 0;
	gxt_bp(BP_GENMODE, 0x123456);
	gxt_bp(BP_MASK, 0x00FF00);
	gxt_bp(BP_GENMODE, 0xABCDEF);
	gxt_bp(BP_ZMODE, 0x000017);
	gxt_flush();
	CHECK_EQ(gx_bp.bp[BP_GENMODE], 0x12CD56);
	CHECK_EQ(gx_bp.bp[BP_ZMODE], 0x17);
	//finish , token int , token : pending shows on the pi lines , the status bits read 0
	const u16 EN = PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN;
	WriteMem16(0xCC00100A, EN | PE_ISR_TOKEN | PE_ISR_FINISH);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	CHECK_EQ(pe_lines(), PI_INT_PE_FINISH);
	//0x48 : the interrupt , the token stays what 0x47 wrote (measured)
	gxt_bp(BP_TOKEN, 0x5A5A);
	gxt_bp(BP_TOKEN_INT, 0xBEEF);
	gxt_flush();
	CHECK_EQ(pe_lines(), PI_INT_PE_FINISH | PI_INT_PE_TOKEN);
	CHECK_EQ(ReadMem16(0xCC00100A), EN);
	CHECK_EQ(ReadMem16(0xCC00100E), 0x5A5A);
	WriteMem16(0xCC00100A, EN | PE_ISR_TOKEN | PE_ISR_FINISH);
	gxt_bp(BP_TOKEN, 0x1234);
	gxt_flush();
	CHECK_EQ(pe_lines(), 0);
	CHECK_EQ(ReadMem16(0xCC00100E), 0x1234);
	//the bp mask is for the next write only , 0x48 uses it up , a second mask wins (a wii's tokens)
	gxt_bp(BP_MASK, 0x00FF);
	gxt_bp(BP_TOKEN, 0xABCD);
	gxt_bp(BP_TOKEN, 0x5678);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x5678);
	gxt_bp(BP_TOKEN, 0x1234);
	gxt_bp(BP_MASK, 0xFF00);
	gxt_bp(BP_MASK, 0x00FF);
	gxt_bp(BP_TOKEN, 0xABCD);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x12CD);
	gxt_bp(BP_MASK, 0x00FF);
	gxt_bp(BP_TOKEN_INT, 0xABCD);
	gxt_bp(BP_TOKEN, 0xE370);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0xE370);
	WriteMem16(0xCC00100A, EN | PE_ISR_TOKEN | PE_ISR_FINISH);
	WriteMem16(0xCC00100A, 0);
	gc_cfg.pe_finish_delay = PE_FINISH_DELAY;
	//cp regs
	gxt_cp(CPR_VAT_C + 3, 0xC3);
	gxt_cp(CPR_ARRAY_BASE + 7, 0x123460);
	gxt_cp(CPR_ARRAY_STRIDE + 15, 12);
	gxt_cp(CPR_MATIDX_B, 0x5A);
	gxt_flush();
	CHECK_EQ(gx_cpr.vat[3][2], 0xC3);
	CHECK_EQ(gx_cpr.array_base[7], 0x123460);
	CHECK_EQ(gx_cpr.array_stride[15], 12);
	CHECK_EQ(gx_cpr.matidx[1], 0x5A);
	//indexed xf : array 13 , element 3 , 5 words to 0x400
	for (u32 i = 0; i < 5; i++)
		g_w32(0x500000 + 3 * 40 + i * 4, 0xA0 + i);
	gxt_cp(CPR_ARRAY_BASE + 13, 0x500000);
	gxt_cp(CPR_ARRAY_STRIDE + 13, 40);
	gxt_u8(GXC_LOAD_INDX_B);
	gxt_u32(3 << 16 | 4 << 12 | 0x400);
	gxt_flush();
	CHECK_EQ(gx_xf.mem[0x400], 0xA0);
	CHECK_EQ(gx_xf.mem[0x404], 0xA4);
	//dl : bp writes + a draw , a nested call (dropped) , then the fifo again
	u32 dl = 0x480000, dl2 = 0x480100;
	u32 o = 0;
	auto db = [&](u32 pa, u8 v) { g_w8(pa + o++, v); };
	auto dw = [&](u32 pa, u32 v) { for (u32 i = 0; i < 4; i++) db(pa, (u8)(v >> (24 - i * 8))); };
	o = 0;
	db(dl2, GXC_LOAD_BP);
	dw(dl2, BP_TOKEN << 24 | 0x5555);
	while (o < 32)
		db(dl2, 0);
	o = 0;
	db(dl, GXC_LOAD_BP);
	dw(dl, BP_TOKEN << 24 | 0x4444);
	db(dl, GXC_CALL_DL);
	dw(dl, dl2);
	dw(dl, 32);
	db(dl, GXC_LOAD_CP);
	db(dl, CPR_VCD_LO);
	dw(dl, 0);
	db(dl, GXC_DRAW | GX_PRIM_POINTS << 3);
	db(dl, 0);
	db(dl, 7);
	while (o < 64)
		db(dl, 0);
	u32 d0 = gx_stats.draws, c0 = gx_stats.dl_calls;
	gxt_u8(GXC_CALL_DL);
	gxt_u32(dl);
	gxt_u32(64);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x4444);
	CHECK_EQ(gx_stats.draws, d0 + 1);
	CHECK_EQ(gx_stats.dl_calls, c0 + 1);
	//a dl cut inside a command : dropped from there , an empty one
	u32 dl3 = 0x480200;
	o = 0;
	while (o < 25)
		db(dl3, 0);
	db(dl3, GXC_LOAD_BP);
	dw(dl3, BP_TOKEN << 24 | 0x6666);
	db(dl3, GXC_LOAD_BP);
	dw(dl3, BP_TOKEN << 24 | 0x7777);
	gxt_u8(GXC_CALL_DL);
	gxt_u32(dl3);
	gxt_u32(32);
	gxt_u8(GXC_CALL_DL);
	gxt_u32(dl2);
	gxt_u32(0);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x6666);
	CHECK_EQ(gx_stats.dl_calls, c0 + 3);
	//unknown opcodes are skipped a byte at a time
	gxt_u8(0x01);
	gxt_u8(0xC0);
	gxt_u8(0x77);
	gxt_bp(BP_TOKEN, 0x99);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x99);
}

//threaded : a second thread produces like the cpu (the test thread is the cpu here) w/ the ring
//much smaller than the stream , back pressure must keep every command intact
static void t_stress()
{
	gxt_mode(false, BASE, 1024);
	const u32 n = 100000;
	for (u32 i = 0; i < n; i++)
	{
		if (i % 97 == 0)
		{
			u32 w[16];
			for (u32 j = 0; j < 16; j++)
				w[j] = i + j;
			gxt_xf(0x100 + (i % 7) * 16, 16, w);
		}
		gxt_bp(BP_TOKEN, i & 0xFFFF);
		gxt_bp(0xF0, i & 0xFFFFFF);
	}
	gxt_flush();
	CHECK_EQ(gx_stats.bp_writes, 2 * n);
	CHECK_EQ(gx_stats.xf_words, ((n + 96) / 97) * 16);
	CHECK_EQ(gx_bp.bp[0xF0], (n - 1) & 0xFFFFFF);
	CHECK_EQ(ReadMem16(0xCC00100E), (n - 1) & 0xFFFF);
	CHECK_EQ(gxt_cp_dist(), 0);
	u32 last = ((n - 1) / 97) * 97;
	CHECK_EQ(gx_xf.mem[0x100 + (last % 7) * 16], last);
}

//bursts w/ the consumer right behind them , strict and relaxed : dist never goes below 0 (the consumer took a line off
//before the burst was on it) , that wrap looked like an overflow
static void t_ovf_race()
{
	for (u32 m = 0; m < 2; m++)
	{
		gc_cfg.gx_relaxed = m != 0;
		gxt_mode(false, BASE, 0x10000);
		WriteMem32(0xCC000028, 0x10000 >> 16);//hi : the whole ring , no burst gets over it
		WriteMem16(0xCC000004, CP_SR_OVF | CP_SR_UNF);
		for (u32 k = 0; k < 40; k++)
		{
			for (u32 i = 0; i < 5000 * 8; i++)
				gxt_u32(0);
			CHECK_EQ(gxt_cp_sr() & CP_SR_OVF, 0);
		}
	}
	//hi 2 bursts , the consumer always about to be done : the pointers were at wptr before dist was down , the wait at hi
	//was skipped then
	for (u32 m = 0; m < 2; m++)
	{
		gc_cfg.gx_relaxed = m != 0;
		gxt_mode(false, BASE, 0x10000);
		WriteMem32(0xCC000028, 64 << 16);
		WriteMem16(0xCC000004, CP_SR_OVF | CP_SR_UNF);
		for (u32 k = 0; k < 40; k++)
		{
			for (u32 i = 0; i < 5000 * 8; i++)
				gxt_u32(0);
			CHECK_EQ(gxt_cp_sr() & CP_SR_OVF, 0);
		}
	}
	gc_cfg.gx_relaxed = false;
}

//relaxed sync : bursts published in batches (gpipe.h gp_arm / gp_settle) , random observers and pauses in between ,
//all ring sizes from the smallest that blocks up . every byte arrives once and in order (the xf words) , the pi / cp view is
//exact at every look , a consumer that slept is woken w/o a sync (nothing but the interrupt check's gx_poll_irq)
static void t_relaxed(u32 seed)
{
	static const u32 sizes[] = { 256, 512, 1024, 4096, 0x10000 };
	gc_cfg.gx_relaxed = true;
	u32 r = seed * 7919 + 1;
	for (u32 k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++)
	{
		u32 size = sizes[k], words = 0, cmds = 0, sum = 0;
		gxt_mode(false, BASE, size);
		//hi at half the ring on odd seeds (the wait at it) , else out of the way
		u32 hi = seed & 1 ? size / 2 : size;
		WriteMem32(0xCC000028, (hi & 0xFFFF) << 16 | hi >> 16);
		for (u32 i = 0; i < 6000; i++)
		{
			r = r * 1664525 + 1013904223;
			u32 w[16], n = 1 + ((r >> 8) & 15);
			for (u32 j = 0; j < n; j++)
				w[j] = sum + j;
			gxt_xf(0x100, n, w);
			sum += n;
			words += n;
			cmds++;
			switch ((r >> 16) & 255)
			{
			case 0:
				CHECK_EQ(gxt_cp_wptr(), BASE + (gxt_ofs() & ~31u) % size);
				break;
			case 1:
				CHECK_EQ(ReadMem32(0xCC003014) & PI_FIFO_ADDR, BASE + (gxt_ofs() & ~31u) % size);
				break;
			case 2:
				//caught up as far as whole commands go
				gx_poll();
				CHECK_EQ(gxt_cp_dist(), 0);
				CHECK_EQ(gxt_cp_rptr(), gxt_cp_wptr());
				break;
			case 3:
				gx_park();
				gx_unpark();
				break;
			case 4:
				gx_sync();
				CHECK(gx_stats.xf_words + 24 >= words && gx_stats.xf_words <= words);
				break;
			case 5:
			case 6:
			case 7:
				gx_poll_irq();
				break;
			case 8:
				if (!((r >> 24) & 7))
					plat_sleep_ms(1);//the consumer goes to sleep
				break;
			}
		}
		while (gp_part(gc_ctx()))
			gxt_u8(GXC_NOP);
		gx_poll_irq();
		//no sync : it gets there on its own
		u32 t = 0;
		while (__atomic_load_n(&gc_ctx()->gx.xrd, __ATOMIC_ACQUIRE) != BASE + gxt_ofs() % size && t < 5000)
		{
			plat_sleep_ms(1);
			t++;
		}
		CHECK(t < 5000);
		gx_sync();
		CHECK_EQ(gx_stats.xf_words, words);
		CHECK_EQ(gc_ctx()->gp_bursts, gxt_ofs() / 32);
		CHECK_EQ(gxt_cp_dist(), 0);
		CHECK_EQ(gxt_cp_sr() & CP_SR_OVF, 0);
		CHECK_EQ(gx_xf.mem[0x100], sum - (gx_stats.xf_words ? ((r >> 8) & 15) + 1 : 0));
		(void)cmds;
	}
	gc_cfg.gx_relaxed = false;
}

//the pi fifo w/o a cp link (a display list in ram) , batched : the bytes , the wrap at end , the pointer
static void t_relaxed_dl()
{
	gc_cfg.gx_relaxed = true;
	gxt_mode(false, BASE, 1024);
	gxt_cp_cr(1);
	for (u32 i = 0; i < 1024 + 512; i += 4)
		gxt_u32(i * 3 + 1);
	CHECK_EQ(ReadMem32(0xCC003014) & PI_FIFO_ADDR, BASE + 512);
	CHECK((ReadMem32(0xCC003014) & ~PI_FIFO_ADDR) != 0);
	for (u32 i = 0; i < 1024; i += 4)
		CHECK_EQ(g_r32(BASE + i), (i < 512 ? i + 1024 : i) * 3 + 1);
	CHECK_EQ(gc_ctx()->gp_bursts, 48);
	gc_cfg.gx_relaxed = false;
}

static void cp_w32(u32 off, u32 v)
{
	WriteMem32(0xCC000000 + off, (v & 0xFFFF) << 16 | v >> 16);
}
static u32 cp_r32(u32 off)
{
	return ReadMem16(0xCC000000 + off) | (u32)ReadMem16(0xCC000002 + off) << 16;
}
static u32 intsr_cp()
{
	return ReadMem32(0xCC003000) & PI_INT_CP;
}

//sr overflow/underflow against hi/lo (strict , unsigned , sticky , set again at once by a clear while it still holds) ,
//the cp irq a level of the bits & their cr enables , w/ reads off too (measured , wii , r3 cp regh / vf_reg)
static void t_watermarks()
{
	gxt_mode(true);
	cp_w32(0x28, 3 * 32);
	cp_w32(0x2C, 32);
	//dist 0 < lo : unf at once , w/o its enable no line
	gxt_cp_cr(CP_CR_LINK);
	CHECK_EQ(gxt_cp_sr(), CP_SR_UNF | CP_SR_RD_IDLE | CP_SR_CMD_IDLE);
	CHECK_EQ(intsr_cp(), 0);
	gxt_cp_cr(CP_CR_LINK | CP_CR_OVF_INT | CP_CR_UNF_INT);
	CHECK_EQ(intsr_cp(), PI_INT_CP);
	//the clear can't drop unf while dist < lo
	WriteMem16(0xCC000004, CP_SR_OVF | CP_SR_UNF);
	CHECK_EQ(gxt_cp_sr() & 3, CP_SR_UNF);
	//dist == hi isn't over it , hi + 32 is
	for (u32 i = 0; i < 3; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	CHECK_EQ(gxt_cp_dist(), 96);
	CHECK_EQ(gxt_cp_sr() & 3, CP_SR_UNF);
	WriteMem16(0xCC000004, CP_SR_UNF);
	CHECK_EQ(gxt_cp_sr() & 3, 0);
	CHECK_EQ(intsr_cp(), 0);
	gxt_bp(BP_TOKEN, 3);
	gxt_flush();
	CHECK_EQ(gxt_cp_sr() & 3, CP_SR_OVF);
	CHECK_EQ(intsr_cp(), PI_INT_CP);
	//a level : the enable off drops the line , the bit stays
	gxt_cp_cr(CP_CR_LINK | CP_CR_UNF_INT);
	CHECK_EQ(intsr_cp(), 0);
	CHECK_EQ(gxt_cp_sr() & 3, CP_SR_OVF);
	//reads on : drained , dist 0 < lo , ovf sticky
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN | CP_CR_UNF_INT);
	gxt_flush();
	CHECK_EQ(gxt_cp_dist(), 0);
	CHECK_EQ(gxt_cp_sr(), CP_SR_OVF | CP_SR_UNF | CP_SR_RD_IDLE | CP_SR_CMD_IDLE);
	CHECK_EQ(intsr_cp(), PI_INT_CP);
	//a dist written out of step w/ the pointers : the gp takes what it fetches off it , 29 bit wrap (vf_reg c0 : dist 0
	//w/ wptr 0xA0 ahead reads 0x1FFFFF60) , the wrapped dist is over hi
	gxt_cp_cr(CP_CR_LINK);
	WriteMem16(0xCC000004, CP_SR_OVF | CP_SR_UNF);
	for (u32 i = 0; i < 5; i++)
		gxt_bp(BP_TOKEN, 0x10 + i), gxt_flush();
	CHECK_EQ(gxt_cp_dist(), 0xA0);
	cp_w32(0x30, 0);
	CHECK_EQ(gxt_cp_dist(), 0);
	WriteMem16(0xCC000004, CP_SR_OVF | CP_SR_UNF);
	CHECK_EQ(gxt_cp_sr() & (CP_SR_RD_IDLE | 3), CP_SR_UNF);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN | CP_CR_OVF_INT);
	gx_sync();
	CHECK_EQ(gxt_cp_dist(), 0x1FFFFF60);
	CHECK_EQ(ReadMem16(0xCC00100E), 0x14);
	CHECK_EQ(gxt_cp_sr(), CP_SR_OVF | CP_SR_UNF | CP_SR_RD_IDLE | CP_SR_CMD_IDLE);
	CHECK_EQ(intsr_cp(), PI_INT_CP);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN);
	CHECK_EQ(intsr_cp(), 0);
}

//a gx thread behind the cpu (a slow backend op) : threaded ovf is what inline mode sees , not the lag . hi 64 , every
//burst drained at once by inline mode never goes over it
static void slow_op(const gx_snap* st, u32 reg)
{
	plat_sleep_us(200);
}
static void t_wm_lag(bool inl)
{
	gxt_mode(inl, BASE, 0x1000);
	gx_backend b = *gx_be, *old = gx_be;
	b.op = slow_op;
	gx_be = &b;
	cp_w32(0x28, 64);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN | CP_CR_OVF_INT);
	for (u32 i = 0; i < 64; i++)
	{
		gxt_bp(BP_TEX_INVAL, 0);
		while (gp_part(gc_ctx()))
			gxt_u8(GXC_NOP);
	}
	gxt_flush();
	CHECK_EQ(gxt_cp_sr() & CP_SR_OVF, 0);
	CHECK_EQ(intsr_cp(), 0);
	//over hi w/ reads off : the same in both modes
	gxt_cp_cr(CP_CR_LINK | CP_CR_OVF_INT);
	for (u32 i = 0; i < 3; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	CHECK_EQ(gxt_cp_sr() & CP_SR_OVF, CP_SR_OVF);
	CHECK_EQ(intsr_cp(), PI_INT_CP);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN);
	gxt_flush();
	gx_be = old;
}

//cp register masks / readback (measured , wii) : fifo reg halves & 0xFFE0 / & 0x1FFF , cr & 0x3F , perf sel & 7 , the
//token and 0x04-0x0C read 0 , dist a plain register , the wptr wraps only after the burst at end
static void t_regs()
{
	gxt_mode(true);
	gxt_cp_cr(0);
	for (u32 o = 0x20; o < 0x40; o += 4)
	{
		WriteMem16(0xCC000000 + o, 0xFFFF);
		WriteMem16(0xCC000002 + o, 0xFFFF);
		CHECK_EQ(cp_r32(o), 0x1FFFFFE0);
		WriteMem16(0xCC000000 + o, 0x1234);
		WriteMem16(0xCC000002 + o, 0xE567);
		CHECK_EQ(cp_r32(o), 0x05671220);
	}
	WriteMem16(0xCC000002, 0xFFC0 | CP_CR_LINK);
	CHECK_EQ(ReadMem16(0xCC000002), CP_CR_LINK);
	WriteMem16(0xCC000006, 0xFFFD);
	CHECK_EQ(ReadMem16(0xCC000006), 5);
	WriteMem16(0xCC00000E, 0x1234);
	CHECK_EQ(ReadMem16(0xCC00000E), 0);
	const u32 zero[4] = { 0x04, 0x08, 0x0A, 0x0C };
	for (u32 o : zero)
		CHECK_EQ(ReadMem16(0xCC000000 + o), 0);
	//pointer writes leave dist , a dist write leaves the pointers
	gxt_fifo(BASE, 0x400);
	gxt_cp_cr(0);
	cp_w32(0x30, 0x340);
	cp_w32(0x34, BASE + 0x100);
	cp_w32(0x38, BASE + 0x80);
	CHECK_EQ(gxt_cp_dist(), 0x340);
	cp_w32(0x30, 0x1FFFFFE0);
	CHECK_EQ(gxt_cp_wptr(), BASE + 0x100);
	CHECK_EQ(gxt_cp_rptr(), BASE + 0x80);
	//linked bursts : + 32 , 29 bit wrap (r4 O5 : 0x1FFFFF80 + 4 bursts reads 0)
	cp_w32(0x30, 0x1FFFFF80);
	cp_w32(0x34, BASE + 0x400 - 64);
	gxt_cp_cr(CP_CR_LINK);
	for (u32 i = 0; i < 4; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	CHECK_EQ(gxt_cp_dist(), 0);
	//end inclusive : the burst at end - 32 , the one at end , then base
	CHECK_EQ(gxt_cp_wptr(), BASE + 0x40);
	//a wptr past end runs on (29 bit)
	gxt_cp_cr(0);
	cp_w32(0x34, BASE + 0x1000);
	gxt_cp_cr(CP_CR_LINK);
	gxt_bp(BP_TOKEN, 9);
	gxt_flush();
	CHECK_EQ(gxt_cp_wptr(), BASE + 0x1020);
}

//pi fifo regs : 29 bit , 32 byte aligned , the wptr's wrap flag is bit 29 , set by the burst at end , sticky , a wptr
//write clears it (measured , wii , r3 cp ring frames)
static void t_pi_fifo()
{
	gxt_mode(true, BASE, 0x100);
	WriteMem32(0xCC00300C, 0xFFFFFFFF);
	CHECK_EQ(ReadMem32(0xCC00300C), 0x1FFFFFE0);
	WriteMem32(0xCC00300C, BASE);
	WriteMem32(0xCC003014, 0xE0000000 | BASE);
	CHECK_EQ(ReadMem32(0xCC003014), BASE);
	for (u32 i = 0; i < 9; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	CHECK_EQ(ReadMem32(0xCC003014), 0x20000000 | (BASE + 32));
	for (u32 i = 0; i < 8; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	CHECK_EQ(ReadMem32(0xCC003014), 0x20000000 | (BASE + 32));
	WriteMem32(0xCC003014, BASE + 64);
	CHECK_EQ(ReadMem32(0xCC003014), BASE + 64);
}

//the gamecube layout (default , not measured , pi.h) : 26 bit , the wrap flag bit 26 (written w/ the wptr) ; the cp
//regs as wide
static void t_gc_fifo()
{
	gc_cfg.wii_fifo = false;
	gxt_mode(true, BASE, 0x100);
	WriteMem32(0xCC00300C, 0xFFFFFFFF);
	CHECK_EQ(ReadMem32(0xCC00300C), 0x03FFFFE0);
	WriteMem32(0xCC00300C, BASE);
	WriteMem32(0xCC003014, 0xFC000000 | BASE);
	CHECK_EQ(ReadMem32(0xCC003014), 0x04000000 | BASE);
	WriteMem32(0xCC003014, BASE);
	for (u32 i = 0; i < 9; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	CHECK_EQ(ReadMem32(0xCC003014), 0x04000000 | (BASE + 32));
	gxt_cp_cr(0);
	WriteMem16(0xCC000028, 0xFFFF);
	WriteMem16(0xCC00002A, 0xFFFF);
	CHECK_EQ(cp_r32(0x28), 0x03FFFFE0);
	WriteMem32(0xCC003018, 1);
	WriteMem32(0xCC003018, 0);
	CHECK_EQ(cp_r32(0x28), 0x03FFFFE0);
	gc_cfg.wii_fifo = true;
}

//overflow w/ reads off (r4 O / R1 , measured) : nothing blocks , bursts overwrite unread slots , dist keeps adding up ;
//reads on : the cp reads while rptr != wptr whatever dist says , executes what the slots hold now , 32 off dist each
static void t_overflow(bool inl)
{
	gxt_mode(inl, BASE, 0x400);
	cp_w32(0x28, 0x200);
	gxt_cp_cr(CP_CR_LINK);
	for (u32 i = 0; i < 40; i++)
		gxt_bp(BP_TOKEN, 0xA000 + i), gxt_flush();
	CHECK_EQ(gxt_cp_dist(), 40 * 32);
	CHECK_EQ(gxt_cp_wptr(), BASE + 8 * 32);
	CHECK_EQ(gxt_cp_rptr(), BASE);
	CHECK_EQ(ReadMem32(0xCC003014), 0x20000000 | (BASE + 8 * 32));
	CHECK_EQ(gxt_cp_sr() & (CP_SR_OVF | CP_SR_RD_IDLE), CP_SR_OVF);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN);
	gx_sync();
	//slots 0-7 hold bursts 32-39
	CHECK_EQ(gx_stats.bp_writes, 8);
	CHECK_EQ(ReadMem16(0xCC00100E), 0xA000 + 39);
	CHECK_EQ(gxt_cp_dist(), 0x400);
	CHECK_EQ(gxt_cp_rptr(), BASE + 8 * 32);
	//a full lap : wptr back on rptr , the cp reads nothing (r4 R1b)
	gxt_cp_cr(CP_CR_LINK);
	for (u32 i = 0; i < 32; i++)
		gxt_bp(BP_TOKEN, 0xB000 + i), gxt_flush();
	CHECK_EQ(gxt_cp_wptr(), gxt_cp_rptr());
	CHECK_EQ(gxt_cp_dist(), 0x800);
	gxt_cp_cr(CP_CR_LINK | CP_CR_RD_EN);
	gx_sync();
	CHECK_EQ(gx_stats.bp_writes, 8);
	CHECK_EQ(gxt_cp_dist(), 0x800);
}

//pi fifo reset (r4 P0 , measured) : cr 0x10 , hi 0x1FFFFFE0 , lo 0 , perf sel 0 , ovf/unf and the cp line clear , pe
//isr 2 (finish enable) w/ its lines clear , token 0 , pe 0x0C 6 -> 4 ; pointers , dist , bp , the pi regs (wrap flag too) kept
static void t_pi_reset(bool inl)
{
	gxt_mode(inl, BASE, 0x400);
	//what the wii read before the probe kernel (r3 item 132 , r4 P0 prep) : pe 0x00 0x10 , 0x02 0xF038 , 0x0C 6
	CHECK_EQ(ReadMem16(0xCC001000), 0x10);
	CHECK_EQ(ReadMem16(0xCC001002), 0xF038);
	CHECK_EQ(ReadMem16(0xCC00100C), 6);
	gc_cfg.pe_finish_delay = 0;
	cp_w32(0x28, 64);
	cp_w32(0x2C, 0x300);
	WriteMem16(0xCC000006, 5);
	WriteMem16(0xCC00100A, PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN);
	gxt_bp(BP_TOKEN_INT, 0x1234);
	gxt_bp(BP_DRAW_DONE, 1);
	gxt_flush();
	cp_w32(0x3C, BASE + 0x200);
	gxt_cp_cr(CP_CR_LINK | CP_CR_OVF_INT | CP_CR_UNF_INT);
	for (u32 i = 0; i < 40; i++)
		gxt_bp(BP_TOKEN, i), gxt_flush();
	u32 w = gxt_cp_wptr(), r = gxt_cp_rptr(), d = gxt_cp_dist(), pw = ReadMem32(0xCC003014);
	CHECK_EQ(pw & 0x20000000, 0x20000000);
	CHECK_EQ(gxt_cp_sr() & 3, CP_SR_OVF | CP_SR_UNF);
	CHECK_EQ(ReadMem32(0xCC003000) & (PI_INT_CP | PI_INT_PE_TOKEN | PI_INT_PE_FINISH), PI_INT_CP | PI_INT_PE_TOKEN | PI_INT_PE_FINISH);
	WriteMem32(0xCC003018, 1);
	WriteMem32(0xCC003018, 0);
	CHECK_EQ(ReadMem16(0xCC000002), CP_CR_LINK);
	CHECK_EQ(cp_r32(0x28), 0x1FFFFFE0);
	CHECK_EQ(cp_r32(0x2C), 0);
	CHECK_EQ(ReadMem16(0xCC000006), 0);
	CHECK_EQ(cp_r32(0x3C), BASE + 0x200);
	CHECK_EQ(gxt_cp_sr(), (w == r ? CP_SR_RD_IDLE : 0) | CP_SR_CMD_IDLE);
	CHECK_EQ(gxt_cp_wptr(), w);
	CHECK_EQ(gxt_cp_rptr(), r);
	CHECK_EQ(gxt_cp_dist(), d);
	CHECK_EQ(ReadMem32(0xCC003014), pw);
	CHECK_EQ(ReadMem16(0xCC00100A), PE_ISR_FINISH_EN);
	CHECK_EQ(ReadMem16(0xCC00100C), 4);
	CHECK_EQ(ReadMem16(0xCC00100E), 0);
	CHECK_EQ(ReadMem32(0xCC003000) & (PI_INT_CP | PI_INT_PE_TOKEN | PI_INT_PE_FINISH), 0);
	WriteMem16(0xCC00100A, 0);
	CHECK_EQ(ReadMem16(0xCC00100C), 6);
	gc_cfg.pe_finish_delay = PE_FINISH_DELAY;
}

//a vat a write right before a draw (no byte in between) lands after it : the draw decodes w/ the old vat , its size too
//(r4 race , measured) ; a nop in between lets it land ; the vat array base is at once
static void t_vat_lag(bool inl)
{
	gxt_mode(inl);
	const u32 F32 = 1 | GX_F_F32 << 1, S16 = GX_F_S16 << 1;
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VAT_A + 2, F32);
	gxt_flush();
	//old : 12 byte vertices , new : 4 ; the token after the draw is only right if 2 x 12 bytes were taken
	gxt_cp(CPR_VAT_A + 2, S16);
	gxt_draw(GX_PRIM_POINTS, 2, 2);
	for (u32 i = 0; i < 6; i++)
		gxt_f32(1.0f);
	gxt_bp(BP_TOKEN, 0x5151);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x5151);
	CHECK_EQ(gx_stats.vertices, 2);
	CHECK_EQ(gx_cpr.vat[2][0], S16);
	CHECK_EQ(gx_vtx_size(2), 4);
	//a nop in between : the new one
	gxt_cp(CPR_VAT_A + 2, F32);
	gxt_u8(GXC_NOP);
	gxt_draw(GX_PRIM_POINTS, 2, 2);
	for (u32 i = 0; i < 6; i++)
		gxt_f32(1.0f);
	gxt_bp(BP_TOKEN, 0x5252);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x5252);
	//another vat , or a second draw : the new one
	gxt_cp(CPR_VAT_A + 2, S16);
	gxt_draw(GX_PRIM_POINTS, 3, 1);
	gxt_u16(0x0101);
	gxt_draw(GX_PRIM_POINTS, 2, 2);
	gxt_u32(0x01000100);
	gxt_u32(0x02000200);
	gxt_bp(BP_TOKEN, 0x5353);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x5353);
	CHECK_EQ(gx_stats.vertices, 2 + 2 + 1 + 2);
}

//triangles reaching the backend
static u32 ntris;
static void cnt_tris(const gx_snap* st, const gx_tri* t, u32 n)
{
	ntris += n;
}

//xf state for a draw to reach the backend : ortho identity , viewport 640x480 , 1 colour , no cull
static void xf_scene(bool inl)
{
	gxt_mode(inl);
	const f32 one[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
	const f32 vp[6] = { 320, -240, 16777215.0f, 342 + 320, 342 + 240, 16777215.0f };
	const f32 pr[6] = { 1, 0, 1, 0, 1, -0.5f };
	u32 w[12];
	memcpy(w, one, 48);
	gxt_xf(0, 12, w);
	memcpy(w, vp, 24);
	gxt_xf(XF_VIEWPORT, 6, w);
	memcpy(w, pr, 24);
	gxt_xf(XF_PROJ, 6, w);
	u32 r[] = { 1 };
	gxt_xf(XF_PROJ_TYPE, 1, r);
	gxt_xf(XF_NUM_COLORS, 1, r);
	gxt_xf(XF_COLOR_CTRL0, 1, r);
	gxt_xf(XF_ALPHA_CTRL0, 1, r);
	r[0] = 0;
	gxt_xf(XF_MATIDX_A, 1, r);
	gxt_xf(XF_NUM_TEXGENS, 1, r);
	gxt_xf(XF_DUALTEX, 1, r);
	gxt_bp(BP_GENMODE, 0);
	gxt_bp(BP_LINE_PT, 6 | 6 << 8);
}

//a draw's triangles
static u32 tris_of(void (*emit)())
{
	gxt_flush();
	ntris = 0;
	gx_backend b = *gx_be, *old = gx_be;
	b.draw = cnt_tris;
	gx_be = &b;
	emit();
	gxt_flush();
	gx_be = old;
	return ntris;
}

static void quad7()
{
	gxt_draw(GX_PRIM_QUADS, 0, 7);
	for (u32 i = 0; i < 7; i++)
	{
		gxt_f32(i & 1 ? 0.5f : -0.5f);
		gxt_f32(i & 2 ? 0.5f : -0.1f * (f32)i);
		gxt_f32(0);
	}
}
static void quad2_6()
{
	gxt_draw(GX_PRIM_QUADS2, 0, 6);
	for (u32 i = 0; i < 6; i++)
	{
		gxt_f32(i & 1 ? 0.5f : -0.5f);
		gxt_f32(i & 2 ? 0.5f : -0.1f * (f32)i);
		gxt_f32(0);
	}
}
//points , indexed pos (index16 , index8) : all ones skips the vertex , the colour index 0xFFFF reads its element
static void pts_idx16()
{
	gxt_draw(GX_PRIM_POINTS, 1, 5);
	u16 ix[5] = { 0, 0xFFFF, 1, 0xFFFF, 2 };
	for (u32 i = 0; i < 5; i++)
		gxt_u16(ix[i]), gxt_u16(0xFFFF);
}
static void pts_idx8()
{
	gxt_draw(GX_PRIM_POINTS, 2, 4);
	u8 ix[4] = { 0xFF, 3, 0xFE, 0xFF };
	for (u32 i = 0; i < 4; i++)
		gxt_u8(ix[i]), gxt_u16(0xFFFF);
}

//quads leftovers (r3 cp h20 , measured) , position index all ones (r3 cp vf_skip) , the 8 bit array stride (hidx)
static void t_prims(bool inl)
{
	xf_scene(inl);
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VAT_A, 1 | GX_F_F32 << 1);
	//7 : a quad (2) + its first triangle ; 6 : a quad
	CHECK_EQ(tris_of(quad7), 3);
	CHECK_EQ(tris_of(quad2_6), 2);
	//pos f32 xyz , stride written 0x10C (12) ; colour rgba8 , stride 4 , element 0xFFFF read
	const u32 PA = 0x500000, CA = 0x520000;
	for (u32 i = 0; i < 256; i++)
	{
		f32 p[3] = { -0.5f + i / 512.0f, 0.25f, 0 };
		for (u32 k = 0; k < 3; k++)
		{
			u32 b;
			memcpy(&b, &p[k], 4);
			g_w32(PA + i * 12 + k * 4, b);
		}
	}
	g_w32(CA + 0xFFFF * 4, 0x5A6B7CFF);
	gxt_cp(CPR_ARRAY_BASE + GX_ARR_POS, PA);
	gxt_cp(CPR_ARRAY_STRIDE + GX_ARR_POS, 0x10C);
	gxt_cp(CPR_ARRAY_BASE + GX_ARR_CLR0, CA);
	gxt_cp(CPR_ARRAY_STRIDE + GX_ARR_CLR0, 4);
	gxt_cp(CPR_VCD_LO, GX_VA_INDEX16 << 9 | GX_VA_INDEX16 << 13);
	gxt_cp(CPR_VAT_A + 1, 1 | GX_F_F32 << 1 | 1 << 13 | GX_C_RGBA8888 << 14);
	gxt_cp(CPR_VAT_A + 2, 1 | GX_F_F32 << 1 | 1 << 13 | GX_C_RGBA8888 << 14);
	gxt_flush();
	CHECK_EQ(gx_cpr.array_stride[GX_ARR_POS], 12);
	u32 s0 = vtx_stats.skipped;
	//2 triangles a point
	CHECK_EQ(tris_of(pts_idx16), 3 * 2);
	CHECK_EQ(vtx_stats.skipped, s0 + 2);
	gxt_cp(CPR_VCD_LO, GX_VA_INDEX8 << 9 | GX_VA_INDEX16 << 13);
	CHECK_EQ(tris_of(pts_idx8), 2 * 2);
	CHECK_EQ(vtx_stats.skipped, s0 + 4);
}

//efb aperture : peek/poke reach the backend , byte lanes
static void t_efb()
{
	gxt_mode(false);
	//rgb8 efb (reset) , pe alpha read 0 : alpha reads 0x00
	WriteMem32(0xC8000000 | 5 << 2 | 7 << 12, 0x00223344);
	CHECK_EQ(ReadMem32(0xC8000000 | 5 << 2 | 7 << 12), 0x00223344);
	CHECK_EQ(ReadMem16(0xC8000002 | 5 << 2 | 7 << 12), 0x3344);
	CHECK_EQ(ReadMem8(0xC8000001 | 5 << 2 | 7 << 12), 0x22);
	WriteMem8(0xC8000003 | 5 << 2 | 7 << 12, 0xAA);
	CHECK_EQ(ReadMem32(0x08000000 | 5 << 2 | 7 << 12), 0x002233AA);
	//z is its own buffer , it reads 0x3F800000 | z >> 1 , raw w/ pe 0x08 bit 2 (measured) , pe 0x08 keeps 3 bits
	WriteMem32(0xC8400000 | 5 << 2 | 7 << 12, 0x00ABCDEF);
	CHECK_EQ(ReadMem32(0xC8400000 | 5 << 2 | 7 << 12), 0x3FD5E6F7);
	WriteMem16(0xCC001008, 0xFFFC);
	CHECK_EQ(ReadMem16(0xCC001008), 4);
	CHECK_EQ(ReadMem32(0xC8400000 | 5 << 2 | 7 << 12), 0x00ABCDEF);
	WriteMem16(0xCC001008, 0);
	CHECK_EQ(ReadMem32(0xC8000000 | 5 << 2 | 7 << 12), 0x002233AA);
	//the other config regs keep 5 , 16 , 9 , 11 bits
	const u16 msk[4] = { 0x1F, 0xFFFF, 0x1FF, 0x7FF };
	for (u32 i = 0; i < 4; i++)
	{
		WriteMem16(0xCC001000 + i * 2, 0xFFFF);
		CHECK_EQ(ReadMem16(0xCC001000 + i * 2), msk[i]);
		WriteMem16(0xCC001000 + i * 2, 0);
	}
}

//efb peek w/o a draw done : the triangles still batched reach the backend first , a poke lands after them
static u32 seen_tris;
static u32 cnt_peek(u32 x, u32 y, bool z)
{
	return seen_tris;
}
static void cnt_draw(const gx_snap* st, const gx_tri* t, u32 n)
{
	seen_tris += n;
}
static void cnt_poke(u32 x, u32 y, bool z, u32 v)
{
	seen_tris = v;
}
static void xf_f(u32 addr, u32 n, const f32* v)
{
	u32 w[16];
	memcpy(w, v, n * 4);
	gxt_xf(addr, n, w);
}
static void t_peek_flush(bool inl)
{
	gxt_mode(inl);
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VCD_HI, 0);
	gxt_cp(CPR_VAT_A, 1 | GX_F_F32 << 1);
	const f32 vp[6] = { 320, -240, 16777215.0f, 662, 582, 16777215.0f };
	const f32 pj[6] = { 1, 0, 1, 0, 1, -0.5f };
	const f32 mt[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
	xf_f(XF_VIEWPORT, 6, vp);
	xf_f(XF_PROJ, 6, pj);
	xf_f(0, 12, mt);
	u32 w[1] = { 1 };
	gxt_xf(XF_PROJ_TYPE, 1, w);
	gxt_xf(XF_NUM_COLORS, 1, w);
	w[0] = 0;
	gxt_xf(XF_MATIDX_A, 1, w);
	gxt_xf(XF_NUM_TEXGENS, 1, w);
	gxt_bp(BP_GENMODE, 0);
	gxt_flush();
	gx_backend cnt = *gx_be, *old = gx_be;
	cnt.draw = cnt_draw;
	cnt.peek = cnt_peek;
	cnt.poke = cnt_poke;
	gx_be = &cnt;
	seen_tris = 0;
	gxt_draw(GX_PRIM_TRIS, 0, 3);
	const f32 v[9] = { 0, 0, 0, 0.5f, 0, 0, 0.5f, 0.5f, 0 };
	for (u32 i = 0; i < 9; i++)
		gxt_f32(v[i]);
	//to the burst edge , no gx_sync
	while (gp_part(gc_ctx()))
		gxt_u8(GXC_NOP);
	CHECK_EQ(ReadMem32(0xC8000000 | 10 << 2 | 10 << 12), 1);
	gxt_draw(GX_PRIM_TRIS, 0, 3);
	for (u32 i = 0; i < 9; i++)
		gxt_f32(v[i]);
	while (gp_part(gc_ctx()))
		gxt_u8(GXC_NOP);
	WriteMem32(0xC8000000, 100);
	CHECK_EQ(seen_tris, 100);
	gxt_flush();
	CHECK_EQ(seen_tris, 100);
	gx_be = old;
}

//pi fifo reset (the sdk's abort frame) w/ a draw waiting for vertices : dropped , the gp starts at a
//command again after the fifo is set up anew ; the gp reset's pe side as a wii showed it
static void t_abort(bool inl)
{
	gxt_mode(inl);
	gxt_bp(BP_BBOX0, 0x3FF);
	gxt_bp(BP_TEV_REG_LO, 0x123);
	gxt_flush();
	gxt_cp(CPR_VCD_LO, GX_VA_DIRECT << 9);
	gxt_cp(CPR_VAT_A, 1 | GX_F_F32 << 1);
	gxt_u8(GXC_NOP);
	gxt_draw(GX_PRIM_TRIS, 0, 3);
	for (u32 i = 0; i < 3; i++)
		gxt_f32(1.0f);
	gxt_flush();
	CHECK(gx_cp_draw_pending());
	CHECK((gxt_cp_sr() & CP_SR_CMD_IDLE) == 0);
	WriteMem16(0xCC001000, 0x15);
	WriteMem32(0xC8000000 | 3 << 2 | 2 << 12, 0x00ABCDEF);
	WriteMem32(0xC8400000 | 3 << 2 | 2 << 12, 0x00654321);
	WriteMem32(0xCC003018, 1);
	WriteMem32(0xCC003018, 0);
	CHECK(!gx_cp_draw_pending());
	//the gp reset (a wii) : token 0 , bounding box 0x3FE / 0 , cp 0x10-0x16 read 0
	CHECK_EQ(ReadMem16(0xCC00100E), 0);
	CHECK_EQ(ReadMem16(0xCC001010), 0x3FE);
	CHECK_EQ(ReadMem16(0xCC001012), 0);
	CHECK_EQ(ReadMem16(0xCC001014), 0x3FE);
	CHECK_EQ(ReadMem16(0xCC001016), 0);
	CHECK_EQ(ReadMem16(0xCC000010), 0);
	//kept : pe cfg , tev regs , the efb
	CHECK_EQ(ReadMem16(0xCC001000), 0x15);
	CHECK_EQ(gx_bp.tevreg[0][0], 0x123);
	CHECK_EQ(ReadMem32(0xC8000000 | 3 << 2 | 2 << 12) & 0xFFFFFF, 0xABCDEF);
	WriteMem16(0xCC001008, 4);
	CHECK_EQ(ReadMem32(0xC8400000 | 3 << 2 | 2 << 12), 0x654321);
	WriteMem16(0xCC001008, 0);
	WriteMem16(0xCC001000, 0);
	gxt_fifo(BASE, 0x10000);
	gxt_bp(BP_TOKEN_INT, 0x4343);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0);
	gxt_bp(BP_BBOX0, 0x3FF);
	gxt_bp(BP_TOKEN, 0x4242);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100E), 0x4242);
	CHECK_EQ(ReadMem16(0xCC001010), 0x3FF);
	CHECK_EQ(ReadMem16(0xCC001012), 0);
	CHECK_EQ(gx_stats.vertices, 0);
	CHECK((gxt_cp_sr() & CP_SR_CMD_IDLE) != 0);
}

//cpu time on by n cycles , the events due on the way run
static void run(u64 n)
{
	u64 t = sched_now() + n;
	while (sched_next <= t)
	{
		if (sched_next > sched_cyc)
			sched_cyc = sched_next;
		sched_run_due();
	}
	sched_cyc = t;
	sched_run_due();
}

//pe finish latency : a draw done shows up pe_finish_delay cycles after the cpu synced w/ it , a token has none
static void t_finish_delay(bool inl)
{
	const u32 D = 1000;
	const u16 EN = PE_ISR_TOKEN_EN | PE_ISR_FINISH_EN;
	gxt_mode(inl);
	gc_cfg.pe_finish_delay = D;
	WriteMem16(0xCC00100A, EN);
	WriteMem32(0xCC003004, PI_INT_PE_TOKEN | PI_INT_PE_FINISH);
	gxt_bp(BP_TOKEN_INT, 1);
	gxt_bp(BP_DRAW_DONE, 2);
	gxt_flush();
	CHECK_EQ(ReadMem16(0xCC00100A), EN);
	CHECK_EQ(pi_irq_active(), PI_INT_PE_TOKEN);
	WriteMem16(0xCC00100A, ReadMem16(0xCC00100A) | PE_ISR_TOKEN);
	CHECK_EQ(pi_irq_active(), 0);
	run(D - 1);
	CHECK_EQ(pe_lines(), 0);
	run(1);
	CHECK_EQ(pe_lines(), PI_INT_PE_FINISH);
	CHECK_EQ(pi_irq_active(), PI_INT_PE_FINISH);
	WriteMem16(0xCC00100A, EN | PE_ISR_FINISH);
	CHECK_EQ(pi_irq_active(), 0);
	//two in flight : each at its own time , the ack of the first doesn't eat the second
	gxt_bp(BP_DRAW_DONE, 3);
	gxt_flush();
	run(D / 2);
	gxt_bp(BP_DRAW_DONE, 4);
	gxt_flush();
	CHECK_EQ(pe_lines(), 0);
	run(D / 2);
	CHECK_EQ(pe_lines(), PI_INT_PE_FINISH);
	WriteMem16(0xCC00100A, EN | PE_ISR_FINISH);
	run(D / 2 - 1);
	CHECK_EQ(pe_lines(), 0);
	run(1);
	CHECK_EQ(pe_lines(), PI_INT_PE_FINISH);
	WriteMem16(0xCC00100A, EN | PE_ISR_FINISH);
	run(4 * D);
	CHECK_EQ(pe_lines(), 0);
	//0 : at the sync
	gc_cfg.pe_finish_delay = 0;
	gxt_bp(BP_DRAW_DONE, 5);
	gxt_flush();
	CHECK_EQ(pe_lines(), PI_INT_PE_FINISH);
	WriteMem32(0xCC003004, 0);
	gc_cfg.pe_finish_delay = PE_FINISH_DELAY;
}

//the threads' samples (gx_act.h) : an idle gx thread is seen idle , nobody waits
static void t_act()
{
	gc_cfg.speed_log = 1;
	gxt_mode(false);
	gx_sync();
	gx_act_cnt c = {};
	gx_act_since(&c);
	plat_sleep_ms(100);
	gx_act_cnt d = gx_act_since(&c);
	CHECK(d.n > 2 && d.idle == d.n);
	CHECK_EQ(d.room + d.sync + d.core, 0);
	gx_act_set(&gx_act.core, 1);
	gx_act_set(&gx_act.cpu, ACTC_ROOM);
	plat_sleep_ms(50);
	gx_act_set(&gx_act.core, 0);
	gx_act_set(&gx_act.cpu, 0);
	d = gx_act_since(&c);
	CHECK(d.core && d.room && !d.sync);
	gc_cfg.speed_log = 0;
	gxt_mode(false);
}

static int gx_fifo_tests()
{
	fails = 0;
	//the vectors are the wii's (29 bit fifo regs)
	gc_cfg.wii_fifo = true;
	//inline , threaded , threaded relaxed (what a sync shows is the same)
	for (u32 m = 0; m < 3; m++)
	{
		bool inl = m == 0;
		gc_cfg.gx_relaxed = m == 2;
		t_partial(inl);
		t_wrap(inl);
		t_reg_rows(inl);
		t_draw_state(inl);
		t_breakpoint(inl);
		t_reconfig(inl);
		t_commands(inl);
		t_finish_delay(inl);
		t_peek_flush(inl);
		t_abort(inl);
		t_overflow(inl);
		t_pi_reset(inl);
		t_vat_lag(inl);
		t_prims(inl);
		t_wm_lag(inl);
	}
	//--gx-backend nodraw : the same commands , counts , pointers and irqs w/o a look at the vertices
	gx_backend* be = gx_be;
	gx_be = &gx_be_nodraw;
	for (u32 m = 0; m < 3; m++)
	{
		bool inl = m == 0;
		gc_cfg.gx_relaxed = m == 2;
		t_partial(inl);
		t_wrap(inl);
		t_reg_rows(inl);
		t_draw_state(inl);
		t_breakpoint(inl);
		t_reconfig(inl);
		t_commands(inl);
		t_finish_delay(inl);
		t_overflow(inl);
		t_pi_reset(inl);
	}
	gc_cfg.gx_relaxed = false;
	t_draw_pending();
	t_act();
	gx_be = be;
	for (u32 i = 0; i < 4; i++)
		t_relaxed(i);
	t_relaxed_dl();
	t_draw_pending();
	t_vtx_size();
	t_stress();
	t_ovf_race();
	t_watermarks();
	t_regs();
	t_pi_fifo();
	t_gc_fifo();
	t_efb();
	gc_cfg.wii_fifo = false;
	gc_cfg.gx_inline = false;
	gc_reset(0x80003100);
	return fails;
}
UNIT_TEST(gx_fifo, gx_fifo_tests);
