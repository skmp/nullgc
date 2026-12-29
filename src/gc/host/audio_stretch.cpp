//the sound's tempo , audio_stretch.h
#include "audio_stretch.h"
#include "gc/cpu_if.h"
#include <math.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define CYC_US (GEKKO_CLOCK / 1000000)
#define MS (WS_RATE / 1000)

//---- wsola ----
#define DEC 4//the search looks at every 4 frames' sum , then at the frames around the best
#define DEC_OV (WS_OV / DEC)
#define DEC_SEEK (WS_SEEK / DEC)

void ws_reset(wsola* w)
{
	memset(w, 0, sizeof(*w));
}

static void ring_put(wsola* w, const s16* lr, u32 n)
{
	for (; n; n--, lr += 2)
	{
		u32 i = w->wr++ % WS_N;
		w->in[i * 2] = lr[0];
		w->in[i * 2 + 1] = lr[1];
	}
	if (w->wr - w->first > WS_N)
		w->first = w->wr - WS_N;
}

static void ring_get(const wsola* w, u32 at, s16* lr, u32 n)
{
	u32 i = at % WS_N, k = n < WS_N - i ? n : WS_N - i;
	memcpy(lr, w->in + i * 2, k * 4);
	memcpy(lr + k * 2, w->in, (n - k) * 4);
}

void ws_in(wsola* w, const s16* lr, u32 n, u32 cap, u32 keep)
{
	bool over = ws_avail(w) + n > cap;
	if (over && w->play && !w->cut)
	{
		ring_get(w, w->rd, w->tail, WS_OV);
		w->cut = true;
		w->n_cut++;
	}
	ring_put(w, lr, n);
	w->rep = w->rep + (s32)n * 4 < WS_REP ? w->rep + (s32)n * 4 : WS_REP;
	if (over)
	{
		w->rd = w->wr - keep;
		w->want = (s64)w->rd << 16;
	}
}

static s64 dot(const s16* a, const s16* b, u32 n)
{
	//(n : a multiple of 8)
#ifdef __ARM_NEON
	int64x2_t s = vdupq_n_s64(0);
	for (u32 i = 0; i < n; i += 8)
	{
		int16x8_t x = vld1q_s16(a + i), y = vld1q_s16(b + i);
		s = vpadalq_s32(s, vmull_s16(vget_low_s16(x), vget_low_s16(y)));
		s = vpadalq_s32(s, vmull_s16(vget_high_s16(x), vget_high_s16(y)));
	}
	return vgetq_lane_s64(s, 0) + vgetq_lane_s64(s, 1);
#else
	s64 s = 0;
	for (u32 i = 0; i < n; i++)
		s += (s32)a[i] * b[i];
	return s;
#endif
}

//stereo -> one channel : l + r , or l - r (where the first cancels out) , d frames' sum
static void mono(const s16* lr, s16* m, u32 n, u32 d, bool side)
{
	for (; n; n--)
	{
		s32 s = 0;
		for (u32 i = 0; i < d; i++, lr += 2)
			s += side ? lr[0] - lr[1] : lr[0] + lr[1];
		*m++ = (s16)(s / (s32)(d * 2));
	}
}

//the n places in r (each len long) : the one most like t , the normalized correlation's square w/ its sign
static u32 best(const s16* t, const s16* r, u32 n, u32 len)
{
	u32 b = 0;
	f32 bs = -1e30f;
	s64 e = dot(r, r, len);
	for (u32 i = 0; i < n; i++)
	{
		f32 c = (f32)dot(t, r + i, len), s = c * fabsf(c) / ((f32)e + 1);
		if (s > bs)
		{
			bs = s;
			b = i;
		}
		e += (s32)r[i + len] * r[i + len] - (s32)r[i] * r[i];
	}
	return b;
}

//the place in lo .. hi to go on from , t : what would have come next
static u32 seek(const wsola* w, const s16* t, u32 lo, u32 hi)
{
	static s16 lr[(WS_SEEK + WS_OV + DEC * 2) * 2];
	s16 a[WS_OV], b[WS_SEEK + WS_OV + DEC * 2];
	u32 n = (hi - lo) / DEC + 1;
	ring_get(w, lo, lr, hi - lo + WS_OV);
	mono(t, a, DEC_OV, DEC, true);
	mono(t, b, DEC_OV, DEC, false);
	bool side = dot(a, a, DEC_OV) > dot(b, b, DEC_OV) * 16;
	mono(t, a, DEC_OV, DEC, side);
	mono(lr, b, n - 1 + DEC_OV, DEC, side);
	b[n - 1 + DEC_OV] = 0;
	u32 p = lo + best(a, b, n, DEC_OV) * DEC;
	//+-3 frames
	u32 l = p - lo > DEC - 1 ? p - (DEC - 1) : lo, h = hi - p > DEC - 1 ? p + DEC - 1 : hi;
	mono(t, a, WS_OV, 1, side);
	mono(lr + (l - lo) * 2, b, h - l + WS_OV, 1, side);
	b[h - l + WS_OV] = 0;
	return l + best(a, b, h - l + 1, WS_OV);
}

#define DRY_BACK (WS_OV * 3)
//goes on from another place (its first WS_OV frames , crossfaded , are out) , false : from here
static bool jump(wsola* w, s16* out, bool dry)
{
	u32 rd = w->rd;
	s32 d = (s32)(u32)(w->want >> 16) - (s32)rd;
	if (dry)
	{
		//the last DRY_BACK again , as long as that isn't slower than the lowest tempo in all
		s32 l = w->rep < DRY_BACK ? w->rep : DRY_BACK;
		d = -l < d ? -l : d;
		if (l < WS_OV * 2)
			return false;
	}
	//(WS_OV frames stay after the crossfade's)
	s32 hi = (s32)(w->wr - rd) - WS_OV * 2, lo = (s32)(w->first - rd);
	d = d < -WS_SEG ? -WS_SEG : d > 0 && d > hi ? (hi > 0 ? hi : 0)
	                                            : d;
	w->want = ((s64)rd << 16) + (s64)d * WS_ONE + (w->want & 0xFFFF);
	if (!w->cut && d >= -(WS_SEEK / 2) && d <= WS_SEEK / 2)
		return false;
	const s32 back = dry ? 0 : WS_SEEK / 2;
	hi = d + WS_SEEK - back < hi ? d + WS_SEEK - back : hi;
	lo = d - back > lo ? d - back : lo;
	if (hi < lo)
		return false;
	s16 t[WS_OV * 2];
	if (w->cut)
		memcpy(t, w->tail, sizeof(t));
	else
		ring_get(w, rd, t, WS_OV);
	u32 p = seek(w, t, rd + lo, rd + hi);
	ring_get(w, p, out, WS_OV);
	for (u32 i = 0; i < WS_OV; i++)
		for (u32 c = 0; c < 2; c++)
		{
			s32 o = t[i * 2 + c];
			out[i * 2 + c] = (s16)(o + (out[i * 2 + c] - o) * (s32)i / WS_OV);
		}
	w->rd = p + WS_OV;
	if (dry)
		w->want = (s64)p << 16;
	if (!w->cut && (s32)(rd - p) > 0)
		w->rep = w->rep > (s32)(rd - p) ? w->rep - (s32)(rd - p) : 0;
	w->cut = false;
	w->n_jump++;
	return true;
}

static void fade_in(wsola* w, s16* lr, u32 n)
{
	for (; n && w->fade; n--, w->fade--, lr += 2)
	{
		lr[0] = (s16)(lr[0] * (s32)(WS_FADE - w->fade) / WS_FADE);
		lr[1] = (s16)(lr[1] * (s32)(WS_FADE - w->fade) / WS_FADE);
	}
}

u32 ws_out(wsola* w, s16* out, u32 n, u32 tempo, bool dry, bool stop)
{
	u32 k = 0;
	if (!w->play)
	{
		w->play = true;
		w->fade = WS_FADE;
		w->want = (s64)w->rd << 16;
		w->seg = 0;
	}
	while (n - k >= WS_OV)
	{
		//(WS_OV frames are always left : the next jump's , or the fade out's)
		u32 a = ws_avail(w) - WS_OV, c = n - k;
		bool end = !a && dry, j = false;
		//(nothing left to play , and it is far enough ahead of the tempo : now , not at the end of the WS_SEG)
		if (w->seg >= WS_SEG || w->cut || end || (!a && (s32)(w->rd - (u32)(w->want >> 16)) > WS_OV * 2))
		{
			if (!stop || !end)
				j = jump(w, out + k * 2, end);
			w->seg = 0;
			if (!j && end)
			{
				ring_get(w, w->rd, out + k * 2, WS_OV);
				fade_in(w, out + k * 2, WS_OV);
				for (u32 i = 0; i < WS_OV * 2; i++)
					out[k * 2 + i] = (s16)(out[k * 2 + i] * (s32)(WS_OV - 1 - i / 2) / WS_OV);
				w->rd += WS_OV;
				w->play = false;
				w->n_gap++;
				return k + WS_OV;
			}
		}
		if (j)
			c = WS_OV;
		else
		{
			c = a < c ? a : c;
			c = WS_SEG - w->seg < c ? WS_SEG - w->seg : c;
			if (!c)
				break;
			ring_get(w, w->rd, out + k * 2, c);
			w->rd += c;
		}
		fade_in(w, out + k * 2, c);
		w->seg += c;
		w->want += (s64)c * tempo;
		k += c;
	}
	return k;
}

//---- the host's side ----
//the guest's speed over the last SPD_N steps of a field's time (a paced guest runs a field at once , then sleeps) ,
//or SPD_US when that takes longer
#define SPD_N 12
#define SPD_CYC (GEKKO_CLOCK / 60)
#define SPD_US 100000
//the least that waits in all over the last FLR_N steps is held at lo + WS_OV + SPARE , made up for over half a second
#define FLR_N 6
#define SPARE (3 * MS)
//within 3% of the console it plays at 1.0 (w/o a limit up to 6% above , while not much waits) , when too little waits 5%
//slower
#define NEAR (WS_ONE * 3 / 100)
#define REFILL (WS_ONE * 95 / 100)
//a paced guest's sleep at one end of the SPD_N steps looks like that much less speed : not believed while enough waits (each
//time a little slower for nothing , and w/ a limit what then waits more stays)
#define ASLEEP (WS_ONE * 8 / 100)
//w/ the guest on the queue's clock : more than that too much , till it's even , over half a second , 2% .. 15% faster
#define DRAIN (12 * MS)
#define DRAIN_FILL (12 * MS)
//and a stall as long as this is made up w/o a repeat
#define SPARE_OWN (8 * MS)
//more than that waits here : the oldest goes , down to KEEP (at tempos over 1.0 : that many times as much)
#define CAP (80 * MS)
#define KEEP (30 * MS)
//a slow guest's , or after a gap , begins w/ more (the first stall has something to repeat) , each gap soon after another
//w/ START_STEP more : few long ones when it's slower than WS_MIN
#define START_SLOW (40 * MS)
#define START_STEP (10 * MS)
#define START_MAX (70 * MS)
//no sound for that much of the guest's time , and it isn't late : it has ended
#define ENDED (GEKKO_CLOCK / 40)

static struct
{
	ast_write_fn* write;
	ast_level_fn* level;
	u32 lo;
	wsola w;
	u32 tempo, lt_lo, lt_hi;
	//the last SPD_N steps' ends , [n_st % SPD_N] the oldest
	u64 st_us[SPD_N], st_cyc[SPD_N];
	u32 n_st, speed;
	u32 flr[FLR_N], flr_now;
	bool refill, drain;
	bool due, own;//the guest is held by the queue's clock , and on time
	s32 even, in_n;//what would wait right before a push w/ the guest on time (1/16 frames , smoothed) , the last push's frames
	u32 start;//waits for that many , 0 : the usual
	u64 on_us;//plays since
	u64 in_us, in_cyc;//the last push
	//-> WS_RATE , linear
	u32 rate, pos;
	s16 pl, pr;
} A;

void ast_reset()
{
	ast_write_fn* wr = A.write;
	ast_level_fn* lv = A.level;
	u32 lo = A.lo;
	memset(&A, 0, sizeof(A));
	A.write = wr;
	A.level = lv;
	A.lo = lo;
	A.tempo = A.speed = WS_ONE;
	A.lt_lo = ~0u;
	A.flr_now = ~0u;
	for (u32 i = 0; i < FLR_N; i++)
		A.flr[i] = ~0u;
}

void ast_open(ast_write_fn* write, ast_level_fn* level, u32 lo)
{
	A.write = write;
	A.level = level;
	A.lo = lo;
	ast_reset();
}

u32 ast_speed()
{
	return A.speed;
}

const wsola* ast_ws()
{
	return &A.w;
}

bool ast_range(u32* lo, u32* hi)
{
	bool r = A.lt_lo <= A.lt_hi;
	*lo = (A.lt_lo * 100ull + WS_ONE / 2) >> 16;
	*hi = (A.lt_hi * 100ull + WS_ONE / 2) >> 16;
	A.lt_lo = ~0u;
	A.lt_hi = 0;
	return r;
}

bool ast_full()
{
	//(a tempo below 1.0 fills the queue itself , and what is too much makes it faster : the guest isn't held for that)
	return !A.due && A.tempo >= WS_ONE && A.level() + ws_avail(&A.w) > A.lo + WS_OV + SPARE + 24 * MS;
}

static u32 speed_from(u32 i, u64 us, u64 cyc)
{
	u64 du = us - A.st_us[i], v = du ? ((cyc - A.st_cyc[i]) << 16) / (du * CYC_US) : WS_ONE;
	return v > WS_ONE * 100 ? WS_ONE * 100 : (u32)v;
}

//a step's end : the speed , the floor -> the tempo
static void step(u64 us, u64 cyc)
{
	if (A.n_st)
		A.speed = speed_from(A.n_st < SPD_N ? 0 : A.n_st % SPD_N, us, cyc);
	A.st_us[A.n_st % SPD_N] = us;
	A.st_cyc[A.n_st % SPD_N] = cyc;
	//(+ SPD_N : the oldest's place stays told from the start's)
	A.n_st = A.n_st + 1 < SPD_N * 2 ? A.n_st + 1 : SPD_N;
	A.flr[A.n_st % FLR_N] = A.flr_now;
	A.flr_now = ~0u;
}

static s32 lim(s32 v, s32 lo, s32 hi)
{
	return v < lo ? lo : v > hi ? hi
	                            : v;
}

static void control(u64 us, u64 cyc, bool limit)
{
	u32 last = (A.n_st + SPD_N - 1) % SPD_N;
	if (!A.n_st || cyc - A.st_cyc[last] >= SPD_CYC || us - A.st_us[last] >= SPD_US)
		step(us, cyc);
	else if (us - A.st_us[last] > 25000)
	{
		//slower already than the last steps say
		u32 v = speed_from(A.n_st < SPD_N ? 0 : A.n_st % SPD_N, us, cyc);
		A.speed = v < A.speed ? v : A.speed;
	}
	u32 f = A.flr_now;
	for (u32 i = 0; i < FLR_N; i++)
		f = A.flr[i] < f ? A.flr[i] : f;
	s32 t = (s32)A.speed, want = (s32)(A.lo + WS_OV + SPARE);
	s32 e = f == ~0u ? 0 : (s32)f - want;
	//(on time : whatever the last steps say)
	if (A.own)
		e = A.even / 16 - want - (SPARE_OWN - SPARE);
	if (A.own || (t > WS_ONE - (e < 0 ? NEAR : ASLEEP) && (limit || (t < WS_ONE + NEAR * 2 && e < 20 * MS))))
	{
		A.refill = e < (A.refill ? 0 : -(s32)(SPARE / 2));
		A.drain = A.own && e > (A.drain ? 0 : DRAIN);
		t = A.refill ? REFILL : WS_ONE;
		if (A.drain)
			t += lim(e * (WS_ONE / (WS_RATE / 2)), WS_ONE / 50, WS_ONE * 15 / 100);
	}
	else
	{
		A.drain = false;
		t += (s32)((s64)e * WS_ONE / (WS_RATE / 2));
	}
	s32 top = A.drain ? WS_ONE * 23 / 20 : limit ? WS_ONE
	                                             : WS_MAX;
	t = t < (s32)WS_MIN ? (s32)WS_MIN : t > top ? top
	                                            : t;
	A.tempo = (u32)t;
}

void ast_pump(u64 us, u64 cyc, bool limit, s32 late)
{
	u32 q = A.level(), a = ws_avail(&A.w), up = A.tempo > WS_ONE ? A.tempo : WS_ONE;
	A.due = late != AST_NO_LATE;
	if (A.w.play)
	{
		u32 f = q + (u32)(((u64)a << 16) / up);
		A.flr_now = f < A.flr_now ? f : A.flr_now;
		//(frames of the guest's since the last push : in no push yet)
		const u64 s = (cyc - A.in_cyc) / (GEKKO_CLOCK / WS_RATE);
		if (late < SPARE_OWN && s < (u32)A.in_n + 2 * MS)
		{
			const s32 v = ((s32)f + (s32)s - A.in_n + late) * 16;
			A.even = A.own ? A.even + (v - A.even) / 4 : v;
			A.own = true;
		}
	}
	//(later than that : too little may be left till these come , as w/o it)
	A.own = A.own && A.w.play && late < SPARE_OWN;
	control(us, cyc, limit);
	if (!A.w.play)
	{
		u32 n = A.start ? A.start : A.speed < WS_ONE - NEAR ? START_SLOW
		                                                    : A.lo + WS_OV + SPARE;
		//(even from the start : what came early , this push too , is on top)
		if (A.due && n < START_SLOW)
			n = A.lo + WS_OV + SPARE_OWN + A.in_n + (u32)lim(-late, 0, 40 * MS);
		if (a < n)
			return;
		A.on_us = us;
	}
	u64 dc = cyc - A.in_cyc;
	bool stop = dc > ENDED && dc >= (us - A.in_us) * CYC_US * 9 / 10;
	//(what is to be left out has to be here still)
	const u32 fill = A.lo + (A.drain ? DRAIN_FILL : AST_FILL);
	while (q + WS_OV <= fill)
	{
		s16 o[512 * 2];
		u32 n = fill - q;
		n = ws_out(&A.w, o, n < 512 ? n : 512, A.tempo, q < A.lo, stop);
		if (!n)
			break;
		A.lt_lo = A.tempo < A.lt_lo ? A.tempo : A.lt_lo;
		A.lt_hi = A.tempo > A.lt_hi ? A.tempo : A.lt_hi;
		A.write(o, n, WS_RATE);
		q += n;
		if (!A.w.play)
		{
			if (stop)
				A.start = 0;
			else
			{
				A.start = !A.start || us - A.on_us > 1000000 ? START_SLOW : A.start + START_STEP;
				A.start = A.start < START_MAX ? A.start : START_MAX;
				A.flr_now = 0;
			}
			break;
		}
	}
}

static void in(const s16* lr, u32 n)
{
	u32 up = A.tempo > WS_ONE ? A.tempo : WS_ONE;
	ws_in(&A.w, lr, n, (u32)((u64)CAP * up >> 16), (u32)((u64)KEEP * up >> 16));
}

void ast_push(const s16* lr, u32 frames, u32 rate, u64 us, u64 cyc, bool limit, s32 late)
{
	A.in_n = (s32)((u64)frames * WS_RATE / rate);
	if (rate != A.rate)
	{
		A.rate = rate;
		A.pos = 0;
	}
	s16 o[256 * 2];
	u32 k = 0, d = (u32)(((u64)rate << 16) / WS_RATE);
	for (; frames && rate == WS_RATE; lr += k * 2, frames -= k)
	{
		k = frames < 256 ? frames : 256;
		in(lr, k);
	}
	for (k = 0; frames; frames--, lr += 2)
	{
		for (; A.pos < 0x10000; A.pos += d)
		{
			o[k * 2] = (s16)(A.pl + (s32)(((s64)(lr[0] - A.pl) * A.pos) >> 16));
			o[k * 2 + 1] = (s16)(A.pr + (s32)(((s64)(lr[1] - A.pr) * A.pos) >> 16));
			if (++k == 256)
			{
				in(o, k);
				k = 0;
			}
		}
		A.pos -= 0x10000;
		A.pl = lr[0];
		A.pr = lr[1];
	}
	if (k && rate != WS_RATE)
		in(o, k);
	A.in_us = us;
	A.in_cyc = cyc;
	ast_pump(us, cyc, limit, late);
}
