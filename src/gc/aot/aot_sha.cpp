#include "aot_sha.h"

static const u32 kK[64] = {
	0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
	0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
	0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
	0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
	0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
	0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
	0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
	0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2
};
static INLINE u32 ror(u32 v, u32 n)
{
	return v >> n | v << (32 - n);
}
static void block(u32* h, const u8* p)
{
	u32 w[64], v[8];
	for (u32 i = 0; i < 16; i++)
		w[i] = (u32)p[4 * i] << 24 | (u32)p[4 * i + 1] << 16 | (u32)p[4 * i + 2] << 8 | p[4 * i + 3];
	for (u32 i = 16; i < 64; i++)
		w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
	memcpy(v, h, 32);
	for (u32 i = 0; i < 64; i++)
	{
		//(v turns : no moves)
		u32 &a = v[(0 - i) & 7], &b = v[(1 - i) & 7], &c = v[(2 - i) & 7], &d = v[(3 - i) & 7];
		u32 &e = v[(4 - i) & 7], &f = v[(5 - i) & 7], &g = v[(6 - i) & 7], &x = v[(7 - i) & 7];
		const u32 t = x + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
		d += t;
		x = t + (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
	}
	for (u32 i = 0; i < 8; i++)
		h[i] += v[i];
}
void aot_sha_init(aot_sha& s)
{
	static const u32 h[8] = { 0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19 };
	memcpy(s.h, h, 32);
	s.n = 0;
}
void aot_sha_add(aot_sha& s, const void* p, size_t n)
{
	const u8* q = (const u8*)p;
	const u32 l = (u32)(s.n & 63);
	s.n += n;
	if (l)
	{
		const size_t k = n < 64 - l ? n : 64 - l;
		memcpy(s.b + l, q, k);
		q += k;
		n -= k;
		if (l + k < 64)
			return;
		block(s.h, s.b);
	}
	for (; n >= 64; q += 64, n -= 64)
		block(s.h, q);
	if (n)
		memcpy(s.b, q, n);
}
void aot_sha_end(aot_sha& s, u8* o)
{
	const u64 bits = s.n * 8;
	u8 e[72] = { 0x80 };
	const u32 z = 1 + (u32)((119 - (s.n & 63)) & 63);
	for (u32 i = 0; i < 8; i++)
		e[z + i] = (u8)(bits >> (56 - 8 * i));
	aot_sha_add(s, e, z + 8);
	for (u32 i = 0; i < 32; i++)
		o[i] = (u8)(s.h[i / 4] >> (24 - 8 * (i & 3)));
}
void aot_sha_of(const void* p, size_t n, u8* o)
{
	aot_sha s;
	aot_sha_init(s);
	aot_sha_add(s, p, n);
	aot_sha_end(s, o);
}
void aot_hex(const u8* p, u32 n, char* o)
{
	for (u32 i = 0; i < n; i++)
	{
		o[2 * i] = "0123456789abcdef"[p[i] >> 4];
		o[2 * i + 1] = "0123456789abcdef"[p[i] & 15];
	}
	o[2 * n] = 0;
}

u32 aot_crc(u32 c, const void* p, size_t n)
{
	//(4 bytes a step)
	static u32 t[4][256];
	if (!t[0][1])
	{
		for (u32 i = 0; i < 256; i++)
		{
			u32 v = i;
			for (u32 k = 0; k < 8; k++)
				v = v >> 1 ^ (v & 1 ? 0xEDB88320 : 0);
			t[0][i] = v;
		}
		for (u32 k = 1; k < 4; k++)
			for (u32 i = 0; i < 256; i++)
				t[k][i] = t[k - 1][i] >> 8 ^ t[0][t[k - 1][i] & 0xFF];
	}
	const u8* q = (const u8*)p;
	for (c = ~c; n >= 4; q += 4, n -= 4)
	{
		c ^= q[0] | (u32)q[1] << 8 | (u32)q[2] << 16 | (u32)q[3] << 24;
		c = t[3][c & 0xFF] ^ t[2][c >> 8 & 0xFF] ^ t[1][c >> 16 & 0xFF] ^ t[0][c >> 24];
	}
	for (; n; q++, n--)
		c = c >> 8 ^ t[0][(c ^ *q) & 0xFF];
	return ~c;
}
