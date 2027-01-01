#pragma once

//golden vector format (sw_gold.h writes it , fpga/common/ reads it , docs/fpga/GOLDEN.md describes it) and the
//arm side constants of docs/fpga/COMMANDS.md the writer and the readers share . no includes : readers outside
//the emulator use it as is
//
//file : little endian u32 words . an 8 word header (GV_MAGIC , GV_VERSION , guest ram bytes , efb w , efb h ,
//tile , skip , count) then records : a header word (type << 24 | flags) , a payload word count , the payload .
//readers skip types they don't know

#define GV_MAGIC 0x56474E4E//"NNGV"
#define GV_VERSION 5//2 : plane prim records , 4 : the measured texcoord divide , GV_ISP_EARLY , no subtract , 5 : the copy ring
//in INIT , xfb copies write whole 32 byte lines

enum
{
	GV_INIT = 1,//the efb (340 tiles , color + z) , the tmem image (1mb) and the copy ring (2kb) when recording starts
	GV_MEM,//guest ram bytes the next commands read : pa , bytes , data (guest order) . whole 32 byte lines
	GV_DDR,//arena bytes at a ddr3 phys address : phys , bytes , data (the words as the fpga reads them)
	GV_CMD,//one ring command , its words as in the ring (header + payload)
	GV_SEGINFO,//before a SEGMENT : segment id , GV_SI_* flags , prims , draws , refs , states
	GV_CHECK_TILES,//expected efb tiles : count , then per tile : t | GV_CT_* << 16 , 1024 color , 1024 z words
	GV_CHECK_RAM,//expected guest ram after a COPY : pa , bytes , data (guest order)
	GV_CHECK_TMEM,//expected tmem after a TMEM load : tmem byte offset , bytes , data (offsets wrap at 1mb)
	GV_PEEK,//cpu efb read : x , y , z , the expected raw efb word , the value the cpu got
	GV_POKE,//cpu efb write : x , y , z , the raw efb word written , the value the cpu wrote
	GV_END,//last record : totals (GV_END_*)
};

#define GV_RING_BYTES 2048//the copy unit's ring : [2][16][16] r g b a

//GV_SEGINFO flags
#define GV_SI_INEXACT 0x1//texture bytes changed under a cached / in flight texture (COMMANDS.md 10.4) , a mismatch is not an fpga bug
#define GV_SI_SPLIT 0x2//a draw was split across segments (arena full) , the tile checks are taken after the whole draw : not comparable
#define GV_SI_RAMTEX 0x4//the segment samples ram textures
#define GV_SI_TMEMTEX 0x8//the segment samples preloaded or ci maps
#define GV_SI_RECS 0x10//its references and records are COMMANDS.md 5.4.2's (its SEGMENT can't say so : GV_SEG_COMPACT)
//GV_CHECK_TILES per tile flags
#define GV_CT_ZDEAD 0x1//the z store was elided (ZDEAD) : z not compared
//GV_CHECK_TILES record flags (header word bits 0-23)
#define GV_CK_SEGMENT 0//after the SEGMENT before it
#define GV_CK_CLEAR 1//after a COPY w/ clear , the tiles the clear touched
#define GV_CK_FINAL 2//when recording ends , all tiles
//GV_END payload words
enum
{
	GV_END_RECORDS,
	GV_END_SEGMENTS,
	GV_END_PRIMS,
	GV_END_REFS,
	GV_END_COPIES,
	GV_END_FENCES,
	GV_END_INEXACT,
	GV_END_FRAMES,
	GV_END_N
};

//ring commands (COMMANDS.md 4)
#define GV_OP_NOP 0x00
#define GV_OP_JUMP 0x01
#define GV_OP_FENCE 0x02
#define GV_OP_MARK 0x03
#define GV_OP_SEGMENT 0x10
#define GV_OP_PRELOAD 0x20
#define GV_OP_TLUT_LOAD 0x21
#define GV_OP_TEX_INVAL 0x22
#define GV_OP_COPY 0x30
#define GV_OP_EFB_RESET 0x40
#define GV_CMD_HDR(op, flags, nw) ((unsigned)(op) << 24 | (unsigned)(flags) << 16 | (unsigned)(nw))
#define GV_MARK_EOF 0x1
//SEGMENT's flags : the prim arena has compact prims (COMMANDS.md 5.4 , setup/compact.h) , else gx_prim records . a core
//takes one of the two : its VERSION 1 records , 2 compact prims
#define GV_SEG_COMPACT 0x1
#define GV_VERSION_RECORDS 1
#define GV_VERSION_COMPACT 2
//records of up to 8 triangles too (COMMANDS.md 5.4.2) . the SEGMENT's flags are GV_SEG_COMPACT's : the first cores that take them take
//no other , and say 2 (a probe tells them from the released one , 5.4.2)
#define GV_VERSION_RECS 3
//a reference : the record's place , 16 byte units from PRIM_BASE , a bit for each of its triangles , a list record
#define GV_REC_TRIS 8
#define GV_REF_TRIS 0xFFu
#define GV_REF_AT_SH 8
#define GV_REF_AT 0xFFFFFu
#define GV_REF_LIST (1u << 28)
#define GV_REF_MASK 0x1FFFFFFFu
#define GV_REF_PRIM(o) ((o) / 4 << GV_REF_AT_SH | 1u)//the one of a prim (5.4.1) at word o
//a record's word 1 : its kind (0 : a prim) , over the state header's offset << 8
#define GV_REC_STRIP (1u << 31)
#define GV_REC_LIST (1u << 30)
#define GV_REC_STRIP_WORDS 4
#define GV_REC_LIST_WORDS 8
#define GV_ERR_TILE 0x09//a record's triangle isn't in the tile

//default memory map (COMMANDS.md 3.2) , arenas double buffered (set 0/1)
#define GV_PRIM_BASE(s) (0x30C00000u + (s) * 0x1000000u)
#define GV_PRIM_SIZE 0x1000000u
#define GV_STATE_BASE(s) (0x30200000u + (s) * 0x100000u)
#define GV_STATE_SIZE 0x100000u
#define GV_LIST_BASE(s) (0x30400000u + (s) * 0x400000u)//tile table at +0 , chunks from +GV_TT_SIZE
#define GV_LIST_SIZE 0x400000u
#define GV_TT_SIZE 0x2000u
#define GV_GUEST_TOP 0x35800000u
#define GV_TILES 340
#define GV_TILES_X 20
#define GV_PRIM_MAX 117//words
#define GV_CHUNK_REFS 15

//ISP word (COMMANDS.md 5.5)
#define GV_ISP_ZEN 0x1
#define GV_ISP_ZFUNC_SH 1
#define GV_ISP_ZUPD 0x10
#define GV_ISP_ISPZ 0x20
#define GV_ISP_Z16 0x40
#define GV_ISP_LINES_SH 7
#define GV_ISP_FMT_SH 9
#define GV_ISP_BATCH 0x1000
#define GV_ISP_NOSHADE 0x2000
#define GV_ISP_PEZ 0x4000
#define GV_ISP_READS_DST 0x8000
#define GV_ISP_ATRIV 0x10000
#define GV_ISP_EARLY 0x20000//early z : the fog counts the pixels left after the depth test

//state groups (COMMANDS.md 5.5) : bp address per word , GV_PAD pad words (raw 0xFF000000)
#define GV_PAD 0xFF
#define GV_PE_WORDS 24
#define GV_TEVC_WORDS 80
#define GV_TEVK_WORDS 24
#define GV_TEX_WORDS 64
static const unsigned char gv_pe_regs[GV_PE_WORDS] = {
	0x43, 0x40, 0x41, 0x42, 0x44, 0x59, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xF0, 0xF1, 0xF2,
	GV_PAD, GV_PAD, GV_PAD, GV_PAD, GV_PAD, GV_PAD, GV_PAD
};
//words 0-76 : 0x00 , 0x06-0x0E , 0x10-0x1F , 0x25-0x27 , 0x28-0x2F , 0xC0-0xDF , 0xF6-0xFD
static inline unsigned gv_tevc_reg(unsigned i)
{
	return i == 0 ? 0x00 : i < 10           ? 0x06 + i - 1
	                       : i < 26         ? 0x10 + i - 10
	                         : i < 29       ? 0x25 + i - 26
	                           : i < 37     ? 0x28 + i - 29
	                             : i < 69   ? 0xC0 + i - 37
	                               : i < 77 ? 0xF6 + i - 69
	                                        : GV_PAD;
}
//words 0-7 : tevreg[0][i] (0xE0 + i) , 8-15 tevreg[1][i - 8] , 16-18 0xF3-0xF5
static inline unsigned gv_tevk_reg(unsigned i)
{
	return i < 16 ? 0xE0 + (i & 7) : i < 19 ? 0xF3 + i - 16
	                                        : GV_PAD;
}
//word 8m + k : BP_TX(0x80 + 4k , m) , k < 7
static inline unsigned gv_tex_reg(unsigned i)
{
	unsigned m = i >> 3, k = i & 7;
	return k == 7 ? GV_PAD : 0x80 + 4 * k + (m & 3) + (m >> 2) * 0x20;
}

//the alpha test passes for every alpha (ATRIV) , BP_ALPHA_TEST as tev.cpp
static inline bool gv_atest(unsigned op, unsigned a, unsigned ref)
{
	switch (op)
	{
	case 0:
		return false;
	case 1:
		return a < ref;
	case 2:
		return a == ref;
	case 3:
		return a <= ref;
	case 4:
		return a > ref;
	case 5:
		return a != ref;
	case 6:
		return a >= ref;
	default:
		return true;
	}
}
static inline bool gv_atriv(unsigned at)
{
	unsigned r0 = at & 0xFF, r1 = (at >> 8) & 0xFF, c0 = (at >> 16) & 7, c1 = (at >> 19) & 7, lg = (at >> 22) & 3;
	for (unsigned a = 0; a < 256; a++)
	{
		bool t0 = gv_atest(c0, a, r0), t1 = gv_atest(c1, a, r1);
		bool ok = lg == 0 ? t0 && t1 : lg == 1   ? t0 || t1
		                               : lg == 2 ? t0 != t1
		                                         : t0 == t1;
		if (!ok)
			return false;
	}
	return true;
}
//efb color bits a pixel write may change (sw_pe_setup) , pe_ctrl BP_PE_CTRL , blend BP_BLEND
static inline unsigned gv_wmask(unsigned pe_ctrl, unsigned blend)
{
	unsigned fmt = pe_ctrl & 7;
	unsigned cm = fmt == 1 ? 0xFFFFC0 : fmt == 2 ? 0xFFFF
	                                             : 0xFFFFFF;
	unsigned am = fmt == 1 ? 0x3F : 0;
	return (((blend >> 3) & 1) ? cm : 0) | (((blend >> 4) & 1) ? am : 0);
}
//the ISP word from the bp register file (bp[0x40 .. 0xF5])
static inline unsigned gv_isp_word(const unsigned* bp)
{
	unsigned zm = bp[0x40], bm = bp[0x41], pc = bp[0x43];
	unsigned zen = zm & 1, early = (pc >> 6) & 1, zop = (bp[0xF5] >> 2) & 3, fmt = pc & 7;
	bool atriv = gv_atriv(bp[0xF3]);
	bool blend = bm & 1, logic = (bm >> 1) & 1;
	unsigned df = (bm >> 5) & 7, sf = (bm >> 8) & 7, lop = (bm >> 12) & 15;
	bool rd = blend ? (df != 0 || sf == 2 || sf == 3 || sf == 6 || sf == 7)
	                : (logic && lop != 0 && lop != 3 && lop != 12 && lop != 15);
	bool ispz = zen && (early || (atriv && zop == 0));
	bool pez = zen && !ispz;
	bool noshade = gv_wmask(pc, bm) == 0 && !pez;
	bool batch = !rd && atriv && !pez && !noshade;
	return zen | ((zm >> 1) & 7) << GV_ISP_ZFUNC_SH | (zm & 0x10) | (ispz ? GV_ISP_ISPZ : 0) | (fmt == 2 ? GV_ISP_Z16 : 0) | (bp[0x44] & 3) << GV_ISP_LINES_SH | fmt << GV_ISP_FMT_SH | (batch ? GV_ISP_BATCH : 0) | (noshade ? GV_ISP_NOSHADE : 0) | (pez ? GV_ISP_PEZ : 0) | (rd ? GV_ISP_READS_DST : 0) | (atriv ? GV_ISP_ATRIV : 0) | (early ? GV_ISP_EARLY : 0);
}
