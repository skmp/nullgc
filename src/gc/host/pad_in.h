#pragma once
#include "types.h"

//pad state snapshot , frontends write (any thread) , si reads (emulation thread)
//buttons use the bit layout of the first half word of a standard controller status reply

#define PAD_LEFT 0x0001
#define PAD_RIGHT 0x0002
#define PAD_DOWN 0x0004
#define PAD_UP 0x0008
#define PAD_Z 0x0010
#define PAD_R 0x0020
#define PAD_L 0x0040
#define PAD_A 0x0100
#define PAD_B 0x0200
#define PAD_X 0x0400
#define PAD_Y 0x0800
#define PAD_START 0x1000
#define PAD_BUTTONS 0x1F7F

#define PAD_PORTS 4

struct pad_state
{
	u16 buttons;//PAD_*
	u8 stick_x;//0x80 = center , right/up are larger
	u8 stick_y;
	u8 cstick_x;
	u8 cstick_y;
	u8 trig_l;//analog , 0 released
	u8 trig_r;
};

//port 0-3 , frontend thread
void pad_set(u32 port, const pad_state* s);
//emulation thread , the latest snapshot ; w/ --input the script overrides the ports it names
void pad_get(u32 port, pad_state* s);
//a standard controller is plugged in port (ports < --pads)
bool pad_connected(u32 port);

//--input file , one event per line , fields ascending :
//  <field> [p<port 1-4>] <buttons> [sx sy [cx cy [l r]]]
//buttons : a number (PAD_* bits) , '-' (none) or names joined by '+' (a b x y z l r start up down left right)
//the state holds from vi field <field> (vo_field_count() reached it) until the port's next event ,
//port 1 if omitted , sticks 0x80 / triggers 0 if omitted , '#' starts a comment
//<field> shot : a screenshot of vi field <field> (--dump-frame's count ; of the next one if it needs both fields , shot.h)
//'inline:<script>' instead of a file name : the script itself , lines separated by '/' (tests)
bool pad_script_load(const char* file);
//the script's shot lines not taken yet ; true once for each when its field is reached (emulation thread)
extern u32 pad_shots;
bool pad_script_shot(u32 field);

//false if the --input script is bad
bool pad_in_init();
void pad_in_reset();
void pad_in_term();
