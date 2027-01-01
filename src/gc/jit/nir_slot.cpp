//guest slots : names , context offsets , load/store (ld_slot/st_slot in irint , the backends use slot_inf().ofs)
#include "nir.h"
#include "gc/gc_context.h"
#include "gc/gekko/regs.h"
#include "gc/gekko/mtag.h"
//cr_pack / cr_unpack only , the register name macros would hit the gc_context member names
#undef gpr
#undef fpr
#undef cr
#undef xer
#undef msr
#undef fpscr
#undef pc
#undef npc
#undef cnt

slot_info slot_inf(u32 s)
{
	slot_info r = { 0, T_NONE, 0 };
	if (s < S_GPR + 32)
	{
		r.ofs = CTX_OFS(gpr) + 4 * (s - S_GPR);
		r.ty = T_I32;
	}
	else if (s < S_PS0 + 32)
	{
		r.ofs = CTX_OFS(fpr) + 16 * (s - S_PS0) + offsetof(fpr_pair, ps0);
		r.ty = T_F64;
	}
	else if (s < S_PS1 + 32)
	{
		r.ofs = CTX_OFS(fpr) + 16 * (s - S_PS1) + offsetof(fpr_pair, ps1);
		r.ty = T_F64;
	}
	else if (s < S_CR + 8)
	{
		r.ofs = CTX_OFS(cr) + 4 * (s - S_CR);
		r.ty = T_CR4;
	}
	else if (s == S_CA)
	{
		r.ofs = CTX_OFS(xer.ca);
		r.ty = T_I1;
	}
	else if (s == S_OV)
	{
		r.ofs = CTX_OFS(xer.ov);
		r.ty = T_I1;
	}
	else if (s == S_SO)
	{
		r.ofs = CTX_OFS(xer.so);
		r.ty = T_I1;
	}
	else if (s == S_LR)
	{
		r.ofs = CTX_OFS(spr_lr);
		r.ty = T_I32;
	}
	else if (s == S_CTR)
	{
		r.ofs = CTX_OFS(spr_ctr);
		r.ty = T_I32;
	}
	else if (s == S_FPSCR)
	{
		r.ofs = CTX_OFS(fpscr);
		r.ty = T_I32;
		r.fl = SL_RO;
	}
	else if (s < S_GQR + 8)
	{
		r.ofs = CTX_OFS(spr_gqr) + 4 * (s - S_GQR);
		r.ty = T_I32;
		r.fl = SL_RO;
	}
	else if (s == S_MSR)
	{
		r.ofs = CTX_OFS(msr);
		r.ty = T_I32;
		r.fl = SL_RO;
	}
	else if (s == S_HID2)
	{
		r.ofs = CTX_OFS(spr_hid2);
		r.ty = T_I32;
		r.fl = SL_RO;
	}
	else if (s == S_XERBC)
	{
		r.ofs = CTX_OFS(xer.byte_count);
		r.ty = T_I8;
	}
#if NGC_AOT_RUN
	else if (s == S_GP)
	{
		r.ofs = CTX_OFS(gp_fill);
		r.ty = T_I32;
	}
	else if (s >= S_MEM && s < S_MEM + S_GUEST_END)
		r.ty = slot_inf(s - S_MEM).ty;
#endif
	else if (s >= S_SYN0 && s < S_SYN_END)
	{
		r.ty = T_ANY;
		r.fl = SL_SYN;
	}
	return r;
}

u64 slot_ld(u32 s)
{
	slot_info i = slot_inf(s);
	u8* p = mem_base + i.ofs;
	switch (i.ty)
	{
	case T_I1:
		return *p & 1;
	case T_I8:
		return *p;
	case T_I32: {
		u32 v;
		memcpy(&v, p, 4);
		return v;
	}
	case T_F64: {
		u64 v;
		memcpy(&v, p, 8);
		return v;
	}
	case T_CR4: {
		u32 w;
		memcpy(&w, p, 4);
		return cr_pack(w);
	}
	}
	verify(false);
	return 0;
}

void slot_st(u32 s, u64 v)
{
	slot_info i = slot_inf(s);
	u8* p = mem_base + i.ofs;
	switch (i.ty)
	{
	case T_I1:
		*p = v & 1;
		return;
	case T_I8:
		*p = (u8)v;
		return;
	case T_I32: {
		u32 w = (u32)v;
		memcpy(p, &w, 4);
		break;
	}
	case T_F64:
		memcpy(p, &v, 8);
		return;
	case T_CR4: {
		u32 w = cr_unpack((u32)v);
		memcpy(p, &w, 4);
		return;
	}
	default:
		verify(false);
		return;
	}
	//mode state (written only by block ending ops , the lifters leave it to interp) : keep the mode tag right
	if (i.fl & SL_RO)
	{
		if (s >= S_GQR && s < S_GQR + 8)
			mtag_gqr_changed();
		else
			mtag_update();
	}
}

static const char* const xnames[] = { "ca", "ov", "so", "lr", "ctr", "fpscr" };

const char* slot_name(u32 s, char* buf)
{
	if (s < S_GPR + 32)
		sprintf(buf, "r%u", s - S_GPR);
	else if (s < S_PS0 + 32)
		sprintf(buf, "f%u.0", s - S_PS0);
	else if (s < S_PS1 + 32)
		sprintf(buf, "f%u.1", s - S_PS1);
	else if (s < S_CR + 8)
		sprintf(buf, "cr%u", s - S_CR);
	else if (s < S_GQR)
		sprintf(buf, "%s", xnames[s - S_CA]);
	else if (s < S_GQR + 8)
		sprintf(buf, "gqr%u", s - S_GQR);
	else if (s == S_MSR)
		sprintf(buf, "msr");
	else if (s == S_HID2)
		sprintf(buf, "hid2");
	else if (s == S_XERBC)
		sprintf(buf, "xerbc");
#if NGC_AOT_RUN
	else if (s == S_GP)
		sprintf(buf, "gp");
	else if (s >= S_MEM && s < S_MEM + S_GUEST_END)
		sprintf(buf, "m."), slot_name(s - S_MEM, buf + 2);
#endif
	else if (s >= S_SYN0 && s < S_SYN_END)
		sprintf(buf, "s%u", s - S_SYN0);
	else
		sprintf(buf, "?%u", s);
	return buf;
}

u32 slot_find(const char* name, u32 len)
{
	char b[16], t[16];
	if (len == 0 || len >= sizeof(t))
		return S_SYN_END;
	memcpy(t, name, len);
	t[len] = 0;
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (strcmp(slot_name(s, b), t) == 0)
			return s;
	if (t[0] == 's' && t[1] >= '0' && t[1] <= '9')
	{
		u32 v = (u32)atoi(t + 1);
		if (v < (u32)(S_SYN_END - S_SYN0))
			return S_SYN0 + v;
	}
	return S_SYN_END;
}
