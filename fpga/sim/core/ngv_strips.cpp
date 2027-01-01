//ngv_strips in.ngv out.ngv [max] : a golden vector of compact prims (COMMANDS.md 5.4.1) for a core w/ STRIPS (crl_cp_rec.sv) : up to 8
//prims in a row of one state w/ vertices in strips' places to a strip record , else w/ all within 256 places to a list record
//(max 1 : no lists) , the others stay ; a ref's place and its bits ; the states' scissors from their prims' boxes . a prim whose box
//isn't what its vertices and the scissor give (multisampling's) stays . the new records are behind the arena's prims ; every
//check in the file stays , so what the core draws must be the same
#include "gold_read.h"
#include <algorithm>
#include <map>

struct nprim
{
	u32 at, st;//word offset
	suc_prim p;
	s32 b[4];//its box w/o a scissor
	bool own;//its box is what the core would make
	u32 ref, bit;
};
static s32 fd12(s32 v)
{
	return v >= 0 ? v / 12 : -((11 - v) / 12);
}

int main(int argc, char** argv)
{
	gold_file g;
	if (argc < 3 || !gold_open(&g, argv[1]))
	{
		printf("usage: ngv_strips in.ngv out.ngv [max]\n");
		return 2;
	}
	const u32 kinds = argc > 3 ? (u32)atoi(argv[3]) : 2;
	FILE* o = fopen(argv[2], "wb");
	if (!o)
		return 2;
	fwrite(g.hdr, 4, 8, o);
	gold_ddr d;
	gold_rec r;
	u64 n_p = 0, n_r[3] = {}, n_ref = 0, n_new = 0, n_seg = 0;
	u32 more = 0;//records
	auto put = [&](u32 a, const u32* w, u32 n) {
		more++;
		const u32 h[4] = { (u32)GV_DDR << 24, 2 + n, a, n * 4 };
		fwrite(h, 4, 4, o);
		fwrite(w, 4, n, o);
	};
	while (gold_next(&g, &r))
	{
		std::vector<u32> w(r.w, r.w + r.n);
		if (r.type == GV_SEGINFO && r.n >= 2)
			w[1] |= GV_SI_RECS;
		gold_seg s;
		if (r.type == GV_DDR)
			gold_ddr_write(&d, w[0], r.b + 8, w[1]);
		if (r.type == GV_CMD && w[0] >> 24 == GV_OP_SEGMENT && gold_seg_parse(w.data(), r.n, &s, r.recs))
		{
			if (!s.compact || s.recs)
			{
				printf("ngv_strips: %s\n", s.recs ? "it has them already" : "prim records");
				return 1;
			}
			n_seg++;
			auto rd = [&](u32 a) { return gold_ddr_r32(&d, a); };
			//the prims the lists have , in the arena's order
			std::map<u32, nprim> pm;
			std::vector<std::vector<u32>> tl(s.ntiles);
			for (u32 i = 0; i < s.ntiles; i++)
			{
				gold_tile t = gold_seg_tile(&d, &s, i);
				if (!gold_tile_refs(&d, &s, &t, &tl[i]))
					return printf("ngv_strips: a bad list\n"), 1;
				for (u32 a : tl[i])
					pm[a].at = a;
			}
			struct dst
			{
				suc_draw d;
				u32 sc[4];
				bool any = false;
			};
			std::map<u32, dst> sm;
			std::vector<nprim*> pl;
			for (auto& e : pm)
			{
				nprim& p = e.second;
				u32 q[4], h[2];
				for (u32 i = 0; i < 4; i++)
					q[i] = rd(s.prim_base + (p.at + i) * 4);
				suc_unpack(q, &p.p);
				p.st = p.p.st;
				dst& x = sm[p.st];
				if (!x.any)
				{
					h[0] = rd(s.state_base + p.st * 32 + 24), h[1] = rd(s.state_base + p.st * 32 + 28);
					suc_hdr_get(h, &x.d);
					x.any = true;
					x.sc[0] = x.sc[1] = 0, x.sc[2] = 639, x.sc[3] = 527;
				}
				s32 c[2][3];
				for (u32 j = 0; j < 3; j++)
				{
					const u32 v = rd(s.prim_base + p.p.v[j] * 8);
					c[0][j] = (s16)v, c[1][j] = (s16)(v >> 16);
				}
				for (u32 a = 0; a < 2; a++)
				{
					const s32 of = a ? x.d.ofs_y : x.d.ofs_x;
					p.b[a] = fd12(std::min({ c[a][0], c[a][1], c[a][2] }) + 5) - of;
					p.b[2 + a] = fd12(std::max({ c[a][0], c[a][1], c[a][2] }) - 6) - of;
				}
				//a side that isn't the vertices' is the scissor's
				const u32 bx[4] = { p.p.x0, p.p.y0, p.p.x1, p.p.y1 };
				for (u32 k = 0; k < 4; k++)
					if ((s32)bx[k] != p.b[k])
						x.sc[k] = bx[k];
				pl.push_back(&p);
			}
			for (nprim* p : pl)
			{
				const u32 bx[4] = { p->p.x0, p->p.y0, p->p.x1, p->p.y1 };
				p->own = true;
				for (u32 k = 0; k < 4; k++)
				{
					const s32 c = (s32)sm[p->st].sc[k];
					p->own &= (k < 2 ? std::max(p->b[k], c) : std::min(p->b[k], c)) == (s32)bx[k];
				}
				p->ref = GV_REF_PRIM(p->at) & ~GV_REF_TRIS, p->bit = 0;
			}
			n_p += pl.size();
			//the records
			std::vector<u32> nw;
			const u32 at0 = (s.prim_size + 15) / 16 * 4;
			for (size_t i = 0; i < pl.size();)
			{
				const u32 vs = suc_vwords(&sm[pl[i]->st].d) / 2;
				//as long a strip as there is : v0 , v1 , then one more each
				size_t n = 0;
				u32 A = std::min(pl[i]->p.v[0], pl[i]->p.v[1]), bb = 0, fl = 0;
				auto vat = [&](u32 q) { return q < 2 ? A + q * vs : bb + (q - 2) * vs; };
				bb = pl[i]->p.v[2];
				while (n < 8 && i + n < pl.size() && pl[i + n]->own && pl[i + n]->st == pl[i]->st)
				{
					const suc_prim& p = pl[i + n]->p;
					const u32 k = (u32)n;
					const bool f = p.v[0] == vat(k + 1) && p.v[1] == vat(k);
					if (p.v[2] != vat(k + 2) || (!f && (p.v[0] != vat(k) || p.v[1] != vat(k + 1))))
						break;
					fl |= (u32)f << k;
					n++;
				}
				size_t m = 0;
				u32 lo = ~0u, hi = 0;
				while (kinds == 2 && m < 8 && i + m < pl.size() && pl[i + m]->own && pl[i + m]->st == pl[i]->st)
				{
					const suc_prim& p = pl[i + m]->p;
					const u32 l = std::min({ lo, p.v[0], p.v[1], p.v[2] }), h = std::max({ hi, p.v[0], p.v[1], p.v[2] });
					if ((h - l) / vs > 255 || (p.v[0] - l) % vs || (p.v[1] - l) % vs || (p.v[2] - l) % vs || (m && (lo - l) % vs))
						break;
					lo = l, hi = h;
					m++;
				}
				const u32 at = at0 + (u32)nw.size(), st = pl[i]->st;
				u32 ty = n >= 2 && n >= m ? 1 : m >= 2 ? 2
				                                       : 0;
				if (n == 1 && kinds == 1)
					ty = 1;
				size_t c = ty == 1 ? n : ty == 2 ? m
				                                 : 1;
				u32 q[GV_REC_LIST_WORDS];
				if (ty == 1)
					suc_strip_pack(fl, st, A, bb, q);
				if (ty == 2)
				{
					u8 ix[24] = {};
					for (u32 k = 0; k < m * 3; k++)
						ix[k] = (u8)((pl[i + k / 3]->p.v[k % 3] - lo) / vs);
					suc_list_pack(lo, st, ix, q);
				}
				if (ty)
					nw.insert(nw.end(), q, q + (ty == 1 ? GV_REC_STRIP_WORDS : GV_REC_LIST_WORDS));
				for (size_t k = 0; k < c && ty; k++)
				{
					//(the header's reading of it , and its box)
					const suc_prim& p = pl[i + k]->p;
					u32 v[3], xy[3], b[4];
					const dst& x = sm[st];
					bool ok = suc_rec_st(q) == st && suc_rec_tri(q, vs * 2, (u32)k, v) && !memcmp(v, p.v, 12);
					for (u32 a = 0; a < 3; a++)
						xy[a] = rd(s.prim_base + p.v[a] * 8);
					ok = ok && suc_rec_box(xy, &x.d, x.sc, b) && b[0] == p.x0 && b[1] == p.y0 && b[2] == p.x1 && b[3] == p.y1;
					if (!ok)
						return printf("ngv_strips: a record isn't its prims\n"), 1;
				}
				for (size_t k = 0; k < c && ty; k++)
					pl[i + k]->ref = at / 4 << GV_REF_AT_SH | (ty == 2 ? GV_REF_LIST : 0), pl[i + k]->bit = (u32)k;
				n_r[ty]++;
				i += c;
			}
			if (!nw.empty())
			{
				put(s.prim_base + at0 * 4, nw.data(), (u32)nw.size());
				w[2] = (at0 + (u32)nw.size()) * 4;
			}
			for (auto& e : sm)
			{
				const u32 a = s.state_base + e.first * 32, *c = e.second.sc;
				u32 h[8], sc[4];
				for (u32 i = 0; i < 8; i++)
					h[i] = rd(a + i * 4);
				suc_sc_put(c, h);
				suc_sc_get(h, sc);
				if (memcmp(c, sc, 16))
					return printf("ngv_strips: a scissor of more than 10 bits\n"), 1;
				put(a + 20, h + 5, 3);
			}
			//the lists , in the chunks they had
			for (u32 i = 0; i < s.ntiles; i++)
			{
				std::vector<u32> q;
				u32 last = 0;
				for (u32 a : tl[i])
				{
					const nprim& p = pm[a];
					n_ref++;
					if (!q.empty() && (q.back() & ~GV_REF_TRIS) == p.ref && p.bit > last)
						q.back() |= 1u << p.bit;
					else
						q.push_back(p.ref | 1u << p.bit);
					last = p.bit;
				}
				n_new += q.size();
				gold_tile t = gold_seg_tile(&d, &s, i);
				for (u32 k = 0, c = t.chunk; k < q.size(); k += 15, c = rd(c + 60))
					put(c, &q[k], (u32)std::min<size_t>(15, q.size() - k));
				const u32 n = (u32)q.size();
				put(s.tt + i * 16 + 8, &n, 1);
			}
		}
		if (r.type == GV_END && r.n >= GV_END_N)
			w[GV_END_RECORDS] += more, w[GV_END_REFS] = (u32)n_new;
		const u32 h[2] = { r.type << 24 | r.flags, r.n };
		fwrite(h, 4, 2, o);
		fwrite(w.data(), 4, r.n, o);
	}
	fclose(o);
	printf("ngv_strips: %llu segments , %llu prims -> %llu prims , %llu strips , %llu lists ; %llu refs -> %llu\n", (unsigned long long)n_seg, (unsigned long long)n_p, (unsigned long long)n_r[0],
	       (unsigned long long)n_r[1], (unsigned long long)n_r[2], (unsigned long long)n_ref, (unsigned long long)n_new);
	return g.err;
}
