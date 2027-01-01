#pragma once
#include "gold_read.h"
#include "mdl_num.h"
#include "gc/gx/gx_types.h"
#include "gc/gx/gx_regs.h"
#include "gc/gx/setup/setup.h"
#include "gc/gx/setup/fog.h"
#include "gc/gx/tev/tev.h"
#include <string.h>
#include <vector>

//c model of the clipper-rtl-lite tile engine (docs/fpga/MODEL.md) : consumes the COMMANDS.md stream (golden
//vectors , gold_read) , bit exact vs the sw renderer , cycle approximate . structured like the rtl :
//  mdl_cmd.cpp  command processor , segment / tile sequencer , tile buffers , lazy clears , aperture
//  mdl_pl.cpp   plane evaluation : the isp's edge / z walker , the tsp's attributes and texcoord divide , w/ the port
//               widths and the multipliers they take (mdl_num.h)
//  mdl_isp.cpp  isp : coverage , depth , batch tag buffer , cutter -> span queue (pixel credits) , late z drain
//  mdl_tsp.cpp  tsp : span -> quads , attributes , tev ; pe : late z , fog , blend / logic , dst alpha , dither ,
//               format , write mask -> tile buffer
//  mdl_tev.cpp  tev : indirect offsets , the 16 stages , z texture , alpha test
//  mdl_fog.cpp  the fog factor of a quad
//  mdl_tex.cpp  texture unit : map state , lod , wrap , texel addresses , line cache (data) , decode , queue timing
//  mdl_copy.cpp copy unit : efb -> xfb / texture , clears
//  mdl_su.cpp   a triangle setup unit , not in the command stream (the arm does the setup) : fuzzed and counted only
//functional and timing are kept apart : every unit computes its bits in order , and a clock for when it
//would have them (the timing never changes a bit)

#define MDL_TS 32//tile size
#define MDL_TX 20
#define MDL_TILES 340
#define MDL_EFB_W 640
#define MDL_EFB_H 528
#define MDL_TMEM 0x100000
#define MDL_TMEM_MASK (MDL_TMEM - 1)
#define MDL_PA_MASK 0x03FFFFFF
#define MDL_LEVELS 11

//parameters (MODEL.md section 4) , all clocks are core clocks
struct mdl_cfg
{
	double core_mhz;
	u32 batch_max;//prims per batch (< setup slots)
	u32 state_slots;
	u32 spanq_px;//span queue pixel credits
	u32 isp_prim_clk;//per prim reference : setup , edge start
	u32 isp_row_clk;//per pixel row of the prim's bbox in the tile
	u32 cut_clk;//cutter : clocks per span of a closed batch
	u32 tev_par;//tev stages per clock (a quad takes ceil(stages / tev_par) clocks)
	u32 tsp_pipe;//front (attributes , addresses) -> tev latency
	u32 pe_lat;
	u32 tex_kb, tex_ways;//texture cache , 32 byte lines
	u32 tex_q;//texture queue depth (requests)
	u32 tex_out;//line fills in flight
	u32 tex_hit;//hit latency
	u32 ddr_lat;//ddr3 line read latency
	u32 ddr_line;//clocks per 32 byte line on the port
	double sdram_bpc;//sdram bytes per core clock (efb tiles)
};
void mdl_cfg_default(mdl_cfg* c);

//perf counters , COMMANDS.md 2 (PERF[n]) + the model's own
enum
{
	P_BUSY,
	P_SEGS,
	P_TILES,
	P_REFS,
	P_PRIM_EMPTY,
	P_BATCHES,
	P_ORDERED,
	P_SPANS,
	P_QUADS,
	P_PX_WRITTEN,
	P_ISP_STALL,
	P_TSP_STALL,
	P_PE_STALL,
	P_LATEZ_DRAINS,
	P_TEX_REQ,
	P_TEX_MISS,
	P_TEX_PREFETCH,
	P_SD_RD,//bytes (not / 64 like the hw)
	P_SD_WR,
	P_DDR_RD,
	P_DDR_WR,
	P_C_LOAD_SKIP,
	P_Z_LOAD_SKIP,
	P_C_STORE,
	P_Z_STORE,
	P_Z_ELIDED,
	P_COPIES,
	P_TMEM_LOADS,
	//model only
	P_TEX_LINES,//line lookups
	P_PRIM_BYTES,//ddr3 bytes of prim records
	P_STATE_BYTES,
	P_TEX_BYTES,//ddr3 bytes of texture line fills
	P_ISP_PX,//pixels covered in the isp
	P_SHADED_PX,//pixels shaded
	P_BATCH_PX,//pixels of batch prims that passed the isp (before hidden surface removal)
	P_TEX_DEP,//dependent (indirect) requests
	P_TEX_STALL_CLK,//tsp clocks waiting for texels
	P_LREFS,//references in the tiles' lists (P_REFS : their triangles , GV_REF_* has up to 8)
	P_N
};
extern const char* mdl_perf_name[P_N];

//feature coverage : what the vectors exercised (quads , samples , copies , ...) , gx_model --cov
enum
{
	C_TFMT = 0,//+ texture format (16) , samples
	C_TEX_TMEM = 16,
	C_TEX_RAM,
	C_TEX_LIN,
	C_TEX_NEAR,
	C_TEX_TRI,//linear mip blend (fraction != 0)
	C_TEX_MIPN,//nearest mip , level > 0
	C_TEX_CLAMP,
	C_TEX_REPEAT,
	C_TEX_MIRROR,
	C_TEX_NPOT,//repeat / mirror on a non power of 2 size
	C_TLUT = 26,//+ tlut format (3)
	C_TEX_BADLVL = 29,//a ram level outside ram (0 texels)
	C_TEX_BADFMT,
	C_PE_BLEND = 32,
	C_PE_LOGIC,
	C_PE_DITHER,
	C_PE_DSTA,
	C_PE_FOG,
	C_PE_LATEZ,
	C_PE_FMT = 39,//+ efb format (4)
	C_PE_WMASK = 43,//colour or alpha update off
	C_PE_Z16,
	C_TEV_IND = 48,
	C_TEV_ZTEX,
	C_TEV_AKILL,//alpha test can kill
	C_TEV_GT4,//more than 4 stages
	C_TEV_DEP,//dependent texture requests
	C_ISP_BATCH = 56,
	C_ISP_ORDERED,
	C_ISP_NOSHADE,
	C_ISP_FIELD,//field mask drops rows
	C_ISP_EARLYZ,//ISPZ by BP_PE_CTRL early z
	C_ISP_ATRIVZ,//ISPZ by a trivial alpha test (late z moved into the isp)
	C_CP_XFB = 64,
	C_CP_GAMMA,
	C_CP_YSCALE,
	C_CP_ZSRC,
	C_CP_BOX,
	C_CP_FILT,//non identity vertical filter
	C_CP_INTEN,
	C_CP_CLAMP,
	C_CP_RING,
	C_CP_FIELD,
	C_CP_TF = 72,//+ copy texture format (16)
	C_CL_FULL = 88,//clear : whole tiles (pending state)
	C_CL_PART,//clear : partial tiles (sdram)
	C_CL_Z,
	C_ZDEAD,
	C_PEEK,
	C_POKE,
	C_PRELOAD,
	C_TLUTLOAD,
	C_TEXINVAL,
	C_EFBRESET,
	C_N = 100
};
const char* mdl_cov_name(u32 i, char* buf, u32 n);

//per tile state in bram (COMMANDS.md 9.1)
struct mdl_tst
{
	bool cpend, zpend;
	u32 cmask, cval, zval;
};

//a texture map's decoded state (mdl_tex.cpp)
struct mdl_lvl
{
	u32 w, h, p;//size , blocks a row
	u32 a, b;//ram pa / tmem even , tmem odd (rgba8)
	bool ok;//ram level inside ram
};
struct mdl_map
{
	bool ok, tmem;
	u32 fmt, wrap_s, wrap_t, mag, min, diag, field;
	s32 bias, minlod, maxlod;
	u32 nlev;
	mdl_lvl l[MDL_LEVELS];
	u32 tlut, tlut_fmt;
	bool keep;//ram : its levels' bytes fit the cache regions (BP_TX_IMAGE1 / 2 bits 15-17) , kept over efb copies
};

//the tev's decoded state (mdl_tev.cpp)
struct mdl_tevst
{
	u32 cc, ac, ic;//BP_TEV_COLOR , BP_TEV_ALPHA , BP_IND_CMD
	u8 kc, ka, map, coord, tex, chan;
};
struct mdl_tev
{
	u32 n, nind;
	mdl_tevst s[16];
	s16 reg[4][4];//prev , c0 - c2 , r g b a , 11 bits
	u8 konst[4][4], swap[4][4];
	u8 imap[4], icoord[4], iss[4], its[4];
	s32 im[3][2][3];
	u32 ie[3];
	u32 at, zbias, zfmt, zop;
};

//one decoded state slot
struct mdl_state
{
	u32 hdr;//header offset (32 byte units) , ~0 : free
	u32 isp, wmask;
	u32 grp[4];
	tev_ctx* tev;//for tev_fetch_plan only
	mdl_tev tv;
	mdl_map map[8];
	//pe
	u32 fmt;
	bool zen, zupd, z16;
	u32 zfunc;
	bool blend, logic, dither, dsta;
	u32 sf, df, lop;
	u8 dsta_v;
	u32 lines;
	s32 ofs_x;
	gx_fog fog;
	//tsp
	u32 nstages, nind, zop;
	u32 nfetch;
	tev_fetch plan[TEV_FETCH_MAX];
	u64 use;//lru
};

//a texture request (one tex_sample of a quad) for the timing
#define MDL_REQ_LINES 64
struct mdl_req
{
	u32 n, nmiss;
	u32 line[MDL_REQ_LINES];//space << 31 | addr >> 5
	bool ind, dep;
};

//span (isp -> tsp) , COMMANDS.md 6.5
struct mdl_span
{
	u32 prim;//index into the tile's prim table
	u32 row;//quad row
	u64 mask;//bit i * 32 + x
	u64 fm;//the prim's covered pixels of every quad w/ a pixel in mask , for the fog's z , bit qx * 4 + i
	bool pez, last_batch, last_prim;
	double t;//emitted
};

//a plane at a quad of the tile being run (mdl_pl.cpp) : value , steps per quad , the 4 pixels' offsets , 2^-15 units
struct mdl_pi
{
	u64 v, dx, dy, o[4];//v dx dy : >> 3 , w - 3 bits
	u32 w, lo;//the plane's width , the 3 low bits (steps are multiples of 24)
};
//plane widths , w/ the sign , the fewest that keep the covered pixels (COMMANDS.md 6.8) : z , colors , texcoords , edges / 12
#define MDL_ZW 46
#define MDL_CW 30
#define MDL_TW 47
#define MDL_UW 60//texcoords of the uncovered pixels of a quad
#define MDL_EW 26
//isp : edges and z of a pixel row , lanes x = 0 .. 31 of the tile
struct mdl_walk
{
	u32 e[3], dx[3], dy[3];
	mdl_pi z;
	s32 y;
};
//tsp : a prim's attributes at the tile's first quad
struct mdl_att
{
	u32 ncol, ntex;
	mdl_pi z, c[2][4], t[8][3];
};

//a prim reference of the tile being run
struct mdl_prim
{
	gx_prim p;
	mdl_state* s;
};

struct mdl_line
{
	u32 tag;//space << 31 | addr >> 5 , ~0 : empty
	u64 use;
	bool keep;//the last map that read it fits its cache regions : an efb copy over it keeps it
	bool stale;//an efb copy wrote over it and kept it : dropped at the next xfb copy (as sw , choice)
	u8 d[32];
};

//bench hooks (fpga/sim , docs/fpga/SIM.md) : every tile buffer access in model order , so that a dut can replay
//them . m->hk 0 : none (gx_model)
struct mdl;
struct mdl_hooks
{
	void (*tile_begin)(mdl* m);//tb_c / tb_z hold tile m->tile as loaded or synthesised
	void (*isp_z)(mdl* m, u32 k, u32 z, u32 func, bool upd, bool z16);//isp depth test of tile pixel k
	void (*pe_px)(mdl* m, const mdl_state* s, u32 x, u32 y, const u8* c, u32 z, u32 f, bool pez);//an alpha test survivor , f fog factor
	void (*tile_end)(mdl* m);//before the store
	bool (*span)(mdl* m, const mdl_span* s);//isp -> tsp , true : the bench took it (the tsp doesn't run) . 0 : none
	void (*tc_drop)(mdl* m, u32 kind, u32 lo, u32 hi);//a line cache invalidate (mdl_tc_drop) . 0 : none
};

struct mdl
{
	mdl_cfg c;
	mdl_hooks* hk;
	//memories
	gold_ddr ddr;
	std::vector<u8> ram;//guest ram , guest order (GUEST_FWD 1)
	u8 tmem[MDL_TMEM];
	u8 cring[2][16][16][4] = {};//the copy unit's ring (mdl_copy.cpp) , 0 at power on
	u32 sd_c[MDL_TILES][1024], sd_z[MDL_TILES][1024];//sdram efb tiles
	mdl_tst ts[MDL_TILES];
	//tile buffer of the tile being run
	u32 tb_c[1024], tb_z[1024];
	bool tb_cw, tb_zw;//written
	u32 tile;
	//isp
	u16 tag[1024];
	u8 tfm[1024];//4 bits w/ the tag : the covered pixels of the winner's quad
	bool valid[1024];
	std::vector<u32> batch;//prim indices of the open batch
	u32 bkey_fmt, bkey_wm;
	std::vector<mdl_prim> prims;
	mdl_att at;//the prim the tsp is at
	u32 at_prim;//~0 : none
	//state slots
	std::vector<mdl_state> st;
	u64 st_use;
	gold_seg seg;
	//texture cache
	std::vector<mdl_line> tc;
	u32 tc_sets;
	u64 tc_use;
	mdl_req* cur_req;//sampler -> timing
	std::vector<mdl_req> qreq;//the requests of the quad being shaded
	//timing
	double isp_t, cut_t, tsp_f, tsp_b, pe_t, pez_t, ind_t;
	double sd_t, port_t;
	std::vector<double> out_t;//line fills in flight , when each slot frees
	std::vector<double> rq_c;//texture queue : consume time per request slot (ring)
	u32 rq_i;
	std::vector<u32> rq_last;//the slots of the last quad's requests
	std::vector<std::pair<double, u32>> credit;//span queue : consume time , pixels
	u32 credit_px;
	std::vector<std::pair<u32, double>> infl;//line , ready
	double seg_t0, now;
	//zdead : set by a SEGMENT , checked on the next command
	bool zd_pend;
	gold_seg zd_seg;
	u64 perf[P_N];
	u64 cov[C_N];
	u32 err, err_d;//err_d : ERR_DATA , for a prim's or a reference's (0x04 , 0x09)
	char errs[128];
};

bool mdl_init(mdl* m, const mdl_cfg* c, u32 ram_bytes);
void mdl_term(mdl* m);
void mdl_error(mdl* m, u32 code, const char* what, u32 data = 0);

//mdl_cmd.cpp : commands (one ring command's words) , efb access w/ pending state applied
//recs : gold_rec's (a SEGMENT w/ references of 8 triangles)
void mdl_cmd(mdl* m, const u32* w, u32 n, bool recs = false);
void mdl_init_efb(mdl* m, const u32* tiles, const u8* tmem, const u8* ring);
u32 mdl_efb_rd(const mdl* m, u32 x, u32 y, bool z);
void mdl_efb_wr(mdl* m, u32 x, u32 y, bool z, u32 v);
void mdl_tile_flush(mdl* m, u32 t);//materialize pending state into sdram
void mdl_tile_get(const mdl* m, u32 t, u32* c, u32* z);//32x32 w/ pending applied
void mdl_tile_set(mdl* m, u32 t, const u32* c, const u32* z);//resync (inexact segments)

//mdl_pl.cpp
void mdl_walk_start(mdl_walk* w, const gx_prim* p, s32 X0, s32 y);//tile left edge , first row
u32 mdl_walk_row(const mdl_walk* w, u32 z[32]);//the lanes inside the 3 edges (bbox not applied) , their z
void mdl_walk_next(mdl_walk* w);
void mdl_att_start(mdl_att* a, const gx_prim* p, s32 X0, s32 Y0);
//q->z , clr (the covered pixels' , mask) , tc , zf . returns the divides that took a second pass
u32 mdl_att_quad(const mdl_att* a, const gx_prim* p, u32 qx, u32 qy, u32 mask, gx_quad* q);
u32 mdl_rcp21(u32 q);//gx_rcp_px

//mdl_su.cpp : gx_prim_setup's bits , the planes cut to their widths and sign extended (texcoord slopes whole)
bool mdl_su_prim(const gx_rs* rs, const gx_tri* t, gx_prim* p);
u32 mdl_rcp25(u32 a, bool su);//gx_rcp_xf , gx_rcp_su

//mdl_tev.cpp : one quad , tev_shade's bits . smp : the texture unit (or the fuzz's)
typedef void mdl_smp(mdl* m, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4]);
void mdl_tev_setup(mdl_tev* t, const gx_snap* st);
void mdl_tev_shade(const mdl_tev* t, mdl* m, mdl_smp* smp, const gx_quad* in, gx_quad_out* out);

//mdl_fog.cpp : gx_fog_factor's bits
u32 mdl_fog_factor(const gx_fog* f, s32 x, s32 ofs_x, u32 z);

//mdl_isp.cpp
void mdl_isp_tile_begin(mdl* m);
void mdl_isp_prim(mdl* m, u32 pi);
void mdl_isp_tile_end(mdl* m);
void mdl_isp_flush(mdl* m);//closes the open batch (state slots all pinned)

//mdl_tsp.cpp : one span through the tsp and pe
//returns when its last quad left the tev
double mdl_tsp_span(mdl* m, const mdl_span* s);
void mdl_tsp_state(mdl_state* s);
void mdl_pe_setup(mdl_state* s, const gx_snap* st);
//pe : one pixel (efb x , y) of the tile being run , tev colour in , tev z
void mdl_pe_px(mdl* m, const mdl_state* s, u32 x, u32 y, const u8* in, u32 f);

//mdl_fuzz.cpp : differential fuzz of the texture unit , pe and copy unit vs the sw renderer's functions , the
//features the homebrew vectors don't reach . returns the failures
u32 mdl_fuzz(u32 iters, u32 seed, bool verbose);
void mdl_mults();//prints the products a triangle , a prim in a tile and a pixel take

//mdl_tex.cpp
void mdl_tex_setup(mdl_map* mp, const gx_snap* st, u32 n, const mdl* m);
void mdl_tex_sample(mdl* m, const mdl_map* mp, const s32 st[4][2], u32 mask, u8 out[4][4]);
//cache drops : RAM lines , TMEM lines , all , ram lines over [lo , hi) w/o keep (an efb copy , the kept ones marked
//stale) , the stale ones (an xfb copy)
void mdl_tc_drop(mdl* m, u32 kind, u32 lo = 0, u32 hi = 0);
//timing of one quad's requests , returns the clock the texels are all there
double mdl_tex_time(mdl* m, double t_front, double* t_issue);

//mdl_copy.cpp
void mdl_copy(mdl* m, const gx_snap* st);

static INLINE bool mdl_ram_ok(const mdl* m, u32 pa, u32 n)
{
	u32 sz = (u32)m->ram.size();
	return pa <= sz && n <= sz - pa;
}
static INLINE s32 mdl_clampi(s32 v, s32 lo, s32 hi)
{
	return v < lo ? lo : v > hi ? hi
	                            : v;
}
//efb pixel formats (BP_PE_CTRL bits 0-2) , decode / encode as the pe
void mdl_efb_dec(u32 fmt, u32 v, u8 c[4]);
//BP_ZMODE function
static INLINE bool mdl_ztest(u32 func, u32 z, u32 old)
{
	switch (func)
	{
	case 0:
		return false;
	case 1:
		return z < old;
	case 2:
		return z == old;
	case 3:
		return z <= old;
	case 4:
		return z > old;
	case 5:
		return z != old;
	case 6:
		return z >= old;
	default:
		return true;
	}
}

u32 mdl_efb_enc(u32 fmt, const u8 c[4]);
