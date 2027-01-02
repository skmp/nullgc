#pragma once
//host level (design sec. 4 , 12.1 , 12.5) , core : the register description of a host as constexpr data (banks of
//units , classes) , the constraints of the H rows (ops_h.def , ops_x64.def , ops_a32.def) and state map entries . ra , select and
//the emitters read only these , so a new host (A32 in P4) is a table and a row file , not a rewrite
//c++17 , gcc 7 safe (constexpr parsing w/o lambdas , no continue)
#include "nir.h"

#define HB_MAX 4//banks
#define HC_MAX 8//classes , the hreg byte has 3 bits for them
#define HC_NONE 0xFF
#define HR_NONE 0xFF//no register

//targets (rows , descriptions)
enum : u8
{
	HT_ANY,//ops_h.def , every host
	HT_X64,
	HT_A32
};

//---- registers ----
//hreg byte {class:3 | reg:5} . reg counts in the class (A32 d5 is class f64 reg 5 = s units 10 , 11)
static INLINE u8 mk_hr(u32 cls, u32 reg)
{
	return (u8)((cls << 5) | (reg & 31));
}
static INLINE u32 hr_cls(u32 h)
{
	return (h >> 5) & 7;
}
static INLINE u32 hr_reg(u32 h)
{
	return h & 31;
}

//a bank : units that alias each other (x64 gprs , x64 xmms ; A32 s/d/q share one bank of 64 s units)
struct hbank
{
	const char* name;
	u8 nunits;
	u64 alloc;//units ra may hand out (not the fixed / reserved ones)
	u64 callee;//callee saved (survive helper calls)
	u64 low;//units only some classes reach : the others take them last
};
//a class : registers of `units` aligned units in a bank
struct hclass
{
	const char* name;
	u8 bank, units, nregs;
	const char* const* rname;//nregs names
	u8 few = 0;//ra (the jit's) hands out the first ones only , 0 : all
};
struct hdesc
{
	const char* name;
	u8 tgt;//HT_* , the rows it takes besides the generic ones
	u8 nbank, ncls;
	hbank bank[HB_MAX];
	hclass cls[HC_MAX];
	u8 ty_cls[T_COUNT];//the class a value of that type lives in (HC_NONE : no register)
	u8 base;//hreg of mem_base (the context at base + CTX_OFS , guest memory in P3)
	u8 sp;//hreg of the frame pointer (the dispatcher's stack frame : spill slots , synthetic names)
	u8 tmp[HB_MAX];//emitter scratch per bank (not in alloc) , HR_NONE if none
	u16 nspill;//spill slots in the frame
};

//units of register h (a mask in its bank)
static INLINE u64 hr_units(const hdesc& d, u32 h)
{
	const hclass& c = d.cls[hr_cls(h)];
	u64 m = c.units >= 64 ? ~0ull : ((1ull << c.units) - 1);
	return m << (hr_reg(h) * c.units);
}
static INLINE u32 hr_bank(const hdesc& d, u32 h)
{
	return d.cls[hr_cls(h)].bank;
}
//caller saved allocatable units of a bank (what a call clobbers)
static INLINE u64 hb_caller(const hdesc& d, u32 b)
{
	return d.bank[b].alloc & ~d.bank[b].callee;
}
//"rax" , "xmm3" (buf for unknown ones , >= 8)
const char* hr_name(const hdesc* d, u32 h, char* buf);
//HR_NONE if no register has that name (h<cls>.<reg> always parses)
u32 hr_find(const hdesc* d, const char* name, u32 len);
//the description named so (text form host=) , 0 if none
const hdesc* hd_find(const char* name, u32 len);

//---- H row constraints ----
//"args > results ! clobbers" , space separated , one token per operand / result (missing ones are '-')
//  -        no register (imm , blk , ext , slot operands ; an absent result)
//  r        a register of the value's class (hdesc.ty_cls of its type)
//  <name>   that register (fixed , x64 rows : rax , rcx , rdi , xmm0 ..)
//  =k       results : the register of operand k (tied , two address forms)
//clobbers : register names , `call` (every caller saved allocatable unit , HF_CALL)
//an operand that isn't a K_VAL (an imm , absent) needs no register whatever its token says
enum : u8
{
	HK_NONE,
	HK_REG,
	HK_FIX,//cls , reg
	HK_TIED//reg = the operand index
};
struct hcon
{
	u8 k, cls, reg;
};
//host flags (rows' last but one column)
enum : u8
{
	HF_WF = 1 << 0,//writes the host flags (x86 eflags , A32 nzcv)
	HF_RF = 1 << 1,//reads them : the nearest HF_WF row before it in its block produced them
	HF_REMAT = 1 << 2,//no register operands , no side effects : ra may clone it instead of spilling (h_const)
	HF_CALL = 1 << 3,//clobbers every caller saved unit (`call` clobber)
	HF_RA = 1 << 4,//ra's own rows (fill / spill / copy) , flag neutral moves
	HF_SCR = 1 << 5,//the named clobbers are scratch written before every operand is read : no operand gets one
	//---- fp ----
	HF_MEM = 1 << 7,//guest memory , the gather pipe : no guest slot in the context is written
	HF_ECLOB = 1 << 6//no operand in a clobbered unit either (the row's cold path reads its operands after scratch use)
};
struct hop_info
{
	u8 bad;//the constraint string didn't parse (static_assert'd 0)
	u8 tgt;//HT_*
	u8 hf;//HF_*
	u8 maxsz;//bytes , target rows (generic rows : the target's emitter knows)
	hcon a[3], r[2];
	u64 clob[HB_MAX];//named clobbers (HF_CALL adds the caller saved units , hop_clob)
};
extern const hop_info kHops[OP_COUNT - OP_H_FIRST];
static INLINE bool is_hop(u32 op)
{
	return op >= OP_H_FIRST && op < OP_COUNT;
}
static INLINE const hop_info& hopi(u32 op)
{
	return kHops[op - OP_H_FIRST];
}
//gpcps : the s register of its wanted word r (aot_opt.h : gpcp_n , gpcp_w)
static INLINE u32 h_gpcps(u32 aux, u32 r)
{
	return mk_hr(1, 2 * (aux >> 16 & 15) - 1 - (aux >> (20 + 3 * r) & 7));
}
//the register operand k , result r of node id has to be in (the row's , a place's : aux) , HR_NONE : any
static INLINE u32 h_fix_a(const nfn& f, u32 id, u32 k)
{
	const hcon& c = hopi(f.n[id].op).a[k];
#if NGC_AOT
	if (f.n[id].op == OP_h_cvput && k == 1)
		return cv_hr(f.aux[id]);
#endif
	return c.k == HK_FIX ? mk_hr(c.cls, c.reg) : (u32)HR_NONE;
}
static INLINE u32 h_fix_r(const nfn& f, u32 id, u32 r)
{
	const hcon& c = hopi(f.n[id].op).r[r];
#if NGC_AOT
	if (f.n[id].op == OP_h_cvget)
		return cv_hr(f.aux[id]);
	if (f.n[id].op == OP_a32_gpcps)
		return h_gpcps(f.aux[id], r);
#endif
	return c.k == HK_FIX ? mk_hr(c.cls, c.reg) : (u32)HR_NONE;
}
//units of bank b row op clobbers
static INLINE u64 hop_clob(const hdesc& d, u32 op, u32 b)
{
	const hop_info& h = hopi(op);
	return h.clob[b] | ((h.hf & HF_CALL) ? hb_caller(d, b) : 0);
}
//the class a value of type ty lives in on d (HC_NONE : none)
static INLINE u32 hd_cls(const hdesc& d, u32 ty)
{
	return ty < T_COUNT ? d.ty_cls[ty] : HC_NONE;
}

//---- state maps (sec. 12.5) ----
//f.smap[node] : pool list (pool[i] = count , then the entries) of the dirty guest slots at a sync site and where
//they are . P2 : the ssa module flushes before every helper and the context is canonical at block heads , so the
//maps are empty (NIR_NOSMAP) ; ra fills them once values stay in registers across sync sites (WEAK operands)
enum : u32
{
	SMK_REG,//loc = hreg
	SMK_SPILL,//loc = spill slot
	SMK_WORD,//loc = hreg , it holds the context's 32 bit word (a pinned cr field)
	SMK_F32,//loc = hreg | (1 + n) << 8 , an f32 the slot is the f64 of . n : the frame's flag n is 0 , nothing to store (0 : always)
	SMK_HOME,//in the context (written back) , listed for the validator only
	SMK_CMP,//a cr field : a compare of slots once the others are stored , loc = sm_cmp , the entry after it (SMK_HOME) has b in
	//its slot part
#if NGC_AOT_RUN
	//of a value map (nir.h VMK_*) . a register byte may be a spill slot (sm_sp)
	//a word more after these
	SMK_K,//loc = HR_NONE , the word : the slot's value
	SMK_HPTR,//loc = hreg of a host pointer | hreg of its key << 8 (HR_NONE : the word) , the slot : the key less the pointer
	SMK_ADD,//loc = hreg , the word is added
	//a cr field : loc = hreg of a | hreg of b << 8 (HR_NONE : it is the word , both : a is , b is 0) , so : the slot's once the
	//others are stored
	SMK_CMPS,
	SMK_CMPU,
	//one word again
	SMK_CTX,//loc = a slot : its context word (or double) from before any of this map is stored , the slot has the same value
	SMK_RET,//loc = 0 : the guest address the function returns to , where the next site up goes on
	SMK_COUNT
#else
	SMK_COUNT = SMK_CMP + 1
#endif
};
#if NGC_AOT_RUN
//a spill slot's register byte in SMK_WORD SMK_F32 SMK_HPTR .. SMK_CMPU , of classes nobody has : h7.n slot n (h7.31 is HR_NONE) , h6.n
//31 + n , h5.n 63 + n
#define SM_NSPILL 95u
static INLINE bool sm_sp(u32 h)
{
	return h >= 5 << 5 && h != HR_NONE;
}
static INLINE u32 sm_spn(u32 h)
{
	return h >= 7 << 5 ? h - (7 << 5) : h >= 6 << 5 ? h - (6 << 5) + 31
	                                                : h - (5 << 5) + 63;
}
static INLINE u32 sm_sph(u32 n)
{
	return n < 31 ? (7 << 5) + n : n < 63 ? (6 << 5) + n - 31
	                                      : (5 << 5) + n - 63;
}
#define sm_words(k) ((k) == SMK_CMP || ((k) >= SMK_K && (k) <= SMK_CMPU) ? 2u : 1u)
#endif
static INLINE u64 sm_ent(u32 slot, u32 kind, u32 loc)
{
	return ((u64)slot << 32) | (kind << 16) | (loc & 0xFFFF);
}
static INLINE u32 sm_slot(u64 e)
{
	return (u32)(e >> 32);
}
static INLINE u32 sm_kind(u64 e)
{
	return (u32)(e >> 16) & 0xFFFF;
}
static INLINE u32 sm_loc(u64 e)
{
	return (u32)e & 0xFFFF;
}

//a : slot . uns : cmpl . kb : b is a constant . so : 0 1 , 2 the slot's
static INLINE u32 sm_cmp(u32 a, bool uns, bool kb, u32 so)
{
	return a | (u32)uns << 8 | (u32)kb << 9 | so << 10;
}

//---- checks shared by the validators ----
//the H rules nir_validate adds w/ P_HIR (every node an H row of d's target or generic , flags producers) and P_RA
//(every result w/ a use has a register of its class , fixed results where the row says) , false + err
bool h_validate(const nfn& f, char* err, u32 errcap);
