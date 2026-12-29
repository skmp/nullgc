#pragma once
#include "types.h"
#include "pad_in.h"

//linux evdev pads -> pad_set (docs/de10/DE10.md 5) , the map file the launcher writes : DreamSTer's [inputN]
//sections and value syntax , our target names
//  [input0]
//  DeviceId = 0003:045e:028e:0110      ; see pe_dev_id
//  Port = 0                            ; gc port 0-3
//  Deadzone = 12                       ; sticks , percent of the half range
//  <target> = key:<code> | abs:<code>:<dir>[:<min>:<max>] | keys:<neg>:<pos> (-1 unset) | empty (unmapped)
//targets : DpadUp DpadDown DpadLeft DpadRight ButtonA ButtonB ButtonX ButtonY ButtonZ ButtonStart ButtonL ButtonR
//TriggerL TriggerR StickX StickY CStickX CStickY ButtonExit ButtonScreenshot ; keys case insensitive , unknown keys , bad values
//and extra fields (from the first non numeric one) ignored , ';' / '#' comments (line start , or inline after a blank)

//the pure part (any host , tests)

enum pe_target
{
	PE_UP,
	PE_DOWN,
	PE_LEFT,
	PE_RIGHT,
	PE_A,
	PE_B,
	PE_X,
	PE_Y,
	PE_Z,
	PE_START,
	PE_L,
	PE_R,
	PE_TRIG_L,
	PE_TRIG_R,
	PE_SX,
	PE_SY,
	PE_CX,
	PE_CY,
	PE_EXIT,
	PE_SHOT,
	PE_TARGETS
};

enum pe_kind
{
	PE_NONE,
	PE_KEY,//key:<code>
	PE_ABS,//abs:<code>:<dir>[:<min>:<max>]
	PE_KEYS//keys:<neg>:<pos> , code = neg , pos ; -1 unset
};

#define PE_ABS_CODES 0x40
#define PE_KEY_CODES 0x300
#define PE_ID_MAX 128
#define PE_SECTIONS 32
#define PE_UNIQ_MAX 64//DreamSTer's EVIOCGUNIQ(64)

struct pe_bind
{
	u8 kind;//pe_kind
	s8 dir;//abs : 1 / -1
	bool range;//abs : min/max given
	s32 code;
	s32 pos;
	s32 min, max;
};

struct pe_section
{
	char id[PE_ID_MAX];
	u32 port;//0-3
	u32 deadzone;//percent
	pe_bind b[PE_TARGETS];
};

struct pe_map
{
	pe_section sec[PE_SECTIONS];
	u32 cnt;
};

//sections w/ a DeviceId , later sections w/ the same id are dropped ; false : no section
bool pe_map_parse(pe_map* m, const char* text);
bool pe_map_load(pe_map* m, const char* file);
const pe_section* pe_map_find(const pe_map* m, const char* id);
//the device id , DreamSTer's : "%04x:%04x:%04x:%04x" (bus , vendor , product , version) , ":<uniq>" if uniq is
//not empty , "#event<n>" if dup_event >= 0 (the 2nd+ device w/ that id , in eventN order)
void pe_dev_id(char* out, u32 sz, u16 bus, u16 vendor, u16 product, u16 version, const char* uniq, s32 dup_event);
//the section for a device : id's if not used[] , else the first unused one for the same device (base or
//base#event<n> , a replugged twin comes back w/ another n) ; -1 none
s32 pe_pick(const pe_map* m, const char* id, const char* base, const bool* used);
//the id w/o the #event suffix from sysfs (dir : /sys/class/input/eventN/device , id/{bustype,vendor,product,version}
//hex , uniq) , w/o opening the node ; false if it isn't there
bool pe_sysfs_id(const char* dir, char* base, u32 sz);

//one device's state , its targets' values : buttons 0/1 , sticks -127..127 (deadzone applied) , triggers 0..255
struct pe_dev
{
	const pe_section* s;
	s32 amin[PE_ABS_CODES], amax[PE_ABS_CODES];//EVIOCGABS ranges , -32768..32767 if unknown
	s32 v[PE_TARGETS];
	bool kneg[PE_TARGETS], kpos[PE_TARGETS];
};

void pe_dev_init(pe_dev* d, const pe_section* s);
void pe_dev_absinfo(pe_dev* d, u32 code, s32 min, s32 max);
//one event (EV_KEY / EV_ABS , others ignored) , true if a value changed ; *exit set on a ButtonExit press , *shot on
//a ButtonScreenshot one or Print Screen's (KEY_SYSRQ , unless the map has it for something else) , not while it's held
bool pe_dev_event(pe_dev* d, u32 type, u32 code, s32 value, bool* exit, bool* shot = 0);
//the key / keys targets from a EVIOCGKEY bitmap (a resync , a device opened w/ keys held) , no exit ; true if a
//value changed
bool pe_dev_keys(pe_dev* d, const u8* bits, u32 bytes);
//the ports' states from n devices (0 entries skipped) : buttons or'd , the largest deflection , triggers max ;
//digital l/r from ButtonL/R (and analog 255 then) or , unmapped , analog >= 0xE0 ; ports nobody feeds neutral
void pe_merge(const pe_dev* const* d, u32 n, pad_state out[PAD_PORTS]);
void pe_neutral(pad_state* s);

//the device layer (linux , a stub that fails elsewhere)

//--pad-map file (0 : none) , --pad-evdev list (0 : auto) : paths joined by ',' , "auto" (every device a section
//names) or "none" (no devices , tests attach theirs) ; loads the map , false + a message on errors
bool pad_evdev_init(const char* map_file, const char* devs);
//1 + the highest port a section names , 0 w/o sections
u32 pad_evdev_ports();
//the ports the map feeds (bit p) , other pad_set callers (the sdl frontend) leave them alone
u32 pad_evdev_fed();
//tests : a readable fd of struct input_event (a pipe) as device id , before pad_evdev_start ; false if no section
bool pad_evdev_attach(int fd, const char* id);
//the reader thread , on_exit runs on it at a ButtonExit press , on_shot at a screenshot's
bool pad_evdev_start(void (*on_exit)(), void (*on_shot)() = 0);
//stops it , closes the devices , the ports it fed neutral
void pad_evdev_stop();
