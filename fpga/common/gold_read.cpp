//golden vector reader (gold_read.h)
#include "gold_read.h"
#include <string.h>

static uint32_t le32(const uint8_t* p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool gold_open(gold_file* g, const char* path)
{
	g->f = fopen(path, "rb");
	g->err = false;
	memset(g->hdr, 0, sizeof(g->hdr));
	if (!g->f)
		return false;
	uint8_t h[32];
	if (fread(h, 1, 32, g->f) != 32)
	{
		fclose(g->f);
		g->f = 0;
		return false;
	}
	for (uint32_t i = 0; i < 8; i++)
		g->hdr[i] = le32(h + i * 4);
	if (g->hdr[0] != GV_MAGIC || g->hdr[1] != GV_VERSION)
	{
		g->err = true;
		fclose(g->f);
		g->f = 0;
		return false;
	}
	return true;
}

void gold_open_err(const gold_file* g, const char* prog, const char* path)
{
	if (g->hdr[0] == GV_MAGIC && g->hdr[1] != GV_VERSION)
		printf("%s: %s is version %u , this build reads %u : record it again\n", prog, path, g->hdr[1], GV_VERSION);
	else
		printf("%s: can't read %s\n", prog, path);
}

bool gold_next(gold_file* g, gold_rec* r)
{
	uint8_t h[8];
	size_t k = fread(h, 1, 8, g->f);
	if (k != 8)
	{
		g->err = k != 0;
		return false;
	}
	uint32_t w0 = le32(h);
	r->type = w0 >> 24;
	r->flags = w0 & 0xFFFFFF;
	r->n = le32(h + 4);
	g->raw.resize((size_t)r->n * 4 + 4);
	if (r->n && fread(g->raw.data(), 4, r->n, g->f) != r->n)
	{
		g->err = true;
		return false;
	}
	g->w.resize(r->n + 1);
	for (uint32_t i = 0; i < r->n; i++)
		g->w[i] = le32(g->raw.data() + i * 4);
	r->w = g->w.data();
	r->b = g->raw.data();
	return true;
}

void gold_close(gold_file* g)
{
	if (g->f)
		fclose(g->f);
	g->f = 0;
}

void gold_ddr_write(gold_ddr* d, uint32_t phys, const uint8_t* b, uint32_t n)
{
	for (uint32_t i = 0; i < n;)
	{
		uint32_t a = phys + i, o = a & 4095, k = 4096 - o < n - i ? 4096 - o : n - i;
		std::vector<uint8_t>& p = d->pg[a >> 12];
		if (p.empty())
			p.resize(4096);
		memcpy(p.data() + o, b + i, k);
		i += k;
	}
}

uint32_t gold_ddr_r32(const gold_ddr* d, uint32_t phys)
{
	auto it = d->pg.find(phys >> 12);
	if (it == d->pg.end())
		return 0;
	return le32(it->second.data() + (phys & 4092));
}

bool gold_seg_parse(const uint32_t* cmd, uint32_t n, gold_seg* s)
{
	if (n != 9 || (cmd[0] & ~(GV_SEG_COMPACT << 16)) != GV_CMD_HDR(GV_OP_SEGMENT, 0, 8))
		return false;
	s->compact = (cmd[0] >> 16) & GV_SEG_COMPACT;
	s->prim_base = cmd[1];
	s->prim_size = cmd[2];
	s->state_base = cmd[3];
	s->state_size = cmd[4];
	s->tt = cmd[5];
	s->ntiles = cmd[6] & 0x1FF;
	s->id = cmd[6] >> 16;
	s->zdead = cmd[7] >> 31;
	s->zx0 = cmd[7] & 0x3FF;
	s->zy0 = (cmd[7] >> 10) & 0x3FF;
	s->zx1 = cmd[8] & 0x3FF;
	s->zy1 = (cmd[8] >> 10) & 0x3FF;
	return (s->prim_base & 31) == 0 && (s->state_base & 31) == 0 && (s->tt & 31) == 0 && s->ntiles >= 1 && s->ntiles <= GV_TILES;
}

gold_tile gold_seg_tile(const gold_ddr* d, const gold_seg* s, uint32_t i)
{
	gold_tile t;
	uint32_t a = s->tt + i * 16;
	t.t = gold_ddr_r32(d, a) & 0x1FF;
	t.chunk = gold_ddr_r32(d, a + 4);
	t.n = gold_ddr_r32(d, a + 8);
	return t;
}

bool gold_tile_refs(const gold_ddr* d, const gold_tile* t, std::vector<uint32_t>* out)
{
	out->clear();
	uint32_t c = t->chunk;
	while (out->size() < t->n)
	{
		if (!c || (c & 63))
			return false;
		for (uint32_t k = 0; k < GV_CHUNK_REFS && out->size() < t->n; k++)
			out->push_back(gold_ddr_r32(d, c + k * 4) & 0x0FFFFFFF);
		c = gold_ddr_r32(d, c + 60);
	}
	return t->n > 0;
}

void (*gold_su)(const suc_draw* d, const suc_prim* p, const u32* const v[3], gx_prim* o);

static bool compact_prim(const gold_ddr* d, const gold_seg* s, uint32_t ref, gx_prim* p)
{
	static bool warned;
	if (!gold_su)
	{
		if (!warned)
			printf("gold_read: compact prims , no setup unit linked (gold_su)\n");
		warned = true;
		return false;
	}
	if ((ref & 3) || (uint64_t)ref * 4 + 16 > s->prim_size)
		return false;
	uint32_t w[4], h[2], vw[3][SUC_VMAX];
	for (uint32_t i = 0; i < 4; i++)
		w[i] = gold_ddr_r32(d, s->prim_base + (ref + i) * 4);
	suc_prim c;
	suc_draw g;
	suc_unpack(w, &c);
	if ((uint64_t)c.st * 32 + 32 > s->state_size)
		return false;
	for (uint32_t i = 0; i < 2; i++)
		h[i] = gold_ddr_r32(d, s->state_base + c.st * 32 + 24 + i * 4);
	if (!suc_hdr_get(h, &g))
		return false;
	const u32* v[3];
	uint32_t n = suc_vwords(&g);
	for (uint32_t k = 0; k < 3; k++)
	{
		if ((uint64_t)c.v[k] * 8 + n * 4 > s->prim_size)
			return false;
		for (uint32_t i = 0; i < n; i++)
			vw[k][i] = gold_ddr_r32(d, s->prim_base + c.v[k] * 8 + i * 4);
		v[k] = vw[k];
	}
	gold_su(&g, &c, v, p);
	return true;
}

bool gold_prim(const gold_ddr* d, const gold_seg* s, uint32_t ref, gx_prim* p)
{
	if (s->compact)
		return compact_prim(d, s, ref, p);
	if ((uint64_t)ref * 4 + 21 * 4 > s->prim_size)
		return false;
	uint32_t a = s->prim_base + ref * 4;
	auto w = [&](uint32_t i) { return gold_ddr_r32(d, a + i * 4); };
	memset(p, 0, sizeof(*p));
	p->x0 = (int32_t)(w(0) & 0xFFFF);
	p->y0 = (int32_t)(w(0) >> 16);
	p->x1 = (int32_t)(w(1) & 0xFFFF);
	p->y1 = (int32_t)(w(1) >> 16);
	for (uint32_t k = 0; k < 3; k++)
	{
		p->e[k] = (int32_t)w(2 + k);
		p->dx[k] = (int32_t)w(5 + k);
		p->dy[k] = (int32_t)w(8 + k);
	}
	p->flags = w(11) & 0xFFFFFF;
	p->bias = (w(11) >> 24) & 7;
	p->tk[0] = w(12);
	p->st = w(13);
	p->tk[1] = w(14);
	uint32_t ncol = (p->flags >> GX_PF_NCOL_SH) & 3, ntex = p->flags & GX_PF_NTEX;
	if (ncol > 2 || ntex > 8 || (uint64_t)ref * 4 + (21 + 12 * ncol + 18 * ntex) * 4 > s->prim_size)
		return false;
	uint32_t r[18];
	uint32_t i = 15;
	auto get = [&](void* o, uint32_t n) {
		for (uint32_t k = 0; k < n; k++)
			r[k] = w(i++);
		memcpy(o, r, n * 4);
	};
	get(&p->z, 6);
	for (uint32_t c = 0; c < ncol; c++)
		get(&p->c[c], 12);
	for (uint32_t t = 0; t < ntex; t++)
		get(&p->t[t], 18);
	return true;
}

//group k (GV_*_WORDS words at unit u) into st , false : bad address byte
static bool group(const gold_ddr* d, const gold_seg* s, uint32_t k, uint32_t u, gx_snap* st)
{
	static const uint32_t nw[4] = { GV_PE_WORDS, GV_TEVC_WORDS, GV_TEVK_WORDS, GV_TEX_WORDS };
	if ((uint64_t)u * 32 + nw[k] * 4 > s->state_size)
		return false;
	for (uint32_t i = 0; i < nw[k]; i++)
	{
		uint32_t a = k == 0 ? gv_pe_regs[i] : k == 1   ? gv_tevc_reg(i)
		                                      : k == 2 ? gv_tevk_reg(i)
		                                               : gv_tex_reg(i);
		uint32_t v = gold_ddr_r32(d, s->state_base + u * 32 + i * 4);
		if (v >> 24 != a)
			return false;
		if (a == GV_PAD)
			continue;
		//color regs then konst regs : bit 23 is all the core has to tell them apart
		if (k == 2 && i < 16 && (v >> 23 & 1) != i >> 3)
			return false;
		if (k == 2 && i < 16)
			st->tevreg[i >> 3][i & 7] = v & 0xFFFFFF;
		else
			st->bp[a] = v & 0xFFFFFF;
	}
	return true;
}

const char* gold_state_get(const gold_ddr* d, const gold_seg* s, uint32_t hdr, gold_state* o)
{
	if ((uint64_t)hdr * 32 + 32 > s->state_size)
		return "state header outside the arena";
	uint32_t a = s->state_base + hdr * 32;
	memset(&o->snap, 0, sizeof(o->snap));
	o->isp = gold_ddr_r32(d, a);
	o->wmask = gold_ddr_r32(d, a + 4) & 0xFFFFFF;
	for (uint32_t k = 0; k < 4; k++)
	{
		o->grp[k] = gold_ddr_r32(d, a + 8 + k * 4);
		if (!group(d, s, k, o->grp[k], &o->snap))
			return "bad state group (address byte / konst bit / outside the arena)";
	}
	//BP_TEV_REG (0xE0-0xE7) : the last write is one of the two sets , the tev reads only tevreg
	for (uint32_t i = 0; i < 8; i++)
		o->snap.bp[0xE0 + i] = o->snap.tevreg[0][i];
	if (o->isp != gv_isp_word(o->snap.bp))
		return "ISP word is not what the groups give";
	if (o->wmask != gv_wmask(o->snap.bp[0x43], o->snap.bp[0x41]))
		return "WMASK is not what the groups give";
	return 0;
}

bool gold_bp(const uint32_t* w, const uint8_t* regs, uint32_t n, gx_snap* st)
{
	for (uint32_t i = 0; i < n; i++)
	{
		if (w[i] >> 24 != regs[i])
			return false;
		st->bp[regs[i]] = w[i] & 0xFFFFFF;
	}
	return true;
}

uint32_t gold_ctiles(const gold_rec* r)
{
	return r->n ? r->w[0] : 0;
}

gold_ctile gold_ctile_get(const gold_rec* r, uint32_t i)
{
	const uint32_t* p = r->w + 1 + i * 2049;
	gold_ctile t;
	t.t = p[0] & 0xFFFF;
	t.flags = p[0] >> 16;
	t.c = p + 1;
	t.z = p + 1025;
	return t;
}

const uint32_t* gold_init_tile(const gold_rec* r, uint32_t t)
{
	return r->w + t * 2048;
}

const uint8_t* gold_init_tmem(const gold_rec* r)
{
	return r->b + GV_TILES * 2048 * 4;
}

const uint8_t* gold_init_ring(const gold_rec* r)
{
	return r->b + GV_TILES * 2048 * 4 + (1 << 20);
}

const char* gold_name(uint32_t type)
{
	static const char* n[] = { "?", "INIT", "MEM", "DDR", "CMD", "SEGINFO", "CHECK_TILES", "CHECK_RAM", "CHECK_TMEM", "PEEK",
	                           "POKE", "END" };
	return type <= GV_END ? n[type] : "?";
}
