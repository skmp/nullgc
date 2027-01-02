#pragma once
//a segment's tile lists as triangles , whatever its prims are (COMMANDS.md 5.4.1 , 5.4.2) : for each tile , in order , their box , state
//(what the groups say , not where they are) and vertices , every word of them , in the order the core takes them . two streams that
//draw the same are the same here , wherever their segments end . what a core of the new kind stops at is counted (bad) , and what the
//encoder promises for the released one (5.4.2 , a stream for another core)
#include "types.h"
#include "gc/gx/setup/compact.h"
#include <map>
#include <vector>
#include <stdarg.h>

struct rc_seg
{
	bool recs;
	std::vector<u32> prim, state, list;//list : the tile table , the chunks behind it
	u32 lb, nt;
	u32 nprim, nref;//SEGINFO's
};
//(the states of both streams)
typedef std::map<std::vector<u32>, u32> rc_states;
struct rc_tiles
{
	std::vector<u32> t[GV_TILES];//a triangle : words , box x 2 , state , the vertices
	std::vector<u32> at[GV_TILES];//where each starts
	rc_states* st;
	u64 segs, tris, refs, words, chunks;
	u64 kind[3];//triangles in tiles : of prims , strip records , list records
	u64 part;//references w/ less than 8 bits
	u64 twice;//.. to the record of the one before
	u64 vtx, miss;//vertices the core asks for , not in its 16 (crl_su_vc)
	u32 top;//the last place
	u32 bad;
	char why[160];
};
static void rc_open(rc_tiles* o, rc_states* st)
{
	*o = rc_tiles();
	o->st = st;
}
static bool rc_bad(rc_tiles* o, const char* f, ...)
{
	if (!o->bad++)
	{
		va_list a;
		va_start(a, f);
		vsnprintf(o->why, sizeof(o->why), f, a);
		va_end(a);
	}
	return false;
}
//sc : the scissors that can be in a header , 0 : any
static bool rc_add(rc_tiles* o, const rc_seg* s, const std::vector<std::vector<u32>>* sc = 0)
{
	static const u32 gw[4] = { GV_PE_WORDS, GV_TEVC_WORDS, GV_TEVK_WORDS, GV_TEX_WORDS };
	std::map<u32, u32> ids;
	u32 vc[16], vn = 0;
	for (u32& v : vc)
		v = ~0u;
	o->segs++;
	o->words += s->prim.size();
	u32 nr = 0;
	for (u32 e = 0; e < s->nt; e++)
	{
		const u32* te = &s->list[e * 4];
		const u32 t = te[0], n = te[2];
		if (t >= GV_TILES || !n || (e && t <= te[-4]))
			return rc_bad(o, "tile table %u", e);
		u32 c = (te[1] - s->lb) / 4, last = ~0u;
		for (u32 i = 0; i < n; i++)
		{
			if (i && i % GV_CHUNK_REFS == 0)
				c = (s->list[c + 15] - s->lb) / 4;
			o->chunks += i % GV_CHUNK_REFS == 0;
			if (c & 15 || c + 16 > s->list.size())
				return rc_bad(o, "tile %u : chunk of reference %u", t, i);
			const u32 r = s->list[c + i % GV_CHUNK_REFS];
			nr++;
			o->refs++;
			if (r & ~(s->recs ? GV_REF_MASK : 0xFFFFFFCu) || (s->recs && !(r & GV_REF_TRIS)))
				return rc_bad(o, "tile %u : reference %08X", t, r);
			const u32 at = s->recs ? (r >> GV_REF_AT_SH & GV_REF_AT) * 4 : r;
			const bool l = s->recs && r & GV_REF_LIST;
			o->top = at > o->top ? at : o->top;
			if (at + (l ? GV_REC_LIST_WORDS : 4) > s->prim.size())
				return rc_bad(o, "tile %u : reference %08X past the prims", t, r);
			const u32* w = &s->prim[at];
			const u32 k = w[1] >> 30;
			if (k && (!s->recs || k == 3))
				return rc_bad(o, "tile %u : reference %08X : kind %u", t, r, k);
			if (s->recs && (l != (k == 1) || (!k && (r & GV_REF_TRIS) != 1)))
				return rc_bad(o, "tile %u : reference %08X isn't its record's (%u)", t, r, k);
			if (w[1] >> 23 & 127 || (k == 2 && (w[0] & ~255u || w[1] & 255 || w[3] >> 10)) || (k == 1 && (w[0] >> 21 || w[1] & 255)))
				return rc_bad(o, "tile %u : reference %08X : bits that are 0", t, r);
			//the state
			const u32 h = suc_rec_st(w) * 8;
			if (h + 8 > s->state.size())
				return rc_bad(o, "tile %u : reference %08X : state %u", t, r, h);
			u32 hw[8], sb[4] = {};
			memcpy(hw, &s->state[h], 32);
			if (s->recs)
			{
				suc_sc_get(hw, sb);
				static const u32 none[4] = {};
				suc_sc_put(none, hw);
				bool ok = !sc;
				for (u32 j = 0; sc && j < sc->size(); j++)
					ok = ok || !memcmp((*sc)[j].data(), sb, 16);
				if (!ok || sb[0] > sb[2] || sb[1] > sb[3] || sb[2] >= GX_EFB_W || sb[3] >= GX_EFB_H)
					return rc_bad(o, "state %u : scissor %u %u %u %u", h, sb[0], sb[1], sb[2], sb[3]);
				if (k && sb[3] < 32)
					return rc_bad(o, "tile %u : reference %08X : a record w/ the scissor's end at %u", t, r, sb[3]);
			}
			u32& id = ids[h];
			if (!id)
			{
				std::vector<u32> a = { hw[0], hw[1], hw[6], hw[7] };
				for (u32 g = 0; g < 4; g++)
				{
					const u32 q = hw[2 + g] * 8;
					if (q + gw[g] > s->state.size())
						return rc_bad(o, "state %u : group %u", h, g);
					a.insert(a.end(), &s->state[q], &s->state[q] + gw[g]);
					//(where a map that isn't preloaded has its cache in tmem doesn't count , gx_draw_state)
					if (g == 3)
						for (u32 i = 0; i < gw[3]; i++)
						{
							u32& x = a[a.size() - gw[3] + i];
							const u32 r = x >> 24, k = r & 0xDC;
							if (k != 0x8C && k != 0x90)
								continue;
							const u32 i1 = k == 0x8C ? r : r - 4;
							bool pre = false;
							for (u32 j = 0; j < gw[3]; j++)
								pre = pre || (s->state[q + j] >> 24 == i1 && s->state[q + j] >> 21 & 1);
							x &= pre ? ~0u : ~0x7FFFu;
						}
				}
				id = o->st->insert({ a, (u32)o->st->size() + 1 }).first->second;
			}
			suc_draw d;
			if (!suc_hdr_get(hw + 6, &d))
				return rc_bad(o, "state %u : counts", h);
			const u32 vw = suc_vwords(&d);
			if (k)
			{
				o->part += (r & GV_REF_TRIS) != GV_REF_TRIS;
				o->twice += last == r >> GV_REF_AT_SH;
				last = r >> GV_REF_AT_SH;
			}
			for (u32 m = s->recs ? r & GV_REF_TRIS : 1; m; m &= m - 1)
			{
				u32 v[3], b[4], xy[3];
				suc_prim p;
				if (k)
				{
					if (!suc_rec_tri(w, vw, (u32)__builtin_ctz(m), v))
						return rc_bad(o, "tile %u : reference %08X : a vertex past 16 MB", t, r);
				}
				else
				{
					suc_unpack(w, &p);
					memcpy(v, p.v, sizeof(v));
				}
				for (u32 j = 0; j < 3; j++)
				{
					if (v[j] * 2 + vw > s->prim.size())
						return rc_bad(o, "tile %u : reference %08X : a vertex past the prims", t, r);
					xy[j] = s->prim[v[j] * 2];
					bool hit = false;
					for (u32 q : vc)
						hit = hit || q == v[j];
					o->vtx++;
					if (!hit)
					{
						o->miss++;
						vc[vn++ & 15] = v[j];
					}
				}
				if (!k)
					b[0] = p.x0, b[1] = p.y0, b[2] = p.x1, b[3] = p.y1;
				else if (!suc_rec_box(xy, &d, sb, b))
					return rc_bad(o, "tile %u : reference %08X : triangle %u is empty", t, r, __builtin_ctz(m));
				const u32 tx = t % GV_TILES_X, ty = t / GV_TILES_X;
				if (b[0] / 32 > tx || b[2] / 32 < tx || b[1] / 32 > ty || b[3] / 32 < ty)
					return rc_bad(o, "tile %u : reference %08X : triangle %u isn't in it", t, r, __builtin_ctz(m));
				o->tris++;
				o->kind[k == 2 ? 1 : k ? 2
				                       : 0]++;
				std::vector<u32>& a = o->t[t];
				o->at[t].push_back((u32)a.size());
				a.insert(a.end(), { vw, b[0] | b[1] << 16, b[2] | b[3] << 16, id });
				for (u32 j : v)
					a.insert(a.end(), &s->prim[j * 2], &s->prim[j * 2] + vw);
			}
		}
	}
	if (nr != s->nref)
		return rc_bad(o, "%u references , SEGINFO %u", nr, s->nref);
	return true;
}
//the same triangles in the same order in each tile
static bool rc_same(const rc_tiles* a, const rc_tiles* b, char why[160])
{
	for (u32 t = 0; t < GV_TILES; t++)
	{
		if (a->t[t] == b->t[t])
			continue;
		const u32 na = (u32)a->at[t].size(), nb = (u32)b->at[t].size();
		for (u32 i = 0; i < na && i < nb; i++)
		{
			const u32 *x = &a->t[t][a->at[t][i]], *y = &b->t[t][b->at[t][i]];
			for (u32 j = 0; j < 4 + 3 * x[0]; j++)
				if (x[j] != y[j])
				{
					snprintf(why, 160, "tile %u triangle %u of %u , %u : word %u : %08X , %08X", t, i, na, nb, j, x[j], y[j]);
					return false;
				}
		}
		snprintf(why, 160, "tile %u : %u , %u triangles", t, na, nb);
		return false;
	}
	why[0] = 0;
	return true;
}
