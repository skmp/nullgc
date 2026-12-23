#pragma once
#include "types.h"

//hle core internals , between dsp_hle.cpp and the per ucode hles

//per ucode hle , identified by the crc32 of the iram image
struct hle_ucode
{
	u32 crc;
	const char* name;
	void (*init)();
	void (*mail)(u32 m);
	void (*cpu_int)();
	void (*poll)();//the cpu polls the dsp mailbox (empty)
	void (*work)();//what hle_work started is done , 0 if it never does
};
extern const hle_ucode hle_f355;//dsp_f355.cpp

//ucode task protocol : ucode -> cpu , w/ DSPINT
#define TASK_INIT 0xDCD10000//it is up
#define TASK_REQ 0xDCD10004//a request to the task's owner , what it wants is the next mail
#define TASK_YIELD 0xDCD10005//it may be swapped out , it waits for an answer
//cpu -> ucode , the answers to a yield
#define TASK_CONT 0xCDD10003//go on , any other task mail switches the ucode

//queue a mail to the cpu , irq : DSPINT comes w/ it
void hle_send(u32 mail, bool irq);
//the ucode computes for cyc gekko cycles , then its work() is called , mails still come and go meanwhile
void hle_work(u32 cyc);
