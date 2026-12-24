#pragma once
#include "types.h"

//fps target (--fps-target 60|50|30|25 , after minicast's) : the first draw done or token interrupt after a copy to the xfb is
//held until the guest's time says that a frame at the target may be over . the rest isn't , but nothing passes one that is held :
//with a target all of the pe's draw dones , tokens and token interrupts go through this queue , in the gx's order
//
//from when : the first vi field start after the last held one was delivered , that is where the guest's next frame starts (it
//waits for the vblank , then draws) . 1/66 , 1/55 , 1/33 , 1/28 s after it is a little before the 1st (2nd) vblank from there :
//the guest catches exactly that one . counted from the last delivery itself each one would be a little earlier in its field than
//the one before , until one makes the vblank before : 33 frames a second w/ an uneven pace , not 30
//(50 / 25 are for a 50 hz vi , 60 / 30 for a 60 hz one)
//
//off (auto) : nothing here runs , pe.cpp as ever

//in the order of gx.h's GXF_*
enum
{
	PEG_FINISH = 1,
	PEG_TOKEN,//PE_TOKEN = tok
	PEG_TOKEN_INT
};

extern bool pe_gate_on;
//held ones delivered since the reset , the frames as the guest has them (--speed-log)
extern u32 pe_gate_frames;

//gx side : a copy to the xfb went by / how many did (what an entry is given as seq)
void pe_gate_xfb();
u32 pe_gate_seq();
//the gx is through with act , any thread . seq : pe_gate_seq when the gx came to it
void pe_gate_put(u32 act, u16 tok, u32 seq);
//cpu thread : delivers what may be . cheap w/ nothing queued
void pe_gate_run();
//drops what is queued (the gx parked) . all : the frame's start too , takes gc_cfg.fps_target
void pe_gate_reset(bool all);

//pe.cpp's , w/o the queue
void pe_do_finish();
void pe_do_token(u16 tok);
void pe_do_token_int();
