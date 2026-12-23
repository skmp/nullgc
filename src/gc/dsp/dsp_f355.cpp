//hle of the audio ucode whose mails are 0xF355xxxx : the protocol and the voices' progress , no sound
//(the mixed buffers are silence) . made from what the game does w/ it and what the ucode answers
//
//cpu -> ucode : a count mail (w/ a cpu interrupt) , then that many words = a command , bits 29:24 of word 0 what
//	1 : setup , word 0 lo = voices , then main memory pointers : voice blocks , mixer tables , sample decoder
//		tables , effect blocks
//	2 : mix a frame , word 0 bits 23:16 = subframes , lo = level , then the l and r output buffers
//	(others move tables around , nothing we keep : answered)
//	count 0 : go , 2 words follow , a bit per voice : the voice blocks are ready for the next subframe
//ucode -> cpu : pairs , a task mail (0xDCD1xxxx) w/ DSPINT , when that was read 0xF355xxxx w/o one
//	up : TASK_INIT , 0x1111 ; a command done : TASK_REQ , its word 0 hi ; a subframe done : TASK_REQ , 0xFF00 | n
//	(from 1) , the ucode then waits for the next go ; a frame done : TASK_YIELD alone , it waits for the answer
#include "dsp.h"
#include "dsp_core.h"
#include "dsp_hle.h"
#include "gc/gc_context.h"
#include "gc/mem/gmem.h"
#include "gc/sched.h"

#define f355 (gc_ctx()->dsp.hle.f355)

#define F355_MAIL 0xF3550000
#define F355_UP 0x1111
#define F355_SUB 0xFF00
#define SUB_FRAMES 80//samples a channel , ~2.5 ms

#define CMD_SETUP 1
#define CMD_MIX 2

//time to mix a subframe , gekko cycles , an estimate from the length of the ucode's loops (6 a dsp cycle)
#define MIX_CYC (10000 * 6)
#define MIX_VOICE_CYC (2000 * 6)

//voice block , 0x180 bytes in main memory , the ucode reads it all and writes 0x100 back , byte offsets
//(big endian u16s , 32 : a u32)
#define VOX_SIZE 0x180
#define VOX_BACK 0x100
#define VOX_ON 0x00
#define VOX_END 0x02//the ucode sets it : played out , or its stop faded out
#define VOX_PITCH 0x04//4.12 samples a output sample
#define VOX_START 0x08//start from the top , the ucode clears it
#define VOX_LOOPED 0x0A//ucode : the last sample was reached
#define VOX_PAUSE 0x0C
#define VOX_BUS 0x10//6 of them , 8 bytes : destination , target volume , volume , target delay << 8 | delay
#define VOX_BUS_N 6
#define VOX_AUTO_VOL 0x54//volume , one pan/volume set instead of the buses ..
#define VOX_AUTO_TGT 0x56
#define VOX_AUTO 0x58//.. when this is set
#define VOX_AUTO_LATCH 0x5A//ucode : the last one
#define VOX_FRAC 0x60//ucode : sample position's fraction , 0.12
#define VOX_POS 0x68//32 , ucode : sample position
#define VOX_LEFT 0x74//32 , ucode : samples to the end (a stream : the cpu sets it)
#define VOX_TYPE 0x100//5 , 9 adpcm , 8 , 16 pcm , 32 , 33 a stream , else generated
#define VOX_LOOP 0x102
#define VOX_STOP 0x10A//the cpu sets it : fade out , then end
#define VOX_LOOP_POS 0x110//32
#define VOX_LAST 0x114//32 , samples (a stream : its ring's , hi half)

static u32 v16(const u8* v, u32 o)
{
	return (v[o] << 8) | v[o + 1];
}

static void w16(u8* v, u32 o, u32 d)
{
	v[o] = (u8)(d >> 8);
	v[o + 1] = (u8)d;
}

static u32 v32(const u8* v, u32 o)
{
	return (v16(v, o) << 16) | v16(v, o + 2);
}

static void w32(u8* v, u32 o, u32 d)
{
	w16(v, o, d >> 16);
	w16(v, o + 2, d);
}

//n samples of a sound w/ an end , VOX_END (and silence) from there on if it doesn't loop
static void vox_sample(u8* v, u32 n)
{
	u32 last = v32(v, VOX_LAST);
	u32 pos = v32(v, VOX_POS);
	if (v16(v, VOX_START))
	{
		pos = 0;
		w16(v, VOX_LOOPED, 0);
	}
	while (n)
	{
		if (v16(v, VOX_LOOPED) || pos >= last)
		{
			w16(v, VOX_LOOPED, 0);
			pos = v32(v, VOX_LOOP_POS);
			//an empty loop never gets anywhere , the ucode hangs on one
			if (!v16(v, VOX_LOOP) || pos >= last)
			{
				w16(v, VOX_END, 1);
				pos = last;
				break;
			}
		}
		u32 t = last - pos;
		if (t > n)
			t = n;
		pos += t;
		n -= t;
		if (pos == last)
			w16(v, VOX_LOOPED, 1);
	}
	w32(v, VOX_POS, pos);
	w32(v, VOX_LEFT, last - pos);
}

//n samples from a ring in main memory the cpu fills , VOX_LEFT counts down to the stream's end
static void vox_stream(u8* v, u32 n)
{
	u32 left = v32(v, VOX_LEFT);
	if (left < n)
	{
		w16(v, VOX_POS, v16(v, VOX_POS) + left);
		w16(v, VOX_LEFT + 2, 0);
		w16(v, VOX_END, 1);
		return;
	}
	w32(v, VOX_LEFT, left - n);
	u32 ring = v16(v, VOX_LAST);
	u32 pos = v16(v, VOX_POS);
	pos = pos + n > ring ? pos + n - ring : pos + n;
	w16(v, VOX_POS, pos);
}

//volumes : steps to the targets , a stop halves them every subframe until they are 0
static void vox_volume(u8* v)
{
	bool stop = v16(v, VOX_STOP) != 0;
	u32 a = v16(v, VOX_AUTO);
	w16(v, VOX_AUTO_LATCH, a);
	if (a)
	{
		if (stop)
		{
			w16(v, VOX_AUTO_TGT, v16(v, VOX_AUTO_VOL) >> 1);
			if (v16(v, VOX_AUTO_TGT) == 0)
				w16(v, VOX_END, 1);
		}
		w16(v, VOX_AUTO_VOL, v16(v, VOX_AUTO_TGT));
		return;
	}
	if (stop)
	{
		u32 sum = 0;
		for (u32 i = 0; i < VOX_BUS_N; i++)
		{
			u32 b = VOX_BUS + i * 8;
			u32 t = v16(v, b + 4) >> 1;
			w16(v, b + 2, t);
			sum += t;
		}
		if (sum == 0)
			w16(v, VOX_END, 1);
	}
	for (u32 i = 0; i < VOX_BUS_N; i++)
	{
		u32 b = VOX_BUS + i * 8;
		u32 d = v[b + 7], dt = v[b + 6];
		if (d != dt)
			v[b + 7] = (u8)(d < dt ? d + 1 : d - 1);
		//no destination : the volume stays
		if (v16(v, b))
			w16(v, b + 4, v16(v, b + 2));
	}
}

static void vox_run(u32 pa)
{
	u8 v[VOX_SIZE];
	g_copy_out(v, pa, VOX_SIZE);
	if (!v16(v, VOX_ON) || v16(v, VOX_END))
		return;
	bool pause = v16(v, VOX_PAUSE) != 0;
	if (!pause)
	{
		u32 type = v16(v, VOX_TYPE);
		u32 t = v16(v, VOX_FRAC) + v16(v, VOX_PITCH) * SUB_FRAMES;
		if (type == 32)
			vox_stream(v, SUB_FRAMES);
		else
		{
			w16(v, VOX_FRAC, t & 0xFFF);
			if (type == 33)
				vox_stream(v, t >> 12);
			else if (type == 5 || type == 8 || type == 9 || type == 16)
				vox_sample(v, t >> 12);
		}
	}
	vox_volume(v);
	if (!pause)
		w16(v, VOX_START, 0);
	g_copy_in(pa, v, VOX_BACK);
}

static bool vox_mask(u32 i)
{
	return (f355.mask[i >> 5] << (i & 31)) >> 31;
}

static u32 vox_pa(u32 i)
{
	return (f355.vox + i * VOX_SIZE) & RAM_MASK;
}

//a subframe : it starts w/ the go , what it wrote shows when it is done
static void sub_start()
{
	f355.go = 0;
	f355.mixing = 1;
	u32 n = 0;
	for (u32 i = 0; i < f355.vox_n; i++)
		n += vox_mask(i);
	hle_work(MIX_CYC + n * MIX_VOICE_CYC);
}

static void f355_next();

static void sub_done()
{
	f355.mixing = 0;
	for (u32 i = 0; i < f355.vox_n; i++)
	{
		u32 pa = vox_pa(i);
		if (vox_mask(i) && pa <= RAM_SIZE - VOX_SIZE)
			vox_run(pa);
	}
	for (u32 i = 0; i < 2; i++)
	{
		u32 pa = f355.out[i] & RAM_MASK;
		if (pa <= RAM_SIZE - SUB_FRAMES * 2)
			g_fill(pa, 0, SUB_FRAMES * 2);
		f355.out[i] += SUB_FRAMES * 2;
	}
	//over translated code : out to the dispatcher , as the aram dma
	if (gmem_dirty_pending())
		sched_break();
	f355.sub++;
	hle_send(TASK_REQ, true);
	hle_send(F355_MAIL | F355_SUB | f355.sub, false);
	if (f355.sub == f355.sub_n)
	{
		hle_send(TASK_YIELD, true);
		f355.yield = 1;
	}
	f355_next();
}

static void f355_cmd(const u32* w)
{
	u32 c = (w[0] >> 24) & 0x3F;
	if (c == CMD_MIX)
	{
		f355.sub = 0;
		f355.sub_n = (w[0] >> 16) & 0xFF;
		f355.out[0] = w[1];
		f355.out[1] = w[2];
		return;
	}
	if (c == CMD_SETUP)
	{
		f355.vox_n = w[0] & 0xFFFF;
		//the go has a bit for 64
		if (f355.vox_n > 64)
			f355.vox_n = 64;
		f355.vox = w[1];
	}
	hle_send(TASK_REQ, true);
	hle_send(F355_MAIL | (w[0] >> 16), false);
}

//the ucode's main loop : the frame's next subframe once the cpu let it , else the next command
static void f355_next()
{
	while (!f355.mixing && !f355.yield)
	{
		if (f355.sub != f355.sub_n)
		{
			if (f355.go)
				sub_start();
			return;
		}
		if (f355.q_n == 0 || f355.q_n < f355.q[0] + 1)
			return;
		u32 w[32] = {};
		u32 n = f355.q[0] + 1;
		memcpy(w, f355.q + 1, (n - 1) * sizeof(u32));
		f355.q_n -= n;
		memmove(f355.q, f355.q + n, f355.q_n * sizeof(u32));
		f355_cmd(w);
	}
}

static void f355_init()
{
	hle_send(TASK_INIT, true);
	hle_send(F355_MAIL | F355_UP, false);
}

static void f355_mail(u32 m)
{
	if (f355.rx_want)
	{
		f355.rx_want--;
		if (f355.rx_go)
		{
			f355.mask[1 - f355.rx_want] = m;
			if (f355.rx_want == 0)
				f355.go = 1;
		}
		else
			f355.q[f355.q_n++] = m;
	}
	else if (f355.yield && (m >> 16) == (TASK_CONT >> 16))
	{
		if (m != TASK_CONT)
			printf("dsp: f355 : task mail 0x%08X , ucode switches aren't done\n", m);
		f355.yield = 0;
	}
	else if (m == 0)
	{
		f355.rx_go = 1;
		f355.rx_want = 2;
	}
	else if (m < 32 - f355.q_n)
	{
		f355.rx_go = 0;
		f355.rx_want = m;
		f355.q[f355.q_n++] = m;
	}
	else
		printf("dsp: f355 : unexpected mail 0x%08X\n", m);
	f355_next();
}

//it only says a command's count is in the mailbox
static void f355_cpu_int()
{
}

static void f355_poll()
{
}

const hle_ucode hle_f355 = { 0xAFBD7E95, "f355 (no sound)", f355_init, f355_mail, f355_cpu_int, f355_poll, sub_done };
