#pragma once
//inside the checker of finished code (aot_a32_valid.h) : values , states , what the rule of a row may ask
#include "aot_a32_dec.h"
#include "aot_a32_valid.h"
#include "gc/jit/a32_regs.h"
#include "gc/jit/hreg.h"
#include "gc/jit/nir.h"

//---- values ---- (aot_a32_expr.cpp) each once , by what it is : two that are the same number are the same . a word , a double (its
//words : xlo xhi) or all of memory
enum : u8
{
	X_NONE,
	X_K,//a
	X_IN,//place a at the block's head
	X_SAVED,//register a as the function was entered (16 + : s register a - 16)
	X_BASE,//r11 : guest memory below it , the context above
	X_SP,//the function's sp w/ its frame made
	X_ANY,//nobody knows (a : which)
	X_JUNK,//nobody asks
	X_AFTER,//what C has left in place b , a : which call (x 1 : table a)
	X_ADD,
	X_NEG,
	X_AND,
	X_OR,
	X_XOR,
	X_SHL,//a by b
	X_SHR,
	X_SAR,
	X_ROR,
	X_RRX,//a , c in b
	X_MUL,
	X_MULHS,
	X_MULHU,
	X_CLZ,
	X_SBF,//x bits of a from b on , signed
	X_BFI,//a w/ x bits of b from c on
	X_SAT,//a in x bits (c : signed)
	X_Z,//a is 0 . this and those behind it : one bit
	X_CY,//a + b + c : its carry
	X_OV,//.. : its overflow
	X_SC,//the last bit a shift of a by b lost (x : AH_*)
	X_SEL,//a ? b : c
	X_LD,//memory b at a , x bytes (16 : signed)
	X_ST,//memory a w/ c at b , x bytes
	X_LO,
	X_HI,
	X_PR,//the double w/ words a b
	X_FP//x (XF_*) of a b c
};
//what floats do to each other : the same of the same is the same . x of X_FP : AV_* and + 8 for doubles , + 16 done by neon ..
enum : u8
{
	XF_V3,
	XF_V3D = XF_V3 + 8,
	XF_N3 = XF_V3D + 8,//(AN_* , of one half)
	XF_ABS = XF_N3 + 16,
	XF_ABSD,
	XF_NEG,
	XF_NEGD,
	XF_SQRT,
	XF_SQRTD,
	XF_SD,//f32 of a double
	XF_DS,
	XF_SI,//f32 of an integer (b : fraction bits)
	XF_SU,
	XF_DI,
	XF_DU,
	XF_IS,//an integer of an f32 (b : fraction bits , c : not toward zero)
	XF_US,
	XF_ID,
	XF_UD,
	XF_NSI,//.. by neon
	XF_NIS,
	XF_CMP,//f32s a b compared , + 1 doubles
	XF_CMPD,
	XF_FLAG,//.. of compare a
	XF_NARROW//an element a kept in range : from c's bytes to half of them (| 256 : a signed one , | 512 : to one)
};
void x_begin();//all of them go
u32 xk(u32 v);
u32 xd(u64 v);
u32 xmk(u32 op, u32 x, u32 a, u32 b = 0, u32 c = 0);
u32 xin(u32 loc);
u32 xany();
bool x_is_k(u32 x, u32* v);
u32 xadd(u32 a, u32 b);
u32 xneg(u32 a);
u32 xsub(u32 a, u32 b);
u32 xand(u32 a, u32 b);
u32 xor_(u32 a, u32 b);
u32 xeor(u32 a, u32 b);
u32 xnot(u32 a);
u32 xsh(u32 t, u32 a, u32 b);//AH_* : by b , a word whose low byte counts
u32 xshk(u32 t, u32 a, u32 k);//by k 0 .. 32
u32 xbf(u32 a, u32 l, u32 w, bool sx);
u32 xbfi(u32 a, u32 b, u32 l, u32 w);
u32 xz(u32 a);
u32 xn(u32 a);
u32 xcy(u32 a, u32 b, u32 c);
u32 xov(u32 a, u32 b, u32 c);
u32 xsel(u32 c, u32 a, u32 b);
u32 xwhen(u32 c, u32 x);//x where c holds
u32 xlo(u32 d);
u32 xhi(u32 d);
u32 xpr(u32 lo, u32 hi);
u32 xfp(u32 op, u32 a, u32 b = 0, u32 c = 0);
u32 xld(u32 mem, u32 at, u32 n);
u32 xst(u32 mem, u32 at, u32 v, u32 n);
//address a = root + k
u32 xroot(u32 a, u32* k);
extern u32 X_junk, X_base, X_sp;
u32 x_text(u32 x, char* t, u32 cap, u32 deep = 5);

//---- places ---- registers , s registers (d0-d31 : two each) , the flags , memory , the host's stack in words from XL_STK0 on (sp is
//XL_SP0 with the frame made) , the context's words
#define XL_S 16
#define XL_N 80//z c v behind it
#define XL_MEM 84
#define XL_EPO 85//the call the context is as it was behind , 0 none
#define XL_FCMP 86//the last compare of floats
#define XL_PLD 87//what was asked for so far
#define XL_STK 88
#define XL_STKN 5120
#define XL_SP0 1024//.. of them are below
#define XL_CTX (XL_STK + XL_STKN)
struct xstate
{
	avec<u32> v;//by place
	avec<u32> log;//place , what it had . who wants to go back to a point does it by this
	const char* who;
};
void xs_init(xstate& s, const char* who);
void xs_block(xstate& s);//all places are what they are at a head
u32 xs_none(xstate& s, u32 loc);//.. where nobody has put anything since
u32 xs_get(xstate& s, u32 loc);
void xs_set(xstate& s, u32 loc, u32 x);
u32 xs_d(xstate& s, u32 d);//a double register
void xs_setd(xstate& s, u32 d, u32 x);
u32 xs_mark(const xstate& s);
void xs_back(xstate& s, u32 mark);
//C ran : call id , what it may have changed of memory and the context
void xs_called(xstate& s, u32 id);
//a word (a byte ..) at an address
u32 xs_load(xstate& s, u32 at, u32 n);
void xs_store(xstate& s, u32 at, u32 v, u32 n);
u32 xs_cc(xstate& s, u32 cc);//does condition cc hold
u32 x_cc(const u32* nzcv, u32 cc);

//---- the machine ---- (aot_a32_exec.cpp)
enum : u8
{
	XE_BAD,//(told)
	XE_AT,//where it was to stop
	XE_BCC,//b<cc> to `to` , cond : when
	XE_B,//to somewhere else : rel says whose
	XE_BL,//.. cond : when (0 : always)
	XE_BLX,//to register r
	XE_JUMP,//pc = x
	XE_TRAP,//udf r
	XE_C//bl to C function ACF_* `to`
};
struct xevent
{
	u8 k;
	u8 r;
	u32 at, to, cond, x;
	const an_rel* rel;//XE_B XE_BL
};
struct xmach
{
	xstate s;
	const av_code* c;
	u32 pc;//an offset in the code
	const u32* rel;//by word : c->rel's index + 1 , 0 none
	const u8* isb;//.. : a block begins there
	const u32* relo;//.. : c->relo's index + 1
	const u32* flt;//.. : c->flt's
	u32 cond;//what it does now it does on this (0 : always)
	bool adr;//r15 may be added to : an offset in the image it is then
	u32 nmem, flt0, fltn;//loads and stores so far , the first one's record + 1 , records
};
//runs up to the next event , or stop (offsets , none : NIR_NOBLK's all ones)
void xm_run(xmach& m, u32 stop, xevent* e);
u32 x_widen(u32 w, u32 h, u32 n, bool sx);
u32 x_narrow(u32 a, u32 b, u32 n, bool from_s, bool to_s);
bool x_bad(const char* fmt, ...) NGC_PRINTF(1, 2);
u32 xm_word(const xmach& m, u32 at);

//---- the rows ---- (aot_a32_rows.cpp) x_row says of the row at what it does to the function's own state (x_get , x_put , x_mem ..) and
//where its code may go two ways . how to add one : AOT.md
#define X_STOP 0xFFFFFFF0u//(no offset : as far as it goes)
struct xflags//n z c v
{
	u32 v[4];
};
bool x_row(const nfn& f, u32 id);//false : no such row
//.. the look at the time behind a call , a return by a register nobody has checked
void x_look(const nfn& f, u32 id, u32 kind, u32 pc);
void x_leave(const nfn& f, u32 id, u32 reg);
//---- what a rule may ask ---- (aot_a32_valid.cpp)
u32 x_get(u32 loc);//the function's : a register , ..
void x_put(u32 loc, u32 v);
u32 x_load(u32 at, u32 n);
void x_store(u32 at, u32 v, u32 n);
void x_store_if(u32 cond, u32 at, u32 v, u32 n);//.. by a store w/ a condition
void x_pld(u32 at);
u32 x_ctx(s32 ofs);//(an offset from mem_base) its address
u32 x_opnd(const nfn& f, u32 id, u32 k);//operand k : a word or a double
u32 x_reg(u32 h);//what hreg h has
void x_clean(u32 h);//.. anything now , the same on both sides
u32 x_spill(u32 k);//the frame's places : spill slot k , a name , a pin's flag
u32 x_name(u32 s);
u32 x_pflag(u32 k);
s32 x_rem(const nfn& f, u32 id);//cycles charged and not run before the row
void x_res(u32 r, u32 v);//result r , once the row is done
void x_flags(const xflags& v);
xflags x_asked();//the last ones (junk where nobody has set any : what comes of it is)
xflags x_sub(u32 a, u32 b);//.. of a - b
bool x_way(u32 cond);//the code asks this here , and nothing else before : every way is gone
bool x_if(const xflags& f, u32 cc);//.. x_way
void x_clob(const nfn& f, u32 id);//what the row says it leaves nothing in (by itself behind the rule)
enum
{
	XC_ALL = 1,//every register comes back : ANT_C , ANT_GPB
	XC_CTX,//.. and only the context's floats have changed
	XC_LEFT//it doesn't come back
};
struct xsite
{
	u8 kind;//ANS_*
	u8 ha;
	u32 gpc, n;
	s32 rem;
	bool extra;//its map has a call's results , or what the function knows of its arguments
};
//the code calls stub `stub` here , with (s) a record like that
void x_stub(const nfn& f, u32 id, u32 stub, const xsite* s, u32 how);
//.. ANT_KEEP , ANT_KEPT : lr is on the stack , C may change every register between them
void x_keep(const nfn& f, u32 id);
void x_kept();
//.. ANT_EE : the msr in r1 is r0 then , or not : the condition that it is
u32 x_ee(const nfn& f, u32 id);
//.. C function cf (aot_cfn.def) . T : its pc and cycles are this insn's , the row's code takes the clock out of r1 again . what it gives : the
//words of r0 , of [sp , #KP_R] for an fp op's
struct xcall
{
	u32 cf;
	u32 a[4], n;//what is in r0 .. , 0 : anything
	bool fp;//(results , operands , aux) : its operands v by class
	u32 v[3], nv;
	bool two[3];
};
void x_c(const nfn& f, u32 id, const xcall& c, u32* v);
//the row's (only) access of guest memory , its record : pos the register w/ the pipe's position (HR_NONE) , go bytes behind it , ord : of a copy (0)
void x_flt(u32 gpc, u32 pos, u32 go, const u8* ord);
//(a side block) it goes on by a branch , at guest address pc (ANS_EXIT) , register reg's (ANS_IND) or the context's npc (ANS_NPC) . false :
//it calls C
bool x_side(const nfn& f, u32 id, u32 kind, u32 pc, u32 reg);

//---- a way in ---- code that makes what is alive somewhere out of the context and goes there (AOT-FILE.md 5.3)
struct xway
{
	avec<u32> at, v;//a place there (an XL_*) , what has to be in it
	avec<u32> no;//it goes away to `out` on each of these , nothing else is asked
	//(ANT_STK) the guest's stack : off this address , from its byte lo to hi , `host` names where that is
	u32 root, host;
	s32 lo, hi;
};
//c : its bytes alone . it begins as the dispatcher leaves it , sp frame bytes above X_sp , and has to come to `to` w/ sp X_sp , all that is
//listed in its place , nothing else in the context or the caller's changed . want lists it , out of the state it begins with (s : by xs_load
//.. , a recipe is what the same loads and operations give) . lr : the dispatcher's
bool av_way(const av_code& c, u32 out, u32 to, u32 frame, u32 lr, void (*want)(void* u, xstate& s, xway& w), void* u, char* err, u32 errcap);
//how the code goes on by itself (an_mod.back , ANT_GO) in the bytes p : where r12 says only if the dispatcher would go there too , as it
//would ; else to it , that finds who it was in lr
bool av_on(const an_mod& m, const u8* p, char* err, u32 errcap);
//way in k of module m at `from` in the bytes p (for address at) , against its recipe : who is turned away goes to `out` (aot_a32_way.cpp)
bool av_res(const an_mod& m, const u8* p, u64 at, u32 k, u32 from, u32 out, char* err, u32 errcap);
