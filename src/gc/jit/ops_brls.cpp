//evals of the branch / cr / spr / load-store M ops (ops_brls.def) : ev_<op>(r , a , aux) , memory rows call the
//emulator's memory (ReadMem* / WriteMem* , gc/mem/mem.h) , irint has set sched_cyc and ctx pc/npc for them
//(the interpreter's register macros come in w/ cpu_ops_ls.h : no locals named d ra rb rd rs pc lr ctr .. here)
#include "nir.h"
#include "gc/mmio.h"
#include "gc/mem/mem.h"
#include "gc/mem/gpipe.h"
#include "gc/mem/l2cache.h"
#include "gc/gekko/cpu_ops_ls.h"
#include "gc/gekko/timer.h"

//---- loads / stores ----
void ev_ld8(u64* r, const u64* a, u32 aux)
{
	r[0] = ReadMem8((u32)a[0]);
}
void ev_ld16(u64* r, const u64* a, u32 aux)
{
	r[0] = ReadMem16((u32)a[0]);
}
void ev_ld16s(u64* r, const u64* a, u32 aux)
{
	r[0] = (u32)(s32)(s16)ReadMem16((u32)a[0]);
}
void ev_ld32(u64* r, const u64* a, u32 aux)
{
	r[0] = ReadMem32((u32)a[0]);
}
void ev_ld16br(u64* r, const u64* a, u32 aux)
{
	r[0] = ls_bswap16(ReadMem16((u32)a[0]));
}
void ev_ld32br(u64* r, const u64* a, u32 aux)
{
	r[0] = ls_bswap32(ReadMem32((u32)a[0]));
}
void ev_st8(u64* r, const u64* a, u32 aux)
{
	WriteMem8((u32)a[0], (u8)a[1]);
}
void ev_st16(u64* r, const u64* a, u32 aux)
{
	WriteMem16((u32)a[0], (u16)a[1]);
}
void ev_st32(u64* r, const u64* a, u32 aux)
{
	WriteMem32((u32)a[0], (u32)a[1]);
}
void ev_st16br(u64* r, const u64* a, u32 aux)
{
	WriteMem16((u32)a[0], ls_bswap16((u32)a[1]));
}
void ev_st32br(u64* r, const u64* a, u32 aux)
{
	WriteMem32((u32)a[0], ls_bswap32((u32)a[1]));
}

//---- constant ea , not ram ----
void ev_mmio_r8(u64* r, const u64* a, u32 aux)
{
	r[0] = mem_slow_r8(aux);
}
void ev_mmio_r16(u64* r, const u64* a, u32 aux)
{
	r[0] = mem_slow_r16(aux);
}
void ev_mmio_r32(u64* r, const u64* a, u32 aux)
{
	r[0] = mem_slow_r32(aux);
}
void ev_mmio_w8(u64* r, const u64* a, u32 aux)
{
	mem_slow_w8(aux, (u8)a[0]);
}
void ev_mmio_w16(u64* r, const u64* a, u32 aux)
{
	mem_slow_w16(aux, (u16)a[0]);
}
void ev_mmio_w32(u64* r, const u64* a, u32 aux)
{
	mem_slow_w32(aux, (u32)a[0]);
}
//the gather pipe , what the 0xCC008xxx handler does (mmio_trace : through it , it prints)
void ev_gp_w8(u64* r, const u64* a, u32 aux)
{
	if (mmio_trace)
		mem_slow_w8(aux, (u8)a[0]);
	else
		gp_append<u8>((u8)a[0]);
}
void ev_gp_w16(u64* r, const u64* a, u32 aux)
{
	if (mmio_trace)
		mem_slow_w16(aux, (u16)a[0]);
	else
		gp_append<u16>((u16)a[0]);
}
void ev_gp_w32(u64* r, const u64* a, u32 aux)
{
	if (mmio_trace)
		mem_slow_w32(aux, (u32)a[0]);
	else
		gp_append<u32>((u32)a[0]);
}

//---- trapping ----
void ev_al4(u64* r, const u64* a, u32 aux)
{
	ls_align4((u32)a[0], aux);
}

//the reservation granule , physical (cpu_ops_ls.cpp)
static u32 resv_key(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 4);
	return (pa != 0xFFFFFFFF ? pa : ea) & ~31;
}
void ev_lwarx(u64* r, const u64* a, u32 aux)
{
	u32 ea = (u32)a[0];
	if (ls_align4(ea, aux))
		return;
	r[0] = ReadMem32(ea);
	gc_ctx()->resv_addr = resv_key(ea);
	gc_ctx()->resv_valid = 1;
}
void ev_stwcx(u64* r, const u64* a, u32 aux)
{
	u32 ea = (u32)a[0];
	if (ls_align4(ea, aux))
		return;
	gc_context* c = gc_ctx();
	u32 ok = c->resv_valid && c->resv_addr == resv_key(ea);
	if (ok)
		WriteMem32(ea, (u32)a[1]);
	c->resv_valid = 0;
	r[0] = ok;
}
void ev_dcbz(u64* r, const u64* a, u32 aux)
{
	u32 ea = (u32)a[0];
	if ((ea >> 28) == 0xC)
	{
		exc_alignment(ea, ls_align_dsisr(aux));
		return;
	}
	u32 la = ea & ~31;
	u32 pa = mem_ram_pa(la, 32);
	if (pa != 0xFFFFFFFF)
		g_zline(pa);
	else if (l2c_window(la) && l2c_enabled())
		l2c_zero_line(la);
	else
		for (u32 i = 0; i < 32; i += 4)
			WriteMem32(la + i, 0);
}
void ev_icbi(u64* r, const u64* a, u32 aux)
{
	ls_icbi_hook((u32)a[0]);
}

//---- spr / time ----
void ev_rdtime(u64* r, const u64* a, u32 aux)
{
	if (a[0] == 2)
		r[0] = dec_read();
	else
		r[0] = (u32)(tb_read() >> (a[0] ? 32 : 0));
}
void ev_ldspr(u64* r, const u64* a, u32 aux)
{
	r[0] = *spr_ref(aux);
}
void ev_stspr(u64* r, const u64* a, u32 aux)
{
	*spr_ref(aux) = (u32)a[0];
}
void ev_xer_get(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] << 31) | (a[1] << 30) | (a[2] << 29);
}
void ev_xer_bc(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] | (a[1] & XER_BC);
}
void ev_xbit(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] >> (a[1] & 31)) & 1;
}
void ev_xer_bcw(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] & XER_BC;
}

//---- branches , cr ----
void ev_bcond(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] == (a[2] & 1) && a[1] == ((a[2] >> 1) & 1);
}
void ev_brtgt(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] & ~3ull;
}
void ev_crlog(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[2] >> ((a[0] << 1) | a[1])) & 1;
}
void ev_crcat(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] << 4) | a[1];
}
void ev_crfld(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] >> (a[1] & 31)) & 0xF;
}
void ev_str_ins(u64* r, const u64* a, u32 aux)
{
	r[0] = a[0] | ((a[1] & 0xFF) << (a[2] & 31));
}
void ev_str_ext(u64* r, const u64* a, u32 aux)
{
	r[0] = (a[0] >> (a[1] & 31)) & 0xFF;
}
