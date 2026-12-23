#pragma once
//loads/stores (int+fp) , string/multiple , byte reverse , lwarx/stwcx. , cache ops , eciwx/ecowx , mmu/segment ops (cpu_ops_ls.cpp)
#include "cpu_ops_common.h"
#include "gc/cpu_if.h"
#include "fpu_hw.h"

//hooks for mtspr/mfspr (cpu_ops_br.cpp) , implemented in cpu_ops_ls.cpp
//mtspr DMAL w/ DMAL_T set : locked cache dma (DMAU/DMAL hold the request)
void l2_dma_trigger();
//mtspr WPAR : gather pipe address
void wpar_write(u32 v);
//mfspr WPAR : address + BNE
u32 wpar_read();

//ear[e] , eciwx/ecowx enable
#define EAR_E 0x80000000
//dsisr bits for dsi
#define DSISR_EAR 0x00100000	//11 eciwx/ecowx w/ ear[e]=0
#define DSISR_STORE 0x02000000	//6 the access was a store

//alignment dsisr , 15-21 opcode bits , 22-26 rd/rs , 27-31 ra (750cl / pem)
//x form (31) : 15-16 <- 29-30 , 17 <- 25 , 18-21 <- 21-24 . d form : 15-16 <- 0 , 17 <- 5 , 18-21 <- 1-4
INLINE u32 ls_align_dsisr(u32 op)
{
	u32 rv;
	if ((op >> 26) == 31)
		rv = (((op >> 1) & 3) << 15) | (((op >> 6) & 1) << 14) | (((op >> 7) & 0xF) << 10);
	else if ((op >> 26) == 4 || (op >> 26) >= 56)
		rv = 0;//psq_* , rt ra only (measured on a wii)
	else
		rv = (((op >> 26) & 1) << 14) | (((op >> 27) & 0xF) << 10);
	return rv | (((op >> 21) & 0x1F) << 5) | ((op >> 16) & 0x1F);
}

//word ops that take an alignment exception when ea isn't word aligned (lmw stmw lwarx stwcx. eciwx ecowx , all
//fp ones , the doubles too)
//true if raised , the handler returns
INLINE bool ls_align4(u32 ea, u32 op)
{
	if (!(ea & 3))
		return false;
	exc_alignment(ea, ls_align_dsisr(op));
	return true;
}

INLINE u32 ls_bswap32(u32 v)
{
	return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
INLINE u16 ls_bswap16(u32 v)
{
	return (u16)(((v >> 8) & 0xFF) | ((v & 0xFF) << 8));
}

//icbi , the dynarec drops the translations of the line (ram only , nothing else is translated from) ; the queued
//maintenance runs (a dcbi before it : the fetch reads what's below)
//(ls_code_inval : w/o the maintenance , a dcbst / dcbf a line must not run the queue each time)
INLINE void ls_code_inval(u32 ea)
{
	u32 pa = mem_ram_pa(ea & ~31u, 32);
	if (pa != 0xFFFFFFFF)
		cpu_code_inval(pa, 32);
}
INLINE void ls_icbi_hook(u32 ea)
{
	gmem_cm_flush();
	ls_code_inval(ea);
}

//raw ps0/ps1 bits w/o going through an f64 value (x87 hosts would quiet snans)
INLINE u64 ls_ps0_bits(u32 r)
{
	u64 v;
	memcpy(&v, &fpr[r].ps0, 8);
	return v;
}
//lfd* , keeps ps1
INLINE void ls_set_ps0_bits(u32 r, u64 v)
{
	memcpy(&fpr[r].ps0, &v, 8);
	fpu_unmark(r, v);
}
//lfs* , ps0 = ps1 = the exact double
INLINE void ls_set_single(u32 r, u32 w)
{
	u64 v = f32_to_f64_bits(w);
	memcpy(&fpr[r].ps0, &v, 8);
	memcpy(&fpr[r].ps1, &v, 8);
	if (f32_isden(w))
		fpu_mark(r, 0, 1), fpu_mark(r, 1, 1);
}
