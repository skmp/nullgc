#pragma once
#include "types.h"
//init emulation , reads gc_cfg , false if it can't start (gc_term after)
bool gc_init();
//reset emulation
void gc_reset(u32 reset_vector);
//terminate emulation
void gc_term();
//start emulation thread
void gc_start();
//pause emulation thread
void gc_pause();
//unpause emulation thread
void gc_unpause();
//wait emulation thread to end
void gc_waitend();
//ask the emulation thread to stop , any thread (seen at the next run slice)
void gc_stop();
//emulation thread (devices , events) : stop after the current guest block
void gc_stop_emu();
//false once the cpu has stopped
bool gc_running();
//reset only the cpu , to start at the dol entry point
void gc_reset_cpu(u32 reset_vector);
//headless tests : stop on 'b .' and/or after max_cycles (0 = no limit) , interpreter and irint
//test mode also halts on invalid opcodes
void gc_set_test_mode(bool stop_on_self_branch, u64 max_cycles);
//invalid/unimplemented opcodes : log + stop the cpu instead of a program exception
void gc_set_halt_on_invalid(bool halt);
//true once that stopped the cpu
bool gc_halted_invalid();
//events/interrupts after every instruction instead of between guest blocks (the old timing , interpreter and irint)
void gc_set_exact_events(bool exact);


//set cpu core :)
#define GC_CPU_INTERPRETER 0
#define GC_CPU_DYNAREC     1
//the ir interpreter (gc/jit/cpu_irint.h) , regions lifted to nir and interpreted , the dynarec's oracle
#define GC_CPU_IRINT       2
//the jit (gc/jit/cpu_jit.h) , x86-64 and armv7 (A32) hosts : gc_jit_available() , else the frontends refuse it
#define GC_CPU_JIT         3
void gc_set_cpu_core(u32 core);
bool gc_jit_available();
//--jit-lockstep : every block on the interpreter and the jit , compared (gc/jit/lockstep.h)
void gc_set_jit_lockstep(bool on);
//true once lockstep found a divergence (the cpu stopped there)
bool gc_jit_lockstep_failed();