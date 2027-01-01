#pragma once
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include <unordered_map>
#include "gc/gx/sw/sw_gold_fmt.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/setup/compact.h"

//golden vector reader (--gx-golden , docs/fpga/GOLDEN.md) : records in file order , a sparse ddr3 image for the
//arenas , decoders for segments , tile lists , prim and state records . no emulator code is linked (types and
//constants from src/ only) : the c model , the verilator bench and gold_replay use it (include path : src/)

struct gold_file
{
	FILE* f;
	uint32_t hdr[8];//GV_MAGIC , version , guest ram bytes , efb w , efb h , tile , skip , count
	std::vector<uint8_t> raw;//the current record's payload bytes
	std::vector<uint32_t> w;//the same as words
	bool err;//bad header , truncated record
	bool recs;//the last SEGINFO's GV_SI_RECS
};

struct gold_rec
{
	uint32_t type, flags, n;//GV_* , header bits 0-23 , payload words
	const uint32_t* w;//payload words , valid until the next gold_next
	const uint8_t* b;//payload bytes (byte data : b + 8 for MEM / CHECK_RAM / CHECK_TMEM / DDR)
	bool recs;//a SEGMENT w/ references of 8 triangles (COMMANDS.md 5.4.2) : its SEGINFO says it , the command can't
};

bool gold_open(gold_file* g, const char* path);
//why gold_open failed , one line : prog , the path
void gold_open_err(const gold_file* g, const char* prog, const char* path);
//false at the end of the file (g->err : it ended inside a record)
bool gold_next(gold_file* g, gold_rec* r);
void gold_close(gold_file* g);

//ddr3 as the fpga sees it : arena bytes from GV_DDR records (4kb pages)
struct gold_ddr
{
	std::unordered_map<uint32_t, std::vector<uint8_t>> pg;
};
void gold_ddr_write(gold_ddr* d, uint32_t phys, const uint8_t* b, uint32_t n);
//0 for bytes never written
uint32_t gold_ddr_r32(const gold_ddr* d, uint32_t phys);

//a SEGMENT command (its payload words)
struct gold_seg
{
	uint32_t prim_base, prim_size, state_base, state_size, tt, ntiles, id;
	bool compact;//GV_SEG_COMPACT
	bool recs;//and its references and records are 5.4.2's
	bool zdead;
	uint32_t zx0, zy0, zx1, zy1;
};
//recs : gold_rec's
bool gold_seg_parse(const uint32_t* cmd, uint32_t n, gold_seg* s, bool recs = false);
//tile table entry i : tile , first chunk , references
struct gold_tile
{
	uint32_t t, chunk, n;
};
gold_tile gold_seg_tile(const gold_ddr* d, const gold_seg* s, uint32_t i);
//the tile's prim references (word offsets from PRIM_BASE ; w/ s->recs GV_REF_*) , false : bad chain (alignment , ends early)
bool gold_tile_refs(const gold_ddr* d, const gold_seg* s, const gold_tile* t, std::vector<uint32_t>* out);
//the same , one for each triangle : w/ s->recs a reference of n triangles is n of one (one w/o any stays , gold_prim fails on it)
bool gold_tile_tris(const gold_ddr* d, const gold_seg* s, const gold_tile* t, std::vector<uint32_t>* out);

//prim at word offset ref -> gx_prim (st = its state header offset , 32 byte units) , false : out of the arena (a compact
//prim : not on 16 bytes , its state header or a vertex too) , bad counts . a compact segment needs gold_su
//w/ s->recs : a reference of one triangle
bool gold_prim(const gold_ddr* d, const gold_seg* s, uint32_t ref, gx_prim* p);

//a compact segment's triangle k of reference ref (w/o s->recs : 0) as the setup unit gets it : a strip's or a list's w/ the box the
//core makes . 0 , or the core's error : 0x04 , GV_ERR_TILE (the box is empty) . that the tile is in the box is the caller's to check
struct gold_cprim
{
	suc_prim p;
	suc_draw d;
	uint32_t v[3][SUC_VMAX];
	bool own;//the core made the box
};
uint32_t gold_tri(const gold_ddr* d, const gold_seg* s, uint32_t ref, uint32_t k, gold_cprim* o);

//what the setup unit does w/ a compact prim (fpga/model's suc_setup : mdl_init sets it , gold_replay does) ;
//0 : gold_prim fails on a compact segment , w/ a line
extern void (*gold_su)(const suc_draw* d, const suc_prim* p, const u32* const v[3], gx_prim* o);

//state header at offset hdr (32 byte units) : the ISP word , WMASK , groups -> the bp register file they
//carry (registers outside the groups are 0) . returns 0 or what is wrong (bad bp address byte , ISP word or
//WMASK not what the groups give , outside the arena)
struct gold_state
{
	uint32_t isp, wmask, grp[4];
	gx_snap snap;
};
const char* gold_state_get(const gold_ddr* d, const gold_seg* s, uint32_t hdr, gold_state* out);

//raw bp payload words (COPY , PRELOAD , ...) -> st->bp , false : an address byte isn't the expected one
bool gold_bp(const uint32_t* w, const uint8_t* regs, uint32_t n, gx_snap* st);

//GV_CHECK_TILES : tile i of the record (n tiles) : t , GV_CT_* , color [1024] , z [1024] (row major , 32 wide)
struct gold_ctile
{
	uint32_t t, flags;
	const uint32_t* c;
	const uint32_t* z;
};
uint32_t gold_ctiles(const gold_rec* r);
gold_ctile gold_ctile_get(const gold_rec* r, uint32_t i);

//GV_INIT : tile t (color then z , 2048 words) , the tmem image (1mb , guest order) , the copy ring
const uint32_t* gold_init_tile(const gold_rec* r, uint32_t t);
const uint8_t* gold_init_tmem(const gold_rec* r);
//the copy ring (GV_RING_BYTES)
const uint8_t* gold_init_ring(const gold_rec* r);

//guest ram phys address as COMMANDS.md 3.3 (GUEST_FWD 0 : byte reversed below GUEST_TOP)
static inline uint32_t gold_guest_phys(uint32_t pa, uint32_t top, bool fwd)
{
	return fwd ? top + pa : top - 1 - pa;
}

//record type name
const char* gold_name(uint32_t type);
