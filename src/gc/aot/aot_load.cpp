//the executable into guest ram (no apploader , no emulation) , its sections , the cpu state functions are lifted for
#include "aot.h"
#include "gc/gc.h"
#include "gc/gc_context.h"
#include "gc/bootrom/boot.h"
#include "gc/mem/mem.h"
#include "gc/mem/gmem.h"
#include "gc/gekko/bits.h"
#include "gc/gekko/spr.h"
#include "gc/gekko/mtag.h"
#include "gc/di/di.h"

void aot_prog_init(aot_prog& p, aot_config* c)
{
	memset((void*)&p, 0, sizeof(p));
	p.cfg = c;
	p.want = ss_all();
}
void aot_prog_free(aot_prog& p)
{
	if (aot_cur.p == &p)
		aot_cur = {};//(ir of nowhere may still be made : a test's text)
	av_free(p.sect);
	av_free(p.fn);
	av_free(p.blk);
	av_free(p.site);
	av_free(p.jt);
	av_free(p.tgt);
	av_free(p.csite);
	av_free(p.order);
	av_free(p.resume);
	av_free(p.known);
	av_free(p.var);
	av_free(p.acc);
	av_free(p.acl);
	av_free(p.sv);
	av_free(p.pw);
	av_free(p.gst);
	av_free(p.nm);
	av_free(p.nms);
	av_free(p.hno);
	av_free(p.conv);
	av_free(p.hs);
}

const aot_sect* aot_sect_at(const aot_prog& p, u32 a)
{
	//(a dol's small data lies in the bss range : the file's sections first , they come first)
	for (u32 i = 0; i < p.sect.n; i++)
		if (a - p.sect[i].addr < p.sect[i].size)
			return &p.sect[i];
	return 0;
}

struct dsrc
{
	FILE* f;
	u64 ofs;//of the dol on the disc
	u64 len;
};
static bool d_read(const dsrc& s, u32 ofs, void* to, u32 n)
{
	if (s.f)
		return (u64)ofs + n <= s.len && fseek(s.f, ofs, SEEK_SET) == 0 && fread(to, 1, n, s.f) == n;
	return di_disc_read(s.ofs + ofs, to, n);
}
static bool load(aot_prog& p, const dsrc& s, char* err, u32 errcap)
{
	u8 h[DOL_HDR_SIZE];
	if (!d_read(s, 0, h, sizeof(h)))
	{
		snprintf(err, errcap, "no executable header");
		return false;
	}
	u32 bss = boot_be32(&h[DOL_BSS]), bsz = boot_be32(&h[DOL_BSS_SIZE]);
	u32 bpa = mem_ram_pa(bss, 1);
	if (bsz && (bpa == 0xFFFFFFFF || bsz > RAM_SIZE - bpa))
	{
		snprintf(err, errcap, "the bss isn't in ram");
		return false;
	}
	if (bsz)
		g_fill(bpa, 0, bsz);
	for (u32 i = 0; i < 18; i++)
	{
		u32 o = boot_be32(&h[DOL_OFS + i * 4]), a = boot_be32(&h[DOL_ADDR + i * 4]), n = boot_be32(&h[DOL_SIZE + i * 4]);
		if (!n)
			continue;
		u32 pa = mem_ram_pa(a, 1);
		u8* t = pa == 0xFFFFFFFF || n > RAM_SIZE - pa ? 0 : (u8*)malloc(n);
		bool ok = t && d_read(s, o, t, n);
		if (ok)
			g_copy_in(pa, t, n);
		free(t);
		if (!ok)
		{
			snprintf(err, errcap, "section %u is bad", i);
			return false;
		}
		aot_sect& x = av_add(p.sect);
		x.addr = a;
		x.size = n;
		x.kind = i < 7 ? AX_TEXT : AX_DATA;
	}
	if (bsz)
	{
		aot_sect& x = av_add(p.sect);
		x.addr = bss;
		x.size = bsz;
		x.kind = AX_BSS;
	}
	p.entry = boot_be32(&h[DOL_ENTRY]);
	const aot_sect* e = aot_sect_at(p, p.entry);
	if (!e || e->kind != AX_TEXT || (p.entry & 3))
	{
		snprintf(err, errcap, "the entry isn't in a text section");
		return false;
	}
	return true;
}

bool aot_load(aot_prog& p, const char* dol, const char* disc, char* err, u32 errcap)
{
	dsrc s = { 0, 0, 0 };
	if (dol)
	{
		s.f = fopen(dol, "rb");
		if (!s.f)
		{
			snprintf(err, errcap, "can't read %s", dol);
			return false;
		}
		fseek(s.f, 0, SEEK_END);
		s.len = (u64)ftell(s.f);
	}
	else
	{
		u8 h[GCM_HDR_SIZE];
		if (!disc || !(di_disc_present() || di_insert(disc)) || !di_disc_read(0, h, sizeof(h)) || boot_be32(&h[OSG_DISC_MAGIC]) != GCM_MAGIC)
		{
			snprintf(err, errcap, "no disc image");
			return false;
		}
		s.ofs = boot_be32(&h[GCM_DOL_OFS]);
	}
	gmem_ipl_begin();
	bool ok = load(p, s, err, errcap);
	gmem_ipl_end();
	if (s.f)
		fclose(s.f);
	if (!ok)
		return false;
	gc_reset_cpu(p.entry);
	boot_cpu_state();
	//what the start up code turns on before anything else (AOT.md : every function is lifted for the mode games run in)
	gc_context* c = gc_ctx();
	c->msr |= MSR_FP | MSR_IR | MSR_DR;
	c->msr &= ~MSR_PR;
	HID2 |= 0xA0000000;//lsqe , pse
	c->fpscr = 0;
	mtag_update();
	p.mtag = c->mtag & ~MT_QID;
	for (u32 i = 0; i < 8; i++)
		p.gqr_boot |= (u8)((GQR(i) == 0) << i);
	return true;
}
