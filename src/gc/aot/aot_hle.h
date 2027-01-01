#pragma once
//functions we do ourselves (docs/dynarec/AOT.md , stage 6) : which ones there are , what each does , where a call of one is
//made into it . only for a line of the config file (fn ADDR hle NAME) : nothing is looked for
#include "aot.h"
#include "aot_run.h"

enum : u8
{
	AH_FP = 1 << 0,//--fp fast , no fp exception enabled , round to nearest : its own code everywhere else
	AH_OWN = 1 << 1//it can be left to the function's own code at run time : the call is there too , its effects count
};
struct aot_hle
{
	const char* name;
	u8 fl;//AH_*
	const char *in, *out;//what it reads , what it writes (always) , ss_word's . no memory
	u32 cycles;//0 : it says itself , by its arguments
	//the op , in the current block . its cycles (0 : cycles) ; AH_OWN : 0 when it didn't do it
	opnd (*lift)(lctx& L);
};
const aot_hle* aot_hle_no(u32 i);//the i th , 0 past the last
//aot_site.hle
enum : u8
{
	AHS_NONE,
	AHS_ON,//done here
	AHS_NO//not here : what the function leaves in a register it doesn't return is read after it (aot_prog.hno)
};
//the calls that can be (aot_prove , before the facts) ; what a line says of the function's code is looked at here
void aot_hle_mark(aot_prog& p);
//after aot_sums : those w/ something the entry doesn't write live after them become AHS_NO . true : there were some , the
//facts and all that has to be made again
bool aot_hle_refuse(aot_prog& p);
//the entry done at a site , 0 : none
const aot_hle* aot_hle_at(const aot_prog& p, const aot_site& s);
//.. when the function's code never runs from there
static INLINE const aot_hle* aot_hle_all(const aot_prog& p, const aot_site& s)
{
	const aot_hle* h = aot_hle_at(p, s);
	return h && !(h->fl & AH_OWN) ? h : 0;
}
void aot_hle_set(const char* w, sset* s);//of an entry's words
//lift_env.hle
bool aot_hle_lift(void* u, lctx& L, u16* own);
