#pragma once
#include "types.h"
#include "gc/gx/gx_types.h"
#include "gc/gx/sw/sw_gold_fmt.h"

//clipper-rtl-lite's ring / arena encoder (docs/fpga/COMMANDS.md , docs/de10/DE10.md 2) : the arm half of the command
//stream , shared by the golden recorder (sw/sw_gold.cpp , records) and the clipper backend (clipper/ , the ring and
//the window) . the open segment (prim arena , state arena , per tile chunk chains , state dedup) , its close
//(tile table , SEGINFO , the arenas , SEGMENT w/ the ZDEAD rect) , the draw path (gx_prim_setup , the whole draw in
//one segment if it fits , SPLIT) , COPY (ZDEAD) , PRELOAD / TLUT_LOAD (the conservative TMEMTEX close , 7.4) ,
//TEX_INVAL , FENCE , MARK EOF , EFB_RESET . guest ram (MEM records , the window) is the caller's
//one thread at a time (the caller's lock)

struct gx_psink;
//the output , in stream order . a close : seginfo , ddr x 3 (prims , states , tile table + chunks) , cmd (SEGMENT) ,
//closed . all set
struct crl_sink
{
	void (*seginfo)(u32 id, u32 flags, u32 nprim, u32 ndraw, u32 nref, u32 nstate);
	void (*ddr)(u32 phys, const u32* w, u32 n);
	void (*cmd)(const u32* w, u32 n);
	//after the SEGMENT : its tiles , GV_CT_* per tile
	void (*closed)(const u16* tl, const u8* tf, u32 nt);
	//a non empty segment closes : GV_SI_* flags to add (the recorder's INEXACT) , 0 : none
	u32 (*close_flags)();
	//the open segment was dropped or written (the recorder's dead ranges) , 0 : none
	void (*cleared)();
	//the prim arena at phys , n bytes , to write as the draws come : in order , whole 32 byte lines , never read (write
	//combining memory) . 0 , or it gives 0 : through ddr() at the close
	u32* (*map)(u32 phys, u32 n);
	//n words of it are there (the close , in the prims' ddr() place) , 0 : none
	void (*mapped)(u32 phys, u32 n);
};

//totals (GV_END_*) , what the encoder counts
struct crl_tot
{
	u32 segments, prims, refs, inexact, copies, fences;
};

//the segments' prims : records (crl_enc_pbegin) , compact prims (GV_SEG_COMPACT , setup/compact.h ; crl_enc_cbegin) , these and records
//of 8 triangles (COMMANDS.md 5.4.2 , the same begin)
enum
{
	CRL_RECORDS,
	CRL_COMPACT,
	CRL_RECS
};
void crl_enc_init(const crl_sink* s, u32 kind);
void crl_enc_term();
//the tests' : a segment ends at w prim words (GX_CS_ROOM at least) , c chunks (what a window's triangles can ask for at once has to fit : XC_TRI * GV_TILES references for ones as large as the screen) , 0 : the arenas' sizes
void crl_enc_limit(u32 w, u32 c);
//drops the open segment (reset) , no command
void crl_enc_drop();
//the open segment : prims in it , GV_SI_* flags so far
u32 crl_enc_prims();
u32 crl_enc_flags();
//adds GV_SI_* flags to the open segment
void crl_enc_flag(u32 f);
const crl_tot* crl_enc_tot();
//the last command wasn't a FENCE (peek / poke need one)
bool crl_enc_unfenced();

//a draw : n triangles w/ st , tu the maps it samples (GV_SI_RAMTEX / GV_SI_TMEMTEX , crl_tex_use) . may close the
//segment for room first
void crl_enc_draw(const gx_snap* st, const gx_tri* t, u32 n, u32 tu);
//the same as records from the xf (backend.h) , 0 : nothing is drawn w/ st . not w/ compact prims
gx_psink* crl_enc_pbegin(const gx_snap* st, u32 tu);
struct gx_csink;
//and as compact ones (only then) , cnt , flags : backend.h's cbegin
gx_csink* crl_enc_cbegin(const gx_snap* st, u32 cnt, u32 flags, u32 tu);
void crl_enc_pend();
//closes the open segment , zr : the ZDEAD rect (x0 y0 x1 y1 , efb clamped) or 0
void crl_enc_close(const s32* zr);

//BP_COPY : the ZDEAD rect of the copy in st (false : none) , then COPY (close w/ it first : crl_enc_close)
bool crl_enc_zdead(const gx_snap* st, s32 zr[4]);
void crl_enc_copy(const gx_snap* st);
//the copy's guest ram destination [lo , hi) (sw_copy's rows) , false : it writes nothing . rows , stride : the
//rows (row bytes = rb) , 0 rows when not wanted
bool crl_copy_range(const gx_snap* st, u32* lo, u32* hi, u32* rows = 0, u32* rb = 0, u32* stride = 0);
//BP_PRELOAD / BP_TLUT_LOAD : the source range ([pa , pa + n) , ram clipped , false : none) , then before the
//upload : crl_enc_tmem_close (closes on a conflict) , after it : crl_enc_tmem
bool crl_tmem_src(const gx_snap* st, u32 reg, u32* lo, u32* hi);
void crl_enc_tmem_close();
void crl_enc_tmem(const gx_snap* st, u32 reg);
//BP_TEX_INVAL (hoisted)
void crl_enc_tex_inval(const gx_snap* st);
//close , FENCE (the counter) , its value
u32 crl_enc_fence(bool irq = false);
//w/o the close : the open segment stays (nothing of it is in the ring) , not between a ZDEAD SEGMENT and its COPY
u32 crl_enc_fence_raw(bool irq);
//the last one's value ; the next ones count from v (FENCE_DONE outlives a process)
u32 crl_enc_fence_last();
void crl_enc_fence_from(u32 v);
//a recording's (gx/meas/gx_rec.h) : the next segment's number and arena set
void crl_enc_at(u32* id, u32* set, bool load);
//MARK EOF w/ v (after an xfb copy)
void crl_enc_mark_eof(u32 v);
//EFB_RESET , the open segment dropped
void crl_enc_efb_reset();

//the maps the tev samples (GV_SI_TMEMTEX : preloaded or ci , GV_SI_RAMTEX : ram) w/ the contexts set up from one
//snapshot . lo / hi (n max) : the ram maps' reachable bytes [lo , hi) (tex_map_ram_span) , *nr how many , 0 : not wanted
struct tev_ctx;
struct tex_ctx;
u32 crl_tex_use(const tev_ctx* tev, const tex_ctx* tex, u32* lo = 0, u32* hi = 0, u32 n = 0, u32* nr = 0);
//the same right from the regs (bp 0x00 , 0x27 - 0x2F , 0x80 - 0xBF , no others)
u32 crl_tex_use_of(const gx_snap* st, u32* lo, u32* hi, u32 n, u32* nr);
