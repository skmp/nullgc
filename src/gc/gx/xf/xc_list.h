#pragma once
//lists (triangles , quads) : most of their vertices are there twice or more , mostly a few places back . the same bytes in the
//stream are the same vertex , so they're looked for before anything is done w/ them (xc_find) and only the distinct ones go to
//the window , the triangles have places in it (xq.ix) . the table is direct mapped by a few bits of the position as it is in
//the stream , or by its index ; a vertex that lost its entry to another one is transformed again , no more

#define XQ_TAB 256//places in the table
#define XQ_MIN 16//vertices of a draw it's done for (xf_piece_raw)
static struct
{
	const u8* s[XQ_N + 4];//the stream's vertices : the kept ones , then the new ones
	alignas(256) u8 ix[XQ_N + 16];//each one's place in the window (xq_ix) , xc_find9 counts w/ the pointer's low byte
	alignas(16) u32 code[XQ_N + 16], xy[XQ_N + 16];//in the triangles' order , for the tests
	bool cz;//code is all 0
	bool kid;//the kept ones have a number
	u32 rest;//of the window's notes
	alignas(16) u32 id[XQ_N + 16];//the guest's numbers (gx_note.h) , if all of the window's have one
	alignas(16) u8 t[XQ_TAB];//the last place w/ these bits
} xq;

//what the bits are taken from
enum
{
	XQ_F3,//three words
	XQ_W2,//4 - 8 bytes
	XQ_B,//2 , 3 bytes
	XQ_I8,
	XQ_I16,
	XQ_K_N
};
static INLINE u32 xq_ror(u32 v, u32 n)
{
	return v >> n | v << (32 - n);
}
//the rest of two vertices of W words (0 : sz bytes , any) whose first words are the same , they end at a and b
template<u32 W>
static INLINE bool xq_same(const u8* a, const u8* b, u32 sz)
{
	if (!W)
		return xc_same(a, b, sz);
	for (u32 i = 2; i <= W; i++)
		if (xc_u32(a - i * 4) != xc_u32(b - i * 4))
			return false;
	return true;
}

//the distinct ones of the n in xq.s to the window , how many . K : where the position is , W : words a vertex or 0 , psz : the
//position's bytes
template<u32 K, u32 W>
static __attribute__((noinline)) u32 xc_find(u32 n, u32 sz, u32 psz)
{
	const u8* const* s = xq.s;
	const u8** o = xw.s;
	u8 *t = xq.t, *ix = xq.ix;
	const u32 of = xc_pofs, sh = 32 - (psz & 3) * 8;
	const s32 pf = -(s32)(W ? W * 4 : sz) * 6;//the stream comes from the other core
	for (u32 i = 0; i < XQ_TAB; i += 16)
		vst1q_u8(t + i, vdupq_n_u8(0));
	//(an empty entry is vertex 0 , a real one : no other mark needed)
	u32 m = 0;
	o[0] = s[0];
	for (u32 i = 0; i < n; i++)
	{
		const u8* p = s[i];
		__builtin_prefetch(p + pf);
		const u8* q = p - of;
		u32 k;
		//(xors of the bits as they are , the words turned a bit so that x = y or a 0 isn't the same place for all : the ones
		//that leave most apart in a game's lists and in grids of whole numbers , of a few hundred tried)
		if (K == XQ_F3)
		{
			k = xc_u32(q - 4) ^ xq_ror(xc_u32(q - 8), 2) ^ xq_ror(xc_u32(q - 12), 23);
			k = (k ^ k >> 14) >> 15;
		}
		else if (K == XQ_I8)
			k = q[-1];
		else if (K == XQ_I16)
			k = xc_u16(q - 2);
		else if (K == XQ_W2)
		{
			k = xc_u32(q - 4) ^ xq_ror(xc_u32(q - psz), 25);
			k = (k ^ k >> 12) >> 9;
		}
		else
		{
			k = xc_u32(q - 4) >> sh;
			k ^= k >> 7 ^ k >> 12;
		}
		u8* e = &t[k % XQ_TAB];
		u32 c = *e;
		const u8* r = o[c];
		if ((W && xc_u32(p - 4) != xc_u32(r - 4)) || !xq_same<W>(p, r, sz) || !m)
		{
			o[m] = p;
			*e = (u8)m;
			c = m++;
		}
		ix[i] = (u8)c;
	}
	return m;
}
#ifdef __arm__
//xc_find<XQ_F3 , 9> w/o a branch on what's found , half of them went the wrong way : a key of all 9 words , two vertices at once ,
//the places by it , then the 36 bytes of the ones that have another's key . when one of these isn't the same after all , all of it
//by the other one
static __attribute__((noinline)) u32 xc_find9(u32 nn, u32 sz, u32 psz)
{
	alignas(16) static u32 key[XQ_N + 4];
	static u32 ko[XQ_N + 4];//each place's
	static u8 l[XQ_N + 4];//the ones found
	const u8** s = xq.s;
	const u8** o = xw.s;
	u8 *t = xq.t, *ix = xq.ix;
	for (u32 i = 0; i < XQ_TAB; i += 16)
		vst1q_u8(t + i, vdupq_n_u8(0));
	{
		//(an odd one's other half : vertex 0)
		const u8* const k = s[nn];
		s[nn] = s[0];
		const u8* const* p = s;
		u32* w = key;
		s32 n = (s32)nn;
		asm volatile("vdup.32 d30, %[c]\n"
		             "1:\n"
		             "ldr r4, [%[p]], #4\n ldr r5, [%[p]], #4\n pld [r4, #-252]\n pld [r5, #-252]\n"
		             "sub r4, r4, #36\n sub r5, r5, #36\n vld1.32 {d0-d3}, [r4]!\n subs %[n], %[n], #2\n vld1.32 {d4-d7}, [r5]!\n"
		             "vshr.u32 q8, q0, #9\n vld1.32 {d24[0]}, [r4]\n vshr.u32 q9, q2, #9\n vld1.32 {d24[1]}, [r5]\n"
		             "vsli.32 q8, q0, #23\n vsli.32 q9, q2, #23\n veor q8, q8, q1\n veor q9, q9, q3\n vswp d17, d18\n"
		             "vshr.u32 q10, q9, #13\n vsli.32 q10, q9, #19\n veor q8, q8, q10\n vtrn.32 d16, d17\n"
		             "vshr.u32 d18, d17, #20\n vsli.32 d18, d17, #12\n veor d16, d16, d24\n veor d16, d16, d18\n"
		             "vmul.i32 d16, d16, d30\n vst1.32 {d16}, [%[w] :64]!\n"
		             "bgt 1b\n"
		             : [p] "+&r"(p), [w] "+&r"(w), [n] "+&r"(n)
		             : [c] "r"(0x9E3779B1u)
		             : "r4", "r5", "cc", "memory", "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q12", "q15");
		s[nn] = k;
	}
	u8* e = l;
	u32 m = 0;
	ko[0] = ~key[0];
	{
		const u32* d = key;
		const u8* const* p = s;
		u8* x = ix;
		asm volatile("1:\n"
		             "ldr r4, [%[d]], #4\n ldr r5, [%[s]], #4\n lsr r6, r4, #24\n ldrb r7, [%[t], r6]\n"
		             "str r5, [%[o], %[m], lsl #2]\n ldr r8, [%[k], r7, lsl #2]\n str r4, [%[k], %[m], lsl #2]\n"
		             "cmp r8, r4\n strb %[x], [%[l]]\n addeq %[l], %[l], #1\n movne r7, %[m]\n addne %[m], %[m], #1\n"
		             "strb r7, [%[x]], #1\n strb r7, [%[t], r6]\n cmp %[x], %[n]\n"
		             "bne 1b\n"
		             : [d] "+&r"(d), [s] "+&r"(p), [x] "+&r"(x), [l] "+&r"(e), [m] "+&r"(m)
		             : [o] "r"(o), [k] "r"(ko), [t] "r"(t), [n] "r"(ix + nn)
		             : "r4", "r5", "r6", "r7", "r8", "cc", "memory");
	}
	if (e == l)
		return m;
	*e = e[-1];
	const u8* q = l;
	u32 bad;
	asm volatile("vmov.i32 q15, #0\n"
	             "1:\n"
	             "ldrb r4, [%[q]], #1\n ldrb r5, [%[q]], #1\n ldrb r6, [%[x], r4]\n ldrb r7, [%[x], r5]\n"
	             "ldr r4, [%[s], r4, lsl #2]\n ldr r5, [%[s], r5, lsl #2]\n ldr r6, [%[o], r6, lsl #2]\n ldr r7, [%[o], r7, lsl #2]\n"
	             "sub r4, r4, #36\n sub r5, r5, #36\n vld1.32 {d0-d3}, [r4]!\n sub r6, r6, #36\n vld1.32 {d4-d7}, [r5]!\n"
	             "sub r7, r7, #36\n vld1.32 {d16-d19}, [r6]!\n vld1.32 {d20-d23}, [r7]!\n"
	             "veor q0, q0, q8\n vld1.32 {d24[0]}, [r4]\n veor q1, q1, q9\n vld1.32 {d25[0]}, [r6]\n"
	             "veor q2, q2, q10\n vld1.32 {d24[1]}, [r5]\n veor q3, q3, q11\n vld1.32 {d25[1]}, [r7]\n"
	             "vorr q0, q0, q1\n vorr q2, q2, q3\n veor d24, d24, d25\n vorr q0, q0, q2\n vorr d30, d30, d24\n"
	             "vorr q15, q15, q0\n cmp %[q], %[e]\n"
	             "bcc 1b\n"
	             "vorr d30, d30, d31\n vpmax.u32 d30, d30, d30\n vmov.32 %[b], d30[0]\n"
	             : [q] "+&r"(q), [b] "=&r"(bad)
	             : [x] "r"(ix), [s] "r"(s), [o] "r"(o), [e] "r"(e)
	             : "r4", "r5", "r6", "r7", "cc", "memory", "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q15");
	return __builtin_expect(!bad, 1) ? m : xc_find<XQ_F3, 9>(nn, sz, psz);
}
#endif
typedef u32 xc_find_fn(u32 n, u32 sz, u32 psz);
static xc_find_fn* const xt_find[] = { xc_find<0, 0>, xc_find<1, 0>, xc_find<2, 0>, xc_find<3, 0>, xc_find<4, 0>,
#ifdef __arm__
                                       xc_find9 };
#else
                                       xc_find<0, 9> };
#endif

//the same w/ the guest's numbers (xq.id , gx_note.h) : the bytes aren't looked at , but for what the numbers don't say (xq.rest)
static __attribute__((noinline)) u32 xc_findn(u32 n, u32 sz)
{
	static u32 no[XC_SLOTS];//each place's number
	u8 *t = xq.t, *ix = xq.ix;
	const u8* const* s = xq.s;
	const u8** o = xw.s;
	const u32* d = xq.id;
	for (u32 i = 0; i < XQ_TAB; i += 16)
		vst1q_u8(t + i, vdupq_n_u8(0));
	no[0] = d[0];
	o[0] = s[0];
	u32 m = 1;
	ix[0] = 0;
	t[d[0] % XQ_TAB] = 0;
	const u32 rest = xq.rest;
#ifdef __arm__
	if (!rest && n > 1)
	{
		//(the new ones' bytes are wanted soon , they come from the other core)
		const u32* dp = d + 1;
		const u8* const* sp = s + 1;
		u8* x = ix + 1;
		asm volatile("1:\n"
		             "ldr r4, [%[d]], #4\n ldr r5, [%[s]], #4\n uxtb r6, r4\n ldrb r7, [%[t], r6]\n"
		             "str r5, [%[o], %[m], lsl #2]\n ldr r8, [%[no], r7, lsl #2]\n str r4, [%[no], %[m], lsl #2]\n"
		             "cmp r8, r4\n movne r7, %[m]\n addne %[m], %[m], #1\n"
		             "strb r7, [%[x]], #1\n strb r7, [%[t], r6]\n pld [r5, #-36]\n"
		             "cmp %[x], %[e]\n"
		             "bne 1b\n"
		             : [d] "+&r"(dp), [s] "+&r"(sp), [x] "+&r"(x), [m] "+&r"(m)
		             : [o] "r"(o), [no] "r"(no), [t] "r"(t), [e] "r"(ix + n)
		             : "r4", "r5", "r6", "r7", "r8", "cc", "memory");
		return m;
	}
#endif
	for (u32 i = 1; i < n; i++)
	{
		const u32 v = d[i];
		const u8* p = s[i];
		u32 c = t[v % XQ_TAB];
		bool eq = no[c] == v;
		if (rest && eq)
			for (u32 r = rest; r && eq; r &= r - 1)
			{
				//(the last of them may be a part of a word : what is before it in the stream is the same then)
				const u32 b = (u32)__builtin_ctz(r) * 4 + 4, e = b < sz ? b : sz;
				eq = xc_u32(p - e) == xc_u32(o[c] - e);
			}
		c = eq ? c : m;
		o[m] = p;
		no[m] = v;
		t[v % XQ_TAB] = (u8)c;
		ix[i] = (u8)c;
		m += !eq;
	}
	return m;
}

//codes and x y of n vertices in the triangles' order
static __attribute__((noinline)) void xc_gather(u32 n)
{
	const u32* v = xw.xy;
	u32* o = xq.xy;
	for (;;)
	{
		for (const u8 *i = xq.ix, *e = i + n; i < e; i += 4, o += 4)
		{
			u32 a = v[i[0]], b = v[i[1]], c = v[i[2]], f = v[i[3]];
			o[0] = a;
			o[1] = b;
			o[2] = c;
			o[3] = f;
		}
		if (v == xw.code || (!xc_coded && xq.cz))
			break;
		//(the codes are 0 , mostly)
		xq.cz = !xc_coded;
		if (xq.cz)
		{
			memset(xq.code, 0, sizeof(xq.code));
			break;
		}
		v = xw.code;
		o = xq.code;
	}
}

//a window's prims w/o one for the clipper (xc_emit) : which of the triangles are drawn , their vertices , a place for each of
//these , then the words . no branch that depends on a vertex , nearly none on a triangle
template<u32 T>
XC_FN xc_emitl(u32 nv)
{
	if (__builtin_expect(xk.nc != 0, 0))
	{
		for (u32 i = 0; i < nv; i += 4)
			vst1q_u32(&xw.at[i], vdupq_n_u32(XC_NONE));
		xq_ix = xq.ix;
		xq_nv = nv;
		xc_emit<(T | XT_LIST)>(0, 0);
		return;
	}
	const u32 np = xk.nd, nt = xk.n;
	if (!np || !xc_begun())
		return;
	u32 rm = np * GX_TILES;
	if (rm > xs->cl)
		rm = xc_refs(0, (nt + 3) / 4);
	static u8 l[XC_TRI + 4];
	alignas(16) static u8 on[XC_SLOTS + 16];
	const u8 *k = (const u8*)xk.k, *ix = xq.ix;
	u32 o, nr = 0, *w = xc_open_run(np, nv, rm, &o), *p = w;
	const bool all = np == nt;
	for (u32 i = 0; i < nv; i += 16)
		vst1q_u8(on + i, vdupq_n_u8(all));
	for (u32 i = 0, n = 0; i < nt; i++)
	{
		l[n] = (u8)i;
		n += k[i];
	}
	for (u32 i = 0; i < np && !all; i++)
	{
		u32 a, b, c;
		xc_ix<T>(0, l[i], 0, &a, &b, &c);
		on[ix[a]] = on[ix[b]] = on[ix[c]] = 1;
	}
	{
		const u32 vb = xe.vb, vs = xe.vw / 2;
		u32 at = xe.at, n = 0;
		u8* q = xe.o;
		if (x1_whole)
		{
			for (u32 i = 0; i < nv; i++)
			{
				const u32 u = 0u - on[i];
				xe.s[n] = xw.s[i];
				xw.at[i] = at;
				n -= u;
				at += vs & u;
			}
			q += n * vb;
			nv = 0;
		}
		for (u32 i = 0; i < nv; i++)
		{
			//(one that isn't used is written over)
			const u32 u = 0u - on[i];
			vst1q_u32((u32*)q, vld1q_u32(xw.v[i]));
			xe.s[n] = xw.s[i];
			xw.at[i] = at;
			n -= u;
			at += vs & u;
			q += vb & u;
		}
		xe.n = n;
		xe.at = at;
		xe.o = q;
	}
	gx_csink* s = xs;
	const u32 st = s->st, *at = xw.at, rn = 4u << xs_rs;
	u32 r = xc_rf(o);
	for (u32 j = 0; j < np; j++, p += 4, r += rn)
	{
		u32 i = l[j], a, b, c;
		xc_ix<T>(0, i, 0, &a, &b, &c);
		xc_prim(p, xk.w[i][0], xk.w[i][1] | st, at[ix[a]], at[ix[b]], at[ix[c]]);
		nr += xc_bin(s, xk.t[i], xk.d[i], r);
	}
	xc_attrsl((u8*)(w + np * 4));
	xc_put(np, nr);
}
typedef void xc_emitl_fn(u32 nv);
static xc_emitl_fn* const xt_emitl[2] = { xc_emitl<XT_TRIS>, xc_emitl<XT_QUADS> };
