//the picture's lock to the game's fields , cb_sync.h
#include "cb_sync.h"

cb_sync cb_sy;

void cb_sync_mode(cb_sync* s, u32 ht, u32 vt, u32 fp, bool il)
{
	s->ht = ht;
	s->vt = vt;
	s->fp = fp;
	s->il = il;
	s->st = CB_SYNC_OFF;
	s->q = 0;
	s->ok = s->n = 0;
	//(a switch : its vsyncs)
	s->skip = CB_SYNC_N;
}

//27 mhz pixels , a line of ht of them (15 khz : a half line , each pixel there is two)
u64 cb_sync_want(const cb_sync* s)
{
	return CB_SYNC_EARLY + (u64)s->fp * s->ht * 18;
}

const char* cb_sync_name(const cb_sync* s)
{
	static const char* const n[] = { "not locked (another rate , or pixels a line off the standard)", "not locked (waits for full speed)", "not locked yet", "locked" };
	return n[s->st];
}

//-m/2 .. m/2
static s64 mid(s64 v, s64 m)
{
	v %= m;
	return v > m / 2 ? v - m : v < -m / 2 ? v + m
	                                      : v;
}

static void again(cb_sync* s, u32 skip)
{
	s->n = 0;
	s->skip = skip > s->skip ? skip : s->skip;
}

void cb_sync_vs(const cb_sync* s, cb_sync_in* in, u64 vs, u32 vi, bool same)
{
	const u64 line = (u64)s->ht * 18, p = line * s->vt;
	const s64 d = (s64)(in->now - vs);
	in->vs = vs;
	//none for that long : a switch of the mode , or no raster
	in->vs_ok = same && d < (s64)(p + p / 2);
	//VI_STATUS's field is the one to come from the picture's end on : before the next vsync that's not the last's any more
	const bool past = (vi & 0x7FF) >= (s->vt > 575 ? 288u : 240u) && d > (s64)(p / 2);
	in->vs_low = ((vi >> 12 & 1) != 0) != past;
}

s32 cb_sync_field(cb_sync* s, const cb_sync_in* in)
{
	if (!in->due || !s->ht || in->ht != s->ht || in->vt != s->vt)
	{
		//(a vi that is off for a while says nothing , as in cb_hdmi)
		if (in->due && s->ht && !in->ht)
		{
			again(s, 1);
			return 0;
		}
		s->st = CB_SYNC_OFF;
		s->q = 0;
		s->ok = 0;
		again(s, 0);
		return 0;
	}
	const s64 p = (s64)s->ht * s->vt * 18;
	const bool two = s->il && in->il;
	const s64 q = two ? 2 * p : p, late = (s64)(in->now - in->off - in->at);
	if ((u64)q != s->q || in->off != s->off || late > p)
	{
		//time was given up : by whole ones nothing has moved , but it's no time to trim
		s->n_slip += s->q && in->off != s->off;
		if (s->st == CB_SYNC_LOCK)
			s->n_lost++;
		s->st = CB_SYNC_WAIT;
		s->ok = 0;
		again(s, 1);
	}
	s->q = (u64)q;
	s->off = in->off;
	if (++s->ok < CB_SYNC_OK)
		return 0;
	if (s->st == CB_SYNC_LOCK && late > CB_SYNC_EARLY)
		s->n_late++;
	if (s->skip)
	{
		s->skip--;
		return 0;
	}
	if (!in->vs_ok)
	{
		again(s, 1);
		return 0;
	}
	s64 e = mid((s64)(in->vs - in->off - in->at - cb_sync_want(s)) + (two && in->vs_low != in->low ? p : 0), q);
	if (s->st == CB_SYNC_MOVE)
	{
		//(half of it away : one way , then on)
		if (s->dir * e < -q / 4)
			e += s->dir * q;
		if (s->dir * e > CB_SYNC_NEAR)
		{
			s->n_move++;
			return -2 * s->dir;
		}
		s->st = CB_SYNC_WAIT;
		again(s, CB_SYNC_SKIP);
		return 0;
	}
	if (!s->n)
	{
		s->e0 = e;
		s->sum = 0;
	}
	const s64 d = mid(e - s->e0, q);
	if (d > CB_SYNC_SF * 8 || d < -CB_SYNC_SF * 8)
	{
		//(one that was read wrong , or it did move)
		again(s, 0);
		return 0;
	}
	s->sum += d;
	if (++s->n < CB_SYNC_N)
		return 0;
	s->n = 0;
	const s64 a = mid(s->e0 + s->sum / CB_SYNC_N, q), b = a < 0 ? -a : a;
	s->err = a;
	if (s->st == CB_SYNC_LOCK)
	{
		if (b <= CB_SYNC_OUT)
			return 0;
		if (b > CB_SYNC_LOST)
		{
			s->n_lost++;
			s->st = CB_SYNC_WAIT;
			return 0;
		}
	}
	else if (b > CB_SYNC_NEAR)
	{
		s->st = CB_SYNC_MOVE;
		s->dir = a < 0 ? -1 : 1;
		return 0;
	}
	else if (b <= CB_SYNC_IN)
	{
		s->st = CB_SYNC_LOCK;
		return 0;
	}
	//one frame
	s->n_trim++;
	again(s, CB_SYNC_SKIP);
	return a < 0 ? 1 : -1;
}
