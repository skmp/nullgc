#include "cpu_ops_ls.h"
#include "gc/mem/l2cache.h"
#include "gc/mem/gpipe.h"
#include "gc/gx/gx.h"
#include "gc/gx/gx_note.h"

//--fp fast : icfi only looks at what was written back (jit/rt.h) , here too
bool rt_icfi_lazy();

//update forms : ea = (ra) + d / (ra) + (rb) , then ra = ea
//invalid forms (ra=0 , or ra=rd for loads) are boundedly undefined (pem) , we run them as written :
//ea uses gpr[0] when ra=0 , and ra gets ea after rd is loaded , so ra=rd ends up holding ea
#define ea_d (ra0 + d)
#define ea_x (ra0 + rb)
#define ea_ud (ra + d)
#define ea_ux (ra + rb)

//lwarx/stwcx. reservation , one 32 byte granule
#define resv_addr (gc_ctx()->resv_addr)
#define resv_valid (gc_ctx()->resv_valid)

#define sr (gc_ctx()->sr)

//integer loads
//lwz 1 0 0 0 0 0 D A d
cpu_op(lwz)
{
	rd = ReadMem32(ea_d);
}

//lwzu 1 0 0 0 0 1 D A d
cpu_op(lwzu)
{
	u32 ea = ea_ud;
	rd = ReadMem32(ea);
	ra = ea;
}

//lwzx 0 1 1 1 1 1 D A B 0 0 0 0 0 1 0 1 1 1 0
cpu_op(lwzx)
{
	rd = ReadMem32(ea_x);
}

//lwzux 0 1 1 1 1 1 D A B 0 0 0 0 1 1 0 1 1 1 0
cpu_op(lwzux)
{
	u32 ea = ea_ux;
	rd = ReadMem32(ea);
	ra = ea;
}

//lbz 1 0 0 0 1 0 D A d
cpu_op(lbz)
{
	rd = ReadMem8(ea_d);
}

//lbzu 1 0 0 0 1 1 D A d
cpu_op(lbzu)
{
	u32 ea = ea_ud;
	rd = ReadMem8(ea);
	ra = ea;
}

//lbzx 0 1 1 1 1 1 D A B 0 0 0 1 0 1 0 1 1 1 0
cpu_op(lbzx)
{
	rd = ReadMem8(ea_x);
}

//lbzux 0 1 1 1 1 1 D A B 0 0 0 1 1 1 0 1 1 1 0
cpu_op(lbzux)
{
	u32 ea = ea_ux;
	rd = ReadMem8(ea);
	ra = ea;
}

//lhz 1 0 1 0 0 0 D A d
cpu_op(lhz)
{
	rd = ReadMem16(ea_d);
}

//lhzu 1 0 1 0 0 1 D A d
cpu_op(lhzu)
{
	u32 ea = ea_ud;
	rd = ReadMem16(ea);
	ra = ea;
}

//lhzx 0 1 1 1 1 1 D A B 0 1 0 0 0 1 0 1 1 1 0
cpu_op(lhzx)
{
	rd = ReadMem16(ea_x);
}

//lhzux 0 1 1 1 1 1 D A B 0 1 0 0 1 1 0 1 1 1 0
cpu_op(lhzux)
{
	u32 ea = ea_ux;
	rd = ReadMem16(ea);
	ra = ea;
}

//lha 1 0 1 0 1 0 D A d
cpu_op(lha)
{
	rd = (u32)(s32)(s16)ReadMem16(ea_d);
}

//lhau 1 0 1 0 1 1 D A d
cpu_op(lhau)
{
	u32 ea = ea_ud;
	rd = (u32)(s32)(s16)ReadMem16(ea);
	ra = ea;
}

//lhax 0 1 1 1 1 1 D A B 0 1 0 1 0 1 0 1 1 1 0
cpu_op(lhax)
{
	rd = (u32)(s32)(s16)ReadMem16(ea_x);
}

//lhaux 0 1 1 1 1 1 D A B 0 1 0 1 1 1 0 1 1 1 0
cpu_op(lhaux)
{
	u32 ea = ea_ux;
	rd = (u32)(s32)(s16)ReadMem16(ea);
	ra = ea;
}

//byte reversed
//lwbrx 0 1 1 1 1 1 D A B 1 0 0 0 0 1 0 1 1 0 0
cpu_op(lwbrx)
{
	rd = ls_bswap32(ReadMem32(ea_x));
}

//lhbrx 0 1 1 1 1 1 D A B 1 1 0 0 0 1 0 1 1 0 0
cpu_op(lhbrx)
{
	rd = ls_bswap16(ReadMem16(ea_x));
}

//stwbrx 0 1 1 1 1 1 S A B 1 0 1 0 0 1 0 1 1 0 0
cpu_op(stwbrx)
{
	WriteMem32(ea_x, ls_bswap32(rs));
}

//sthbrx 0 1 1 1 1 1 S A B 1 1 1 0 0 1 0 1 1 0 0
cpu_op(sthbrx)
{
	WriteMem16(ea_x, ls_bswap16(rs));
}

//integer stores
//stw 1 0 0 1 0 0 S A d
cpu_op(stw)
{
	WriteMem32(ea_d, rs);
}

//stwu 1 0 0 1 0 1 S A d
cpu_op(stwu)
{
	u32 ea = ea_ud;
	WriteMem32(ea, rs);
	ra = ea;
}

//stwx 0 1 1 1 1 1 S A B 0 0 1 0 0 1 0 1 1 1 0
cpu_op(stwx)
{
	WriteMem32(ea_x, rs);
}

//stwux 0 1 1 1 1 1 S A B 0 0 1 0 1 1 0 1 1 1 0
cpu_op(stwux)
{
	u32 ea = ea_ux;
	WriteMem32(ea, rs);
	ra = ea;
}

//stb 1 0 0 1 1 0 S A d
cpu_op(stb)
{
	WriteMem8(ea_d, (u8)rs);
}

//stbu 1 0 0 1 1 1 S A d
cpu_op(stbu)
{
	u32 ea = ea_ud;
	WriteMem8(ea, (u8)rs);
	ra = ea;
}

//stbx 0 1 1 1 1 1 S A B 0 0 1 1 0 1 0 1 1 1 0
cpu_op(stbx)
{
	WriteMem8(ea_x, (u8)rs);
}

//stbux 0 1 1 1 1 1 S A B 0 0 1 1 1 1 0 1 1 1 0
cpu_op(stbux)
{
	u32 ea = ea_ux;
	WriteMem8(ea, (u8)rs);
	ra = ea;
}

//sth 1 0 1 1 0 0 S A d
cpu_op(sth)
{
	WriteMem16(ea_d, (u16)rs);
}

//sthu 1 0 1 1 0 1 S A d
cpu_op(sthu)
{
	u32 ea = ea_ud;
	WriteMem16(ea, (u16)rs);
	ra = ea;
}

//sthx 0 1 1 1 1 1 S A B 0 1 1 0 0 1 0 1 1 1 0
cpu_op(sthx)
{
	WriteMem16(ea_x, (u16)rs);
}

//sthux 0 1 1 1 1 1 S A B 0 1 1 0 1 1 0 1 1 1 0
cpu_op(sthux)
{
	u32 ea = ea_ux;
	WriteMem16(ea, (u16)rs);
	ra = ea;
}

//multiple , ea must be word aligned (alignment exception , 750cl)
//ra in rd..31 is invalid , ea is computed first so it just gets overwritten
//lmw 1 0 1 1 1 0 D A d
cpu_op(lmw)
{
	u32 ea = ea_d;
	if (ls_align4(ea, op))
		return;
	for (u32 r = ofD; r < 32; r++, ea += 4)
		gpr[r] = ReadMem32(ea);
}

//stmw 1 0 1 1 1 1 S A d
cpu_op(stmw)
{
	u32 ea = ea_d;
	if (ls_align4(ea, op))
		return;
	for (u32 r = ofS; r < 32; r++, ea += 4)
		WriteMem32(ea, gpr[r]);
}

//string , n bytes from rd up (wrapping r31 -> r0) , high byte first , the last reg is 0 padded
static INLINE void ls_lsw(u32 ea, u32 n, u32 r)
{
	u32 sh = 0;
	r--;
	while (n--)
	{
		if (sh == 0)
		{
			r = (r + 1) & 31;
			gpr[r] = 0;
		}
		gpr[r] |= (u32)ReadMem8(ea++) << (24 - sh);
		sh = (sh + 8) & 31;
	}
}
static INLINE void ls_stsw(u32 ea, u32 n, u32 r)
{
	u32 sh = 0;
	r--;
	while (n--)
	{
		if (sh == 0)
			r = (r + 1) & 31;
		WriteMem8(ea++, (u8)(gpr[r] >> (24 - sh)));
		sh = (sh + 8) & 31;
	}
}

//lswi 0 1 1 1 1 1 D A NB 1 0 0 1 0 1 0 1 0 1 0
cpu_op(lswi)
{
	u32 nb = ofB;
	ls_lsw(ra0, nb ? nb : 32, ofD);
}

//lswx 0 1 1 1 1 1 D A B 1 0 0 0 0 1 0 1 0 1 0
//n = xer[bc] , 0 leaves rd as is
cpu_op(lswx)
{
	ls_lsw(ea_x, xer.byte_count & XER_BC, ofD);
}

//stswi 0 1 1 1 1 1 S A NB 1 0 1 1 0 1 0 1 0 1 0
cpu_op(stswi)
{
	u32 nb = ofB;
	ls_stsw(ra0, nb ? nb : 32, ofS);
}

//stswx 0 1 1 1 1 1 S A B 1 0 1 0 0 1 0 1 0 1 0
cpu_op(stswx)
{
	ls_stsw(ea_x, xer.byte_count & XER_BC, ofS);
}

//reservation , no other bus masters yet so only stwcx. clears it
//stwcx. stores if a reservation exists for the same 32 byte granule , physical (ram mirrors match)
static INLINE u32 resv_key(u32 ea)
{
	u32 pa = mem_ram_pa(ea, 4);
	return (pa != 0xFFFFFFFF ? pa : ea) & ~31;
}

//lwarx 0 1 1 1 1 1 D A B 0 0 0 0 0 1 0 1 0 0 0
cpu_op(lwarx)
{
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	rd = ReadMem32(ea);
	resv_addr = resv_key(ea);
	resv_valid = 1;
}

//stwcx. 0 1 1 1 1 1 S A B 0 0 1 0 0 1 0 1 1 0 1
cpu_op(stwcx_dot)
{
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	u32 ok = resv_valid && resv_addr == resv_key(ea);
	if (ok)
		WriteMem32(ea, rs);
	resv_valid = 0;
	//cr0 = 0 0 n so
	cr_set_field(0, (ok << 1) | xer.so);
}

//external control , ear[e]=0 -> dsi , else a plain word access (no external devices on the gc)
//eciwx 0 1 1 1 1 1 D A B 0 1 0 0 1 1 0 1 1 0 0
cpu_op(eciwx)
{
	u32 ea = ea_x;
	if (!(spr[SPR_EAR] & EAR_E))
	{
		exc_dsi(ea, DSISR_EAR);
		return;
	}
	if (ls_align4(ea, op))
		return;
	rd = ReadMem32(ea);
}

//ecowx 0 1 1 1 1 1 S A B 0 1 1 0 1 1 0 1 1 0 0
cpu_op(ecowx)
{
	u32 ea = ea_x;
	if (!(spr[SPR_EAR] & EAR_E))
	{
		exc_dsi(ea, DSISR_EAR | DSISR_STORE);
		return;
	}
	if (ls_align4(ea, op))
		return;
	WriteMem32(ea, rs);
}

//fp loads , lfs* : exact f32 -> f64 , ps1 = ps0 (gekko) . lfd* : raw 64 bits into ps0
//all fp ones need a word aligned ea , a double that crosses a line or page is fine (hw)
//lfs 1 1 0 0 0 0 D A d
cpu_op(lfs)
{
	if (fp_check())
		return;
	u32 ea = ea_d;
	if (ls_align4(ea, op))
		return;
	ls_set_single(ofD, ReadMem32(ea));
}

//lfsu 1 1 0 0 0 1 D A d
cpu_op(lfsu)
{
	if (fp_check())
		return;
	u32 ea = ea_ud;
	if (ls_align4(ea, op))
		return;
	ls_set_single(ofD, ReadMem32(ea));
	ra = ea;
}

//lfsx 0 1 1 1 1 1 D A B 1 0 0 0 0 1 0 1 1 1 0
cpu_op(lfsx)
{
	if (fp_check())
		return;
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	ls_set_single(ofD, ReadMem32(ea));
}

//lfsux 0 1 1 1 1 1 D A B 1 0 0 0 1 1 0 1 1 1 0
cpu_op(lfsux)
{
	if (fp_check())
		return;
	u32 ea = ea_ux;
	if (ls_align4(ea, op))
		return;
	ls_set_single(ofD, ReadMem32(ea));
	ra = ea;
}

//lfd 1 1 0 0 1 0 D A d
cpu_op(lfd)
{
	if (fp_check())
		return;
	u32 ea = ea_d;
	if (ls_align4(ea, op))
		return;
	ls_set_ps0_bits(ofD, ReadMem64(ea));
}

//lfdu 1 1 0 0 1 1 D A d
cpu_op(lfdu)
{
	if (fp_check())
		return;
	u32 ea = ea_ud;
	if (ls_align4(ea, op))
		return;
	ls_set_ps0_bits(ofD, ReadMem64(ea));
	ra = ea;
}

//lfdx 0 1 1 1 1 1 D A B 1 0 0 1 0 1 0 1 1 1 0
cpu_op(lfdx)
{
	if (fp_check())
		return;
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	ls_set_ps0_bits(ofD, ReadMem64(ea));
}

//lfdux 0 1 1 1 1 1 D A B 1 0 0 1 1 1 0 1 1 1 0
cpu_op(lfdux)
{
	if (fp_check())
		return;
	u32 ea = ea_ux;
	if (ls_align4(ea, op))
		return;
	ls_set_ps0_bits(ofD, ReadMem64(ea));
	ra = ea;
}

//fp stores , stfs* : ps0 -> f32 per the pem store algorithm (no rounding) . stfd* : raw 64 bits of ps0
//stfs 1 1 0 1 0 0 S A d
cpu_op(stfs)
{
	if (fp_check())
		return;
	u32 ea = ea_d;
	if (ls_align4(ea, op))
		return;
	WriteMem32(ea, f64_bits_to_f32(ls_ps0_bits(ofS)));
}

//stfsu 1 1 0 1 0 1 S A d
cpu_op(stfsu)
{
	if (fp_check())
		return;
	u32 ea = ea_ud;
	if (ls_align4(ea, op))
		return;
	WriteMem32(ea, f64_bits_to_f32(ls_ps0_bits(ofS)));
	ra = ea;
}

//stfsx 0 1 1 1 1 1 S A B 1 0 1 0 0 1 0 1 1 1 0
cpu_op(stfsx)
{
	if (fp_check())
		return;
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	WriteMem32(ea, f64_bits_to_f32(ls_ps0_bits(ofS)));
}

//stfsux 0 1 1 1 1 1 S A B 1 0 1 0 1 1 0 1 1 1 0
cpu_op(stfsux)
{
	if (fp_check())
		return;
	u32 ea = ea_ux;
	if (ls_align4(ea, op))
		return;
	WriteMem32(ea, f64_bits_to_f32(ls_ps0_bits(ofS)));
	ra = ea;
}

//stfd 1 1 0 1 1 0 S A d
cpu_op(stfd)
{
	if (fp_check())
		return;
	u32 ea = ea_d;
	if (ls_align4(ea, op))
		return;
	WriteMem64(ea, ls_ps0_bits(ofS));
}

//stfdu 1 1 0 1 1 1 S A d
cpu_op(stfdu)
{
	if (fp_check())
		return;
	u32 ea = ea_ud;
	if (ls_align4(ea, op))
		return;
	WriteMem64(ea, ls_ps0_bits(ofS));
	ra = ea;
}

//stfdx 0 1 1 1 1 1 S A B 1 0 1 1 0 1 0 1 1 1 0
cpu_op(stfdx)
{
	if (fp_check())
		return;
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	WriteMem64(ea, ls_ps0_bits(ofS));
}

//stfdux 0 1 1 1 1 1 S A B 1 0 1 1 1 1 0 1 1 1 0
cpu_op(stfdux)
{
	if (fp_check())
		return;
	u32 ea = ea_ux;
	if (ls_align4(ea, op))
		return;
	WriteMem64(ea, ls_ps0_bits(ofS));
	ra = ea;
}

//stfiwx 0 1 1 1 1 1 S A B 1 1 1 1 0 1 0 1 1 1 0
//low word of ps0 as is
cpu_op(stfiwx)
{
	if (fp_check())
		return;
	u32 ea = ea_x;
	if (ls_align4(ea, op))
		return;
	WriteMem32(ea, (u32)ls_ps0_bits(ofS));
}

//cache ops , no cache model : ram is always coherent , but w/ two views of it (gmem.h , the clipper's window) dcbst
//dcbf dcbi queue the host's maintenance , sync runs it
//dcbz 0 1 1 1 1 1 0 0 0 0 0 A B 1 1 1 1 1 1 0 1 1 0 0
//zeroes the 32 byte line , 0xC (cache inhibited bat) -> alignment exception (750cl)
cpu_op(dcbz)
{
	u32 ea = ea_x;
	if ((ea >> 28) == 0xC)
	{
		exc_alignment(ea, ls_align_dsisr(op));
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

//dcbz_l 0 0 0 1 0 0 00000 A B 1 1 1 1 1 1 0 1 1 0 0
//zeroes a locked cache line , hid2[lce]=0 -> illegal
//we only model the 0xE000 window , a line outside it would be a locked line shadowing that address ,
//locked lines are never cast out so ram is left alone (warned once , the line itself is not modeled)
cpu_op(dcbz_l)
{
	if (!l2c_enabled())
	{
		cpu_invalid_op("dcbz_l (hid2[lce]=0)", op);
		return;
	}
	u32 la = ea_x & ~31;
	if (l2c_window(la))
	{
		l2c_zero_line(la);
		return;
	}
	static bool warned;
	if (!warned)
	{
		warned = true;
		EMUWARN("dcbz_l 0x%08X outside the 0xE0000000 window , ignored", la);
	}
}

//dcbst 0 1 1 1 1 1 0 0 0 0 0 A B 0 0 0 0 1 1 0 1 1 0 0
cpu_op(dcbst)
{
	if (rt_icfi_lazy())
		ls_code_inval(ea_x);
	if (gmem_cm_fn)
		gmem_cm_ea(ea_x, GMEM_CM_CLEAN);
}

//dcbf 0 1 1 1 1 1 0 0 0 0 0 A B 0 0 0 1 0 1 0 1 1 0 0
cpu_op(dcbf)
{
	if (rt_icfi_lazy())
		ls_code_inval(ea_x);
	if (gmem_cm_fn)
		gmem_cm_ea(ea_x, GMEM_CM_FLUSH);
}

//dcbtst 0 1 1 1 1 1 0 0 0 0 0 A B 0 0 1 1 1 1 0 1 1 0 0
cpu_op(dcbtst)
{
}

//dcbt 0 1 1 1 1 1 0 0 0 0 0 A B 0 1 0 0 0 1 0 1 1 0 0
cpu_op(dcbt)
{
}

//dcbi 0 1 1 1 1 1 0 0 0 0 0 A B 0 1 1 1 0 1 0 1 1 0 0
//supervisor , would drop dirty data , ram is never stale here (but the host's lines of the cached view are)
//w/ two views it runs right away (never left in the queue : fastmem doesn't look at it , a store after the dcbi would be
//dropped w/ the line , a load read the old one) . a call into the kernel a line is slow : the usual loop (dcbi ; addi rX ,
//rX , 32 ; bdnz) does all its lines at the first , the others are done then (dcbi_run : the next one)
static struct
{
	u32 at, ea, n;
} dcbi_run;

static u32 dcbi_lines(u32 op, u32 pa)
{
	u32 cpa = mem_ram_pa(pc, 12), n = ctr;
	if (cpa == 0xFFFFFFFF || !n || n > (RAM_SIZE - pa) >> 5)
		return 1;
	u32 a = (op >> 16) & 31, b = (op >> 11) & 31, i = g_r32(cpa + 4), x = (i >> 21) & 31;
	//addi x , x , 32 , x one of the ea's (once) ; bdnz -8 (either hint)
	if ((i & 0xFC00FFFF) != 0x38000020 || ((i >> 16) & 31) != x || !x || a == b || (x != a && x != b))
		return 1;
	return (g_r32(cpa + 8) & ~0x00200000u) == 0x4200FFF8 ? n : 1;
}

cpu_op(dcbi)
{
	if (priv_check())
		return;
	if (!gmem_cm_fn)
		return;
	u32 ea = ea_x & ~31, pa = mem_ram_pa(ea, 32);
	if (pa == 0xFFFFFFFF)
		return;
	if (dcbi_run.n && dcbi_run.at == pc && dcbi_run.ea == ea && dcbi_run.n == ctr)
	{
		dcbi_run.ea += 32;
		dcbi_run.n--;
		return;
	}
	u32 n = dcbi_lines(op, pa);
	gmem_cm_add(pa, n * 32, GMEM_CM_INV);
	gmem_cm_flush();
	dcbi_run = { pc, ea + 32, n - 1 };
}

//icbi 0 1 1 1 1 1 0 0 0 0 0 A B 1 1 1 1 0 1 0 1 1 0 0
cpu_op(icbi)
{
	ls_icbi_hook(ea_x);
}

//eieio 0 1 1 1 1 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 1 0 1 0 1 0 1 1 0 0
cpu_op(eieio)
{
}

//isync 0 1 0 0 1 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 1 0 1 1 0 0
cpu_op(isync)
{
}

//sync 0 1 1 1 1 1 0 0 0 L L 0 0 0 0 0 0 0 0 0 0 1 0 0 1 0 1 0 1 1 0 0
//l (later isas' lwsync/ptesync) is ignored , sdl2's spinlock issues lwsync on gc . the queued maintenance runs
cpu_op(sync)
{
	gmem_cm_flush();
}

//segment registers , supervisor , stored only (no translation in phase 2)
//mtsr 0 1 1 1 1 1 S 0 SR 0 0 0 0 0 0 0 1 1 0 1 0 0 1 0 0
cpu_op(mtsr)
{
	if (priv_check())
		return;
	sr[(op >> 16) & 0xF] = rs;
}

//mtsrin 0 1 1 1 1 1 S 0 0 0 0 0 B 0 0 1 1 1 1 0 0 1 0 0
cpu_op(mtsrin)
{
	if (priv_check())
		return;
	sr[rb >> 28] = rs;
}

//mfsr 0 1 1 1 1 1 D 0 SR 0 0 0 0 0 1 0 0 1 0 1 0 0 1 1 0
cpu_op(mfsr)
{
	if (priv_check())
		return;
	rd = sr[(op >> 16) & 0xF];
}

//mfsrin 0 1 1 1 1 1 D 0 0 0 0 0 B 1 0 1 0 0 1 0 0 1 1 0
cpu_op(mfsrin)
{
	if (priv_check())
		return;
	rd = sr[rb >> 28];
}

//tlbie 0 1 1 1 1 1 0 0 0 0 0 0 0 0 0 0 B 0 1 0 0 1 1 0 0 1 0 0
cpu_op(tlbie)
{
	if (priv_check())
		return;
}

//tlbsync 0 1 1 1 1 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 1 0 0 0 1 1 0 1 1 0 0
cpu_op(tlbsync)
{
	if (priv_check())
		return;
}

//mtspr/mfspr hooks (cpu_ops_ls.h)
//locked cache dma , done at once so dmaql stays 0 and t/f read back clear
void l2_dma_trigger()
{
	l2c_dma(DMAU, DMAL);
	DMAL &= ~(DMAL_T | DMAL_F);
}

//wpar , a new address drops what the gather pipe holds (sw must wait for bne=0 before moving it)
//w/o gathering the partial burst is the pi's and stays
void wpar_write(u32 v)
{
	gp_settle();
	if (gp_gather_on() && gc_ctx()->gp_fill)
	{
		if (gx_note_unsent())
		{
			gx_park();
			gx_note_reset();
			gx_unpark();
		}
		gc_ctx()->gp_fill = 0;
	}
	WPAR = v & WPAR_GB_ADDR;
}

//bne : full bursts not yet on the bus , never here (each goes out at once)
//a partial burst does not set it , libogc spins on bne=0 w/ a partial burst left before moving wpar
u32 wpar_read()
{
	return WPAR;
}
