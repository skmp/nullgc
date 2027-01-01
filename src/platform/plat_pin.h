#pragma once
#include "plat.h"

//2 cpus (the de10-nano) : each of the two threads that never sleep on its own , as minicast does . the cpu thread on 1 , the gx
//thread on 0 , where linux has the devices' interrupts . plat_pins_on : before any thread runs , false : not 2 cpus , plat_thread_pin
//does nothing then . threads made by a pinned one are free
#define PIN_CPU 1
#define PIN_GX 0
bool plat_pins_on();
void plat_thread_pin(u32 cpu);
