#pragma once
//nir : the dynarec ir (docs/dynarec/DESIGN.md sec. 3-6) . one 16 byte node for guest (G) , mid (M) and host (H) ops ,
//the level belongs to the op . operands are guest slot names (non ssa) , node values (ssa) , immediates , blocks ,
//host regs . a region (nfn) is structure of arrays in a fixed arena , reset per compile (no heap in the compile path)
//c++17 , gcc 7 safe . the op rows are in nir_ops.inc (ops_*.def) , src/gc/jit/README.md has the module map
#include "types.h"
#include "gc/gekko/gisa.h"

//---- levels , types ----
enum ir_lvl : u8
{
	L_G,//guest , one node per gekko insn , generated from gisa_ops.def , aux = the word
	L_M,//mid , lifted
	L_H//host (P2+)
};
enum ir_ty : u8
{
	T_NONE,
	T_I1,
	T_I8,
	T_I16,
	T_I32,
	T_I64,
	T_F32,//f32 bits
	T_F64,//f64 bits
	T_V2F64,//host level pairs only
	T_V2F32,//a pair of f32 , ps0 the high word , ps1 the low one (guest memory's order)
	T_CR4,//cr field nibble , lt 8 gt 4 eq 2 so 1 (cr_pack order)
	T_PTR,//host pointer
	//vectors (nir_vec.h , vertex kernels only) , the elements of a q register , of any d register
	T_V4F32,
	T_V4I32,
	T_V8I16,
	T_V16I8,
	T_D2F32,
	T_D2I32,
	T_D4I16,
	T_D8I8,
	T_ANY,//op rows only : the node's ty decides
	T_UNK,//op rows only : a value of any type , not checked (host call rows : helper arguments)
	T_COUNT
};

//---- operand word ----
//kind:3 | payload:29 , 0 is K_NONE
typedef u32 opnd;
enum opk : u32
{
	K_NONE,
	K_VAL,//[15:0] node , [16] result # , [17] KILL (last use , ra) , [18] WEAK (state map use) , [22:19] a half or lane (nir_vec.h)
	K_SLOT,//[8:0] guest slot or synthetic region name , a use (or st_slot's target) , never a def
	K_IMM,//[28:0] signed
	K_POOL,//[15:0] index into the u64 pool : wide imms , f64 consts , lists (phi , call args)
	K_BLK,//[15:0] block
	K_HREG,//[7:0] {class:3|reg:5} , a host register named in the operand (pre-coloured , hreg.h)
	K_EXT//[15:0] helper / stub id
};
#define OPK_SHIFT 29
#define OV_RES1 (1u << 16)
#define OV_KILL (1u << 17)
#define OV_WEAK (1u << 18)
#define IMM_MIN (-(1 << 28))
#define IMM_MAX ((1 << 28) - 1)
static INLINE u32 okind(opnd o)
{
	return o >> OPK_SHIFT;
}
//w/o what a use says of it . only a value has those bits : in a number they are the number's
static INLINE opnd o_bare(opnd o)
{
	return okind(o) == K_VAL ? o & ~(OV_KILL | OV_WEAK) : o;
}
static INLINE u32 opay(opnd o)
{
	return o & ((1u << OPK_SHIFT) - 1);
}
static INLINE opnd mk_op(u32 k, u32 p)
{
	return (k << OPK_SHIFT) | (p & ((1u << OPK_SHIFT) - 1));
}
static INLINE opnd mk_val(u32 id, u32 res)
{
	return mk_op(K_VAL, (id & 0xFFFF) | (res ? OV_RES1 : 0));
}
static INLINE opnd mk_slot(u32 s)
{
	return mk_op(K_SLOT, s & 0x1FF);
}
static INLINE opnd mk_imm(s32 v)
{
	return mk_op(K_IMM, (u32)v);
}
static INLINE bool imm_fits(s64 v)
{
	return v >= IMM_MIN && v <= IMM_MAX;
}
static INLINE opnd mk_blk(u32 b)
{
	return mk_op(K_BLK, b & 0xFFFF);
}
static INLINE opnd mk_pool(u32 i)
{
	return mk_op(K_POOL, i & 0xFFFF);
}
static INLINE opnd mk_ext(u32 i)
{
	return mk_op(K_EXT, i & 0xFFFF);
}
static INLINE opnd mk_hreg(u32 h)
{
	return mk_op(K_HREG, h & 0xFF);
}
static INLINE u32 val_id(opnd o)
{
	return o & 0xFFFF;
}
static INLINE u32 val_res(opnd o)
{
	return (o >> 16) & 1;
}
static INLINE s32 imm_val(opnd o)
{
	return (s32)(o << (32 - OPK_SHIFT)) >> (32 - OPK_SHIFT);
}
static INLINE u32 blk_id(opnd o)
{
	return o & 0xFFFF;
}
static INLINE u32 slot_of(opnd o)
{
	return o & 0x1FF;
}
static INLINE u32 pool_idx(opnd o)
{
	return o & 0xFFFF;
}

//---- node ----
struct irn
{
	u16 op;//level = kOps[op].lvl
	u8 ty;//type of result 0 (result 1's from the op row)
	u8 fl;//NF_*
	opnd a[3];//variadic ops put a K_POOL list in a[2] (or their only list operand)
};
static_assert(sizeof(irn) == 16, "irn");
//node flags
enum : u8
{
	NF_DEAD = 1 << 0,
	NF_COLD = 1 << 1,
	NF_SITE = 1 << 2,
	NF_SYNC = 1 << 3,
	NF_NORC = 1 << 4,//G : the Rc cr update is dead (g dead flag elim)
	NF_NOCA = 1 << 5,//G : the ca write is dead
	NF_NOOV = 1 << 6,//G : the ov/so writes are dead
	NF_FUSED = 1 << 7,
	//H : result 0 / 1 was given its register before ra (a pin's , pins.h ; ra keeps it) . the G only bits again
	NF_PIN0 = NF_NOCA,
	NF_PIN1 = NF_NOOV
};

//---- op rows ----
//eval : the canonical semantics (folding , irint , call lowering) . r[0..1] results , a[0..2] operand values (zero
//extended to their type , imm sign extended then masked) , aux the node's aux . irint masks the results to their types
typedef void ev_fn(u64* r, const u64* a, u32 aux);
//"no eval" in the rows , declared , never defined
ev_fn ev_none;

//op flags
enum : u32
{
	OF_PURE = 1 << 0,//result only from operands + aux , no side effect : eval folds it , dce drops it
	OF_COMM = 1 << 1,//commutative
	OF_TERM = 1 << 2,//block terminator (last node of an M block , one per block)
	OF_EXIT = 1 << 3,//may leave the region (exits , interp , OF_TRAP ops)
	OF_SYNC = 1 << 4,//guest state must be canonical in the context before it (dirty slots flushed)
	OF_CALL = 1 << 5,//calls into the emulator
	OF_TIME = 1 << 6,//observes time , sched_cyc is exact for it (and ctx pc/npc are its insn's)
	OF_MEMR = 1 << 7,//reads guest memory (mmio reads see time : memory rows set OF_TIME too)
	OF_MEMW = 1 << 8,
	OF_TRAP = 1 << 9,//may raise a guest exception (ctx.exc_taken) , the region exits at ctx.npc after it
	OF_SITE = 1 << 10,//fastmem site (P3)
	OF_PHI = 1 << 11,
	OF_SLOTR = 1 << 12,
	OF_SLOTW = 1 << 13,
	OF_SIDE = 1 << 14,//other side effects , never dropped
};
//operand kinds a row allows (signature tokens , see op_row)
enum : u8
{
	AK_NONE,
	AK_VAL,//typed value : K_VAL , K_IMM (ints) , K_POOL (wide consts) , K_SLOT (slot mode uses) , K_HREG
	AK_IMM,//#ty : K_IMM / K_POOL only
	AK_SLOT,//slot : K_SLOT
	AK_BLK,//blk : K_BLK
	AK_EXT,//ext : K_EXT
	AK_LIST,//list : K_POOL list (pool[i] = count , then the opnds)
	AK_OPT = 0x80//'?' suffix , may be K_NONE
};
struct op_info
{
	const char* name;
	u8 lvl;
	u8 na, nr;//operands , results
	u8 bad;//signature didn't parse (static_assert'd 0)
	u8 ak[3];//AK_*
	u8 at[3];//ir_ty , T_ANY : the node's ty
	u8 rt[2];
	u32 fl;//OF_*
	ev_fn* eval;//0 : irint handles it (control , slots , interp) or no eval yet
};

//op ids . the G ops are the gisa ids (OP_g_<name> == gisa::GOP_<name>) , OP_g_invalid a word nothing decodes to
enum nir_op : u16
{
#define X(n, m, p, f, mm, v) OP_g_##n,
#include "gc/gekko/gisa_ops.def"
#undef X
	OP_g_invalid,
#define OP(n, l, s, f, e) OP_##n,
#include "nir_ops.inc"
#undef OP
	OP_COUNT
};
static_assert((u32)OP_g_invalid == (u32)gisa::GOP_INVALID, "G op ids are gisa ids");
#define OP_M_FIRST (OP_g_invalid + 1)
//the host rows (ops_h.def , ops_x64.def) are the last ones
#define OP_H_FIRST OP_h_copy
//eval hooks , the rows name them
#define OP(n, l, s, f, e) ev_fn e;
#include "nir_ops.inc"
#undef OP

extern const op_info kOps[OP_COUNT];
static INLINE const op_info& opi(u32 op)
{
	return kOps[op];
}
static INLINE bool is_gop(u32 op)
{
	return op < OP_M_FIRST;
}
const char* op_name(u32 op);
//OP_COUNT if no such name
u32 op_find(const char* name, u32 len);
//result type of r (0/1) of a node
u32 res_ty(const irn& n, u32 r);

//---- guest slots ----
//the guest state the lifters name (K_SLOT) , ld_slot/st_slot move it from/to the context (slot_ld/slot_st)
enum gslot : u16
{
	S_GPR = 0,//32 , i32
	S_PS0 = 32,//32 , f64 , fpr lane ps0
	S_PS1 = 64,//32 , f64 , lane ps1
	S_CR = 96,//8 , cr4 fields
	S_CA = 104,//i1
	S_OV,//i1
	S_SO,//i1
	S_LR,//i32
	S_CTR,//i32
	S_FPSCR,//i32 , written only by block ending ops (+ interp)
	S_GQR = 110,//8 , i32 , mode (mtag) , read only for translated code
	S_MSR = 118,//i32 , read only (mtmsr/rfi/sc end the block , via interp)
	S_HID2,//i32 , read only
	S_XERBC,//i8 , xer byte count
	S_GUEST_END,
	S_SYN0 = 256,//synthetic region names (out of ssa , loop counters) , irint keeps them in its frame
	S_SYN_END = 512
};
//slot flags
enum : u8
{
	SL_RO = 1 << 0,//changes only through block ending ops / interp
	SL_SYN = 1 << 1
};
struct slot_info
{
	s16 ofs;//CTX_OFS (from mem_base) , 0 for synthetic names
	u8 ty, fl;
};
slot_info slot_inf(u32 s);
//context <-> value (zero extended to the slot type) , synthetic names are not in the context (irint)
u64 slot_ld(u32 s);
void slot_st(u32 s, u64 v);
//"r3" "f3.0" "cr2" "ca" .. "s5" , buf >= 16 , returns buf
const char* slot_name(u32 s, char* buf);
//S_SYN_END if no such name
u32 slot_find(const char* name, u32 len);
//the cr field / gpr / .. of a gisa regset bit (helpers for lifters and passes)
static INLINE u32 s_gpr(u32 r)
{
	return S_GPR + r;
}
static INLINE u32 s_ps0(u32 r)
{
	return S_PS0 + r;
}
static INLINE u32 s_ps1(u32 r)
{
	return S_PS1 + r;
}
static INLINE u32 s_cr(u32 f)
{
	return S_CR + f;
}

//---- exits ----
//exit kinds (exit / exit_npc / exit_ind a[0]) [NDC sec. 5] , irint_run returns them
enum : u32
{
	EK_FIXED,//direct , not a call
	EK_COND,//side exit (not taken / taken bc out of the region)
	EK_CALL,//bl
	EK_IND,//bcctr/bclr w/o lk , rfi
	EK_INDCALL,
	EK_RET,//blr
	EK_CSC,//mode changed (mtmsr , rfi , isync ..)
	EK_EXC,//exception (exc_taken) , pc = ctx.npc
	EK_PRECOND,//guard failed at entry
	EK_STOPB,//test mode : the region stops before a 'b .' , the dispatcher stops the cpu (gc_set_test_mode)
	EK_EVENT,//irint : a block head inside the region found time up , pc = that block
	EK_IDLE,//an idle loop's back edge (RF_IDLE , region.h) : pc = its head , idle_exit may skip to the next event
	EK_COUNT
};

//---- region ----
#define NIR_JIT_MAXN 8192//nodes
#define NIR_JIT_MAXB 256//blocks
#define NIR_JIT_MAXG 256//guest insns
#define NIR_JIT_MAXPOOL 4096
#define NIR_JIT_MAXPRED 1024
#define NIR_MAXN NIR_JIT_MAXN
#define NIR_MAXB NIR_JIT_MAXB
#define NIR_MAXG NIR_JIT_MAXG
#define NIR_MAXPOOL NIR_JIT_MAXPOOL
#define NIR_MAXPRED NIR_JIT_MAXPRED
#define NIR_MAXSEQ NIR_MAXN
#define NIR_SCRATCH (256 * 1024)//pass / ssa scratch (nir_scratch)
#define NIR_NOBLK 0xFFFF
#define NIR_NOGI 0xFFFF
#define NIR_NOSMAP 0xFFFF

//one guest insn of the region
struct ginsn
{
	u32 gpc, word;
	u16 gop;//gisa id
	u8 ofs;//index in its guest block (time : the insn runs at block start + ofs)
	u8 gfl;//GF_*
};
enum : u8
{
	GF_RAN = 1 << 0//its block has run on its own : what hit mmio there is hinted (jit_hint.h) , regions only
};
//block flags
enum : u8
{
	BF_GHEAD = 1 << 0,//starts a guest block : events are checked when it is entered inside the region (sec. 17)
	BF_LOOP = 1 << 1,//loop header
	BF_EXIT = 1 << 2,//exit block (side exit)
	BF_CAP = 1 << 3,//G : the guest block ended at the insn cap , not a block ending op
	BF_STOPB = 1 << 4,//G : ended before a 'b .' (test mode)
	BF_OUT = 1 << 6,//G : leaves the region too , to where only the run knows (a conditional blr whose fall through is in it)
	BF_IDLE = 1 << 5//G : an idle loop (rgn_idle_len) , its back edge is an EK_IDLE exit
};
struct irb
{
	u16 seq_beg, seq_len;
	u16 pred_ofs, npred;//into nfn.pred (P_CFG)
	u16 succ[2];//G : [0] taken target , [1] fall through (NIR_NOBLK : out of the region) ; M : from the terminator
	u32 gpc;//guest pc of the head (G blocks and the M blocks lifted from them) , 0 synthetic
	u16 g0, ng;//G : guest insns [g0 , g0+ng)
	u32 tpc, fpc;//G : taken target / fall through pc (0 : none , ends there) , succ is set when in the region
	u8 depth, fl;//loop depth , BF_*
	u16 ann;
};
//properties (pass manager needs/gives/kills)
enum : u32
{
	P_GIR = 1 << 0,//blocks hold G nodes (before lift)
	P_MIR = 1 << 1,//blocks hold M nodes
	P_CFG = 1 << 2,//preds , rpo , idom valid
	P_SSA = 1 << 3,//values may cross blocks (else : no cross block K_VAL)
	P_USES = 1 << 4,//nuses valid
	P_DEADF = 1 << 5,//G : dead flag masks (nfn.dead , NF_NO*) valid
	P_SLOTMODE = 1 << 6,//slot mode lift (K_SLOT uses , st_slot after every guest write)
	P_HIR = 1 << 7,//blocks hold H nodes only (after select , hreg.h)
	P_RA = 1 << 8,//registers assigned (nfn.hreg , ra.h)
	P_VEC = 1 << 12//w/ P_HIR : a vertex kernel (nir_vec.h) , rows and rules of its own
};

struct nir_arena;
//a pinned slot (pins.h) : it lives in host register hr for the whole region , the context is stale while it is dirty
#define NIR_MAXPIN 48
enum : u8
{
	PF_WORD,//gprs , lr , ctr , flags , names : the value ; cr fields : the context's word (a byte per bit)
	PF_F64,//an fpr lane as f64
	PF_F32//an fpr lane as f32 (every write is one) , or both lanes (tw) : the loads and stores convert
};
struct nir_pin
{
	u16 slot;
	u8 hr, form;
	u8 ty;//of its h_ldctx / h_stctx (a cr field : i32 , the word) , PF_F32 : f32 (the context's is f64)
	u8 tw;//PF_F32 : ps1 is the same value , it has no pin of its own
};
struct nfn
{
	u32 props;
	u32 pc0;//region entry
	u16 mtag;//mode tag compiled for
	u8 oflow;//an arena array ran out , the region is unusable (the compile retries smaller)
	u8 fail;//a pass gave up (nir_fail , the message in nir_fail_msg) , the compile falls back

	irn* n;
	u32* aux;//per node payload : raw guest word (G) , exit pc , interp word , const bits , ..
	u16* gidx;//per node guest insn (ginsn index) , NIR_NOGI none
	u16* nuses;//P_USES
	u64* dead;//G : dead flag masks per node (P_DEADF) , bits 0-31 cr bits (gisa crbits order) , 32+ XS_* (gisa)
	u16 nn, maxn;

	u16* seq;//program order , sliced per block
	u16 nseq, maxseq;
	irb* b;
	u16 nb, maxb;
	u16* pred;
	u16 npred, maxpred;
	u64* pool;
	u16 npool, maxpool;
	ginsn* g;
	u16 ng, maxg;
	//host level : the register of each result (hreg.h , HR_NONE : none) , ra's state map of a sync site
	//(NIR_NOSMAP : none , else a pool index , hreg.h SM_*) , the target's register description (printing ,
	//parsing , ra) , the spill slots ra used
	u8 (*hreg)[2];
	u16* smap;
	const struct hdesc* hd;
	u16 nspill;
	nir_pin pin[NIR_MAXPIN];
	u16 npin;
	//cfg (P_CFG) : reverse post order from block 0 , idom (NIR_NOBLK unreachable / entry) , rpo index per block
	u16* rpo;
	u16* idom;
	u16* rpoi;
	u16 nrpo;

	nir_arena* ar;//0 : frozen copy (irint code cache) , read only
};

//the fixed arena , one per compile context , reset per compile
nir_arena* nir_arena_new();
void nir_arena_free(nir_arena* a);
//empties f and binds it to a
void nfn_init(nfn& f, nir_arena* a);
//NIR_SCRATCH bytes , 16 aligned , for the running pass / the lifter's ssa state (one user at a time)
void* nir_scratch(nfn& f);
//a pass can't handle the region (an op w/o a lowering , no registers left , ..) : sets f.fail , keeps the first
//message , the pass manager stops there and the compile falls back . messages name the op , not the pc (cpu_jit
//counts them by text)
void nir_fail(nfn& f, const char* fmt, ...) NGC_PRINTF(2, 3);
const char* nir_fail_msg(const nfn& f);

//---- building / rewriting ----
//blocks are built as chains , nb_end lays them out in seq . a rewrite (nb_begin) empties every block's new content ,
//the old seq stays readable until nb_end . nodes not kept are garbage until the next compile
u16 nir_blk(nfn& f, u32 gpc);
void nb_begin(nfn& f);
void nb_at(nfn& f, u16 b);//append to block b from now on
u16 nb_cur(const nfn& f);
void nb_keep(nfn& f, u16 id);
//new node at the append point , returns its id (a terminator sets the block's succ)
u16 nb_add(nfn& f, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux, u16 gi);
//new node at the head of block b (phis)
u16 nb_add_head(nfn& f, u16 b, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux, u16 gi);
//new node , not placed anywhere (nb_keep it later)
u16 nir_node(nfn& f, u16 op, u8 ty, opnd a0, opnd a1, opnd a2, u32 aux, u16 gi);
void nb_end(nfn& f);
bool nb_active(const nfn& f);
//last node of block b's new content (NIR_NOBLK : empty) , while building
u16 nb_tail(const nfn& f, u16 b);
//u64 pool
u16 nir_pool(nfn& f, u64 v);
//list : pool[i] = n , then n opnds
u16 nir_list(nfn& f, const opnd* v, u32 n);
static INLINE u32 list_len(const nfn& f, u32 i)
{
	return (u32)f.pool[i];
}
static INLINE opnd list_at(const nfn& f, u32 i, u32 k)
{
	return (opnd)f.pool[i + 1 + k];
}
//sets every block's succ from its terminator , clears P_CFG . a terminator's K_BLK operands in order are succ[0] ,
//succ[1] (br b , cbr c , t , f , the H rows the same way)
void nir_succ_from_terms(nfn& f);
//the succ of a terminator node (succ[] left alone where it has no block)
void nir_term_succ(const irn& n, u16* succ);
//preds , rpo , idom (P_CFG)
void cfg_build(nfn& f);
//a dominates b (P_CFG)
bool cfg_dom(const nfn& f, u32 a, u32 b);
//nuses (P_USES)
void nir_count_uses(nfn& f);
//the block of each node in seq (NIR_NOBLK : not in seq) into out[maxn]
void nir_node_blocks(const nfn& f, u16* out);

//block slice helpers
static INLINE u32 blk_beg(const nfn& f, u32 b)
{
	return f.b[b].seq_beg;
}
static INLINE u32 blk_lim(const nfn& f, u32 b)
{
	return f.b[b].seq_beg + f.b[b].seq_len;
}

//---- text form (nir_print.cpp , nir_parse.cpp) ----
const char* nir_ty_name(u32 t);
//print to buf (cap bytes , always 0 terminated) , returns the length it needed
u32 nir_print(const nfn& f, char* buf, u32 cap);
//debug , not reentrant (one static buffer)
void nir_dump(const nfn& f, FILE* to);
//one operand / node line
u32 nir_print_opnd(const nfn& f, opnd o, u8 ak, char* buf, u32 cap);
//parse the text form into f (nfn_init'd) , false + err on a syntax error
bool nir_parse(nfn& f, const char* text, char* err, u32 errcap);

//---- validator (nir_valid.cpp) ----
//false + err (the first problem) if f breaks a rule (sec. 3.6)
bool nir_validate(const nfn& f, char* err, u32 errcap);
