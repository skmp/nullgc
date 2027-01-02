//the maps of a function's ways in and out against the function itself (docs/dynarec/AOT.md , the entries' checker) . what every
//register , spill slot and context slot holds is followed over all ways as a value with a name , and next to them what the guest's
//own registers hold : its insns done one by one as they are in the function , whatever the code does about them . nothing is asked
//of who made the maps (an_points , P_promote , P_hsave)
//
//a way in : the context has all the guest has there . each place that is read behind it has to get , by the way's map , the value
//it has on every way through the code . so does a context slot that is read behind it while the code has an older value in it . the
//cycles charged ahead are 0 there , r1 at entry and the return address are where it says
//a way out : what the guest may still read (from there , or behind a way in that asks for it) is in the map or in the context , and
//what the map says is so . a store into the context isn't an error by itself : what it left there is looked at where somebody leaves
//
//two values are the same if they are made alike of the same , if they are on each way that meets there (taken as so for the next time
//around) , and sums also if they come to the same w/ a dozen values tried : the one thing that is no proof . a proof that runs out
//(depth , names) is a refusal as well , its message says if a walk along some way showed two different values
//taken as said :
// - a row does what its op says (aot_alloc_valid , ra_valid) , and one that is there for a guest insn and has the kind of its result ,
//   and isn't on the way to it , has its result : a wrong sum in the lifter isn't seen here
// - what calls read , write and keep (the summaries , aot_hle) , what is known at entry , r2 r13 , the gqrs , and what aot_flow knows at
//   a block's head
// - loads : memory is as it was for the same address and no store between , the own frame only its own stores change
//   (stack_private) . ps1 of a single is a single (ps1_single) , how fp insns round isn't looked at
//
//code of its own that starts w/ everything in the context and goes on in the middle (a cold side entry) is a way in w/ its load
//written out : its place is where it joins , its map what it has loaded until then . one an_pt {the row it joins before , gpc , map}
//per join is all that is needed ; insns it runs itself before that are a segment (E.it) of a block nobody goes to but the
//dispatcher , its state at the entry the context's
#include "aot_conv.h"
#include "aot_nat.h"
#include "aot_flow.h"
#include "aot_hle.h"
#include "aot_opt.h"
#include "gc/gekko/gisa.h"
#include "gc/gekko/mtag.h"
#include "gc/jit/a32_sel.h"
#include "gc/jit/hreg.h"
#include "gc/jit/passes.h"
#include "gc/jit/pins.h"
#include "gc/jit/ra.h"
#include <algorithm>
#include <stdarg.h>
using namespace gisa;

//---- values ---- each once , by what it is
enum : u8
{
	V_K,//a constant : low , high word
	V_IN,//guest slot a at entry (S_GUEST_END on : a frame word)
	V_ADD,//a + b
	V_HP,//a as a host pointer
	V_KEY,//what a pointer and its host pointer have in common : a who is in the same place (home) , b apart
	V_F32,//double a rounded
	V_F64,//float a
	V_CR,//a compare : a its bits , b the so it took
	V_PART,//half b of a (2 3 : of a pair of doubles)
	V_TWO,//halves a b
	V_G,//guest insn a (its segment b) wrote slot c
	V_EXP,//op c of a and b (or an insn's constant) : the code has it once , wherever the guest does it again
	V_RAM,//memory , a store at b behind it as it was in a (c : its size , << 8 what it stores)
	V_CALL,//slot b behind call a
	V_PHI,//ways that meet at block a , b which
	V_ANY,//nobody knows (a : which , c : a register nothing has been put in)
	V_ROW,//row a's result b
	V_SUB,//a - b , of two hosts'
	V_JUNK,//nothing : the lr where only the caller has it
	V_FREE//whatever is there will do
};
struct val
{
	u8 op, use, alone, late;//somebody is made of it , (V_PHI) in no other's place , was there after many rounds
	u32 a, b, c;
	u32 row;//(V_EXP) the last row that made it
	u32 home;//(V_PHI)
	u32 next;
	u32 tv, tt;//tried()'s last
	u32 flt;//is_flt() , + 1
	u32 t0, has;//.. , its first , if there is one
	u32 phi;//the block furthest down it is made of φs of , NOV none
	u32 born;//.. , it is made of rows , calls and insns of
	u32 cv, cg;//comes()'s last
	u32 ag;//atoms()'
	u64 sig;//sig_of()'s , 0 none yet
};
#define EV_VALS (1u << 20)
#define EV_PROOF (1u << 18)//names one question may make
#define EV_HASH (1u << 17)
#define EV_PAIRS (1u << 14)
#define EV_WORDS 96//frame words followed
#define G_W S_GUEST_END//their place among the guest's
#define G_GP (G_W + EV_WORDS)//the pipe's position : as the maps say
#define G_MEM (G_GP + 1)//what memory has
#define G_FRM (G_MEM + 1)//.. , the own frame (AA_STACK_PRIVATE : nobody else gets there)
#define G_N (G_FRM + 1)
#define L_S 16
#define L_D 48
#define L_F 80//the frame's slots , two halves each
#define G_BIT 0x1000//(V_G) what a helper answers
#define EV_DEFS 768//slots a segment writes
#define NOV 0xFFFFFFFFu

//guest insns [g0 , g1) of a guest block , started by row at (NOV : the one the block before has begun) , call its end
struct item
{
	u32 at, call, i0;//(i0 : its first row's place in seq)
	u16 g0, g1;
};
struct gset//slots , and words of the frame that aren't in memory (bit : nir_frame.hs)
{
	sset s;
	u64 h;
	u32 c;//of the cr fields among them the bits (0x80000000 : bit 0)
	u32 r;//r3 r4 f1.0 f1.1 , a bit each : asked for there by the next call , or returned to who called w/o one (result_last)
};
struct segm
{
	u32 at, g0, g1, dn;
	u32 g;//the insns its rows have come to (but stores that went up)
	s32 clk;//cycles charged less those of the guest blocks begun
	u32 on;//its row was there
	u32 ev;//its insns in made and mcr , the first
	u32 c0, c1;//ways of copies of a loop met in this guest block : its rows w/o a segment
};
static struct
{
	const nfn* f;
	const an_lay* l;
	an_pt* pt;
	u32* tname;//what a block's test for ram looks at , 0 : it has none
	u32 npt;
	u32 pt0[NIR_MAXN];//a row's ways in : 1 + the first , 0 none
	avec<u32> ptn;//.. , 1 + the next
	val* v;
	u32 nv, hash[EV_HASH];
	u32 cx, gx, dx;//places : host , context , guest , what the segment wrote
	u32 cur[L_F + 2 * 4096 + S_GUEST_END + G_N + 2 * EV_DEFS + 16];
	segm sg;
	const u32* first;//cur at the entry
	u32 late[S_GUEST_END];//a slot stored ahead of its guest block : before which insn it is that , 0 none
	struct
	{
		u32 x, id, h, g;
	} ah[16];//loads of the block that stand in front of their guest block : the value , the row , its register , the insn
	u32 nah;
	u32 last[G_N];//(1 + the newest def of a slot in the segment)
	u32* out;//of each block
	u8 *done, *dirty;
	avec<item> it;
	u32 i0[NIR_MAXB + 1];
	u8 cont[NIR_MAXB];//its first rows are in the segment of the block before
	s32 wofs[EV_WORDS];
	u32 nw;
	u32 gen;//times around , of all functions
	bool ram;//it has tests for ram
	bool esc;//somebody has the address of something in the frame
	avec<u32> made;//by guest insn (each copy : here) : what it has in a register at last , two (or one and so)
	avec<u32> mcr;//.. the cr field , ca (or ps1)
	avec<u32> made0, mcr0;//.. what that was made of , once it goes by a row's name
	avec<u32> ea;//.. where it loads , by the names the memory it is in has
	u32 cmp[2];//what the host's flags are a compare of , 0 : of nothing known
	bool fcmp;//.. two doubles
	u32 z, cy;//.. what they are of (n , z) , their c . 0 : not known
	u32 ev[NIR_MAXN];//a row's insn there
	avec<u32> evi, any;//.. an item's first , an insn's newest
	u8 part[NIR_MAXN];//no insn's result
	bool up[NIR_MAXN];//of one float : it is ps1's
	u32 n;//times round
	bool old[NIR_MAXN];//a store w/o an insn : what at_end said (two that hang on each other may turn round for ever : it stays then)
	avec<u64> hdef, huse;//by guest insn : words of the frame's saves it writes , reads
	avec<gset> live, end, after;//by item : before it , behind its insns , .. and its call
	gset lo[NIR_MAXB];//at a block's head
	u64* hl;//places alive at each block's head
	u32 hw;
	bool say;//(all is known : the last round)
	bool make;//(.. , the one before it : the ways in are made)
	bool bad, dead;//(dead : at a row of a block the analysis says nobody gets to , no map has to be right there)
	u8 no[NIR_MAXB];//.. those
	avec<sset> pres;//what a call leaves as it was , and what of it nobody wants
	u16 ps[NIR_MAXN];//.. by row , + 1
	char* err;
	u32 cap, id, i, k, b;//(the row it is at , its place in seq , its item , block)
	bool lr;//the caller tells its lr , when it is left while it has that
	u8 lrin[NIR_MAXN];//.. as it does at this row
	u32 al[16], nal;//(--fp exact) addresses looked at for being a word's , in this guest block
	s32 rem[NIR_MAXN][2];//cycles charged and not run , before each row's insn and after it
} E;
static void bad(const char* fmt, ...) NGC_PRINTF(1, 2);
static void bad(const char* fmt, ...)
{
	if (E.bad || E.dead)
		return;
	E.bad = true;
	va_list a;
	va_start(a, fmt);
	const u32 n = (u32)snprintf(E.err, E.cap, "entries: %%%u %s: ", E.id, op_name(E.f->n[E.id].op));
	if (n < E.cap)
		vsnprintf(E.err + n, E.cap - n, fmt, a);
	va_end(a);
}

static u32 hash(u32 op, u32 a, u32 b, u32 c)
{
	u64 h = (a + 0x9E3779B97F4A7C15ull * (op + 1)) * 0xBF58476D1CE4E5B9ull;
	h = (h ^ h >> 29 ^ b) * 0x94D049BB133111EBull;
	h = (h ^ h >> 31 ^ c) * 0x9E3779B97F4A7C15ull;
	return (u32)(h >> 32);
}
//is V_EXP's b a value , c
static bool of_two(u32 c)
{
	return c < GOP_COUNT ? c != GOP_rlwinmx && c != GOP_extshx && c != GOP_extsbx && c != GOP_srawix && c != GOP_mtcrf && c != GOP_negx && c != GOP_cntlzwx : c >> 16 == 2 || c >> 16 == 3 || c >> 16 == 6 || c >> 16 == 7;
}
static u16 blk[NIR_MAXN];//rows' blocks
static u32 mk(u32 op, u32 a, u32 b = 0, u32 c = 0)
{
	const u32 h = hash(op, a, b, c) & (EV_HASH - 1);
	for (u32 i = E.hash[h]; i; i = E.v[i].next)
		if (E.v[i].op == op && E.v[i].a == a && E.v[i].b == b && E.v[i].c == c)
			return i;
	if (E.nv == EV_VALS)
	{
		bad("too many values");
		return 1;
	}
	E.v[E.nv] = val{ (u8)op, 0, 0, 0, a, b, c, 0, 0, E.hash[h], 0, 0, 0, 0, 0, NOV, NOV, 0, 0, 0, 0 };
	E.hash[h] = E.nv;
	const u32 i = E.nv++;
	E.v[i].home = i;
	const auto far = [](u32& x, u32 p) {
		if (p != NOV && (x == NOV || E.f->rpoi[p] > E.f->rpoi[x]))
			x = p;
	};
	const auto phi = [&](u32 y) {
		far(E.v[i].phi, E.v[y].phi);
		far(E.v[i].born, E.v[y].born);
	};
	if (op == V_PHI)
		E.v[i].phi = a;
	else if (op == V_ROW || op == V_CALL || op == V_G)
		E.v[i].born = blk[op == V_G ? b : a];
	else if ((op >= V_ADD && op <= V_TWO) || op == V_EXP || op == V_RAM || op == V_SUB)
	{
		phi(a);
		if (op == V_CR || op == V_TWO || op == V_RAM || op == V_SUB || (op == V_EXP && (of_two(c) || c >> 16 == 1)))
			phi(b);
		if (op == V_RAM)
			phi(c >> 8);
	}
	if (op >= V_ADD && op <= V_TWO)
	{
		E.v[a].use = 1;
		if (op == V_CR || op == V_TWO)
			E.v[b].use = 1;
	}
	return i;
}
static INLINE const val& V(u32 i)
{
	return E.v[i];
}
static u32 k32(u32 v)
{
	return mk(V_K, v);
}
static u32 add(u32 a, u32 k)
{
	if (!k)
		return a;
	if (V(a).op == V_K)
		return k32(V(a).a + k);
	if (V(a).op == V_ADD)
	{
		k += V(a).b;
		a = V(a).a;
		return k ? mk(V_ADD, a, k) : a;
	}
	if (V(a).op == V_HP)//(it falls)
		return mk(V_HP, add(V(a).a, 0 - k));
	return mk(V_ADD, a, k);
}
static u32 root(u32 a, u32* k)
{
	*k = V(a).op == V_ADD ? V(a).b : 0;
	return V(a).op == V_ADD ? V(a).a : a;
}
//who steps stays in the same memory
static u32 home(u32 a)
{
	u32 k;
	return V(root(a, &k)).home;
}
#define EV_CMP 0x20000//V_EXP's c : a compare of a and b , signed , + 1 not , + 4 of doubles
#define EV_BIT 0x30000//.. , + i : field a w/ bit b there
#define EV_GET 0x40000//field a's bit b
#define EV_NIB 0x50000//a cr field as the cr has it , four bits
#define EV_FP 0x60000//.. , + 2 * gop + half : an fp insn of what a and b list
#define EV_PSQ (EV_FP | 2 * GOP_psq_l)//.. , + half : of the integers a by gqr b
#define EV_LIST 0x70000//a , then b
#define EV_TWO 0x80000//cr fields a and b , b's bits four higher
//a single insn's value (k 0) , as the double insn of the same has it , or the other way round (1) . 0 : it is no such
static u32 like_fp(u32 x, u32 k)
{
	static const u16 t[][2] = { { GOP_faddsx, GOP_faddx }, { GOP_fsubsx, GOP_fsubx }, { GOP_fmulsx, GOP_fmulx }, { GOP_fdivsx, GOP_fdivx }, { GOP_fmaddsx, GOP_fmaddx }, { GOP_fmsubsx, GOP_fmsubx }, { GOP_fnmaddsx, GOP_fnmaddx }, { GOP_fnmsubsx, GOP_fnmsubx } };
	const val v = V(x);
	for (u32 i = 0; i < 8 && v.op == V_EXP; i++)
		if (v.c == (EV_FP | 2u * t[i][k]))
			return mk(V_EXP, v.a, v.b, EV_FP | 2 * t[i][!k]);
	return 0;
}
static u32 f32_of(u32 a)
{
	if (V(a).op == V_F64)
		return V(a).a;
	//(--fp fast : a single insn is the double one , rounded)
	if (const u32 x = jit_fp_fast ? like_fp(a, 1) : 0)
		return mk(V_F32, x);
	if (V(a).op != V_K)
		return mk(V_F32, a);
	const u64 d = V(a).a | (u64)V(a).b << 32;
	f64 x;
	memcpy(&x, &d, 8);
	const f32 y = (f32)x;
	u32 r;
	memcpy(&r, &y, 4);
	return k32(r);
}
//a double that is a float's : widened , a single insn's , or one of them moved (its sign turned) . ps1 has no more bits than that (ps1_single)
static bool is_flt(u32 a);
static bool is_flt1(const val v)
{
	const auto lane = [](u32 s) { return s >= S_PS1 && s < S_CR && aot_cur.p && (aot_cur.p->cfg->assume & AA_PS1_SINGLE); };
	const auto one = [](const op_desc& q) { return q.prim == 59 || (q.flags & (F_PS | F_FPSCR)) == (F_PS | F_FPSCR); };
	const auto turns = [](u32 op) { return op == GOP_ps_neg || op == GOP_ps_abs || op == GOP_ps_nabs || op == GOP_ps_sel; };//(floats go in)
	switch (v.op)
	{
	case V_F64:
		return true;
	case V_K: {
		const u64 u = v.a | (u64)v.b << 32;
		f64 x;
		memcpy(&x, &u, 8);
		return (f64)(f32)x == x;
	}
	case V_IN:
		return lane(v.a);
	case V_CALL:
		return lane(v.b);
	case V_PHI:
		return !(v.b & 0xFF) && v.b >> 8 >= E.cx && lane((v.b >> 8) - (v.b >> 8 >= E.gx ? E.gx : E.cx));
	case V_G: {
		const op_desc& q = desc(E.f->g[v.a].gop);
		return v.c >= S_PS0 && v.c < S_CR && (one(q) || ((q.flags & F_LOAD) && ((q.mem & MF_PSQ) || (q.mem & MF_SIZE) == 4)));
	}
	case V_EXP: {
		if (v.c >> 16 == 7)
			return (v.a == k32(0) || is_flt(v.a)) && is_flt(v.b);
		const u32 op = (v.c & 0xFFFF) >> 1;
		//(what it selects by is the last one)
		if (v.c >> 16 == 6 && (op == GOP_fselx || op == GOP_frsqrtex))
			return V(v.a).op == V_EXP && is_flt(op == GOP_frsqrtex ? v.a : V(v.a).a);
		return v.c >> 16 == 6 && (op == GOP_psq_l || one(desc(op)) || turns(op) || (!(desc(op).flags & F_FPSCR) && is_flt(v.a)));
	}
	}
	return false;
}
static bool is_flt(u32 a)
{
	if (!V(a).flt)
		E.v[a].flt = 1 + is_flt1(V(a));
	return V(a).flt == 2;
}
static u32 f64_of(u32 a)
{
	if (V(a).op == V_F32 && is_flt(V(a).a))
		return V(a).a;
	if (V(a).op != V_K)
		return mk(V_F64, a);
	f32 x;
	memcpy(&x, &V(a).a, 4);
	const f64 y = x;
	u64 r;
	memcpy(&r, &y, 8);
	return mk(V_K, (u32)r, (u32)(r >> 32));
}
static u32 part(u32 a, u32 k)
{
	if (V(a).op == V_K && k < 2)
		return k32(k ? V(a).b : V(a).a);
	if (V(a).op == V_TWO && (V(a).c != 0) == (k > 1))
		return k & 1 ? V(a).b : V(a).a;
	return mk(V_PART, a, k);
}
//double x's word that memory has first (8) , behind it (9)
static u32 load_of(u32 ea, u32 k, u32 frm, u32 mem, u32 kind);
static u32 word_of(u32 x, u32 k)
{
	const val v = V(x);
	//(memory's is half of what is there)
	if (k > 7 && v.op == V_EXP && v.c == (0x10000 | 8))
		return load_of(add(v.a, k == 8 ? 0 : 4), V(v.b).op == V_TWO ? 3 : 1, V(v.b).op == V_TWO ? V(v.b).a : v.b, V(v.b).op == V_TWO ? V(v.b).b : 0, 4);
	return v.op == V_K ? k32(k == 8 ? v.b : v.a) : v.op == V_TWO && !v.c ? (k == 8 ? v.b : v.a)
	                                                                     : mk(V_PART, x, k);
}
static u32 dbl_of(u32 h, u32 l)
{
	const val v = V(h);
	//(both words of one place)
	if (const val w = V(l); v.op == V_EXP && w.op == V_EXP && v.c == (0x10000 | 4) && w.c == v.c && w.b == v.b && w.a == add(v.a, 4))
		return mk(V_EXP, v.a, v.b, 0x10000 | 8);
	return v.op == V_K && V(l).op == V_K ? mk(V_K, V(l).a, v.a) : v.op == V_PART && v.b == 8 && word_of(v.a, 9) == l ? v.a
	                                                                                                                 : NOV;
}
static u32 two(u32 a, u32 b, u32 k)
{
	if (V(a).op == V_PART && V(b).op == V_PART && V(a).a == V(b).a && V(a).b == k && V(b).b == k + 1)
		return V(a).a;
	if (V(a).op == V_K && V(b).op == V_K && !k)
		return mk(V_K, V(a).a, V(b).a);
	return mk(V_TWO, a, b, k);
}
//x + a host pointer
static u32 key(u32 x, u32 p)
{
	u32 i, j;
	const u32 a = root(x, &i), b = root(V(p).a, &j);
	return a == b ? mk(V_KEY, home(a), j - i) : mk(V_SUB, x, p, 1);
}
static u32 sub(u32 a, u32 b)
{
	if (V(b).op == V_HP && V(a).op == V_KEY && home(V(b).a) == V(a).a)
		return add(V(b).a, 0 - V(a).b);
	//(who steps takes the distance along)
	u32 k;
	if (const u32 r = V(b).op == V_HP ? root(V(b).a, &k) : 0; r && k)
		return add(mk(V_SUB, a, mk(V_HP, r)), k);
	return mk(V_SUB, a, b);
}
static bool made_of(u32 x, u32 a, u32 d = 0)
{
	if (x == a)
		return true;
	const val& v = V(x);
	return v.op >= V_ADD && v.op <= V_TWO && d < 8 && (made_of(v.a, a, d + 1) || ((v.op == V_CR || v.op == V_TWO) && made_of(v.b, a, d + 1)));
}
//v again , made of p (and q)
static u32 again(const val v, u32 p, u32 q)
{
	switch (v.op)
	{
	case V_ADD:
		return add(p, v.b);
	case V_HP:
		return mk(V_HP, p);
	case V_KEY:
		return mk(V_KEY, home(p), v.b);
	case V_F32:
		return f32_of(p);
	case V_F64:
		return f64_of(p);
	case V_PART:
		return v.b < 8 ? part(p, v.b) : word_of(p, v.b);
	case V_TWO:
		return two(p, q, v.c);
	}
	return mk(V_CR, p, q);
}
//x w/ b in the place of a
static u32 swap(u32 x, u32 a, u32 b)
{
	if (x == a)
		return b;
	if (!made_of(x, a))
		return x;
	const val v = V(x);
	const u32 p = swap(v.a, a, b);
	return again(v, p, v.op == V_CR || v.op == V_TWO ? swap(v.b, a, b) : 0);
}
static u32 rank(u32 x)
{
	const val& v = V(x);
	if (v.op < V_ADD || v.op > V_TWO)
		return v.op;
	u32 y = v.a;
	while (V(y).op == V_F32 || V(y).op == V_F64 || V(y).op == V_ADD)
		y = V(y).a;
	return V(y).op <= V_PHI && v.op < V_PART ? (u32)V_ADD : (u32)V_ROW + 1;
}
//insn g of the segment in made and mcr
static u32 here(u32 g)
{
	return E.sg.ev + g - E.sg.g0;
}
static u32 said(u32 x);
//(while a word of the frame is asked for) what a call has left that nobody wants may be anything there
static bool spare;
static bool spared(u32 x)
{
	const val& v = V(x);
	return v.op == V_CALL && v.b < S_GUEST_END && E.ps[v.a] && ss_has(E.pres[E.ps[v.a]], v.b);
}
static bool alike(u32 a, u32 b);
static void ways();
static bool differ(u32 x, u32 y, u32 b, u32 n);
//two that aren't proven the same : is there a way they aren't on
static const char* shown(u32 x, u32 y)
{
	//(a way in that can't be is no news)
	if (E.make)
		return "";
	ways();
	return !E.bad && !E.dead && x && y && x != NOV && y != NOV && differ(x, y, E.b, 64) ? " (a way shows it)" : " (not proven)";
}
//the two are the same : a row or a map says it . false : they can't be
static bool same(u32 a, u32 b, bool turn = true)
{
	if (a == b || V(a).op >= V_JUNK || V(b).op >= V_JUNK)
		return true;
	u32 i, j;
	if ((V(a).op == V_K && V(b).op == V_K) || root(a, &i) == root(b, &j) || made_of(a, b) || made_of(b, a))
		return false;
	//(a field w/ one bit from elsewhere)
	if (const val p = V(a), q = V(b); p.op == q.op && (p.op == V_CR || (p.op == V_EXP && p.c == q.c && p.c >> 16 == 3)) && (p.a == q.a || p.b == q.b))
		return p.a == q.a ? same(p.b, q.b) : same(p.a, q.a);
	//(a row nobody knows , or what a place had before all this : it is what is said . a φ of a place and a distance are something ,
	//they get the name if they are it)
	const auto open = [](u32 x, bool two) {
		while (V(x).op >= V_ADD && V(x).op <= V_TWO)
			x = V(x).a;
		const val& v = V(x);
		return two ? v.op == V_SUB || (v.op == V_PHI && (v.b >> 8) - E.gx >= S_GUEST_END) : v.op == V_ROW || (v.op == V_ANY && !v.c) || (v.op == V_IN && v.a >= S_GUEST_END) || (v.op == V_CALL && v.b >= S_GUEST_END);
	};
	//(a row its insn says it all of isn't)
	const auto row = [](u32 x) {
		while (V(x).op == V_F32 || V(x).op == V_F64 || V(x).op == V_PART)
			x = V(x).a;
		return V(x).op == V_ROW;
	};
	const auto told = [&](u32 x, u32 y) { return row(x) && said(x) && said(x) != x && said(x) != y; };
	if ((told(a, b) && (row(b) || !open(b, false))) || (told(b, a) && (row(a) || !open(a, false))))
		return alike(a, b);
	if (!open(a, false) && !open(b, false) && (!alike(a, b) || (!open(a, true) && !open(b, true))))
		return alike(a, b);
	if (rank(a) > rank(b) || (rank(a) == rank(b) && a > b))
		std::swap(a, b);
	//(what it is made of is the other backwards)
	if (turn && (V(b).op == V_F64 || V(b).op == V_ADD))
		return same(V(b).op == V_F64 ? f32_of(a) : add(a, 0 - V(b).b), V(b).a, false);
	const u32 n = E.dx + E.sg.dn;
	//(insns done in a block before are done on its other ways too : they go on by the name they have there)
	for (u32 g = 2 * here(E.sg.g0); V(b).use && E.it[E.k].at != NOV && g < 2 * here(E.sg.g1); g++)
		for (u32 k = 0; k < 2; k++)
		{
			u32& y = (k ? E.mcr : E.made)[g];
			if (y == b && V(b).op == V_EXP)
				(k ? E.mcr0 : E.made0)[g] = b;
			y = y == b ? a : V(y).op >= V_ADD && V(y).op <= V_TWO ? swap(y, b, a)
			                                                      : y;
		}
	if (V(b).use)
		for (u32 k = 0; k < n; k++)
			E.cur[k] = E.cur[k] == b ? a : V(E.cur[k]).op >= V_ADD && V(E.cur[k]).op <= V_TWO ? swap(E.cur[k], b, a)
			                                                                                  : E.cur[k];
	else
		for (u32 k = 0; k < n; k++)
			E.cur[k] = E.cur[k] == b ? a : E.cur[k];
	return true;
}

//---- registers ----
static void put(u32 h, u32 x)
{
	const u32 r = hr_reg(h);
	const auto dbl = [](u32 d, u32 v) {
		const u32 p = d < 16 ? L_S + 2 * d : L_D + 2 * (d - 16);
		E.cur[p] = part(v, 0);
		E.cur[p + 1] = part(v, 1);
	};
	if (sm_sp(h))
	{
		E.cur[L_F + 2 * sm_spn(h)] = x;
		return;
	}
	switch (hr_cls(h))
	{
	case A32C_G:
		E.cur[r] = x;
		return;
	case A32C_S:
		E.cur[L_S + r] = x;
		return;
	case A32C_Q:
		dbl(2 * r, part(x, 2));
		dbl(2 * r + 1, part(x, 3));
		return;
	case A32C_P://(ps1 is the low one , a way in fills them one by one)
		E.cur[L_S + 2 * r] = part(x, 1);
		E.cur[L_S + 2 * r + 1] = part(x, 0);
		return;
	}
	dbl(r, x);
}
//its places , two each at most ; q : another pair
static u32 at_of(u32 h, u32* n)
{
	const u32 r = hr_reg(h), c = hr_cls(h);
	*n = c == A32C_G || c == A32C_S || sm_sp(h) ? 1 : c == A32C_Q ? 4
	                                                              : 2;
	return c == A32C_G ? r : c == A32C_S ? L_S + r
	                         : sm_sp(h)  ? L_F + 2 * sm_spn(h)
	                                     : L_S + 2 * r * (c == A32C_Q ? 2 : 1);
}
static u32 get(u32 h)
{
	u32 n;
	const u32 p = at_of(h, &n);
	if (n == 1)
		return E.cur[p];
	const bool turn = hr_cls(h) == A32C_P;
	const u32 a = two(E.cur[p + turn], E.cur[p + !turn], 0);
	return n == 2 ? a : two(a, two(E.cur[p + 2], E.cur[p + 3], 0), 2);
}
static bool wide(u32 h)
{
	return hr_cls(h) != A32C_G && hr_cls(h) != A32C_S && !sm_sp(h);
}
//two words of the own frame , as they are in register h (put()'s : of two singles ps1 is the low one)
static u32 framed(u32 p, u32 h)
{
	const bool turn = h != HR_NONE && hr_cls(h) == A32C_P;
	return h != HR_NONE && wide(h) ? two(E.cur[p + turn], E.cur[p + !turn], 0) : E.cur[p];
}
static void to_frame(u32 p, u32 x, u32 h, u32 id)
{
	const bool w = h != HR_NONE && wide(h), turn = w && hr_cls(h) == A32C_P;
	E.cur[p] = w ? part(x, turn) : x;
	E.cur[p + 1] = w ? part(x, !turn) : mk(V_ANY, id);
}
static u32 of(opnd o)
{
	const nfn& f = *E.f;
	switch (okind(o))
	{
	case K_VAL:
		return f.hreg[val_id(o)][val_res(o)] != HR_NONE ? get(f.hreg[val_id(o)][val_res(o)]) : mk(V_ANY, o);
	case ::K_IMM:
		return k32((u32)imm_val(o));
	case K_POOL:
		return mk(V_K, (u32)f.pool[pool_idx(o)], (u32)(f.pool[pool_idx(o)] >> 32));
	}
	return mk(V_ANY, o);
}
static u32 name_at(u32 s)
{
	return L_F + 2 * (E.l->syn / 8 + E.l->nm[s - S_SYN0]);
}

//---- the guest ----
static u32 newest(u32 s)
{
	return E.last[s] ? E.cur[E.dx + E.last[s] - 1] : E.cur[E.gx + s];
}
//a def : its insn , slot , the one before it
static u32 dkey(u32 g, u32 s, u32 before)
{
	return (g - E.sg.g0) | s << 10 | before << 20;
}
#define DK(i) E.cur[E.dx + EV_DEFS + (i)]
//slot s before guest insn g
static u32 asof(u32 s, u32 g)
{
	u32 i = E.last[s];
	while (i && E.sg.g0 + (DK(i - 1) & 0x3FF) >= g)
		i = DK(i - 1) >> 20;
	return i ? E.cur[E.dx + i - 1] : E.cur[E.gx + s];
}
//x is what it has there , or else what it had before that (somebody else's store went away : nobody reads this one , or the
//context has to be right further down)
static bool had(u32 s, u32 g, u32 x)
{
	//(a constant is no other's : who has just that comes first)
	const u32 now = asof(s, g);
	const bool k = V(now).op == V_K;
	//(a name of its own that has come the older one's ways)
	if (now != x && now != E.cur[E.gx + s] && !alike(now, x) && alike(E.cur[E.gx + s], x))
		return true;
	for (u32 i = E.last[s]; i; i = DK(i - 1) >> 20)
		if (E.sg.g0 + (DK(i - 1) & 0x3FF) < g && alike(E.cur[E.dx + i - 1], x))
			return true;
	for (u32 r = k ? 0 : 1; r < 2; r++)
	{
		for (u32 i = E.last[s]; i; i = DK(i - 1) >> 20)
			if (const u32 y = E.cur[E.dx + i - 1]; E.sg.g0 + (DK(i - 1) & 0x3FF) < g && (r ? same(y, x) : y == x))
				return true;
		if (!r && E.cur[E.gx + s] == x)
			return true;
	}
	return same(E.cur[E.gx + s], x);
}
static u32 cmp_of(u32 a, u32 b, u32 u)
{
	if (V(a).op != V_K || V(b).op != V_K)
		return mk(V_EXP, a, b, EV_CMP + u);
	const u32 x = V(a).a, y = V(b).a;
	return k32(x == y ? 0x10000 : (u ? x < y : (s32)x < (s32)y) ? 1
	                                                            : 0x100);
}
//.. , of doubles (neither less , more nor the same : a nan)
static u32 cmpd_of(u32 a, u32 b)
{
	if (V(a).op != V_K || V(b).op != V_K)
		return mk(V_EXP, a, b, EV_CMP + 4);
	const u64 p = V(a).a | (u64)V(a).b << 32, q = V(b).a | (u64)V(b).b << 32;
	f64 x, y;
	memcpy(&x, &p, 8);
	memcpy(&y, &q, 8);
	return k32(x < y ? 1 : x > y    ? 0x100
	                       : x == y ? 0x10000
	                                : 1u << 24);
}
//.. w/ its so : a constant is what the context has , a byte a bit (lt first)
static u32 with_so(u32 x, u32 so)
{
	return V(x).op == V_K && V(so).op == V_K ? k32(V(x).a | V(so).a << 24) : mk(V_CR, x, so);
}
static u32 cr_of4(u32 n)
{
	return (n >> 3 & 1) | (n >> 2 & 1) << 8 | (n >> 1 & 1) << 16 | (n & 1) << 24;
}
static u32 cr_word(u32 n)
{
	return k32(cr_of4(n));
}
static void def(u32 g, u32 s, u32 x)
{
	if (E.sg.dn == EV_DEFS)
	{
		bad("too many slots written in a guest block");
		return;
	}
	E.cur[E.dx + E.sg.dn] = x;
	DK(E.sg.dn) = dkey(g, s, E.last[s]);
	E.last[s] = ++E.sg.dn;
	if (s < S_PS1)
	{
		E.made[2 * here(g) + 1] = E.made[2 * here(g)];
		E.made[2 * here(g)] = x;
	}
	else if (s == S_CA || (s >= S_PS1 && s < S_CR))
		E.mcr[2 * here(g) + 1] = x;
	else if (s == S_SO)
		E.made[2 * here(g) + 1] = x;
}
//a helper's bit (it was stored , it is too big) : the insn's mcr
static bool answers(u32 id)
{
	return E.f->n[id].op == OP_a32_evcall && E.f->n[id].ty == T_I1;
}
//row id , a bit : is it bit s of its insn . one w/ oe makes up to three , each by its own row (lift_int.cpp , put) : so is an or ,
//the carry the host's . mtxer : by where it is in the word . mcrxr's are told by what they are
static bool its_bit(u32 id, u32 s)
{
	const irn& n = E.f->n[id];
	const u32 g = E.f->gidx[id];
	if (!(E.f->g[g].word & 0x400) || !(desc(E.f->g[g].gop).flags & F_OE))
	{
		if (__builtin_popcount(ud(E.f->g[g].gop, E.f->g[g].word).def.xs & (XS_CA | XS_OV | XS_SO)) < 2)
			return true;
		const u32 at = n.op == OP_a32_ubfx ? E.f->aux[id] : n.op == OP_a32_lsr && okind(n.a[1]) == ::K_IMM ? 0x100 | (u32)imm_val(n.a[1])
		                                                                                                   : 0;
		return E.f->g[g].gop == GOP_mtspr && at == (0x100 | (29 + s - S_CA));
	}
	return s == (n.op == OP_a32_orr ? S_SO : n.op == OP_a32_setcc && (u32)imm_val(n.a[0]) == AC_CS ? S_CA
	                                                                                               : S_OV);
}
//row id is for the insn that has made x
static bool made_for(u32 id, u32 x)
{
	const nfn& f = *E.f;
	const u32 g = f.gidx[id], e = E.ev[id];
	if (g >= f.ng || (E.part[id] && !answers(id)) || (f.n[id].fl & NF_RA))
		return false;
	//(a compare , carry and co : the insn is in its name)
	const val& v = V(V(x).op == V_CR ? V(x).a : x);
	if (v.op == V_G && v.c >= S_CR && v.c < S_GUEST_END)
		return v.a == g && (v.c >= S_CA && v.c <= S_SO) == (f.n[id].ty == T_I1) && (f.n[id].ty != T_I1 || its_bit(id, v.c));
	if (v.op == V_EXP && (v.c == GOP_mtcrf || (v.c >= EV_CMP && v.c < EV_GET)))
		return v.c == GOP_mtcrf ? f.g[g].gop == GOP_mtcrf : &v == &V(E.mcr[2 * e]) && f.n[id].ty != T_I1;//(addic. : its ca is no cr0)
	if (f.n[id].ty == T_I1)
		return (E.mcr[2 * e + 1] == x && its_bit(id, f.g[g].gop == GOP_divwx || f.g[g].gop == GOP_divwux ? S_OV : S_CA)) || (E.made[2 * e + 1] == x && its_bit(id, S_SO));
	return E.made[2 * e] == x || E.made[2 * e + 1] == x;
}
//rows that are something on the way for an insn (an address , half of a rotate) : another row of its asks for them
static void parts()
{
	const nfn& f = *E.f;
	for (u32 i = 0; i < f.nseq; i++)
		E.part[f.seq[i]] = 0;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], g = f.gidx[id], op = f.n[id].op;
		//(where the pipe is by then , no insn of the guest's says that)
		if (op == OP_a32_gpos || op == OP_a32_gpadv || op == OP_a32_gpchk)
		{
			E.part[id] = 1;
			continue;
		}
		//(lwzu and co : the address is what it leaves)
		if (g >= f.ng || (f.n[id].fl & NF_RA) || op == OP_h_copy || op == OP_h_phi || op == OP_a32_ffcvd || op == OP_a32_ffcvs || (op == OP_a32_fs1 && (u8)f.aux[id] == 3) || f.g[g].gop >= GOP_INVALID || desc(f.g[g].gop).mem & MF_UPD)
			continue;
		//(a cr field it doesn't write : another insn's , the bit goes in where it is stored)
		if (op == OP_h_stctx && okind(f.n[id].a[1]) == K_VAL)
			if (const u32 s = slot_of(f.n[id].a[0]), q = val_id(f.n[id].a[1]); s >= S_CR && s < S_CR + 8 && f.gidx[q] == g && !(ud(f.g[g].gop, f.g[g].word).def.crbits >> 4 * (7 - (s - S_CR)) & 15))
				E.part[q] = 1;
		//(a compare of the result : its cr0)
		if (kOps[op].fl & OF_TERM || !kOps[op].nr || f.hreg[id][0] == HR_NONE)
			continue;
		for (u32 k = 0; k < kOps[op].na; k++)
			for (opnd o = f.n[id].a[k]; okind(o) == K_VAL;)
			{
				const u32 q = val_id(o);
				//(a bit is ca , ov or so whoever asks for it , and those ask for the result)
				const u32 z = f.n[q].op;
				const bool sum = z == OP_a32_evcall || ((f.g[g].word & 0x400) && (desc(f.g[g].gop).flags & F_OE) && (z == OP_a32_add || z == OP_a32_adds || z == OP_a32_adcs || z == OP_a32_sub || z == OP_a32_subs || z == OP_a32_sbcs || z == OP_a32_rsb || z == OP_a32_mul || z == OP_a32_smull || z == OP_a32_rscs));
				E.part[q] |= f.gidx[q] == g && f.n[q].ty != T_I1 && !sum;
				o = f.n[q].op == OP_h_copy ? f.n[q].a[0] : (opnd)0;
			}
	}
}
//the segment is over : what it wrote is
static void settle()
{
	for (u32 i = 0; i < E.sg.dn; i++)
	{
		const u32 s = DK(i) >> 10 & 0x3FF;
		E.cur[E.gx + s] = E.cur[E.dx + i];
		E.last[s] = 0;
	}
	E.sg.dn = 0;
	E.sg.at = NOV;
	E.sg.g0 = E.sg.g1 = E.sg.g = E.sg.ev = 0;
	E.sg.on = 1;
}
//the frame's word at address x , NOV : not off r1 at entry
static u32 word(u32 x)
{
	u32 k;
	const u32 r = root(x, &k);
	if (V(r).op != V_IN || V(r).a != S_GPR + 1)
		return NOV;
	for (u32 i = 0; i < E.nw; i++)
		if (E.wofs[i] == (s32)k)
			return G_W + i;
	if (E.nw == EV_WORDS)
		return NOV;
	E.wofs[E.nw] = (s32)k;
	return G_W + E.nw++;
}
//x is something the caller wants back
static bool own_save(u32 x)
{
	u32 d, q = root(x, &d);
	q = V(q).op == V_PART || V(q).op == V_F32 ? V(q).a : q;
	const val& v = V(q);
	return v.op == V_IN && (v.a == S_LR || v.a == S_GPR + 1 || (v.a < S_CR && (v.a & 31) >= 14));
}
//a save that isn't done in the guest's stack : its bit
static u64 hs_bit(u32 w)
{
	for (u32 i = 0; i < E.f->fr.nh && w != NOV; i++)
		if (E.f->fr.hs[i].at == E.wofs[w - G_W])
			return 1ull << i;
	return 0;
}
static const aot_hle* hle_at(u32 g, const aot_sum** m)
{
	const aot_prog* p = aot_cur.p;
	if (!p || aot_cur.fn >= p->fn.n || (E.f->g[g].gop != GOP_bx && E.f->g[g].gop != GOP_bcx))
		return 0;
	const aot_fn& x = p->fn[aot_cur.fn];
	for (u32 k = 0; k < x.ns; k++)
		if (const aot_site& t = p->site[x.s0 + k]; t.pc == E.f->g[g].gpc)
			if (const aot_hle* h = aot_hle_at(*p, t))
			{
				if (m)
					*m = &p->fn[p->tgt[t.t0]].sum;
				return h;
			}
	return 0;
}
static u32 xslot(u32 k)
{
	static const u8 x[] = { S_CA, S_OV, S_SO, S_XERBC, S_LR, S_CTR, S_FPSCR, S_MSR, 255, S_HID2 };
	return k < 10 ? x[k] : k >= 16 && k < 24 ? S_GQR + k - 16
	                                         : 255;
}
template<typename F>
static void slots(const regset& r, bool whole, F fn)
{
	for (u32 m = r.gprs; m; m &= m - 1)
		fn(S_GPR + (u32)__builtin_ctz(m));
	for (u32 m = r.fps0; m; m &= m - 1)
		fn(S_PS0 + (u32)__builtin_ctz(m));
	for (u32 m = r.fps1; m; m &= m - 1)
		fn(S_PS1 + (u32)__builtin_ctz(m));
	for (u32 k = 0; k < 8; k++)
		if (const u32 m = r.crbits >> (28 - 4 * k) & 15; m && (!whole || m == 15))
			fn(S_CR + k);
	for (u32 m = r.xs & 0xFF03FF; m; m &= m - 1)
		if (const u32 s = xslot((u32)__builtin_ctz(m)); s != 255)
			fn(s);
}
//an insn w/ what it is made of known : x rS , y rB
static u32 fold(u32 op, u32 w, u32 x, u32 y)
{
	const u32 i = w & 0xFFFF, n = w >> 11 & 31, mb = 0xFFFFFFFFu >> (w >> 6 & 31), me = 0xFFFFFFFFu << (31 - (w >> 1 & 31));
	switch (op)
	{
	case GOP_ori:
		return x | i;
	case GOP_oris:
		return x | i << 16;
	case GOP_xori:
		return x ^ i;
	case GOP_xoris:
		return x ^ i << 16;
	case GOP_andi_dot:
		return x & i;
	case GOP_andis_dot:
		return x & i << 16;
	case GOP_rlwinmx:
		return (x << n | (n ? x >> (32 - n) : 0)) & ((w >> 6 & 31) <= (w >> 1 & 31) ? mb & me : mb | me);
	case GOP_extshx:
		return (u32)(s32)(s16)x;
	case GOP_extsbx:
		return (u32)(s32)(s8)x;
	case GOP_srawix:
		return (u32)((s32)x >> n);
	case GOP_andx:
		return x & y;
	case GOP_andcx:
		return x & ~y;
	case GOP_xorx:
		return x ^ y;
	case GOP_norx:
		return ~(x | y);
	case GOP_slwx:
		return y & 32 ? 0 : x << (y & 31);
	case GOP_srwx:
		return y & 32 ? 0 : x >> (y & 31);
	case GOP_srawx:
		return (u32)((s32)x >> (y & 32 ? 31 : y & 31));
	case GOP_eqvx:
		return ~(x ^ y);
	case GOP_nandx:
		return ~(x & y);
	case GOP_orcx:
		return x | ~y;
	case GOP_negx:
		return 0 - x;
	case GOP_cntlzwx:
		return x ? (u32)__builtin_clz(x) : 32;
	case GOP_mulhwx:
		return (u32)(((s64)(s32)x * (s32)y) >> 32);
	case GOP_mulhwux:
		return (u32)(((u64)x * y) >> 32);
	//(what it leaves where the book says nothing : ops_int.def)
	case GOP_divwux:
		return y ? x / y : 0;
	case GOP_divwx:
		return !y || (x == 0x80000000 && y == ~0u) ? (u32)((s32)x >> 31) : (u32)((s32)x / (s32)y);
	}
	return x | y;
}
//a test the block has gone through (its miss leaves) : ((a - b + k) << 2) >= lim , of what is loaded and what is stored (0 : an address)
struct far_t
{
	u32 a, b, k, lim;
};
static far_t fars[NIR_MAXB];
static avec<u16> farl;//(those that are one)
static u32 based(u32 x, u32* k)
{
	const u32 r = root(x, k);
	*k = V(r).op == V_K ? V(r).a : *k;
	return V(r).op == V_K ? 0 : r;
}
//(alike asks for loads too : inside of it a name is only itself)
static u32 asked;
static bool is_it(u32 a, u32 b)
{
	return a == b || (!asked && alike(a, b));
}
//the size bytes at ea aren't among the n at st , by one of them on the way here
static bool tested(u32 ea, u32 size, u32 st, u32 n)
{
	const nfn& f = *E.f;
	u32 i, j;
	const u32 a = based(ea, &i), b = based(st, &j);
	for (u32 q = 0; q < farl.n; q++)
	{
		const u32 t = farl[q];
		const far_t& x = fars[t];
		if (x.lim && f.rpoi[t] != NIR_NOBLK)
			if (const u32 d = x.k - (i - j) + 1 - size, on = f.b[t].succ[f.n[f.seq[blk_lim(f, f.b[t].succ[0]) - 1]].op == OP_h_exit]; d < x.lim / 4 && d + size + n - 2 < x.lim / 4 && f.b[on].npred == 1 && cfg_dom(f, on, E.b) && is_it(x.a, a) && is_it(x.b, b))
				return true;
	}
	return false;
}
static void test_far(u32 b, u32 cc)
{
	const nfn& f = *E.f;
	const u32 x = E.cmp[0], y = E.cmp[1];
	far_t& t = fars[b];
	t.lim = 0;
	if (!x || !y || E.fcmp || V(y).op != V_K || V(x).op != V_EXP || V(x).c != GOP_slwx || V(V(x).b).op != V_K || V(V(x).b).a != 2 || (cc != AC_CC && cc != AC_CS) || imm_val(f.n[f.seq[blk_lim(f, f.b[b].succ[cc == AC_CS]) - 1]].a[0]) != EK_PRECOND)
		return;
	u32 k, i = 0, j = 0;
	const u32 r = root(V(x).a, &k);
	const bool two = V(r).op == V_EXP && V(r).c == GOP_subfx;
	t.a = based(two ? V(r).b : r, &i);
	t.b = two ? based(V(r).a, &j) : 0;
	t.k = k + i - j;
	t.lim = V(y).a;
	if (std::find(farl.p, farl.p + farl.n, b) == farl.p + farl.n)
		av_add(farl) = (u16)b;
}
//memory m behind the stores that are surely not to the size bytes at ea
static u32 past(u32 ea, u32 m, u32 size)
{
	u32 i, j;
	const u32 r = root(ea, &i);
	while (V(m).op == V_RAM)
	{
		const u32 q = root(V(m).b, &j);
		const bool k = V(r).op == V_K && V(q).op == V_K;
		const u32 d = k ? V(ea).a - V(V(m).b).a : i - j, n = V(m).c & 0xFF;
		//(the write pipe is none)
		if (!(V(q).op == V_K && (V(V(m).b).a & 0x3FFFFFE0) == 0x0C008000 && !k) && ((!k && q != r) || d < n || 0 - d < size) && !tested(ea, size, V(m).b, n))
			break;
		m = V(m).a;
	}
	return m;
}
//what a load of kind (gisa.h MF_*) at ea finds in memory m : what the last store there left , stores next to it don't change it
static u32 load(u32 ea, u32 m, u32 kind)
{
	const u32 size = kind & MF_SIZE;
	m = past(ea, m, size);
	if (V(m).op == V_RAM && V(m).c >> 8 && !(kind & (MF_SX | MF_BR)))
	{
		u32 i, j;
		const u32 n = V(m).c & 0xFF, r = root(ea, &i), q = root(V(m).b, &j), d = V(r).op == V_K && V(q).op == V_K ? V(ea).a - V(V(m).b).a : i - j;
		if (V(m).b == ea && n == size)
			return V(m).c >> 8;
		//(a word of a double)
		if (n == 8 && size == 4 && (r == q || (V(r).op == V_K && V(q).op == V_K)) && !(d & ~4u))
			return word_of(V(m).c >> 8, d ? 9 : 8);
	}
	//(a double made of two words)
	if (const u32 h = V(m).op == V_RAM && size == 8 && (V(m).c & 0xFF) == 4 ? load(ea, m, 4) : 0, l = h ? load(add(ea, 4), m, 4) : 0; h && !(V(h).op == V_EXP && V(h).a == ea) && !(V(l).op == V_EXP && V(l).a == add(ea, 4)))
		return two(l, h, 0);
	return mk(V_EXP, ea, m, 0x10000 | (kind & (MF_SIZE | MF_SX | MF_BR)));
}
//what the insn at pc reads may be a device's , another thing each time : the config says so
static bool device(u32 pc)
{
	const aot_cacc* const l = aot_cur.p ? aot_line(*aot_cur.p, pc) : 0;
	return l && l->k != ACK_RAM;
}
//.. : the memory it is in is insn g's own
static u32 own_mem(u32 g)
{
	return mk(V_G, g, E.sg.at, G_MEM);
}
//nobody has the address of the own frame
static bool hidden()
{
	return aot_cur.p && (aot_cur.p->cfg->assume & AA_STACK_PRIVATE) && !(aot_cur.p->fn[aot_cur.fn].fl & AFN_ESC);
}
//x , a word of the frame , is what is there if nobody else can have written it : what is saved stays , the way back too
static bool mine(u32 x)
{
	return !E.esc || !aot_cur.p || hidden() || own_save(x);
}
//the memories the access of insn g , at ea , may be to : 1 the own frame , 2 all else
static u32 mems(u32 g, u32 ea)
{
	if (!aot_cur.p || !(aot_cur.p->cfg->assume & AA_STACK_PRIVATE))
		return 2;
	const u32 c = aot_mem_class(*aot_cur.p, aot_owner(g), E.f->g[g].gpc);
	//(a pointer an inlined function was given : into it , a global)
	u32 k;
	if (const u32 r = root(ea, &k); c == AMC_PTR && (V(r).op == V_K || (r == mk(V_IN, S_GPR + 1) && (s32)k < 0)))
		return V(r).op == V_K ? 2 : 1;
	return c == AMC_STACK ? 1 : c == AMC_UNK || c == AMC_COUNT || (c == AMC_PTR && E.esc && !hidden()) ? 3
	                                                                                                   : 2;
}
//.. , of an address that may be in either
static u32 load_of(u32 ea, u32 k, u32 frm, u32 mem, u32 kind)
{
	const u32 x = k & 1 ? load(ea, frm, kind) : 0, y = k & 2 ? load(ea, mem, kind) : x;
	//(behind what is somewhere else)
	const u32 c = 0x10000 | (kind & (MF_SIZE | MF_SX | MF_BR));
	if (k == 3 && x != y && V(x).op == V_EXP && V(y).op == V_EXP && V(x).c == c && V(y).c == c && V(x).a == ea && V(y).a == ea)
		return mk(V_EXP, ea, mk(V_TWO, V(x).b, V(y).b, 1), c);
	return k < 3 || x == y ? y : mk(V_EXP, ea, mk(V_TWO, past(ea, frm, kind & MF_SIZE), past(ea, mem, kind & MF_SIZE), 1), c);
}
//registers the lmw at pc doesn't load : nobody reads what was saved there (aot_sums)
static u32 unread(u32 pc)
{
	const aot_prog* const p = aot_cur.p;
	u32 m = 0;
	for (u32 i = 0; p && i < p->fn[aot_cur.fn].fa.nv; i++)
		if (const aot_save& x = p->sv[p->fn[aot_cur.fn].fa.v0 + i]; x.pc == pc && x.k == ASK_REG && (x.fl & (ASV_GONE | ASV_LD)) == (ASV_GONE | ASV_LD) && x.r < 32)
			m |= 1u << x.r;
	return m;
}
static u32 op32(u32 op, u32 x, u32 y)
{
	if (op == GOP_rlwnmx)
		return x << (y & 31) | x >> ((0 - y) & 31);
	return op == GOP_addx ? x + y : op == GOP_subfx    ? y - x
	                                : op == GOP_mullwx ? x * y
	                                                   : fold(op, 0, x, y);
}
static u32 crbit(u32 x, u32 i);
//the slot that is by its name , S_GUEST_END : none
static u32 slot_as(const val& v)
{
	u32 p = v.op == V_PHI && v.b >> 8 >= E.cx ? (v.b >> 8) - (v.b >> 8 >= E.gx ? E.gx : E.cx) : S_GUEST_END;
	//(half a cr field : its bits , its so)
	if (v.op == V_PHI && v.b & 0xFF)
		p = p < S_CR || p >= S_CR + 8 || (v.b & 0xFF) > 2 ? S_GUEST_END : (v.b & 0xFF) == 2 ? S_SO
		                                                                                    : p;
	return v.op == V_IN ? v.a : v.op == V_CALL ? v.b
	                            : v.op == V_G  ? v.c
	                                           : p;
}
//0 or 1
static bool is_01(u32 x, u32 n = 8)
{
	const val& v = V(x);
	if (v.op == V_K)
		return v.a < 2;
	if (const u32 s = slot_as(v); v.op != V_EXP)
		return (s >= S_CA && s <= S_SO) || s == G_BIT;
	if (!n)
		return false;
	return v.c == EV_GET || (v.c == GOP_andx && (is_01(v.a, n - 1) || is_01(v.b, n - 1))) || ((v.c == GOP_orx || v.c == GOP_xorx) && is_01(v.a, n - 1) && is_01(v.b, n - 1));
}
//x's bits that are 0 whatever it is made of is , in *o those that are 1
static u32 clear_of(u32 x, u32* o, u32 n = 8)
{
	const val& v = V(x);
	*o = 0;
	if (v.op == V_K)
		return *o = v.a, ~v.a;
	if (is_01(x))
		return ~1u;
	if (!n || (v.op != V_EXP && v.op != V_ADD))
		return 0;
	if (v.op == V_EXP && v.c >> 16 == 1)
		return (v.c & MF_SIZE) > 2 || v.c & MF_SX ? 0 : (v.c & MF_SIZE) == 1 ? 0xFFFFFF00
		                                                                     : 0xFFFF0000;
	if (v.op == V_EXP && v.c == GOP_cntlzwx)
		return ~63u;
	const bool two = v.op == V_EXP && of_two(v.c);
	if (v.op == V_EXP && v.c != GOP_rlwinmx && v.c >= GOP_COUNT)
		return 0;
	u32 p, q = v.b;
	u32 a = clear_of(v.a, &p, n - 1);
	const u32 b = two ? clear_of(v.b, &q, n - 1) : ~q, k = two && V(v.b).op == V_K ? V(v.b).a : 32;
	if (v.op == V_ADD || v.c == GOP_addx || v.c == GOP_subfx)
	{
		const u32 c0 = v.op == V_EXP && v.c == GOP_subfx;
		if (c0)
			std::swap(a, p);
		//(the least and the most it is made of : where no carry may or may not come)
		const u32 l = p + q + c0, h = ~a + ~b + c0, c = (a | p) & (b | q) & ~((l ^ p ^ q) ^ (h ^ ~a ^ ~b));
		*o = l & c;
		return ~l & c;
	}
	switch (v.c)
	{
	case GOP_andx:
		*o = p & q;
		return a | b;
	case GOP_orx:
		*o = p | q;
		return a & b;
	case GOP_xorx:
		*o = (p & b) | (a & q);
		return (a & b) | (p & q);
	case GOP_slwx:
		*o = k < 32 ? p << k : 0;
		return k < 32 ? a << k | ((1u << k) - 1) : 0;
	case GOP_srwx:
		*o = k < 32 ? p >> k : 0;
		return k < 32 ? a >> k | ~(~0u >> k) : 0;
	case GOP_rlwinmx:
		*o = fold(GOP_rlwinmx, v.b, p, 0);
		return ~fold(GOP_rlwinmx, v.b, ~a, 0);
	}
	return 0;
}
//x op y (the guest's , rS and rB) , the host's rows come to the same names . rlwinm and co are and , slw , srw where they are one
static u32 alu(u32 op, u32 x, u32 y)
{
	const bool kx = V(x).op == V_K, ky = V(y).op == V_K;
	if (kx && ky)
		return k32(op32(op, V(x).a, V(y).a));
	if (op == GOP_andcx && ky)
		return alu(GOP_andx, x, k32(~V(y).a));
	if (op == GOP_mullwx && (kx || ky))
	{
		const u32 k = kx ? V(x).a : V(y).a;
		return !k ? k32(0) : k == 1 ? (kx ? y : x)
		                            : mk(V_EXP, kx ? y : x, k32(k), op);
	}
	if ((op == GOP_mulhwx || op == GOP_mulhwux) && ((kx && !V(x).a) || (ky && !V(y).a)))
		return k32(0);
	const bool div = op == GOP_divwx || op == GOP_divwux;
	if (div && kx && !V(x).a)
		return x;
	//(the count is six bits as it is)
	if ((op == GOP_slwx || op == GOP_srwx || op == GOP_srawx) && V(y).op == V_EXP && V(y).c == GOP_andx && V(V(y).b).op == V_K && V(V(y).b).a == 63)
		return alu(op, x, V(y).a);
	const bool c = op == GOP_mulhwx || op == GOP_mulhwux || op == GOP_mullwx || op == GOP_andx || op == GOP_orx || op == GOP_xorx || op == GOP_norx || op == GOP_addx;
	if (c && (kx || (!ky && x > y)))
		std::swap(x, y);
	//(all there is of a byte or half that was loaded)
	if (const val v = V(x); op == GOP_andx && ky && v.op == V_EXP && v.c >> 16 == 1 && !(v.c & MF_SX) && (v.c & MF_SIZE) < 4 && !(~V(y).a & ((1u << 8 * (v.c & MF_SIZE)) - 1)))
		return x;
	//(.. , of what it is made of)
	if (u32 o; op == GOP_andx && ky)
	{
		const u32 z = clear_of(x, &o), m = V(y).a;
		if (!(~m & ~z) || !(m & ~(z | o)))
			return !(~m & ~z) ? x : k32(m & o);
		//(a mask has no bit that is 0 anyway : two one after the other , of which the first did nothing , are as the two in one)
		y = k32(m & ~z);
	}
	//(and , or , xor w/ two constants are one)
	if (const val v = V(x); ky && v.op == V_EXP && v.c == op && V(v.b).op == V_K && (op == GOP_andx || op == GOP_orx || op == GOP_xorx))
		return alu(op, v.a, k32(fold(op, 0, V(v.b).a, V(y).a)));
	if (V(y).op == V_K && V(y).a == ~0u && (op == GOP_andx || op == GOP_orx))
		return op == GOP_orx ? y : x;
	const u32 none = mk(V_K, 0);
	if (V(y).op == V_K && op == GOP_addx)
		return add(x, V(y).a);
	if (kx && op == GOP_subfx)
		return add(y, 0 - V(x).a);
	if (x == y && !div && op != GOP_rlwnmx && op != GOP_mullwx && op != GOP_mulhwx && op != GOP_mulhwux && op != GOP_norx && op != GOP_addx && op != GOP_slwx && op != GOP_srwx && op != GOP_srawx)
		return op == GOP_andx || op == GOP_orx ? x : none;
	if (y == none && !div && op != GOP_norx && op != GOP_subfx)
		return op == GOP_andx ? none : x;
	if (op == GOP_andx && V(y).op == V_K && (V(y).a & 127) == 127 && slot_as(V(x)) == S_XERBC)
		return x;
	//(one bit of a cr field too)
	if (op == GOP_andx && V(y).op == V_K && V(y).a == 1)
	{
		const val v = V(x);
		const bool sh = v.op == V_EXP && v.c == GOP_srwx && V(v.b).op == V_K && V(v.b).a <= 24 && !(V(v.b).a & 7);
		return is_01(x) ? x : crbit(sh ? v.a : x, sh ? 3 - V(v.b).a / 8 : 3);
	}
	if (op == GOP_orx && V(y).op == V_K && V(y).a == 1 && is_01(x))
		return y;
	return mk(V_EXP, x, y, op);
}
//a rlwinm of x
static u32 turned(u32 x, u32 w)
{
	const u32 b = w >> 11 & 31, mb = w >> 6 & 31, me = w >> 1 & 31;
	if (V(x).op == V_K)
		return k32(fold(GOP_rlwinmx, w, V(x).a, 0));
	if (!b)
		return alu(GOP_andx, x, k32(fold(GOP_rlwinmx, w, ~0u, 0)));
	//(what is 0 or 1 anyway , as w/ a mask by itself (alu) : the host's rows have the two apart)
	u32 o;
	const u32 z = clear_of(x, &o), m = fold(GOP_rlwinmx, w, ~0u, 0);
	if (!fold(GOP_rlwinmx, w, ~(z | o), 0))
		return k32(fold(GOP_rlwinmx, w, o, 0));
	if ((!mb && me == 31 - b) || (me == 31 && mb == 32 - b))
		return mb ? alu(GOP_srwx, x, k32(mb)) : alu(GOP_slwx, x, k32(b));
	if (const u32 all = b << 11 | 31 << 1; !(fold(GOP_rlwinmx, all, ~z, 0) & ~m))
		w = all;
	return mk(V_EXP, x, w & 0xFFFE, GOP_rlwinmx);
}
//x , y further to the left
static u32 turn_by(u32 x, u32 y)
{
	return V(y).op == V_K ? turned(x, (V(y).a & 31) << 11 | 31 << 1) : mk(V_EXP, x, y, GOP_rlwnmx);
}
//x >> n & m
static u32 bits(u32 x, u32 n, u32 m)
{
	return alu(GOP_andx, alu(GOP_srwx, x, k32(n)), k32(m));
}
//bit i (3 : lt) of the cr field x
static u32 crbit(u32 x, u32 i)
{
	for (;;)
	{
		const val& v = V(x);
		if (v.op == V_K)
			return k32(v.a >> (24 - 8 * i) & 1);
		if (v.op == V_CR && !i)
			return v.b;
		if (v.op == V_EXP && v.c == EV_BIT + i)
			return v.b;
		if (v.op != V_CR && (v.op != V_EXP || v.c < EV_BIT || v.c > EV_BIT + 3))
			return mk(V_EXP, x, i, EV_GET);
		x = v.a;
	}
}
//cr field x w/o its so
static u32 no_so(u32 x)
{
	const val v = V(x);
	if (v.op == V_K)
		return k32(v.a & ~(1u << 24));
	if (v.op == V_CR)
		return v.a;
	if (crbit(x, 0) == k32(0))
		return x;
	return v.op == V_EXP && v.c > EV_BIT && v.c <= EV_BIT + 3 ? mk(V_EXP, no_so(v.a), v.b, v.c) : mk(V_EXP, x, k32(0), EV_BIT);
}
static u32 with_bit(u32 x, u32 i, u32 y)
{
	const val v = V(x);
	if (v.op == V_K && V(y).op == V_K)
		return k32((v.a & ~(1u << (24 - 8 * i))) | (V(y).a & 1) << (24 - 8 * i));
	//(one so for another is the field w/ a so : who has the two apart has it so too)
	if (!i)
		return y == k32(0) ? no_so(x) : with_so(no_so(x), y);
	if (v.op == V_CR)
		return mk(V_CR, with_bit(v.a, i, y), v.b);
	//(the higher one inside)
	if (v.op == V_EXP && v.c >= EV_BIT && v.c <= EV_BIT + i)
		return v.c == EV_BIT + i ? mk(V_EXP, v.a, y, v.c) : mk(V_EXP, with_bit(v.a, i, y), v.b, v.c);
	return mk(V_EXP, x, y, EV_BIT + i);
}
static u32 lead(u32 x)
{
	return V(x).op == V_K ? k32(fold(GOP_cntlzwx, 0, V(x).a, 0)) : mk(V_EXP, x, 0, GOP_cntlzwx);
}
static u32 nib(u32 x)
{
	const u32 v = V(x).a;
	return V(x).op == V_K ? k32((v & 1) << 3 | (v >> 8 & 1) << 2 | (v >> 16 & 1) << 1 | (v >> 24 & 1)) : mk(V_EXP, x, 0, EV_NIB);
}
static u32 not1(u32 x)
{
	return alu(GOP_xorx, x, k32(1));
}
static u32 is_eq(u32 x, u32 y)
{
	return crbit(cmp_of(x, y, 1), 1);
}
//what x + y + c carries
static u32 carry_of(u32 x, u32 y, u32 c)
{
	if (V(x).op == V_K && V(y).op == V_K && V(c).op == V_K)
		return k32((u32)(((u64)V(x).a + V(y).a + V(c).a) >> 32));
	if (c == k32(0) && (x == c || y == c))
		return c;
	const u32 s = alu(GOP_addx, x, y), t = alu(GOP_addx, s, c);
	return V(c).op == V_K && V(c).a ? not1(crbit(cmp_of(t, x, 1), 2)) : alu(GOP_orx, crbit(cmp_of(s, x, 1), 3), c == k32(0) ? c : crbit(cmp_of(t, s, 1), 3));
}
//x / y isn't in 32 bits signed
static u32 big(u32 x, u32 y)
{
	return alu(GOP_orx, is_eq(y, k32(0)), alu(GOP_andx, is_eq(x, k32(0x80000000)), is_eq(y, k32(~0u))));
}
//x + y = s came out of 32 bits signed
static u32 over(u32 x, u32 y, u32 s)
{
	return alu(GOP_srwx, alu(GOP_andx, alu(GOP_xorx, x, s), alu(GOP_xorx, y, s)), k32(31));
}
//guest insn g , all before it done
static void insn(u32 g)
{
	const nfn& f = *E.f;
	const u32 w = f.g[g].word, op = f.g[g].gop, d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31, at = E.sg.at;
	const u32 imm = (u32)(s32)(s16)w;
	if (op >= GOP_INVALID)
	{
		for (u32 s = 0; s < S_GUEST_END; s++)
			def(g, s, mk(V_G, g, at, s));
		def(g, G_MEM, mk(V_G, g, at, G_MEM));
		def(g, G_FRM, mk(V_G, g, at, G_FRM));
		return;
	}
	struct
	{
		u32 s, x;
	} is[40];
	u32 n = 0;
	const auto set = [&](u32 s, u32 x) { is[n++] = { s, x }; };
	const auto carry = [&](u32 x, u32 y, u32 c) { set(S_CA, carry_of(x, y, c)); };
	const auto alone = [&](u32 x, u32 y) {
		return V(x).op == V_K && V(y).op == V_K ? k32(fold(op, w, V(x).a, V(y).a)) : mk(V_EXP, x, y, op);
	};
	const op_desc& q = desc(op);
	u64 hd = 0, hu = 0;
	switch (op)
	{
	case GOP_addi:
	case GOP_addis: {
		const u32 k = op == GOP_addis ? w << 16 : imm;
		set(S_GPR + d, a ? add(newest(S_GPR + a), k) : k32(k));
		break;
	}
	case GOP_addic:
	case GOP_addic_dot:
		set(S_GPR + d, add(newest(S_GPR + a), imm));
		carry(newest(S_GPR + a), k32(imm), k32(0));
		break;
	case GOP_mfcr: {
		u32 x = k32(0);
		for (u32 k = 0; k < 8; k++)
			x = alu(GOP_orx, x, alu(GOP_slwx, nib(newest(S_CR + k)), k32(28 - 4 * k)));
		set(S_GPR + d, x);
		break;
	}
	case GOP_mfmsr:
		set(S_GPR + d, newest(S_MSR));
		break;
	case GOP_mcrxr:
		set(S_CR + (d >> 2), with_bit(with_bit(with_bit(k32(0), 3, newest(S_SO)), 2, newest(S_OV)), 1, newest(S_CA)));
		set(S_SO, k32(0));
		set(S_OV, k32(0));
		set(S_CA, k32(0));
		break;
	case GOP_addcx:
	case GOP_subfcx:
	case GOP_addex:
	case GOP_subfex:
	case GOP_addzex:
	case GOP_subfzex:
	case GOP_addmex:
	case GOP_subfmex: {
		//rA (or ~rA) + rB , 0 , -1 + the carry
		const bool m = op == GOP_subfcx || op == GOP_subfex || op == GOP_subfzex || op == GOP_subfmex;
		const bool r = op == GOP_addcx || op == GOP_subfcx || op == GOP_addex || op == GOP_subfex;
		const u32 x = newest(S_GPR + a), y = r ? newest(S_GPR + b) : k32(op == GOP_addzex || op == GOP_subfzex ? 0 : ~0u);
		const u32 c = op == GOP_addcx ? k32(0) : op == GOP_subfcx ? k32(1)
		                                                          : newest(S_CA);
		set(S_GPR + d, alu(GOP_addx, add(alu(m ? GOP_subfx : GOP_addx, x, y), 0u - m), c));
		carry(m ? alu(GOP_xorx, x, k32(~0u)) : x, y, c);
		break;
	}
	case GOP_addx:
	case GOP_subfx: {
		set(S_GPR + d, alu(op, newest(S_GPR + a), newest(S_GPR + b)));
		break;
	}
	case GOP_ori:
	case GOP_oris:
	case GOP_xori:
	case GOP_xoris:
	case GOP_andi_dot:
	case GOP_andis_dot:
		set(S_GPR + a, alu(op == GOP_ori || op == GOP_oris ? GOP_orx : op == GOP_xori || op == GOP_xoris ? GOP_xorx
		                                                                                                 : GOP_andx,
		                   newest(S_GPR + d), k32(op == GOP_oris || op == GOP_xoris || op == GOP_andis_dot ? w << 16 : w & 0xFFFF)));
		break;
	case GOP_rlwinmx:
		set(S_GPR + a, turned(newest(S_GPR + d), w));
		break;
	case GOP_rlwnmx:
		set(S_GPR + a, alu(GOP_andx, turn_by(newest(S_GPR + d), newest(S_GPR + b)), k32(fold(GOP_rlwinmx, w & 0x7FE, ~0u, 0))));
		break;
	case GOP_extshx:
	case GOP_extsbx:
	case GOP_srawix:
		if (const u32 x = newest(S_GPR + d); op == GOP_srawix)
			set(S_CA, alu(GOP_andx, alu(GOP_srwx, x, k32(31)), not1(is_eq(alu(GOP_andx, x, k32((1u << b) - 1)), k32(0)))));
		if (const u32 x = newest(S_GPR + d); V(x).op == V_K)
			set(S_GPR + a, k32(fold(op, w, V(x).a, 0)));
		else if (op == GOP_srawix)
			set(S_GPR + a, alu(GOP_srawx, x, k32(b)));
		else
			set(S_GPR + a, mk(V_EXP, x, w & 0xFFFE, op));
		break;
	case GOP_subfic:
		carry(alu(GOP_xorx, newest(S_GPR + a), k32(~0u)), k32(imm), k32(1));
		set(S_GPR + d, alu(GOP_subfx, newest(S_GPR + a), k32(imm)));
		break;
	case GOP_negx:
		set(S_GPR + d, alu(GOP_subfx, newest(S_GPR + a), k32(0)));
		break;
	case GOP_mulhwx:
	case GOP_mulhwux:
	case GOP_divwx:
	case GOP_divwux:
		set(S_GPR + d, alu(op, newest(S_GPR + a), newest(S_GPR + b)));
		break;
	case GOP_srawx:
		if (const u32 x = newest(S_GPR + d), y = newest(S_GPR + b); true)
			set(S_CA, alu(GOP_andx, alu(GOP_srwx, x, k32(31)), not1(is_eq(alu(GOP_slwx, alu(op, x, y), y), x))));
		set(S_GPR + a, alu(op, newest(S_GPR + d), newest(S_GPR + b)));
		break;
	case GOP_cntlzwx:
	case GOP_eqvx:
	case GOP_nandx:
	case GOP_orcx:
		//(x | ~x , ~(x ^ x) : all ones , whatever x is)
		if (const u32 x = newest(S_GPR + d), y = newest(S_GPR + b); (op == GOP_orcx || op == GOP_eqvx) && x == y)
			set(S_GPR + a, k32(~0u));
		else
			set(S_GPR + a, op == GOP_cntlzwx ? lead(x) : alone(x, y));
		break;
	case GOP_mulli:
	case GOP_mullwx:
		set(S_GPR + d, alu(GOP_mullwx, newest(S_GPR + a), op == GOP_mulli ? k32(imm) : newest(S_GPR + b)));
		break;
	case GOP_orx:
	case GOP_andx:
	case GOP_andcx:
	case GOP_xorx:
	case GOP_norx:
	case GOP_slwx:
	case GOP_srwx:
		set(S_GPR + a, alu(op, newest(S_GPR + d), newest(S_GPR + b)));
		break;
	case GOP_frspx:
		set(S_PS0 + d, f64_of(f32_of(newest(S_PS0 + b))));
		if (jit_fp_fast)
			set(S_PS1 + d, f64_of(f32_of(newest(S_PS0 + b))));
		break;
	case GOP_fmrx:
		set(S_PS0 + d, newest(S_PS0 + b));
		break;
	//(a half taken as it is)
	case GOP_ps_sum0:
	case GOP_ps_sum1:
		if (const u32 h = op == GOP_ps_sum0 ? S_PS1 : S_PS0; jit_fp_fast)
			set(h + d, newest(h + (w >> 6 & 31)));
		break;
	case GOP_ps_merge00:
	case GOP_ps_merge01:
	case GOP_ps_merge10:
	case GOP_ps_merge11:
	case GOP_ps_mr:
		if (jit_fp_fast)
		{
			const bool mr = op == GOP_ps_mr;
			set(S_PS0 + d, newest((!mr && w >> 7 & 1 ? S_PS1 : S_PS0) + (mr ? b : a)));
			set(S_PS1 + d, newest((mr || w >> 6 & 1 ? S_PS1 : S_PS0) + b));
		}
		break;
	case GOP_bcx:
	case GOP_bclrx:
		if (!(w >> 21 & 4))
			set(S_CTR, add(newest(S_CTR), NOV));
		break;
	case GOP_rlwimix:
		//(all of itself)
		if (a == d && !(w >> 11 & 31))
			set(S_GPR + a, newest(S_GPR + a));
		else if (const u32 m = fold(GOP_rlwinmx, w, ~0u, 0), x = newest(S_GPR + a); true)
			set(S_GPR + a, alu(GOP_orx, turned(newest(S_GPR + d), w), alu(GOP_andx, x, k32(~m))));
		break;
	case GOP_crand:
	case GOP_crandc:
	case GOP_creqv:
	case GOP_crnand:
	case GOP_crnor:
	case GOP_cror:
	case GOP_crorc:
	case GOP_crxor: {
		const u32 one = k32(1);
		const u32 x = crbit(newest(S_CR + a / 4), 3 - (a & 3)), z = crbit(newest(S_CR + b / 4), 3 - (b & 3)), y = op == GOP_crandc || op == GOP_crorc ? alu(GOP_xorx, z, one) : z;
		//(a bit and itself turned round)
		const u32 r = x == z && y != z ? k32(op == GOP_crorc) : alu(op == GOP_crand || op == GOP_crnand || op == GOP_crandc ? GOP_andx : op == GOP_creqv || op == GOP_crxor ? GOP_xorx
		                                                                                                                                                                    : GOP_orx,
		                                                            x, y);
		set(S_CR + d / 4, with_bit(newest(S_CR + d / 4), 3 - (d & 3), op == GOP_creqv || op == GOP_crnand || op == GOP_crnor ? alu(GOP_xorx, r, one) : r));
		break;
	}
	case GOP_fcmpu:
	case GOP_fcmpo:
	case GOP_ps_cmpu0:
	case GOP_ps_cmpo0:
	case GOP_ps_cmpu1:
	case GOP_ps_cmpo1: {
		const u32 h = op == GOP_ps_cmpu1 || op == GOP_ps_cmpo1 ? S_PS1 : S_PS0;
		set(S_CR + (d >> 2), cmpd_of(newest(h + a), newest(h + b)));
		break;
	}
	case GOP_mcrf:
		set(S_CR + (d >> 2), newest(S_CR + (a >> 2)));
		break;
	case GOP_cmp:
	case GOP_cmpl:
	case GOP_cmpi:
	case GOP_cmpli:
		if (const u32 x = cmp_of(newest(S_GPR + a), op == GOP_cmpi ? k32(imm) : op == GOP_cmpli ? k32(w & 0xFFFF)
		                                                                                        : newest(S_GPR + b),
		                         op == GOP_cmpl || op == GOP_cmpli);
		    true)
			set(S_CR + (d >> 2), x);
		break;
	case GOP_mtcrf:
		for (u32 k = 0, x = newest(S_GPR + d); k < 8; k++)
			if (w >> (19 - k) & 1)
				set(S_CR + k, V(x).op == V_K ? cr_word(V(x).a >> (28 - 4 * k)) : mk(V_EXP, x, k, op));
		break;
	case GOP_mfspr:
	case GOP_mtspr:
		if (const u32 k = spr_num(w), x = newest(S_GPR + d); k == 1 && op == GOP_mtspr)
		{
			set(S_SO, alu(GOP_srwx, x, k32(31)));
			set(S_OV, bits(x, 30, 1));
			set(S_CA, bits(x, 29, 1));
			set(S_XERBC, bits(x, 0, 127));
		}
		else if (k == 1)
			set(S_GPR + d, alu(GOP_orx, alu(GOP_orx, alu(GOP_slwx, newest(S_SO), k32(31)), alu(GOP_slwx, newest(S_OV), k32(30))), alu(GOP_orx, alu(GOP_slwx, newest(S_CA), k32(29)), newest(S_XERBC))));
		else if (k == 8 || k == 9)
			op == GOP_mfspr ? set(S_GPR + d, newest(k == 8 ? S_LR : S_CTR)) : set(k == 8 ? S_LR : S_CTR, newest(S_GPR + d));
		else if (k - 912 < 8)
			op == GOP_mfspr ? set(S_GPR + d, newest(S_GQR + k - 912)) : set(S_GQR + k - 912, newest(S_GPR + d));
		break;
	}
	if (w >> 26 == 31 && (w & 0x400) && (q.flags & F_OE))
	{
		//(rA or ~rA and what is added to it)
		const bool m = op == GOP_subfx || op == GOP_subfcx || op == GOP_subfex || op == GOP_subfzex || op == GOP_subfmex;
		const u32 x = newest(S_GPR + a), y = op == GOP_addzex || op == GOP_subfzex ? k32(0) : op == GOP_addmex || op == GOP_subfmex ? k32(~0u)
		                                                                                                                            : newest(S_GPR + b);
		const u32 min = is_eq(x, k32(0x80000000)), zero = is_eq(y, k32(0));
		const u32 ov = op == GOP_negx ? min : op == GOP_divwux     ? zero
		                                      : op == GOP_divwx    ? big(x, y)
		                                        : op == GOP_mullwx ? not1(is_eq(alu(GOP_mulhwx, x, y), alu(GOP_srawx, alu(op, x, y), k32(31))))
		                                                           : over(m ? alu(GOP_xorx, x, k32(~0u)) : x, y, is[0].x);
		set(S_OV, ov);
		if (op == GOP_divwx || op == GOP_divwux)
			E.mcr[2 * here(g) + 1] = ov;
		set(S_SO, alu(GOP_orx, newest(S_SO), ov));
	}
	if ((q.flags & F_BRANCH) && (w & 1))
		set(S_LR, k32(f.g[g].gpc + 4));
	if (q.flags & (F_LOAD | F_STORE))
	{
		const bool psq = q.mem & MF_PSQ, st = q.flags & F_STORE, up = q.mem & MF_UPD, fp = q.flags & F_FPU;
		const u32 dsp = psq ? (u32)((s32)(w << 20) >> 20) : imm;
		const u32 base = !a && !up ? k32(0) : newest(S_GPR + a);
		const u32 ea = q.mem & MF_X ? alu(GOP_addx, base, newest(S_GPR + b)) : add(base, dsp);
		E.ea[here(g)] = ea;
		u32 size = q.mem & MF_SIZE;
		//(gqr0 is floats)
		if (psq)
			size = (q.mem & MF_X ? w >> 10 & 1 : w >> 15 & 1) ? 4 : 8;
		const bool flt = !psq || !(w >> (q.mem & MF_X ? 7 : 12) & 7);
		const u32 cnt = (q.mem & MF_MULTI) ? 32 - d : 1, un = (q.mem & MF_MULTI) && !st ? unread(f.g[g].gpc) : 0;
		const bool plain = !(q.mem & (MF_BR | MF_STR | MF_RESV | MF_CL | MF_EC | MF_FIW | MF_SX)) && size >= 4 && flt;
		//(one of a pair : the other half is 1.0)
		if (psq && !st && size == 4)
			set(S_PS1 + d, mk(V_K, 0, 0x3FF00000));
		const bool dv = (q.flags & F_LOAD) && device(f.g[g].gpc);
		const u32 m[2] = { dv ? own_mem(g) : newest(G_FRM), dv ? own_mem(g) : newest(G_MEM) }, in = mems(g, ea);
		//(a byte at a time , the first on top)
		if (op == GOP_lswi)
			for (u32 k = 0, n = b ? b : 32, x = k32(0); k < n; k++)
			{
				x = alu(GOP_orx, x, alu(GOP_slwx, load_of(add(a ? base : k32(0), k), in, m[0], m[1], 1), k32(24 - 8 * (k & 3))));
				if ((k & 3) == 3 || k + 1 == n)
				{
					set(S_GPR + ((d + k / 4) & 31), x);
					x = k32(0);
				}
			}
		const bool one = !st && !(q.mem & (MF_STR | MF_RESV | MF_CL | MF_EC | MF_PSQ));
		for (u32 k = 0; k < cnt; k++)
		{
			if (un >> (d + k) & 1)
				set(S_GPR + d + k, mk(V_FREE, 0));
			const u32 p = word(add(ea, 4 * k)), p2 = p != NOV && size == 8 ? word(add(ea, 4)) : NOV;
			//(a device has another one each time)
			if (one && (p == NOV || !plain) && !(V(ea).op == V_K && (V(ea).a & 0x3FFFFFFF) >= 0x0C000000))
			{
				const u32 x = load_of(add(ea, 4 * k), in, m[0], m[1], q.mem);
				set(fp ? S_PS0 + d : S_GPR + d + k, fp && size == 4 ? f64_of(x) : x);
				if (fp && size == 4)
					set(S_PS1 + d, f64_of(x));
			}
			//(the floats of a pair , one by one)
			if (psq && !st && plain && p == NOV)
			{
				set(S_PS0 + d, f64_of(load_of(ea, in, m[0], m[1], 4)));
				if (size == 8)
					set(S_PS1 + d, f64_of(load_of(add(ea, 4), in, m[0], m[1], 4)));
			}
			//(.. its integers : of the same by the same gqr , whoever loads them)
			if (psq && !st && !flt && !(V(ea).op == V_K && (V(ea).a & 0x3FFFFFFF) >= 0x0C000000))
			{
				const u32 by = newest(S_GQR + (w >> (q.mem & MF_X ? 7 : 12) & 7)), z = V(by).op != V_K || !(V(by).a >> 18 & 1) ? 4 : 1 + (V(by).a >> 16 & 1);
				for (u32 h = 0; h < size / 4; h++)
					set((h ? S_PS1 : S_PS0) + d, mk(V_EXP, load_of(V(by).op != V_K ? ea : add(ea, h * z), in, m[0], m[1], V(by).op != V_K ? 8 : z), by, EV_PSQ + (V(by).op != V_K && h)));
			}
			if (p == NOV)
				continue;
			(st ? hd : hu) |= hs_bit(p) | (psq && size == 8 ? hs_bit(p2) : 0);
			const u32 r = S_GPR + d + k;
			if (st)
			{
				const u32 x = q.mem & MF_FIW ? word_of(newest(S_PS0 + d), 9) : !plain                ? mk(V_G, g, at, p)
				                                                               : !fp                 ? newest(r)
				                                                                 : size == 8 && !psq ? newest(S_PS0 + d)
				                                                                                     : f32_of(newest(S_PS0 + d));
				def(g, p, plain && fp && size == 8 && !psq ? word_of(x, 8) : x);
				if (p2 != NOV)
					def(g, p2, psq ? f32_of(newest(S_PS1 + d)) : plain && fp ? word_of(x, 9)
					                                                         : mk(V_G, g, at, p2));
			}
			else if (plain && !fp)
				set(r, mine(newest(p)) ? newest(p) : load_of(add(ea, 4 * k), in, m[0], m[1], 4));
			else if (plain && size == 8 && !psq)
			{
				const u32 x = p2 != NOV && mine(newest(p)) ? dbl_of(newest(p), newest(p2)) : NOV;
				set(S_PS0 + d, x != NOV ? x : load_of(ea, in, m[0], m[1], q.mem));
			}
			else if (plain)
			{
				const u32 x = f64_of(mine(newest(p)) ? newest(p) : load_of(ea, in, m[0], m[1], 4));
				set(S_PS0 + d, x);
				if (size == 8 && p2 != NOV)
					set(S_PS1 + d, f64_of(mine(newest(p2)) ? newest(p2) : load_of(add(ea, 4), in, m[0], m[1], 4)));
				else if (size != 8 && !psq)
					set(S_PS1 + d, x);
			}
		}
		//(a stwu's r1 is stored as it was)
		const auto words = [&](u32 x) {
			for (u32 i = 0; i < cnt; i++)
				x = mk(V_RAM, x, add(ea, 4 * i), 4 | newest(S_GPR + d + i) << 8);
			return x;
		};
		//(two halfwords by a gqr that is known : of what they are made)
		const u32 qr = psq && st ? newest(S_GQR + (w >> (q.mem & MF_X ? 7 : 12) & 7)) : 0;
		const bool two16 = qr && size == 8 && V(qr).op == V_K && (V(qr).a & 5) == 5;
		if (two16)
			E.made[2 * here(g)] = word_of(mk(V_EXP, mk(V_EXP, k32(V(qr).a & 0x3F07), newest(S_PS0 + d), EV_LIST), newest(S_PS1 + d), EV_LIST), 9);
		for (u32 k = 0; k < 2 && st; k++)
			if (in >> k & 1)
				def(g, k ? G_MEM : G_FRM, cnt > 1 ? words(m[k]) : two16                                  ? mk(V_RAM, m[k], ea, 4 | E.made[2 * here(g)] << 8)
				                                                  : psq && plain && size == 8            ? mk(V_RAM, mk(V_RAM, m[k], ea, 4 | f32_of(newest(S_PS0 + d)) << 8), add(ea, 4), 4 | f32_of(newest(S_PS1 + d)) << 8)
				                                                    : op == GOP_stswi                    ? mk(V_RAM, m[k], a ? base : k32(0), b ? b : 32)
				                                                      : q.mem & (MF_STR | MF_CL | MF_EC) ? mk(V_G, g, at, k ? G_MEM : G_FRM)
				                                                                                         : mk(V_RAM, m[k], ea, size | (q.mem & MF_FIW ? word_of(newest(S_PS0 + d), 9) : !plain        ? 0
				                                                                                                                                                                        : !fp         ? newest(S_GPR + d)
				                                                                                                                                                                          : size == 8 ? newest(S_PS0 + d)
				                                                                                                                                                                                      : f32_of(newest(S_PS0 + d)))
				                                                                                                               << 8));
		if (up)
			set(S_GPR + a, ea);
	}
	E.hdef[g] = hd;
	E.huse[g] = hu;
	const regset r = ud(op, w).def;
	u32 so = r.xs & XS_SO ? mk(V_G, g, at, S_SO) : newest(S_SO);
	for (u32 i = 0; i < n && op != GOP_mcrxr; i++)
		so = is[i].s == S_SO ? is[i].x : so;
	const auto cr = [&](u32 s, u32 x) {
		//(of its result)
		if (V(x).op == V_G && V(x).a == g && !(q.flags & F_FPU) && r.gprs && !(r.gprs & (r.gprs - 1)) && s == S_CR)
			x = cmp_of(newest(S_GPR + (u32)__builtin_ctz(r.gprs)), k32(0), 0);
		E.mcr[2 * here(g)] = x;
		def(g, s, (q.flags & F_RSO) || (!(q.flags & F_FPU) && ((q.flags & F_WCR0) || ((q.flags & F_RC) && (w & 1)))) ? with_so(x, so) : x);
	};
	//(an fp insn of the same is the same , whoever does it . how it rounds isn't looked at)
	const regset by = ud(op, w).use;
	const bool pure = (q.flags & F_FPU) && !(q.flags & (F_LOAD | F_STORE)) && !by.gprs && !by.crbits && !(by.xs & ~(u32)(XS_FPSCR | XS_MSR | XS_HID2)) && (by.fps0 | by.fps1);
	//(one that does the same to both halves : each of its own)
	const bool lanes = pure && op != GOP_ps_sum0 && op != GOP_ps_sum1 && op != GOP_ps_muls0 && op != GOP_ps_muls1 && op != GOP_ps_madds0 && op != GOP_ps_madds1 && (q.flags & F_PS);
	//(a sum is in one half , c in the other)
	const u32 sum = op == GOP_ps_sum0 ? 1 : op == GOP_ps_sum1 ? 0
	                                                          : 2;
	u32 all[2] = {};
	for (u32 l = 0; l < 2 && pure; l++)
	{
		all[l] = k32(0);
		for (u32 k = 6; k < 21; k += 5)
			for (u32 h = 0; h < 2 && q.kinds >> (k == 6 ? K_fC : k == 11 ? K_fB
			                                                             : K_fA) &
			                1;
			     h++)
				if (const u32 x = w >> k & 31; (h ? by.fps1 : by.fps0) >> x & 1 && (!lanes || h == l) && (sum == 2 || (k == 6) == (l == sum)))
					all[l] = mk(V_EXP, all[l], newest((h ? S_PS1 : S_PS0) + x), EV_LIST);
	}
	slots(r, false, [&](u32 s) {
		//(--fp fast : fp insns leave it alone)
		if (s == S_FPSCR && jit_fp_fast && (q.flags & F_FPU) && !((q.kinds >> K_fsfD | q.kinds >> K_fsbD | q.kinds >> K_fsfS | q.kinds >> K_FM) & 1))
			return;
		for (u32 i = 0; i < n; i++)
			if (is[i].s == s)
				return s >= S_CR && s < S_CR + 8 ? cr(s, is[i].x) : def(g, s, is[i].x);
		//(a single has it in both . --fp exact : not of doubles . ps_sum1's sum is ps_sum0's , the other half)
		u32 x = s >= S_PS1 && s < S_CR && w >> 26 == 59 && jit_fp_fast ? newest(s - 32) : pure && s >= S_PS0 && s < S_CR ? mk(V_EXP, all[s >= S_PS1], k32(0), op == GOP_ps_sum1 && s >= S_PS1 ? EV_FP | 2 * GOP_ps_sum0 : EV_FP | 2 * op | (!lanes && s >= S_PS1))
		                                                                                                                 : mk(V_G, g, at, s);
		if (s == S_CR && op == GOP_stwcx_dot)
			x = with_bit(k32(0), 1, E.mcr[2 * here(g) + 1] = mk(V_G, g, at, G_BIT));
		s >= S_CR&& s < S_CR + 8 ? cr(s, x) : def(g, s, x);
	});
	//a function we do ourselves
	const aot_sum* m;
	if (const aot_hle* h = hle_at(g, &m))
	{
		sset o = m->out;
		if (!m->ok)
			o = ss_all();
		//(what it may leave in a slot and ours doesn't write : hle_abi , nobody looks)
		sset own;
		aot_hle_set(h->out, &own);
		ss_or(o, own);
		//(ours last : an insn's row is one of the last two that were made)
		for (u32 k = 0; k < 2; k++)
			for (u32 s = 0; s < S_GUEST_END; s++)
				if (ss_has(o, s) && ss_has(own, s) == (k != 0))
					def(g, s, k ? mk(V_G, g, at, s | 0x100) : mk(V_FREE, 0));
		//(one that never runs the function's code has no memory)
		if (h->fl & AH_OWN)
		{
			def(g, G_MEM, mk(V_G, g, at, G_MEM));
			def(g, G_FRM, mk(V_G, g, at, G_FRM));
		}
	}
}
static gset g_before(u32 k, u32 g);
static void g_back(gset& x, u32 g);
//the slots somebody may still read behind the guest insns before g
static gset live_at(u32 g)
{
	const item& t = E.it[E.k];
	gset x = { ss_all(), 0, ~0u };
	//(the segment is the one of the block before)
	if (t.at == NOV && g >= E.sg.g0 && g <= E.sg.g1)
	{
		x = E.live[E.k];
		for (u32 i = E.sg.g1; i-- > g;)
			g_back(x, i);
	}
	else if (g >= t.g0 && g <= t.g1)
		x = g_before(E.k, g);
	return x;
}
//slot s has x , all of it or what is alive of a cr's bits , where it is y . w : what somebody reads
static bool near(const gset& w, u32 s, u32 x, u32 y)
{
	if (!ss_has(w.s, s) || alike(x, y))
		return true;
	const u32 c = s >= S_CR && s < S_CR + 8 ? w.c << 4 * (s - S_CR) >> 28 : 0;
	for (u32 i = 0; i < 4 && c; i++)
		if ((c >> i & 1) && !alike(crbit(x, i), crbit(y, i)))
			return false;
	return c != 0;
}
static void begin(u32 at, u32 g0, u32 g1)
{
	settle();
	E.sg.ev = E.evi[E.k];
	for (u32 g = g0, e = E.sg.ev; g < g1; g++, e++)
	{
		E.any[g] = e;
		E.made[2 * e] = E.made[2 * e + 1] = E.mcr[2 * e] = E.mcr[2 * e + 1] = 0;
		E.made0[2 * e] = E.made0[2 * e + 1] = E.mcr0[2 * e] = E.mcr0[2 * e + 1] = 0;
	}
	E.sg.at = at;
	E.nal = 0;
	E.sg.g0 = E.sg.g = g0;
	E.sg.g1 = g1;
	E.sg.on = 0;
	E.sg.c0 = E.sg.c1 = 0;
	for (u32 g = g0; g < g1; g++)
		insn(g);
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (E.late[s] > g0 && E.late[s] <= g1)
		{
			const u32 g = E.late[s];
			E.late[s] = 0;
			had(s, g, E.cur[E.cx + s]);
		}
}

//---- maps ----
//what entry i of node id's map says its slot holds , NOV : nothing that can be named (a compare , the context) . s : the guest's place
static u32 told_as(u32 i, u32* s)
{
	const nfn& f = *E.f;
	const u64 e = f.pool[i], y = f.pool[i + 1];
	const u32 k = sm_kind(e), l = sm_loc(e), h = l & 0xFF, x = l >> 8;
	*s = sm_slot(e);
	if (*s == S_GP)
		*s = G_GP;
	else if (*s >= S_MEM)
	{
		*s -= S_MEM;
		u32 j = 0;
		while (j < f.fr.nh && f.fr.hs[j].slot != *s)
			j++;
		const bool half = *s >= S_PS1 && *s < S_CR;
		if (j == f.fr.nh)
		{
			bad("a save of a slot nobody saves");
			return NOV;
		}
		*s = word(add(mk(V_IN, S_GPR + 1), (u32)f.fr.hs[j].at));
		//(a word of memory : ps1's is a float)
		if (half)
		{
			const u32 v = k == SMK_F32 ? get(h) : k == SMK_CTX     ? f32_of(E.cur[E.cx + l])
			                                      : k == SMK_SPILL ? f32_of(two(E.cur[L_F + 2 * l], E.cur[L_F + 2 * l + 1], 0))
			                                        : k == SMK_REG ? f32_of(get(h))
			                                          : k == SMK_K ? f32_of(mk(V_K, (u32)y, (u32)(y >> 32)))
			                                                       : NOV;
			return v;
		}
	}
	const bool dbl = sm_slot(e) < S_GP && slot_inf(sm_slot(e)).ty == T_F64;
	switch (k)
	{
	case SMK_REG:
	case SMK_WORD:
		return get(h);
	case SMK_SPILL:
		return dbl || (sm_slot(e) >= S_MEM && slot_inf(sm_slot(e) - S_MEM).ty == T_F64) ? two(E.cur[L_F + 2 * l], E.cur[L_F + 2 * l + 1], 0) : E.cur[L_F + 2 * l];
	case SMK_F32:
		return x ? NOV : f64_of(get(h));
	case SMK_K:
		return mk(V_K, (u32)y, (u32)(y >> 32));
	case SMK_HPTR:
		return sub(x == HR_NONE ? k32((u32)y) : get(x), get(h));
	case SMK_ADD:
		return add(get(h), (u32)y);
	case SMK_CTX:
		return E.cur[E.cx + l];
	case SMK_RET:
		return mk(V_IN, S_LR);
	case SMK_HOME:
		return *s < S_GUEST_END ? E.cur[E.cx + *s] : NOV;
	}
	return NOV;
}
static u32 told(u32 i, u32* s)
{
	const u32 x = told_as(i, s), t = sm_slot(E.f->pool[i]);
	return x != NOV && t >= S_MEM + S_PS0 && t < S_MEM + S_PS1 ? word_of(x, 8) : x;
}
template<typename F>
static void each(u32 id, F fn)
{
	const nfn& f = *E.f;
	const u32 l = f.smap[id];
	if (l == NIR_NOSMAP || h_was(f.n[id].op) == OP_h_ret)
		return;
	for (u32 i = l + 1, e = l + 1 + (u32)f.pool[l]; i < e && !E.bad; i += sm_words(sm_kind(f.pool[i])))
		fn(i);
}
//entry i , a compare , once the other slots are there : so the one it takes
static u32 told_cmp(u32 i, u32 so)
{
	const u64 e = E.f->pool[i];
	const u32 k = sm_kind(e), l = sm_loc(e), x = l >> 8, y = (u32)E.f->pool[i + 1];
	const bool ka = (l & 0xFF) == HR_NONE;
	return with_so(cmp_of(ka ? k32(y) : get(l & 0xFF), x == HR_NONE ? k32(ka ? 0 : y) : get(x), k == SMK_CMPU), so);
}
//.. they are what the guest has before its insn g
static void maps(u32 id, u32 g, const gset& w)
{
	//(a compare's so is the one the context has once the others are there)
	u32 so = E.cur[E.cx + S_SO];
	each(id, [&](u32 i) {
		if (u32 s; sm_slot(E.f->pool[i]) == S_SO)
			if (const u32 x = told(i, &s); x != NOV)
				so = x;
	});
	each(id, [&](u32 i) {
		u32 s;
		const u32 k = sm_kind(E.f->pool[i]);
		u32 x = told(i, &s);
		if (k == SMK_CMPS || k == SMK_CMPU)
			x = told_cmp(i, so);
		if (E.bad || (s == NOV && x != NOV))
			return bad("a save nobody can place");
		if ((k == SMK_CMPS || k == SMK_CMPU) && E.say && V(asof(s, g)).op == V_CR && ss_has(w.s, s) && !alike(V(asof(s, g)).b, so))
			return bad("cr%u is a compare w/ another so than the one that will be there", s - S_CR);
		//(a pin's , or one written before it is read : nobody wants it . a save that isn't made yet here on some way either)
		bool any = s >= S_GUEST_END || ss_has(w.s, s);
		for (u32 u = 0; u < E.f->fr.nh; u++)
			any &= sm_slot(E.f->pool[i]) != (u32)S_MEM + E.f->fr.hs[u].slot || (w.h >> u & 1);
		spare = s >= S_GUEST_END && s != NOV && aot_cur.p && !aot_on(*aot_cur.p->cfg, ANP_SAVES);
		const bool is = x == NOV || !any || same(asof(s, g), x);
		spare = false;
		if (!is && E.say && !(s < S_GUEST_END && near(w, s, asof(s, g), x)))
			bad("the map's value of slot %u can't be it%s", sm_slot(E.f->pool[i]), shown(asof(s, g), x));
	});
}

//---- a row ----
static bool starts(u32 op)
{
	return op == OP_a32_gblk || op == OP_a32_gchg || op == OP_h_gblk || op == OP_h_gchg;
}
static const ir_eff& eff_of(u32 id)
{
	const irn& n = E.f->n[id];
	return E.f->eff[opay(n.a[h_effk(n.op)]) & 0xFFFF];
}
static bool is_call(u32 op)
{
	return op == OP_a32_call || op == OP_a32_calli;
}
//the call writes slot s's place in the context
static bool writes(const ir_eff& e, u32 s)
{
	return (e.fl & EF_UNK) || ss_has(e.out, s);
}
//.. it may be another one behind it (r1 comes back : sp_paired)
static bool may(const ir_eff& e, u32 s)
{
	return (s != S_GPR + 1 || !aot_cur.p || !(aot_cur.p->cfg->assume & AA_SP_PAIRED)) && writes(e, s);
}
static u32 pos_of(u32 id)
{
	const u32 g = E.f->gidx[id];
	return g >= E.sg.g0 && g < E.sg.g1 ? g : E.sg.g1;
}
//the guest insns done where a row w/o one is
static u32 by_now(u32 id)
{
	const nfn& f = *E.f;
	const u32 e = blk_lim(f, blk[id]);
	for (u32 i = E.i; i < e; i++)
	{
		const u32 q = f.seq[i], g = f.gidx[q], op = f.n[q].op;
		if (g >= f.ng || (f.n[q].fl & NF_RA) || op == OP_h_stctx || op == OP_a32_ltst)
			continue;
		if (q == E.sg.at)
			return E.sg.g0;
		if (g < E.sg.g0 || g >= E.sg.g1 || starts(op))
			break;
		return std::max(E.sg.g, g + ((kOps[op].fl & OF_TERM) != 0));
	}
	return E.sg.g1;
}
//what slot s has at n is wanted by a way out behind row E.i , before an insn writes it again
static bool wanted(u32 s, u32 n)
{
	const nfn& f = *E.f;
	u32 g = E.sg.g1;
	for (u32 i = E.last[s]; i && E.sg.g0 + (DK(i - 1) & 0x3FF) >= n; i = DK(i - 1) >> 20)
		g = E.sg.g0 + (DK(i - 1) & 0x3FF);
	for (u32 i = E.i, e = blk_lim(f, blk[f.seq[i]]); i < e; i++)
	{
		const u32 q = f.seq[i], op = f.n[q].op;
		if (q != E.sg.at && starts(op))
			return false;
		if (nir_leaves(f, q) || is_call(op))
			return f.gidx[q] >= f.ng || f.gidx[q] <= g;
	}
	return false;
}
//it is what the guest has at the segment's end , not what it has now
static bool at_end(u32 id, u32 s, u32 x)
{
	const nfn& f = *E.f;
	const u32 n = by_now(id);
	if (asof(s, E.sg.g1) == x || (asof(s, n) == x && V(asof(s, E.sg.g1)).op == V_K))
		return asof(s, n) != x;
	if (asof(s, n) != asof(s, E.sg.g1) && !wanted(s, n))
		return true;
	if (asof(s, n) == x)
		return false;
	const u32 now = asof(s, n), end = asof(s, E.sg.g1);
	if (now == end)
		return false;
	opnd o = f.n[id].a[1];
	while (okind(o) == K_VAL && f.n[val_id(o)].op == OP_h_copy)
		o = f.n[val_id(o)].a[0];
	//(a value in a slot : it was made elsewhere , the allocator's note says by whom)
	if (okind(o) == K_VAL && f.n[val_id(o)].op == OP_h_fill && okind(f.aux[val_id(o)]) == K_VAL)
		o = (opnd)f.aux[val_id(o)];
	//(made for the insn that one of them is of)
	if (okind(o) == K_VAL && made_for(val_id(o), now) != made_for(val_id(o), end))
		return made_for(val_id(o), end);
	const bool an = alike(x, now), ae = alike(x, end);
	if (an != ae)
		return ae;
	//(the context has that one already . two pointers' distance is one the loop has of them : as they are now)
	if (u32 k; E.cur[E.cx + s] == now && V(root(x, &k)).op != V_SUB)
		return true;
	return okind(o) == K_VAL && f.gidx[val_id(o)] >= E.sg.g0 && f.gidx[val_id(o)] < E.sg.g1;
}
//guest insns done once slot s is written in a guest block that starts further down in this one , 0 : it isn't
static u32 later(u32 s)
{
	const nfn& f = *E.f;
	const u32 b = blk[f.seq[E.i]];
	for (u32 k = E.i0[b]; k < E.i0[b + 1]; k++)
		for (u32 g = E.it[k].i0 > E.i ? E.it[k].g1 : 0; g-- > E.it[k].g0;)
			if (const u32 op = f.g[g].gop; op < GOP_INVALID)
				if (const regset d = ud(op, f.g[g].word).def; s < S_PS0 ? d.gprs >> s & 1 : s < S_PS1 ? d.fps0 >> (s - S_PS0) & 1
				                                                                                      : s < S_CR && d.fps1 >> (s - S_PS1) & 1)
					return g + 1;
	return 0;
}
//the call id (or what it is passed) is of a function we do ourselves , ours has left it alone : its arguments are what they were ,
//only lr is the call's
static bool left_alone(u32 id)
{
	const nfn& f = *E.f;
	const u32 g = f.gidx[id];
	const auto goes = [](u32 op) { return is_call(op) || op == OP_a32_tail || op == OP_a32_taili; };
	//(what is passed : up to who takes it , a result up to the return)
	if (f.n[id].op == OP_h_cvput)
		for (u32 i = E.i; !goes(f.n[id].op) && !(kOps[f.n[id].op].fl & OF_TERM) && i + 1 < f.nseq;)
			id = f.seq[++i];
	const aot_sum* m;
	return goes(f.n[id].op) && f.gidx[id] == g && g >= E.sg.g0 && g < E.sg.g1 && hle_at(g, &m);
}
//it says that slot s has x once its insn is done . (nobody else knows what a row made of things it hasn't heard of is)
static void stored(u32 id, u32 s, u32 x)
{
	//(one w/o is the end of the guest block's , if what it stores was made in it , or else has gone down to where it
	//is wanted)
	const nfn& f = *E.f;
	const bool own = f.gidx[id] < f.ng;
	if (!own && E.n < 40)
		E.old[id] = at_end(id, s, x);
	u32 g = own ? E.f->gidx[id] + 1u : E.old[id] ? E.sg.g1
	                                             : by_now(id);
	//(for the interpreter , it does that insn)
	for (u32 i = E.i, e = blk_lim(*E.f, blk[id]); i < e && own && g > E.sg.g0 && (E.f->seq[i] == E.sg.at || !starts(E.f->n[E.f->seq[i]].op)); i++)
		if (E.f->n[E.f->seq[i]].op == OP_h_interp && E.f->gidx[E.f->seq[i]] == E.f->gidx[id])
		{
			g--;
			break;
		}
	const bool st = E.f->n[id].op != OP_h_cvput && s < S_GUEST_END;
	if (const u32 l = st && !own && asof(s, g) == asof(s, E.sg.g1) && !wanted(s, by_now(id)) && !alike(x, asof(s, g)) ? later(s) : 0)
		g = l;
	if (!st && own && s != S_LR && left_alone(id))
		g = f.gidx[id];
	if (st)
		E.late[s] = 0;
	if (g < E.sg.g0 || g > E.sg.g1)
	{
		if (st)
			E.late[s] = g;
		return;
	}
	const u32 now = asof(s, g);
	//(before a return , a result only others who leave theirs there have callers for)
	if (const u32 e = f.seq[blk_lim(f, blk[id]) - 1]; !st && f.n[e].op == OP_a32_fret && aot_cur.p && !ss_has(aot_cur.p->fn[aot_cur.fn].sum.live_out, s))
		return;
	//(a constant every caller of who is called has there , and this one's callers have it for it : aot_facts' word for that)
	if (!st && (cv_fl(f.aux[id]) & CVF_KNOWN) && now == mk(V_IN, s) && s < S_CR && (s & 31) >= 14)
		return;
	//(what a store leaves there is seen at the ways out and in : this one only gives it a name)
	if (st)
		had(s, g, x);
	else if (!same(now, x) && E.say && !near(live_at(g), s, x, now))
		bad("slot %u can't have this value", s);
}
//how far behind x the access id is , NOV : who knows
static u32 off_of(u32 id, u32 x)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	const bool h = n.op >= OP_a32_hld8 && n.op <= OP_a32_hst64;
	const u32 p = of(n.a[0]);
	u32 i, j;
	if (okind(n.a[1]) == K_VAL || (h && V(p).op != V_HP))
		return NOV;
	const u32 q = root(h ? V(p).a : p, &i), r = root(x, &j), d = h ? (u32)hma_d(f.pool[f.aux[id]]) : 0;
	//(cached or not is the same)
	if (V(q).op == V_K && V(r).op == V_K)
		return (u32)((s32)((V(q).a + d - V(r).a) << 2) >> 2);
	return q == r || (h && alike(q, r)) ? i + d - j : NOV;
}
//(--fp exact) a float at an address that is no word's is an alignment exception : the guest block looks before , a way in goes
//past what the ones before it have looked at
static void aligned(u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	const u32 g = f.gidx[id], p = okind(n.a[0]) == K_VAL ? of(n.a[0]) : 0;
	if (n.op == OP_a32_al4 || n.op == OP_a32_al4g)
	{
		E.al[E.nal++ & 15] = p;
		return;
	}
	const bool mem = (n.op >= OP_a32_fld8 && n.op <= OP_a32_fst32) || (n.op >= OP_a32_hld8 && n.op <= OP_a32_hst64);
	if (!mem || !E.say || g >= f.ng || f.g[g].gop >= GOP_INVALID || !(desc(f.g[g].gop).flags & F_FPU) || !(desc(f.g[g].gop).flags & (F_LOAD | F_STORE)) || (p && V(p).op == V_K && !(V(p).a & 3)))
		return;
	u32 i, j;
	const bool h = n.op >= OP_a32_hld8;
	const u32 q = root(h && V(p).op == V_HP ? V(p).a : p, &i);
	i += h ? (u32)hma_d(f.pool[f.aux[id]]) : 0;
	for (u32 k = 0; k < std::min(E.nal, 16u); k++)
		if (const u32 r = root(E.al[k], &j); !((i - j) & 3) && (q == r || alike(q, r)))
			return;
	bad("a float at an address nobody looked at in this guest block");
}
//the plain load a row w/ a test in it , or one by C , does
static u32 ld_op(u32 id)
{
	const nfn& f = *E.f;
	const u32 op = f.n[id].op, m = op == OP_a32_evcall ? (u32)(f.pool[f.aux[id]] >> 32) : 0u;
	if (op >= OP_a32_mld8 && op <= OP_a32_mld32)
		return op - OP_a32_mld8 + OP_a32_fld8;
	if (m >= OP_ld8 && m <= OP_ld32)
		return m - OP_ld8 + OP_a32_fld8;
	if (m >= OP_iord8 && m <= OP_iord32)
		return m - OP_iord8 + OP_a32_fld8;
	if (m == OP_mmio_r8)
		return OP_a32_fld8;
	if (m == OP_mmio_r16)
		return OP_a32_fld16;
	return m == OP_mmio_r32 ? (u32)OP_a32_fld32 : op;
}
static u32 mem_at(u32 g, u32 s)
{
	return device(E.f->g[g].gpc) ? own_mem(g) : asof(s, g);
}
//a row that does a guest's load of one word (two) as it is : what that insn has , NOV none
static u32 loaded(u32 id, u32 h, u32 g)
{
	const nfn& f = *E.f;
	if (g < E.sg.g0 || g >= E.sg.g1 || f.g[g].gop >= GOP_INVALID || (ld_op(id) == f.n[id].op && !(kOps[f.n[id].op].fl & OF_MEMR) && !((hopi(f.n[id].op).hf & HF_MEM) && kOps[f.n[id].op].nr)))
		return NOV;
	const op_desc& d = desc(f.g[g].gop);
	//(lmw , lswi : by the address)
	if (const u32 op = ld_op(id); (d.flags & F_LOAD) && ((d.mem & MF_MULTI) ? op == OP_a32_hld32 || op == OP_a32_fld32 : f.g[g].gop == GOP_lswi && (op == OP_a32_hld8 || op == OP_a32_fld8)))
	{
		const u32 w = f.g[g].word, a = w >> 16 & 31, ea = a ? asof(S_GPR + a, g) : k32(0), k = off_of(id, ea) - ((d.mem & MF_MULTI) ? (u32)(s32)(s16)w : 0);
		if (!(d.mem & MF_MULTI))
			return k < 32 ? load_of(add(ea, k), mems(g, add(ea, k)), mem_at(g, G_FRM), mem_at(g, G_MEM), 1) : NOV;
		return !(k & 3) && k / 4 + (w >> 21 & 31) < 32 ? asof(S_GPR + (w >> 21 & 31) + k / 4, g + 1) : NOV;
	}
	const u32 c = hr_cls(h), t = f.g[g].word >> 21 & 31, z = d.mem & MF_SIZE;
	const u32 op = ld_op(id);
	//(the integers of a psq_l , a double's words : by the address , another load may take them for its own . a device has others each time)
	const u32 n = op == OP_a32_hld8 || op == OP_a32_fld8 ? 1 : op == OP_a32_hld16 || op == OP_a32_fld16   ? 2
	                                                           : op == OP_a32_hld32 || op == OP_a32_fld32 ? 4
	                                                                                                      : 0;
	if ((d.flags & F_LOAD) && ((d.mem & MF_PSQ) || ((d.flags & F_FPU) && z == 8)) && n && c == A32C_G)
	{
		const u32 a = f.g[g].word >> 16 & 31, r0 = a ? asof(S_GPR + a, g) : k32(0), r = d.mem & MF_X ? alu(GOP_addx, r0, asof(S_GPR + (f.g[g].word >> 11 & 31), g)) : r0, k = off_of(id, r), ea = k == NOV ? NOV : add(r, k);
		return ea == NOV || (V(ea).op == V_K && (V(ea).a & 0x3FFFFFFF) >= 0x0C000000) ? NOV : load_of(ea, mems(g, ea), mem_at(g, G_FRM), mem_at(g, G_MEM), n);
	}
	if ((d.flags & F_LOAD) && !(d.mem & ~(MF_SIZE | MF_UPD | MF_X | MF_SX)) && (z == 1 ? op == OP_a32_hld8 || op == OP_a32_fld8 : z != 2          ? false
	                                                                                                                              : d.mem & MF_SX ? op == OP_a32_hld16s || op == OP_a32_fld16s
	                                                                                                                                              : op == OP_a32_hld16 || op == OP_a32_fld16))
		return asof(S_GPR + t, g + 1);
	//(a word in both halves of a pair , or 1.0 in the other one)
	if ((op == OP_a32_hld32 || op == OP_a32_fmld) && c == A32C_P)
	{
		const u32 y = loaded(id, mk_hr(A32C_S, 0), g);
		return y == NOV ? NOV : two(y, (op == OP_a32_hld32 ? hma_one(f.pool[f.aux[id]]) : (f.aux[id] & FMA_ONE) != 0) ? k32(0x3F800000) : y, 0);
	}
	//(a pair of what two of them load)
	if ((op == OP_a32_hld64 || op == OP_a32_fmld2) && c == A32C_P)
	{
		const u32 a = op == OP_a32_hld64 ? (u32)f.pool[f.aux[id]] : f.aux[id], o = g + (a & 0xFFFF);
		if (!(a & FMA_TWO) || o >= E.sg.g1 || f.g[o].gop >= GOP_INVALID)
			return NOV;
		//(each word at its insn's address , both as the memory was at the first)
		u32 x[2];
		for (u32 k = 0; k < 2; k++)
		{
			const u32 q = k ? o : g, w = f.g[q].word, m = desc(f.g[q].gop).mem, up = m & MF_X ? 10 : 15;
			const bool psq = m & MF_PSQ;
			//(a psq_l of one , floats)
			if (psq ? !(w >> up & 1) || (w >> (up - 3) & 7) : (m & ~(MF_FS | MF_UPD | MF_X)) != 4)
				return NOV;
			if (!(desc(f.g[q].gop).flags & F_LOAD) || !(desc(f.g[q].gop).flags & F_FPU))
				return NOV;
			const u32 ea = E.ea[here(q)];
			const u32 p = word(ea), y = p != NOV ? asof(p, g) : 0;
			x[k] = p != NOV && mine(y) ? y : load_of(ea, mems(q, ea), mem_at(g, G_FRM), mem_at(g, G_MEM), 4);
		}
		const bool up = a & FMA_LOW;
		return two(x[up], x[!up], 0);
	}
	if (!(d.flags & F_LOAD) || (d.mem & ~(MF_SIZE | MF_FS | MF_UPD | MF_X)) || z < 4 || (z == 4) != (c == A32C_G || c == A32C_S))
		return NOV;
	if (!(d.flags & F_FPU))
		return c == A32C_G ? asof(S_GPR + t, g + 1) : NOV;
	return c == A32C_S || c == A32C_G ? f32_of(asof(S_PS0 + t, g + 1)) : c == A32C_D ? asof(S_PS0 + t, g + 1)
	                                                                                 : NOV;
}
//(a load that stands in front of its guest block : the insn's once that is there)
static u32 ahead(u32 id, u32 r, u32 h, u32 g)
{
	const u32 x = mk(V_ROW, id, r);
	if (g >= E.sg.g1 && g < E.f->ng && E.nah < sizeof(E.ah) / sizeof(E.ah[0]) && ((hopi(E.f->n[id].op).hf & HF_MEM) || (kOps[E.f->n[id].op].fl & OF_MEMR)))
		E.ah[E.nah++] = { x, id, h, g };
	return x;
}
static void here_now()
{
	for (u32 k = 0; k < E.nah; k++)
		if (const auto& a = E.ah[k]; a.g >= E.sg.g0 && a.g < E.sg.g1)
			if (const u32 y = loaded(a.id, a.h, a.g); y != NOV)
				for (u32 i = 0; i < E.cx; i++)
					E.cur[i] = E.cur[i] == a.x ? y : E.cur[i];
}
static void cvgets(u32 i, u32 e)
{
	const nfn& f = *E.f;
	for (; i < e; i++)
	{
		const u32 id = f.seq[i], op = f.n[id].op;
		if (op == OP_a32_stk || op == OP_a32_prol)
			continue;
		if (op != OP_h_cvget)
			return;
		const u32 s = slot_of(f.n[id].a[0]), h = cv_hr(f.aux[id]);
		put(h, hr_cls(h) == A32C_S ? f32_of(E.cur[E.gx + s]) : E.cur[E.gx + s]);
		if (!(cv_fl(f.aux[id]) & CVF_BOTH))
			E.cur[E.cx + s] = mk(V_ANY, id, s);
	}
}
//what a row makes by what it is made of : of one that has gone somewhere else , or it is the insn's to the letter
static u32 loose(u32 id, u32 x)
{
	if (x != NOV && V(x).op == V_EXP)
		E.v[x].row = id;
	return x;
}
//a cr field , as the context has it
static bool is_cr(u32 x)
{
	const val& v = V(x);
	const u32 s = v.op == V_PHI ? (v.b >> 8 >= E.gx ? (v.b >> 8) - E.gx : (v.b >> 8) - E.cx) : v.op == V_IN     ? v.a
	                                                                                           : v.op == V_CALL ? v.b
	                                                                                             : v.op == V_G  ? v.c
	                                                                                                            : 0;
	return v.op == V_CR || (v.op == V_EXP && (v.c == GOP_mtcrf || (v.c >= EV_CMP && v.c < EV_GET))) || (s >= S_CR && s < S_CR + 8);
}
static u32 brings(const u32* w, u32 q, bool one);
static bool one_at(u32 h);
static u32 stride();
//.. , or one in a place of the host's : where ways meet all of them bring one
static bool crs(u32 x)
{
	const nfn& f = *E.f;
	u32 t[64] = { x }, n = 1;
	for (u32 i = 0; i < n; i++)
	{
		const val v = V(t[i]);
		if (v.op == V_K ? !(v.a & ~0x01010101u) : is_cr(t[i]))
			continue;
		if (v.op != V_PHI || v.b >> 8 >= E.cx || (v.b & 0xFF))
			return false;
		for (u32 k = 0; k < f.b[v.a].npred; k++)
			if (const u32 p = f.pred[f.b[v.a].pred_ofs + k]; f.rpoi[p] != NIR_NOBLK && E.done[p])
				if (const u32 y = brings(E.out + p * (size_t)stride(), v.b >> 8, one_at(v.a)); std::find(t, t + n, y) == t + n)
				{
					if (n == 64)
						return false;
					t[n++] = y;
				}
	}
	return true;
}
//is k one of a cr's bits in value x , a word of the context's
static bool cr_bit(u32 id, u32 x, u32 k)
{
	return E.f->n[id].ty == T_I32 && k && !(k & (k - 1)) && !(k & ~0x01010101u) && is_cr(x);
}
//operand y w/ a row's shift , 0 : none we have
static u32 shifted(u32 y, u32 x)
{
	const u32 k = x & 31;
	return !x ? y : !k       ? 0
	                : x > 95 ? turned(y, (32 - k) << 11 | 31 << 1)
	                         : alu(x < 32 ? GOP_slwx : x < 64 ? GOP_srwx
	                                                          : GOP_srawx,
	                               y, k32(k));
}
//a row's operand as an integer
static u32 arg(u32 id, u32 k)
{
	const opnd o = E.f->n[id].a[k];
	return okind(o) == K_VAL && E.f->n[val_id(o)].ty == T_CR4 ? nib(of(o)) : of(o);
}
//.. of a row that makes a cr field
static u32 arg_cr(u32 id, u32 k)
{
	const opnd o = E.f->n[id].a[k];
	const u32 ty = okind(o) == K_VAL ? E.f->n[val_id(o)].ty : 0u;
	return okind(o) == ::K_IMM ? cr_word((u32)imm_val(o)) : ty == T_CR4  ? of(o)
	                                                        : ty == T_I1 ? with_so(k32(0), of(o))
	                                                                     : NOV;
}
//what holds by the host's flags , 0 / 1
static u32 holds(u32 cc)
{
	if (cc & 1 && cc < 14)
	{
		const u32 x = holds(cc ^ 1);
		return x == NOV ? x : not1(x);
	}
	const bool c = E.cmp[0] && E.cmp[1];
	if (E.fcmp && c)
	{
		//(one of the four , so : the so's place)
		const u32 x = cmpd_of(E.cmp[0], E.cmp[1]);
		const auto bit = [&](u32 i) { return crbit(x, i); };
		return cc == 0 ? bit(1) : cc == 2            ? not1(bit(3))
		                          : cc == 4          ? bit(3)
		                            : cc == 6        ? bit(0)
		                              : cc == 8      ? alu(GOP_orx, bit(2), bit(0))
		                                : cc == 10   ? alu(GOP_orx, bit(2), bit(1))
		                                  : cc == 12 ? bit(2)
		                                             : NOV;
	}
	switch (cc)
	{
	case 0:
		return c ? is_eq(E.cmp[0], E.cmp[1]) : E.z ? is_eq(E.z, k32(0))
		                                           : NOV;
	case 2:
		return c ? not1(crbit(cmp_of(E.cmp[0], E.cmp[1], 1), 3)) : E.cy ? E.cy
		                                                                : NOV;
	case 4:
		return E.z ? alu(GOP_srwx, E.z, k32(31)) : NOV;
	}
	//(hi , ge , gt)
	return !c || cc == 6 || cc == 14 ? NOV : cc == 10 ? not1(crbit(cmp_of(E.cmp[0], E.cmp[1], 0), 3))
	                                                  : crbit(cmp_of(E.cmp[0], E.cmp[1], cc == 8), 2);
}
//rows of integers , NOV : it isn't one
static u32 whole(u32 id)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	u32 g = 0;
	switch (n.op)
	{
	case OP_a32_setcc:
		return holds((u32)imm_val(n.a[0]));
	case OP_a32_csel: {
		const u32 c = holds((u32)imm_val(n.a[0])), x = n.ty == T_CR4 ? arg_cr(id, 1) : arg(id, 1), y = n.ty == T_CR4 ? arg_cr(id, 2) : arg(id, 2);
		if (c == NOV || x == NOV || y == NOV || n.ty > T_I32)
			return NOV;
		return alu(GOP_orx, alu(GOP_andx, x, alu(GOP_subfx, c, k32(0))), alu(GOP_andx, y, add(c, ~0u)));
	}
	case OP_a32_mvn: {
		const u32 y = shifted(arg(id, 0), f.aux[id]);
		return n.ty == T_I32 && y ? alu(GOP_xorx, y, k32(~0u)) : NOV;
	}
	case OP_a32_clz:
		return lead(arg(id, 0));
	case OP_a32_sxtb:
	case OP_a32_sxth: {
		const bool b = n.op == OP_a32_sxtb;
		const u32 y = arg(id, 0), e = b ? GOP_extsbx : GOP_extshx;
		return V(y).op == V_K ? k32(fold(e, 0, V(y).a, 0)) : mk(V_EXP, y, b ? 954 << 1 : 922 << 1, e);
	}
	case OP_a32_uxtb:
	case OP_a32_uxth:
		return alu(GOP_andx, arg(id, 0), k32(n.op == OP_a32_uxtb ? 0xFF : 0xFFFF));
	case OP_a32_ubfx:
		return n.ty != T_CR4 && f.aux[id] >> 8 < 32 ? bits(arg(id, 0), f.aux[id] & 31, (1u << (f.aux[id] >> 8)) - 1) : NOV;
	case OP_a32_mul:
	case OP_a32_umull:
	case OP_a32_smull:
		return alu(GOP_mullwx, arg(id, 0), arg(id, 1));
	case OP_a32_lsl:
	case OP_a32_lsr:
	case OP_a32_asr:
	case OP_a32_ror: {
		//(a count in a register is the guest's six bits)
		const u32 y = of(n.a[1]);
		const val v = V(y);
		if (n.op == OP_a32_ror && n.ty == T_I32 && y && v.op != V_K)
			return turn_by(arg(id, 0), v.op == V_EXP && v.c == GOP_subfx && V(v.b).op == V_K && !(V(v.b).a & 31) ? v.a : alu(GOP_subfx, y, k32(0)));
		if (n.ty == T_CR4 || (v.op != V_K && !(v.op == V_EXP && v.c == GOP_andx && V(v.b).op == V_K && V(v.b).a < 64)) || (n.op == OP_a32_ror && v.op != V_K))
			return NOV;
		if (n.op == OP_a32_ror)
			return v.a & 31 ? shifted(arg(id, 0), 96 | (v.a & 31)) : arg(id, 0);
		return alu(n.op == OP_a32_lsl ? GOP_slwx : n.op == OP_a32_lsr ? GOP_srwx
		                                                              : GOP_srawx,
		           arg(id, 0), y);
	}
	case OP_a32_rsb:
	case OP_a32_rsbs:
		g = GOP_subfx;
		break;
	case OP_a32_and:
		g = GOP_andx;
		break;
	case OP_a32_orr:
		g = GOP_orx;
		break;
	case OP_a32_eor:
		g = GOP_xorx;
		break;
	case OP_a32_bic:
		g = GOP_andcx;
		break;
	default:
		return NOV;
	}
	const bool cr = n.ty == T_CR4;
	const u32 x = cr ? arg_cr(id, 0) : arg(id, 0), y = cr ? (f.aux[id] ? NOV : arg_cr(id, 1)) : shifted(arg(id, 1), f.aux[id]);
	if (n.ty > T_I32 && !cr)
		return NOV;
	if (x == NOV || y == NOV || !y)
		return NOV;
	return n.op == OP_a32_bic && n.ty == T_I1 ? alu(GOP_andx, x, not1(y)) : alu(g, x, y);
}
//a block's end by a compare for == : what is known on the ways behind it
static struct
{
	u32 x, k, to;//x is k in block to , coming from here
	u32 at, kr, r[32];//(its place there) , gprs aot_flow knows at its head (the lifter took its word) : what they are called there
} eqs[NIR_MAXB];
static void row(u32 id, u32 i, u32 e)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	const u32 h = o.nr ? f.hreg[id][0] : (u32)HR_NONE;
	u32 x = NOV;
	E.i = i;
	if (!jit_fp_fast)
		aligned(id);
	if (const u32 g = f.gidx[id]; g < f.ng)
		E.ev[id] = g >= E.sg.g0 && g < E.sg.g1 ? here(g) : E.any[g];
	//(the pipe's position : a row has the one the row before it left)
	const bool gp = n.op >= OP_a32_gpos && n.op <= OP_a32_gpcps;
	if (const u32 y = gp && n.op != OP_a32_gpos ? of(n.a[n.op >= OP_a32_gpcp]) : NOV; y != NOV && E.say && !alike(E.cur[E.gx + G_GP], y))
		bad("another position of the pipe than there is%s", shown(E.cur[E.gx + G_GP], y));
	if ((hopi(n.op).hf & (HF_WF | HF_CALL)) || n.op == OP_a32_fcmp)
	{
		const auto d = [&](u32 k) {
			const opnd o = n.a[k];
			const u32 c = okind(o) == K_VAL ? hcls_of(f, o) : (u32)A32C_D;
			return c == A32C_P ? f64_of(part(of(o), f.aux[id] >> (8 + k) & 1)) : c == A32C_S ? f64_of(of(o))
			                                                                                 : of(o);
		};
		const bool c = n.op == OP_a32_cmp, fp = n.op == OP_a32_fcmp || n.op == OP_a32_fcc;
		const u32 y = o.na > 1 && !fp ? shifted(arg(id, 1), f.aux[id]) : 0, a = o.na && !fp ? arg(id, 0) : 0, cy = E.cy, one = k32(1);
		E.cmp[0] = c || n.op == OP_a32_subs ? a : n.op == OP_a32_rsbs ? y
		                                          : fp                ? d(0)
		                                                              : 0;
		E.cmp[1] = c || n.op == OP_a32_subs ? y : n.op == OP_a32_rsbs ? a
		                                          : fp                ? d(1)
		                                                              : 0;
		E.fcmp = fp;
		E.z = E.cy = 0;
		const auto no = [](u32 v) { return alu(GOP_xorx, v, k32(~0u)); };
		if (n.op == OP_a32_adds || (cy && (n.op == OP_a32_adcs || n.op == OP_a32_sbcs || n.op == OP_a32_rscs)))
		{
			//(a0 + op1 + C , ~ of what is taken away)
			const u32 p = !y ? 0 : n.op == OP_a32_rscs ? no(a)
			                                           : a,
			          q = !y ? 0 : n.op == OP_a32_sbcs ? no(y)
					                                   : y,
			          in = n.op == OP_a32_adds ? k32(0) : cy;
			if (y)
				E.cy = carry_of(p, q, in), E.z = x = alu(GOP_addx, alu(GOP_addx, p, q), in);
		}
		else if (E.cmp[0] && E.cmp[1] && !fp)
			E.cy = carry_of(E.cmp[0], no(E.cmp[1]), one);
		else if (n.op == OP_a32_tst && y)
			E.z = alu(GOP_andx, a, y);
		else if ((n.op == OP_a32_lsls || n.op == OP_a32_lsrs) && y)
			E.z = x = alu(n.op == OP_a32_lsls ? GOP_slwx : GOP_srwx, a, y);
		x = x == NOV ? x : loose(id, x);
	}
	switch (n.op)
	{
	case OP_a32_bcc: {
		//(== or != to a constant)
		const u32 b = blk[id], cc = (u32)imm_val(n.a[0]), c = E.cmp[0] && E.cmp[1] && !E.fcmp && V(E.cmp[1]).op == V_K ? 1 : 0;
		u32 v = cc > 1 || f.b[b].succ[0] == f.b[b].succ[1] ? 0 : c ? E.cmp[0]
		                                                           : E.z,
		    to = c ? V(E.cmp[1]).a : 0;
		if (v && V(v).op == V_ADD)
			to -= V(v).b, v = V(v).a;
		eqs[b].x = v;
		eqs[b].k = v ? k32(to) : 0;
		eqs[b].to = f.b[b].succ[cc & 1];
		for (u32 e = 0; e < 2; e++)
			if (const irn& m = f.n[f.seq[blk_lim(f, f.b[b].succ[e]) - 1]]; m.op == OP_h_exit && imm_val(m.a[0]) == EK_PRECOND)
				E.tname[b] = E.cmp[0], test_far(b, cc);
		return;
	}
	case OP_h_phi:
	case OP_h_cvget:
	case OP_h_pinrd:
	case OP_h_cvput:
		if (n.op == OP_h_cvput)
			stored(id, slot_of(n.a[0]), of(n.a[1]));
		return;
	case OP_a32_crf:
		if (const u32 k = (u32)imm_val(n.a[0]), c = E.cmp[0] && E.cmp[1] && !E.fcmp ? cmp_of(E.cmp[k >> 2 & 1], E.cmp[~k >> 2 & 1], k & 1) : NOV; c != NOV)
			x = with_so(c, k32(0));
		break;
	case OP_a32_fpxc:
		x = of(n.a[1]);
		break;
	case OP_a32_fcmp:
	case OP_a32_fcrw:
		if (E.cmp[0] && E.fcmp && E.cmp[1])
			x = cmpd_of(E.cmp[0], E.cmp[1]);
		break;
	case OP_a32_bfi:
		if (n.ty == T_CR4 && f.aux[id] >> 8 == 1)
			x = loose(id, with_bit(of(n.a[0]), f.aux[id] & 0xFF, of(n.a[1])));
		else if (const u32 k = f.aux[id] & 0xFF, m = (1u << (f.aux[id] >> 8 & 31)) - 1; n.ty == T_I32 && m)
			x = loose(id, alu(GOP_orx, alu(GOP_andx, of(n.a[0]), k32(~(m << k))), alu(GOP_slwx, alu(GOP_andx, of(n.a[1]), k32(m)), k32(k))));
		break;
	case OP_a32_and:
	case OP_a32_eor:
	case OP_a32_bic:
	case OP_a32_lsl:
		if (const u32 k = okind(n.a[1]) == ::K_IMM ? (u32)imm_val(n.a[1]) : 0; n.op == OP_a32_bic && cr_bit(id, of(n.a[0]), k))
			x = loose(id, with_bit(of(n.a[0]), 3 - (u32)__builtin_ctz(k) / 8, k32(0)));
		else if (n.op == OP_a32_bic && n.ty == T_CR4)
			x = k && k < 16 && !(k & (k - 1)) ? loose(id, with_bit(of(n.a[0]), (u32)__builtin_ctz(k), k32(0))) : NOV;
		else if (n.op == OP_a32_and && k == 1 && f.n[val_id(n.a[0])].ty == T_CR4)
			x = loose(id, crbit(of(n.a[0]), 0));
		break;
	case OP_a32_orr:
		//(two fields , for crpack)
		if (const auto w = [&](u32 k) { return okind(n.a[k]) == K_VAL && f.n[val_id(n.a[k])].ty != T_CR4 && crs(of(n.a[k])); }; n.ty == T_I32 && f.aux[id] == 4 && w(0) && w(1))
		{
			x = mk(V_EXP, of(n.a[0]), of(n.a[1]), EV_TWO);
			break;
		}
		if (const u32 k = okind(n.a[1]) == ::K_IMM ? (u32)imm_val(n.a[1]) : 0; cr_bit(id, of(n.a[0]), k))
			x = loose(id, with_bit(of(n.a[0]), 3 - (u32)__builtin_ctz(k) / 8, k32(1)));
		else if (n.ty == T_CR4 && k && k < 16 && !(k & (k - 1)))
			x = loose(id, with_bit(of(n.a[0]), (u32)__builtin_ctz(k), k32(1)));
		//(.. and its so)
		if (const u32 y = of(n.a[0]), z = okind(n.a[1]) == K_VAL && f.n[val_id(n.a[1])].ty != T_CR4 ? f.aux[id] == (n.ty == T_CR4 ? 0 : 24) || (n.ty == T_CR4 && f.aux[id] == 63) : okind(n.a[1]) == ::K_IMM && (u32)imm_val(n.a[1]) == (n.ty == T_CR4 ? 1u : 1u << 24); !z)
			break;
		else if (f.aux[id] == 24 && (y == k32(1) || y == k32(0x100) || y == k32(0x10000)))
			x = with_so(y, of(n.a[1]));
		else if (V(y).op == V_CR && V(V(y).a).op == V_EXP && V(V(y).a).c >= EV_CMP && V(y).b == mk(V_K, 0))
			x = mk(V_CR, V(y).a, okind(n.a[1]) == ::K_IMM ? k32(1) : f.aux[id] == 63 ? shifted(of(n.a[1]), 63)
			                                                                         : of(n.a[1]));//(or a word's top bit)
		break;
	case OP_h_const:
		x = okind(n.a[0]) == K_POOL ? of(n.a[0]) : n.ty == T_CR4 ? cr_word(f.aux[id])
		                                                         : k32(f.aux[id]);
		break;
	case OP_h_copy:
		x = of(n.a[0]);
		break;
	case OP_h_fill: {
		const u32 p = L_F + 2 * (u32)imm_val(n.a[0]);
		x = framed(p, h);
		break;
	}
	case OP_h_spill: {
		const u32 p = L_F + 2 * (u32)imm_val(n.a[0]), y = of(n.a[1]);
		to_frame(p, y, okind(n.a[1]) == K_VAL ? f.hreg[val_id(n.a[1])][val_res(n.a[1])] : (u32)HR_NONE, id);
		return;
	}
	case OP_a32_add:
	case OP_a32_adds:
	case OP_a32_sub:
	case OP_a32_subs: {
		const bool neg = n.op == OP_a32_sub || n.op == OP_a32_subs;
		const u32 a = of(n.a[0]), b = shifted(of(n.a[1]), f.aux[id]);
		if (!b)
			break;
		x = V(b).op == V_K ? add(a, neg ? 0 - V(b).a : V(b).a) : V(b).op == V_HP ? (neg ? sub(a, b) : key(a, b))
		                                                                         : loose(id, neg ? alu(GOP_subfx, b, a) : alu(GOP_addx, a, b));
		break;
	}
	case OP_a32_hptr:
		x = mk(V_HP, of(n.a[0]));
		break;
	case OP_a32_fword:
		x = word_of(of(n.a[0]), f.aux[id] & 1 ? 8 : 9);
		break;
	case OP_a32_ffldd: {
		const u32 h = of(n.a[0]), l = of(n.a[1]);
		//(ps0 is the first word)
		x = n.ty == T_V2F32 ? two(h, l, 0) : dbl_of(h, l);
		x = x != NOV ? x : two(l, h, 0);
		break;
	}
	case OP_a32_ffcvd:
		x = f32_of(of(n.a[0]));
		break;
	//(what a psq_st stores , both halves of it)
	case OP_a32_fppkd:
		if (const u32 g = f.gidx[id]; g < f.ng && f.g[g].gop < GOP_INVALID && (desc(f.g[g].gop).flags & F_STORE))
			x = two(f32_of(of(n.a[0])), f32_of(of(n.a[1])), 0);
		break;
	//(.. , of two stores in one : each of them has a half)
	case OP_a32_fpin:
		if (const u32 g = f.gidx[id], k = f.aux[id] & 1, a = of(n.a[0]), b = of(n.a[1]); g < f.ng && f.g[g].gop < GOP_INVALID && (desc(f.g[g].gop).flags & F_STORE))
			x = two(part(k ? b : a, k), part(k ? a : b, k), 0);
		break;
	case OP_a32_fppn:
	case OP_a32_fppk: {
		const auto lane = [&](u32 k) { return okind(n.a[k]) != K_VAL ? k32(0x3F800000) : hcls_of(f, n.a[k]) == A32C_P ? part(of(n.a[k]), f.aux[id] >> (8 + k) & 1)
			                                                                                                          : of(n.a[k]); };
		if (const u32 g = f.gidx[id]; g < f.ng && f.g[g].gop < GOP_INVALID && (desc(f.g[g].gop).flags & F_STORE))
			x = two(lane(0), lane(1), 0);
		break;
	}
	//(a divide by hand)
	case OP_a32_divs:
	case OP_a32_divu:
		x = loose(id, alu(n.op == OP_a32_divs ? GOP_divwx : GOP_divwux, arg(id, 0), arg(id, 1)));
		break;
	case OP_a32_evcall:
		if (f.pool[f.aux[id]] >> 32 == OP_divsov)
			x = loose(id, big(arg(id, 0), arg(id, 1)));
		break;
	case OP_a32_ffcvs:
		x = okind(n.a[0]) == K_VAL && hcls_of(f, n.a[0]) == A32C_P ? f64_of(part(of(n.a[0]), f.aux[id] >> 8 & 1)) : f64_of(of(n.a[0]));
		//(what its insn has , where that has no other name)
		if (const u32 g = f.gidx[id], y = g >= E.sg.g0 && g < E.sg.g1 && !f.aux[id] && !E.part[id] ? E.made[2 * here(g)] : (u32)NOV; y != NOV && (V(y).op == V_G ? (desc(f.g[g].gop).flags & F_LOAD) && (desc(f.g[g].gop).mem & MF_PSQ) && V(y).a == g && V(y).c >= S_PS0 && V(y).c < S_PS1 : V(y).op == V_EXP && V(y).c == EV_PSQ) && okind(n.a[0]) == K_VAL && f.gidx[val_id(n.a[0])] == g && f.n[val_id(n.a[0])].op != OP_a32_ffcvd && (f.g[g].word >> (desc(f.g[g].gop).mem & MF_X ? 10 : 15) & 1))
			same(y, x);
		break;
	//(a field out of a word)
	case OP_a32_ubfx:
	case OP_a32_lsr: {
		const u32 y = of(n.a[0]), k = n.op == OP_a32_lsr ? okind(n.a[1]) == ::K_IMM ? 0x400 | (u32)imm_val(n.a[1]) : 0 : f.aux[id];
		if (n.ty == T_CR4 && k >> 8 == 4 && !(k & 3))
			x = V(y).op == V_K ? cr_word(V(y).a >> (k & 0xFF)) : mk(V_EXP, y, 7 - (k & 0xFF) / 4, GOP_mtcrf);
		else if (okind(n.a[0]) == K_VAL && f.n[val_id(n.a[0])].ty == T_CR4)
			x = k >> 8 == 1 || k == 0x403 ? loose(id, crbit(y, k & 0xFF)) : NOV;
		break;
	}
	//(a float's bits)
	case OP_a32_fsldq:
	case OP_a32_fsbits:
		if ((f.aux[id] & 7) < 4)
			x = okind(n.a[0]) == K_VAL && hcls_of(f, n.a[0]) == A32C_P ? part(of(n.a[0]), f.aux[id] >> 8 & 1) : of(n.a[0]);
		break;
	//(a field as the context has it)
	case OP_a32_crpack:
		if (n.ty == T_I32)
		{
			const val v = V(of(n.a[0]));
			x = v.op == V_EXP && v.c == EV_TWO ? alu(GOP_orx, nib(v.a), alu(GOP_slwx, nib(v.b), k32(4))) : (u32)NOV;
			break;
		}
		[[fallthrough]];
	case OP_a32_crunpk:
		x = of(n.a[0]);
		break;
	case OP_a32_fs1:
		if ((u8)f.aux[id] == 3)
			x = hcls_of(f, n.a[0]) == A32C_P ? part(of(n.a[0]), f.aux[id] >> 8 & 1) : of(n.a[0]);
		break;
	case OP_a32_fsrc: {
		const u32 y = of(n.a[0]), e = 2 * E.ev[id], g = f.gidx[id];
		const auto arg1 = [](u32 v) { return v != NOV && V(v).op == V_EXP && V(V(v).a).op == V_EXP ? f32_of(V(V(v).a).b) : (u32)NOV; };
		E.up[id] = false;
		if (g < f.ng && (f.g[g].gop == GOP_ps_res || f.g[g].gop == GOP_ps_rsqrte))
			if (const u32 p = arg1(E.made[e]), q = arg1(E.mcr[e + 1]); p != NOV && q != NOV && p != q)
				E.up[id] = !alike(y, p) && alike(y, q);
		break;
	}
	case OP_a32_fpstq:
		if (const u32 y = E.ev[id] == NOV ? NOV : E.made[2 * E.ev[id]]; y != NOV && V(y).op == V_PART && V(y).b == 9)
			x = y;
		break;
	//(the integer alone , the lower word of what the insn leaves)
	case OP_a32_fsci:
	case OP_a32_ffci:
		if (const u32 g = f.gidx[id], y = E.ev[id] == NOV ? NOV : E.made[2 * E.ev[id]]; y != NOV && g < f.ng && (f.g[g].gop == GOP_fctiwx || f.g[g].gop == GOP_fctiwzx))
			x = word_of(y, 9);
		break;
	case OP_a32_fclean:
		x = f32_of(asof(f.aux[id], pos_of(id)));
		break;
	case OP_h_pinwr: {
		const u32 s = slot_of(n.a[0]), y = of(n.a[1]), p = f.aux[id];
		put(p, y);
		//(the context's own word says nothing)
		if (s < S_GUEST_END && (okind(n.a[1]) != K_VAL || f.n[val_id(n.a[1])].op != OP_h_ldctx || slot_of(f.n[val_id(n.a[1])].a[0]) != s))
			stored(id, s, hr_cls(p) == A32C_S ? f64_of(y) : y);
		return;
	}
	case OP_h_ldctx: {
		const u32 s = slot_of(n.a[0]), c = hr_cls(h);
		if (s >= S_SYN0)
			x = framed(name_at(s), h);
		else if (s == S_LR && E.lr && E.cur[E.cx + s] == mk(V_IN, s))
			x = mk(V_JUNK, 0);
		else
			x = c == A32C_S ? f32_of(E.cur[E.cx + s]) : c == A32C_P ? NOV
			                                                        : E.cur[E.cx + s];
		break;
	}
	case OP_h_stctx: {
		const u32 s = slot_of(n.a[0]);
		const u32 y = of(n.a[1]), r = okind(n.a[1]) == K_VAL ? f.hreg[val_id(n.a[1])][val_res(n.a[1])] : (u32)HR_NONE;
		if (s >= S_SYN0)
		{
			to_frame(name_at(s), y, r, id);
			return;
		}
		const bool fl = r != HR_NONE && hr_cls(r) == A32C_S;
		stored(id, s, fl ? f64_of(y) : y);
		E.cur[E.cx + s] = fl ? f64_of(of(n.a[1])) : of(n.a[1]);//(it may have another name by now)
		return;
	}
	case OP_a32_ltst:
		for (u32 k = 0; k < 2; k++)
		{
			const u32 s = slot_of(n.a[0]) + 32 * k;
			const opnd q = k && n.a[2] ? n.a[2] : n.a[1];
			const u32 c = okind(q) == K_VAL ? hr_cls(f.hreg[val_id(q)][val_res(q)]) : 0u;
			const bool fl = c == A32C_S || c == A32C_P;
			E.cur[E.cx + s] = c == A32C_S ? f64_of(of(q)) : fl ? f64_of(part(of(q), k))
			                                                   : asof(s, pos_of(id) + 1);
			//(one that is for the other lane says nothing of this one)
			if (fl && (!f.aux[id] || f.aux[id] == k + 1))
				stored(id, s, E.cur[E.cx + s]);
		}
		return;
	case OP_a32_fpst:
		E.cur[E.cx + slot_of(n.a[0])] = asof(slot_of(n.a[0]), pos_of(id) + 1);
		return;
	case OP_a32_sw:
		E.cur[f.aux[id]] = mk(V_ANY, id);
		return;
	case OP_h_interp: {
		const u32 g = pos_of(id), gop = decode(f.aux[id]);
		if (gop >= GOP_INVALID)
			for (u32 s = 0; s < S_GUEST_END; s++)
				E.cur[E.cx + s] = asof(s, g + 1);
		else
			slots(ud(gop, f.aux[id]).def, false, [&](u32 s) { E.cur[E.cx + s] = asof(s, g + 1); });
		break;
	}
	case OP_a32_call:
	case OP_a32_calli: {
		const ir_eff& c = eff_of(id);
		settle();
		//(where they are what the start up code left , a call leaves them so)
		const auto sda = [&](u32 s) { return aot_cur.p && (s == 2 || s == 13) && aot_cur.p->sda_ok[s == 13] && E.cur[E.gx + s] == k32(aot_cur.p->sda[s == 13]); };
		for (u32 s = 0; s < S_GUEST_END; s++)
		{
			//(who is called puts some back)
			if (may(c, s) && !sda(s) && !(E.ps[id] && ss_has(E.pres[E.ps[id] - 1u], s)))
				E.cur[E.gx + s] = mk(V_CALL, id, s);
			if (writes(c, s))
				E.cur[E.cx + s] = E.cur[E.gx + s];
		}
		E.cur[E.gx + G_MEM] = mk(V_CALL, id, G_MEM);
		if (E.esc && (!hidden() || (c.mwr & (1u << AMC_STACK | 1u << AMC_PTR | 1u << AMC_UNK))))
			E.cur[E.gx + G_FRM] = mk(V_CALL, id, G_FRM);
		//(it may have been told where in the frame to leave something . what is saved there and the way back stay)
		for (u32 k = f.fr.nh; k < E.nw && E.esc && !(aot_cur.p && hidden()); k++)
		{
			if (!own_save(E.cur[E.gx + G_W + k]))
				E.cur[E.gx + G_W + k] = mk(V_CALL, id, G_W + k);
		}
		break;
	}
	}
	//(its C or the row itself does what the insn does to fpscr , msr , .. : no value has them)
	if (const u32 g = f.gidx[id]; g >= E.sg.g0 && g < E.sg.g1 && !is_call(n.op) && f.g[g].gop < GOP_INVALID && (o.fl & (OF_SIDE | OF_CALL | OF_SLOTW)) && !(hopi(n.op).hf & HF_MEM))
		slots(ud(f.g[g].gop, f.g[g].word).def, false, [&](u32 s) {
			if (s >= S_FPSCR && s < S_GUEST_END)
				E.cur[E.cx + s] = asof(s, g + 1);
		});
	//(by its address , while that is still there)
	const u32 ld = x == NOV && h != HR_NONE ? loaded(id, h, f.gidx[id]) : NOV;
	for (u32 b = 0; b < 2; b++)
		for (u64 m = hop_clob(*f.hd, n.op, b); m; m &= m - 1)
		{
			const u32 q = (u32)__builtin_ctzll(m);
			//(the vfp bank's units : s0-s31 , then d16-d31 by halves)
			E.cur[b ? L_S + q : q] = mk(V_ANY, id, q + 64 * b, 1);
		}
	const u32 hi = n.op == OP_a32_umull || n.op == OP_a32_smull ? alu(n.op == OP_a32_umull ? GOP_mulhwux : GOP_mulhwx, arg(id, 0), arg(id, 1)) : 0;
	if (x == NOV && h != HR_NONE && (x = whole(id)) != NOV)
		x = loose(id, x);
	if (h != HR_NONE)
		put(h, x == NOV && (x = ld) == NOV ? ahead(id, 0, h, f.gidx[id]) : x);
	if (gp && n.op < OP_a32_gpcp && h != HR_NONE)
		E.cur[E.gx + G_GP] = get(h);
	else if (n.op == OP_a32_gpdone || n.op == OP_a32_gpend)
		E.cur[E.gx + G_GP] = mk(V_ANY, id);
	for (u32 r = 1; r < o.nr; r++)
		if (f.hreg[id][r] != HR_NONE)
			put(f.hreg[id][r], r == 1 && hi ? hi : n.op == OP_a32_gpcps && (x = loaded(id, f.hreg[id][r], f.gidx[id] + gpcp_g2(f.aux[id]))) != NOV ? x
			                                                                                                                                       : ahead(id, r, f.hreg[id][r], f.gidx[id] + (n.op == OP_a32_gpcps ? gpcp_g2(f.aux[id]) : 0)));
	if (is_call(n.op))
		cvgets(i + 1, e);
}

//---- ways that meet ----
static struct
{
	avec<u32> t;//tuples , one behind the other
	const u32* g;//the guest's on each way
	struct ent
	{
		u32 at, x, gen;
	} e[4096];
	u32 gen, n;
	bool moved;//a home isn't what it was
} M;
//ways that agree in every other round only (by each other's names) : from then on it has a name of its own there . 0 : none
static u32 kept(u32 b, u32 k)
{
	for (u32 i = E.n < 40 ? 0 : E.hash[hash(V_PHI, b, k, 0) & (EV_HASH - 1)]; i; i = E.v[i].next)
		if (E.v[i].op == V_PHI && E.v[i].a == b && E.v[i].b == k && E.v[i].late)
			return i;
	return 0;
}
//what the n ways bring to one place -> a value , k : a name for it if it is a new one
static u32 meet(u32 at, u32 b, u32 k, u32 depth)
{
	const u32 n = M.n, x0 = M.t[at];
	bool eq = true, form = V(x0).op >= V_F32 && V(x0).op <= V_TWO && depth < 6, hp = V(x0).op == V_HP;
	u32 h = 0;
	for (u32 i = 0; i < n; i++)
	{
		const u32 x = M.t[at + i];
		eq &= x == x0;
		hp &= V(x).op == V_HP;
		form &= V(x).op == V(x0).op && (V(x).op == V_TWO ? V(x).c == V(x0).c : V(x).op == V_CR || V(x).b == V(x0).b);
		h = (h ^ x) * 0x9E3779B1u;
		h ^= h >> 15;
	}
	if (const u32 x = kept(b, k))
		return x;
	if (eq)
		return x0;
	if (form || hp)
	{
		const val v = V(x0);
		u32 r[2] = { 0, 0 };
		for (u32 q = 0; q < (v.op == V_CR || v.op == V_TWO ? 2u : 1u); q++)
		{
			const u32 to = M.t.n;
			for (u32 i = 0; i < n; i++)
			{
				const u32 y = q ? V(M.t[at + i]).b : V(M.t[at + i]).a;
				av_add(M.t) = y;
			}
			r[q] = meet(to, b, (k & ~0xFFu) | ((k & 0xFF) * 2 + 1 + q), depth + 1);
		}
		return v.op == V_HP ? mk(V_HP, r[0]) : v.op == V_F32       ? f32_of(r[0])
		                                       : v.op == V_F64     ? f64_of(r[0])
		                                         : v.op == V_PART  ? part(r[0], v.b)
		                                           : v.op == V_TWO ? two(r[0], r[1], v.c)
		                                                           : mk(V_CR, r[0], r[1]);
	}
	u32 at0 = h & 4095, c = 0;
	for (; c < 4096 && M.e[at0].gen == M.gen; at0 = (at0 + 1) & 4095, c++)
		if (!memcmp(&M.t[M.e[at0].at], &M.t[at], n * 4))
		{
			if (E.n >= 30 && E.n < 40)
				E.v[mk(V_PHI, b, k)].late = 1;
			return M.e[at0].x;
		}
	//(as far from one of the guest's registers on every way)
	for (u32 g = 0; g < 32 && k >> 8 < E.gx; g++)
	{
		u32 c = 0, i = 0;
		for (u32 u, w; i < n && root(M.t[at + i], &u) == root(M.g[i * G_N + g], &w) && (!i || c == u - w); i++)
			c = u - w;
		if (i == n && c)
			return add(E.cur[E.gx + g], c);
	}
	if (c < 4096)
	{
		const u32 x = mk(V_PHI, b, k);
		E.v[x].late |= E.n >= 30;
		M.e[at0] = { at, x, M.gen };
		u32 w = NOV, d;
		for (u32 j = 0; j < n; j++)
			if (const u32 y = M.t[at + j]; root(y, &d) != x && home(y) != x)
				w = w == NOV || w == home(y) ? home(y) : x;
		//(once it isn't in the place of the others that stays)
		w = w == NOV || E.v[x].alone ? x : w;
		E.v[x].alone |= w == x;
		M.moved |= E.v[x].home != w;
		E.v[x].home = w;
		return x;
	}
	bad("too many values meet");
	return x0;
}
static u32 stride()
{
	return E.dx + 2 * EV_DEFS + (u32)sizeof(segm) / 4;
}
static void save(u32* o)
{
	memcpy(o, E.cur, (E.dx + E.sg.dn) * 4);
	memcpy(o + E.dx + EV_DEFS, &DK(0), E.sg.dn * 4);
	memcpy(o + E.dx + 2 * EV_DEFS, &E.sg, sizeof(segm));
}
static const segm& seg_of(const u32* o)
{
	return *(const segm*)(o + E.dx + 2 * EV_DEFS);
}
//what is there at the head of block b
static void enter(u32 b)
{
	const nfn& f = *E.f;
	static avec<const u32*> P;
	static avec<u32> G;
	P.n = 0;
	for (u32 k = 0; k < f.b[b].npred; k++)
		if (const u32 p = f.pred[f.b[b].pred_ofs + k]; f.rpoi[p] != NIR_NOBLK && E.done[p])
			av_add(P) = E.out + p * (size_t)stride();
	memset(E.last, 0, sizeof(E.last));
	memset(E.late, 0, sizeof(E.late));
	E.nah = 0;
	if (!b)//(nobody goes back there)
		return;
	const segm s0 = seg_of(P[0]);
	bool one = E.cont[b], cp = one;
	for (u32 k = 1; k < P.n; k++)
	{
		const segm& s = seg_of(P[k]);
		one &= s.at == s0.at && s.dn == s0.dn;
		cp &= s.g0 == s0.g0 && s.g1 == s0.g1 && s.c0 == s0.c0 && s.c1 == s0.c1;
		if (s.clk != s0.clk && E.say)
			bad("b%u: %d cycles charged ahead on one way , %d on another", b, s0.clk, s.clk);
	}
	E.sg = s0;
	const u32 nd = one ? s0.dn : 0;
	if (P.n == 1)
	{
		memcpy(E.cur, P[0], (E.dx + s0.dn) * 4);
		memcpy(&DK(0), P[0] + E.dx + EV_DEFS, s0.dn * 4);
		for (u32 i = 0; i < s0.dn; i++)
			E.last[DK(i) >> 10 & 0x3FF] = i + 1;
		if (!one)
			settle();
		return;
	}
	//(the guest's at the end of each way's segment)
	G.n = 0;
	for (u32 k = 0; k < P.n; k++)
	{
		const u32 at = G.n;
		for (u32 i = 0; i < G_N; i++)
			av_add(G) = P[k][E.gx + i];
		for (u32 i = 0; i < seg_of(P[k]).dn && !one; i++)
			G[at + (P[k][E.dx + EV_DEFS + i] >> 10 & 0x3FF)] = P[k][E.dx + i];
	}
	M.gen++;
	M.t.n = 0;
	M.n = P.n;
	M.g = G.p;
	//(the guest's first : the others by them)
	for (u32 j = 0; j < E.dx + nd; j++)
	{
		const u32 i = j < G_N ? E.gx + j : j < E.dx ? j - G_N
		                                            : j;
		const bool g = i >= E.gx && i < E.dx;
		const u32 x0 = g ? G[i - E.gx] : P[0][i];
		bool eq = true;
		for (u32 k = 1; k < P.n; k++)
			eq &= (g ? G[k * G_N + i - E.gx] : P[k][i]) == x0;
		if (eq)
		{
			const u32 x = kept(b, i << 8);
			E.cur[i] = x ? x : x0;
			continue;
		}
		const u32 at = M.t.n;
		for (u32 k = 0; k < P.n; k++)
			av_add(M.t) = g ? G[k * G_N + i - E.gx] : P[k][i];
		E.cur[i] = meet(at, b, i << 8, 0);
	}
	if (one)
	{
		memcpy(&DK(0), P[0] + E.dx + EV_DEFS, nd * 4);
		for (u32 i = 0; i < nd; i++)
			E.last[DK(i) >> 10 & 0x3FF] = i + 1;
		return;
	}
	E.sg.at = NOV;
	E.sg.c0 = !cp ? 0 : s0.g0 < s0.g1 ? s0.g0
	                                  : s0.c0;
	E.sg.c1 = !cp ? 0 : s0.g0 < s0.g1 ? s0.g1
	                                  : s0.c1;
	E.sg.g0 = E.sg.g1 = E.sg.g = E.sg.dn = 0;
	E.sg.on = 1;
}

//what a block that ends w/ state w brings to place q (one : the next goes on in its segment)
static u32 brings(const u32* w, u32 q, bool one)
{
	if (q >= E.gx && q < E.dx && !one)
		for (u32 i = seg_of(w).dn; i-- > 0;)
			if ((w[E.dx + EV_DEFS + i] >> 10 & 0x3FF) == q - E.gx)
				return w[E.dx + i];
	return w[q];
}
//V_EXP v again , made of p and q
static u32 exp_of(const val& v, u32 p, u32 q)
{
	switch (v.c)
	{
	case GOP_andx:
	case GOP_orx:
	case GOP_xorx:
	case GOP_norx:
	case GOP_slwx:
	case GOP_srwx:
	case GOP_srawx:
	case GOP_addx:
	case GOP_subfx:
	case GOP_mullwx:
	case GOP_mulhwx:
	case GOP_mulhwux:
		return alu(v.c, p, q);
	case GOP_cntlzwx:
		return lead(p);
	case GOP_mtcrf:
		return V(p).op == V_K ? cr_word(V(p).a >> (28 - 4 * v.b)) : mk(V_EXP, p, q, v.c);
	}
	if (v.c >> 16 == EV_CMP >> 16)
		return v.c == EV_CMP + 4 ? cmpd_of(p, q) : cmp_of(p, q, v.c & 1);
	if (v.c >> 16 == EV_BIT >> 16)
		return with_bit(p, v.c & 3, q);
	if (v.c == EV_GET)
		return crbit(p, v.b);
	if (v.c == EV_NIB)
		return nib(p);
	if (v.c >> 16 == 1)
		return V(q).op == V_TWO ? load_of(p, 3, V(q).a, V(q).b, v.c & 0xFFFF) : load(p, q, v.c & 0xFFFF);
	if (const bool two = of_two(v.c); v.c < GOP_COUNT && V(p).op == V_K && (!two || V(q).op == V_K))
		return k32(two ? op32(v.c, V(p).a, V(q).a) : fold(v.c, v.b, V(p).a, 0));
	return mk(V_EXP, p, q, v.c);
}
//.. , what x (made of block h's φs , of none further down) is there . 0 : nothing with a name
static struct
{
	const u32* w;
	u32 h, gen;
	bool one;
} W;
static u32 comes1(u32 x)
{
	if (V(x).phi != W.h)
		return x;
	if (V(x).cg == W.gen && V(x).op != V_PHI)
		return V(x).cv;
	const val v = V(x);
	if (v.op == V_PHI)
	{
		//(a part of what is in that place : meet)
		u32 y = brings(W.w, v.b >> 8, W.one), at[8], n = 0;
		for (u32 k = v.b & 0xFF; k; k = (k - 1) / 2)
			at[n++] = (k - 1) & 1;
		while (n-- > 0)
		{
			if (V(y).op < V_HP || V(y).op > V_TWO || (at[n] && V(y).op != V_CR && V(y).op != V_TWO))
				return 0;
			y = at[n] ? V(y).b : V(y).a;
		}
		return y;
	}
	const bool two = v.op == V_CR || v.op == V_TWO || v.op == V_RAM || v.op == V_SUB || (v.op == V_EXP && (of_two(v.c) || v.c >> 16 == 1));
	const u32 p = comes1(v.a), q = p && two ? comes1(v.b) : v.b;
	u32 y = 0;
	if (p && (!two || q))
	{
		if (const u32 z = v.op == V_RAM ? comes1(v.c >> 8) : 1; v.op == V_RAM)
			y = v.c >> 8 && !z ? 0 : mk(V_RAM, p, q, (v.c & 0xFF) | (v.c >> 8 ? z : 0) << 8);
		else if (v.op == V_SUB)
			y = V(q).op == V_HP ? (v.c ? key(p, q) : sub(p, q)) : 0;
		else
			y = v.op == V_EXP ? exp_of(v, p, q) : again(v, p, q);
	}
	E.v[x].cg = W.gen;
	return E.v[x].cv = y;
}
static u32 comes(const u32* w, u32 x, u32 h, bool one)
{
	if (W.w != w || W.h != h || W.one != one)
		W = { w, h, W.gen + 1, one };
	return comes1(x);
}
//(what is asked for)
static struct
{
	u64 k[EV_PAIRS * 2];//(open , by the pair)
	u32 gen[EV_PAIRS * 2], now, n, deep, v0;
	u8 in[NIR_MAXB];//times a block's φs are taken apart at once
	u32 at[EV_PAIRS];//(where they are)
	bool no[EV_PAIRS * 2];//(they aren't : not w/ less that holds either)
	bool open[EV_PAIRS * 2];//.. it is still asked for
	u32 lv[EV_PAIRS * 2], up;//.. so many edges back , how many now
	u32 b;//they are at the end of this block , or in it
	u32 most;//.. , no more than so many
	bool more;//it didn't do w/o x & x and times_of , that take long
	bool cut;//it ran into one of the limits : w/ more room it may be another answer
	u32 cap;//pairs
} A;
#define EV_BRIEF 256//pairs for one that is asked briefly : of the ones that are shown one in two thousand takes more , of the others a third
//x is made of others by sums that are known
static bool is_sum(const val& v)
{
	return v.op == V_ADD || v.op == V_CR || (v.op == V_EXP && (v.c < GOP_COUNT || (v.c >> 16 == 2 && v.c != EV_CMP + 4) || v.c >> 16 == 3 || v.c == EV_GET || v.c == EV_NIB));
}
static bool sum_two(const val& v)
{
	return v.op == V_CR || (v.op == V_EXP && of_two(v.c));
}
//v of p and q
static u32 sum_of(const val& v, u32 p, u32 q)
{
	if (v.op != V_EXP)
		return v.op == V_ADD ? p + v.b : p | q << 24;
	const u32 k = 24 - 8 * (v.c == EV_GET ? v.b : v.c & 3);
	if (v.c >> 16 == 2)
		return p == q ? 0x10000 : (v.c & 1 ? p < q : (s32)p < (s32)q) ? 1
		                                                              : 0x100;
	if (v.c >> 16 == 3)
		return (p & ~(1u << k)) | (q & 1) << k;
	if (v.c == EV_GET)
		return p >> k & 1;
	if (v.c == EV_NIB)
		return (p & 1) << 3 | (p >> 8 & 1) << 2 | (p >> 16 & 1) << 1 | (p >> 24 & 1);
	if (v.c == GOP_mtcrf)
		return cr_of4(p >> (28 - 4 * v.b));
	return of_two(v.c) ? op32(v.c, p, q) : fold(v.c, v.b, p, 0);
}
//x where all it is made of has values of its own , the t-th time . from TRY_AT on two by two
//the others have the same , x has v the second time . the bits are all clear , all set , any (a bit that is set hides what is or'd to it)
#define TRY_AT 0x10000
//(4 .. 11 are small ones : two bits next to each other are the same in those , only the others tell them apart)
#define TRY_ALL 44
#define TRY_BITS 3
static struct
{
	u32 x, v, t;
} at_edge = { 0, 0, TRY_AT };
static u32 tried(u32 x, u32 t);
static u32 tried1(const val& v, u32 x, u32 t)
{
	const auto in = [&](u32 y) { return tried(y, t); };
	if (v.op == V_K)
		return v.a;
	if (is_sum(v))
		return sum_of(v, in(v.a), sum_two(v) ? in(v.b) : v.b);
	//(small ones too , or no two are ever the same . bits , cr fields)
	const u32 q = t < TRY_AT ? t : t | 1, h = hash(q, x, 0, 1) * 0x9E3779B1u ^ hash(q, x, 1, 2), s = slot_as(v);
	const u32 y = t < 4 || t >= 12 ? h : t & 1 ? 0 - (h & 3)
	                                           : h & 3,
	          ty = v.op == V_ROW ? E.f->n[v.a].ty : 0u;
	const u32 how = t < TRY_AT ? 2 : (t >> 1) % TRY_BITS, bits = how == 2 ? h : 0 - how;
	if (v.op == V_EXP && v.c == EV_CMP + 4)
		return 1u << 8 * (h >> 9 & 3);
	if (v.op == V_EXP && v.c >> 16 == 1 && (v.c & MF_SIZE) < 4)
		return (v.c & MF_SIZE) == 1 ? h & 0xFF : v.c & MF_SX ? (u32)(s32)(s16)h
		                                                     : h & 0xFFFF;
	return (s >= S_CA && s <= S_SO) || s == G_BIT || ty == T_I1 ? bits >> 7 & 1 : (s >= S_CR && s < S_CA) || ty == T_CR4 ? bits & 0x01010101
	                                                                              : s == S_XERBC                         ? h & 127
	                                                                                                                     : y;
}
static u32 tried(u32 x, u32 t)
{
	//(most pairs come apart the first time)
	if (!t)
	{
		if (!E.v[x].has)
		{
			const u32 y = tried1(V(x), x, 0);
			E.v[x].t0 = y;
			E.v[x].has = 1;
		}
		return V(x).t0;
	}
	if (E.v[x].tt != t)
	{
		const u32 y = t >= TRY_AT && (t & 1) && x == at_edge.x ? at_edge.v : tried1(V(x), x, t);
		E.v[x].tv = y;
		E.v[x].tt = t;
	}
	return V(x).tv;
}
static u32 agen;
//sum x is n if what it is made of has the value it gets (at_edge) , as far as it can be turned around . false : it can't have that
//(o : by the second of x's two , if it is a sum of two)
static bool edge(u32 x, u32 n, bool o = false)
{
	for (;; o = false)
	{
		const val& v = V(x);
		if (v.op == V_K)
			return false;
		if (!is_sum(v))
			break;
		const bool two = v.op == V_EXP && of_two(v.c), k = two && (o || V(v.a).op == V_K);
		const u32 z = two ? tried(k ? v.a : v.b, at_edge.t) : 0;
		x = k ? v.b : v.a;
		if (v.op == V_ADD)
			n -= v.b;
		else if (v.op != V_EXP)
			return false;
		else if (v.c == GOP_addx)
			n -= z;
		else if (v.c == GOP_subfx)//(b - a)
			n = k ? n + z : z - n;
		else if (v.c == GOP_xorx)
			n ^= z;
		else if (v.c == GOP_slwx && !k && z < 32)
			n >>= z;
		else if (v.c == GOP_srwx && !k && z < 32)
			n <<= z;
		else if (v.c == GOP_srawx && !k && z < 32)
			n <<= z;
		else if (v.c == GOP_negx)
			n = 0 - n;
		else if (v.c == GOP_rlwinmx)
			n = n >> (v.b >> 11 & 31) | n << ((32 - (v.b >> 11 & 31)) & 31);
		else if (v.c != GOP_andx && v.c != GOP_orx && v.c != GOP_extsbx && v.c != GOP_extshx)
			return false;
	}
	const val& v = V(x);
	const u32 s = slot_as(v), sz = v.op == V_EXP && v.c >> 16 == 1 ? v.c & MF_SIZE : 4;
	if ((s >= S_CR && s <= S_SO) || s == S_XERBC || s == G_BIT || (v.op == V_ROW && E.f->n[v.a].ty != T_I32) || (v.op == V_EXP && v.c == EV_CMP + 4))
		return false;
	if (sz < 4 && n != (sz == 1 ? n & 0xFF : v.c & MF_SX ? (u32)(s32)(s16)n
	                                                     : n & 0xFFFF))
		return false;
	at_edge.x = x;
	at_edge.v = n;
	return true;
}
//a and b come to the same at the edges of the compares x is made of (< 7 and < 8 are one by nearly all values) , the leading zeros too
static bool edges(u32 x, u32 a, u32 b)
{
	const val v = V(x);
	if (!is_sum(v) || v.ag == agen)
		return true;
	E.v[x].ag = agen;
	const bool cmp = v.op == V_EXP && v.c >> 16 == EV_CMP >> 16;
	//(where a sum's sign turns , and where it carries : an overflow shows nowhere else)
	static const u32 turn[] = { 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0 };
	const bool two = v.op == V_EXP && (v.c == GOP_addx || v.c == GOP_subfx);
	for (u32 k = 0; k < TRY_BITS * (two ? 8 : v.op == V_ADD || (v.op == V_EXP && v.c == GOP_negx) ? 4
	                                                                                              : 0);
	     k++)
	{
		at_edge.t += 2;
		if (edge(x, turn[k / TRY_BITS & 3], k >= 4 * TRY_BITS) && tried(a, at_edge.t + 1) != tried(b, at_edge.t + 1))
			return false;
	}
	for (u32 k = 0; k < TRY_BITS * (cmp ? 6 : v.op == V_EXP && v.c == GOP_cntlzwx ? 3
	                                                                              : 0);
	     k++)
	{
		at_edge.t += 2;
		const u32 e = k / TRY_BITS;
		if (edge(e < 3 ? v.a : v.b, (cmp ? tried(e < 3 ? v.b : v.a, at_edge.t) : 0) + e % 3 - 1) && tried(a, at_edge.t + 1) != tried(b, at_edge.t + 1))
			return false;
	}
	return edges(v.a, a, b) && (!sum_two(v) || edges(v.b, a, b));
}
//what x is made of , whatever its name : a proof's own names go again , the next one makes the same
static u64 sig_of(u32 x)
{
	const val& v = V(x);
	if (v.sig)
		return v.sig;
	u64 a = v.a, b = v.b, c = v.c;
	if ((v.op >= V_ADD && v.op <= V_TWO) || v.op == V_EXP || v.op == V_RAM || v.op == V_SUB)
	{
		a = sig_of(v.a);
		if (v.op == V_CR || v.op == V_TWO || v.op == V_RAM || v.op == V_SUB || (v.op == V_EXP && (of_two(v.c) || v.c >> 16 == 1)))
			b = sig_of(v.b);
		if (v.op == V_RAM && v.c >> 8)
			c = sig_of(v.c >> 8) + (v.c & 0xFF);
	}
	u64 h = v.op + 1;
	for (u64 k : { a, b, c })
		h = (h ^ h >> 29 ^ k) * 0xBF58476D1CE4E5B9ull + 0x9E3779B97F4A7C15ull;
	h ^= h >> 32;
	return E.v[x].sig = h ? h : 1;
}
static u32 sums_now;//(this function : another's are others)
//they come to the same whatever that is
static bool sums(u32 a, u32 b)
{
	if (!is_sum(V(a)) && !is_sum(V(b)))
		return false;
	if (tried(a, 0) != tried(b, 0))
		return false;
	//(the edges are as many as the sums in them , each goes through all of it : once for two)
	static struct
	{
		u64 a, b;
		u32 now;
		bool r;
	} was[1u << 16];
	const u64 p = sig_of(a), q = sig_of(b);
	auto& w = was[(p ^ q >> 17) & ((1u << 16) - 1)];
	if (w.a == p && w.b == q && w.now == sums_now)
		return w.r;
	bool r = true;
	for (u32 t = 1; t < TRY_ALL && r; t++)
		r = tried(a, t) == tried(b, t);
	agen++;
	r = r && edges(a, a, b) && edges(b, a, b);
	w = { p, q, sums_now, r };
	return r;
}
//what x is made of that isn't a sum , n of them (more than EV_ATOMS : too many)
#define EV_ATOMS 24//(all of the cr and xer are eighteen)
static void atoms(u32 x, u32* at, u32* n)
{
	const val& v = V(x);
	if (v.op == V_K || v.ag == agen || *n > EV_ATOMS)
		return;
	E.v[x].ag = agen;
	if (!is_sum(v))
	{
		if (*n < EV_ATOMS)
			at[*n] = x;
		++*n;
		return;
	}
	atoms(v.a, at, n);
	if (sum_two(v))
		atoms(v.b, at, n);
}
//sum x w/ to[i] in the place of at[i]
static u32 put_in(u32 x, const u32* at, const u32* to, u32 n)
{
	for (u32 i = 0; i < n; i++)
		if (at[i] == x)
			return to[i];
	if (!is_sum(V(x)))
		return x;
	if (V(x).cg == W.gen)
		return V(x).cv;
	const val v = V(x);
	const u32 p = put_in(v.a, at, to, n), q = sum_two(v) ? put_in(v.b, at, to, n) : v.b;
	E.v[x].cg = W.gen;
	return E.v[x].cv = p == v.a && q == v.b ? x : v.op == V_EXP ? exp_of(v, p, q)
	                                                            : again(v, p, q);
}
//---- once along a way ---- the way back to the entry from block b by lot , the t-th , all values there are is made of something at
//random : two that are the same come to the same . it only says what isn't worth a proof
static bool brief;//(a way in is made : who isn't shown to be the same at once isn't it)
struct once
{
	u32 x, b, i, gen;
	u64 v;
	bool two;
};
static struct
{
	once e[1u << 17];
	u32 gen, t, n, deep;
	u32 all, had[80], sig;//(one question's : the t-th way stays what it was , how many it knows . on_ways' : behind them)
	bool maybe;//(something it knows nothing of)
	bool two;//(.. it knows two things of : it is one of them . what is made of them may be told in another way : for who asks briefly it is another)
	bool hit;//(what found has is what a store left)
	//(the t-th way is the same one for all questions : what a value has on it is kept , while the names stay what they are)
	struct
	{
		once o;
		u32 t;
		bool no;
	} kept[1u << 18];
	u32 era, v0;//(.. , of names before this one : those behind it go away again)
} Y;
static u64 dbl_bits(u32 x)
{
	if ((x >> 23 & 255) == 255)
		return (u64)(x >> 31) << 63 | 0x7FFull << 52 | (u64)(x & 0x7FFFFF) << 29;
	f32 y;
	memcpy(&y, &x, 4);
	const f64 d = y;
	u64 r;
	memcpy(&r, &d, 8);
	return r;
}
static u32 flt_bits(u64 x)
{
	if ((x >> 52 & 0x7FF) == 0x7FF)
		return (u32)(x >> 63) << 31 | 0x7F800000 | (u32)(x >> 29 & 0x7FFFFF);
	f64 d;
	memcpy(&d, &x, 8);
	const f32 y = (f32)d;
	u32 r;
	memcpy(&r, &y, 4);
	return r;
}
static bool one_at(u32 h)
{
	const nfn& f = *E.f;
	const segm* o = 0;
	bool one = E.cont[h];
	for (u32 i = 0; i < f.b[h].npred && one; i++)
		if (const u32 p = f.pred[f.b[h].pred_ofs + i]; f.rpoi[p] != NIR_NOBLK && E.done[p])
		{
			const segm* const s = &seg_of(E.out + p * (size_t)stride());
			o = o ? o : s;
			one &= s->at == o->at && s->dn == o->dn;
		}
	return one;
}
//the block before b , the way's i-th
static u32 back_of(u32 b, u32 i)
{
	const nfn& f = *E.f;
	static const u8 far[] = { 0, 2, 5, 12, 30, 1, 60, 8 };
	//(all that comes by on this way asks for it)
	static struct
	{
		u32 b, i, t, era, r;
	} was[1u << 14];
	auto& w = was[hash(b, i, Y.t, 5) & ((1u << 14) - 1)];
	if (w.era == Y.era && w.t == Y.t && w.b == b && w.i == i)
		return w.r;
	u32 r = NOV, n = 0;
	for (u32 k = 0; k < f.b[b].npred; k++)
		if (const u32 p = f.pred[f.b[b].pred_ofs + k]; f.rpoi[p] != NIR_NOBLK && E.done[p])
		{
			n++;
			if (r == NOV || (i < far[Y.t & 7] ? hash(Y.t, b, i, k) % n == 0 : f.rpoi[p] < f.rpoi[r]))
				r = p;
		}
	w = { b, i, Y.t, Y.era, r };
	return r;
}
static u64 along(u32 x, u32 b, u32 i);
//what φ v has there , its block and place on the way . 0 : unknown
static u32 brought(const val& v, u32* b, u32* i)
{
	//(the last time round before this . from one place to one block it is as far for whoever asks)
	static struct
	{
		u32 b, i, t, era, to, at, n;
	} far[1u << 16];
	if (*b != v.a && *b)
	{
		auto& w = far[hash(*b, *i, Y.t, v.a) & ((1u << 16) - 1)];
		if (w.era != Y.era || w.b != *b || w.i != *i || w.t != Y.t || w.to != v.a)
		{
			w = { *b, *i, Y.t, Y.era, v.a, *b, *i };
			while (w.at != v.a && w.at)
				w.at = back_of(w.at, w.n++);
		}
		*b = w.at;
		*i = w.n;
	}
	const u32 p = *b == v.a ? back_of(*b, *i) : NOV;
	u32 y = p == NOV ? 0 : brings(E.out + p * (size_t)stride(), v.b >> 8, one_at(*b)), at[8], n = 0;
	for (u32 k = v.b & 0xFF; k; k = (k - 1) / 2)
		at[n++] = (k - 1) & 1;
	for (; n-- > 0 && y; y = at[n] ? V(y).b : V(y).a)
		if (V(y).op < V_HP || V(y).op > V_TWO || (at[n] && V(y).op != V_CR && V(y).op != V_TWO))
			return 0;
	*b = p;
	++*i;
	return y;
}
//a load at ea from memory m , there
static u64 found(u32 m, u32 ea, u32 kind, u32 b, u32 i)
{
	const u32 n = kind & MF_SIZE;
	bool hit = false;
	while (m && ++Y.n < 12000 && !Y.maybe)
	{
		const val v = V(m >> 31 ? 0 : m);
		const u32 op = m >> 31 ? (u32)V_ANY : v.op;
		if (op == V_PHI)
			m = brought(v, &b, &i);
		else if (op == V_RAM)
		{
			const u32 at = (u32)along(v.b, b, i), s = v.c & 0xFF;
			if (at - ea >= n && ea - at >= s)
				m = v.a;
			else if ((ea == at || (ea == at + 4 && s == 8 && n == 4)) && (s == n || (s == 8 && n == 4)) && v.c >> 8 && !(kind & (MF_SX | MF_BR)))
			{
				const u64 x = along(v.c >> 8, b, i);
				Y.hit = true;
				return s == n ? x : (u32)(x >> (at == ea ? 32 : 0));
			}
			else if (n == 8 && s == 4 && (at == ea || at == ea + 4))
			{
				const u64 x = found(m, ea, 4, b, i) << 32, y = (u32)found(m, ea + 4, 4, b, i);
				Y.hit = true;
				return x | y;
			}
			//(whatever that left there : of what was stored)
			else if (v.c >> 8)
			{
				const u64 x = along(v.c >> 8, b, i);
				m = hash((u32)x, (u32)(x >> 32), at, s) | 1u << 31;
				hit = true;
			}
			else
				break;
		}
		else
		{
			//(at the entry , behind a call , the own frame is memory like any other : one word is there , whoever loads it)
			m = op == V_IN && v.a == G_FRM ? mk(V_IN, G_MEM) : op == V_CALL && v.b == G_FRM ? mk(V_CALL, v.a, G_MEM)
			                                                   : op == V_G && v.c == G_FRM  ? mk(V_G, v.a, v.b, G_MEM)
			                                                                                : m;
			Y.hit = hit;
			const u64 x = hash(m, ea, Y.t, 5), y = n == 8 ? (x & 0xBFFFFFFF) << 32 | hash(m, ea, Y.t, 6) : n == 4 ? (u32)x
			                                                                                                      : (u32)x & ((1u << 8 * n) - 1);
			const u32 w = !(kind & MF_BR) ? (u32)y : n == 2 ? __builtin_bswap16((u16)y)
			                                                : __builtin_bswap32((u32)y);
			return n == 8 ? y : !(kind & MF_SX) ? w
			                    : n == 2        ? (u32)(s32)(s16)w
			                                    : (u32)(s32)(s8)w;
		}
	}
	Y.maybe = true;
	return 0;
}
//what the insn row id is there for has , if that is one word . 0 : unknown
static u32 named(u32 id)
{
	const nfn& f = *E.f;
	const u32 g = f.gidx[id];
	if (g < f.ng && answers(id) && !(f.n[id].fl & NF_RA))
		return E.mcr[2 * E.ev[id] + 1] == NOV ? 0 : E.mcr[2 * E.ev[id] + 1];
	if (g >= f.ng || E.part[id] || (f.n[id].fl & NF_RA) || f.n[id].ty != T_I32)
		return 0;
	//(a word on the way to a double isn't what the insn has)
	if (f.g[g].gop < GOP_INVALID && (desc(f.g[g].gop).flags & F_FPU))
		return 0;
	const u32 p = E.made[2 * E.ev[id]], q = E.made[2 * E.ev[id] + 1];
	return p == NOV || (q && q != NOV && q != p) ? 0 : E.made0[2 * E.ev[id]] ? E.made0[2 * E.ev[id]]
	                                                                         : p;
}
//a float for ps1 , from the upper half of a pair
static bool upper(u32 id)
{
	return E.f->n[id].op == OP_a32_fsrc && ((E.f->aux[id] >> 8 & 1) || E.up[id]);
}
//id is what a single insn makes before it is rounded
static bool wider(u32 id)
{
	const nfn& f = *E.f;
	const u32 g = f.gidx[id];
	return (((f.n[id].op == OP_a32_ff2 || f.n[id].op == OP_a32_ff3) && (f.aux[id] & 4)) || f.n[id].op == OP_a32_fd3) && g < f.ng && f.g[g].word >> 26 == 59;
}
//.. : the same of the double insn
static u32 wide_of(u32 x)
{
	return like_fp(x, 0);
}
//.. ps0 , ps1 of it
static u32 half(u32 id, u32 k)
{
	const nfn& f = *E.f;
	const u32 g = f.gidx[id];
	if (g >= f.ng || E.part[id] || (f.n[id].fl & NF_RA))
		return 0;
	//(ps_sum1's sum , ps1 , is the lower half of what adds a pair up , or two)
	if (f.g[g].gop == GOP_ps_sum1)
	{
		const u32 x = E.mcr[2 * E.ev[id] + 1], y = E.mcr0[2 * E.ev[id] + 1];
		return f.n[id].op != OP_a32_fp2 || k || x == NOV ? 0 : y ? y
		                                                         : x;
	}
	//(the root we do at a call : that one's f1.0 . w/o a name it would take the one of f1.1 , it is stored there too)
	if ((f.n[id].op == OP_a32_fsqrt || (f.n[id].op == OP_a32_fsrc && (u8)f.aux[id] == 5)) && !(desc(f.g[g].gop).flags & F_FPU))
	{
		const aot_sum* m;
		const u32 x = E.made[2 * E.ev[id]], y = E.made0[2 * E.ev[id]];
		return k || x == NOV || !hle_at(g, &m) ? 0 : y ? y
		                                               : x;
	}
	if (f.g[g].gop >= GOP_INVALID || !(desc(f.g[g].gop).flags & F_FPU) || (desc(f.g[g].gop).flags & F_STORE) || f.n[id].op == OP_a32_ffcvd || f.n[id].op == OP_a32_ffcvs)
		return 0;
	const bool up = k || upper(id);
	const u32 x = up ? E.mcr[2 * E.ev[id] + 1] : E.made[2 * E.ev[id]], y = up ? E.mcr0[2 * E.ev[id] + 1] : E.made0[2 * E.ev[id]];
	//(by the row's own name it says nothing)
	return x == NOV ? 0 : y ? y
	                        : x;
}
//a row , as its insn's . 0 : it isn't one , or unknown
static u32 said(u32 x)
{
	const nfn& f = *E.f;
	const bool dbl = V(x).op == V_F64;
	//(rounded once it was made)
	if (const u32 y = dbl ? V(x).a : x; V(y).op == V_F32 && V(V(y).a).op == V_ROW && !V(V(y).a).b && f.n[V(V(y).a).a].ty == T_F64)
	{
		const u32 v = half(V(V(y).a).a, 0);
		return !v ? 0 : dbl ? f64_of(f32_of(v))
		                    : f32_of(v);
	}
	const u32 y = dbl ? V(x).a : x, k = V(y).op == V_PART ? V(y).b : 0, r = V(y).op == V_PART ? V(y).a : y;
	if (V(r).op == V_ROW && !V(r).b && k >= 8 && !dbl)
	{
		const u32 v = wider(V(r).a) ? wide_of(half(V(r).a, 0)) : f.n[V(r).a].ty == T_F64 ? half(V(r).a, 0)
		                                                                                 : 0;
		return v ? word_of(v, k) : 0;
	}
	if (V(r).op != V_ROW || V(r).b || k > 1)
		return 0;
	const u32 id = V(r).a, ty = f.n[id].ty;
	const bool pair = ty == T_V2F32;
	if (pair != (V(y).op == V_PART))
		return 0;
	if (ty == T_I32 && !dbl)
		return named(id);
	const u32 v = wider(id) ? wide_of(half(id, 0)) : pair || ty == T_F64 || ty == T_F32 ? half(id, k)
	                                                                                    : 0;
	//(a double's insn done to f32s : its value rounded)
	if (const u32 q = v && dbl && ty != T_F64 && jit_fp_fast ? like_fp(v, 1) : 0)
		return q;
	return !v || (ty == T_F64 && dbl) ? 0 : dbl || ty == T_F64 ? v
	                                                           : f32_of(v);
}
static u64 along1(const val& v, u32 x, u32 b, u32 i)
{
	const auto in = [&](u32 y) { return along(y, b, i); };
	const auto lot = [&](u32 p, u32 q, u32 r, bool dbl, u32 s) {
		const u32 h = hash(p, q, r, Y.t) * 0x9E3779B1u ^ hash(q, p, Y.t, r), y = Y.t < 5 ? h : Y.t & 1 ? 0 - (h & 3)
		                                                                                               : h & 3;
		return dbl ? dbl_bits(h & 0xBFFFFFFF) : (s >= S_CA && s <= S_SO) || s == G_BIT ? h >> 7 & 1
		                                        : (s >= S_CR && s < S_CA)              ? (u64)(h & 0x01010101)
		                                                                               : (u64)(s == S_XERBC ? h & 0x7F : y);
	};
	const auto name = [&](u32 s) { return lot(x, 1, 2, s >= S_PS0 && s < S_CR, s); };
	switch (v.op)
	{
	case V_K:
		return v.a | (u64)v.b << 32;
	case V_IN:
		return name(v.a);
	case V_CALL:
		return name(v.b);
	case V_G:
		return name(v.c);
	case V_ROW:
		if (const u32 p = v.b ? 0 : named(v.a))
			return in(p);
		if (const u32 p = E.f->n[v.a].ty == T_F64 ? half(v.a, v.b) : 0)
			return in(p);
		break;
	case V_F32:
		return flt_bits(in(v.a));
	case V_F64:
		return dbl_bits((u32)in(v.a));
	case V_PART:
		if (const u32 p = v.b < 2 && V(v.a).op == V_ROW && !V(v.a).b && E.f->n[V(v.a).a].ty == T_V2F32 ? half(V(v.a).a, v.b) : 0)
			return flt_bits(in(p));
		if (v.b == 2 || v.b == 3)
			break;
		return (u32)(in(v.a) >> (v.b == 1 || v.b == 8 ? 32 : 0));
	case V_TWO:
		if (v.c)
			break;
		return (u32)in(v.a) | in(v.b) << 32;
	case V_PHI: {
		if (const u32 y = brought(v, &b, &i))
			return along(y, b, i);
		break;
	}
	case V_EXP:
		if (const u32 p = v.row ? named(v.row) : 0; p && V(p).op == V_G)
			return in(p);
		if (v.c >> 16 == 1)
		{
			if (V(v.b).op != V_TWO)
				return found(v.b, (u32)in(v.a), v.c & 0xFFFF, b, i);
			//(the one it is in nobody knows , but where somebody has stored right there in one of them only : that is it)
			const u32 ea = (u32)in(v.a), k = v.c & 0xFFFF;
			const u64 p = found(V(v.b).a, ea, k, b, i);
			const bool hp = Y.hit;
			const u64 q = found(V(v.b).b, ea, k, b, i);
			if (p == q || hp != Y.hit)
				return hp ? p : q;
			Y.two = true;
			return hash((u32)p, (u32)(p >> 32), (u32)q, 11) | (u64)hash((u32)q, (u32)(q >> 32), (u32)p, 12) << 32;
		}
		//(as f32_of has it)
		if (const u32 y = jit_fp_fast ? like_fp(x, 0) : 0)
			return dbl_bits(flt_bits(in(y)));
		//(what they come to is as good as any)
		if (v.c >> 16 == EV_LIST >> 16 || v.c >> 16 == EV_FP >> 16)
		{
			const u64 p = in(v.a), q = in(v.b);
			const u32 h = hash((u32)p ^ (u32)(q >> 32) * 5, (u32)(p >> 32) + (u32)q * 3, v.c, 8);
			return v.c < EV_LIST ? dbl_bits((h * 0x9E3779B1u) & 0xBFFFFFFF) : h | (u64)hash(h, (u32)q, (u32)p, 9) << 32;
		}
		if (v.c == EV_CMP + 4)
			return 1u << 8 * (hash(1, (u32)in(v.a), (u32)(in(v.a) >> 32), (u32)in(v.b) ^ (u32)(in(v.b) >> 32) * 7) >> 9 & 3);
		//fallthrough
	case V_ADD:
	case V_CR:
		if (!is_sum(v))
			break;
		return sum_of(v, (u32)in(v.a), sum_two(v) ? (u32)in(v.b) : v.b);
	}
	Y.maybe = true;
	return 0;
}
static u64 along(u32 x, u32 b, u32 i)
{
	if (Y.maybe)
		return 0;
	if (V(x).phi == NOV)
		b = i = 0;
	const u32 h = hash(x, b, i, 3 + 16 * Y.t);
	auto& k = Y.kept[h & ((1u << 18) - 1)];
	if (k.o.gen == Y.era && k.o.x == x && k.o.b == b && k.o.i == i && k.t == Y.t && x < Y.v0)
	{
		Y.maybe |= k.no;
		Y.two |= k.o.two;
		return k.o.v;
	}
	u32 at = h & ((1u << 17) - 1);
	for (; Y.e[at].gen == Y.gen; at = (at + 1) & ((1u << 17) - 1))
		if (Y.e[at].x == x && Y.e[at].b == b && Y.e[at].i == i)
		{
			Y.two |= Y.e[at].two;
			return Y.e[at].v;
		}
	//(one that is made of itself , by way of what a row is there for)
	Y.maybe |= Y.deep > 3000;
	Y.deep++;
	const bool was = Y.two;
	Y.two = false;
	const u64 v = along1(V(x), x, b, i);
	const bool two = Y.two;
	Y.two |= was;
	Y.deep--;
	//(who was made in between may sit there by now)
	while (Y.e[at].gen == Y.gen)
		at = (at + 1) & ((1u << 17) - 1);
	Y.maybe |= ++Y.n > 12000;
	//(who has run out may know it another time)
	if (x < Y.v0 && Y.n <= 12000 && Y.deep <= 3000)
	{
		k = { { x, b, i, Y.era, v, two }, Y.t, Y.maybe };
		return v;
	}
	if (u32& had = Y.had[Y.t + Y.sig]; !Y.maybe && had < 12000)
	{
		had++;
		Y.e[at] = { x, b, i, Y.gen, v, two };
	}
	return v;
}
//x and y , at the end of block b , aren't the same on every way
static void ways()
{
	Y.all += 64;
	memset(Y.had, 0, 64 * sizeof(u32));
}
static bool differ(u32 x, u32 y, u32 b, u32 n)
{
	u32 lost = 0;
	Y.deep = 0;
	for (Y.t = 0; Y.t < n && lost < 20000; lost += Y.maybe ? Y.n : 0, Y.t++)
	{
		Y.gen = Y.all + Y.t;
		Y.n = 0;
		Y.maybe = Y.two = false;
		const u64 p = along(x, b, 0);
		const bool two = Y.two;
		Y.two = false;
		if (const u64 q = along(y, b, 0); p != q && !Y.maybe && (brief || !(two || Y.two)))
			return true;
	}
	return false;
}
//what x is on the first ways to the end of this block . the same x is asked for many times , and what it is made of by others
#define EV_WAYS 16
struct wsig
{
	u32 x, b, gen;
	u16 n, no, two;//(so many are known , ways nobody knows it on)
	u64 v[EV_WAYS];
};
static const wsig& on_ways(u32 x, u32 n)
{
	static wsig w[1u << 13];
	static u32 at, gen, all;
	wsig& e = w[hash(x, E.b, 0, 7) & ((1u << 13) - 1)];
	if (e.x != x || e.b != E.b || e.gen != E.gen)
		e = { x, E.b, E.gen, 0, 0, 0, {} };
	if (e.n >= n)
		return e;
	//(no value there goes away again : they stay for the block)
	if (at != E.b || gen != E.gen || !all)
	{
		at = E.b;
		gen = E.gen;
		all = Y.all += 64;
		memset(Y.had + 64, 0, sizeof(Y.had) - 64 * sizeof(u32));
	}
	Y.sig = 64;
	Y.deep = 0;
	for (Y.t = e.n; Y.t < n; Y.t++)
	{
		Y.gen = all + Y.t;
		Y.n = 0;
		Y.maybe = Y.two = false;
		e.v[Y.t] = along(x, E.b, 0);
		e.no |= Y.maybe << Y.t;
		e.two |= Y.two << Y.t;
	}
	e.n = (u16)n;
	Y.sig = 0;
	return e;
}
//.. x and y aren't the same on every one of the first n
static bool apart(u32 x, u32 y, u32 n)
{
	const wsig a = on_ways(x, n), b = on_ways(y, n);
	bool r = false;
	for (u32 t = 0; t < n; t++)
		r |= !((a.no | b.no | (brief ? 0 : a.two | b.two)) >> t & 1) && a.v[t] != b.v[t];
	return r;
}
static bool pairs(u32 a, u32 b);
//x as the sum of n places times numbers + k (n 9 : too many)
static struct
{
	u32 x[8], m[8], n, k, c;
} L;
static void line(u32 x, u32 m)
{
	const val v = V(x);
	if (++L.c > 64)
		L.n = 9;
	if (L.n > 8)
		return;
	if (v.op == V_K)
		L.k += v.a * m;
	else if (v.op == V_ADD)
		L.k += v.b * m, line(v.a, m);
	else if (v.op == V_EXP && (v.c == GOP_addx || v.c == GOP_subfx))
		line(v.a, v.c == GOP_addx ? m : 0 - m), line(v.b, m);
	else if (v.op == V_SUB)
		line(v.a, m), line(v.b, v.c ? m : 0 - m);
	else if (v.op == V_HP)//(the memory lies backwards)
		line(v.a, 0 - m), line(mk(V_KEY, home(v.a), 0), m);
	else if (v.op == V_KEY && v.b)
		L.k -= v.b * m, line(mk(V_KEY, v.a, 0), m);
	else if (v.op == V_EXP && v.c == GOP_mullwx && V(v.b).op == V_K)
		line(v.a, m * V(v.b).a);
	else if (v.op == V_EXP && v.c == GOP_slwx && V(v.b).op == V_K && V(v.b).a < 32)
		line(v.a, m << V(v.b).a);
	else
	{
		u32 i = 0;
		while (i < L.n && L.x[i] != x)
			i++;
		if (i == 8)
			L.n = 9;
		if (L.n > 8)
			return;
		L.x[i] = x;
		L.m[i] = (i == L.n ? 0 : L.m[i]) + m;
		L.n = std::max(L.n, i + 1);
	}
}
//a = b as the first of its places = the others : a loop that counts one of them up by what it does to the other comes back to the
//same two names . false : it is that already . two : two that go away are one by two names , only then
static bool lined(u32* a, u32* b, bool two)
{
	L.n = L.k = L.c = 0;
	line(*a, 1);
	line(*b, ~0u);
	if (L.n > 8)
		return false;
	u32 n = 0;
	for (u32 i = 0; i < L.n; i++)
		if (L.m[i])
		{
			L.x[n] = L.x[i];
			L.m[n++] = L.m[i];
		}
	const u32 all = n;
	for (u32 i = 0; i < n && n > 2 && two; i++)
		for (u32 j = i + 1; j < n; j++)
			if (V(L.x[i]).op == V(L.x[j]).op && (V(L.x[i]).op == V_PHI ? V(L.x[i]).a == V(L.x[j]).a : V(L.x[i]).op == V_EXP && V(L.x[i]).c == V(L.x[j]).c) && L.m[i] == 0 - L.m[j])
			{
				const auto l = L;
				const bool r = pairs(l.x[i], l.x[j]);
				L = l;
				if (!r)
					continue;
				for (u32 q : { j, i })
				{
					n--;
					L.x[q] = L.x[n];
					L.m[q] = L.m[n];
				}
				i--;
				break;
			}
	if (two && n == all)
		return false;
	if (!n && !L.k)
	{
		*b = *a;
		return true;
	}
	if (n < 2)
		return false;
	u32 i = 0;
	for (u32 q = 1; q < n; q++)
		i = L.x[q] < L.x[i] ? q : i;
	const u32 s = L.m[i] >> 31 ? 0u - 1 : 1u, x = alu(GOP_mullwx, L.x[i], k32(L.m[i] * s));
	u32 y = k32(0);
	for (u32 u = 0, q; u + 1 < n; u++)
	{
		//(in one order)
		L.m[i] = 0;
		for (i = 0, q = 0; q < n; q++)
			i = L.m[q] && (!L.m[i] || L.x[q] < L.x[i]) ? q : i;
		y = alu(GOP_addx, y, alu(GOP_mullwx, L.x[i], k32(0 - L.m[i] * s)));
	}
	y = add(y, 0 - L.k * s);
	const bool same = (x == *a && y == *b) || (x == *b && y == *a);
	*a = x;
	*b = y;
	return !same;
}
//φ x as φ y (the same block's) times a number + another : a loop that counts both up , and one goes up by so much for each of the
//other . two ways say which numbers , pairs if it is so on all . 0 : no such
static u32 times_of(u32 x, u32 y)
{
	if (V(x).op != V_PHI || V(y).op != V_PHI || V(x).a != V(y).a)
		return 0;
	u32 p[2], q[2], n = 0;
	Y.deep = 0;
	for (Y.t = 0; Y.t < 8 && n < 2; Y.t++)
	{
		Y.gen = Y.all + Y.t;
		Y.n = 0;
		Y.maybe = Y.two = false;
		p[n] = (u32)along(x, A.b, 0);
		q[n] = (u32)along(y, A.b, 0);
		n += !Y.maybe && !Y.two && (!n || q[n] != q[0]);
	}
	if (n < 2 || (s32)(p[1] - p[0]) % (s64)(s32)(q[1] - q[0]))
		return 0;
	const u32 m = (u32)((s32)(p[1] - p[0]) / (s64)(s32)(q[1] - q[0])), z = add(alu(GOP_mullwx, y, k32(m)), p[0] - m * q[0]);
	return m && pairs(x, z) ? z : 0;
}
//the sums sum x is made of , it too (n over the end : too many)
#define EV_PARTS 96
static void parts_of(u32 x, u32* at, u32* n)
{
	const val& v = V(x);
	if (!is_sum(v) || v.ag == agen || *n == EV_PARTS)
		return;
	E.v[x].ag = agen;
	//(words only)
	if (v.op == V_ADD || (v.op == V_EXP && v.c < GOP_COUNT))
		at[(*n)++] = x;
	parts_of(v.a, at, n);
	if (sum_two(v))
		parts_of(v.b, at, n);
}
//φ x is one of the sums sum y is made of , which . 0 : none
static u32 part_as(u32 x, u32 y)
{
	u32 at[EV_PARTS], n = 0;
	if (V(x).op != V_PHI)
		return 0;
	agen++;
	parts_of(y, at, &n);
	for (u32 i = 0; i < n; i++)
		if (!differ(x, at[i], A.b, 8) && pairs(x, at[i]))
			return at[i];
	return 0;
}
//two sums : what they are made of is the same , by other names
static bool sums_by(u32 a, u32 b)
{
	u32 p[EV_ATOMS], q[EV_ATOMS], to[EV_ATOMS], qo[EV_ATOMS], np = 0, nq = 0, n = 0;
	agen++;
	atoms(a, p, &np);
	agen++;
	atoms(b, q, &nq);
	if (np > EV_ATOMS || nq > EV_ATOMS)
		return false;
	//(a row is what its insn has)
	const auto as = [](u32 x) {
		const u32 y = said(x);
		return y ? y : x;
	};
	for (u32 i = 0; i < np; i++)
		n += (to[i] = as(p[i])) != p[i];
	for (u32 i = 0; i < nq; i++)
		n += (qo[i] = as(q[i])) != q[i];
	if (n)
	{
		W.w = 0;
		W.gen++;
		const u32 x = put_in(a, p, to, np);
		W.gen++;
		return pairs(x, put_in(b, q, qo, nq));
	}
	for (u32 i = 0; i < np; i++)
	{
		if (std::find(q, q + nq, p[i]) != q + nq)
			continue;
		u32 j = 0;
		while (j < nq && !(std::find(p, p + np, q[j]) == p + np && pairs(p[i], q[j])))
			j++;
		for (u32 k = 0; k < nq && j == nq && to[i] == p[i] && A.more; k++)
			if (const u32 z = std::find(p, p + np, q[k]) == p + np ? times_of(p[i], q[k]) : 0)
				to[i] = z, n++;
			else if (const u32 z = times_of(q[k], p[i]))
				qo[k] = z, n++, k = nq;
		if (j == nq && to[i] == p[i] && A.more)
			if (const u32 z = part_as(p[i], b))
				to[i] = z, n++;
		if (j == nq)
			continue;
		//(the one that says more : a bit , a field)
		const bool k = slot_as(V(q[j])) != S_GUEST_END;
		to[i] = k ? q[j] : p[i];
		qo[j] = k ? q[j] : p[i];
		n++;
	}
	for (u32 k = 0; k < nq && A.more; k++)
		if (qo[k] == q[k] && std::find(p, p + np, q[k]) == p + np)
			if (const u32 z = part_as(q[k], a))
				qo[k] = z, n++;
	//(by two names in the same one : what the other has of it went away , lined . none of the other's : each look costs)
	const auto twice = [&](const u32* x, u32* z, u32 nx, const u32* o, u32 no) {
		const auto alone = [&](u32 i) { return z[i] == x[i] && V(x[i]).op == V_PHI && std::find(o, o + no, x[i]) == o + no; };
		for (u32 i = 0; i < nx; i++)
			for (u32 j = i + 1; j < nx && alone(i); j++)
				if (V(x[i]).a == V(x[j]).a && alone(j) && pairs(x[i], x[j]))
					z[i] = x[j], n++;
	};
	const auto now = [&]() {
		W.w = 0;
		W.gen++;
		const u32 x = put_in(a, p, to, np);
		W.gen++;
		return sums(x, put_in(b, q, qo, nq));
	};
	if (n && now())
		return true;
	n = 0;
	twice(p, to, np, q, nq);
	twice(q, qo, nq, p, np);
	return n && now();
}
static u32 slot_at(u64 k)
{
	u32 at = hash(0, (u32)(k >> 32), (u32)k, 0) & (EV_PAIRS * 2 - 1);
	while (A.gen[at] == A.now && A.k[at] != k)
		at = (at + 1) & (EV_PAIRS * 2 - 1);
	return at;
}
static bool put_at(u32 at, u64 k)
{
	if (A.n == A.cap)
	{
		A.cut = true;
		return false;
	}
	A.at[A.n++] = at;
	A.k[at] = k;
	A.no[at] = false;
	A.open[at] = true;
	A.lv[at] = A.up;
	A.gen[at] = A.now;
	return true;
}
//what the tests in front of block b's end say of the names in a and b (to : the way taken from there) , into both
static bool told(u32 b, u32 to, u32* x, u32* y)
{
	const nfn& f = *E.f;
	u32 at[64], as[64], n = 0;
	for (u32 k = 0; k < 32 && n < 32; k++)
	{
		if (to != NOV && eqs[b].x && eqs[b].to == to)
		{
			at[n] = eqs[b].x;
			as[n++] = eqs[b].k;
		}
		//(all that is passed on every way to there . in a loop : this time around)
		for (;; b = f.idom[b])
		{
			u32 v;
			for (u32 m = eqs[b].kr; m && n < 32; m &= m - 1)
				if (const u32 r = (u32)__builtin_ctz(m); aot_head_at(0, eqs[b].at, r, &v))
				{
					at[n] = eqs[b].r[r];
					as[n++] = k32(v);
				}
			if (!b || f.b[b].npred == 1)
				break;
		}
		if (!b)
			break;
		to = b;
		b = f.pred[f.b[b].pred_ofs];
	}
	if (!n)
		return false;
	W.w = 0;
	W.gen++;
	const u32 p = put_in(*x, at, as, n);
	W.gen++;
	const u32 q = put_in(*y, at, as, n);
	W.gen++;
	if (p == *x && q == *y)
		return false;
	*x = p;
	*y = q;
	return true;
}
static bool pairs1(u32 a, u32 b);
static bool pairs(u32 a, u32 b)
{
	if (!a || !b)
		return false;
	if (a == b)
		return true;
	if (A.deep > 1000 || E.nv - A.v0 > EV_PROOF)
	{
		A.cut = true;
		return false;
	}
	const u32 n = A.n;
	A.deep++;
	const bool r = pairs1(a, b);
	A.deep--;
	//(what holds if this does)
	for (u32 i = n; i < A.n; i++)
	{
		A.k[A.at[i]] = r || A.no[A.at[i]] ? A.k[A.at[i]] : 0;
		A.open[A.at[i]] = false;
	}
	return r;
}
//a and b have two names but are the same on every way (the ways once around too : what is asked for already holds) . a row made
//for an insn is what that insn has
static bool pairs1(u32 a, u32 b)
{
	if (V(a).op == V_FREE || V(b).op == V_FREE || (spare && (spared(a) || spared(b))))
		return true;
	const nfn& f = *E.f;
	const auto meets = [](u32 x) { return V(x).phi; };
	//(a float's row : what it made rounded , or the double of it)
	const auto by = [](u32 r, u32 g) {
		if (V(r).op == V_ROW && !V(r).b && wider(V(r).a))
			return false;
		r = V(r).op == V_F64 ? V(r).a : r;
		r = V(r).op == V_F32 ? V(r).a : r;
		//(a pair , both halves at once)
		const u32 k = V(r).op == V_PART ? V(r).b : 2;
		r = k < 2 ? V(r).a : r;
		const u32 id = V(r).op == V_ROW ? V(r).a : V(r).op == V_EXP ? V(r).row
		                                                            : 0;
		//(two singles at once are no double)
		if (!id || (k == 2 && E.f->n[id].ty == T_V2F32))
			return false;
		//(a row w/ two results : both halves)
		if (V(r).op == V_ROW && V(r).b)
			return V(r).b == 1 && hr_cls(E.f->hreg[id][1]) == A32C_D && E.f->gidx[id] < E.f->ng && !E.part[id] && E.mcr[2 * E.ev[id] + 1] == g;
		const val& v = V(g);
		//(what a compare in its insn looks at is no compare)
		if (const val& c = V(v.op == V_CR ? v.a : g); c.op == V_EXP && c.c >= EV_CMP && c.c < EV_GET && E.ev[id] != NOV && (r == E.made[2 * E.ev[id]] || r == E.made[2 * E.ev[id] + 1]))
			return false;
		if (v.op == V_G && v.c >= S_PS1 && v.c < S_CR && k < 2)
			return k == 1 && E.f->gidx[id] == v.a && !E.part[id];
		//(ps_sum1's is in the other half)
		if (upper(id) && !E.part[id])
			return E.mcr[2 * E.ev[id] + 1] == g || E.mcr[2 * E.ev[id] + 1] == f64_of(g);
		if (const u32 i = E.f->gidx[id]; k < 2 && i < E.f->ng && !E.part[id] && k == (E.f->g[i].gop != GOP_ps_sum1))
			return E.mcr[2 * E.ev[id] + 1] == g || E.mcr[2 * E.ev[id] + 1] == f64_of(g);
		return k != 1 && (made_for(id, g) || made_for(id, f64_of(g)));
	};
	if (by(a, b) || by(b, a) || sums(a, b))
		return true;
	if (const u32 x = said(a), y = said(b); (x && x != a) || (y && y != b))
	{
		return pairs(x ? x : a, y ? y : b);
	}
	//(a load that may be from the frame , and one at the same address that says)
	for (u32 k = 0; k < 2; k++)
		if (const val v = V(k ? b : a), w = V(k ? a : b); v.op == V_TWO && v.c == 1 && w.op != V_TWO)
			return pairs(v.a, k ? a : b) || pairs(v.b, k ? a : b);
	//(so much from what a row made)
	if (V(b).op == V_ADD && V(V(b).a).op == V_ROW)
		std::swap(a, b);
	if (V(a).op == V_ADD && V(V(a).a).op == V_ROW && by(V(a).a, add(b, 0 - V(a).b)))
		return true;
	if (V(a).op == V_ADD)
		return pairs(V(a).a, add(b, 0 - V(a).b));
	//(two that are made of others than each other may be the same rounded)
	const auto less = [](u32 x) { return V(x).op == V_F32 || V(x).op == V_PART; };
	if (V(a).op == V(b).op && V(a).op > V_ADD && V(a).op <= V_TWO && V(a).op != V_KEY && !(less(a) && (meets(a) != NOV || meets(b) != NOV)))
	{
		const bool w = V(a).op == V_CR || V(a).op == V_TWO;
		return V(a).c == V(b).c && (w || V(a).b == V(b).b) && pairs(V(a).a, V(b).a) && (!w || pairs(V(a).b, V(b).b));
	}
	//(the same stores , the last one first . what they stored is << 8)
	if (const val v = V(a), w = V(b); v.op == V_RAM && w.op == V_RAM && !((v.c ^ w.c) & 0xFF) && v.c >> 8 && w.c >> 8 && pairs(v.b, w.b) && pairs(v.c >> 8, w.c >> 8) && pairs(v.a, w.a))
		return true;
	//(a double by its words)
	for (u32 k = 0; k < 2; k++)
		if (const val v = V(k ? b : a); v.op == V_TWO && !v.c && V(k ? a : b).op != V_TWO && V(v.a).op == V_PART && V(v.b).op == V_PART && V(v.a).b == 9 && V(v.b).b == 8 && V(v.a).a == V(v.b).a)
			return pairs(V(v.a).a, k ? a : b);
	//(.. , each loaded by itself)
	for (u32 k = 0; k < 2; k++)
		if (const val v = V(k ? b : a); v.op == V_TWO && !v.c && V(k ? a : b).op == V_EXP && V(v.a).op == V_EXP && V(v.b).op == V_EXP)
			if (const u32 x = dbl_of(v.b, v.a); x != NOV && V(x).op == V_EXP)
				return pairs(x, k ? a : b);
	if (V(a).op == V_TWO && !V(a).c && V(b).op == V_K && meets(a) == NOV)
		return pairs(V(a).a, part(b, 0)) && pairs(V(a).b, part(b, 1));
	if (V(b).op == V_TWO && !V(b).c && V(a).op == V_K && meets(b) == NOV)
		return pairs(V(b).a, part(a, 0)) && pairs(V(b).b, part(a, 1));
	//(the one further down : who made the other was before it on every way)
	if (meets(a) == NOV || (meets(b) != NOV && f.rpoi[meets(b)] > f.rpoi[meets(a)]))
		std::swap(a, b);
	const u64 k = (u64)a << 32 | b;
	const u32 at = slot_at(k);
	//(what is asked for may be taken for true one time around further back . not right here : it would say itself)
	if (A.gen[at] == A.now)
		return !A.no[at] && !(A.open[at] && A.lv[at] == A.up);
	if (!spare && differ(a, b, A.b, 1))
	{
		if (put_at(at, k))
			A.no[at] = true;
		return false;
	}
	if (const val v = V(a), w = V(b); v.op == V_EXP && w.op == V_EXP && v.c == w.c)
	{
		//(the two may be the other way round)
		if (!put_at(at, k))
			return false;
		if (pairs(v.a, w.a) && (v.b == w.b || ((of_two(v.c) || v.c >> 16 == 1) && pairs(v.b, w.b))))
			return true;
		const bool ok = (v.c == GOP_andx || v.c == GOP_orx || v.c == GOP_xorx || v.c == GOP_norx || v.c == GOP_addx || v.c == GOP_mullwx || v.c == GOP_mulhwx || v.c == GOP_mulhwux) && pairs(v.a, w.b) && pairs(v.b, w.a);
		if (ok)
			return true;
	}
	if (less(a) && V(a).op == V(b).op && V(a).b == V(b).b && V(a).c == V(b).c)
	{
		if (!put_at(at, k))
			return false;
		if (pairs(V(a).a, V(b).a))
			return true;
	}
	if (A.gen[at] != A.now && !put_at(at, k))
		return false;
	//(x & x , x | x : by two names of x)
	for (u32 q = 0; q < 2 && A.more; q++)
		if (const val v = V(q ? b : a); v.op == V_EXP && (v.c == GOP_andx || v.c == GOP_orx) && pairs(v.a, q ? a : b) && pairs(v.b, q ? a : b))
			return true;
	if ((is_sum(V(a)) || is_sum(V(b))) && sums_by(a, b))
		return true;
	if (u32 x = a, y = b; (is_sum(V(a)) || is_sum(V(b)) || V(a).op == V_SUB || V(b).op == V_SUB) && V(a).op != V_CR && V(b).op != V_CR)
	{
		const bool other = lined(&x, &y, false);
		if (other && pairs(x, y))
			return true;
		x = a, y = b;
		if (lined(&x, &y, true) && pairs(x, y))
			return true;
		//(the ways to where they meet take a lot of room : not at first)
		if (other && !A.more)
			return false;
	}
	if (meets(a) == NOV)
	{
		A.no[at] = true;
		return false;
	}
	const u32 h = meets(a);
	//(before that block there was no such row)
	for (u32 x : { a, b })
		if (V(x).born != NOV && f.rpoi[V(x).born] >= f.rpoi[h])
		{
			A.no[at] = true;
			return false;
		}
	//(a loop whose names never come back)
	if (A.in[h] == A.most)
	{
		A.cut = true;
		A.no[at] = true;
		return false;
	}
	A.in[h]++;
	A.up++;
	const u32* o = 0;
	bool one = E.cont[h];
	const u32 was = A.b;
	for (u32 r = 0; r < 2; r++)
		for (u32 i = 0; i < f.b[h].npred; i++)
		{
			const u32 p = f.pred[f.b[h].pred_ofs + i];
			if (f.rpoi[p] == NIR_NOBLK || !E.done[p])
				continue;
			const u32* const w = E.out + p * (size_t)stride();
			o = o ? o : w;
			one &= seg_of(w).at == seg_of(o).at && seg_of(w).dn == seg_of(o).dn;
			A.b = p;
			if (!r)
				continue;
			u32 x = comes(w, a, h, one), y = comes(w, b, h, one);
			if (pairs(x, y))
				continue;
			//(once around : the one is the other there)
			const auto put = [&](u32 v) {
				W.w = 0;
				W.gen++;
				const u32 r = put_in(v, &a, &b, 1);
				W.gen++;
				return r;
			};
			if (const bool in = V(a).op == V_PHI && cfg_dom(f, h, p); in)
				if (const u32 q = put(x), r = put(y); (q != x || r != y) && pairs(q, r))
					continue;
			if (!(told(p, h, &x, &y) && pairs(x, y)))
			{
				A.b = was;
				A.no[at] = true;
				A.in[h]--;
				A.up--;
				return false;
			}
		}
	A.b = was;
	A.in[h]--;
	A.up--;
	return true;
}
//what sort of value it is : 1 a word , 2 a double , 3 a bit , 4 a cr field . 0 : may be any
static u32 sort_of(u32 x)
{
	const val& v = V(x);
	const u32 s = slot_as(v);
	if (s == G_BIT || (s >= S_CA && s <= S_SO))
		return 3;
	if (s < S_GUEST_END)
		return s >= S_PS0 && s < S_CR ? 2 : s >= S_CR && s < S_CR + 8 ? 4
		                                                              : 1;
	switch (v.op)
	{
	case V_ADD:
	case V_HP:
	case V_KEY:
	case V_F32:
	case V_SUB:
		return 1;
	case V_F64:
		return 2;
	case V_CR:
		return 4;
	case V_EXP:
		if (v.c == EV_GET)
			return 3;
		if (v.c == GOP_mtcrf || v.c >> 16 == 2 || v.c >> 16 == 3)
			return 4;
		if (v.c >> 16 == 1)
			return (v.c & MF_SIZE) == 8 ? 2 : 1;
		return v.c >> 16 == 6 ? 2 : v.c < GOP_COUNT || v.c == EV_NIB ? 1
		                                                             : 0;
	}
	return 0;
}
//(asked briefly : a way in looks through all the guest has) they aren't even of one sort , or the one is a sum and the other nothing
//that is made of others : 44 tried values say whether it is that anyway
static bool unlike(u32 a, u32 b)
{
	const u32 p = sort_of(a), q = sort_of(b);
	if (p && q && p != q)
		return !(p == 3 || q == 3) || !is_01(p == 3 ? b : a);
	const auto sum = [](const val& v) { return is_sum(v) && v.op != V_CR; };
	const auto one = [](const val& v) { return v.op == V_IN || v.op == V_CALL || v.op == V_G; };
	return ((sum(V(a)) && one(V(b))) || (sum(V(b)) && one(V(a)))) && !sums(a, b);
}
static bool alike(u32 a, u32 b)
{
	if (a == b)
		return true;
	if (brief && !asked && !spare && unlike(a, b))
		return false;
	//(asked for before , this time around . a brief no is one for who asks briefly)
	static struct
	{
		u32 a, b, at, gen;
		bool r, brief;
	} was[1u << 18];
	auto& w = was[hash(a, b, E.b, 6) & ((1u << 18) - 1)];
	if (w.a == a && w.b == b && w.at == E.b && w.gen == E.gen && !spare && (w.r || !w.brief || brief))
		return w.r;
	asked++;
	ways();
	A.b = E.b;
	//(a way in asks for each value who of all the guest's is it : most are others , and that shows on some way)
	const bool no = !spare && (apart(a, b, 4) || (brief && apart(a, b, EV_WAYS)));
	bool r = false;
	//(few times around first : the way there is often short , and what it looks at elsewhere on eight is more than there is room for)
	//(one that didn't run into that comes to the same w/ more room)
	for (u32 k = 0; k < (brief ? 1u : 4u) && !r && !(k && no); k += k & 1 || A.cut ? 1 : 2)
	{
		A.now++;
		A.cut = false;
		A.cap = brief ? EV_BRIEF : EV_PAIRS;
		A.n = A.deep = A.up = 0;
		A.most = k & 1 ? 8 : 2;
		A.more = k > 1;
		W.w = 0;
		//(what was made on the way goes again , what is known of it too)
		ways();
		const u32 n = A.v0 = Y.v0 = E.nv;
		r = !no && pairs(a, b);
		if (u32 x = a, y = b; !r && told(E.b, NOV, &x, &y))
			r = pairs(x, y);
		while (E.nv > n)
		{
			const val& v = E.v[--E.nv];
			E.hash[hash(v.op, v.a, v.b, v.c) & (EV_HASH - 1)] = v.next;
		}
		Y.v0 = NOV;
		W.gen++;
	}
	asked--;
	if (!spare)
		w = { a, b, E.b, E.gen, r, brief };
	return r;
}

//---- the guest blocks ----
static void items()
{
	const nfn& f = *E.f;
	E.it.n = 0;
	for (u32 b = 0; b < f.nb; b++)
	{
		E.i0[b] = E.it.n;
		if (f.rpoi[b] == NIR_NOBLK)
			continue;
		u32 lo = blk_beg(f, b);
		av_add(E.it) = item{ NOV, 0, lo, 0, 0 };
		for (u32 i = lo; i < blk_lim(f, b); i++)
		{
			const u32 id = f.seq[i];
			if (is_call(f.n[id].op))
			{
				E.it[E.it.n - 1].call = id;
				lo = i + 1;
				av_add(E.it) = item{ NOV, 0, lo, 0, 0 };
			}
			if (!starts(f.n[id].op) || f.gidx[id] >= f.ng)
				continue;
			const u32 g0 = f.gidx[id] - f.g[f.gidx[id]].ofs, g1 = g0 + jit_blen(f, g0);
			//(stores and what they need may have gone up before it)
			u32 j = i;
			while (j > lo)
			{
				const u32 q = f.seq[j - 1];
				if (!(f.n[q].fl & NF_RA) && f.n[q].op != OP_h_cvget && f.gidx[q] < f.ng && (f.gidx[q] < g0 || f.gidx[q] >= g1))
					break;
				if (nir_leaves(f, q))
					break;
				j--;
			}
			item& p = E.it[E.it.n - 1];
			const item x = { id, 0, j, (u16)g0, (u16)g1 };
			if (p.at == NOV && j == p.i0)
				p = x;
			else
				av_add(E.it) = x;
			lo = i + 1;
		}
		E.cont[b] = E.it[E.i0[b]].at == NOV;
	}
	E.i0[f.nb] = E.it.n;
}
//---- who is read ----
static void g_or(gset& a, const gset& b)
{
	ss_or(a.s, b.s);
	a.h |= b.h;
	a.c |= b.c;
	a.r |= b.r;
}
static void g_and(gset& a, const gset& b)
{
	a.s.m[0] &= b.s.m[0];
	a.s.m[1] &= b.s.m[1];
	a.h &= b.h;
	a.c &= b.c;
	a.r &= b.r;
}
static u32 cr_of(const sset& s)
{
	u32 r = 0;
	for (u32 k = 0; k < 8; k++)
		r |= ss_has(s, S_CR + k) ? 0xF0000000u >> (4 * k) : 0;
	return r;
}
static const u32 kRes[4] = { S_GPR + 3, S_GPR + 4, S_PS0 + 1, S_PS1 + 1 };
static u32 r_of(const sset& s)
{
	u32 r = 0;
	for (u32 k = 4; k-- > 0;)
		r = r << 1 | (ss_has(s, kRes[k]) ? 1 : 0);
	return r;
}
static void g_add(gset& a, const sset& s)
{
	ss_or(a.s, s);
	a.c |= cr_of(s);
}
static void g_del(gset& a, const sset& s)
{
	ss_andn(a.s, s);
	a.c &= ~cr_of(s);
	a.r &= ~r_of(s);
}
static bool g_eq(const gset& a, const gset& b)
{
	return ss_eq(a.s, b.s) && a.h == b.h && a.c == b.c && a.r == b.r;
}
static const gset g_all = { ss_all(), 0, ~0u };
//what the halves of fD are made of , by half : two letters a source , its field and its half (x : the same one)
static const char* halves(u32 op, u32 h)
{
	switch (op)
	{
	case GOP_ps_add:
	case GOP_ps_sub:
	case GOP_ps_div:
		return "axbx";
	case GOP_ps_mul:
		return "axcx";
	case GOP_ps_madd:
	case GOP_ps_msub:
	case GOP_ps_nmadd:
	case GOP_ps_nmsub:
	case GOP_ps_sel:
		return "axbxcx";
	case GOP_ps_mr:
	case GOP_ps_neg:
	case GOP_ps_abs:
	case GOP_ps_nabs:
	case GOP_ps_res:
	case GOP_ps_rsqrte:
		return "bx";
	case GOP_ps_muls0:
		return "axc0";
	case GOP_ps_muls1:
		return "axc1";
	case GOP_ps_madds0:
		return "axbxc0";
	case GOP_ps_madds1:
		return "axbxc1";
	case GOP_ps_sum0:
		return h ? "c1" : "a0b1";
	case GOP_ps_sum1:
		return h ? "a0b1" : "c0";
	case GOP_ps_merge00:
		return h ? "b0" : "a0";
	case GOP_ps_merge01:
		return h ? "b1" : "a0";
	case GOP_ps_merge10:
		return h ? "b0" : "a1";
	case GOP_ps_merge11:
		return h ? "b1" : "a1";
	}
	return 0;
}
static bool fine;//no insn's reads are more than there is made of them (unsaid) . else the maps' have them too (vary_by)
//an insn , behind it -> before it . own : of x what the function's own insns read (vary_by)
static void g_insn(gset& x, u32 op, u32 w, gset* own = 0)
{
	defuse d = ud(op, w);
	const u32 fl = desc(op).flags;
	//(fD may stay as it is)
	const bool stays = fine && d.fpx0 && !(aot_cur.p->mtag & MT_FPX0);
	if (stays)
		d.def.fps0 = d.def.fps1 = 0;
	//(one that sets a bit whatever it was : a ^ a , a & ~a are 0 , ~(a ^ a) , a | ~a 1)
	if (fine && (op == GOP_crxor || op == GOP_creqv || op == GOP_crandc || op == GOP_crorc) && (w >> 16 & 31) == (w >> 11 & 31))
		d.use.crbits = 0;
	//(a psq_st w/ its w set stores ps0 alone)
	const bool half = fine || (aot_cur.p && !(aot_cur.nopass & (ANP_HALVES | ANP_SUMS)));//(the maps go by them too , aot_half_at)
	if (half && ((op == GOP_psq_st || op == GOP_psq_stu) ? w >> 15 & 1 : (op == GOP_psq_stx || op == GOP_psq_stux) ? w >> 10 & 1
	                                                                                                               : 0))
		d.use.fps1 = 0;
	//(a half that nobody wants wants nothing)
	if (half && jit_fp_fast && !stays && !d.def.crbits && halves(op, 0))
	{
		u32 m[2] = { 0, 0 };
		for (u32 h = 0; h < 2; h++)
			if (ss_has(x.s, (h ? S_PS1 : S_PS0) + (w >> 21 & 31)))
				for (const char* t = halves(op, h); *t; t += 2)
					m[t[1] == 'x' ? h : t[1] - '0'] |= 1u << (w >> (*t == 'a' ? 16 : *t == 'b' ? 11
					                                                                           : 6) &
					                                          31);
		d.use.fps0 &= m[0];
		d.use.fps1 &= m[1];
	}
	//(a result nobody wants : what it was made of neither)
	bool any = stays || (fl & (F_LOAD | F_STORE | F_CACHE | F_ENDBLK | F_BRANCH | F_TRAP | F_SPR | F_TIME | F_PRIV)) != 0;
	const bool flags = fine && !(jit_fp_fast && (d.def.fps0 | d.def.fps1));//the fpscr is a result
	slots(d.def, false, [&](u32 s) { any |= (s >= S_CR && s < S_CR + 8 ? x.c & d.def.crbits : ss_has(x.s, s)) && (s != S_FPSCR || flags); });
	slots(d.def, true, [&](u32 s) { ss_del(x.s, s); });
	if (any)
		slots(d.use, false, [&](u32 s) { ss_add(x.s, s); });
	x.c = (x.c & ~d.def.crbits) | (any ? d.use.crbits : 0);
	for (u32 k = 0; k < 8; k++)
		x.c >> (28 - 4 * k) & 15 ? ss_add(x.s, S_CR + k) : ss_del(x.s, S_CR + k);
	if (!own)
		return;
	slots(d.def, true, [&](u32 s) {
		ss_del(own->s, s);
		for (u32 k = 0; k < 4; k++)
			own->r &= s == kRes[k] ? ~(1u << k) : ~0u;
	});
	if (any)
		slots(d.use, false, [&](u32 s) { ss_add(own->s, s); });
	own->c = (own->c & ~d.def.crbits) | (any ? d.use.crbits : 0);
	for (u32 k = 0; k < 8; k++)
		own->c >> (28 - 4 * k) & 15 ? ss_add(own->s, S_CR + k) : ss_del(own->s, S_CR + k);
}
//guest insn g , behind it -> before it
static void g_back(gset& x, u32 g)
{
	const nfn& f = *E.f;
	const u32 op = f.g[g].gop;
	if (op >= GOP_INVALID)
	{
		x = { ss_all(), x.h, ~0u };
		return;
	}
	const aot_sum* m;
	if (const aot_hle* h = hle_at(g, &m))
	{
		sset in = m->in, out = m->def;
		if (!(h->fl & AH_OWN))
		{
			in = out = ss_none();
			aot_hle_set(h->in, &in);
			aot_hle_set(h->out, &out);
		}
		g_del(x, out);
		g_add(x, in);
	}
	g_insn(x, op, f.g[g].word);
	x.h = (x.h & ~E.hdef[g]) | E.huse[g];
}
static gset g_before(u32 k, u32 g)
{
	gset x = E.end[k];
	for (u32 i = E.it[k].g1; i-- > g;)
		g_back(x, i);
	return x;
}
//what a way out for good leaves to : the function's own block at pc , or anybody
static gset g_to(u32 pc)
{
	gset x = { ss_none(), 0, 0 };
	bool any = false;
	for (u32 k = 0; k < E.it.n; k++)
		if (E.it[k].at != NOV && E.f->g[E.it[k].g0].gpc == pc)
		{
			g_or(x, E.live[k]);
			any = true;
		}
	return any ? x : g_all;
}
//what way in q asks for
static gset g_ask(u32 q)
{
	const an_pt& p = E.pt[q];
	gset x = { ss_none(), 0, 0 };
	for (u32 i = 0; i < p.x.n; i++)
	{
		const an_exp& e = p.x[i];
		if (e.op == ANX_SLOT)
			ss_add(x.s, e.s);
		if (e.op == ANX_SLOT && e.s >= S_CR && e.s < S_CR + 8)
			x.c |= 0xF0000000u >> (4 * (e.s - S_CR));
		if (e.op == ANX_MEM && e.s2)
			x.h |= 1ull << (e.s2 - 1);
	}
	return x;
}
//the way in's item , before it (at its first row) : else behind it
static u32 item_of(u32 id, u32 b, bool after, bool* bef)
{
	const nfn& f = *E.f;
	u32 i = blk_beg(f, b), k = E.i0[b];
	while (f.seq[i] != id)
		i++;
	while (k + 1 < E.i0[b + 1] && E.it[k + 1].i0 <= i)
		k++;
	u32 s = blk_beg(f, b);
	while (E.it[k].at != NOV && f.seq[s] != E.it[k].at)
		s++;
	*bef = !after && E.it[k].at != NOV && i <= s;
	return k;
}
//what the function's callers read in the context behind it : not what they passed in a register and it doesn't write
static sset outer()
{
	const aot_sum& m = aot_cur.p->fn[aot_cur.fn].sum;
	sset r = m.live_out;
	for (u32 k = 0; k < E.f->fr.cv.ni; k++)
		if (const cv_pl& p = E.f->fr.cv.in[k]; !(p.fl & CVF_BOTH) && !ss_has(m.out, p.slot))
			ss_del(r, p.slot);
	return r;
}
//what is wanted behind the function's end id : who called reads what a tail call doesn't say it writes
static sset end_wants(u32 id)
{
	const ir_eff& e = eff_of(id);
	const u32 op = E.f->n[id].op;
	if (e.fl & EF_UNK)
		return ss_all();
	if ((op != OP_a32_tail && op != OP_a32_taili) || !aot_cur.p)
		return e.in;
	sset r = outer();
	ss_andn(r, e.def);
	ss_or(r, e.in);
	return r;
}
static const aot_blk* blk_at(u32 fn, u32 pc, u32* b);
//the way out behind a table that has all there is : nobody gets there
static bool no_way(u32 id)
{
	const nfn& f = *E.f;
	const u32 g = f.gidx[id];
	if (f.n[id].op == OP_h_exit || !aot_cur.p || aot_cur.fn >= aot_cur.p->fn.n || g >= f.ng)
		return false;
	u32 b;
	const aot_blk* const k = blk_at(aot_cur.nin ? aot_in_of(g).fn : aot_cur.fn, f.g[g].gpc, &b);
	return k && k->jt != AOT_NONE && aot_cur.p->jt[k->jt].all && f.g[g].gpc == k->pc + 4 * k->ng - 4;
}
static void guest_live()
{
	const nfn& f = *E.f;
	static avec<gset> ask, ask2;//by item : before , behind
	ask.n = ask2.n = E.live.n = E.end.n = E.after.n = 0;
	for (u32 k = 0; k < E.it.n; k++)
		av_add(ask), av_add(ask2), av_add(E.live), av_add(E.end), av_add(E.after);
	for (u32 i = 0; i < E.npt; i++)
	{
		bool bef;
		const u32 k = item_of(E.pt[i].id, blk[E.pt[i].id], E.pt[i].after, &bef);
		g_or(bef ? ask[k] : ask2[k], g_ask(i));
	}
	memset(E.lo, 0, f.nb * sizeof(gset));
	for (bool any = true; any;)
	{
		any = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r], id = f.seq[blk_lim(f, b) - 1], op = f.n[id].op;
			gset x = { ss_none(), 0, 0 };
			if (op == OP_a32_fret || op == OP_h_ret || op == OP_a32_tail || op == OP_a32_taili)
				g_add(x, end_wants(id));
			else if (op == OP_h_exit)
				x = g_to(f.aux[id]);
			else if ((op == OP_h_exit_npc || op == OP_h_exit_ind) && !no_way(id))
				x = g_all;
			for (u32 e = 0; e < 2; e++)
				if (f.b[b].succ[e] != NIR_NOBLK)
					g_or(x, E.lo[f.b[b].succ[e]]);
			for (u32 k = E.i0[b + 1]; k-- > E.i0[b];)
			{
				g_or(x, ask2[k]);
				E.after[k] = x;
				if (const u32 c = E.it[k].call)
				{
					const ir_eff& e = eff_of(c);
					g_del(x, (e.fl & EF_NORET) ? ss_all() : e.def);
					g_add(x, (e.fl & EF_UNK) ? ss_all() : e.in);
				}
				E.end[k] = x;
				if (E.it[k].at != NOV)
				{
					x = g_before(k, E.it[k].g0);
					g_or(x, ask[k]);
				}
				any |= !g_eq(E.live[k], x);
				E.live[k] = x;
			}
			any |= !g_eq(E.lo[b], x);
			E.lo[b] = x;
		}
	}
}
//slots node id's own places have (a call's , the function's arguments and results) : the context hasn't . into both : it has
static sset placed(u32 id, u32 i, u32 b)
{
	const nfn& f = *E.f;
	sset r = ss_none();
	const u32 op = f.n[id].op;
	if (op == OP_a32_stk)
	{
		for (u32 k = 0; k < f.fr.cv.ni; k++)
			if (!(f.fr.cv.in[k].fl & CVF_BOTH))
				ss_add(r, f.fr.cv.in[k].slot);
		return r;
	}
	if (is_call(op) || op == OP_a32_tail || op == OP_a32_taili || op == OP_a32_fret)
		while (i-- > blk_beg(f, b) && !is_call(f.n[f.seq[i]].op))
			if (const u32 q = f.seq[i]; f.n[q].op == OP_h_cvput && !(cv_fl(f.aux[q]) & CVF_BOTH))
				ss_add(r, slot_of(f.n[q].a[0]));
	return r;
}
//(a tail call) of the slots passed in a register : those who is called writes , he leaves them in the context then
//.. those . who comes in from the dispatcher has no caller's frame above that would have them : the context keeps them for him to the
//end , in every way out too
static sset passed()
{
	sset r = ss_none();
	const aot_sum* const m = aot_cur.p ? &aot_cur.p->fn[aot_cur.fn].sum : 0;
	for (u32 k = 0; k < E.f->fr.cv.ni; k++)
		if (const cv_pl& p = E.f->fr.cv.in[k]; !(p.fl & (CVF_BOTH | CVF_TOLD)) && !(m && ss_has(m->out, p.slot)))
			ss_add(r, p.slot);
	return r;
}
static sset back_by(u32 id, const sset& own)
{
	const ir_eff& e = eff_of(id);
	sset r = own;
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (!writes(e, s) && !ss_has(e.chg, s))
			ss_del(r, s);
	return r;
}
//(a tail call of a helper that restores : lwz rN , d(r11) .. mtlr mr r1 , r11 blr) its insns done one by one w/ what the guest has at
//g : those it writes that get back what they had at entry , out of the frame , aren't changed for who called
static void helped(u32 id, u32 g, sset* rest)
{
	const nfn& f = *E.f;
	const aot_prog* const p = aot_cur.p;
	const u32 h = p && f.n[id].op == OP_a32_tail ? aot_fn_at(*p, f.aux[id]) : AOT_NONE;
	if (h == AOT_NONE || !(p->fn[h].fl & AFN_HELPER))
		return;
	u32 r[32], wr = 0;
	for (u32 i = 0; i < 32; i++)
		r[i] = asof(S_GPR + i, g);
	for (u32 a = p->fn[h].pc; a < p->fn[h].end - 4; a += 4)
	{
		const u32 w = g_fetch32(a), op = decode(w), d = w >> 21 & 31, b = w >> 16 & 31, k = (u32)(s32)(s16)w;
		if (op == GOP_lwz)
		{
			//(a save that is in the native frame isn't in the guest's)
			const u32 x = b && r[b] != NOV ? word(add(r[b], k)) : NOV;
			r[d] = x == NOV || hs_bit(x) ? NOV : asof(x, g);
		}
		else if (op == GOP_addi)
			r[d] = !b ? k32(k) : r[b] == NOV ? NOV
			                                 : add(r[b], k);
		else if (op == GOP_orx && d == (w >> 11 & 31) && !(w & 1))
			r[b] = r[d];
		else if (op != GOP_mtspr)//(lr)
			return;
		wr |= op == GOP_mtspr ? 0 : 1u << (op == GOP_orx ? b : d);
	}
	for (u32 i = 0; i < 32; i++)
		if ((wr >> i & 1) && r[i] != NOV && alike(r[i], E.first[E.cx + S_GPR + i]))
			ss_del(*rest, S_GPR + i);
}
//what somebody may look for in the context when it is left at node id : c , the slots its map has not (all : those too)
static bool leaves(u32 id, u32 i, u32 b, u32 k, gset* c, bool all = false)
{
	const nfn& f = *E.f;
	const u32 op = f.n[id].op;
	if (!nir_leaves(f, id) && !is_call(op))
		return false;
	const u32 g = f.gidx[id];
	const bool ret = op == OP_a32_fret || op == OP_a32_tail || op == OP_a32_taili;
	if (ret)
		*c = { (eff_of(id).fl & EF_UNK) ? ss_all() : eff_of(id).in, 0, 0 };
	else if (is_call(op))
		*c = E.after[k];
	else if (op == OP_h_exit)
		*c = g_to(f.aux[id]);
	else if (op == OP_h_exit_npc || op == OP_h_exit_ind)
		*c = no_way(id) ? gset{ ss_none(), 0, 0 } : g_all;
	else if (op == OP_a32_stk || (E.it[k].at != NOV && id == E.it[k].at))
		*c = op == OP_a32_stk ? g_to(f.pc0) : E.live[k];
	else if (op == OP_h_chk_npc)
		*c = E.end[k];
	else
		*c = g_before(k, g >= E.it[k].g0 && g < E.it[k].g1 ? g : E.it[k].g1);
	//(the saves in the frames , this one's and those above , are found by r1 : by who is called as well)
	if (aot_cur.p && !(aot_cur.nopass & ANP_HSAVES) && !ret)
		ss_add(c->s, S_GPR + 1);
	if (all)
	{
		//(what it was passed the map writes too , over the one the context keeps for who came in from the dispatcher)
		ss_or(c->s, passed());
		return true;
	}
	each(id, [&](u32 j) {
		const u32 s = sm_slot(f.pool[j]);
		if (sm_kind(f.pool[j]) == SMK_HOME)
			return;
		if (s < S_GUEST_END)
			ss_del(c->s, s);
		for (u32 q = 0; q < f.fr.nh && s >= S_MEM; q++)
			if (f.fr.hs[q].slot == s - S_MEM)
				c->h &= ~(1ull << q);
	});
	if (is_call(op))
	{
		//(over it a slot it may change is its own)
		const ir_eff& e = eff_of(id);
		if (e.fl & EF_NORET)
			c->s = ss_none();
		ss_andn(c->s, e.def);
		ss_or(c->s, (e.fl & EF_UNK) ? ss_all() : e.in);
	}
	const sset own = placed(id, i, b);
	ss_andn(c->s, own);
	//(passed in a register and written there : it's back . not so an argument the other only reads)
	if (const ir_eff& e = eff_of(id); (op == OP_a32_tail || op == OP_a32_taili) && aot_cur.p && !(e.fl & EF_UNK))
	{
		sset w = outer();
		ss_andn(w, e.def);
		ss_andn(w, back_by(id, own));
		if (E.lr && ss_has(own, S_LR))
			ss_del(w, S_LR);
		ss_or(c->s, w);
	}
	return true;
}
static void bit(u64* s, u32 p, bool on)
{
	s[p >> 6] = on ? s[p >> 6] | 1ull << (p & 63) : s[p >> 6] & ~(1ull << (p & 63));
}
static void bits(u64* s, u32 h, bool on)
{
	if (h == HR_NONE)
		return;
	u32 n;
	const u32 p = at_of(h, &n);
	for (u32 i = 0; i < n; i++)
		bit(s, p + i, on);
}
//row i loads cr field s (or takes it out of its pin , unpacked) only to have bits put into it and back , the others aren't alive then
static bool idle(u32 i, u32 b, u32 k, u32 s)
{
	const nfn& f = *E.f;
	u32 at = f.seq[i], set = 0;
	for (u32 e = blk_lim(f, b); ++i < e;)
	{
		const u32 q = f.seq[i];
		const irn& n = f.n[q];
		u32 a = 0;
		while (a < kOps[n.op].na && !(okind(n.a[a]) == K_VAL && val_id(n.a[a]) == at))
			a++;
		if (nir_leaves(f, q))
			return false;
		if (a == kOps[n.op].na)
			continue;
		if (!(n.a[a] & OV_KILL))
			return false;
		if ((n.op == OP_h_stctx || n.op == OP_h_pinwr) && slot_of(n.a[0]) >= S_CR && slot_of(n.a[0]) < S_CR + 8 && (s == NOV || slot_of(n.a[0]) == s))
		{
			s = slot_of(n.a[0]);
			const gset x = f.gidx[q] >= E.it[k].g0 && f.gidx[q] < E.it[k].g1 ? g_before(k, f.gidx[q] + 1u) : E.end[k];
			return !ss_has(x.s, s) || !(x.c << 4 * (s - S_CR) >> 28 & ~set);
		}
		if (n.op == OP_a32_bfi && n.ty == T_CR4 && !a && f.aux[q] >> 8 == 1)
			set |= 1u << (f.aux[q] & 3);
		else if (n.op != OP_a32_crpack && n.op != OP_a32_crunpk && n.op != OP_h_copy)
			return false;
		at = q;
	}
	return false;
}
//the places that are read behind row i (node id) -> before it
static void h_back(u64* s, u32 id, u32 i, u32 b, u32 k)
{
	const nfn& f = *E.f;
	const irn& n = f.n[id];
	const op_info& o = kOps[n.op];
	if (n.op == OP_h_phi)
		return;
	if (n.op == OP_h_cvget)
		return bits(s, cv_hr(f.aux[id]), true);
	if (n.op == OP_h_pinrd)//(where it is : who uses it reads it)
	{
		if (slot_of(n.a[0]) >= S_CR && slot_of(n.a[0]) < S_CR + 8 && idle(i, b, k, slot_of(n.a[0])))
			bits(s, f.hreg[id][0], false);
		return;
	}
	//(what is moved or stored for nobody)
	const auto kept = [&](u32 p) { return (s[p >> 6] >> (p & 63) & 1) != 0; };
	bool idly = n.op == OP_h_copy || n.op == OP_h_spill || n.op == OP_h_fill || n.op == OP_h_ldctx || n.op == OP_h_pinwr;
	const u32 to = n.op == OP_h_pinwr ? (u32)f.aux[id] : (u32)f.hreg[id][0];
	if (n.op == OP_h_spill)
		idly = !kept(L_F + 2 * (u32)imm_val(n.a[0])) && !kept(L_F + 2 * (u32)imm_val(n.a[0]) + 1);
	else if (to == HR_NONE)
		idly = false;
	else if (idly)
	{
		u32 w;
		const u32 p = at_of(to, &w);
		for (u32 q = 0; q < w; q++)
			idly &= !kept(p + q);
	}
	if (idly && n.op != OP_h_spill)
		return;
	for (u32 r = 0; r < o.nr; r++)
		bits(s, f.hreg[id][r], false);
	if (n.op == OP_h_pinwr)
		bits(s, f.aux[id], false);
	for (u32 q = 0; q < 2; q++)
		for (u64 m = hop_clob(*f.hd, n.op, q); m; m &= m - 1)
			bit(s, (q ? L_S : 0) + (u32)__builtin_ctzll(m), false);
	const bool put = n.op == OP_h_stctx || n.op == OP_a32_ltst || n.op == OP_a32_fpst;
	const u32 sl = n.op == OP_h_ldctx || put ? slot_of(n.a[0]) : NOV;
	idly |= put && sl < S_GUEST_END && !kept(E.cx + sl) && !(sl >= S_PS0 && sl < S_PS1 && kept(E.cx + sl + 32));
	if (sl != NOV && sl >= S_SYN0)
	{
		bit(s, name_at(sl), n.op == OP_h_ldctx);
		bit(s, name_at(sl) + 1, n.op == OP_h_ldctx && wide(f.hreg[id][0]));
	}
	else if (sl != NOV)
	{
		bit(s, E.cx + sl, n.op == OP_h_ldctx);
		if (n.op == OP_a32_ltst || (n.op == OP_h_ldctx && hr_cls(f.hreg[id][0]) == A32C_P))
			bit(s, E.cx + sl + 32, n.op == OP_h_ldctx);
	}
	//(a cr field's other bits that go back where they were , nobody looks at them)
	if (n.op == OP_h_ldctx && sl >= S_CR && sl < S_CR + 8 && idle(i, b, k, sl))
		bit(s, E.cx + sl, false);
	if (is_call(n.op))
		for (u32 q = 0; q < S_GUEST_END; q++)
			if (writes(eff_of(id), q))
				bit(s, E.cx + q, false);
	if (n.op == OP_h_interp)
		slots(ud(decode(f.aux[id]), f.aux[id]).def, true, [&](u32 q) { bit(s, E.cx + q, false); });
	if (n.op == OP_h_fill || n.op == OP_h_spill)
	{
		const opnd v = n.op == OP_h_fill ? mk_val(id, 0) : n.a[1];
		const bool w = okind(v) == K_VAL && f.hreg[val_id(v)][val_res(v)] != HR_NONE && wide(f.hreg[val_id(v)][val_res(v)]);
		bit(s, L_F + 2 * (u32)imm_val(n.a[0]), n.op == OP_h_fill);
		bit(s, L_F + 2 * (u32)imm_val(n.a[0]) + 1, n.op == OP_h_fill && w);
	}
	const bool pack = n.op == OP_a32_crpack && idle(i, b, k, NOV);
	for (u32 q = 0; q < o.na; q++)
		if (okind(n.a[q]) == K_VAL && !pack && !idly)
			bits(s, f.hreg[val_id(n.a[q])][val_res(n.a[q])], true);
	gset w = g_all;
	leaves(id, i, b, k, &w, true);
	each(id, [&](u32 j) {
		const u64 e = f.pool[j];
		const u32 q = sm_kind(e), l = sm_loc(e), sm = sm_slot(e);
		//(what is only written back where it came from : nobody has to have made it)
		bool any = sm < S_GUEST_END && ss_has(w.s, sm);
		for (u32 u = 0; u < f.fr.nh && sm >= S_MEM; u++)
			any |= f.fr.hs[u].slot == sm - S_MEM && (w.h >> u & 1);
		if (!any && (sm < S_GUEST_END || sm >= S_MEM))
			return;
		if (q == SMK_CTX)
			return bit(s, E.cx + l, true);
		if (q == SMK_SPILL)
		{
			bit(s, L_F + 2 * l, true);
			if (sm != S_GP && slot_inf(sm >= S_MEM ? sm - S_MEM : sm).ty == T_F64)
				bit(s, L_F + 2 * l + 1, true);
			return;
		}
		if (q == SMK_HOME || q == SMK_CMP || q == SMK_K || q == SMK_RET)
			return;
		bits(s, l & 0xFF, true);
		if (q == SMK_HPTR || q == SMK_CMPS || q == SMK_CMPU)
			bits(s, l >> 8, true);
	});
	gset c;
	if (!leaves(id, i, b, k, &c))
		return;
	const sset kp = passed();
	for (u32 q = 0; q < S_GUEST_END; q++)
		if (ss_has(kp, q) || (ss_has(c.s, q) && !(q == S_LR && E.lr && E.lrin[id])))
			bit(s, E.cx + q, true);
}
//(by what the guest wants : a way out looks for nothing else)
static void host_live()
{
	const nfn& f = *E.f;
	u64* const s = E.hl + f.nb * (size_t)E.hw;
	for (bool any = true, end = false; any || !end;)
	{
		end = !any;
		any = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r];
			memset(s, 0, E.hw * 8);
			for (u32 e = 0; e < 2; e++)
				for (u32 j = 0; j < E.hw && f.b[b].succ[e] != NIR_NOBLK; j++)
					s[j] |= E.hl[f.b[b].succ[e] * (size_t)E.hw + j];
			u32 k = E.i0[b + 1] - 1;
			for (u32 i = blk_lim(f, b); i-- > blk_beg(f, b);)
			{
				while (k > E.i0[b] && E.it[k].i0 > i)
					k--;
				const auto keep = [&](bool after) {
					for (u32 p = end ? E.pt0[f.seq[i]] : 0, q; p; p = E.ptn[q])
						if (q = p - 1, E.pt[q].after == after)
							memcpy(E.hl + (f.nb + 1 + q) * (size_t)E.hw, s, E.hw * 8);
				};
				keep(true);
				h_back(s, f.seq[i], i, b, k);
				keep(false);
			}
			any |= memcmp(E.hl + b * (size_t)E.hw, s, E.hw * 8) != 0;
			memcpy(E.hl + b * (size_t)E.hw, s, E.hw * 8);
		}
		any &= !end;
	}
}

//---- the variants ----
//who has left one goes on in the generic function : what a branch the variant doesn't have would have read it hasn't said
static struct
{
	const aot_prog* p;
	u32 fn;
	avec<u32> pc;//of the ways in of fn
	avec<gset> said;//.. , what all of its variants that come by there have for who goes on
	//what the ways in take , of all that have variants : those come later
	struct took
	{
		u32 fn, pc;
		gset s;
	};
	avec<took> ask;
} vary;
//---- the ways out ----
//what the ways in don't count on : somebody left on the way there hasn't said it
static struct
{
	sset s;
	u64 h;//(words of the frame)
	sset w;//passed in a register , another value is written over the context's
	bool any;//.. one more
} ban;
static void way_out(u32 id, u32 i, u32 b, u32 k)
{
	const nfn& f = *E.f;
	gset c;
	if (!leaves(id, i, b, k, &c))
		return;
	const u32 g = is_call(f.n[id].op) || (kOps[f.n[id].op].fl & OF_TERM) || f.n[id].op == OP_h_chk_npc ? E.sg.g1 : E.it[k].at == id ? E.sg.g0
	                                                                                                                                : pos_of(id);
	char t[16];
	const u32 g0 = left_alone(id) ? f.gidx[id] : g;
	//(a variant : who goes on in the generic one takes what its way in goes by)
	const aot_fn* const v = aot_cur.p && !E.make ? &aot_cur.p->fn[aot_cur.fn] : 0;
	const u32 at = g < f.ng ? f.g[g].gpc : f.g[f.ng - 1].gpc + 4, op0 = f.n[id].op;
	for (u32 q = 0; q < vary.ask.n && v && v->var && op0 != OP_a32_fret && op0 != OP_a32_tail && op0 != OP_a32_taili; q++)
		if (const auto& a = vary.ask[q]; vary.p == aot_cur.p && a.fn == v->base && a.pc == at)
		{
			gset w = a.s;
			ss_andn(w.s, placed(id, i, b));
			ss_andn(w.s, passed());
			//(it will have said what it writes , before anybody goes on behind it)
			if (is_call(op0))
				ss_andn(w.s, eff_of(id).def);
			each(id, [&](u32 j) { sm_slot(f.pool[j]) < S_GUEST_END ? ss_del(w.s, sm_slot(f.pool[j])) : (void)0; });
			for (u32 s = 0; s < S_GUEST_END; s++)
				if (!near(w, s, E.cur[E.cx + s], asof(s, s == S_LR ? g : g0)))
					return bad("left w/o %s , the generic function's way in at %08X goes by it", slot_name(s, t), at);
		}
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (const u32 x = asof(s, s == S_LR ? g : g0); !near(c, s, E.cur[E.cx + s], x))
		{
			if (!E.make)
				return bad("left w/o %s : neither the context has it nor the map%s", slot_name(s, t), shown(E.cur[E.cx + s], x));
			//(only a way in asks for it . if not the last walk says so)
			ban.any |= !ss_has(ban.s, s);
			ss_add(ban.s, s);
		}
	if (E.make)
	{
		ban.any |= (c.h & ~ban.h) != 0;
		ban.h |= c.h;
		return;
	}
	const sset own = placed(id, i, b);
	//(who called has the others there , aot_sum.out : as they were , or what the guest has by now)
	const u32 op = f.n[id].op;
	const bool tail = op == OP_a32_tail || op == OP_a32_taili;
	const aot_sum* const m = aot_cur.p && (tail || h_was(op) == OP_h_ret) ? &aot_cur.p->fn[aot_cur.fn].sum : 0;
	sset rest = m && m->ok ? outer() : ss_none();
	ss_andn(rest, m ? m->out : rest);
	if (tail)
	{
		ss_andn(rest, back_by(id, own));
		helped(id, g0, &rest);
	}
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (const u32 x = E.cur[E.cx + s]; ss_has(rest, s) && !alike(x, E.first[E.cx + s]) && !alike(x, asof(s, g)))
			return bad("goes back w/ %s changed in the context : its summary doesn't say so%s", slot_name(s, t), shown(x, E.first[E.cx + s]));
	if (c.h)
		return bad("left w/o the frame's word for %s", slot_name(f.fr.hs[__builtin_ctzll(c.h)].slot, t));
	//(a place in the frame that it is told of : not if nobody else gets there , it may write what is taken for unchanged behind it)
	u32 off;
	for (u32 r = 3; r < 11 && (op0 == OP_a32_call || op0 == OP_a32_calli) && hidden(); r++)
		if (ss_has(eff_of(id).in, s_gpr(r)) && root(asof(s_gpr(r), g), &off) == mk(V_IN, S_GPR + 1))
			return bad("r%u is an address in the frame , said to be nobody else's", r);
	//(what it is passed both of them tell)
	if (is_call(f.n[id].op))
		each(id, [&](u32 j) {
			const u32 s = sm_slot(f.pool[j]), q = sm_kind(f.pool[j]);
			//(.. and put back : left in there the context has it , the map would write the old one over that)
			if (s < S_GUEST_END && q != SMK_HOME && (writes(eff_of(id), s) || ss_has(eff_of(id).chg, s)) && !ss_has(own, s))
				bad("%s is in the map of a call that may change it", slot_name(s, t));
			if ((q == SMK_CMPS || q == SMK_CMPU) && may(eff_of(id), S_SO))
				bad("%s in the map takes its so from the context , the call may change that", slot_name(s, t));
		});
}

//---- the ways in ----
static bool tested(u32 b, u32 i)//its test for ram is in front of it
{
	const nfn& f = *E.f;
	const auto miss = [&f](u32 x) {
		if (x == NIR_NOBLK)
			return false;
		const irn& n = f.n[f.seq[blk_lim(f, x) - 1]];
		return n.op == OP_h_exit && imm_val(n.a[0]) == EK_PRECOND;
	};
	for (u32 d = 0; d < 32; d++)
	{
		for (; i > blk_beg(f, b); i--)
			if (starts(f.n[f.seq[i - 1]].op) || is_call(f.n[f.seq[i - 1]].op))
				return false;
		if (f.b[b].npred != 1)
			return false;
		b = f.pred[f.b[b].pred_ofs];
		if (miss(f.b[b].succ[0]) || miss(f.b[b].succ[1]))
			return true;
		i = blk_lim(f, b);
	}
	return false;
}
//everybody who comes to guest address pc comes by row i of block b (or is in a copy of its loop , made there from the same : BF_COPY)
static bool all_by(u32 pc, u32 b, u32 k, bool bef)
{
	const nfn& f = *E.f;
	u32 n = 0, at = NOV;
	for (u32 j = 0; j < E.it.n; j++)
		if (E.it[j].at != NOV && f.g[E.it[j].g0].gpc == pc && !(f.b[blk[E.it[j].at]].fl & BF_COPY))
		{
			n++;
			at = j;
		}
	if (bef)
		return n == 1 && at == k;
	if (n != 1)//(nothing of it is left , or it isn't in here : behind the last one's)
	{
		const u32 g = E.sg.g1 > E.sg.g0 ? E.sg.g1 : E.it[k].call ? f.gidx[E.it[k].call] + 1u
		                                                         : 0;
		return n == 0 && g && g <= f.ng && f.g[g - 1].gpc + 4 == pc;
	}
	while (++k < E.i0[b + 1])
		if (E.it[k].at != NOV || E.it[k].call)
			return at == k;
	for (u32 d = 0; d < NIR_MAXB && f.b[b].succ[0] != NIR_NOBLK; d++)
	{
		//(a test in front of it : its other way out is this one's too)
		for (u32 e = 0; e < 2; e++)
			if (const u32 x = f.b[b].succ[e]; x != NIR_NOBLK && at == E.i0[x])
				return f.b[x].npred == 1;
		u32 x = f.b[b].succ[0];
		if (f.b[b].succ[1] != NIR_NOBLK)
		{
			const irn& m = f.n[f.seq[blk_lim(f, x) - 1]];
			x = m.op == OP_h_exit ? f.b[b].succ[1] : x;
		}
		if (f.b[x].npred != 1 || E.it[E.i0[x]].at != NOV)
			return false;
		b = x;
	}
	return false;
}
static u8 noent[NIR_MAXB];
static bool loaded(u32 x)
{
	x = V(x).op == V_F64 ? V(x).a : x;
	//(a stack is never a device)
	u32 k;
	if (V(x).op == V_EXP && V(x).c >> 16 == 1 && V(root(V(x).a, &k)).op == V_IN && V(root(V(x).a, &k)).a == S_GPR + 1)
		return false;
	return (V(x).op == V_EXP && (V(x).c >> 16 == 1 || (V(x).c & ~1u) == EV_PSQ)) || (V(x).op == V_G && (desc(E.f->g[V(x).a].gop).flags & F_LOAD));
}
//the guest insn that made what a register has , moved or not (1 + g , 0 : the entry) : by item , before it and behind it . by a call : BY_CALL
//| k , by the way that was gone : BY_WAY | block , the first of the registers that have the same
#define BY_CALL (1u << 30)
#define BY_WAY (1u << 31)
struct lby
{
	u32 s[S_CR];
};
static avec<lby> L0, L1;
static avec<u8> lown;//the insn has a load of its own in the code
static bool ldone;
static void moved(lby& x, u32 g)
{
	const u32 w = E.f->g[g].word, op = E.f->g[g].gop, a = w >> 16 & 31, b = w >> 11 & 31, t = w >> 21 & 31;
	const lby o = x;
	slots(ud(op, w).def, false, [&](u32 s) {
		if (s < S_CR)
			x.s[s] = g + 1;
	});
	if ((op == GOP_orx && t == b) || (op == GOP_ori && !(w & 0xFFFF)))
		x.s[a] = o.s[t];
	else if (op == GOP_addi && a && !(w & 0xFFFF))
		x.s[t] = o.s[a];
	else if (op == GOP_fmrx || op == GOP_ps_mr)
	{
		x.s[S_PS0 + t] = o.s[S_PS0 + b];
		if (op == GOP_ps_mr)
			x.s[S_PS1 + t] = o.s[S_PS1 + b];
	}
	else if (op == GOP_ps_merge00 || op == GOP_ps_merge01 || op == GOP_ps_merge10 || op == GOP_ps_merge11)
	{
		x.s[S_PS0 + t] = o.s[(op == GOP_ps_merge10 || op == GOP_ps_merge11 ? S_PS1 : S_PS0) + a];
		x.s[S_PS1 + t] = o.s[(op == GOP_ps_merge01 || op == GOP_ps_merge11 ? S_PS1 : S_PS0) + b];
	}
	//(the half that isn't summed is c's)
	else if (op == GOP_ps_sum0)
		x.s[S_PS1 + t] = o.s[S_PS1 + (w >> 6 & 31)];
	else if (op == GOP_ps_sum1)
		x.s[S_PS0 + t] = o.s[S_PS0 + (w >> 6 & 31)];
}
static void loads_by()
{
	const nfn& f = *E.f;
	static lby in[NIR_MAXB];
	static u8 on[NIR_MAXB];
	ldone = true;
	L0.n = L1.n = lown.n = 0;
	for (u32 g = 0; g < f.ng; g++)
		av_add(lown) = 0;
	for (u32 i = 0; i < f.nseq; i++)
		if (const u32 g = f.gidx[f.seq[i]], op = f.n[f.seq[i]].op; g < f.ng && is_hop(op) && op != OP_h_cvget)
			lown[g] |= (hopi(op).hf & HF_MEM) && kOps[op].nr;
	for (u32 k = 0; k < E.it.n; k++)
		av_add(L0), av_add(L1);
	memset(on, 0, f.nb);
	memset(&in[f.rpo[0]], 0, sizeof(lby));
	on[f.rpo[0]] = 1;
	for (bool any = true; any;)
	{
		any = false;
		for (u32 r = 0; r < f.nrpo; r++)
		{
			const u32 b = f.rpo[r];
			lby x = in[b];
			for (u32 k = E.i0[b]; k < E.i0[b + 1]; k++)
			{
				L0[k] = x;
				for (u32 g = E.it[k].g0; E.it[k].at != NOV && g < E.it[k].g1; g++)
					moved(x, g);
				if (E.it[k].call)
					for (u32 s = 0; s < S_CR; s++)
						if (writes(eff_of(E.it[k].call), s))
							x.s[s] = BY_CALL | k;
				L1[k] = x;
			}
			for (u32 e = 0; e < 2; e++)
			{
				const u32 t = f.b[b].succ[e];
				if (t == NIR_NOBLK)
					continue;
				lby y = on[t] ? in[t] : x;
				for (u32 s = 0; s < S_CR && on[t]; s++)
					if (in[t].s[s] != x.s[s])
					{
						u32 u = 0;
						while (in[t].s[u] != in[t].s[s] || x.s[u] != x.s[s])
							u++;
						y.s[s] = BY_WAY | t << 8 | u;
					}
				any |= !on[t] || memcmp(&y, &in[t], sizeof(y)) != 0;
				in[t] = y;
				on[t] = 1;
			}
		}
	}
}
//the slots read behind pc in the copy fn , by its guest insns (one that isn't there says nothing : all) . no more than its own maps have
static void vary_by(const aot_prog& p, u32 fn)
{
	const aot_fn& a = p.fn[fn];
	static avec<gset> in, own;//own : read by its insns , not by a call only (sibling_private)
	in.n = own.n = 0;
	for (u32 b = 0; b < a.nb; b++)
		av_add(in) = av_add(own) = { ss_none(), 0, 0 };
	for (bool any = true, end = false; any || !end;)
	{
		end = !any;
		any = false;
		for (u32 b = a.nb; b-- > 0;)
		{
			const aot_blk& k = p.blk[a.b0 + b];
			if (k.fl & AB_DEAD)
				continue;
			gset x = { ss_none(), 0, 0 }, o = x;
			const auto to = [&](u32 t, bool end = false) {
				g_or(x, t == AOT_NONE ? g_all : in[t]);
				if (t != AOT_NONE || !end || !aot_no_fall(k))
					g_or(o, t == AOT_NONE ? g_all : own[t]);
			};
			if (k.site != AOT_NONE)
			{
				const aot_site& s = p.site[k.site];
				aot_seff e;
				const bool kn = aot_site_eff(p, s, &e), tail = s.kind == LE_TAIL || s.kind == LE_ITAIL;
				if (tail)
					g_add(x, a.sum.live_out), g_add(o, a.sum.own_out);
				else if (!(k.fl & AB_NORET))
				{
					to(k.fall, true);
					//(what the call leaves and only later calls would read)
					sset q = aot_site_priv(p, s, e);
					ss_andn(q, o.s);
					g_del(x, q);
				}
				const auto at = [&](const gset& w) {
					for (u32 i = 0; i < vary.pc.n && end; i++)
						if (vary.pc[i] == k.pc + 4 * k.ng && !tail && !(k.fl & AB_NORET))
							g_and(vary.said[i], w);
				};
				at(x);
				g_del(x, e.def);
				ss_or(e.in, aot_site_carry(p, s));
				if (kn)
					g_add(x, e.in);
				else
					x = g_all;
				g_del(o, e.def);
				if (tail)
					g_add(o, e.own);
				if (s.cond && !(k.fl & AB_YES))
					to(k.fall, true);
			}
			else if (k.fl & AB_NO)
				to(k.fall, true);
			else
			{
				if (k.fl & AB_RET)
					g_add(x, a.sum.live_out), g_add(o, a.sum.own_out);
				if (k.fl & AB_LEAVE)
					x = g_all;
				if ((k.fl & AB_LEAVE) && !aot_no_reader(decode(g_fetch32(k.pc + 4 * k.ng - 4))))
					o = g_all;
				if (k.jt != AOT_NONE)
					for (u32 j = 0; j < p.jt[k.jt].nt; j++)
						to(p.tgt[p.jt[k.jt].t0 + j]);
				if (k.taken != AOT_NONE)
					to(k.taken);
				if (k.fall != AOT_NONE && !(k.fl & AB_YES))
					to(k.fall, true);
			}
			for (u32 pc = k.pc + 4 * k.ng; (pc -= 4) >= k.pc;)
			{
				const u32 w = g_fetch32(pc), op = decode(w);
				if (op >= GOP_INVALID)
					x = g_all;
				else
					g_insn(x, op, w, &o);
				for (u32 i = 0; i < vary.pc.n && end; i++)
					if (vary.pc[i] == pc)
						g_and(vary.said[i], x);
			}
			any |= !g_eq(in[b], x) || !g_eq(own[b], o);
			in[b] = x;
			own[b] = o;
		}
		any &= !end;
	}
}
//what the ways in of the function may go by
static void vary_begin()
{
	const aot_prog* const p = aot_cur.p;
	if (p && p->fn[aot_cur.fn].var)
		return;
	vary.p = p;
	vary.fn = p ? aot_cur.fn : 0;
	vary.pc.n = vary.said.n = 0;
	const aot_fn* const a = p ? &p->fn[aot_cur.fn] : 0;
	for (u32 q = 0; q < E.npt && a && a->nv > 1; q++)
		if (std::find(vary.pc.p, vary.pc.p + vary.pc.n, E.pt[q].gpc) == vary.pc.p + vary.pc.n)
			av_add(vary.pc) = E.pt[q].gpc, av_add(vary.said) = g_all;
	for (u32 v = 0; v < (vary.pc.n ? a->nv : 0u); v++)
		if (const aot_variant& c = p->var[a->v0 + v]; c.at != aot_cur.fn && !c.none)
			vary_by(*p, c.at);
}
//.. and what they take : who is left in a variant has it there
static void vary_end()
{
	if (!vary.pc.n)
		return;
	u32 n = 0;
	for (u32 i = 0; i < vary.ask.n; i++)
		if (vary.ask[i].fn != vary.fn)
			vary.ask[n++] = vary.ask[i];
	vary.ask.n = n;
	for (u32 q = 0; q < E.npt; q++)
		if (!E.pt[q].why)
			av_add(vary.ask) = { vary.fn, E.pt[q].gpc, g_ask(q) };
}
static bool vary_ok(u32 pc, u32 s)
{
	for (u32 i = 0; i < vary.pc.n; i++)
		if (vary.pc[i] == pc)
			return ss_has(vary.said[i].s, s) && (s < S_CR || s >= S_CR + 8 || !(~vary.said[i].c & 0xF0000000u >> (4 * (s - S_CR))));
	return true;
}
//---- what is said not to be read ---- the callers of a function leave what its sum.in hasn't , a function what its live_out hasn't , as
//it happens to be : both are worked out again here from the finished rows , by who is read in this file . and why what a callee only
//keeps , or the floats of a call w/o any , isn't read at a call
static const aot_site* site_at(u32 g, u32* fn)
{
	const aot_prog& p = *aot_cur.p;
	*fn = aot_cur.nin ? aot_in_of(g).fn : aot_cur.fn;
	const aot_fn& f = p.fn[*fn];
	for (u32 k = 0; k < f.ns; k++)
		if (p.site[f.s0 + k].pc == E.f->g[g].gpc)
			return &p.site[f.s0 + k];
	return 0;
}
static const aot_blk* blk_at(u32 fn, u32 pc, u32* at)
{
	const aot_fn& f = aot_cur.p->fn[fn];
	for (*at = 0; *at < f.nb; ++*at)
		if (const aot_blk& k = aot_cur.p->blk[f.b0 + *at]; pc - k.pc < 4u * k.ng)
			return &k;
	return 0;
}
enum
{
	WG_BACK = 1,//it returns
	WG_GONE = 2//somebody else may go on
};
static avec<u32> deep;//the functions being looked at
//where block b of fn , its last insn first , leads
static u32 way_on(u32 fn, u32 b0, bool entry)
{
	const aot_prog& p = *aot_cur.p;
	const aot_fn& f = p.fn[fn];
	u8* on = (u8*)calloc(f.nb + 1, 1);
	u32* st = (u32*)malloc((f.nb + 1) * 4);
	verify(on && st);
	u32 n = 0, r = 0;
	st[n++] = b0;
	on[b0] = 1;
	while (n)
	{
		const aot_blk& k = p.blk[f.b0 + st[--n]];
		const auto to = [&](u32 t) {
			if (t == AOT_NONE)
				r |= WG_GONE;
			else if (!on[t])
				on[t] = 1, st[n++] = t;
		};
		const u32 pc = k.pc + 4 * k.ng - 4, w = g_fetch32(pc), op = decode(w);
		const bool br = op == GOP_bx || op == GOP_bcx || op == GOP_bclrx || op == GOP_bcctrx, may = br && op != GOP_bx && (w >> 21 & 20) != 20;
		if (k.fl & AB_NO)
			to(k.fall);
		else if (k.site != AOT_NONE)
		{
			const aot_site& s = p.site[k.site];
			bool back = !s.all || !s.nt, gone = false;
			//(a jump : who called this one is asked)
			if (s.kind == LE_TAIL || s.kind == LE_ITAIL)
			{
				r |= WG_BACK;
				if (s.cond && !(k.fl & AB_YES))
					to(k.fall);
				continue;
			}
			for (u32 t = 0; t < s.nt; t++)
			{
				const u32 c = p.tgt[s.t0 + t];
				const aot_cfn* const q = aot_config_fn(*p.cfg, p.fn[c].pc);
				const bool no = (p.fn[c].fl & AFN_NORET) || (q && (q->fl & ACF_NORET));
				back |= !no;
				if (!no)
					continue;
				//(one the config says it of : nobody knows where it goes . in a circle : neither)
				const bool seen = std::find(deep.p, deep.p + deep.n, c) != deep.p + deep.n;
				if (seen || deep.n > 32 || !p.fn[c].nb || (p.fn[c].fl & AFN_CTXSW) || (q && (q->fl & (ACF_NORET | ACF_GIVEN | ACF_CTXSW | ACF_CARRY))))
					gone = true;
				else
				{
					av_add(deep) = c;
					gone |= way_on(c, 0, true) != 0;
					deep.n--;
				}
			}
			r |= gone ? WG_GONE : 0;
			if (back)
				to(k.fall);
			if (s.cond && !(k.fl & AB_YES))
				to(k.fall);
		}
		else if (k.jt != AOT_NONE)
		{
			r |= p.jt[k.jt].all ? 0 : WG_GONE;
			for (u32 j = 0; j < p.jt[k.jt].nt; j++)
				to(p.tgt[p.jt[k.jt].t0 + j]);
			if (may && !(k.fl & AB_YES))
				to(k.fall);
		}
		else
		{
			if (op == GOP_bclrx && !(w & 1))
				r |= k.fl & AB_LEAVE ? WG_BACK | WG_GONE : WG_BACK;
			else if (br && !(w & 1))
				to(k.taken);
			else if ((k.fl & AB_LEAVE) || aot_no_reader(op))
				r |= WG_GONE;
			if ((!br || (w & 1) || may) && !(k.fl & AB_YES))
				to(k.fall);
		}
	}
	free(on);
	free(st);
	return r;
}
//may fn run w/ the registers of somebody who was interrupted ? not if the program's start alone leads to it : up , by who calls it or
//one of its copies , to functions nobody else gets to
static bool a_guest_of(u32 fn)
{
	const aot_prog& p = *aot_cur.p;
	const auto same = [&](u32 a, u32 b) { return p.fn[a].pc == p.fn[b].pc; };
	static avec<u32> up;
	up.n = 0;
	av_add(up) = fn;
	for (u32 i = 0; i < up.n; i++)
	{
		const u32 pc = p.fn[up[i]].pc;
		bool any = pc == p.entry;
		for (u32 k = 0; k < p.fn.n; k++)
			if (p.fn[k].pc == pc && ((p.fn[k].fl & AFN_TAKEN) || (pc != p.entry && !(p.fn[k].fl & AFN_CALLERS))))
				return true;
		for (u32 k = 0; k < p.site.n; k++)
			for (u32 t = 0; t < p.site[k].nt; t++)
				if (same(p.tgt[p.site[k].t0 + t], up[i]))
				{
					any = true;
					if (std::none_of(up.p, up.p + up.n, [&](u32 x) { return same(x, p.site[k].fn); }))
						av_add(up) = p.site[k].fn;
				}
		if (!any)
			return true;
	}
	return !(p.cfg->assume & AA_CODE_COMPLETE);
}
//the blocks of fn that are run if cr1.eq is 0 when it is called
static void no_floats(u32 fn, avec<u8>& on)
{
	const aot_prog& p = *aot_cur.p;
	const aot_fn& f = p.fn[fn];
	on.n = 0;
	for (u32 b = 0; b < f.nb; b++)
		av_add(on) = !b;//1 : w/ the bit as it was , 2 : w/ another
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = 0; b < f.nb; b++)
			for (u32 st = on[b]; st; st &= st - 1)
			{
				const aot_blk& k = p.blk[f.b0 + b];
				bool was = (st & (0 - st)) == 1, yes = true, no = true;
				u32 w = 0;
				for (u32 i = 0; i < k.ng; i++)
				{
					w = g_fetch32(k.pc + 4 * i);
					const u32 op = decode(w);
					if (i + 1u == k.ng && was && op == GOP_bcx && (w >> 21 & 20) == 4 && (w >> 16 & 31) == 6 && !(w & 1))
						yes = !(w >> 24 & 1), no = !yes;
					was &= op < GOP_INVALID && !aot_no_reader(op) && !(ud(op, w).def.crbits >> 25 & 1);
				}
				was &= k.site == AOT_NONE;
				const auto to = [&](u32 t) {
					if (const u32 m = was ? 1 : 2; t != AOT_NONE && !(on[t] & m))
						on[t] |= (u8)m, ch = true;
				};
				if (yes)
					to(k.taken);
				if (no)
					to(k.fall);
				for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
					to(p.tgt[p.jt[k.jt].t0 + j]);
			}
	}
}
//the call at guest insn g , e : what its row says it reads
static void call_said(u32 id, u32 g, const ir_eff& e)
{
	u32 fn, b;
	const aot_prog& p = *aot_cur.p;
	const aot_site* const s = site_at(g, &fn);
	if (!s || aot_hle_at(p, *s))
		return;
	E.id = id;
	const aot_blk* const k = blk_at(fn, s->pc, &b);
	//who it calls saved a context it comes back by : then it is no end , and nothing is known behind it
	for (u32 t = 0; t < s->nt; t++)
	{
		const u32 c = p.tgt[s->t0 + t];
		const aot_cfn* const q = aot_config_fn(*p.cfg, p.fn[c].pc);
		if (q && (q->fl & (ACF_NORET | ACF_ONCE)))
			continue;
		if (const u32 x = e.fl & EF_NORET ? aot_again_by(p, c) : 0)
			bad("%08X doesn't return , but it comes back by what it keeps at %08X", p.fn[c].pc, x);
		if (const u32 x = (e.fl & (EF_NORET | EF_UNK)) || (p.fn[c].fl & AFN_CTXSW) ? 0 : aot_twice_by(p, c))
			bad("%08X comes back once more by what it keeps at %08X", p.fn[c].pc, x);
	}
	//this one is such , and doesn't get back from here by itself : all there is may be wanted by who called it
	const aot_cfn* const me = aot_config_fn(*p.cfg, p.fn[fn].pc);
	if (k && !(k->fl & AB_BACK) && p.fn[fn].pc != p.entry && !(me && (me->fl & (ACF_NORET | ACF_ONCE))) && aot_again_by(p, fn))
		for (u32 t = 0; t < s->nt; t++)
			if (const aot_sum& m = p.fn[p.tgt[s->t0 + t]].sum; m.ok)
				for (u32 i = 0; i < S_CR; i++)
					if (ss_has(m.out, i) && !ss_has(m.live_out, i))
						bad("%08X keeps its caller's registers , %08X isn't told", p.fn[fn].pc, p.fn[p.tgt[s->t0 + t]].pc), i = S_CR;
	sset keep = ss_none(), fl = ss_none();
	//(.. said to be read : the row may have more , what goes over in a register)
	aot_seff y;
	sset said = e.in, in = e.in;
	const bool kn = aot_site_eff(p, *s, &y);
	if (e.fl & EF_UNK)
	{
		//(.. or less : one that saves for somebody changes who knows what , its row has no list . what goes by then is what the analysis has)
		if (!kn)
			return;
		said = in = y.in;
		ss_or(in, aot_site_carry(p, *s));
	}
	else if (kn)
		for (u32 i = 0; i < 2; i++)
			said.m[i] &= y.in.m[i];
	for (u32 t = 0; t < s->nt; t++)
	{
		const aot_fn& c = p.fn[p.tgt[s->t0 + t]];
		const aot_cfn* const q = aot_config_fn(*p.cfg, c.pc);
		if (q && (q->fl & ACF_GIVEN))
			continue;
		ss_or(keep, c.fa.carry);
		sset x = c.sum.in;
		ss_andn(x, said);
		ss_or(fl, x);
	}
	if (!s->all && (p.cfg->assume & AA_OBSERVED))
		ss_or(keep, p.obs_carry);
	ss_andn(keep, in);
	if (ss_any(keep) && k)
	{
		deep.n = 0;
		av_add(deep) = fn;
		if (const u32 w = way_on(fn, b, false); !(w & WG_BACK) && (w || a_guest_of(fn)))
			bad("what is only kept in %08X may be somebody else's , the callers don't have it", s->pc);
	}
	if (!ss_any(fl) || (e.fl & EF_UNK))
		return;
	//(the bit's last writer in front of the call)
	u32 j = g;
	bool none = false;
	while (j-- > 0 && E.f->g[j].gpc == E.f->g[j + 1].gpc - 4 && k && E.f->g[j].gpc >= k->pc)
		if (const u32 w = E.f->g[j].word, op = E.f->g[j].gop; op >= GOP_INVALID || (ud(op, w).def.crbits >> 25 & 1))
		{
			none = (op == GOP_crxor || op == GOP_crandc) && (w >> 16 & 31) == (w >> 11 & 31);
			break;
		}
	if (!none)
		bad("the call at %08X doesn't say that it passes no floats", s->pc);
}
static void g_fix(gset& a)//the cr's fields by the bits
{
	for (u32 k = 0; k < 8; k++)
		a.c >> (28 - 4 * k) & 15 ? ss_add(a.s, S_CR + k) : ss_del(a.s, S_CR + k);
}
//f14-f31 (abi_fprs) by register : what fn stores in its frame first (saves) , else what its insns write and it neither keeps nor was given
static u32 own_fprs(u32 fn, bool saves)
{
	const aot_prog& p = *aot_cur.p;
	const aot_fn& f = p.fn[fn];
	const aot_cfn* const q = aot_config_fn(*p.cfg, f.pc);
	u32 sv = 0, ld = 0, wr = 0, far = 0, rd = 0;
	for (u32 i = 0; i < f.fa.nv; i++)
		if (const aot_save& v = p.sv[f.fa.v0 + i]; v.k == ASK_PS0 || v.k == ASK_PS)
			(v.fl & ASV_LD ? ld : sv) |= 1u << v.r;
	if (saves)
		return sv & 0xFFFFC000;
	if (!(p.cfg->assume & AA_ABI_FPRS) || !f.fa.ok || f.fa.keeps || (f.fl & (AFN_CTXSW | AFN_HELPER)) || (q && (q->fl & (ACF_GIVEN | ACF_CARRY | ACF_CTXSW))))
		return 0;
	for (u32 b = 0; b < f.nb; b++)
		for (u32 pc = p.blk[f.b0 + b].pc, n = p.blk[f.b0 + b].ng; n--; pc += 4)
		{
			const u32 w = g_fetch32(pc), op = decode(w), d = 1u << (w >> 21 & 31);
			if (op >= GOP_INVALID)
				return 0;
			const defuse y = ud(op, w);
			rd |= y.use.fps0 | y.use.fps1;
			//lfd lfdu lfdx lfdux , by any register
			if (w >> 26 == 50 || w >> 26 == 51 || (w >> 26 == 31 && ((w >> 1 & 0x3FF) == 599 || (w >> 1 & 0x3FF) == 631)))
				far |= d;
			switch (w >> 26)
			{
			case 48://lfs lfsu lfd lfdu , psq_l psq_lu
			case 49:
			case 50:
			case 51:
			case 56:
			case 57:
				((w >> 16 & 31) == 1 || (w >> 16 & 31) == 11 ? ld : wr) |= d;
				break;
			case 4:
			case 31:
			case 59:
			case 63:
				//(the compares , mtfsf and the like have no fD)
				if ((y.def.fps0 | y.def.fps1) & d)
					((desc(op).flags & F_LOAD) && ((w >> 16 & 31) == 1 || (w >> 16 & 31) == 11) ? ld : wr) |= d;
				break;
			}
		}
	for (u32 r = 14; r < 32; r++)
		for (u32 h = S_PS0; h <= S_PS1; h += S_PS1 - S_PS0)
			if (ss_has(f.fa.in, h + r) || ss_has(f.fa.carry, h + r))
				ld |= 1u << r;
	//(what it doesn't look at itself was somebody's that it gives back)
	return wr & ~(ld | sv | (far & ~rd)) & 0xFFFFC000;
}
//r3 r4 f1 that are still there behind s , if who it calls writes registers its caller keeps and doesn't bring them back : he is given his
static u32 res_past(const aot_site& s)
{
	const aot_prog& p = *aot_cur.p;
	u32 r = 0;
	for (u32 t = 0; t < s.nt && !aot_hle_at(p, s); t++)
	{
		const aot_fn& c = p.fn[p.tgt[s.t0 + t]];
		bool g = (c.fl & AFN_HELPER) != 0;
		for (u32 k = 14; k < 32; k++)
			g |= (ss_has(c.fa.def, S_GPR + k) && !ss_has(c.fa.pres, S_GPR + k)) || (ss_has(c.fa.def, S_PS0 + k) && !ss_has(c.fa.pres, S_PS0 + k));
		r |= g ? r_of(c.fa.pres) : 0;
	}
	return r;
}
//r3 r4 f1 (result_last) , kRes's bits : fn has written it , or one it called , and returns w/o another call (but one that gives registers back) . forward : what there is so far
static u32 own_res(u32 fn)
{
	const aot_prog& p = *aot_cur.p;
	const aot_fn& f = p.fn[fn];
	static avec<u8> at;
	at.n = 0;
	for (u32 b = 0; b < f.nb; b++)
		av_add(at) = 0;
	u32 r = 0;
	for (bool ch = true; ch;)
	{
		ch = false;
		for (u32 b = 0; b < f.nb; b++)
		{
			const aot_blk& k = p.blk[f.b0 + b];
			u32 x = at[b];
			if (k.fl & AB_DEAD)
				continue;
			for (u32 i = 0; i < k.ng; i++)
			{
				const u32 w = g_fetch32(k.pc + 4 * i), op = decode(w);
				if (op >= GOP_INVALID)
					return 15;
				sset s = ss_none();
				slots(ud(op, w).def, false, [&](u32 t) { ss_add(s, t); });
				x |= r_of(s);
			}
			const auto to = [&](u32 t, u32 v) {
				if (t != AOT_NONE && (v & ~at[t]))
					at[t] |= (u8)v, ch = true;
			};
			if (k.site != AOT_NONE)
			{
				const aot_site& s = p.site[k.site];
				u32 y = s.all && s.nt ? 0 : 15;
				for (u32 t = 0; t < s.nt; t++)
				{
					const aot_fn& c = p.fn[p.tgt[s.t0 + t]];
					y |= c.fa.ok && !(c.fl & AFN_CTXSW) ? r_of(c.sum.made) : 15;
				}
				y |= x & res_past(s);
				if (s.cond)
					to(k.fall, x);
				if (s.kind == LE_TAIL || s.kind == LE_ITAIL)
					r |= y;
				else
					to(k.fall, y);
				r |= k.fl & AB_LEAVE ? y : 0;
				continue;
			}
			if (k.fl & (AB_RET | AB_LEAVE))
				r |= x;
			to(k.taken, x);
			to(k.fall, x);
			for (u32 j = 0; k.jt != AOT_NONE && j < p.jt[k.jt].nt; j++)
				to(p.tgt[p.jt[k.jt].t0 + j], x);
		}
	}
	return r;
}
//what c leaves for nobody though it is said to be read by somebody , if it isn't by an insn
static sset nobodys(u32 c)
{
	const aot_prog& p = *aot_cur.p;
	sset s = ss_none();
	const u32 m = own_fprs(c, false);
	for (u32 r = 14; r < 32; r++)
		if (m >> r & 1)
			ss_add(s, S_PS0 + r), ss_add(s, S_PS1 + r);
	if (p.cfg->assume & AA_RESULT_LAST)
		for (u32 k = 0; k < 4; k++)
			if (!ss_has(p.fn[c].sum.made, kRes[k]))
				ss_add(s, kRes[k]);
	return s;
}
//live at a head : who is wanted , by the function's own insns or those it goes back to (sibling_private) ; what the function itself
//reads , who just goes through to its callers isn't , of that by its insns
struct wset
{
	gset x, o, r, q;
};
static void w_or(wset& a, const wset& b)
{
	g_or(a.x, b.x);
	g_or(a.o, b.o);
	g_or(a.r, b.r);
	g_or(a.q, b.q);
}
static void w_del(wset& a, const sset& s)
{
	g_del(a.x, s);
	g_del(a.o, s);
	g_del(a.r, s);
	g_del(a.q, s);
}
//nofp : if it is given no floats
static void unsaid(bool nofp)
{
	const nfn& f = *E.f;
	const aot_prog& p = *aot_cur.p;
	const aot_fn& me = p.fn[aot_cur.fn];
	static const gset none = { ss_none(), 0, 0 };
	static wset lo[NIR_MAXB];
	static avec<wset> at;//by item
	static avec<u8> on;
	at.n = 0;
	for (u32 k = 0; k < E.it.n; k++)
		av_add(at) = { none, none, none, none };
	for (u32 b = 0; b < f.nb; b++)
		lo[b] = { none, none, none, none };
	if (nofp)
		no_floats(aot_cur.fn, on);
	//the guest's insn t begins with , NOV : not clear
	const auto begins = [&](u32 t) {
		for (u32 n = 0; n < 8 && t != NIR_NOBLK; n++)
		{
			for (u32 j = E.i0[t]; j < E.i0[t + 1]; j++)
				if (const item& k = E.it[j]; k.call || k.at != NOV)
					return k.at != NOV && !aot_inlined(k.g0) ? f.g[k.g0].gpc : NOV;//(a call in it is behind them)
			if (f.b[t].succ[1] != NIR_NOBLK)
				return NOV;
			t = f.b[t].succ[0];
		}
		return NOV;
	};
	//item k ends in a branch that cr1.eq decides : where it goes , where it doesn't
	const auto decided = [&](u32 k, u32* to, u32* no) {
		const item& t = E.it[k];
		if (!nofp || t.at == NOV || t.call || aot_inlined(t.g0))
			return false;
		u32 x;
		const u32 pc = f.g[t.g1 - 1].gpc;
		const aot_blk* const q = blk_at(aot_cur.fn, pc, &x);
		if (!q || on[x] != 1 || pc != q->pc + 4 * q->ng - 4 || q->taken == AOT_NONE || q->fall == AOT_NONE || q->site != AOT_NONE)
			return false;
		const u32 w = g_fetch32(pc);
		if (decode(w) != GOP_bcx || (w & 1) || (w >> 21 & 20) != 4 || (w >> 16 & 31) != 6)
			return false;
		for (u32 i = 0; i + 1u < q->ng; i++)
			if (const u32 v = g_fetch32(q->pc + 4 * i), op = decode(v); op >= GOP_INVALID || aot_no_reader(op) || (ud(op, v).def.crbits >> 25 & 1))
				return false;
		const bool yes = !(w >> 24 & 1);
		*to = p.blk[me.b0 + (yes ? q->taken : q->fall)].pc;
		*no = p.blk[me.b0 + (yes ? q->fall : q->taken)].pc;
		return *to != *no;
	};
	const auto guest_item = [&](u32 k) { return E.it[k].at != NOV || E.it[k].call; };
	//.. and that is b's end : its way e isn't taken (both have to be clear)
	const auto not_gone = [&](u32 b, u32 e) {
		u32 k = E.i0[b + 1], to, no;
		while (k > E.i0[b] && !guest_item(k - 1))
			k--;
		return k > E.i0[b] && decided(k - 1, &to, &no) && begins(f.b[b].succ[e]) == no && begins(f.b[b].succ[1 - e]) == to;
	};
	//.. and what comes next in its block is where it doesn't go (a loop for each way of it)
	const auto cut = [&](u32 b, u32 k) {
		u32 n = k + 1, to, no;
		while (n < E.i0[b + 1] && !guest_item(n))
			n++;
		return n < E.i0[b + 1] && decided(k, &to, &no) && E.it[n].at != NOV && !aot_inlined(E.it[n].g0) && f.g[E.it[n].g0].gpc == no;
	};
	//who it goes back to , by insns . of r3 r4 f1 what it makes : up to the last call
	const auto callers = [&](gset& o) {
		g_add(o, me.sum.own_out);
		if (!(p.cfg->assume & AA_RESULT_LAST))
			return;
		const u32 r = r_of(me.sum.own_out) & r_of(me.sum.made);
		for (u32 k = 0; k < 4; k++)
			if (r >> k & 1)
				ss_del(o.s, kRes[k]);
		o.r |= r;
	};
	//behind a call of s : not what only later calls read
	const auto priv = [&](wset& z, const aot_site& s, const aot_seff& e) {
		sset a = aot_site_priv(p, s, e), b = a;
		for (u32 k = 0; k < 4; k++)
		{
			if (z.o.r >> k & 1)
				ss_del(a, kRes[k]);
			if (z.q.r >> k & 1)
				ss_del(b, kRes[k]);
		}
		ss_andn(a, z.o.s);
		ss_andn(b, z.q.s);
		g_del(z.x, a);
		g_del(z.r, b);
	};
	//r3 r4 f1 in front of a call that reads in
	//(behind one that gives registers back , past : still who wanted it there)
	const auto next = [&](wset& z, const sset& in, u32 past) {
		const u32 r = r_of(in), on = p.cfg->assume & AA_RESULT_LAST ? 15 : 0;
		z.o.r = on & (r | (z.o.r & past));
		z.q.r = on & (r | (z.q.r & past));
	};
	//the saves of the n bytes of insns at pc , for guest insn g's function (was : behind them) : what one stores is read if it is given
	//back and read then . that isn't the function's
	const auto saved = [&](wset& z, const wset& was, u32 g, u32 pc, u32 n) {
		const aot_fn& c = p.fn[aot_cur.nin ? aot_in_of(g).fn : aot_cur.fn];
		for (u32 i = 0; i < c.fa.nv; i++)
			if (const aot_save& v = p.sv[c.fa.v0 + i]; v.pc - pc < n && (v.fl & (ASV_LD | ASV_PURE)) == ASV_PURE && v.r < 32)
				for (u32 l = 0; l < 2; l++)
					if (const u32 s = v.k == ASK_REG ? S_GPR + v.r : (l ? S_PS1 : S_PS0) + v.r; !l || v.k == ASK_PS)
					{
						const auto not_by = [&](gset& a, const gset& b) {
							if (!ss_has(b.s, s))
								ss_del(a.s, s);
						};
						not_by(z.r, was.r);
						not_by(z.q, was.q);
						if (!(v.fl & ASV_NEED))
							not_by(z.x, was.x), not_by(z.o, was.o);
					}
	};
	const auto insn = [&](wset& z, u32 g) {
		const u32 op = f.g[g].gop, w = f.g[g].word;
		if (op >= GOP_INVALID)
		{
			z = { g_all, g_all, g_all, g_all };
			return;
		}
		//(a nop , as what is in the place of a save that went : r0 is nobody's there)
		if (w == 0x60000000)
			return;
		if (hle_at(g, 0))
		{
			u32 fn;
			aot_seff q;
			q.in = ss_all();
			const aot_site* const s = site_at(g, &fn);
			if (s && aot_site_eff(p, *s, &q))
				priv(z, *s, q);
			g_back(z.x, g), g_back(z.o, g), g_back(z.r, g), g_back(z.q, g);
			next(z, q.in, s ? res_past(*s) : 0);
			return;
		}
		const wset was = z;
		gset y = was.x;
		//(a handler is nobody's own reader . a function that is part of this one is a call as any other)
		if (aot_inlined(g))
		{
			//(what it writes is written , its caller sees it . not what it , or one it is in itself , gives back)
			sset keep = ss_none();
			for (const aot_in* y = &aot_in_of(g); y->up != AOT_NONE; y = &aot_cur.in[y->up])
				ss_or(keep, p.fn[y->fn].fa.pres);
			defuse d = ud(op, w);
			if (d.fpx0 && !(p.mtag & MT_FPX0))
				d.def.fps0 = d.def.fps1 = 0;
			sset r = ss_none();
			slots(d.def, true, [&](u32 s) { ss_add(r, s); });
			ss_andn(r, keep);
			g_del(z.o, r);
			g_del(z.q, r);
			//(nor is one of its insns , but it may be given them by the call before)
			gset u = none;
			g_insn(y, op, w, &u);
			y = was.x;
			if (p.cfg->assume & AA_RESULT_LAST)
				z.o.r |= r_of(u.s), z.q.r |= r_of(u.s);
		}
		else if (!aot_no_reader(op))
			g_insn(y, op, w, &z.o), y = was.x, g_insn(y, op, w, &z.q), y = was.x;
		g_insn(z.x, op, w);
		g_insn(y, op, w, &z.r);
		if (!(desc(op).flags & F_STORE))
			return;
		saved(z, was, g, f.g[g].gpc, 4);
	};
	const auto to = [&](u32 pc) {
		wset x = { none, none, none, none };
		bool any = false;
		for (u32 k = 0; k < E.it.n; k++)
			if (E.it[k].at != NOV && f.g[E.it[k].g0].gpc == pc)
				w_or(x, at[k]), any = true;
		return any ? x : wset{ g_all, g_all, g_all, g_all };
	};
	//a way out for good
	const auto out = [&](u32 id) {
		const u32 g = f.gidx[id];
		u32 b;
		const aot_blk* const k = g < f.ng ? blk_at(aot_cur.nin ? aot_in_of(g).fn : aot_cur.fn, f.g[g].gpc, &b) : 0;
		if (no_way(id))
			return wset{ none, none, none, none };
		//(a return that isn't said to be one , w/o lr_paired , but is : who called reads what is read there)
		if (k && (k->fl & AB_RET) && (me.fl & AFN_LR) && f.n[id].op != OP_h_exit && !aot_inlined(g) && f.g[g].gpc == k->pc + 4 * k->ng - 4)
		{
			wset q = { none, none, none, none };
			g_add(q.x, me.sum.live_out);
			callers(q.o);
			return q;
		}
		wset z = f.n[id].op == OP_h_exit ? to(f.aux[id]) : wset{ g_all, g_all, g_all, g_all };
		//(.. nor is there anybody of its own behind it)
		if (k && g_eq(z.o, g_all) && (k->fall == AOT_NONE ? aot_no_fall(*k) : aot_no_reader(f.g[g].gop)))
			z.o = z.q = none;
		return z;
	};
	//what its insns read there , r3 r4 f1 for the next call or who called too ; the registers that is asked for
	const auto mine_of = [&](const wset& z) {
		sset x = z.o.s;
		for (u32 k = 0; k < 4; k++)
			if (z.o.r >> k & 1)
				ss_add(x, kRes[k]);
		return x;
	};
	const auto asked_of = [&]() {
		sset x = ss_none();
		for (u32 k = 0; k < 4 && (p.cfg->assume & AA_RESULT_LAST); k++)
			ss_add(x, kRes[k]);
		for (u32 k = 14; k < 32 && (p.cfg->assume & AA_ABI_FPRS); k++)
			ss_add(x, S_PS0 + k), ss_add(x, S_PS1 + k);
		return x;
	};
	//behind a call -> in front of it
	const auto call = [&](wset& z, u32 id, bool tail, bool end) {
		const ir_eff& e = eff_of(id);
		const u32 g = f.gidx[id];
		u32 fn = 0;
		aot_seff q;
		const aot_site* const s = g < f.ng ? site_at(g, &fn) : 0;
		const bool kn = s && aot_site_eff(p, *s, &q);
		if ((e.fl & EF_NORET) && !tail)
			z = { none, none, none, none };
		const sset mine = mine_of(z), asked = asked_of();
		if (kn && (tail || !(e.fl & EF_NORET)))
			priv(z, *s, q);
		for (u32 t = 0; end && s && !nofp && t < s->nt && !aot_hle_at(p, *s); t++)
		{
			const u32 c = p.tgt[s->t0 + t];
			const aot_sum& m = p.fn[c].sum;
			E.id = id;
			char n[16];
			const sset nb = nobodys(c);
			for (u32 i = 0; i < S_GUEST_END && m.ok; i++)
				if (ss_has(z.x.s, i) && ss_has(m.out, i) && !ss_has(m.live_out, i) && (!ss_has(nb, i) || ss_has(mine, i)))
					bad("%s is read behind it , %08X isn't told", slot_name(i, n), p.fn[c].pc);
			//(.. nor that an insn does , not only a later call)
			const u32 sv = own_fprs(fn, true) & ~own_fprs(c, false);
			for (u32 i = 0; i < S_CR && m.ok; i++)
				if (ss_has(mine, i) && ss_has(z.x.s, i) && ss_has(asked, i) && ss_has(m.out, i) && !ss_has(m.own_out, i) && !(i >= S_PS0 && sv >> (i & 31) & 1))
					bad("%s is read behind it by an insn , %08X isn't told", slot_name(i, n), p.fn[c].pc);
		}
		//(whoever a pointer leads to goes by obs_out)
		const u32 ob = AA_OBSERVED | AA_CODE_COMPLETE;
		const aot_cfn* const cf = s ? aot_config_fn(*p.cfg, p.fn[fn].pc) : 0;
		if (end && s && !nofp && !s->all && (s->kind == LE_IND || s->kind == LE_ITAIL) && (p.cfg->assume & ob) == ob && !(p.cfg->assume & AA_UNKNOWN_ABI) && !(cf && (cf->fl & (ACF_GIVEN | ACF_CARRY))))
		{
			char n[16];
			E.id = id;
			for (u32 i = 0; i < S_GUEST_END; i++)
				if (ss_has(z.x.s, i) && !ss_has(p.obs_out, i))
					bad("%s is read behind it , nobody a pointer leads to is told", slot_name(i, n));
			for (u32 i = 0; i < S_CR; i++)
				if (ss_has(mine, i) && ss_has(asked, i) && !ss_has(p.obs_own, i))
					bad("%s is read behind it by an insn , nobody a pointer leads to is told", slot_name(i, n));
		}
		if (end && s)
			call_said(id, g, e);
		const bool unk = e.fl & EF_UNK;
		if (unk && !kn)
		{
			//(a call is nobody's own reader)
			z = tail ? wset{ g_all, g_all, g_all, g_all } : wset{ g_all, z.o, g_all, z.q };
			next(z, ss_all(), 0);
			return;
		}
		//(the row may know less than there is to know : w/o lr_paired nothing of one that may go back elsewhere . then all it doesn't write is in its in)
		w_del(z, unk ? q.def : e.def);
		gset in = none;
		const sset ca = kn ? aot_site_carry(p, *s) : ss_none();
		if (kn)
			ss_or(q.in, ca);
		//(a tail call's row has who called in it)
		const bool own = unk || (tail && kn);
		g_add(in, own ? q.in : e.in);
		//(only there because it is in a register : who is called doesn't read it)
		for (u32 t = 0; kn && s->nofp && t < s->nt; t++)
		{
			sset x = aot_conv_in(p, p.tgt[s->t0 + t]);
			for (u32 i = 0; i < 2; i++)
				x.m[i] &= p.fn[p.tgt[s->t0 + t]].fa.va.m[i];
			ss_andn(x, q.in);
			ss_andn(in.s, x);
		}
		//(what one of a pointer's only keeps goes by the site , call_said)
		in.c &= kn ? q.crb | cr_of(ca) : ~0u;
		g_fix(in);
		next(z, in.s, s ? res_past(*s) : 0);
		const wset was = z;
		g_or(z.x, in);
		g_or(z.r, in);
		if (!tail)
		{
			//(a helper's stores are its caller's saves)
			if (const aot_fn* const h = kn && s->nt == 1 && s->all ? &p.fn[p.tgt[s->t0]] : 0; h && (h->fl & AFN_HELPER))
				saved(z, was, g, h->pc, h->end - h->pc);
			return;
		}
		in = none;
		g_add(in, kn ? q.own : e.in);
		in.c &= kn ? q.crb : ~0u;
		g_fix(in);
		g_or(z.o, in);
		g_or(z.q, in);
	};
	//whose insns come first in a block , a function that is part of this one (aot_cur.in) . NOV : nobody's yet
	static u32 hd[NIR_MAXB];
	const auto in_of = [&](u32 g) { return aot_inlined(g) ? (u32)(&aot_in_of(g) - aot_cur.in) : 0u; };
	const auto whose = [&](u32 k) {
		const item& t = E.it[k];
		return t.at != NOV ? in_of(t.g0) : t.call ? in_of(f.gidx[t.call])
		                                          : NOV;
	};
	for (u32 b = 0; b < f.nb; b++)
	{
		hd[b] = NOV;
		for (u32 k = E.i0[b]; f.rpoi[b] != NIR_NOBLK && k < E.i0[b + 1] && hd[b] == NOV; k++)
			hd[b] = whose(k);
	}
	for (bool ch = aot_cur.nin > 1; ch;)
	{
		ch = false;
		for (u32 r = f.nrpo; r-- > 0;)
			for (u32 b = f.rpo[r], e = 0; e < 2 && hd[b] == NOV; e++)
				if (const u32 t = f.b[b].succ[e]; t != NIR_NOBLK && hd[t] != NOV)
					hd[b] = hd[t], ch = true;
	}
	//from who it goes on in , back into one that is part of it : a call that has come back , for sibling_private
	const auto back = [&](wset& z, u32 from, u32 to, bool end) {
		if (to == NOV || from == to)
			return;
		//(into one that is part of it : it hasn't come back)
		const auto around = [&](u32 v) {
			u32 u = from == NOV ? 0 : from;
			while (u && u != v)
				u = aot_cur.in[u].up;
			return u == v;
		};
		for (u32 v = to; v && !around(v); v = aot_cur.in[v].up)
		{
			const aot_fn& c = p.fn[aot_cur.in[aot_cur.in[v].up].fn];
			for (u32 k = 0; k < c.ns; k++)
				if (const aot_site& t = p.site[c.s0 + k]; t.pc == aot_cur.in[v].at)
				{
					aot_seff q;
					aot_site_eff(p, t, &q);
					//(no call that says it , but what it leaves and reads is known by the same)
					const aot_sum& m = p.fn[aot_cur.in[v].fn].sum;
					const sset mine = mine_of(z), asked = asked_of();
					char n[16];
					for (u32 i = 0; i < S_CR && end && !nofp && m.ok; i++)
						if (ss_has(mine, i) && ss_has(z.x.s, i) && ss_has(asked, i) && ss_has(m.out, i) && !ss_has(m.live_out, i))
							bad("%s is read behind %08X by an insn , it isn't told", slot_name(i, n), p.fn[aot_cur.in[v].fn].pc);
					priv(z, t, q);
					sset x = nobodys(aot_cur.in[v].fn);
					ss_andn(x, z.o.s);
					for (u32 i = 0; i < S_CR; i++)
						if (i < S_PS0 + 14 || (i >= S_PS1 && i < S_PS1 + 14))
							ss_del(x, i);
					g_del(z.x, x);
					g_del(z.r, x);
					next(z, ss_none(), res_past(t) | r_of(m.made));
				}
		}
	};
	for (bool any = true, end = false; any || !end;)
	{
		end = !any;
		any = false;
		for (u32 r = f.nrpo; r-- > 0;)
		{
			const u32 b = f.rpo[r], id = f.seq[blk_lim(f, b) - 1], op = f.n[id].op;
			u32 last = NOV;
			for (u32 k = E.i0[b + 1]; k-- > E.i0[b] && last == NOV;)
				last = E.it[k].call ? in_of(f.gidx[E.it[k].call]) : whose(k);
			wset z = { none, none, none, none };
			const bool tail = op == OP_a32_tail || op == OP_a32_taili;
			if (tail || op == OP_a32_fret || op == OP_h_ret)
				g_add(z.x, tail ? me.sum.live_out : eff_of(id).in), callers(z.o);
			if (tail)
				call(z, id, true, end);
			else if (op == OP_h_exit || op == OP_h_exit_npc || op == OP_h_exit_ind)
				z = out(id);
			for (u32 e = 0; e < 2; e++)
				if (const u32 t = f.b[b].succ[e]; t != NIR_NOBLK && !not_gone(b, e))
				{
					wset y = lo[t];
					back(y, hd[t] == NOV ? 0 : hd[t], last, end);
					w_or(z, y);
				}
			for (u32 k = E.i0[b + 1]; k-- > E.i0[b];)
			{
				if (const u32 c = E.it[k].call)
					call(z, c, false, end);
				if (nofp && cut(b, k))
					z = { none, none, none, none };
				if (E.it[k].at != NOV)
				{
					u32 x;
					const u32 g0 = E.it[k].g0;
					if (nofp && !aot_inlined(g0) && blk_at(aot_cur.fn, f.g[g0].gpc, &x) && !on[x])
						z = { none, none, none, none };
					else
					{
						back(z, last, whose(k), end);
						last = whose(k);
						for (u32 g = E.it[k].g1; g-- > g0;)
							insn(z, g);
					}
				}
				if (E.no[b])
					z = { none, none, none, none };
				any |= !g_eq(at[k].x, z.x) || !g_eq(at[k].o, z.o) || !g_eq(at[k].r, z.r) || !g_eq(at[k].q, z.q);
				at[k] = z;
			}
			any |= !g_eq(lo[b].x, z.x) || !g_eq(lo[b].o, z.o) || !g_eq(lo[b].r, z.r) || !g_eq(lo[b].q, z.q);
			lo[b] = z;
		}
		any &= !end;
	}
	const aot_cfn* const c = aot_config_fn(*p.cfg, me.pc);
	if (E.bad || !me.sum.ok || (c && (c->fl & ACF_GIVEN)))
		return;
	const gset& h = lo[f.rpo[0]].r;
	E.id = f.seq[0];
	char n[16];
	for (u32 i = 0; i < S_GUEST_END; i++)
		if (ss_has(h.s, i) && !ss_has(me.fa.carry, i) && (!ss_has(me.sum.in, i) || (nofp && ss_has(me.fa.va, i))))
			bad("%s is read , the callers aren't told%s", slot_name(i, n), nofp ? " (cr1.eq is 0)" : "");
	if (const u32 cr = h.c & ~me.fa.crb & ~cr_of(me.fa.carry))
		bad("the bits %08X of cr are read , the callers aren't told", cr);
	//(.. nor who calls through a pointer)
	if (nofp || !(p.cfg->assume & AA_OBSERVED) || (me.fl & AFN_CALLERS) || (me.pc == p.entry && !(me.fl & AFN_TAKEN)))
		return;
	for (u32 i = 0; i < S_GUEST_END; i++)
		if ((ss_has(me.fa.in, i) && !ss_has(p.obs_in, i)) || (ss_has(me.fa.carry, i) && !ss_has(p.obs_carry, i)))
			bad("%s is read , who calls through a pointer isn't told", slot_name(i, n));
	if (const u32 cr = me.fa.crb & cr_of(me.fa.in) & ~p.obs_crb)
		bad("the bits %08X of cr are read , who calls through a pointer isn't told", cr);
}
static void all_said()
{
	const aot_prog* const p = aot_cur.p;
	if (!p || !aot_cur.lines || aot_cur.fn >= p->fn.n || (aot_cur.nopass & ANP_SUMS) || !(p->cfg->assume & AA_CONTEXT_PRIVATE))
		return;
	//(the tests' own numbers : no facts of anybody)
	bool any = false;
	for (u32 i = 0; i < p->fn.n && !any; i++)
		any = p->fn[i].fa.ins;
	if (!any)
		return;
	if (!p->fn[aot_cur.fn].fa.ins)
		return bad("nobody has looked at what %08X reads", p->fn[aot_cur.fn].pc);
	const aot_fn& me = p->fn[aot_cur.fn];
	const aot_cfn* const c = aot_config_fn(*p->cfg, me.pc);
	if ((p->cfg->assume & AA_RESULT_LAST) && me.nb && me.fa.ok && !(me.fl & AFN_CTXSW) && !(c && (c->fl & ACF_GIVEN)))
		if (const u32 r = own_res(aot_cur.fn) & ~r_of(me.sum.made))
			return bad("it makes results (%X of r3 r4 f1) nobody is told of", r);
	fine = true;
	unsaid(false);
	if (!E.bad && ss_any(p->fn[aot_cur.fn].fa.va))
		unsaid(true);
	fine = false;
}
//---- what a way in makes of the context ---- a value by its name : what a slot has there , or is made of such
static struct
{
	an_pt* p;
	u32 g;//the guest insns before it are done
	const gset* w;//who somebody reads there
	bool bef;
	bool dead;//slots nobody reads too
	struct
	{
		u32 h, p;
	} ref[16];//a key's home and the pointer all of that home are made from
	u32 nref;
} I;
//a host pointer has no top bit of its address : v as key - pointer is right if both have it from one hptr . step down off ram's first
//word and the pointer in front of it lies on the other side of that bit . so the ones that go w/ a key are made of one of them , the
//highest , that is in ram if any is
static u32 ref_of(u32 h)
{
	for (u32 i = 0; i < I.nref; i++)
		if (I.ref[i].h == h)
			return I.ref[i].p;
	return NOV;
}
static void refs(const u32* x, u32 n)
{
	I.nref = 0;
	for (u32 i = 0; i < n; i++)
	{
		if (V(x[i]).op != V_KEY || ref_of(V(x[i]).a) != NOV || I.nref == 16)
			continue;
		u32 b = NOV, k, kb = 0;
		for (u32 j = 0; j < n; j++)
			if (V(x[j]).op == V_HP && home(V(x[j]).a) == V(x[i]).a)
				if (const u32 r = root(V(x[j]).a, &k); b == NOV || (r == root(V(b).a, &kb) && (s32)(k - kb) > 0))
					b = x[j];
		if (b != NOV)
			I.ref[I.nref++] = { V(x[i]).a, b };
	}
}
//the context has slot s right there , whoever is left there : somebody reads it , or (dead) it is up to date and all who may be left on
//the way say it (ban)
static bool there(u32 s)
{
	//(whatever is there would do for whoever reads that , not for another)
	if (V(asof(s, I.g)).op >= V_JUNK || !vary_ok(I.p->gpc, s))
		return false;
	if (ss_has(I.w->s, s) && (s < S_CR || s >= S_CR + 8 || !(~I.w->c & 0xF0000000u >> (4 * (s - S_CR)))))
		return true;
	return I.dead && !ss_has(ban.s, s) && E.cur[E.cx + s] == asof(s, I.g);
}
static u32 x_add(u32 op, u32 s, u32 s2, u32 a, u32 b, u32 k, u32 k2 = 0)
{
	if (a == ANX_NONE || b == ANX_NONE)
		return ANX_NONE;
	const an_exp e = { (u8)op, (u8)s, (u16)s2, (u16)a, (u16)b, k, k2 };
	for (u32 i = 0; i < I.p->x.n; i++)
		if (!memcmp(&I.p->x[i], &e, sizeof(e)))
			return i;
	if (I.p->x.n == 512)
		return ANX_NONE;
	av_add(I.p->x) = e;
	return I.p->x.n - 1;
}
static u32 x_plus(u32 a, u32 k)
{
	return !k || a == ANX_NONE ? a : I.p->x[a].op == ANX_ADD ? x_plus(I.p->x[a].a, I.p->x[a].k + k)
	                                                         : x_add(ANX_ADD, 0, 0, a, 0, k);
}
static u32 x_slot(u32 s)
{
	return x_add(ANX_SLOT, s, 0, 0, 0, 0);
}
//one register at a time does it : no other operand but a constant
static bool x_line(u32 e)
{
	const an_exp& x = I.p->x[e];
	return x.op == ANX_SLOT || x.op == ANX_K ? true : (x.op == ANX_ADD || x.op == ANX_HP || x.op == ANX_MEM) && x_line(x.a);
}
//φ x of a loop's head as m times what a register has there + c : two ways say which , alike whether it is so on all
static bool as_line(u32 x, u32 y, u32* m, u32* c)
{
	u32 p[2], q[2], n = 0;
	ways();
	Y.deep = 0;
	for (Y.t = 0; Y.t < 12 && n < 2; Y.t++)
	{
		Y.gen = Y.all + Y.t;
		Y.n = 0;
		Y.maybe = Y.two = false;
		p[n] = (u32)along(x, E.b, 0);
		q[n] = (u32)along(y, E.b, 0);
		n += !Y.maybe && !Y.two && (!n || q[n] != q[0]);
	}
	if (!n)
		return false;
	*m = 1;
	if (n == 2)
	{
		if ((s32)(p[1] - p[0]) % (s64)(s32)(q[1] - q[0]))
			return false;
		*m = (u32)((s32)(p[1] - p[0]) / (s64)(s32)(q[1] - q[0]));
	}
	*c = p[0] - *m * q[0];
	return *m && alike(x, add(*m == 1 ? y : alu(GOP_mullwx, y, k32(*m)), *c));
}
static u32 made(u32 x, u32 deep = 0);
//word i of the frame , of a guest save if it is one : where r1 is what it was + sp
static u32 x_word(u32 i, u32 s)
{
	const nfn& f = *E.f;
	u32 d;
	const u32 r1 = asof(S_GPR + 1, I.g), r = root(r1, &d);
	if (V(r).op != V_IN || V(r).a != S_GPR + 1 || !there(S_GPR + 1) || (i < f.fr.nh && ban.h >> i & 1))
		return ANX_NONE;
	//(a save that isn't done at all)
	const aot_prog* const p = aot_cur.p;
	for (u32 k = p ? p->fn[aot_cur.fn].fa.v0 : 0, e = p ? k + p->fn[aot_cur.fn].fa.nv : 0; k < e; k++)
		if ((s32)p->sv[k].at == (s32)E.wofs[i] && (p->sv[k].fl & (ASV_GONE | ASV_LD)) == ASV_GONE)
			return ANX_NONE;
	return x_add(ANX_MEM, s, i < f.fr.nh ? i + 1 : 0, x_slot(S_GPR + 1), 0, (u32)E.wofs[i] - d);
}
static u32 made1(u32 x, u32 deep)
{
	const nfn& f = *E.f;
	const val v = V(x);
	if (v.op == V_K)
		return x_add(ANX_K, 0, 0, 0, 0, v.a, v.b);
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (asof(s, I.g) == x && there(s))
			return x_slot(s);
	//(as far from one)
	u32 kx, ks;
	const u32 rx = root(x, &kx);
	for (u32 s = 0; s < 32; s++)
		if (root(asof(s, I.g), &ks) == rx && there(s))
			return x_plus(x_slot(s), kx - ks);
	for (u32 i = 0; i < E.nw; i++)
	{
		const u32 y = asof(G_W + i, I.g), s = i < f.fr.nh ? f.fr.hs[i].slot : (u32)S_GPR;
		if (s >= S_PS0 && s < S_PS1 ? y != NOV && dbl_of(y, asof(word(add(mk(V_IN, S_GPR + 1), (u32)E.wofs[i] + 4)), I.g)) == x : (s >= S_PS1 && s < S_CR ? f64_of(y) : y) == x)
			if (const u32 e = x_word(i, s); e != ANX_NONE)
				return e;
	}
	//(a float the guest has as a double)
	for (u32 s = S_PS0; s < S_CR; s++)
		if (const u32 y = asof(s, I.g); (V(y).op == V_F64 && V(y).a == x) && there(s))
			return x_add(ANX_F32, 0, 0, x_slot(s), 0, 0);
	switch (v.op)
	{
	case V_ADD:
		return x_plus(made(v.a, deep + 1), v.b);
	case V_HP: {
		const u32 p = I.nref ? ref_of(home(v.a)) : NOV;
		if (u32 k, kp; p != NOV && p != x && root(v.a, &k) == root(V(p).a, &kp))
			return x_plus(made(p, deep + 1), kp - k);
		return x_add(ANX_HP, 0, 0, made(v.a, deep + 1), 0, 0);
	}
	case V_KEY:
		if (const u32 p = ref_of(v.a); p != NOV)
			return x_add(ANX_KEY, 0, 0, made(add(V(p).a, 0 - v.b), deep + 1), 0, v.b);
		for (u32 s = 0; s < 32; s++)
			if (home(asof(s, I.g)) == v.a && there(s))
				return x_add(ANX_KEY, 0, 0, x_slot(s), 0, v.b);
		return ANX_NONE;
	case V_F32:
		return x_add(ANX_F32, 0, 0, made(v.a, deep + 1), 0, 0);
	case V_F64:
		return x_add(ANX_F64, 0, 0, made(v.a, deep + 1), 0, 0);
	case V_PART:
		return v.b < 2 ? x_add(ANX_HALF, 0, 0, made(v.a, deep + 1), 0, v.b) : v.b >= 8 ? x_add(ANX_HALF, 0, 0, made(v.a, deep + 1), 0, v.b == 8)
		                                                                               : ANX_NONE;
	case V_SUB: {
		const u32 a = made(v.a, deep + 1), b = made(v.b, deep + 1);
		return b != ANX_NONE && x_line(b) ? x_add(ANX_OP, 0, v.c ? GOP_addx : GOP_subfx, a, b, 0) : ANX_NONE;
	}
	case V_EXP: {
		static const u16 can[] = { GOP_andx, GOP_orx, GOP_xorx, GOP_slwx, GOP_srwx, GOP_srawx, GOP_addx, GOP_subfx, GOP_mullwx, GOP_rlwinmx, GOP_extsbx, GOP_extshx, GOP_cntlzwx };
		if (std::find(can, can + sizeof(can) / 2, v.c) == can + sizeof(can) / 2)
			break;
		if (!of_two(v.c))
			return x_add(ANX_OP, 0, v.c, made(v.a, deep + 1), 0, v.b);
		u32 a = made(v.a, deep + 1), b = made(v.b, deep + 1);
		if (a != ANX_NONE && b != ANX_NONE && !x_line(b) && x_line(a) && (v.c == GOP_andx || v.c == GOP_orx || v.c == GOP_xorx || v.c == GOP_addx || v.c == GOP_mullwx))
			std::swap(a, b);
		return b != ANX_NONE && x_line(b) ? x_add(ANX_OP, 0, v.c, a, b, 0) : ANX_NONE;
	}
	}
	//(a loop's : it steps w/ one of the guest's)
	for (u32 s = 0; s < 32 && v.op == V_PHI; s++)
	{
		const u32 y = root(asof(s, I.g), &ks);
		u32 m, c;
		if (V(y).op != V_PHI || V(y).a != v.a || !there(s) || !as_line(x, y, &m, &c))
			continue;
		const u32 e = x_plus(x_slot(s), 0 - ks);
		return x_plus(m == 1 ? e : x_add(ANX_OP, 0, GOP_mullwx, e, x_add(ANX_K, 0, 0, 0, 0, m), 0), c);
	}
	//(another name for one . a row's words are as many as the slot's)
	const u32 ty = v.op == V_ROW && !v.b ? f.n[v.a].ty : (u32)T_ANY;
	//(what its insn has , before all of them are asked)
	if (const u32 y = v.op == V_ROW ? said(x) : 0)
	{
		for (u32 s = 0; s < S_GUEST_END; s++)
			if (asof(s, I.g) == y && (ty == T_ANY || (ty == T_F64) == (slot_inf(s).ty == T_F64)) && there(s))
				return x_slot(s);
		for (u32 s = S_PS0; s < S_CR && ty != T_F64; s++)
			if (there(s) && f32_of(asof(s, I.g)) == y)
				return x_add(ANX_F32, 0, 0, x_slot(s), 0, 0);
		//(a place nobody has to have : where the guest has written over it , it isn't looked for by proofs)
		if (I.p->opt)
			return ANX_NONE;
	}
	//(.. nor ways that meet in what one insn made)
	const auto far = [&](u32 y) {
		while (V(y).op == V_F32 || V(y).op == V_F64)
			y = V(y).a;
		return I.p->opt && v.op == V_PHI && (V(y).op == V_EXP || V(y).op == V_IN);
	};
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (const u32 y = asof(s, I.g); (ty == T_ANY || (ty == T_F64) == (slot_inf(s).ty == T_F64)) && V(y).op != V_K && !far(y) && there(s) && alike(x, y))
			return x_slot(s);
	for (u32 s = S_PS0; s < S_CR && ty != T_F64; s++)
		if (there(s) && !far(asof(s, I.g)) && alike(x, f32_of(asof(s, I.g))))
			return x_add(ANX_F32, 0, 0, x_slot(s), 0, 0);
	return ANX_NONE;
}
static u32 made(u32 x, u32 deep)
{
	if (deep > 8 || x == NOV)
		return ANX_NONE;
	const bool was = I.dead;
	u32 e = made1(x, deep);
	if (e == ANX_NONE && !was && !I.p->opt)
	{
		I.dead = true;
		e = made1(x, deep);
		I.dead = false;
	}
	return e;
}
//.. and what that is , by what it says
static u32 is_exp(u32 i)
{
	const an_exp& e = I.p->x[i];
	const auto a = [&] { return is_exp(e.a); };
	switch (e.op)
	{
	case ANX_SLOT:
		return asof(e.s, I.g);
	case ANX_K:
		return mk(V_K, e.k, e.k2);
	case ANX_GP:
		return I.p->opt ? NOV : add(asof(G_GP, I.g), 0 - e.k);
	case ANX_MEM: {
		const u32 at = add(a(), e.k), x = asof(word(at), I.g), s = e.s;
		return s >= S_PS1 && s < S_CR ? f64_of(x) : s >= S_PS0 && s < S_PS1 ? dbl_of(x, asof(word(add(at, 4)), I.g))
		                                                                    : x;
	}
	case ANX_ADD:
		return add(a(), e.k);
	case ANX_FIELD:
		return a();
	case ANX_HP:
		return mk(V_HP, a());
	case ANX_KEY: {
		const u32 x = a();
		return key(x, mk(V_HP, add(x, e.k)));
	}
	case ANX_F32:
		return f32_of(a());
	case ANX_F64:
		return f64_of(a());
	case ANX_HALF:
		return part(a(), e.k);
	}
	const u32 x = a();
	return e.s2 == GOP_rlwinmx ? turned(x, e.k) : of_two(e.s2)          ? alu(e.s2, x, is_exp(e.b))
	                                              : e.s2 == GOP_cntlzwx ? lead(x)
	                                                : V(x).op == V_K    ? k32(fold(e.s2, e.k, V(x).a, 0))
	                                                                    : mk(V_EXP, x, e.k, e.s2);
}
static bool paired(u32 s, u32 u)
{
	for (u32 i = 0; i < I.p->tst.n; i++)
	{
		const an_tst& t = I.p->tst[i];
		if (const u32 a = I.p->x[t.e].s, b = t.ram ? 0 : I.p->x[t.e2].s; !t.ram && ((a == s && b == u) || (a == u && b == s)))
			return true;
	}
	return false;
}
//two loads that a test made one : what the interpreter had for them may differ , the way in has to look . fn : for each such pair
template<typename F>
static bool twice(F fn)
{
	const an_pt& p = *I.p;
	for (u32 i = 0; E.ram && i < p.x.n; i++)
		if (const u32 s = p.x[i].s; p.x[i].op == ANX_SLOT && s < S_CR)
			for (u32 u = s < 32 ? 0 : 32; u < (s < 32 ? 32 : 96); u++)
				if (u != s && ss_has(I.w->s, u) && loaded(asof(s, I.g)) && asof(s, I.g) == asof(u, I.g) && !paired(s, u))
				{
					if (!ldone)
						loads_by();
					const lby& m = I.bef ? L0[E.k] : L1[E.k];
					if (m.s[s] == m.s[u] || (m.s[s] - 1 < E.f->ng && m.s[u] - 1 < E.f->ng && lown[m.s[s] - 1] && lown[m.s[u] - 1]))
						continue;
					if (!fn(s, u))
						return false;
				}
	return true;
}
//the tests for ram in front of block b , who comes in there has to make them too . fn(what it looks at)
template<typename F>
static bool tests(u32 b, F fn)
{
	const nfn& f = *E.f;
	bool any = !noent[b];
	for (u32 t = 0; t < f.nb && noent[b]; t++)
		if (E.tname[t] && t != b && f.rpoi[t] != NIR_NOBLK && cfg_dom(f, t, b))
		{
			any = true;
			if (!fn(E.tname[t]))
				return false;
		}
	return any;
}
//.. a loop's , its first time around : what steps from there is in the same memory
static u32 now_of(u32 x)
{
	const nfn& f = *E.f;
	u32 k, ks;
	const u32 r = root(x, &k);
	for (u32 s = 0; s < 32; s++)
	{
		const u32 y = root(asof(s, I.g), &ks), h = V(y).a;
		if (V(y).op != V_PHI || !there(s) || (V(y).b & 0xFF))
			continue;
		for (u32 i = 0; i < f.b[h].npred; i++)
			if (const u32 p = f.pred[f.b[h].pred_ofs + i]; f.rpoi[p] != NIR_NOBLK && !cfg_dom(f, h, p))
			{
				u32 kp;
				if (root(comes(E.out + p * (size_t)stride(), y, h, E.cont[h]), &kp) == r)
					return add(y, k - kp);
			}
	}
	return NOV;
}
static u32 place_of(u32 q, bool* bef)
{
	const an_pt& p = E.pt[q];
	const u32 b = blk[p.id], k = item_of(p.id, b, p.after, bef);
	I = { &E.pt[q], *bef ? E.sg.g0 : E.sg.g1, *bef ? &E.live[k] : &E.after[k], *bef, false, {}, 0 };
	return k;
}
//where it isn't one at all
static u32 closed(u32 q, u32 k)
{
	const nfn& f = *E.f;
	const an_pt& p = E.pt[q];
	const u32 b = blk[p.id];
	u32 i = blk_beg(f, b);
	while (f.seq[i] != p.id)
		i++;
	//(a single is in the context and its mark isn't there yet : who comes in has f64s)
	u32 in = 0;//(the fprs whose store is behind the way in too)
	for (u32 j = i + p.after; j < blk_lim(f, b); j++)
	{
		const irn& n = f.n[f.seq[j]];
		if (n.op != OP_a32_ltst && n.op != OP_a32_ltmk)
			continue;
		const u32 r = slot_of(n.a[0]) - S_PS0, m = n.op == OP_a32_ltmk ? ((1u << (f.aux[f.seq[j]] & 15)) - 1) << r : 0u;
		if (m & ~in && f.aux[f.seq[j]] >> 4 != LT_F64)
			return ANW_MARK;
		in |= m ? 0 : 1u << r;
	}
	return !p.after && tested(b, i) ? ANW_TEST : !all_by(p.gpc, b, k, I.bef) ? ANW_WAYS
	                                                                         : ANW_OK;
}
//the pipe's position : as far off r11 as this . only a map tells how many bytes of it are there , a place w/o a record has none
static bool at_pipe(u32 x, u32* k)
{
	const u32 gp = asof(G_GP, I.g);
	u32 a, c;
	if (x == NOV || gp == NOV || root(x, &a) != root(gp, &c))
		return false;
	*k = c - a;
	return !I.p->opt;
}
static bool wanted_at(const u64* live, u32 j)
{
	return (live[j >> 6] >> (j & 63) & 1) && (E.cur[j] == NOV || V(E.cur[j]).op < V_JUNK) && j != A32_BASE && j != A32_DC && j != A_SP;
}
//it is one value . a V_FREE is alike to any only for who asks for it , who comes in has whatever is left there
static bool known(u32 x)
{
	return x != NOV && V(x).op < V_JUNK;
}
//what a register passed is still in the context when the function is done
static bool keeps(u32 s)
{
	return !ss_has(ban.w, s) && alike(asof(s, I.g), E.first[E.gx + s]);
}
//it would return to the context's lr , and is one that takes another , out of its caller's frame (not AFN_LR : given lr_paired that is
//the lr of who called it , but who comes from the dispatcher has the last call's in the context)
static bool lr_other(const an_pt& p)
{
	return p.ret != ANX_NONE && p.x[p.ret].op == ANX_SLOT && p.x[p.ret].s == S_LR && !(aot_cur.p && aot_cur.p->fn[aot_cur.fn].fl & AFN_LR);
}
//somebody goes by the address the function returns to , from block b on
static bool returns(u32 b)
{
	const nfn& f = *E.f;
	if (!aot_cur.p || !(aot_cur.p->cfg->assume & AA_LR_PAIRED))
		return false;
	static u16 q[NIR_MAXB];
	static u8 on[NIR_MAXB];
	bool r = an_told(f.fr.cv);
	memset(on, 0, f.nb);
	u32 n = 0;
	on[q[n++] = (u16)b] = 1;
	for (u32 i = 0; i < n && !r; i++)
	{
		const u32 op = f.n[f.seq[blk_lim(f, q[i]) - 1]].op;
		r = op == OP_a32_fret || op == OP_a32_tail || op == OP_a32_taili;
		for (u32 e = 0; e < 2; e++)
			if (const u32 s = f.b[q[i]].succ[e]; s != NIR_NOBLK && !on[s])
				on[q[n++] = (u16)s] = 1;
	}
	return r;
}
//register or spill slot j has a cr field's four bits there , not the context's word : both have the same name . -1 : one on some of
//the ways there , or nothing put it there
static s32 field(u32 j)
{
	const nfn& f = *E.f;
	static u8 had[NIR_MAXB];
	static u32 todo[NIR_MAXB];
	memset(had, 0, f.nb);
	s32 r = -1;
	u32 b = blk[I.p->id], i = blk_beg(f, b), n = 0;
	while (f.seq[i] != I.p->id)
		i++;
	i += I.p->after;
	for (;;)
	{
		s32 is = -1;
		while (is < 0 && i-- > blk_beg(f, b))
		{
			const u32 id = f.seq[i];
			const irn& d = f.n[id];
			if (d.op == OP_h_spill ? j >= L_F && (u32)imm_val(d.a[0]) == (j - L_F) / 2 : j < L_S && kOps[d.op].nr && f.hreg[id][0] == j)
				is = d.ty == T_CR4;
			else if (j < L_S && kOps[d.op].nr == 2 && f.hreg[id][1] == j)
				is = 0;
		}
		if (is >= 0 && r >= 0 && r != is)
			return -1;
		if (is >= 0)
			r = is;
		for (u32 k = 0; is < 0 && k < f.b[b].npred; k++)
			if (const u32 q = f.pred[f.b[b].pred_ofs + k]; f.rpoi[q] != NIR_NOBLK && !had[q])
				had[q] = 1, todo[n++] = q;
		if (!n)
			return r;
		b = todo[--n];
		i = blk_lim(f, b);
	}
}
static void way_in(u32 q);
//what way in q makes : p.why if there is something it can't
static void make_in(u32 q)
{
	an_pt& p = E.pt[q];
	const u64* const live = E.hl + (E.f->nb + 1 + q) * (size_t)E.hw;
	bool bef;
	const sset was = g_ask(q).s;
	p.x.n = p.to.n = p.tst.n = 0;
	p.ret = ANX_NONE;
	const u32 k = place_of(q, &bef);
	p.clk = E.sg.clk;
	p.why = p.shut ? (u8)ANW_VALUE : (u8)closed(q, k);
	const auto put = [&](u32 to, u32 n, u32 x) {
		u32 e = made(x);
		if (e != ANX_NONE && (to == ANO_G || to == ANO_F) && field(to == ANO_G ? n : L_F + 2 * n) == 1)
			e = x_add(ANX_FIELD, 0, 0, e, 0, 0);
		if (e == ANX_NONE)
		{
			p.why = ANW_VALUE;
		}
		else
			av_add(p.to) = an_to{ (u8)to, (u16)n, (u16)e };
	};
	const auto on = [&](u32 j) { return wanted_at(live, j); };
	static avec<u32> xs;
	xs.n = 0;
	for (u32 j = 0; j < E.cx && !p.why; j++)
		if (on(j) && E.cur[j] != NOV)
			av_add(xs) = E.cur[j];
	refs(xs.p, xs.n);
	for (u32 j = 0; j < E.cx && !p.why; j++)
	{
		if (!on(j))
			continue;
		const u32 x = E.cur[j], n = j < L_S ? j : j < L_F ? j - L_S
		                                                  : (j - L_F) / 2;
		if (j < L_S)
		{
			if (u32 k; at_pipe(x, &k))
				av_add(p.to) = an_to{ ANO_G, (u16)n, (u16)x_add(ANX_GP, 0, 0, 0, 0, k) };
			else
				put(ANO_G, n, x);
			continue;
		}
		const u32 y = j + 1 < E.cx && !(n & (j < L_F)) && (j - L_S) % 2 == 0 && on(j + 1) && x != NOV && E.cur[j + 1] != NOV ? two(x, E.cur[j + 1], 0) : 0;
		if (j >= L_F && (j - L_F) & 1)
		{
			//(a high half alone , nobody has that : ps0 of two singles too)
			p.why = ANW_VALUE;
			continue;
		}
		if (y && V(y).op != V_TWO)
		{
			put(j < L_F ? ANO_D : ANO_FD, j < L_F ? n / 2 : n, y);
			j++;
			continue;
		}
		if (j >= L_D && j < L_F)
			p.why = ANW_VALUE;
		else if (u32 k; j >= L_F && at_pipe(x, &k))
			av_add(p.to) = an_to{ ANO_F, (u16)n, (u16)x_add(ANX_GP, 0, 0, 0, 0, k) };
		else
			put(j < L_F ? ANO_S : ANO_F, n, x);
	}
	const sset kp = passed();
	for (u32 s = 0; s < S_GUEST_END && !p.why; s++)
		if (const u32 j = E.cx + s; ss_has(kp, s) && (live[j >> 6] >> (j & 63) & 1))
			p.why = keeps(s) ? ANW_OK : ANW_VALUE;
	for (u32 s = 0; s < S_GUEST_END && !p.why; s++)
		if (const u32 j = E.cx + s; !ss_has(kp, s) && on(j) && E.cur[j] != NOV)
		{
			//(a store in front of it may be the guest's of further on : nobody reads what it has there by now , who was left on the way
			//hasn't said it . asked for once it is live by that)
			const bool now = there(s);
			I.dead = !p.opt;
			const bool ask = !now && there(s);
			I.dead = false;
			if (!(now || ask) || !alike(asof(s, I.g), E.cur[j]))
				put(ANO_C, s, E.cur[j]);
			else if (ask || ss_has(was, s))
				x_slot(s);
		}
	if (p.why)
		return;
	if (returns(blk[p.id]))
	{
		const u32 e = made(mk(V_IN, S_LR));
		p.ret = (u16)e;
		p.why = e == ANX_NONE || lr_other(p) ? ANW_RET : ANW_OK;
	}
	if (!p.why && !tests(blk[p.id], [&](u32 x) {
		    u32 e = made(x);
		    if (const u32 y = e == ANX_NONE ? now_of(x) : NOV; y != NOV)
			    e = made(y);
		    if (e != ANX_NONE)
			    av_add(p.tst) = an_tst{ true, (u16)e, 0 };
		    return e != ANX_NONE;
	    }))
		p.why = ANW_TEST;
	if (!p.why)
		twice([&](u32 s, u32 u) {
			const u16 a = (u16)x_slot(s), b = (u16)x_slot(u);
			av_add(p.tst) = an_tst{ false, a, b };
			return true;
		});
	//(it can't be shown to be right)
	if (!p.why)
		way_in(q);
	if (E.bad)
	{
		E.bad = false;
		p.why = ANW_VALUE;
	}
}
static void way_in(u32 q)
{
	const an_pt& p = E.pt[q];
	if (p.why)
		return;
	const u64* const live = E.hl + (E.f->nb + 1 + q) * (size_t)E.hw;
	bool bef;
	static u32 X[L_F + 2 * 4096 + S_GUEST_END];
	char t[16];
	const u32 k = place_of(q, &bef);
	if (const u32 no = closed(q, k))
		return no == ANW_MARK ? bad("a way in at %08X between a single and its mark", p.gpc) : no == ANW_TEST ? bad("a way in past the head's test for ram")
		                                                                                                      : bad("a way in at %08X : the guest gets there w/o coming by here", p.gpc);
	if (p.clk != E.sg.clk)
		return bad("a way in charges %d cycles , there are %d charged ahead", p.clk, E.sg.clk);
	for (u32 j = 0; j < E.cx; j++)
		X[j] = NOV;
	for (u32 s = 0; s < S_GUEST_END; s++)
		X[E.cx + s] = there(s) ? asof(s, I.g) : NOV;
	for (u32 i = 0; i < p.to.n; i++)
	{
		const an_to& o = p.to[i];
		const u32 x = is_exp(o.e), at = o.k == ANO_G ? o.n : o.k == ANO_S     ? L_S + o.n
		                                                     : o.k == ANO_D   ? L_S + 2 * o.n
		                                                       : o.k == ANO_C ? E.cx + o.n
		                                                                      : L_F + 2 * o.n;
		if ((o.k == ANO_G || o.k == ANO_F) ? field(at) != (p.x[o.e].op == ANX_FIELD) : p.x[o.e].op == ANX_FIELD)
			return bad("a way in : a cr field's bits and its word aren't the same");
		X[at] = o.k == ANO_D || o.k == ANO_FD ? part(x, 0) : x;
		if (o.k == ANO_D || o.k == ANO_FD)
			X[at + 1] = part(x, 1);
	}
	for (u32 i = 0; i < p.x.n; i++)
		if (const u32 x = p.x[i].op == ANX_SLOT || p.x[i].op == ANX_MEM ? is_exp(i) : 0; x == NOV || V(x).op >= V_JUNK)
			return bad("a way in goes by %s , nobody knows what that is", p.x[i].op == ANX_SLOT ? slot_name(p.x[i].s, t) : "a word");
	//(key() and sub() don't know of the top bit)
	for (u32 i = 0; i < p.x.n; i++)
	{
		if (p.x[i].op != ANX_KEY)
			continue;
		const u32 a = is_exp(p.x[i].a), at = add(a, p.x[i].k);
		u32 d;
		for (u32 j = 0; j < p.x.n; j++)
			if (p.x[j].op == ANX_HP)
				if (const u32 y = is_exp(p.x[j].a); y != at && home(y) == home(root(a, &d)))
					return bad("a way in : a pointer and the key that goes with it are made of two addresses");
	}
	const sset kp = passed();
	for (u32 s = 0; s < S_GUEST_END; s++)
		if (const u32 j = E.cx + s; ss_has(kp, s) && (live[j >> 6] >> (j & 63) & 1))
		{
			if (!keeps(s))
				return bad("a way in : its caller passed %s in a register , the context doesn't keep it", slot_name(s, t));
			X[j] = E.cur[j];
		}
	u32 n = 0, m = 0;
	const bool all = tests(blk[p.id], [&](u32 x) {
		n++;
		const u32 z = now_of(x);
		for (u32 i = 0; i < p.tst.n; i++)
			if (p.tst[i].ram)
				if (const u32 y = is_exp(p.tst[i].e); alike(y, x) || (z != NOV && home(y) == home(z)))
				{
					m++;
					break;
				}
		return true;
	});
	if (!all || n != m)
		return bad("a way in behind a test for ram");
	char o[16];
	if (!twice([&](u32 s, u32 u) {
		    bad("a way in : nobody asks if %s and %s , loaded twice , are the same", slot_name(s, t), slot_name(u, o));
		    return false;
	    }))
		return;
	for (u32 j = 0; j < E.gx; j++)
	{
		if (!wanted_at(live, j) || (known(X[j]) && alike(X[j], E.cur[j])))
			continue;
		if (j >= E.cx)
			return bad("a way in : the context's %s is an older value behind it%s", slot_name(j - E.cx, t), shown(E.cur[j], X[j]));
		const char *const wh = X[j] == NOV ? "nobody says what is" : "another value than there is comes", *const sh = X[j] == NOV ? "" : shown(E.cur[j], X[j]);
		return j < L_S ? bad("a way in : %s in r%u%s", wh, j, sh) : j < L_F ? bad("a way in : %s in s%u%s", wh, j - L_S, sh)
		                                                                    : bad("a way in : %s in slot %u%s", wh, (j - L_F) / 2, sh);
	}
	//where the function returns to
	if (returns(blk[p.id]) && (p.ret == ANX_NONE || !alike(is_exp(p.ret), mk(V_IN, S_LR))))
		return bad("a way in : the address the function returns to isn't there");
	if (returns(blk[p.id]) && lr_other(p))
		return bad("a way in : the function returns to an lr of its caller's frame , the context's is another");
}
//no way in : behind a test (BF_NOENT) , in a loop that has its test in front (BF_RAM)
static void no_way()
{
	const nfn& f = *E.f;
	static u16 st[NIR_MAXB];
	E.ram = ldone = false;
	for (u32 b = 0; b < f.nb; b++)
	{
		noent[b] = (f.b[b].fl & (BF_NOENT | BF_COPY)) != 0;
		E.ram |= (f.b[b].fl & (BF_NOENT | BF_RAM)) != 0;
	}
	for (u32 r = 0; r < f.nrpo; r++)
	{
		const u32 h = f.rpo[r];
		if (!(f.b[h].fl & BF_RAM))
			continue;
		static u8 in[NIR_MAXB];
		memset(in, 0, f.nb);
		in[h] = 1;
		st[0] = (u16)h;
		for (u32 n = 1; n;)
		{
			const u32 x = st[--n];
			noent[x] = 1;
			for (u32 k = 0; k < f.b[x].npred; k++)
				if (const u32 p = f.pred[f.b[x].pred_ofs + k]; f.rpoi[p] != NIR_NOBLK && !in[p] && cfg_dom(f, h, p))
				{
					in[p] = 1;
					st[n++] = (u16)p;
				}
		}
	}
}

//---- all of it ----
void (*an_turn)(an_pt* pt, u32 n);
static bool anew;//(a way in is no more)
static void block(u32 b)
{
	const nfn& f = *E.f;
	E.b = b;
	Y.era += !E.hl;
	enter(b);
	E.cmp[0] = E.cmp[1] = E.z = E.cy = 0;
	E.dead = E.no[b];
	eqs[b].x = eqs[b].kr = 0;
	u32 k = E.i0[b];
	for (u32 i = blk_beg(f, b), e = blk_lim(f, b); i < e && !E.bad; i++)
	{
		const u32 id = f.seq[i];
		E.id = id;
		while (k + 1 < E.i0[b + 1] && E.it[k + 1].i0 <= i)
			k++;
		E.k = k;
		const item& t = E.it[k];
		if (i == t.i0 && t.at != NOV)
		{
			u32 v;
			const u32 at = eqs[b].at = k == E.i0[b] && aot_cur.p ? aot_head_of(aot_cur.fn, t.g0) : NOV;
			for (u32 r = 0; r < 32 && at != NOV; r++)
				if (V(E.cur[E.gx + r]).op == V_PHI && aot_head_at(0, at, r, &v))
				{
					eqs[b].kr |= 1u << r;
					eqs[b].r[r] = E.cur[E.gx + r];
				}
			begin(t.at, t.g0, t.g1);
			here_now();
		}
		const u32 op = f.n[id].op;
		const auto in = [&](bool after) {
			for (u32 p = E.say || E.make ? E.pt0[id] : 0, q; p && !E.bad; p = E.ptn[q])
				if (q = p - 1, E.pt[q].after == after)
				{
					brief = !E.say;
					E.say ? way_in(q) : make_in(q);
					brief = false;
					//(what was shown when it was made isn't any more , a matter of luck : there is none then)
					if (E.say && E.bad && !an_turn)
					{
						E.bad = false;
						E.pt[q].shut = anew = true;
					}
				}
		};
		E.lrin[id] = asof(S_LR, pos_of(id)) == mk(V_IN, S_LR);
		if (E.say)
		{
			const u32 g = f.gidx[id];
			const s32 r = g >= E.sg.c0 && g < E.sg.c1 ? (s32)(E.sg.c1 - g) : E.sg.on ? (s32)(E.sg.g1 - pos_of(id))
			                                                                         : 0;
			E.rem[id][0] = E.sg.clk + r;
			E.rem[id][1] = E.sg.clk + std::max(r - 1, 0);
		}
		//(who comes in before a row that may leave has what who left there says)
		gset w = g_all;
		if (E.say)
			leaves(id, i, b, k, &w, true);
		//(who is called and is left finds in the context what it hasn't written : the map goes over that)
		if (E.say && is_call(op))
			g_add(w, (eff_of(id).fl & EF_UNK) ? ss_all() : eff_of(id).in);
		maps(id, is_call(op) || op == OP_h_chk_npc || (kOps[op].fl & OF_TERM) ? E.sg.g1 : id == t.at ? E.sg.g0
		                                                                                             : pos_of(id),
		     w);
		in(false);
		if (E.say || E.make)
			way_out(id, i, b, k);
		static u32 had[S_GUEST_END];
		const sset kp = E.make && E.npt ? passed() : ss_none();
		for (u32 s = 0; s < S_GUEST_END && E.make; s++)
			had[s] = E.cur[E.cx + s];
		row(id, i, e);
		for (u32 s = 0; s < S_GUEST_END && E.make; s++)
			if (const u32 x = E.cur[E.cx + s]; ss_has(kp, s) && x != had[s] && !ss_has(ban.w, s) && !alike(x, E.first[E.gx + s]))
			{
				ss_add(ban.w, s);
				ban.any = true;
			}
		if (const u32 g = f.gidx[id]; g >= E.sg.g && g < E.sg.g1 && !(f.n[id].fl & NF_RA) && op != OP_h_stctx && op != OP_a32_ltst && op != OP_h_cvput)
			E.sg.g = g + 1;
		if (id == t.at)
		{
			E.sg.clk -= (s32)(t.g1 - t.g0);
			E.sg.on = 1;
		}
		if (op == OP_a32_gblk || op == OP_a32_gchg || op == OP_a32_fchg)
			E.sg.clk += imm_val(f.n[id].a[0]);
		in(true);
	}
	E.dead = false;
}
//what the summaries say of the calls
static void keeps()
{
	const nfn& f = *E.f;
	const aot_prog* const p = aot_cur.p;
	E.pres.n = 0;
	for (u32 i = 0; i < f.nseq; i++)
	{
		const u32 id = f.seq[i], g = f.gidx[id];
		E.ps[id] = 0;
		if (!p || !is_call(f.n[id].op) || g >= f.ng)
			continue;
		const aot_fn& fn = p->fn[aot_cur.fn];
		aot_seff e;
		for (u32 b = 0; b < fn.nb && !E.ps[id]; b++)
			if (const aot_blk& k = p->blk[fn.b0 + b]; k.site != AOT_NONE && p->site[k.site].pc == f.g[g].gpc && aot_site_eff(*p, p->site[k.site], &e))
			{
				//(but what nobody wants of a target may be anything : its save is gone . who comes in behind the call finds that)
				const aot_site& s = p->site[k.site];
				const sset had = e.pres;
				for (u32 t = 0; t < s.nt; t++)
				{
					sset x = p->fn[p->tgt[s.t0 + t]].sum.out;
					ss_andn(x, p->fn[p->tgt[s.t0 + t]].sum.live_out);
					ss_andn(e.pres, x);
				}
				av_add(E.pres) = e.pres;
				E.ps[id] = (u16)E.pres.n;
				//(w/ the saves left as they are it is stored once more : what is in that place then is up to anyone)
				sset x = aot_on(*p->cfg, ANP_SAVES) ? ss_none() : had;
				ss_andn(x, e.pres);
				av_add(E.pres) = x;
			}
	}
}
//blocks of guest insns that a branch which only goes the other way leads to
static void nowhere()
{
	const nfn& f = *E.f;
	const aot_prog* const p = aot_cur.p;
	memset(E.no, 0, f.nb);
	if (!p)
		return;
	static avec<u8> on;
	for (u32 q = 0; q < (aot_cur.nin ? aot_cur.nin : 1u); q++)
	{
		const aot_fn& fn = p->fn[aot_cur.nin ? aot_cur.in[q].fn : aot_cur.fn];
		on.n = 0;
		for (u32 b = 0; b < fn.nb; b++)
			av_add(on) = !b;
		for (bool ch = true; ch;)
		{
			ch = false;
			for (u32 b = 0; b < fn.nb; b++)
			{
				const aot_blk& k = p->blk[fn.b0 + b];
				if (!on[b] || (k.fl & AB_DEAD))
					continue;
				const auto to = [&](u32 t) {
					if (t != AOT_NONE && !on[t])
						on[t] = 1, ch = true;
				};
				if (!(k.fl & AB_NO))
					to(k.taken);
				if (!(k.fl & AB_YES) || (k.site != AOT_NONE && (p->site[k.site].kind == LE_CALL || p->site[k.site].kind == LE_IND)))
					to(k.fall);
				for (u32 j = 0; k.jt != AOT_NONE && j < p->jt[k.jt].nt; j++)
					to(p->tgt[p->jt[k.jt].t0 + j]);
			}
		}
		for (u32 b = 0; b < f.nb; b++)
			for (u32 j = 0; j < fn.nb && f.b[b].ng && (!aot_cur.nin || &aot_in_of(f.b[b].g0) == &aot_cur.in[q]); j++)
				if (const aot_blk& k = p->blk[fn.b0 + j]; !on[j] && f.b[b].gpc >= k.pc && f.b[b].gpc < k.pc + 4 * k.ng)
					E.no[b] = 1;
	}
}
bool an_enter_valid(const nfn& f, const an_lay& l, an_pt* pt, u32 npt, char* err, u32 errcap)
{
	if (!E.v)
	{
		//(0 is looked at too : no value)
		E.v = (val*)calloc(EV_VALS, sizeof(val));
		verify(E.v != 0);
	}
	for (u32 i = 1; i < E.nv; i++)
		E.hash[hash(E.v[i].op, E.v[i].a, E.v[i].b, E.v[i].c) & (EV_HASH - 1)] = 0;
	E.nv = 1;
	E.f = &f;
	E.l = &l;
	E.pt = pt;
	E.npt = npt;
	for (u32 i = 0; i < f.nseq; i++)
		E.pt0[f.seq[i]] = 0;
	E.ptn.n = 0;
	for (u32 q = 0; q < npt; q++)
		av_add(E.ptn) = 0;
	for (u32 q = npt; q-- > 0; E.pt0[pt[q].id] = q + 1)
		E.ptn[q] = E.pt0[pt[q].id];
	E.err = err;
	E.cap = errcap;
	E.bad = E.say = E.make = false;
	static u32 tname[NIR_MAXB];
	memset(tname, 0, sizeof(tname));
	E.tname = tname;
	memset(fars, 0, sizeof(fars));
	farl.n = 0;
	E.nw = 0;
	//(the saves' words first : they have to have a place)
	for (u32 i = 0; i < f.fr.nh; i++)
		E.wofs[E.nw++] = f.fr.hs[i].at;
	E.lr = E.dead = false;
	sums_now++;
	E.hl = 0;
	Y.v0 = NOV;
	nowhere();
	keeps();
	E.id = f.seq[0];
	E.cx = L_F + 2 * l.slots;
	E.gx = E.cx + S_GUEST_END;
	E.dx = E.gx + G_N;
	verify(l.slots <= 4096);
	for (u32 b = 0; b < f.nb; b++)
		for (u32 i = blk_beg(f, b); i < blk_lim(f, b); i++)
			blk[f.seq[i]] = (u16)b;
	E.hdef.n = E.huse.n = E.made.n = E.mcr.n = E.made0.n = E.mcr0.n = E.ea.n = E.evi.n = E.any.n = 0;
	E.esc = false;
	for (u32 g = 0; g < f.ng; g++)
		if (const u32 op = f.g[g].gop, w = f.g[g].word; op < GOP_INVALID && (ud(op, w).use.gprs & 2))
			E.esc |= desc(op).flags & (F_LOAD | F_STORE) ? (desc(op).flags & F_STORE) && !(desc(op).flags & F_FPU) && (w >> 21 & 31) == 1 && op != GOP_stwu : ud(op, w).def.gprs != 2;
	for (u32 g = 0; g < f.ng; g++)
		av_add(E.hdef), av_add(E.huse), av_add(E.any);
	parts();
	items();
	u32 ne = 1;
	for (u32 k = 0; k < E.it.n; ne += E.it[k].g1 - E.it[k].g0, k++)
		av_add(E.evi) = ne;
	for (u32 k = 0; k < 2 * ne; k++)
		av_add(E.made), av_add(E.mcr), av_add(E.made0), av_add(E.mcr0);
	for (u32 k = 0; k < ne; k++)
		av_add(E.ea);
	no_way();
	all_said();
	if (E.bad)
		return false;
	E.out = (u32*)malloc(f.nb * (size_t)stride() * 4);
	E.done = (u8*)calloc(2, f.nb);
	verify(E.out && E.done);
	E.dirty = E.done + f.nb;
	E.dirty[0] = 1;
	static u32 was[sizeof(E.cur) / 4 + 64], first[sizeof(E.cur) / 4];
	//(what is tried is the same each time : so is what comes of it)
	at_edge = { 0, 0, TRY_AT };
	E.first = first;
	//at the entry
	memset(E.last, 0, sizeof(E.last));
	memset(&E.sg, 0, sizeof(E.sg));
	E.sg.at = NOV;
	E.sg.on = 1;
	for (u32 i = 0; i < E.cx; i++)
		E.cur[i] = mk(V_ANY, i, NOV, 1);
	for (u32 s = 0; s < G_N; s++)
		E.cur[E.gx + s] = mk(V_IN, s);
	for (u32 s = 0; s < S_GUEST_END; s++)
		E.cur[E.cx + s] = mk(V_IN, s);
	//(what every caller has there . r2 , r13 : as the start up code leaves them)
	for (u32 k = 0; k < 2 && aot_cur.p; k++)
		if (const u32 r = k ? 13 : 2; aot_cur.p->sda_ok[k])
			E.cur[E.gx + r] = E.cur[E.cx + r] = k32(aot_cur.p->sda[k]);
	for (u32 k = 0; k < 8 && aot_cur.p; k++)
		if (const aot_prog& p = *aot_cur.p; (p.gqr_ok | p.cfg->gqr_set) >> k & 1)
			E.cur[E.gx + S_GQR + k] = E.cur[E.cx + S_GQR + k] = k32(p.gqr_ok >> k & 1 ? p.gqr[k] : p.cfg->gqr[k]);
	if (const aot_sum* m = aot_cur.p ? &aot_cur.p->fn[aot_cur.fn].sum : 0)
		for (u32 k = m->k0; k < m->k0 + m->nk; k++)
			if (const aot_known& n = aot_cur.p->known[k]; n.slot < S_PS0 && !n.bit)
				E.cur[E.gx + n.slot] = E.cur[E.cx + n.slot] = k32(n.val);
	for (u32 k = 0; k < f.fr.cv.ni; k++)
	{
		const cv_pl& p = f.fr.cv.in[k];
		if (p.fl & CVF_KNOWN)
			E.cur[E.gx + p.slot] = k32(p.k);
		//(told : the context has it for all this function knows , nobody reads it there)
		E.lr |= (p.fl & CVF_TOLD) != 0;
		if (!(p.fl & (CVF_BOTH | CVF_TOLD)))
			E.cur[E.cx + p.slot] = mk(V_ANY, p.slot, NOV - 1);
	}
	cvgets(blk_beg(f, 0), blk_lim(f, 0));
	vary_begin();
	memcpy(first, E.cur, E.dx * 4);
	const segm none = E.sg;
	E.n = 0;
	for (bool any = true; any && !E.bad; E.n++)
	{
		E.gen++;
		if (E.n == 100)
			bad("the values don't settle");
		any = M.moved = false;
		for (u32 r = 0; r < f.nrpo && !E.bad; r++)
		{
			const u32 b = f.rpo[r];
			if (!E.dirty[b])
				continue;
			E.dirty[b] = 0;
			if (!b)
			{
				memcpy(E.cur, first, E.dx * 4);
				E.sg = none;
			}
			block(b);
			save(was);
			u32* const o = E.out + b * (size_t)stride();
			const u32 dn = E.sg.dn;
			if (E.done[b] && seg_of(o).dn == dn && !memcmp(o, was, (E.dx + dn) * 4) && !memcmp(&seg_of(o), &E.sg, sizeof(segm)))
				continue;
			memcpy(o, was, (E.dx + dn) * 4);
			memcpy(o + E.dx + EV_DEFS, was + E.dx + EV_DEFS, dn * 4);
			memcpy(o + E.dx + 2 * EV_DEFS, &E.sg, sizeof(segm));
			E.done[b] = 1;
			for (u32 e = 0; e < 2; e++)
				if (f.b[b].succ[e] != NIR_NOBLK)
					E.dirty[f.b[b].succ[e]] = 1;
		}
		if (M.moved)
			memset(E.dirty, 1, f.nb);
		for (u32 b = 0; b < f.nb; b++)
			any |= E.dirty[b] && f.rpoi[b] != NIR_NOBLK;
	}
	E.hl = 0;
	if (!E.bad)
	{
		E.hw = (E.gx + 63) / 64;
		E.hl = (u64*)calloc((f.nb + 1 + E.npt) * (size_t)E.hw, 8);
		verify(E.hl != 0);
		//who is read by whom , and that by what the ways in ask for , up from nothing : those are made of what is known then
		static avec<u64> was;
		static avec<gset> ask;
		//(what comes in at the blocks' heads stays what it is from here on : one time around for all that is asked)
		E.gen++;
		Y.era++;
		const auto walk = [&] {
			for (u32 r = 0; r < f.nrpo && !E.bad; r++)
			{
				if (!f.rpo[r])
				{
					memcpy(E.cur, first, E.dx * 4);
					E.sg = none;
				}
				block(f.rpo[r]);
			}
		};
		ban = { ss_none(), 0, ss_none(), false };
		ask.n = 0;
		for (u32 q = 0; q < npt; q++)
			av_add(ask) = g_ask(q);
		do
		{
			anew = false;
			for (u32 n = 0; (!n || E.make) && !E.bad; n++)
			{
				do
				{
					guest_live();
					was.n = 0;
					for (u32 q = 0; q < (f.nb + 1 + E.npt) * E.hw; q++)
						av_add(was) = E.hl[q];
					memset(E.hl, 0, f.nb * (size_t)E.hw * 8);
					host_live();
				}
				while (memcmp(was.p, E.hl, was.n * 8));
				if (!npt)
					break;
				E.make = true;
				walk();
				//(what is live by an ask that isn't one any more : from nothing again)
				E.make = ban.any;
				for (u32 q = 0; q < npt; q++)
				{
					pt[q].x.n = ban.any ? 0 : pt[q].x.n;
					const gset x = g_ask(q);
					if (g_eq(x, ask[q]))
						continue;
					ask[q] = x;
					//(it goes round in circles)
					if (n > 8 && !ban.any)
					{
						pt[q].shut = true;
						pt[q].why = ANW_VALUE;
					}
					E.make = true;
				}
				ban.any = false;
			}
			E.make = false;
			if (an_turn)
				an_turn(pt, npt);
			E.say = !E.bad;
			if (E.say)
				walk();
			E.say = false;
		}
		while (anew && !E.bad);
	}
	if (!E.bad)
		vary_end();
	free(E.hl);
	free(E.out);
	free(E.done);
	return !E.bad;
}
s32 an_enter_rem(u32 id, bool after)
{
	return E.rem[id][after];
}
