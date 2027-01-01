//the hardware's registers by name , for `access` lines (docs/dynarec/AOT.md) : what the config may call them , what a run that counts
//writes . the names are the headers' (gc/*/*.h)
#include "aot_regs.h"
#include "gc/mmio.h"
#include "gc/ai/ai.h"
#include "gc/cp/cp.h"
#include "gc/di/di.h"
#include "gc/dsp/dsp.h"
#include "gc/exi/exi.h"
#include "gc/mi/mi.h"
#include "gc/pe/pe.h"
#include "gc/pi/pi.h"
#include "gc/si/si.h"
#include "gc/vi/vi.h"

static const struct areg
{
	const char* n;
	u16 ofs;//from 0xCC000000
	u8 bytes;
	u8 rep, each;//so many of them (0 : one , no number in the name) , apart
} kReg[] = {
#define B_CP 0x0000
#define B_PE 0x1000
#define B_VI 0x2000
#define B_PI 0x3000
#define B_MI 0x4000
#define B_DSP 0x5000
#define B_DI 0x6000
#define B_SI 0x6400
#define B_EXI 0x6800
#define B_AI 0x6C00
	{ "cp.sr", B_CP + CP_SR, 2, 0, 0 },
	{ "cp.cr", B_CP + CP_CR, 2, 0, 0 },
	{ "cp.clear", B_CP + CP_CLEAR, 2, 0, 0 },
	{ "cp.perf_sel", B_CP + CP_PERF_SEL, 2, 0, 0 },
	{ "cp.token", B_CP + CP_TOKEN, 2, 0, 0 },
	{ "cp.fifo_base", B_CP + CP_FIFO + 4 * CP_F_BASE, 4, 0, 0 },
	{ "cp.fifo_end", B_CP + CP_FIFO + 4 * CP_F_END, 4, 0, 0 },
	{ "cp.fifo_hiwm", B_CP + CP_FIFO + 4 * CP_F_HIWM, 4, 0, 0 },
	{ "cp.fifo_lowm", B_CP + CP_FIFO + 4 * CP_F_LOWM, 4, 0, 0 },
	{ "cp.fifo_dist", B_CP + CP_FIFO + 4 * CP_F_DIST, 4, 0, 0 },
	{ "cp.fifo_wptr", B_CP + CP_FIFO + 4 * CP_F_WPTR, 4, 0, 0 },
	{ "cp.fifo_rptr", B_CP + CP_FIFO + 4 * CP_F_RPTR, 4, 0, 0 },
	{ "cp.fifo_bp", B_CP + CP_FIFO + 4 * CP_F_BP, 4, 0, 0 },
	{ "pe.cfg", B_PE + PE_CFG, 2, 5, 2 },
	{ "pe.isr", B_PE + PE_ISR, 2, 0, 0 },
	{ "pe.token", B_PE + PE_TOKEN, 2, 0, 0 },
	{ "pe.bbox", B_PE + PE_BBOX, 2, 4, 2 },
	{ "vi.vtr", B_VI + VI_VTR, 2, 0, 0 },
	{ "vi.dcr", B_VI + VI_DCR, 2, 0, 0 },
	{ "vi.htr", B_VI + VI_HTR0, 4, 2, 4 },
	{ "vi.vto", B_VI + VI_VTO, 4, 0, 0 },
	{ "vi.vte", B_VI + VI_VTE, 4, 0, 0 },
	{ "vi.bboi", B_VI + VI_BBOI, 4, 0, 0 },
	{ "vi.bbei", B_VI + VI_BBEI, 4, 0, 0 },
	{ "vi.tfbl", B_VI + VI_TFBL, 4, 0, 0 },
	{ "vi.tfbr", B_VI + VI_TFBR, 4, 0, 0 },
	{ "vi.bfbl", B_VI + VI_BFBL, 4, 0, 0 },
	{ "vi.bfbr", B_VI + VI_BFBR, 4, 0, 0 },
	{ "vi.dpv", B_VI + VI_VCT, 2, 0, 0 },
	{ "vi.dph", B_VI + VI_HCT, 2, 0, 0 },
	{ "vi.di", B_VI + VI_DI0, 4, 4, 4 },
	{ "vi.dl", B_VI + VI_DL0, 4, 2, 4 },
	{ "vi.hsw", B_VI + VI_HSW, 2, 0, 0 },
	{ "vi.hsr", B_VI + VI_HSR, 2, 0, 0 },
	{ "vi.clk", B_VI + VI_CLK, 2, 0, 0 },
	{ "vi.sel", B_VI + VI_SEL, 2, 0, 0 },
	{ "pi.intsr", B_PI + PI_INTSR, 4, 0, 0 },
	{ "pi.intmr", B_PI + PI_INTMR, 4, 0, 0 },
	{ "pi.fifo_base", B_PI + PI_FIFO_BASE, 4, 0, 0 },
	{ "pi.fifo_end", B_PI + PI_FIFO_END, 4, 0, 0 },
	{ "pi.fifo_wptr", B_PI + PI_FIFO_WPTR, 4, 0, 0 },
	{ "pi.fifo_reset", B_PI + PI_FIFO_RESET, 4, 0, 0 },
	{ "pi.reset", B_PI + PI_RESET, 4, 0, 0 },
	{ "pi.revision", B_PI + PI_REVISION, 4, 0, 0 },
	{ "mi.mem_cfg", B_MI + MI_MEM_CFG, 2, 0, 0 },
	{ "dsp.cmb_hi", B_DSP + DSP_CMB_HI, 2, 0, 0 },
	{ "dsp.cmb_lo", B_DSP + DSP_CMB_LO, 2, 0, 0 },
	{ "dsp.dmb_hi", B_DSP + DSP_DMB_HI, 2, 0, 0 },
	{ "dsp.dmb_lo", B_DSP + DSP_DMB_LO, 2, 0, 0 },
	{ "dsp.csr", B_DSP + DSP_CSR, 2, 0, 0 },
	{ "dsp.ar_size", B_DSP + DSP_AR_SIZE, 2, 0, 0 },
	{ "dsp.ar_mode", B_DSP + DSP_AR_MODE, 2, 0, 0 },
	{ "dsp.ar_refresh", B_DSP + DSP_AR_REFRESH, 2, 0, 0 },
	{ "dsp.ar_mm_hi", B_DSP + DSP_AR_MM_HI, 2, 0, 0 },
	{ "dsp.ar_mm_lo", B_DSP + DSP_AR_MM_LO, 2, 0, 0 },
	{ "dsp.ar_ar_hi", B_DSP + DSP_AR_AR_HI, 2, 0, 0 },
	{ "dsp.ar_ar_lo", B_DSP + DSP_AR_AR_LO, 2, 0, 0 },
	{ "dsp.ar_cnt_hi", B_DSP + DSP_AR_CNT_HI, 2, 0, 0 },
	{ "dsp.ar_cnt_lo", B_DSP + DSP_AR_CNT_LO, 2, 0, 0 },
	{ "dsp.aid_hi", B_DSP + DSP_AID_HI, 2, 0, 0 },
	{ "dsp.aid_lo", B_DSP + DSP_AID_LO, 2, 0, 0 },
	{ "dsp.aid_ctl", B_DSP + DSP_AID_CTL, 2, 0, 0 },
	{ "dsp.aid_left", B_DSP + DSP_AID_LEFT, 2, 0, 0 },
	{ "di.sr", B_DI + DI_SR, 4, 0, 0 },
	{ "di.cvr", B_DI + DI_CVR, 4, 0, 0 },
	{ "di.cmdbuf", B_DI + DI_CMDBUF0, 4, 3, 4 },
	{ "di.mar", B_DI + DI_MAR, 4, 0, 0 },
	{ "di.length", B_DI + DI_LENGTH, 4, 0, 0 },
	{ "di.cr", B_DI + DI_CR, 4, 0, 0 },
	{ "di.immbuf", B_DI + DI_IMMBUF, 4, 0, 0 },
	{ "di.cfg", B_DI + DI_CFG, 4, 0, 0 },
	{ "si.outbuf", B_SI + SI_OUTBUF, 4, 4, SI_CH_STRIDE },
	{ "si.inbufh", B_SI + SI_INBUFH, 4, 4, SI_CH_STRIDE },
	{ "si.inbufl", B_SI + SI_INBUFL, 4, 4, SI_CH_STRIDE },
	{ "si.poll", B_SI + SI_POLL, 4, 0, 0 },
	{ "si.comcsr", B_SI + SI_COMCSR, 4, 0, 0 },
	{ "si.sr", B_SI + SI_SR, 4, 0, 0 },
	{ "si.exilk", B_SI + SI_EXILK, 4, 0, 0 },
	{ "exi.csr", B_EXI + EXI_CSR, 4, 3, EXI_CHAN_SIZE },
	{ "exi.mar", B_EXI + EXI_MAR, 4, 3, EXI_CHAN_SIZE },
	{ "exi.len", B_EXI + EXI_LEN, 4, 3, EXI_CHAN_SIZE },
	{ "exi.cr", B_EXI + EXI_CR, 4, 3, EXI_CHAN_SIZE },
	{ "exi.data", B_EXI + EXI_DATA, 4, 3, EXI_CHAN_SIZE },
	{ "ai.cr", B_AI + AI_CR, 4, 0, 0 },
	{ "ai.vr", B_AI + AI_VR, 4, 0, 0 },
	{ "ai.scnt", B_AI + AI_SCNT, 4, 0, 0 },
	{ "ai.it", B_AI + AI_IT, 4, 0, 0 },
};

static const char* name_of(const areg& r, u32 k, char* t, u32 cap)
{
	if (r.rep)
		snprintf(t, cap, "%s%u", r.n, k);
	else
		snprintf(t, cap, "%s", r.n);
	return t;
}
u32 aot_reg_addr(const char* s)
{
	char t[32];
	if (!strcmp(s, "pipe"))
		return AREG_PIPE;
	for (const areg& r : kReg)
		for (u32 k = 0; k < (r.rep ? r.rep : 1u); k++)
			if (!strcmp(name_of(r, k, t, sizeof(t)), s))
				return 0xCC000000 + r.ofs + k * r.each;
	return 0;
}
const char* aot_reg_name(u32 ea, char* t, u32 cap)
{
	//(both segments , as the program says it)
	if (ea == AREG_PIPE)
		return snprintf(t, cap, "pipe"), t;
	for (const areg& r : kReg)
		for (u32 k = 0; k < (r.rep ? r.rep : 1u); k++)
			if (0xCC000000 + r.ofs + k * r.each == ea)
				return name_of(r, k, t, cap);
	snprintf(t, cap, "0x%08X", ea);
	return t;
}
