#pragma once
#include "types.h"
#include "gc/gx/gx_types.h"

//textures (module tex/ , gx thread) : tmem + tlut model , texture formats , sampling , texture cache
//one tmem (global , like the hw) , per renderer contexts (tex_ctx) w/ the decoded map state
//
//reads : snapshot bp : BP_TX_MODE0/1 , BP_TX_IMAGE0-3 , BP_TX_TLUT (per map , BP_TX(reg , map)) ,
//        BP_PRELOAD_* , BP_TLUT_ADDR , BP_TLUT_LOAD , BP_TEX_INVAL ; guest ram (g_r* , gx_ram_ok)
//formats : I4 I8 IA4 IA8 RGB565 RGB5A3 RGBA8 CI4 CI8 CI14X2 (IA8/RGB565/RGB5A3 palettes) CMPR , block tiling
//sampling : wrap clamp/repeat/mirror , nearest/linear , mip modes , lod bias/clamp , lod per 2x2 quad
//cache : decoded data may be cached , invalidated by BP_TEX_INVAL , like the hw (cpu writes and efb copies to a
//texture need the game's invalidate , tex_ram_written)

bool tex_init();
void tex_reset();//tmem cleared , cache dropped
void tex_term();

//bp operations (sw backend op() , stream order)
void tex_preload(const gx_snap* st);//BP_PRELOAD : ram -> tmem
void tex_tlut_load(const gx_snap* st);//BP_TLUT_LOAD : ram -> tmem tlut area
void tex_invalidate(const gx_snap* st);//BP_TEX_INVAL
//guest ram [pa , pa+n) was written by the gx (efb copy to texture) : the cache keeps the images over it that fit their
//cache regions (as a wii , tex_int.h tex_cache_bytes) , drops the others
void tex_ram_written(u32 pa, u32 n);
//an xfb copy : drops the images tex_ram_written kept (stale for the rest of the frame at most , choice)
void tex_xfb_copied();

//decoded map state for one renderer
struct tex_ctx;
tex_ctx* tex_create();
void tex_destroy(tex_ctx* t);
//maps 0-7 from st (call when st->seq changed)
void tex_setup(tex_ctx* t, const gx_snap* st);
//4 pixels of a quad from map , st[i] = s , t in texels w/ GX_TC_FRAC fraction bits (unwrapped) ,
//the lod comes from the 4 coords (all 4 are valid coords even for pixels outside mask) ,
//out[i] = r g b a for the pixels in mask
void tex_sample(const tex_ctx* t, u32 map, const s32 st[4][2], u32 mask, u8 out[4][4]);
//the sw fast paths (tev/ , sw/) : a sample w/o the texels , what tex_sample does to the cache (it may decode the
//map's image , drop the cache) w/o reading it , so skipping a sample whose texels nobody uses keeps the cache
//(and what a later sample sees) as it was
void tex_touch(const tex_ctx* t, u32 map);
//the map gives the same texel for every coordinate : not a usable map (samples read 0) or 1x1 w/o mips (one level , any
//wrap/filter/lod reads texel 0 : nearest wraps every index to 0 , linear's 4 taps are that texel , each lerp's
//weights sum to 2^6 , (v 2^6) >> 6 = v) . from the regs alone , no decode
bool tex_map_flat(const tex_ctx* t, u32 map);
//the sw deferred queue (sw/sw_par.cpp) :
//tex_resolve : map's image found w/o changing the cache (not a usable map , or its image is cached : a sample only
//  looks it up) , the map keeps it ; false : a sample would decode it (and maybe drop the cache) , nothing changed
//tex_copy : a frozen copy of t's map state : its maps sample the images t's maps had (resolved ones) , never the
//  cache , so samples from it only read (any thread) , and the images stay while the cache drops them (tex_hold)
//tex_miss_cost : what a sample of map would add to the cache (tex_img_cost , 0 : not a miss) ; tex_room : that
//  many more bytes fit w/o a miss dropping the cache
//tex_private : a frozen copy's map w/o its image gets one decoded now (the same bits a miss would decode now) ,
//  the copy's own ; false : no memory . tex_commit : the copy's own images go into the cache if a sample / touch
//  used one (what the misses would have done , no drop : tex_room) , else they're freed ; true : used
//tex_hold : on , images the cache drops are freed at tex_release only (frozen copies may still read them) ,
//  tex_held : their bytes (not in the cache's , the queue keeps cache + held w/in the budget)
bool tex_resolve(const tex_ctx* t, u32 map);
void tex_copy(tex_ctx* d, const tex_ctx* s);
u32 tex_miss_cost(const tex_ctx* t, u32 map);
bool tex_room(u64 cost);
bool tex_private(tex_ctx* d, u32 map);
bool tex_commit(tex_ctx* d);
void tex_hold(bool on);
void tex_release();
u32 tex_held();
//bumped whenever the cache drops images (a map resolved before may resolve to another image now)
u32 tex_epoch();

//sw trace (sw/sw_trace.cpp , off the normal path) : the texels tex_sample reads for the same arguments , as
//source byte addresses (the texel's byte in its block : the 32 byte block is a >> 5 ; rgba8 : the a r byte ,
//its g b byte is 32 on in ram , the same offset from the odd address in tmem ; cmpr : the texel's index byte)
#define TEX_TAP_LIN 1//4 taps a level (s0 t0 , s1 t0 , s0 t1 , s1 t1) , else 1
#define TEX_TAP_TRI 2//levels l0 and l0 + 1
#define TEX_TAP_TMEM 4//tmem byte addresses (preloaded map) , else guest ram
#define TEX_TAP_NONE 8//no texture (bad map) , no taps
struct tex_taps
{
	u32 flags, fmt, l0;
	u32 n;//addresses in a
	u32 a[32];//per pixel in mask : the l0 taps , then the l0 + 1 ones
};
void tex_taps_get(const tex_ctx* t, u32 map, const s32 st[4][2], u32 mask, tex_taps* out);
//a map's source as the cache keys it (the trace's state records) , false : not a usable map
struct tex_map_src
{
	u32 fmt, w, h, nlev;
	bool tmem;
	u32 a, b;//ram address , or tmem even / odd
	u32 tlut;//ci : tlut tmem byte address | tlut format << 20
};
bool tex_map_get(const tex_ctx* t, u32 map, tex_map_src* out);
//the same right from the regs
bool tex_map_of(const gx_snap* st, u32 map, tex_map_src* out);
//a ram map's reachable bytes [lo , hi) (every level , the cache's level walk : what a decode reads) , tmem : lo = hi = a
void tex_map_ram_span(const tex_map_src* s, u32* lo, u32* hi);

//golden vectors (sw/sw_gold.cpp , off the normal path) : called when the cache decodes a ram texture , w/ the
//ram bytes it read [lo , hi)
extern void (*tex_ram_read_hook)(u32 lo, u32 hi);

//whole texture decode , for tests / other backends : w x h of fmt at ram pa -> out (w*h*4 , r g b a , row major)
//ci formats take the palette (tlut_fmt) from the tlut at tmem byte address tlut_tmem (tex_tlut_addr)
void tex_decode_rgba(u32 fmt, u32 pa, u32 w, u32 h, u32 tlut_fmt, u32 tlut_tmem, u8* out);
