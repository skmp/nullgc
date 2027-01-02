#pragma once
//the aot file (docs/dynarec/AOT-FILE.md 1 , 2.2) : its records as they are on the card and in memory , who writes it and who reads
//it . little endian , 4 byte aligned , no pointers . a change here is another AF_FORMAT
#include "types.h"
#include "gc/jit/hreg.h"

#define AF_TEXT 1//"ngcaot 1"
#define AF_FORMAT 6
#define AF_PAGE 4096//binary-offset is a multiple of it
#define AF_TEXT_MAX (1u << 20)//the text's bytes
#define AF_NONE 0xFFFFFFFFu//af_fn.pc : a stub between conventions

struct af_head
{
	char id[4];//"NAOT"
	u32 format, nsect;
	u32 crc;//of the section table
};
struct af_sect
{
	char id[4];//a capital first : who doesn't know it refuses
	u32 ofs, bytes, count, esize;//ofs from af_head
	u32 crc;//of its bytes
};
struct af_info
{
	u32 image;//bytes of CODE
	u32 cold;//what is loaded at the start ends here , WAIT's pieces begin
	u32 enter, back, leave, calli;//stubs , offsets in the image
	u32 text_lo, text_n;//the table for calls by pointer covers [lo , lo + 4 n)
	u32 entry;//the dol's entry pc
	u32 room;//host stack bytes the frames may take
	u32 mtag;//the mode the code is for (MT_QID left out)
	u32 module;//0 main
	u32 fault;//a stub : where the handler sends a fault , 0 : no access may (FAUL has none)
	u32 miss;//.. : what the table for calls by pointer has where no function is
	u32 go;//.. : to guest address r12 w/ everything in the context (aot_nat.h ANT_GO)
	u32 as;//AFI_* : what holds only as long as no other code runs
};
struct af_text
{
	u32 lo, bytes, crc;//a run of guest blocks
	u32 fn;//FUNC
};
struct af_rel
{
	u32 at;
	u32 k;//AFR_* | v << 8
};
struct af_fn
{
	u32 at, len;//its hot code
	u32 cat, clen;//its cold code
	u32 pc;//AF_NONE : a frame of r11 , lr
	u16 g;//host gprs the frame saves
	u8 d0, nd;//.. d registers
	u16 slots;//.. 8 byte slots below them
	u8 spl, pfl;//where the spill slots and the pins' flags are , in slots from sp
	u16 hs0;//HSAV
	u8 nhs;
	u8 fl;//AFF_*
};
struct af_site
{
	u32 a;//at / 4 : 24 | AFS_* : 4 | fr : 4 , from bit 0 up
	u32 b;//(gpc - 0x80000000) / 4 : 24 | x : 8
	u32 c;//MAPS index + 1 : 20 (0 : none) | CYCL index : 12
};//(its function is the one whose code has at - 4 , the bl : at may be behind the last word)
struct af_cyc
{
	s16 rem;
	u16 n;
};
struct af_hs
{
	s16 at;
	u8 slot, zero;
};
struct af_hst
{
	u32 own[2], open[2];//the low word first
	s32 sp;
};
struct af_ent
{
	u32 gpc;
	u32 a;//at / 4 : 24 | AFE_* : 8
};
//a piece of the cold area : from at to the next one , or to the end . its instructions reach the rest by b and bl alone , as they stand in the
//file , and other pieces only at their start
struct af_wait
{
	u32 at;
	u32 pc;//ENTR has it : it is loaded when somebody goes there . 0 : along w/ who goes to it
};
struct af_left
{
	u32 pc;
	u32 why;//CNAM
};
static_assert(sizeof(af_head) == 16 && sizeof(af_sect) == 24 && sizeof(af_info) == 64 && sizeof(af_text) == 16 && sizeof(af_rel) == 8, "the file's records");
static_assert(sizeof(af_fn) == 32 && sizeof(af_site) == 12 && sizeof(af_cyc) == 4 && sizeof(af_hs) == 4 && sizeof(af_hst) == 20, "the file's records");
static_assert(sizeof(af_ent) == 8 && sizeof(af_left) == 8 && sizeof(af_wait) == 8, "the file's records");

//af_info.as
enum : u32
{
	AFI_CODE = 1 << 0,//code_complete
	AFI_OBS = 1 << 1//.. as_observed too : then that code can't be called at all
};
//af_fn.fl
enum : u8
{
	AFF_VAR = 1 << 0,//a variant
	AFF_NOSP = 1 << 1,//where r1 is isn't known all the way
	AFF_THUNK = 1 << 2,//between conventions
	AFF_TOLD = 1 << 3,//its lr is an argument that is told (CVF_TOLD) : who enters it has it in the context
	AFF_SIDE = 1 << 4//a side block : what goes on where a function can't be entered
};
//a site's kind (aot_nat.h ANS_* : what it means)
enum : u8
{
	AFS_CALL,
	AFS_TIME,
	AFS_BACK,
	AFS_EXIT,
	AFS_NPC,
	AFS_IND,//x : the register
	AFS_INTERP,
	AFS_GPB,
	AFS_COUNT
};
//a way in
enum : u8
{
	AFE_STD = 1 << 0,//a function's standard entry : everything in the context
	AFE_SIDE = 1 << 1,//a place joined or in a side block
	AFE_TEST = 1 << 2,//w/ a test left out
	AFE_KNOWN = 1 << 3,//of a function all of whose callers are known (code_complete) : nobody's once other code runs
	AFE_IDLE = 1 << 4,//the idle skip's : the dispatcher gives it to the jit
	AFE_SHARED = 1 << 5,//code of more than one function
	AFE_NOCALL = 1 << 6,//not in the table for calls by pointer
	AFE_NOFP = 1 << 7//no float in there nor in anything it calls by address : msr[fp] may be off
};
//a relocation
enum : u8
{
	AFR_CALL = 1,//a bl or b , any condition : to the C function CNAM + v
	AFR_WORD,//a word , an offset in the image : its address is added
	AFR_MOV,//movw , movt of the same register behind it : the same
	AFR_TAB,//two adds or subs w/ an immediate : bits 20-27 and 28-31 of the table for calls by pointer
	AFR_POOL,//(a piece's) v words of constants , no instructions . nothing to do
	AFR_GUEST = 16//from here on : guest addresses (side files)
};

//---- maps ---- a header word n : 8 | HSTA index + 1 : 24 (0 : none) , then n words : kind : 4 | slot : 12 | loc : 16 , from bit 0
//up , sm_ent's meaning (hreg.h) , a word more (n has it too) behind AFM_CMP (b : the constant or the slot , as loc says) and
//AFM_K .. AFM_CMPU
enum : u32
{
	AFM_REG,
	AFM_SPILL,
	AFM_WORD,
	AFM_F32,
	AFM_KD,//a constant that isn't a word's : two words more , the low one first (SMK_HOME's number , that one is never in the file)
	AFM_CMP,
	AFM_K,
	AFM_HPTR,
	AFM_ADD,
	AFM_CMPS,
	AFM_CMPU,
	AFM_CTX,
	AFM_RET,
	AFM_COUNT
};
static inline u32 af_words(u32 k)//of an entry
{
	return k == AFM_KD ? 3 : k == AFM_CMP || (k >= AFM_K && k <= AFM_CMPU) ? 2
	                                                                       : 1;
}
#if NGC_AOT_RUN
//the numbers in the file are the ir's of today : who moves one makes another format
#define AF_SAME(a, b) static_assert((u32)(a) == (u32)(b), "the file has " #b "'s number")
AF_SAME(AFM_REG, SMK_REG);
AF_SAME(AFM_SPILL, SMK_SPILL);
AF_SAME(AFM_WORD, SMK_WORD);
AF_SAME(AFM_F32, SMK_F32);
AF_SAME(AFM_KD, SMK_HOME);
AF_SAME(AFM_CMP, SMK_CMP);
AF_SAME(AFM_K, SMK_K);
AF_SAME(AFM_HPTR, SMK_HPTR);
AF_SAME(AFM_ADD, SMK_ADD);
AF_SAME(AFM_CMPS, SMK_CMPS);
AF_SAME(AFM_CMPU, SMK_CMPU);
AF_SAME(AFM_CTX, SMK_CTX);
AF_SAME(AFM_RET, SMK_RET);
AF_SAME(AFM_COUNT, SMK_COUNT);
AF_SAME(0, S_GPR);
AF_SAME(32, S_PS0);
AF_SAME(64, S_PS1);
AF_SAME(96, S_CR);
AF_SAME(104, S_CA);
AF_SAME(105, S_OV);
AF_SAME(106, S_SO);
AF_SAME(107, S_LR);
AF_SAME(108, S_CTR);
AF_SAME(109, S_FPSCR);
AF_SAME(110, S_GQR);
AF_SAME(118, S_MSR);
AF_SAME(119, S_HID2);
AF_SAME(120, S_XERBC);
AF_SAME(121, S_GP);
AF_SAME(128, S_MEM);
#undef AF_SAME
#endif

//---- a file that was read ---- its sections as they are there , all of it checked (ranges , crcs , indices) . nothing is
//relocated , nothing is in the tcb : that is aot_start's (aot_run.h)
struct aot_mod
{
	const af_info* info;
	const af_text* text;
	const u8* code;//info->image bytes
	const af_rel* rel;
	const char* cnam;
	const af_fn* fn;
	const af_site* site;
	const af_cyc* cyc;
	const u32* maps;
	const af_hs* hs;
	const af_hst* hst;
	const af_ent* ent;
	const u8* flt;
	const af_left* left;
	const af_wait* wait;
	const u8* vert;//vertex kernels , nvert bytes (gx/xf/xk.h xkf_head)
	u32 nvert;
	u32 ntext, nrel, ncnam, nfn, nsite, ncyc, nmaps, nhs, nhst, nent, nflt, nleft, nwait;//(bytes : cnam , flt)
	void* mem;//what aot_file_free gives back
};
//what the emulator that runs is and has , the file has to be the same
struct aot_want
{
	char game[8];//the disc's 6 characters , "dol" w/o one
	u8 dol[32];//sha-256
	const char* version;//64 hex digits
	const char* flags;//aot_flags_text's
	const char* config;//64 hex digits , 0 : none beside the emulator , the file's own lines hold
	bool verts;//only its vertex kernels are wanted : flags isn't compared , no other section is read , all else in the aot_mod is 0
};
enum : u8
{
	AFT_NO,
	AFT_KERNELS,//all but its flags (w->verts)
	AFT_ALL
};
//checks all of it . 0 : why says what isn't right (a line of the list aot_open prints) , *fits (AFT_*) : by its text it is one of ours , it's
//damaged
const aot_mod* aot_file_load(const char* path, const aot_want& w, char* why, u32 cap, u8* fits = 0);
void aot_file_free(const aot_mod* m);
const char* aot_version();//of the sources (cmake/aot_version.cmake) , 64 hex digits
//everything but the config the code depends on , of the options as they are now . the length
u32 aot_flags_text(char* b, u32 cap);
//at the start , --aot on , once the options are what they'll be , before gc_init : looks for gc_cfg's game or dol . 0 : no file or
//more than one , it has said so (exit code 3)
const aot_mod* aot_open();
//.. --aot off : the vertex kernels of a file that fits , nothing else of it . 0 : none , it has said so , they are made while it runs ; *bad :
//there is one but it is damaged , or two w/ other kernels : it has said so , the end (exit code 3) . the ones for this run's flags go first ,
//what is wrong w/ another then doesn't matter
const aot_mod* aot_open_verts(bool* bad);
u32 aot_file_types(const aot_mod* m);//types of vertices in it

//---- its place ---- bytes for what is there from the start : CODE up to cold and a veneer (AF_VENEER) for each C function
#define AF_VENEER 12
u32 aot_file_room(const aot_mod* m);
//there , relocated : p what is written to , at the address it runs at (a multiple of 32) , tab the table's for calls by pointer (of
//1 mb) . cfn : addresses in an_cfns' order (tests) , 0 : their own . false : err
bool aot_file_place(const aot_mod* m, u8* p, u32 at, u32 tab, const u32* cfn, char* err, u32 cap);
//that table , info->text_n words (only standard entries : none is in a piece)
void aot_file_tab(const aot_mod* m, u32 at, u32* tab);
//that code as it lies in memory (--aot-check) : p , placed for at , is the file's but for its relocations , each of those does what
//the file says : read as the instructions they are now , nothing of how aot_file_place made them . t : the table's words , 0 : none
//w : nw words that were changed since then , sorted : a branch to .to now
struct aot_pword
{
	u32 at, was, to;
};
bool aot_file_check(const aot_mod* m, const u8* p, u32 at, u32 tab, const u32* cfn, const u32* t, char* err, u32 cap, const aot_pword* w = 0, u32 nw = 0);

//---- the pieces ---- each one's code goes behind the last one's when somebody goes there for the first time . a branch to a piece that isn't
//there goes to a way for all of those (AF_VIA : its guest address to ip , to ANT_GO) , and is changed when it comes
#define AF_VIA 12
struct aot_pcs
{
	const aot_mod* m;
	u8* p;//as aot_file_place's
	u32 at, tab;
	const u32* cfn;
	u32 lo, end, hi;//their area , off p : used up to end
	u32* to;//by piece : where it is , 0 not there
	u32* via;//.. its way , 0 none
	u32* head;//.. the first branch that goes by that (br's index + 1)
	struct branch
	{
		u32 at, next;
	}* br;
	u32 nbr, capbr;
	u32 *ord, n;//pieces by where they are , how many
	u16* cf;//by CNAM offset : ACF_* + 1
	u32 ven[512];//C functions' veneers
	u32 fixed;//branches that were changed
};
u32 aot_pcs_all(const aot_mod* m);//bytes for all of them
void aot_pcs_init(aot_pcs& s, const aot_mod* m, u8* p, u32 at, u32 tab, const u32* cfn, u32 hi);//placed by aot_file_place , hi : the end of what there is
void aot_pcs_free(aot_pcs& s);
u32 aot_piece(const aot_mod* m, u32 at);//offset at of the image is in it , AF_NONE
//piece k and who has to come along : there , relocated , the caches told . false : err , nothing is changed
bool aot_pcs_get(aot_pcs& s, u32 k, char* err, u32 cap);
//offset q off p : what is it of the image , AF_NONE nothing . signal safe
u32 aot_pcs_was(const aot_pcs& s, u32 q);
u32 aot_pcs_now(const aot_pcs& s, u32 at);//.. and back , AF_NONE : it isn't there
//piece k as it lies in memory , as aot_file_check (w : those in it , .at off p)
bool aot_pcs_check(const aot_pcs& s, u32 k, char* err, u32 cap, const aot_pword* w = 0, u32 nw = 0);

//---- FAUL ---- functions + 1 offsets , then each one's : v(at) z(gpc) in words from the one before , at first from the function's
//hot code and pc ; v(z(rem) << 1 | more) ; more : pos : 4 | AFX_* : 4 , GO : go , ORD : 4 bytes , an_flt.ord , SAID : AFL_* . v 7 bits a byte , the low ones
//first , z a sign in bit 0
enum : u8
{
	AFX_POS = 0x10,
	AFX_GO = 0x20,
	AFX_ORD = 0x40,
	AFX_SAID = 0x80//it has to be ram : a fault there is the end
};
enum : u8
{
	AFL_NONE,
	AFL_SAID,//the config says so
	AFL_MOVED//an assumption : it is made at another place than the guest's , or once for two
};
struct aot_fltr
{
	u32 at, gpc;//set to the function's before the first
	s32 rem;
	u8 pos, go;//0xFF none
	u8 ord[4];
	u8 said;//AFL_*
};
//the next one , p goes on . false : nonsense . signal safe
bool aot_flt_next(const u8*& p, const u8* e, aot_fltr& x);

//---- which program ----
struct aot_id
{
	char game[8];
	char title[256];//for people
	u8 dol[32];
	u32 bytes;//of the dol , header and sections
};
//of a .dol , or w/o one of a disc image . no emulator needed
bool aot_identify(const char* dol, const char* disc, aot_id& id, char* err, u32 cap);

//CTX : the context's size , where what the code reaches is in it . how many
u32 aot_ctx_fields(u32* o);

//---- a config's text ---- its lines as the file has them : ascii , a tab is a space , the rest \xNN
struct aot_text
{
	char* p;//lines w/ their lf , malloc'd
	u32 n, lines;
	char hash[65];//w/o comments , empty lines and spaces at the ends
};
void aot_text_make(aot_text& t, const char* s, u32 n);
bool aot_text_load(aot_text& t, const char* path);
void aot_text_free(aot_text& t);
//<game>-<dol>.cfg , else <game>.cfg , in aotconfig/ beside the program , then in the one beside directory cache (0 : no such) . false : none
bool aot_config_find(const aot_id& id, const char* prog, const char* cache, char* path, u32 cap);
//16 digits of the three lines version flags config-sha256 , the name's last part
void aot_build_id(const char* flags, const char* config, char* o);

#if NGC_AOT
struct an_mod;
template<typename T>
struct avec;
//a function that is the jit's : why
struct aot_leave
{
	u32 pc;
	const char* why;
};
//what the text at the start says besides
struct aot_about
{
	const aot_id* id;
	const aot_text* config;
	const char* flags;
	const avec<aot_leave>* left;
	const u8* vert;//the section VERT , 0 : no types
	u32 nvert;
};
//a linked module . to path.<pid>.tmp , read back , then renamed . false : err , no file
bool aot_file_write(const an_mod& m, const aot_about& a, const char* path, char* err, u32 cap);
#endif
