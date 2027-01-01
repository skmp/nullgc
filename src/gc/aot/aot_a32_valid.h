#pragma once
//finished A32 code against the function it was made of (docs/dynarec/AOT.md , the checker of finished code) . av_rows : what the
//passes behind the allocator have made of its rows . av_check : the bytes , wherever they are , against those rows : both
//sides' registers , frame , context , memory and clock are followed block by block as values with a name . nothing is asked of
//a32_enc , a32_emit or the passes
#include "aot_nat.h"
#include <chrono>

struct av_code
{
	const u8* p;//.. of offset 0 : the function's bytes are at p + at
	u32 at, len;
	const u32* boff;//offsets : where its blocks are , where each row's code ends (by node)
	const u32* rend;
	const an_site* site;//what C knows of its calls . by at
	u32 ns;
	const u64* sm;//.. their maps
	const an_rel* rel;//words somebody else fills in , what they mean . by at . the rest is as it stands there
	u32 nr;
	const nir_conv* cv;
	const an_tab* tab;//its tables , their words (offsets)
	const u32* tw;
	struct entry
	{
		u32 id, at;
		bool after;
	};
	const entry* ent;//places it may be entered at : before or behind a row
	u32 ne;
	const an_lay* lay;
	const an_reloc* relo;//calls of C : their words are ANB_CALL's . by at
	u32 nrelo;
	const an_flt* flt;//accesses that may fault . by at
	u32 nflt;
};
//false : err has the block , the row and what isn't so
bool av_rows(const nfn& was, const nfn& f, char* err, u32 errcap);
bool av_check(const nfn& f, const av_code& c, char* err, u32 errcap);
//the linked module m , its bytes at p , for address at (m.c's own , or a file's that is loaded and relocated) : where all branches and
//tables of its functions lead to , thunks between conventions . what is in the functions besides is av_check's
bool av_image(const an_mod& m, const u8* p, u64 at, char* err, u32 errcap);
//(tests) gets what each of them has found right , to break it
struct av_taps
{
	void (*rows)(const nfn& was, const nfn& f);
	void (*code)(const nfn& f, const av_code& c);
	void (*image)(const an_mod& m);
};
extern av_taps av_tap;
struct av_stat
{
	u64 fns, blocks, rows, ways, again, us;
};
extern av_stat av_st;
struct av_clock//av_st.us
{
	const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
	~av_clock()
	{
		av_st.us += (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
	}
};
