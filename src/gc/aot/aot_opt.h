#pragma once
//the passes and rows of the stages after the tool (docs/dynarec/AOT-STAGES.md) : what each file of a stage gives the others .
//each stage has its own files , this header is all of them
#include "aot.h"
#include "gc/jit/pass.h"
#include "gc/jit/a32_sel.h"
#include "gc/jit/a32_emit.h"

//---- M -> M , after P_dce , before the select ---- (aot_opt.cpp : in this order , w/o those of aot_cur.nopass)
extern const jit_pass P_idiom;//aot_idiom.cpp
extern const jit_pass P_lanes;//aot_lanes.cpp
extern u32 ln_n;//packs for one half only
extern u32 ln_plant;//tests : 1 what goes across reads its own half , 2 the other one is taken
extern const jit_pass P_pipe;//aot_pipe.cpp
extern const jit_pass P_pipe_off;//behind P_ossa : the allocator couldn't have it over event heads
extern const jit_pass P_unswitch;//aot_unswitch.cpp
extern const jit_pass P_note;//aot_note.cpp
extern const jit_pass P_share;//aot_share.cpp , ANP_SHARE , ANP_PAIRS and ANP_HPTRS are its parts
//---- H , ssa , behind P_a32_mem ---- (aot_comb.cpp)
//gpcp's aux and third operand : pairs of words , the first one's distance , the word somebody wants , a second one (gpcps) and how many
//guest insns behind the row that is loaded ; bytes in front of it , the k-th word the guest reads (of eight the last is what is left)
static INLINE u32 gpcp_n(u32 aux)
{
	return aux >> 16 & 15;
}
static INLINE u32 gpcp_w(u32 aux)
{
	return aux >> 20 & 7;
}
static INLINE u32 gpcp_w2(u32 aux)
{
	return aux >> 23 & 7;
}
static INLINE u32 gpcp_g2(u32 aux)
{
	return aux >> 26;
}
static INLINE u32 gpcp_pos(opnd o)
{
	return (u32)imm_val(o) & 0xFF;
}
static INLINE u32 gpcp_ord(opnd o, u32 k)
{
	u32 r = 28;
	for (u32 j = 0; j < 7 && k == 7; j++)
		r -= (u32)imm_val(o) >> (8 + 3 * j) & 7;
	return k == 7 ? r & 7 : (u32)imm_val(o) >> (8 + 3 * k) & 7;
}
extern const jit_pass P_copies;
extern const jit_pass P_known;//aot_known.cpp
extern const jit_pass P_fold;
//---- M , ssa , slots as values ---- (aot_fp.cpp)
extern const jit_pass P_fp;//ANP_FCTIW , ANP_ROOT are its parts
extern const jit_pass P_cmpk;//ANP_CMPK (aot_fp.cpp)
extern u32 cmpk_n;
extern const jit_pass P_root;//.. behind it and P_dce : x times such a root
extern const jit_pass P_fuse;
extern u32 fp_n[4];//fctiws , roots of steps , of products and doubles , singles fused
extern const jit_pass P_ftemp;//aot_ftemp.cpp
extern u32 ft_n;
bool aot_ftemp_valid(const nfn& f, char* err, u32 errcap);//the stores it has left out , by the rows that are there now
extern const jit_pass P_early;
extern const jit_pass P_unit;//aot_unit.cpp
extern u32 un_n[4];//.. loads into both halves , w/ 1.0 in one , sums and products as pairs , halves put in
//---- H , registers chosen and peep done ---- (aot_ir_final , w/o those of its nopass)
extern const jit_pass P_frame;//aot_frame.cpp
extern const jit_pass P_charge;//aot_charge.cpp , needs P_frame
bool aot_opt_m(nfn& f, char* err, u32 errcap);
void aot_order(nfn& f, u16* ord, u16* pos);//the blocks in the code , from the order they have there (aot_order.cpp)

//---- the rows of ops_*.def by stage ---- (aot_opt.cpp asks each in turn) . cold tail i : by its kind , 16 a stage
#define ECK_FRAME (ECK_AOT + 0)//.. 15
#define ECK_PIPE (ECK_AOT + 16)
#define ECK_SHARE (ECK_AOT + 32)
#define ECK_HLE (ECK_AOT + 48)
#define ECK_LATE (ECK_AOT + 64)
#define ECK_ACC (ECK_AOT + 80)
void a32_sel_pipe_reg(sel_reg_fn* reg);
void a32_sel_share_reg(sel_reg_fn* reg);
void a32_sel_hle_reg(sel_reg_fn* reg);
void a32_sel_late_reg(sel_reg_fn* reg);
void a32_sel_inline_reg(sel_reg_fn* reg);//aot_inline.cpp , no tails
void a32_sel_access_reg(sel_reg_fn* reg);
extern bool a32_time_ctx;//the code gets a frame : the context has the clock (aot_clk_out) , else the time is the jit's call
bool a32_emit_frame(ectx& E, u32 id);
bool a32_emit_pipe(ectx& E, u32 id);
bool a32_emit_share(ectx& E, u32 id);
bool a32_emit_hle(ectx& E, u32 id);
bool a32_emit_late(ectx& E, u32 id);
bool a32_emit_inline(ectx& E, u32 id);
bool a32_emit_access(ectx& E, u32 id);
void a32_sel_note_reg(sel_reg_fn* reg);//aot_note.cpp , no tails
bool a32_emit_note(ectx& E, u32 id);
void a32_emit_frame_tail(ectx& E, u32 i);
void a32_emit_pipe_tail(ectx& E, u32 i);
void a32_emit_share_tail(ectx& E, u32 i);
void a32_emit_hle_tail(ectx& E, u32 i);
void a32_emit_late_tail(ectx& E, u32 i);
void a32_emit_access_tail(ectx& E, u32 i);

//---- the pipe ---- (aot_pipe.cpp)
extern u32 gp_far;//irint : bytes written further than GP_OVER past gp_lim , opened at or past it

//---- what a value costs to make again ---- (M and H nodes : P_share leaves alone what the allocator makes again anyway)
//insns , its operands counted as there already ; RM_NO : not to be made again (reads memory , a slot , time , or too dear)
#define RM_NO 0xFF
#define RM_CHEAP 2//up to this many it's no reason to hold a register over a call , nor to leave a loop for
u32 aot_remake(const nfn& f, u32 id);
//what P_share did , all functions
struct aot_share_stats
{
	u32 val, load, chk, out, step;//values , loads that were another's , tests for ram , values made before a loop , i * m stepped
	u32 front;//the tests in front of a loop
	u32 hstep, hblk, seg;//pointers stepped , over blocks ; those AA_PTR_SEGMENT (or AA_PTR_DOWN , off) would step
	u32 hkey;//.. a loop has only the pointer of
	u32 hdown;//of hstep : down
};
extern aot_share_stats sh_n;
struct pr_stats
{
	u32 load, op, store, again;//pairs ; floats loaded once more that weren't
};
extern pr_stats pr_n;//aot_pairs.cpp
struct aot_unswitch_stats
{
	u32 loops, tests, copies;//loops w/ a copy for each way their tests come out , those tests , the copies
};
extern aot_unswitch_stats uw_n;
extern u32 id_n[4];//P_idiom : x != 0 that is a bit , fields put in , two of a mfcr's , negs gone
extern u32 ea_n;//P_early : stores that went up
extern u32 cb_n[5];//P_copies : words copied at once , P_fold : shifts that are operands , compares w/ 0 that are gone ; copied words written over ; carries that stay
extern bool cb_carry;//(P_fold : ca stays in the host's flags)
extern u32 ca_n;//P_sink : carries made behind the loop
extern u32 kb_n;//P_known : masks that are gone
//---- asked for early ---- (aot_ahead.cpp) ahead's w
#define AH_PTS 3
#define AH_FAR 4095//a load's reach , ah_par.d's
struct ah_par
{
	s32 d;//the number that is loaded : its distance from the list's pointer
	u8 n;//.. bytes
	bool sx;
	u32 k;//an element's bytes
	s32 lo;//what to ask for of it : this word
	u8 pt[AH_PTS];//.. and those so many behind it , 0 : no more
};
static INLINE u64 ah_word(const ah_par& p)
{
	return (u64)(u16)p.lo | (u64)(p.pt[0] | p.pt[1] << 6 | p.pt[2] << 12) << 16 | (u64)p.k << 34 | (u64)(p.d & 0x1FFF) << 46 | (u64)(p.n >> 1 | (u32)p.sx << 2) << 59;
}
static INLINE ah_par ah_parts(u64 w)
{
	const u32 t = (u32)(w >> 59), m = (u32)(w >> 16);
	return { (s32)((u32)(w >> 46) << 19) >> 19, (u8)(1u << (t & 3)), (t >> 2 & 1) != 0, (u32)(w >> 34) & 0xFFF, (s16)w, { (u8)(m & 63), (u8)(m >> 6 & 63), (u8)(m >> 12 & 63) } };
}
bool ah_mul(u32 k, u32* a, bool* neg, u32* s);//how the row makes x * k
static INLINE bool ah_line(const ah_par& p, u32 i, s32* at)//the i-th word a pld is for
{
	*at = p.lo + (i && i <= AH_PTS ? 4 * p.pt[i - 1] : 0);
	return !i || (i <= AH_PTS && p.pt[i - 1]);
}
extern u32 ah_n[2];//elements , steps
//---- notes ---- (aot_note.cpp) what P_note found of each loop
enum
{
	NTW_NOT,//(no write of the pipe in it , or a loop)
	NTW_OK,
	NTW_NONUM,//no number the bytes come by
	NTW_CALL,
	NTW_WAYS,//in or out
	NTW_STORE,
	NTW_OP,//something that isn't known to change nothing
	NTW_POS,//the position isn't held over its head
	NTW_COUNT_,//how often isn't known in front of it
	NTW_BYTES,//not as many on each way , more than NT_PASS
	NTW_SHORT,//.. or too often for a note
	NTW_OFF,//it would , the config has a nonote line for the function
	NTW_COUNT
};
extern u32 nt_n[NTW_COUNT];
extern void (*nt_say)(const nfn& f, u32 h, u32 why, u32 pass, u32 rest);
//its part of aot_pipe_valid : a row that writes w bytes more , a block's end , where ways meet . 0 : fine
struct nv_at
{
	u8 on;//0 none , 1 one , 2 on some of the ways here : an nt_end comes first
	u8 put;
	u32 w, pass;
};
bool nv_row(u32 op);
const char* nv_step(const nfn& f, u32 id, nv_at& a, u32 w);
const char* nv_out(nv_at& a);
const char* nv_meet(nv_at& x, const nv_at& c, bool first, bool* chg);
extern u32 rmk_bad;//rmk rows irint ran whose two sides weren't the same
