#pragma once
//an access of native code that met something else than ram (docs/dynarec/AOT-FILE.md 4) : its instruction becomes a branch to a stub made
//for it while it runs . what its word says , the stub's code (aot_patch.cpp) ; who makes one and what C does is in aot_run.cpp
#include "gc/jit/cbuf.h"

//what an access says : from or to where , what , how wide
struct ap_acc
{
	bool ok, ld, sx, fp;//fp : r is an s register
	bool dup;//the word into both halves of r's double (r its low one)
	bool up, x;//address = rn +- (x : rm << sh , else imm)
	u8 n, k;//bytes of a word , how many . the highest one in host memory is the guest's first
	u8 r;//the first register
	u8 rn, rm, sh;
	u32 imm;
};
ap_acc ap_decode(u32 w);

#define AP_SLOT 256//bytes a stub , a multiple of it
#define AP_HEAD AP_SLOT//in front of the first one : what all of them call C by (ap_common)
struct ap_site
{
	u32 w;//what stood there
	u32 on;//the address behind it
	u32 common;
	bool pipe;//a store that may go to the pipe right here : no position is held over it
	bool first;//.. looked for before ram
	bool c;//always by C (--aot-count)
	bool dead;//nobody behind it reads the flags as they are now (ap_dead)
	u32 cnt;//address of 2 words : how often it went on by itself , to the pipe and to ram . not in here : code nobody writes to
};
//the code behind an access , e : its end , sb : where the stubs begin (a branch there is an access too) . all four flags are made anew
//before anybody may read one : what isn't known to do w/o them reads them
bool ap_dead(const u8* p, const u8* e, const u8* sb);
//the stub , c.at its address . it leaves every register and the flags (but dead ones) as the access would . false : no such access
bool ap_stub(cbuf& c, const ap_acc& a, const ap_site& s);
//calls fn(an_regs* , the address in the stub it came from) : as they were at the access , and back as it left them
void ap_common(cbuf& c, u32 fn);
