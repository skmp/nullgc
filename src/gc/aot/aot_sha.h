#pragma once
//sha-256 (fips 180-4) and crc32 (the zip's) , for the aot file (docs/dynarec/AOT-FILE.md 1)
#include "types.h"

struct aot_sha
{
	u32 h[8];
	u64 n;//bytes so far
	u8 b[64];
};
void aot_sha_init(aot_sha& s);
void aot_sha_add(aot_sha& s, const void* p, size_t n);
void aot_sha_end(aot_sha& s, u8* o);//32 bytes
void aot_sha_of(const void* p, size_t n, u8* o);
void aot_hex(const u8* p, u32 n, char* o);//2 n digits and a 0
//goes on from c , 0 at first
u32 aot_crc(u32 c, const void* p, size_t n);
