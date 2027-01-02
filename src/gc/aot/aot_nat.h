#pragma once
//functions as host code that calls each other (docs/dynarec/AOT-STAGES.md stage 1) : the code of many , the records of the places
//it may be left at , what a dispatcher needs to enter it . made by a32_emit_t (tmode 3 , nfn.fr) , put together by an_link .
//nullGC doesn't run any of it : aot_a32_stats counts the bytes , the tests have a dispatcher . aot_nat.cpp makes the records ,
//aot_link.cpp the image , aot_ccall.cpp what calls C , aot_run.cpp enters it
#include "aot_late.h"
#include "aot.h"
#include "aot_file.h"
#include "gc/jit/cbuf.h"
struct ectx;

//---- records ----
enum : u8
{
	ANS_CALL,//behind the bl of a call : the callee is in there (its return address finds the record) , or has no code
	ANS_TIME,//a block head or a return : time is up
	ANS_BACK,//(checked) a return : time , or r12 isn't where the call returns to
	ANS_EXIT,//to gpc
	ANS_NPC,//to ctx.npc
	ANS_IND,//to register ha
	ANS_INTERP,//a T function leaves (aot_run.h AN_LEFT) : the context's scyc and npc say when and where to
	ANS_GPB//a burst is full
};
struct an_site
{
	u32 at;//the return address of its bl , an offset in the code
	u32 fn;//an_mod.fn
	u32 gpc;//where the guest is , or goes on
	u32 sm;//an_mod.sm , AOT_NONE no map
	s16 rem;//cycles charged and not run yet
	u16 n;//ANS_TIME at a head : what the head charged (it starts over)
	u8 kind;//ANS_*
	u8 fr;//1 : the function's frame is there , 2 : lr pushed on top of that
	u8 ha;//ANS_IND : a host register
	u32 hs;//an_mod.hst
};
//a site of a function's guest saves (aot_hsave.h aot_hpt) , bits by its list
struct an_hst
{
	u64 own, open;
	s32 sp;
};
//what a way in makes out of the context , each of what is in front of it in the list
enum : u8
{
	ANX_SLOT,//slot s as it is there : a word , a double
	ANX_K,//k , k2 its high word
	ANX_GP,//r11 + k less the bytes the pipe has
	ANX_MEM,//the guest's stack , k from address a on , as slot s is saved there (ps1 .. : a float)
	ANX_ADD,//a + k
	ANX_HP,//a as a host pointer
	ANX_KEY,//a + (a + k as one) : hpkey
	ANX_F32,//double a rounded
	ANX_F64,//float a
	ANX_FIELD,//a cr field's four bits of the word the context has
	ANX_HALF,//word k of double a
	ANX_OP//gisa op s2 of a , b , k the insn
};
struct an_exp
{
	u8 op, s;
	u16 s2;
	u16 a, b;
	u32 k, k2;
};
//where to
enum : u8
{
	ANO_G,//gpr n
	ANO_S,//s , d register
	ANO_D,
	ANO_F,//slot n of the frame , a word , 8 bytes
	ANO_FD,
	ANO_C//slot n of the context : an older value the code reads there again
};
struct an_to
{
	u8 k;
	u16 n, e;//(the expression)
};
struct an_tst
{
	bool ram;//e is less than the ram's size , else e and e2 are the same
	u16 e, e2;
};
#define ANX_NONE 0xFFFFu
//where a function may be entered again : the hot code from at on , once all of it is made
struct an_res
{
	u32 gpc, at;
	u32 fn;
	u32 x0, nx, o0, no, t0, nt;//an_mod.x , to , tst
	u16 ret;//the guest address the function returns to
	s32 clk;//cycles charged ahead there
	bool fr;//the function's frame is there
	bool loop;//a loop's head
	bool opt;//only side blocks come here
	bool out;//it isn't used (an_sides)
	bool test, ram;//it may turn somebody away (an_way) , by a pointer that isn't in ram
};
//.. and where it can't be : the guest's blocks from there on do it (aot_side.cpp)
struct an_unj
{
	u32 gpc, fn;
	u8 why;//ANW_*
	bool loop;
};
//a side block : the guest's insns from pc on
struct an_part
{
	u32 pc, at;
	bool shared;
};
struct an_fn
{
	u32 pc, var;//(AOT_NONE : a thunk , a side block)
	u32 pc0;//.. a side block's all the same
	u32 at, len;//its code , with the cold part
	u32 hot;//.. without
	nir_frame fr;
	u16 pfl, spl;//where the pins' flags and the spill slots are (from sp)
	u32 s0, ns, r0, nr;
	u32 h0, nh;//an_mod.hs
	bool part;//its standard entry isn't the dispatcher's : a side block is (an_sides)
	sset jin, jout;//junk goes there on the way in , out , for who comes by the standard entry (aot_junk)
	bool nosp;//where r1 is isn't known all the way : the frames above it couldn't be told where theirs is
	bool fp;//an insn of it needs msr[fp]
	u32 std, back;//(linked) entered w/ everything in the context (at , or an_thunk's) , behind that one's bl (0 : it has none)
};
//---- for the file ----
//a way in , AFE_* (the standard entries , what aot_enter.cpp's places come to) . sorted by gpc , a pc once
struct an_ent
{
	u32 gpc, at;
	u8 fl;
};
//an access of guest memory that may fault (the emitter's , one each ; aot_file.h FAUL , aot_run.h aot_flt_at) . sorted by at
struct an_flt
{
	u32 at, gpc;
	s16 rem;
	u8 pos;//the gpr w/ the pipe's position , 0xFF none
	u8 go;//bytes behind it
	u8 ord[4];//gpcp : the k-th word the guest reads , 4 bits each , the low ones first . all 0 : as they lie
	u8 said;//it has to be ram (AFL_*)
};
//what is left to the loader
struct an_reloc
{
	u32 at;
	u8 kind;//AFR_*
	u32 v;//AFR_CALL : an_cfns , AFR_POOL : words
};
//what an_link fills in
enum : u8
{
	ANR_BODY,//b / bl to function (pc , var) , through a thunk if its convention isn't the one the caller has in mind
	ANR_STUB,//.. to a stub
	ANR_ENT,//.. to the way in at guest address to
	ANR_TABLE//movw / movt register var : table (its address less its lowest guest pc)
};
struct an_rel
{
	u32 at;
	u8 kind;
	u32 to, var;
	u32 cv;//ANR_BODY : an_mod.cv , what is in registers there and when it is back
};
struct an_tab
{
	u32 lo, n;//guest words lo .. lo + 4 n
	u32 w0;//an_mod.tw , offsets in the code (0 : none)
};
enum
{
	ANT_C,//the one that saves every register and asks an_c
	ANT_TIME,//.. for a look at the time (ANS_TIME) : a slice's end where nobody wants anything it does alone
	ANT_KEEP,//what C may change goes below sp (aot_ccall.cpp KP_*)
	ANT_KEPT,//.. comes back
	ANT_GPB,//a burst is full : what ANT_C does , but for the ring as a rule by itself
	ANT_EE,//msr r1 -> r0 : done and eq , if only ee rises and no interrupt waits , nor may one be found (r2 r3 are lost)
	ANT_CALLI,//to guest address r12
	ANT_GO,//.. with everything in the context and nobody above : as the dispatcher enters it , if it's a way in and there is time
	ANT_LATE,//the context's f32s are f64s , every register as it was
	ANT_STK,//(a way in) r0 : where the guest's address r0 is , 4 kB to both sides too , or a copy of it ; r1-r3 ip are lost , lr is an_mod.back
	ANT_LOOK,//.. fN is , ip : its mark , ip d7 and the flags are lost (one for each)
	ANT_COUNT = ANT_LOOK + LT_N
};
//ANT_KEEP's : what saves for a cold tail that keeps every register has below sp : operands , results , then r0-r3 r12 the flags , d0-d7 , d16-d31 .
//lr right above that (the tail's push)
enum
{
	KP_A = 0,
	KP_R = 24,
	KP_G = 40,
	KP_D = 64,
	KP_LR = KP_D + 24 * 8
};
//a stub's bl before an_link : ANB_STUB | k , k what aot_cost.cpp takes it for (e_site's kinds , 10 a few insns , 12 a burst)
#define ANB_STUB 0xEBF00000u
//a call of C before it has an address : ANB_CALL | ACF_*
#define ANB_CALL 0xEBE00000u
//its ways in : places , of them standard entries , joined , of more than one function ; addresses nobody has code at ; the values and
//tests of those joined , their bytes , the side blocks and theirs
struct an_mod
{
	cbuf c;
	avec<an_fn> fn;
	avec<an_site> site;//sorted by at (an_link)
	avec<an_res> res;
	avec<an_unj> unj;
	avec<an_part> part;
	aot_ways st;
	avec<u32> place;//where it can be left , w/ code of ours : each has to have a way in (an_ents)
	avec<u32> away;//.. and nobody has code there . sorted , like that one an_sides'
	avec<an_exp> x;
	avec<an_to> to;
	avec<an_tst> tst;
	avec<an_rel> rel;
	avec<an_tab> tab;
	avec<u32> tw;
	avec<u64> sm;//lists as the ir's pool has them
	avec<nir_conv> cv;
	avec<nir_hs> hs;
	avec<an_hst> hst;
	avec<an_ent> ent;
	avec<an_flt> flt;
	avec<an_reloc> relo;//sorted by at
	avec<af_text> text;//the guest's code each function was made of , its runs (no crc yet)
	avec<af_wait> wait;//(linked) the cold area's pieces , by at
	u32 nthunk, thunks;//between conventions : how many , their bytes
	u32 stkb;//ANT_STK's an_mod.back
	u32 goj;//ANT_GO's jump
	u32 unone;//who fails a way's test and has no side block stops there
	u32 none;//no code for a call's target , r12
	u32 data, nfill;//(an_base) the tables' words begin there ; so many of rel are filled in
	u32 stub[ANT_COUNT], enter, back;//(offsets) the way in , where a function entered by the dispatcher returns to
	u32 lo, n;//the guest code calli knows (lo a multiple of 4096) : the table the loader makes
	u32 cold;//(an_base) the cold area begins there : side blocks and ways in , a piece each , loaded when somebody goes there . 0 : not yet
	u32 fault;//.. the stub the handler sends a fault to
	u32 miss;//.. who isn't in calli's table
	u32 room;//of the host's stack , for the frames : a32_stk leaves when it's used up
	u16 mtag;
	u32 entry;//where the program starts (an_add : the first function)
	u32 as;//AFI_* (an_known)
	u32 made;//(linked) a number for this link
	bool linked;
	char why[96];//(it isn't)
	bool chk;//nir_frame.chk of all
};
void an_init(an_mod& m, u8* p, u32 cap, u64 at);
void an_free(an_mod& m);
//f (P_frame'd) behind what is there . false : not encodable
bool an_add(an_mod& m, nfn& f, u32 var);
//what is there from the start : behind the functions the stubs , tables , their branches , a way to the interpreter for each callee that
//isn't here . no function is added behind that . [lo , lo + 4 n) : the guest's code
bool an_base(an_mod& m, u32 lo, u32 n);
//that , if an_sides hasn't done it (for the same code) , and the cold area
bool an_link(an_mod& m, u32 lo, u32 n);
void an_cstubs(an_mod& m);//its first part : ANT_C .. ANT_LATE (aot_ccall.cpp)
#define AN_SAVED 0x1FF0u//r4-r12 : what the way in keeps for C
//the side blocks (aot_side.cpp) , once all functions are in m . false : err says which place has no way in
//only : the numbers of that function alone (aot_prog.fn , what is in m then) , AOT_NONE
//what : the functions' (AIR_AFTER : saves nobody needs aren't done)
bool an_sides(an_mod& m, const aot_prog& p, u32 what, u32 only, char* err, u32 errcap);
bool an_shared(u32 pc);//(while it runs) more than one function has it
bool an_side_go(u32 pc);//a branch of one : straight to the next (false : nobody has code there)
bool an_add_side(an_mod& m, nfn& f);
void an_known(an_mod& m, const aot_prog& p);//(linked) AFE_KNOWN of its ways in , an_mod.as
bool an_ents(an_mod& m);//an_mod.ent , the ways' code (an_link) . false : an_mod.why
s32 an_body(const an_mod& m, u32 pc, u32 var);//an_mod.fn , -1 none
bool an_told(const nir_conv& v);//an argument is CVF_TOLD (lr)
//bytes the records would take in a file : a site 12 (its place , pc , cycles , map , frame) , 8 more for what C does there , an entry
//12 , the lists' words 4 and 8 for those w/ a constant , equal lists once
u32 an_data(const an_mod& m);

//---- the registers of P_frame'd or allocated code ---- (aot_frame.cpp)
//the gprs node id reads (its map's too) and writes ; its map's alone ; at each block's end those another block still reads
void an_gprs(const nfn& f, u32 id, u32* use, u32* def);
u32 an_gmap(const nfn& f, u32 id);
void an_live(const nfn& f, u32* out);

//---- by a32_emit_t ---- (E : its state)
struct an_lay
{
	u32 spl, pfl, syn, slots;//from sp (bytes) , all in slots of 8 bytes
	u16 nm[S_SYN_END - S_SYN0];//a name's slot from syn on
};
void an_layout(const nfn& f, an_lay& l);
void an_begin(ectx& E);
void an_node(ectx& E, u32 id, bool after);//before and after its code : places to enter at
void an_cold(ectx& E);//its hot part is done
bool an_end(ectx& E);
bool an_framed(const ectx& E);//the frame is there in the block it is at
//bl , or b , to function aux of node id , or to guest address r12
void an_call(ectx& E, u32 id, bool dir, bool lk);
void an_leave(ectx& E, u32 id, u32 kind, u32 gpc);//ANS_EXIT _NPC _IND (gpc : the register that has it)
//ANS_TIME _BACK , if cc . false : lr has something , it has to be a cold tail (AC_AL)
bool an_look(ectx& E, u32 id, u32 kind, u32 gpc, u32 n, u32 cc);
void an_table(ectx& E, u32 id);//its aux's register : node id's table
bool an_sees(u32 op, u32 w);//C for op (OP_h_interp : insn w) sees f0-f13 in the context
void an_c_site(ectx& E, u32 id, u32 kind, u32 r, u32 pc_k, u32 d0, u32 d1);//e_site's
//out of a cold tail , every register is kept
void an_c_fp(ectx& E, u32 id, u32 op, u32 aux, const u8* ha, const u8* hr);//rt_a32_evall's
void an_c_note(ectx& E, u32 id, u32 pos, u32 passes, u32 pass, u32 rest);//an_note
void an_c_acc(ectx& E, u32 id, u32 op, u32 ea, u32 v, u32 aux, u32 r);//M op op , its value to gpr r (HR_NONE : none) , no v : aux
void an_c_gst(ectx& E, u32 id, u32 op, u32 ea, u32 v);//store op of gpr v at gpr ea
void an_c_al4(ectx& E, u32 id, u32 ea, u32 aux, u32 go);//raises . go : bytes a run has put in the pipe so far
void an_c_gp(ectx& E, u32 id, bool miss);
//to an_cfns[cf] by its class , its operands are in registers (r0-r2 d0 d1 ; T : r0 r1) , as is its result behind it
void an_ccall(ectx& E, u32 id, u32 cf);
void an_call_c(cbuf& c, avec<an_reloc>& r, u32 cf);//its bl alone
extern an_mod* an_cur;//the module a32_emit_t adds to
//.. for aot_ccall.cpp's
//bl to the one that asks an_c . k : what it costs (e_site's kinds) . keep : lr has something , or it is the only place of the return
//address
an_site& an_to_c(ectx& E, u32 id, u32 kind, u32 gpc, s32 rem, u32 k, bool keep);
u32 an_stub_of(u32 kind, u32 gpc);//the stub that one calls
s32 an_rem(const ectx& E, u32 id);//cycles charged and not run before node id
void an_clocked(ectx& E, u32 id, s32 rem, bool before);//aot_enter_valid.cpp has to count the same

//---- entries ---- (aot_enter.cpp , aot_enter_valid.cpp , aot_rcp.cpp)
struct an_pt
{
	u32 id;//before or after this node
	bool after;
	bool opt;//no place to be left at : a side block may go on there
	u32 gpc;
	u8 why;//ANW_* , 0 : there is a way in
	bool shut;//.. and there won't be
	u16 ret;//the guest address the function returns to , ANX_NONE : nobody asks
	s32 clk;//cycles the code has charged ahead of the guest there : the way in does too
	avec<an_exp> x;
	avec<an_to> to;
	avec<an_tst> tst;
};
enum : u8//no way in , because
{
	ANW_OK,
	ANW_WAYS,//the guest gets there w/o coming by here
	ANW_MARK,//between a single in the context and its mark (aot_late.h)
	ANW_VALUE,//a value nothing there says
	ANW_TEST,//.. of a test for ram
	ANW_RET,//.. of where it returns to
	ANW_NOSP,//where r1 is isn't known all the way
	ANW_SHARED,//code of more than one function
	ANW_COUNT
};
void an_pt_free(an_pt& p);
//behind the calls , at the heads that look at the time and behind the insns that may leave : id , after , gpc
void an_points(const nfn& f, avec<an_pt>& pt);
//what each of those n makes of the context (x , to , tst , ret , or why not) , and that and the function's own maps against its code , by
//nothing of who made it (aot_enter_valid.cpp) . false : err says which node and what
bool an_enter_valid(const nfn& f, const an_lay& l, an_pt* pt, u32 n, char* err, u32 errcap);
extern void (*an_turn)(an_pt* pt, u32 n);//(tests) to what is made before it is looked at
//m.res[k] as code , its tests that fail go to `no` . false : it takes more registers than there are
bool an_way(an_mod& m, u32 k, u32 no);
//.. as text
const char* an_way_str(const an_exp* x, const an_to* o, u32 no, const an_tst* t, u32 nt, u16 ret, char* p, u32 cap);
extern bool an_nojoin;//(tests) no place is joined
//cycles charged and not run at node id of the function it saw last , before its insn or after it
s32 an_enter_rem(u32 id, bool after);

//cycles charged ahead of (> 0) or behind what ran , at each node (by id) , w/ the rows' own amounts . false : two ways to a block don't
//agree , or it isn't 0 where the time is looked at or handed on (heads , calls , returns)
bool an_bias(const nfn& f, s32* at, char* err, u32 errcap);

//---- in memory ----
//a linked module as the file has it (aot_build.cpp) . false : err (something doesn't fit)
bool an_pack(const an_mod& m, aot_mod* o, char* err, u32 cap);
void an_unpack(aot_mod* o);//what it allocated
u32 an_pack_map(const u64* e, u32 hst, u32* t);//list e as AFM_* words , how many (256 at most , 0 : more)
//(aot_way.cpp)
//AFE_NOFP of its ways in
void an_nofp(an_mod& m);
//m through aot_run (linked again : started again) , for ctx.pc . false : no way in there
bool an_run(an_mod& m);
const an_ent* an_entry(const an_mod& m, u32 pc);
bool an_start(an_mod& m, char* err, u32 cap);//.. , not armed yet
void an_gone(const an_mod& m);//.. it isn't there any more
void an_look(cbuf& c, u32 r);//ANT_LOOK
//what its fault record says of ram (AFL_*)
static INLINE u8 an_said(const nfn& f, u32 id)
{
	if (f.n[id].op == OP_a32_ahead)
		return AFL_AHEAD;
	const u32 fl = f.gidx[id] < f.ng ? f.g[f.gidx[id]].gfl : 0u;
	return !(fl & GF_SAID) ? AFL_NONE : fl & GF_MOVED ? AFL_MOVED
	                                                  : AFL_SAID;
}
//a row that calls a stub
void an_stub(ectx& E, u32 k, u32 cost = 9);
