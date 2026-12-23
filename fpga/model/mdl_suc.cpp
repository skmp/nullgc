//the setup unit's model (mdl_suc.h , docs/fpga/SETUP.md) : the steps and widths of fpga/rtl/su
#include "mdl_suc.h"
#include "gc/gx/setup/rcp.h"

static void put64(u32 o[2], s64 v)
{
	o[0] = (u32)v;
	o[1] = (u32)((u64)v >> 32);
}

struct suc_su
{
	s32 v0[2], b[2];//v0 , the first quad's first pixel center less v0
	s32 ex;
	s32 w[4];
};

//a plane of q (27 bits) . col : 2^-31 slopes for the constant's cut , 32 bit words out
static void plane(const suc_su* t, const s32 q[3], bool col, bool tc, s64 o[3])
{
	const u32 u = MU_SU;
	s32 d1 = q[1] - q[0], d2 = q[2] - q[0];
	s64 acc = (s64)q[0] << 15, r = 0;
	u32 lo = 0;
	for (u32 a = 0; a < 2; a++)
	{
		//slopes : 51 bits (the values +-2^24 , an edge up to 16893 , 1/area under 2^25 >> 15) , colors 34 and 16 more fraction
		//bits ; one shifter : << 5 , then >> ex , a sliver's take 56
		s64 n = mdl_sx((u64)(mul(u, d1, 27, t->w[a * 2], 26) + mul(u, d2, 27, t->w[a * 2 + 1], 26)), 51);
		n = col ? mdl_sx((u64)n << 16, 51) : n;
		s64 f = (n * 32) >> t->ex, s = col ? f >> 16 : f;
		s32 c = t->b[a] + (tc ? 0 : 6);
		//s c : 27 + 27 bits of s and its top 2
		acc += (s64)((u64)mul(u, s & 0x7FFFFFF, -27, c, 16) + ((u64)mul(u, s >> 27 & 0x7FFFFFF, -27, c, 16) << 27) + ((u64)((s >> 54) * c) << 54));
		//what the cut to 2^-1 at v0 takes
		lo += (u32)mul(u, s & 0x3FFF, -14, t->v0[a] & 0x3FFF, -14);
		r += col ? mul(u, f & 0xFFFF, -16, t->v0[a], 16) : 0;
		o[1 + a] = s;
	}
	r = col ? (r + 0xFFFF) >> 16 : 0;
	o[0] = acc - r - ((0 - (lo + (u32)r)) & 0x3FFF);
}

void suc_setup(const suc_draw* d, const suc_prim* p, const u32* const v[3], gx_prim* o)
{
	const u32 u = MU_SU;
	memset(o, 0, sizeof(*o));
	//edge vectors i : 0 v1 -> v2 , 1 v0 -> v1 , 2 v2 -> v0 , y the other way around . edge k is i 0 2 1 , 0 1 2 for area < 0
	s32 x[3], y[3], dx[3], dy[3];
	for (u32 i = 0; i < 3; i++)
		x[i] = (s16)v[i][0], y[i] = (s16)(v[i][0] >> 16);
	dx[0] = x[2] - x[1], dx[1] = x[1] - x[0], dx[2] = x[0] - x[2];
	dy[0] = y[1] - y[2], dy[1] = y[0] - y[1], dy[2] = y[2] - y[0];
	s32 area = (s32)(mul(u, dx[1], 16, dy[2], 16) - mul(u, dx[2], 16, dy[1], 16));
	bool sg = area < 0;
	u32 A = (u32)(sg ? -area : area);
	suc_su s;
	s.ex = 31 - __builtin_clz(A | 1);
	//(the arm culls area 0 : the unit's planes are anything then)
	s64 m = mdl_rcp25((u32)((u64)(A | !A) << 24 >> s.ex), true);
	m = sg ? -m : m;
	for (u32 i = 0; i < 4; i++)
	{
		s32 n = i == 0 ? dy[2] : i == 1   ? dy[1]
		                         : i == 2 ? dx[2]
		                                  : dx[1];
		s.w[i] = (s32)(mul(u, n, 16, m, 26) >> 15);
	}
	s32 rp[2];
	for (u32 a = 0; a < 2; a++)
	{
		u32 b0 = a ? p->y0 : p->x0;
		s.v0[a] = a ? y[0] : x[0];
		s.b[a] = 12 * (s32)((b0 & ~1u) + (u32)(a ? d->ofs_y : d->ofs_x)) + 6 - s.v0[a];
		rp[a] = s.b[a] + (b0 & 1 ? 12 : 0);
	}
	o->x0 = (s32)p->x0, o->y0 = (s32)p->y0, o->x1 = (s32)p->x1, o->y1 = (s32)p->y1;
	s32 e[3];
	for (u32 i = 1; i < 3; i++)
		e[i] = (s32)(mul(u, dx[i], 16, rp[1], 16) + mul(u, dy[i], 16, rp[0], 16));
	e[0] = area - e[1] - e[2];
	for (u32 k = 0; k < 3; k++)
	{
		u32 i = !k || sg ? k : 3 - k;
		s32 f = sg ? -1 : 1, ux = f * dx[i], uy = f * dy[i];
		o->e[k] = f * e[i];
		o->dx[k] = uy * 12;
		o->dy[k] = ux * 12;
		o->bias |= (u32)(uy < 0 || (!uy && ux <= 0)) << k;
	}
	o->st = p->st;
	o->flags = d->ntex | d->ncol << GX_PF_NCOL_SH;
	//z and the coordinates : one product each , c w >> 26 (27 w/ a smaller K)
	s32 q[3], w[3];
	s64 k[3];
	for (u32 i = 0; i < 3; i++)
		q[i] = (s32)(mul(u, v[i][1] & 0x7FFFFFF, 27, 1 << 25, 27) >> 26);
	plane(&s, q, false, false, k);
	put64(o->z.k, k[0]), put64(o->z.sx, k[1]), put64(o->z.sy, k[2]);
	for (u32 c = 0; c < d->ncol; c++)
		for (u32 j = 0; j < 4; j++)
		{
			for (u32 i = 0; i < 3; i++)
				q[i] = v[i][c ? 4 : 2] >> (j * 8) & 0xFF;
			plane(&s, q, true, false, k);
			o->c[c][j].k = (s32)k[0], o->c[c][j].sx = (s32)k[1], o->c[c][j].sy = (s32)k[2];
		}
	u32 tb = d->ncol == 2 ? 6 : 4;
	for (u32 t = 0; t < d->ntex; t++)
	{
		//W of the vertices , by the largest exponent : 25 bits and the sign , a ones' complement
		u32 wi = d->flags & SUC_QO ? tb + d->ntex * 2 + t : 3, em = 0;
		for (u32 i = 0; i < 3; i++)
		{
			u32 x = v[i][wi] >> 23 & 0xFF;
			em = x > em ? x : em;
		}
		for (u32 i = 0; i < 3; i++)
		{
			u32 b = v[i][wi], x = b >> 23 & 0xFF, sh = em - x;
			s32 a = x ? (s32)((b & 0x7FFFFF) | 0x800000) : 0;
			a = b >> 31 ? ~a : a;
			w[i] = (a * 2) >> (sh > 31 ? 31 : sh);
		}
		s32 r[2][3], nz = 0;
		u32 tk[2];
		for (u32 j = 0; j < 2; j++)
		{
			u32 g = 0;
			for (u32 i = 0; i < 3; i++)
			{
				u32 h = v[i][tb + t * 2 + j] >> 28 & 7;
				g = h > g ? h : g;
			}
			for (u32 i = 0; i < 3; i++)
			{
				u32 b = v[i][tb + t * 2 + j], h = b >> 28 & 7;
				s32 c = cuts((s32)b, 27) >> ((g ? g : 1) - (h ? h : 1));
				r[j][i] = (s32)(mul(u, c, 27, w[i], 27) >> (g ? 27 : 26));
				nz |= r[j][i];
			}
			tk[j] = 14 - g + (g == 7);
		}
		bool c = w[0] >> 1 == w[1] >> 1 && w[0] >> 1 == w[2] >> 1 && w[0] >= 0;
		if (c && !nz)
		{
			o->flags |= GX_PF_TC0 << t;
			continue;
		}
		o->tk[0] |= tk[0] << (t * 4);
		o->tk[1] |= tk[1] << (t * 4);
		bool aff = c && w[0] >> 4 == 0x1FFFFF;
		o->flags |= aff ? GX_PF_TCA << t : 0;
		for (u32 j = 0; j < (aff ? 2u : 3u); j++)
		{
			for (u32 i = 0; i < 3; i++)
				q[i] = j < 2 ? r[j][i] : w[i] >> 1;
			plane(&s, q, false, true, k);
			gx_pl* l = &o->t[t][j];
			put64(l->k, k[0]), put64(l->sx, k[1]), put64(l->sy, k[2]);
		}
	}
}

void suc_ref(gx_prim* p)
{
	//gx_prim_setup writes them 0 already : TC0's planes , TCA's q , what the prim doesn't have
	u32 nc = p->flags >> GX_PF_NCOL_SH & 3, nt = p->flags & GX_PF_NTEX;
	for (u32 c = nc; c < 2; c++)
		memset(p->c[c], 0, sizeof(p->c[c]));
	for (u32 t = nt; t < 8; t++)
		memset(p->t[t], 0, sizeof(p->t[t]));
}
