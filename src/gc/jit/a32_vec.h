#pragma once
//the encoder of ops_a32_vec.def's rows (nir_vec.h) , host independent as a32_enc.h
#include "cbuf.h"
#include "nir_vec.h"

//where a memory row goes . the rows w/ an offset in the insn (vldc alone , vspl vfil , x..) : rn + ofs , w/o wb . the others (vld1 .. vstl ,
//a vldm , an ldm) : rn alone
#define XW_NONE 15u
#define XW_SIZE 13u//rn moves on by what is read or written , else by that register (vld1 .. vstl)
struct xv_at
{
	u8 rn, wb;
	u8 al;//the address is a multiple of 1 << al , for sure
	s32 ofs;
};
//can the row have an offset (n : of that many vldc / xld in one)
bool xv_ofs_ok(const nfn& f, u32 id, u32 n, s32 ofs);
//bytes at its address , ids and n as below
u32 xv_bytes(const nfn& f, const u16* ids, u32 n);
//node ids[0] w/ the registers in f.hreg (halves and lanes picked) , n > 1 : a vldm / ldm of it and the n - 1 behind it there . false : there
//is no such insn (a register or a number out of its field) , nothing is written
bool xv_emit(cbuf& c, const nfn& f, const u16* ids, u32 n, const xv_at& m);
//rd = rn + v , 1 or 2 insns (0 : nothing to do) , ~0u : it takes more
u32 xv_move(cbuf& c, u32 rd, u32 rn, s32 v);
