#pragma once
//whole program analysis for ahead of time code (docs/dynarec/AOT.md) : nullGC --analyze , NGC_AOT builds only . nothing
//here runs guest code
//
//the stages (aot_main.cpp) , each fills its part of aot_prog and reads what the ones before it left :
//  aot_load    sections , entry , guest ram                                     aot_load.cpp
//  aot_elf     names from an elf (--aot-elf)                                    aot_elf.cpp
//  aot_find    functions , blocks , sites , jump tables                         aot_find.cpp
//  aot_graph   callers , strongly connected components , bottom up order        aot_find.cpp
//  aot_facts   frames , saves , preserved registers , memory classes            aot_flow.cpp
//  aot_sums    summaries up (in out saves mem) and down (live_out)              aot_sum.cpp
//  aot_vars    constants across functions , variants                            aot_var.cpp
//  aot_write   per function and variant : before , after , final , the text     aot_out.cpp
//  aot_report  the program in numbers                                           aot_rep.cpp
//  aot_build   (--aot-build , instead of the last two) all of it as one file    aot_build.cpp
//  aot_inl     calls whose function is made part of the caller                  aot_inl.cpp
//  aot_hle     calls of functions we do ourselves (the config says which)       aot_hle.cpp
//  aot_cost    what each row of the A32 code takes (the rows' notes)             aot_cost.cpp
//  aot_jit     the same of what the jit makes of a function                     aot_jit.cpp
//memory : the program tables are small and stay ; ir is made again per function when a stage needs it (aot_ir) , in the one
//arena the caller has (~20 mb each , so a few at most) , and gone w/ the next
//
//facts are proven or carry the assumption used (AA_* bits , aot_sum.assumed / aot_known.assumed) . not sure : unknown
#include "gc/jit/pass.h"
#include "gc/jit/lift.h"

#define AOT_MAXI 8192//insns per function , a bigger one is reported and skipped (AFN_BIG)
#define AOT_NONE 0xFFFFFFFFu

//a growing array of plain data , never freed but by avfree
template<typename T>
struct avec
{
	T* p;
	u32 n, cap;
	T& operator[](u32 i)
	{
		return p[i];
	}
	const T& operator[](u32 i) const
	{
		return p[i];
	}
};
template<typename T>
T& av_add(avec<T>& v)//zeroed , pointers into v are stale after it
{
	if (v.n == v.cap)
	{
		v.cap = v.cap ? v.cap * 2 : 64;
		v.p = (T*)realloc((void*)v.p, v.cap * sizeof(T));
		verify(v.p != 0);
	}
	memset((void*)&v.p[v.n], 0, sizeof(T));
	return v.p[v.n++];
}
template<typename T>
void av_free(avec<T>& v)
{
	free((void*)v.p);
	memset((void*)&v, 0, sizeof(v));
}

//---- assumptions ----
enum : u32
{
	AA_OS_TRANSPARENT = 1 << 0,
	AA_CONTEXT_PRIVATE = 1 << 1,
	AA_STACK_PRIVATE = 1 << 2,
	AA_CODE_CONSTANT = 1 << 3,
	AA_LR_PAIRED = 1 << 4,
	AA_INDIRECT_ABI = 1 << 5,//not default
	AA_CONFIG = 1 << 6,//a line of the config file (fn / site / gqr / const) , always on
	AA_LOCAL_BOUNDS = 1 << 7,//not default : who has a local's address (or an index into one) keeps to that local
	AA_PS1_SINGLE = 1 << 8,//default w/ --fp fast (aot_config_init) : ps1 is in a float's range , psq_st / psq_l bring it back
	AA_CODE_COMPLETE = 1 << 9,//no other code is loaded : what is found calls , writes , .. all there is
	AA_SP_PAIRED = 1 << 10,//a call comes back w/ r1 as it was
	AA_PIPE_WORDS = 1 << 11,//not default : a word of data that holds the gather pipe's address keeps it , if no store with a known address writes it
	AA_UNKNOWN_ABI = 1 << 12,//not default , to measure : unknown callers read r3 r4 f1 and what the abi preserves , unknown callees the abi's arguments
	AA_HLE_ABI = 1 << 13,//goes w/ a config's hle line (not a strict one) : what a function we do ourselves leaves in a register a call may change is read by nobody but the function that called it
	AA_PTR_SEGMENT = 1 << 14,//not default : an address made of a pointer and a step stays in the pointer's segment
	AA_PTR_RAM = 1 << 15,//not default , to measure : what a pointer points at is ram , not a device
	AA_DIV_DEFINED = 1 << 16,//not default (programs do it) : no x / 0 , no 0x80000000 / -1 : what they give on the console is no value , here the vfp's instead of the interpreter's
	AA_OBSERVED = 1 << 17,//not default : who isn't known is among those that are : a pointer's callee reads what the functions somebody may point at read , their callers what is read after the calls through pointers
	AA_FLOAT_RAM = 1 << 18,//a float loaded or stored is in ram , or goes to a device one by one in the order the code has them : what goes by twos and past others doesn't . a fault there is the end
	AA_PTR_DOWN = 1 << 19,//a pointer that steps down in a loop by 64 kb at most w/ an access every time around doesn't walk past the start of ram
	AA_SIBLING_PRIVATE = 1 << 20,//not default : what a call leaves in a scratch register (not r3 r4 f1) is read by no later call , only by the insns of the functions it came back to
	AA_FCTIW_LOW = 1 << 21,//default w/ --fp fast , safe (aot_config_init) : nobody reads the upper word of what fctiw(z) leaves , which has no defined value
	AA_ROOT_CONSTS = 1 << 22,//default w/ --fp fast (aot_config_init) : a number of initialised data that no store with a known address writes keeps its value , for the steps of a root
	AA_ABI_FPRS = 1 << 23,//not default : f14-f31 as a function leaves them that writes them itself and doesn't bring them back is read by no later call , nor by who saves them itself and expects its own , only by the insns of the functions it comes back to
	AA_RESULT_LAST = 1 << 24,//not default : what a call leaves in r3 r4 f1 is taken by the insns it comes back to or by the next call , or returned w/o another call in between
	AA_DEFAULT = AA_PTR_DOWN | AA_FLOAT_RAM | AA_OS_TRANSPARENT | AA_CONTEXT_PRIVATE | AA_STACK_PRIVATE | AA_CODE_CONSTANT | AA_LR_PAIRED | AA_CONFIG | AA_CODE_COMPLETE | AA_SP_PAIRED | AA_HLE_ABI
};
//"os_transparent stack_private" , "-" for none
const char* aot_assume_str(u32 m, char* buf, u32 cap);

//---- passes that can be left out (config : nopass name) ----
//one more : a bit here , its name in aot_cfg.cpp (kPass) , aot_on(c , bit) where it starts , a line in AOT.md .
//whatever is left out the rest stays correct (aot_fuzz , aot_a32 leave some out at random)
enum : u64
{
	ANP_CONSTS = 1ull << 0,
	ANP_VARIANTS = 1ull << 1,
	ANP_BRANCHES = 1ull << 2,
	ANP_SUMS = 1ull << 3,
	ANP_SAVES = 1ull << 4,
	ANP_JOIN = 1ull << 5,
	ANP_CSE = 1ull << 6,
	ANP_DSE = 1ull << 7,
	ANP_GPRUNS = 1ull << 8,
	ANP_HPTR = 1ull << 9,
	ANP_LEAN = 1ull << 10,//copies for the callers that want little
	ANP_INLINE = 1ull << 11,//small functions in their callers
	ANP_PEEP = 1ull << 12,
	ANP_IDIOM = 1ull << 13,
	ANP_ORDER = 1ull << 14,//loops turned round : the last block of one is one that leaves it
	//docs/dynarec/AOT-STAGES.md , by stage . the ones w/o a row in the table : nothing to leave out yet
	ANP_UNSWITCH = 1ull << 15,//a loop for each way the tests that don't change in it come out
	ANP_FRAME = 1ull << 16,//1 : one native function , calls as host calls
	ANP_ALLOC = 1ull << 17,//2 : one allocator over the function (off : ra)
	ANP_PIPE = 1ull << 18,//3 : the pipe's position over loops
	ANP_CONV = 1ull << 19,//4 : arguments and results in registers
	ANP_SHARE = 1ull << 20,//5 : values over blocks , out of loops
	ANP_HPTRS = 1ull << 21,//5 : host pointers over blocks and loops
	ANP_HLE = 1ull << 22,//6
	ANP_HSAVES = 1ull << 23,//7 : guest saves in the host's frame
	ANP_FCONV = 1ull << 24,//8 : floats over calls
	ANP_PAIRS = 1ull << 25,//two floats at once
	ANP_SINK = 1ull << 26,//2 : values made where they are wanted
	ANP_CHARGE = 1ull << 27,//1 : fewer charges of the time
	ANP_BITS = 1ull << 28,//8 : singles that are only moved are words
	ANP_COPIES = 1ull << 29,//words from ram to the pipe , more than one at once
	ANP_FOLD = 1ull << 30,//shifts into the insns that want them , before there are registers
	ANP_EARLY = 1ull << 31,//what the context wants goes there as soon as nobody else does
	ANP_FCTIW = 1ull << 32,//fctiw : its integer alone
	ANP_ROOT = 1ull << 33,//--fp fast : roots by frsqrte and its steps are vsqrt
	ANP_FUSE = 1ull << 34,//--fp fast : a single's product and sum in one , where that isn't slower
	ANP_KNOWN = 1ull << 40,//masks and extensions that change nothing by what is known over blocks
	ANP_CARRY = 1ull << 41,//ca stays in the host's flags between who makes and who uses it
	ANP_NEAR = 1ull << 42,//a host pointer where it takes as many insns as going without
	ANP_INDEXED = 1ull << 43,//tests for ram in front of a loop for base + what steps
	ANP_AHEAD = 1ull << 44,//pld of elements by a list of their numbers
	ANP_STRIDES = 1ull << 48,//.. of what a long step gets to
	ANP_CMPK = 1ull << 49,//.. a single compared w/ a number for == , where the first is : by its bits
	ANP_UNIT = 1ull << 45,//singles and constants that only pairs read are made by neon , whole registers
	ANP_HIGH = 1ull << 46,//pairs in d16-d30 first
	ANP_FTEMP = 1ull << 47,//the double a fctiw(z)'s integer went through isn't stored into the own frame
	ANP_KEPT = 1ull << 50,//what is only kept for somebody isn't read where it can't be given back
	ANP_VARARGS = 1ull << 51,//f1-f8 of a call that says there are none
	ANP_HALVES = 1ull << 52,//what a result nobody reads was made of , a half of a pair too
	ANP_LANES = 1ull << 53,//a half of a pair nobody reads is anything
	ANP_AGAIN = 1ull << 54,//a float loaded twice , where nothing goes by twos
	ANP_NOTE = 1ull << 55//the numbers of loops that copy vertices by a list , for the gx thread
};

//---- config file ----
enum : u16
{
	ACF_FASTMEM = 1 << 0,
	ACF_CTXSW = 1 << 1,
	ACF_NORET = 1 << 2,
	ACF_GIVEN = 1 << 3,//in / out
	ACF_CARRY = 1 << 4,//registers it only stores , or has an exception look at , are kept for somebody
	ACF_ABI = 1 << 5,//who calls it unknown to us keeps to the abi
	ACF_INLINE = 1 << 6,//part of whoever calls it , whatever that takes , never
	ACF_NOINLINE = 1 << 7,
	ACF_NONOTE = 1 << 8,//its loops tell the gx thread no numbers (aot_note.cpp)
	ACF_ONCE = 1 << 9//nobody goes on behind a call of it but by its return
};
struct aot_cfn
{
	u32 pc;
	u16 fl;//ACF_*
	bool start;//a function if anybody branches there : a line says more of it than nonote
	char name[64];//"" none
	sset in, out;
	u8 hle;//we do it ourselves (aot_hle.h) , 1 + its number
	bool strict;//hle_abi isn't assumed for it
	u16 hcyc;//its cycles , 0 : the table's
	u32 hcrc, hlen;//only if the crc of its first bytes is this , 0 : not looked at
};
struct aot_csite
{
	u32 pc;
	u32 t0, nt;//aot_config.tgt , 0 : none given
	bool abi;
};
struct aot_cconst
{
	u32 addr, val;
};
//fn ADDR variant r3=5 cr1.eq=0 gqr2=7 : one value , those of a line have the same set
struct aot_ckv
{
	u32 pc, set;
	u16 slot;//S_* , bit : as aot_known
	u8 bit;
	u32 val;
};
//access ADDR kind : what a load or a store whose address nobody knows meets . lo <= pc <= hi
enum : u8
{
	ACK_NONE,
	ACK_RAM,//ram , no test
	ACK_MIXED,//ram or not , a test in the code
	ACK_MMIO,//the hardware , by C
	ACK_REG,//.. always the register at reg
	ACK_COUNT
};
struct aot_cacc
{
	u32 lo, hi, reg;
	u8 k;//ACK_*
};
extern const char* const aot_ack_name[ACK_COUNT];
struct xk_key;//(gx/xf/xk_gen.h)
struct aot_config
{
	u32 assume;//AA_*
	u64 nopass;//ANP_*
	u32 variants;
	bool vars_all;//tests : a variant for whatever makes a difference , addresses in ram and one insn too
	bool junk;//the standard entries put junk where an assumption says that nobody reads (aot_junk)
	u8 gqr_set;//bit n : gqr[n] is given
	u32 gqr[8];
	avec<aot_cfn> fn;
	avec<aot_csite> site;
	avec<u32> tgt;
	avec<aot_cconst> con;
	avec<aot_ckv> kv;
	avec<u32> left;//functions the jit runs
	avec<aot_cacc> acc, accr;//access lines : of one insn (by it) , of more than one (what they don't know the first have)
	avec<xk_key> vert;//vertex lines : types of vertices that get a kernel in the file (AOT-FILE.md 1.5)
	char dol[65];//the program it is for , hex digits of its sha-256 , "" any
};
static INLINE bool aot_on(const aot_config& c, u64 pass)
{
	return !(c.nopass & pass);
}
const char* aot_pass_name(u32 i, u64* bit);//the i th of the table , 0 past the last
u64 aot_pass_all();//all their bits
u64 aot_nopass(u64 m);//m and what can't be done without those
void aot_config_init(aot_config& c);//the defaults
void aot_config_free(aot_config& c);
//adds text's lines , false + err ("line 3: ...")
bool aot_config_parse(aot_config& c, const char* text, char* err, u32 errcap);
bool aot_config_file(aot_config& c, const char* path, char* err, u32 errcap);
const aot_cfn* aot_config_fn(const aot_config& c, u32 pc);//0 : none
const aot_csite* aot_config_site(const aot_config& c, u32 pc);
const aot_cacc* aot_config_acc(const aot_config& c, u32 pc);

//---- the program ----
enum : u8
{
	AX_TEXT,
	AX_DATA,
	AX_BSS
};
struct aot_sect
{
	u32 addr, size;
	u8 kind;//AX_*
};

//how a function was found , the first that applies
enum : u8
{
	AF_ENTRY,
	AF_CALL,
	AF_TAIL,
	AF_PTR,
	AF_GAP
};
const char* aot_found_name(u32 k);

//a guest block : ng insns from pc . it ends at a branch or another block ending op (gisa::ends_block) , before another
//block's head , or after GISA_BLK_CAP insns (so ng <= 64) . targets are block numbers in the function
enum : u16
{
	AB_RET = 1 << 0,//ends in blr / bclr , back to the caller (AFN_LRX : if not , AB_LEAVE)
	AB_CALL = 1 << 1,//its last insn is a site (aot_blk.site)
	AB_NORET = 1 << 2,//what it calls doesn't come back
	AB_LEAVE = 1 << 3,//goes somewhere unknown (bctr w/o a table , rfi , a blr to where a pointer says)
	//by what is known at the function's entry (aot_facts)
	AB_DEAD = 1 << 4,//nothing gets here
	AB_YES = 1 << 5,//the conditional branch at its end is always taken , never
	AB_NO = 1 << 6,
	AB_BACK = 1 << 7,//a return of the function can come behind it
	AB_AWAY = 1 << 8//.. or the function goes on somewhere nobody knows : somebody else's registers may be given back there
};
struct aot_blk
{
	u32 pc;
	u16 ng;
	u16 fl;//AB_*
	u32 taken, fall;//block index in the function (0 ..) , AOT_NONE : not in it
	u32 site;//aot_prog.site , AOT_NONE
	u32 jt;//aot_prog.jt , AOT_NONE
};
//calls , tail calls (a branch out of the function) and indirect ones
struct aot_site
{
	u32 pc;
	u32 fn;//the function it is in
	u8 kind;//LE_CALL LE_TAIL LE_IND LE_ITAIL (lift.h)
	bool cond;//conditional
	u32 t0, nt;//its targets (functions) , aot_prog.tgt . LE_CALL / LE_TAIL : one
	bool all;//those are all of them (proven , or assumed) . false : it may go anywhere
	u32 assumed;//AA_* for all
	bool abi;//the config says it keeps to the abi
	u8 hle;//AHS_* (aot_hle.h)
	bool nofp;//cr1.eq is 0 there : it passes no floats (aot_live_up)
	bool inl;//no call in the code : the function is part of this one (aot_inlines)
};
//one that isn't done by ourselves : what is read after it that the function only leaves there
struct aot_hno
{
	u32 pc;
	sset s;
};
//a bctr's table , the blocks it goes to (no doubles) in aot_prog.tgt
struct aot_jt
{
	u32 pc;//the bctr
	u32 table, count;//in memory , entries
	u32 t0, nt;//block indices
	bool all;//nothing else is possible
	bool sure;//.. whatever the calls on the way to it do (find_noret goes by that)
	u32 assumed;//AA_* for all (aot_facts)
};

//---- summaries ----
//a slot known to hold a value
struct aot_known
{
	u16 slot;//S_*
	u8 bit;//of a cr field , one bit only : 1 + it (lt gt eq so) , 0 : all of the slot
	u32 val;
	u32 assumed;//AA_*
};
struct aot_sum
{
	bool ok;//false : unknown , the callers take the call for one that reads and changes everything
	sset in, out;//(AOT.md , call semantics) neither : preserved . out : what no caller needs is in it too
	sset def;//of out : written on every way to a return
	sset chg;//written under it at all : out , and what is brought back
	sset saves, kept;//callee saves (preserved , stored in the frame) ; the ones still needed
	sset live_out;//what the callers may read after it returns , everything if one is unknown
	sset own_out;//of live_out : by insns , not by later calls only (AA_SIBLING_PRIVATE AA_ABI_FPRS AA_RESULT_LAST)
	sset made;//of r3 r4 f1 : written on a way to a return w/o a call behind it , or by who is called last (AA_RESULT_LAST)
	u32 mem[AMC_COUNT];//accesses by class , its own
	u8 mrd, mwr;//classes read / written , w/ all it calls (AMC_* bits)
	u32 assumed;//AA_*
	u32 k0, nk;//aot_prog.known : at entry , whoever calls
	u32 r0, nr;//aot_prog.resume : guest pcs
	u32 nonote;//loops whose numbers the gx thread isn't told because of the config's line (aot_cur.nonote)
};
//a copy of a function for some known values at entry , [0] is always the generic one (nk = 0) : it has every resume point , and
//knows only what all of its variants' callers have too (after a special return a variant goes on in it)
struct aot_variant
{
	u32 fn;
	u32 at;//its place in aot_prog.fn ([0] : fn)
	u32 k0, nk;//aot_prog.known , besides the summary's
	u32 uses, w;//direct calls that name it , w/ 8 for each loop they are in
	bool chk;//nobody calls it so : a caller nobody knows gets there by the check at the standard entry
	bool none;//.. any more , they are all inlined : no code
	bool lean;//knows no more than what it is a copy of : for the callers that read little after it (aot_lean.cpp)
	//what it knows that the generic one doesn't (insns , static)
	u32 psq, gp, mmio, br, ram;
	u32 gone;//insns that can't run
};

enum : u32
{
	AFN_BIG = 1 << 0,//over AOT_MAXI insns : skipped
	AFN_BAD = 1 << 1,//its first insn isn't code
	AFN_NORET = 1 << 2,//never returns
	AFN_CTXSW = 1 << 3,//(aot_facts) saves / loads a register context , setjmp , .. : reads and changes everything
	AFN_CALLERS = 1 << 4,//all its callers are known (given AA_CODE_COMPLETE)
	AFN_REC = 1 << 5,//in a recursive group
	AFN_ONLY = 1 << 6,//its ir is written (--aot-only)
	//aot_find
	AFN_ILL = 1 << 7,//a path of it ends at an illegal insn (it leaves there)
	AFN_DUP = 1 << 8,//has insns another function has too : a shared tail , several entries . each has its own copy
	AFN_CUT = 1 << 9,//a call at its end , not known not to return , w/ another function or no code after it : it leaves there
	AFN_TAKEN = 1 << 10,//its address is in the data , built in code or a branch in code nobody reaches has it
	AFN_LEFT = 1 << 20,//the config leaves it to the jit , or it was refused (--aot-keep-going) : no code of it at all
	AFN_JTX = 1 << 11,//a bctr that looks like a jump table but isn't resolved
	//aot_facts
	AFN_ESC = 1 << 12,//the address of its frame gets out : calls and AMC_PTR accesses may touch the frame
	AFN_HELPER = 1 << 13,//saves or restores its caller's registers in the caller's frame (off r11) , nothing else
	AFN_SARGS = 1 << 14,//reads / writes its caller's frame (arguments on the stack , AMC_UNK)
	AFN_BAL = 1 << 15,//r1 is back at every return
	AFN_LR = 1 << 16,//every return is to the lr it was called w/ (given AA_STACK_PRIVATE : lr_paired holds for it)
	AFN_HLR = 1 << 18,//(aot_hsaves) reads its lr to save it , calls and brings it back , nothing else
	AFN_HALT = 1 << 21,//(aot_live_up) never returns and goes nowhere else : ends in a loop that does nothing for anybody
	AFN_MAIN = 1 << 22,//only the program's start gets to it , by calls and jumps that are all known : nobody was interrupted to run it
	AFN_AGAIN = 1 << 23,//(aot_again) saves where its caller goes on : who loads that comes back behind the call , once more or at all
	AFN_HSP = 1 << 19,//.. : where r1 is isn't known all the way , it saves in the guest's stack
	AFN_LRX = 1 << 17//(aot_find) a blr of it goes to an address it was given or loaded , not from the stack : it leaves there
};
//what a function that stores registers for somebody stores isn't read (aot_fact.keeps)
enum : u8
{
	AKE_OWN = 1 << 0,//by its insns : r14-r31 f14-f31
	AKE_FPR = 1 << 1,//.. all the fprs
	AKE_ELSE = 1 << 3,//it loads a context too : a return of it may be somebody else's , who wants all
	AKE_CFG = 1 << 2//the config says so : whatever it stores , system registers , an exception it raises
};
//proven by aot_facts over the machine code , each callee's first (assumed : what for)
struct aot_fact
{
	bool ok;
	sset pres;//same after a return as at entry : not written , or saved and restored . the callees' counted in . what is not
	//in it may be changed
	u32 frame;//bytes , the most
	u32 ps1;//fprs whose ps1 comes back through psq_st / psq_l : in pres w/ AA_PS1_SINGLE and gqr0 known to be 0
	sset in;//read before it is written , w/ all it calls ; a save that is one (ASV_PURE) reads nothing
	u32 crb;//of the cr fields in in the bits that are
	sset va;//of in : only if cr1.eq says at entry that floats were passed
	sset own;//of in : by its own insns , or those of a function it jumps to (AA_SIBLING_PRIVATE)
	sset def;//written on every way to a return , even if it is the old value again (pres)
	sset chg;//written anywhere in it , w/ all it calls , brought back or not
	sset carry;//read under it only to be kept (a context) , not in in : wanted by whoever it is kept for (aot_sum.cpp)
	u8 keeps;//AKE_*
	bool ins;//in and def are there
	u32 v0, nv;//aot_prog.sv , its saves and restores
	u32 a0, na;//aot_prog.acc , by address
	u8 mrd, mwr;//classes read / written , w/ all it calls (a callee's own frame is not the caller's : no AMC_STACK of theirs)
	u32 assumed;//AA_*
};
//a memory access (an insn , lmw and the like once)
enum : u8
{
	AAC_RD = 1 << 0,
	AAC_WR = 1 << 1,
	AAC_AT = 1 << 2,//addr is known
	AAC_LINE = 1 << 3,//by the config's access line
	AAC_NOT = 1 << 4//.. which is wrong : it is known to be something else
};
struct aot_acc
{
	u32 pc;
	u32 addr;//of AMC_STACK : from r1 at entry (< 0 , signed) , else the guest's
	u8 cls;//AMC_*
	u8 fl;//AAC_*
	u8 size;//bytes , 0 : varies
};
//a register stored in the frame w/ its value at entry , or loaded from there again
enum : u8
{
	ASV_LD = 1 << 0,
	ASV_PURE = 1 << 1,//nothing else reads or writes these words of the frame
	ASV_HELP = 1 << 2,//by a helper (AFN_HELPER) , stays
	ASV_NEED = 1 << 3,//somebody reads what is restored from here
	ASV_GONE = 1 << 4//not done (aot_sums , AIR_AFTER)
};
enum : u8
{
	ASK_REG,//gpr r , 32 lr
	ASK_PS0,//stfd / lfd
	ASK_PS//psq_st / psq_l
};
struct aot_save
{
	u32 pc, at;//at : in the frame , as aot_acc.addr
	u8 size, k, r, fl;
	u32 assumed;//AA_* for ASV_PURE
};
//a guest save that is the host's (aot_hsave.h)
struct aot_hs
{
	s32 at;//from r1 at entry
	u8 slot;
	u32 assumed;//AA_*
};
struct aot_fn
{
	u32 pc, end;//end : after its last insn (there may be holes)
	u8 found;//AF_*
	u32 fl;//AFN_*
	u32 ni;
	u32 b0, nb;//aot_prog.blk , [b0] is the entry
	u32 s0, ns;//aot_prog.site
	u32 c0, nc;//callers : aot_prog.csite (site indices)
	u32 scc, order;//component , place in the bottom up order (aot_prog.order)
	u32 v0, nv;//aot_prog.var
	u32 h0, nh;//aot_prog.hs
	aot_sum sum;
	aot_fact fa;
	//variants are functions of their own behind the others (aot_prog.nbase) , w/ their own blocks , sites , facts , sums
	u32 base, var;//the function it is of , its number there (0 : generic , base is itself)
	//gqrs : it or what it calls may write n (not to bring a context back) ; at every return n is qv[n] , whoever called
	u8 qw, qr;
	u32 qv[8];
};
struct cbuf;
struct aot_pw
{
	u32 addr, val;
	bool wr;//a store with a known address goes there : it's none
};
struct aot_nm
{
	u32 pc, at;//aot_prog.nms
};
struct aot_prog
{
	aot_config* cfg;
	u32 entry;
	u32 mtag;//the mode every function is lifted in (no gqr set : MT_QID 0)
	avec<aot_sect> sect;
	avec<aot_fn> fn;//by address once aot_find is done
	avec<aot_blk> blk;
	avec<aot_site> site;
	avec<aot_jt> jt;
	avec<u32> tgt, csite, order, resume;
	avec<aot_known> known;
	avec<aot_variant> var;
	u32 skipped;//AFN_BIG
	avec<aot_acc> acc;
	avec<aot_save> sv;
	sset obs_in, obs_carry, obs_out;//AA_OBSERVED : what the functions w/ unknown callers read , what is read after the calls through pointers
	sset obs_own;//of obs_out : aot_sum.own_out
	u32 obs_crb;//.. of the cr fields in obs_in the bits
	sset want;//what whoever started the program reads when the entry returns : all of it (tests : less)
	//gqr n is gqr[n] all through the program : nobody writes another value but what restores a context
	u8 gqr_ok;
	u8 gqr_boot;//bit n : gqr n is 0 when the program starts (aot_load)
	u32 gqr[8];
	//r2 , r13 (0 , 1) : the start up code sets them once , nothing else changes them but what restores a context
	bool sda_ok[2];
	u32 sda[2];
	u32 sda_as, gqr_as;//AA_* the two take
	u32 left, pad, text;//text words : in no function (pad : 0) , all of them
	u32 bs0, bb0, bt0;//sites , blocks , targets that aren't variants'
	u32 nbase;//functions that aren't variants , 0 : aot_vars didn't run yet
	bool gq_ok;//aot_fn.qw qr are there
	u8 gq_wr;//gqrs somebody writes (aot_fn.qw of all)
	u32 f64s;//bit n : nobody leaves fn in the context as f32s (aot_late_regs)
	bool cfg_bad;//(a line of the config file names something that isn't there , said)
	avec<aot_pw> pw;//words of data w/ the gather pipe's address
	avec<aot_cacc> acl;//the access lines in use , one a pc (lo) , by it (aot_lines)
	avec<u32> gst;//stores whose pointer comes from one of those , it isn't believed (pipe_words off) : each tests where it goes . by pc
	avec<aot_nm> nm;//names by address (aot_elf) , their text
	avec<char> nms;
	avec<aot_hno> hno;
	avec<aot_hs> hs;
	avec<nir_conv> conv;//fn's (aot_conv.h) , none : all standard
};
void aot_prog_init(aot_prog& p, aot_config* c);
void aot_prog_free(aot_prog& p);
static INLINE u32 aot_nbase(const aot_prog& p)//the functions , w/o the copies behind them
{
	return p.nbase ? p.nbase : p.fn.n;
}
const char* aot_name(const aot_prog& p, u32 pc);//the config's , the elf's , "-"
u32 aot_fn_at(const aot_prog& p, u32 pc);//the function that starts there , AOT_NONE . after aot_find
const aot_sect* aot_sect_at(const aot_prog& p, u32 addr);

//---- stages ----
//the MiSTer's configuration for everything that makes ir , whatever the host is . process wide , there is no way back
void aot_board_config();
//the disc's executable (dol 0) or a .dol into guest ram , after gc_init / gc_reset ; the cpu's state as at boot w/ the
//modes games run in
bool aot_load(aot_prog& p, const char* dol, const char* disc, char* err, u32 errcap);
//names of an elf's symbols , if its sections are what is in memory . false + err : no names
bool aot_elf(aot_prog& p, const char* path, char* err, u32 errcap);
void aot_find(aot_prog& p);
void aot_graph(aot_prog& p);
//what the machine code of each function shows by itself : the frame , saves , preserved registers , memory classes , r2 r13 ,
//resume points , context switches (aot_flow.cpp) . fills aot_fn.fa and sum.saves kept mem r0 nr assumed
void aot_facts(aot_prog& p);
//summaries (aot_sum.cpp) . up : aot_live_up gives fa.in def of fn[i] from its callees' (aot_facts asks , callees first) ,
//then aot_sums down : live_out from what the callers read after their calls , out , the saves nobody needs
void aot_live_up(aot_prog& p, u32 i);
void aot_live_ups(aot_prog& p);//of all , the facts stay (aot_sums : once more , by the live_outs)
//what a site does , all its targets together . false : unknown . pres : what comes back as it was
struct aot_seff
{
	sset in, def, pres;
	sset carry;//aot_fact.carry
	sset own;//aot_fact.own , all of in where it isn't known
	u32 crb;//of the cr fields in in the bits that are read
	u32 assumed;
};
bool aot_site_eff(const aot_prog& p, const aot_site& s, aot_seff* e);
//.. of its carry what is read there : all where no return of the function that calls follows but somebody else's registers may be given
//back (AB_AWAY) , else nothing
sset aot_site_carry(const aot_prog& p, const aot_site& s);
//sibling_private : what s may leave that no later call reads . none : off , no call that comes back , one of a context switch
sset aot_site_priv(const aot_prog& p, const aot_site& s, const aot_seff& e);
//.. an insn that reads everything because somebody else goes on there : a handler , where rfi goes . not the function itself
bool aot_no_reader(u32 g);
//tests : one of the rules for what isn't read is wrong
enum : u32
{
	ARP_KEPT = 1,//what is kept is never read
	ARP_CR1 = 2,//whatever is in cr1 : no floats
	ARP_LANE = 4,//the second half is made of what the first is
	ARP_PTR = 8,//one in two of those a pointer may lead to is forgotten
	ARP_MAIN = 16,//whoever ends in a loop is taken for the program's start , a handler too
	ARP_TAKEN = 32,//what the insns it comes back to read isn't asked (abi_fprs , result_last)
	ARP_MADE = 64,//one result in two is forgotten (result_last)
	ARP_SAVED = 128,//f14-f31 of one that saves them are nobody's either (abi_fprs)
	ARP_THRU = 256,//a result doesn't get past a call that gives registers back (result_last)
	ARP_AGAIN = 512,//nobody comes back through a context (aot_again)
	ARP_HELD = 1024//.. they do , but who is called before it is saved isn't told
};
extern u32 aot_reads_plant;
//.. k , w/o a block behind it : no insn is there , or it calls and another function's code follows
bool aot_no_fall(const aot_blk& k);
const sset& aot_abi_set();//what the abi has a function preserve
const sset& aot_abi_in();//unknown_abi : what an unknown callee , an unknown caller reads
const sset& aot_abi_out();
//what w does to the slots . def : the ones it writes whole
void aot_use_def(const aot_prog& p, u32 g, u32 w, sset* use, sset* def);
void aot_sums(aot_prog& p);
//what is read after each site of fn[i] , w/ its live_out as it is
void aot_after(aot_prog& p, u32 i, void (*f)(void* u, u32 b, const sset& s), void* u);//b : the block it ends
void aot_live_down(aot_prog& p);//aot_sums : the live_outs only
//abi_fprs : reads of f14-f31 that may be meant for what a function left there that nobody is told of . how many , after aot_sums
u32 aot_fprs_read(const aot_prog& p, void (*say)(void* u, u32 fn, u32 pc, u32 regs, u32 from), void* u);
void aot_fprs_say(const aot_prog& p);//.. as lines of the log
void aot_nonote_say(const aot_prog& p, bool only);//the nonote lines , what each did . after the ir ; only : of the AFN_ONLY ones
//the config's junk line , to see in a run that an assumption about code nobody knows is wrong : the scratch registers fn[i] doesn't read
//by it (nor lets through to a caller that does) , those its callers don't . none : nothing is assumed of it
void aot_junk(const aot_prog& p, u32 i, sset* in, sset* out);
//functions that some callers want everything of and others little : a copy for the others (aot_lean.cpp) , after aot_sums . true : there
//are some , facts and sums have to be made again
bool aot_lean(aot_prog& p);
//constants across functions and variants (aot_var.cpp) , after aot_facts : each function's known values , the copies , which one
//each direct call takes . the facts are made again w/ them , aot_sums comes after
void aot_vars(aot_prog& p);
void aot_vars_none(aot_prog& p);//the generic ones only , copies there were are gone
void aot_lines(aot_prog& p);//acl , by the facts' accesses . a line that is wrong : cfg_bad , said
const aot_cacc* aot_line(const aot_prog& p, u32 pc);//0 : none
void aot_prove(aot_prog& p);//aot_facts , aot_vars , aot_sums (again , if they were there)
//small functions in their callers (aot_inl.cpp) , the last of aot_prove : aot_site.inl , aot_variant.none
void aot_inlines(aot_prog& p);
void aot_inl_say(const aot_prog& p);
void aot_vars_say(const aot_prog& p);//totals , what isn't known and why (aot_say)
//what aot_write made , for aot_report
struct aot_tot;
//out and out.sum , ir only of the AFN_ONLY ones . one that is refused (a pass gives up , a validator or the encoder says no) is told in
//t , the rest is still looked at . the .sum is left w/o its end , aot_report's
bool aot_write(aot_prog& p, const char* path, bool jit, aot_tot& t, char* err, u32 errcap);
//the program's part at the end of out.sum , on stdout too
//what it takes to leave the code and come back , in cycles of the host . measured on a pi 4 (1.5 ghz) w/ 3D_sample5 : the run's time
//w/ and w/o AN_GO (390 to 620 , by the run) , w/ and w/o access lines . AN_GO's own is by its insns . a cortex-a9 has other
//numbers , nobody measured them
#define AOX_DISP 500
#define AOX_GO 60
#define AOX_FAULT 11000
//cross : --aot-crossings , 0 : none
bool aot_report(const aot_prog& p, const char* path, const aot_tot& t, const char* cross, char* err, u32 errcap);
//a line of it : "aot:   " in front on stdout , fmt w/ its \n at the end of a line
void aot_say(const char* fmt, ...) NGC_PRINTF(1, 2);
//(aot_main) told what comes next , 0 : nobody listens
extern void (*aot_step)(const char* what);
static INLINE void aot_next(const char* what)
{
	if (aot_step)
		aot_step(what);
}
//the class of the access at pc in fn[i] , AMC_COUNT : there is none
u32 aot_mem_class(const aot_prog& p, u32 i, u32 pc);
//the blocks of the function at fn[i] (aot_find , tests) : follows its branches , calls fall through (not after one that
//doesn't return) . a branch to another known function is a tail call . false : AFN_BIG / AFN_BAD
bool aot_blocks(aot_prog& p, u32 i);

//---- one function's ir ----
//what the lifter is told of the other functions
enum
{
	AIR_BEFORE,//M , nothing : every call unknown , the jit's cleanup passes
	AIR_AFTER,//M , summaries , the variant's constants , the passes of the aot
	AIR_FINAL//H , A32 w/ registers , from AIR_AFTER
};
//what an M ir does , static counts (stats of the header , totals)
struct aot_mcnt
{
	u32 fns, nodes, ctx_ld, ctx_st, mem_ld, mem_st;
	u32 cmp, ca;//compares into a cr field ; carries and overflows (addc .. ovadd , sar_ca)
	u32 call, interp;
};
void aot_count(const nfn& f, aot_mcnt* c);//adds f's
//the ir of p.fn[i] , variant v , in f's arena (f.ar) . false + err : a pass gave up , or the capacities . a stage that looks
//at ir itself calls it w/ AIR_BEFORE
bool aot_ir(nfn& f, const aot_prog& p, u32 i, u32 v, u32 what, char* err, u32 errcap);
//the functions an ir is made of , by their insns (nfn.g) : [0] the one it is of , then the inlined ones , a function as often as it is called
struct aot_in
{
	u32 fn;//aot_prog.fn , the copy the call names . what is known of the insns is that one's (aot_mem_class ..)
	u32 at, up;//the call , in which of them ([0] : AOT_NONE)
	u32 b0, g0;//its first block and insn in the G region
};
//what aot_ir made last , for the passes over it (p 0 : none , nothing is known of the program) . they add the AA_* they go by
//to assumed
struct aot_curt
{
	const aot_prog* p;
	u32 fn;//aot_prog.fn , a variant : its copy
	u64 nopass;
	u32 assumed;
	bool hs;//its saves are the host's (aot_hsave.h)
	bool lines;//the config's access lines count (not in AIR_BEFORE)
	const aot_in* in;
	u32 nin;
	u32 nonote;//loops P_note left as they are , the config says so
};
extern aot_curt aot_cur;
const aot_in& aot_in_of(u32 gi);
bool aot_inlined(u32 gi);//insn gi is an inlined function's
u32 aot_owner(u32 gi);//whose insn gi is , aot_prog.fn
u32 aot_call_pc(const nfn& f, u32 gi);//where the function the ir is of is then : at the call , or at the insn itself
//AIR_AFTER -> AIR_FINAL , in place (aot_a32.cpp)
bool aot_ir_final(nfn& f, char* err, u32 errcap, u64 nopass = ANP_FRAME);//ANP_* left out
//what the registers and the code of an AIR_FINAL cost . n : insns there are , w : estimated runs a call of the function * 64
//(pins_weights)
struct aot_cnt
{
	u32 n;
	u64 w;
};
extern bool an_noram;//--aot-entry-noram : the pointers' tests of the ways in are left out
//the ways in (docs/dynarec/AOT-FILE.md 5) , of one function or all
struct aot_ways
{
	u32 places, std, joined;//where the code can be left : a function's start , where the hot code is entered , the rest are side blocks'
	u32 shared, gone;//of them : in several functions ; besides : not in the program's code
	u32 more;//joined for the side blocks alone
	u32 heads, slow;//loop heads that can be left at , of them those that aren't joined
	u32 vals, way;//values made , bytes
	u32 tests, left;//tests in front , pointers' left out (--aot-entry-noram)
	u32 parts, side;//side blocks , bytes
};
struct aot_a32
{
	aot_cnt ctx_ld, ctx_st, name_ld, name_st;//guest slots in the context , names in the frame
	aot_cnt fill, spill, remat, move;//the allocator's , and moves
	aot_cnt call;
	aot_cnt all;//nodes that are code
	u32 keep, keep_wb;//values over calls in a register , those the context doesn't have (a special return stores them)
	u64 save;//callee saved registers used : hr_units of bank 0 | d8-d15 (bit 16 + d)
	u32 names, nspill;//of the frame
	bool emitted;//the encoder took all of it (a32_emit_t mode 1 ; false : nir_fail_msg says why) :
	u32 bytes, sites;//of code , the sites (calls , exits , block heads' tests) one word each in it ; w/ a native frame all is there
	u32 nat;//it has one : its prologue , calls and returns are rows (sums : functions)
	u32 hot, data;//.. bytes w/o the cold tails , of its records and tables
	aot_ways ways;
	u64 cost;//the estimate the pins are chosen by (aot_a32.cpp)
};
void aot_a32_stats(nfn& f, aot_a32* s, bool emit);
//---- what the rows take ---- (aot_cost.cpp)
//what for . DISP : the shared stubs an exit goes through
enum : u8
{
	AK_CTXLD,
	AK_CTXST,
	AK_NAME,
	AK_PIPE,
	AK_HPTR,
	AK_CONST,
	AK_SPILL,
	AK_FILL,
	AK_CONV,
	AK_CALL,
	AK_RET,
	AK_TIME,
	AK_CHECK,
	AK_CR,
	AK_RAMLD,
	AK_RAMST,
	AK_ALU,
	AK_FP,
	AK_MOVE,
	AK_BRANCH,
	AK_CCALL,
	AK_EXIT,
	AK_DISP,
	AK_FRAME,//(native) prologue , room on the host's stack
	AK_COUNT
};
struct aot_row
{
	u8 kind;
	bool incc;//calls C (not in c)
	u16 pipe;//bytes it sends
	u16 n, cold, c;//insns on the way and off it , cycles of the first (halves)
	u16 sn, sc;//of a stub it goes through
};
struct aot_ksum
{
	u32 n[AK_COUNT], c[AK_COUNT], cold, pipe, incc;
};
struct aot_frm
{
	u32 in, ci, out, co;//insns , cycles (halves) on entry , per ret
};
const char* aot_kind_name(u32 k);
u32 aot_a9_cyc(u32 w);//of an A32 insn , halves
//aot_a32_stats (emit) fills them , for the ir it had last
void aot_rows_clear(const nfn& f);
void aot_row_add(const nfn& f, u32 id, const cbuf& c, u32 l0, u32 l1, bool cold);
void aot_rows_end(const nfn& f);
const aot_row& aot_row_at(u32 id);
void aot_row_note(const nfn& f, u32 id, char* b, u32 cap);
void aot_rows_out(FILE* o, const nfn& f, aot_ksum* t);//a line per block (AOT.md , the .cost file)
void aot_frame(const aot_a32& s, aot_frm* o);
//---- what the jit makes of it ---- (aot_jit.cpp)
void aot_hints_init(const aot_prog& p);
void aot_hints(nfn& f);//those of the insns in f , no others . hint_clear after
void aot_line_hints(const aot_prog& p, nfn& f);//.. of the access lines
bool aot_lines_valid(const nfn& f, const aot_prog& p, char* err, u32 errcap);
void aot_gst_hints(const aot_prog& p, nfn& f);//.. : p.gst's alone
u32 aot_jit_out(FILE* o, const aot_prog& p, u32 i, nir_arena* ar);//its regions , how many
//in all , [0] generic functions [1] variants , of the ones written
struct aot_skip
{
	u32 fn;//aot_prog.fn
	bool bad;//refused , nothing is written then ; else a known limit (AFN_BIG , AFN_BAD)
	char why[256];
};
struct aot_tot
{
	u32 fns[2];//w/ ir
	aot_mcnt m[2][2];//[which] , before and after . a variant's before : the generic one's once more , nobody would have it
	u32 sv[2][2];//saved registers , a lane of an fpr is one
	aot_a32 a[2][2];//sums (keep .. , names , nspill , bytes , cost too)
	u32 kept_fn[2];//functions w/ registers over calls
	u32 rgn;//regions the jit would make
	avec<aot_skip> skip;
	u32 bad;//of those
};
//"nodes 812 -> 604  ctx ld .." , before and after ; the same of the A32 code
void aot_stats_str(const aot_mcnt* m, u32 s0, u32 s1, char* b, u32 cap);
void aot_a32_str(const aot_a32* a, char* b, u32 cap);
void aot_a32_add(aot_a32& d, const aot_a32& s);
//the header's conv , regs , stats lines of the final ir (AOT.md)
void aot_a32_head(const nfn& f, const aot_a32& s, char* buf, u32 cap);
//the G region alone (rgn_form's place) : BF_FN blocks , those of the inlined ones , a BF_SW block per case after them , ends in P_GIR .
//false : too big . inl : calls that are to be inlined are (aot_cur.in)
bool aot_form(nfn& f, const aot_prog& p, u32 i, bool inl);
//the profile up to P_dce , from P_ossa on . new passes go into the first (aot_ir.cpp)
extern const jit_profile kAotMProf, kAotHProf;
//the lift environment's answers (lift.h lift_env) , u = aot_env
struct aot_env
{
	const aot_prog* p;
	u32 fn, var;
	u32 what;//AIR_* : before , nothing of other functions is told
	u8 gqw;//bit n : the function writes gqr n (aot_gqrs)
};//(fn : the copy a variant is , aot_variant.at)
bool aot_eff(void* u, u32 kind, u32 site, u32 target, ir_eff* e);
//slot s at entry : the summary's and the variant's known values , the config's gqrs ; anywhere (!entry) : the config's gqrs
bool aot_known_at(void* u, u32 s, bool entry, u64* v);
//the gqr of each psq in f (aot_form'd) , for aot_gqr_at (aot_gqr.cpp)
void aot_gqrs(const nfn& f, aot_env& v);
//AIR_AFTER : by aot_flow w/ all that is known (constants at entry , r2 r13 , what calls leave) , for aot_gqr_at and
//  aot_head_at  gpr r at the head of block b
//  aot_ea_at    where the access at insn gi goes
//  aot_crb_at   the cr bit the branch at insn gi asks : 0 not known , 1 clear , 2 set
void aot_consts(const nfn& f, const aot_env& v);
bool aot_head_at(void* u, u32 b, u32 r, u32* v);
u32 aot_head_of(u32 fn, u32 gi);//the block that starts w/ insn gi , if something is known there and fn was the last one asked for . ~0 : no
u32 aot_crb_at(void* u, u32 gi);
bool aot_ea_at(void* u, u32 gi, u32* v);
bool aot_gqr_at(void* u, u32 gi, u32 n, u32* v);
u32 aot_skip_at(void* u, u32 pc);
void aot_half_at(void* u, u32 g, u32 w, const u32* live, u32* use);//(aot_sum.cpp)
//the assumptions the ir itself takes , besides the summary's : lr_paired (its rets) , config or what gqr_ok takes (gqrs)
u32 aot_ir_assumed(const aot_prog& p, u32 i);

//---- nullGC --analyze ----
struct aot_args
{
	const char *out, *dol, *disc, *config, *elf;
	const char* crossings;//--aot-crossings : what a run w/ --aot-count wrote , for the .sum
	bool nojit;//the .cost without the jit's regions
	u32 only_lo, only_hi;//--aot-only , 0 0 : all
	const char* build;//--aot-build : the directory , instead of out
	bool keep_going;//.. what is refused is left to the jit , exit code 1
	u32 fp;//--fp , FP_*
	bool cycles_full, irq_keep, gx_strict;//--cycle-checks full , --jit-irq-regs keep , --gx-sync strict or --gx-inline : as the run has them
	bool watch;//--aot-progress (aot_watch.cpp)
};
//"80012340" or "80012340-80012400" (0x allowed)
bool aot_only_arg(const char* s, u32* lo, u32* hi);
//.. --aot-build (aot_build.cpp) , after aot_prove . the exit code
struct aot_id;
struct aot_text;
int aot_build(aot_prog& p, const aot_args& a, const aot_id& id, const aot_text& cfg);
//the exit code , AOX_* (--analyze : 2 also when it can't write)
int aot_main(const aot_args& a);
enum
{
	AOX_OK,
	AOX_LEFT,//--aot-keep-going : there is a file , w/ functions left out
	AOX_ARGS,//the options or the config
	AOX_REFUSED,//by a validator , the linker .. (all of them are in out.sum , no out)
	AOX_WRITE = 5,//no space , or the file can't be written
	AOX_IMAGE,//the program can't be read
	AOX_MEMORY,//--aot-progress : killed for want of memory
	AOX_CRASH//.. : it died of something else
};//.. : 128 + the signal it was stopped by
//a's options over the board's (aot_board_config)
void aot_options(const aot_args& a);
//--aot-progress : aot_main in a process of its own , a line a second about it , nothing left behind however it ends (aot_watch.cpp)
int aot_watch(const aot_args& a);
//.. how far the stage is , n of all . any stage may say it or not
void aot_did(u32 n, u32 all);
//.. so many vertex kernels will be made (the stage AOT_VERT) , said before it begins
void aot_types(u32 n);
#define AOT_VERT "vertex kernels"
