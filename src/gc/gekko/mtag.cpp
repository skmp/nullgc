#include "mtag.h"
#include "regs.h"

//interned gqr sets , id = index + 1 . cpu thread only
#define QID_MAX 255
static u32 qid_set[QID_MAX][8];
static u32 qid_cnt;
static u32 qid_cur;

static u32 qid_intern()
{
	const u32* g = gc_ctx()->spr_gqr;
	for (u32 i = 0; i < qid_cnt; i++)
	{
		if (memcmp(qid_set[i], g, sizeof(qid_set[i])) == 0)
			return i + 1;
	}
	if (qid_cnt == QID_MAX)
		return 0;
	memcpy(qid_set[qid_cnt], g, sizeof(qid_set[qid_cnt]));
	return ++qid_cnt;
}

u32 mtag_calc()
{
	u32 m = msr, h = HID2;
	u32 t = qid_cur << MT_QID_SHIFT;
	if (m & MSR_FP)
		t |= MT_FP;
	if (m & MSR_PR)
		t |= MT_PR;
	if (m & MSR_IR)
		t |= MT_IR;
	if (m & MSR_DR)
		t |= MT_DR;
	if (h & HID2_PSE)
		t |= MT_PSE;
	if (h & HID2_LSQE)
		t |= MT_LSQE;
	if (h & HID2_LCE)
		t |= MT_LCE;
	//---- fp ----
	//and rn = nearest : the native fp code (jit lift_fp) is the interpreter's fast path w/ rn = 0
	//. ni isn't in it (most games and libogc set it) : it only makes a tiny result 0 , the fast paths leave every result
	//under 2^-125 that isn't an exact zero to the interpreter
	if (!(fpscr & (FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE | FPSCR_RN)))
		t |= MT_FPX0;
	return t;
}

void mtag_update()
{
	gc_ctx()->mtag = (u16)mtag_calc();
}

void mtag_gqr_changed()
{
	qid_cur = qid_intern();
	mtag_update();
}

void mtag_reset()
{
	qid_cnt = 0;
	mtag_gqr_changed();
}

const u32* mtag_qid_gqrs(u32 qid)
{
	if (qid == 0 || qid > qid_cnt)
		return 0;
	return qid_set[qid - 1];
}
