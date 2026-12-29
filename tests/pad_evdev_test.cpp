//evdev pads : the map parser (DreamSTer's value syntax) , the device id , the event translation on synthetic events ,
//the reader thread on a pipe
#include "unit.h"
#include "gc/host/pad_evdev.h"
#include "platform/plat.h"
#ifdef __linux__
#include <linux/input.h>
#include <unistd.h>
#endif

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d : %s\n",__FILE__,__LINE__,#c); } } while(0)

#define K 1//EV_KEY
#define A 3//EV_ABS

static const char map_txt[] =
"; a comment\n"
"# another\n"
"[general]\n"
"DeviceId = not:an:input\n"
"[input0]\n"
"DeviceId = 0003:045e:028e:0110\n"
"Port = 1\n"
"deadzone = 20   ; inline\n"
"DpadUp = abs:17:-1\n"
"DpadDown = abs:17:1\n"
"ButtonA = key:304\n"
"ButtonB = key:305:junk:9\n"//extra fields ignored , from the first non numeric one
"ButtonX = key:307:1\n"//extra field
"ButtonY = key:abc\n"//bad , unmapped
"ButtonZ =\n"//empty , unmapped
"ButtonStart = key:315 # inline\n"
"StickX = abs:0:1:-100:100\n"
"StickY = abs:1:-1:5:5\n"//bogus range , ignored
"CStickX = keys:30:-1\n"
"CStickY = keys:-1:31\n"
"TriggerL = abs:2:1\n"
"Bogus = key:1\n"
"DpadLeft = abs:16:1:extra\n"//extra , no range
"DpadRight = abs:4:-1:0:255:x\n"//range , extra
"ButtonR = key:30x\n"//junk code , unmapped
"ButtonExit = rel:0:1\n"//no rel , unmapped
"\n"
"[input3]\n"
"DeviceId = 0003:045e:028e:0110:aa:bb#event5\n"
"Port = 9\n"//bad , 0
"Deadzone = x\n"//bad , 12
"ButtonL = key:310\n"
"[input4]\n"
"Port = 3\n"//no id , dropped
"[input5]\n"
"DeviceId = 0003:045e:028e:0110\n"//duplicate , dropped
"Port = 2\n"
"[INPUT6]\n"
"DEVICEID=kbd\n"
"PORT=3\n"
"STICKX=keys:33:35\n";

static void t_parse()
{
	static pe_map m;
	CHECK(pe_map_parse(&m, map_txt));
	CHECK(m.cnt == 3);
	const pe_section* s = pe_map_find(&m, "0003:045e:028e:0110");
	CHECK(s && s == &m.sec[0]);
	if (!s)
		return;
	CHECK(s->port == 1 && s->deadzone == 20);
	CHECK(s->b[PE_UP].kind == PE_ABS && s->b[PE_UP].code == 17 && s->b[PE_UP].dir == -1 && !s->b[PE_UP].range);
	CHECK(s->b[PE_DOWN].kind == PE_ABS && s->b[PE_DOWN].dir == 1);
	CHECK(s->b[PE_A].kind == PE_KEY && s->b[PE_A].code == 304);
	CHECK(s->b[PE_B].kind == PE_KEY && s->b[PE_B].code == 305);
	CHECK(s->b[PE_LEFT].kind == PE_ABS && s->b[PE_LEFT].code == 16 && s->b[PE_LEFT].dir == 1 && !s->b[PE_LEFT].range);
	CHECK(s->b[PE_RIGHT].kind == PE_ABS && s->b[PE_RIGHT].code == 4 && s->b[PE_RIGHT].dir == -1 && s->b[PE_RIGHT].range && s->b[PE_RIGHT].max == 255);
	CHECK(s->b[PE_R].kind == PE_NONE);
	CHECK(s->b[PE_X].kind == PE_KEY && s->b[PE_X].code == 307);
	CHECK(s->b[PE_Y].kind == PE_NONE);
	CHECK(s->b[PE_Z].kind == PE_NONE);
	CHECK(s->b[PE_START].kind == PE_KEY && s->b[PE_START].code == 315);
	CHECK(s->b[PE_SX].kind == PE_ABS && s->b[PE_SX].range && s->b[PE_SX].min == -100 && s->b[PE_SX].max == 100);
	CHECK(s->b[PE_SY].kind == PE_ABS && s->b[PE_SY].dir == -1 && !s->b[PE_SY].range);
	CHECK(s->b[PE_CX].kind == PE_KEYS && s->b[PE_CX].code == 30 && s->b[PE_CX].pos == -1);
	CHECK(s->b[PE_CY].kind == PE_KEYS && s->b[PE_CY].code == -1 && s->b[PE_CY].pos == 31);
	CHECK(s->b[PE_TRIG_L].kind == PE_ABS && s->b[PE_TRIG_L].code == 2);
	CHECK(s->b[PE_EXIT].kind == PE_NONE && s->b[PE_L].kind == PE_NONE);
	static pe_map m2;
	CHECK(pe_map_parse(&m2, "[input0]\nDeviceId = x\nButtonA = key:304:name\n") && m2.sec[0].b[PE_A].kind == PE_KEY && m2.sec[0].b[PE_A].code == 304);
	s = pe_map_find(&m, "0003:045e:028e:0110:aa:bb#event5");
	CHECK(s && s->port == 0 && s->deadzone == 12 && s->b[PE_L].kind == PE_KEY && s->b[PE_L].code == 310);
	s = pe_map_find(&m, "kbd");
	CHECK(s && s->port == 3 && s->b[PE_SX].kind == PE_KEYS && s->b[PE_SX].code == 33 && s->b[PE_SX].pos == 35);
	CHECK(!pe_map_find(&m, "not:an:input"));
	CHECK(!pe_map_parse(&m, "[input0]\nPort = 1\n"));
	CHECK(!pe_map_parse(&m, ""));
	//crlf , no trailing newline
	CHECK(pe_map_parse(&m, "[input1]\r\nDeviceId = x\r\nButtonA = key:1") && m.cnt == 1 && !strcmp(m.sec[0].id, "x") && m.sec[0].b[PE_A].kind == PE_KEY);

	char id[PE_ID_MAX];
	pe_dev_id(id, sizeof(id), 3, 0x45e, 0x28e, 0x110, "", -1);
	CHECK(!strcmp(id, "0003:045e:028e:0110"));
	pe_dev_id(id, sizeof(id), 5, 0x57e, 0x2009, 1, "aa:bb:cc", -1);
	CHECK(!strcmp(id, "0005:057e:2009:0001:aa:bb:cc"));
	pe_dev_id(id, sizeof(id), 3, 0x45e, 0x28e, 0x110, 0, 12);
	CHECK(!strcmp(id, "0003:045e:028e:0110#event12"));
	pe_dev_id(id, sizeof(id), 3, 1, 2, 3, "u", 4);
	CHECK(!strcmp(id, "0003:0001:0002:0003:u#event4"));
}

static void merge1(const pe_dev* d, pad_state* st)
{
	pad_state all[PAD_PORTS];
	pe_merge(&d, 1, all);
	*st = all[d->s->port];
}

static void t_events()
{
	static pe_map m;
	CHECK(pe_map_parse(&m,
	                   "[input0]\nDeviceId = pad\nPort = 0\n"
	                   "DpadUp = abs:17:-1\nDpadDown = abs:17:1\nDpadLeft = abs:16:-1\nDpadRight = abs:16:1\n"
	                   "ButtonA = key:304\nButtonZ = abs:1:1\n"
	                   "StickX = abs:0:1\nStickY = abs:1:-1\nCStickX = abs:3:1:0:255\nCStickY = keys:20:21\n"
	                   "TriggerL = abs:2:1\nTriggerR = key:311\nButtonR =\nButtonExit = key:316\n"
	                   "[input1]\nDeviceId = pad2\nPort = 0\nDeadzone = 0\n"
	                   "ButtonB = key:305\nButtonL = key:310\nTriggerL = abs:2:1:0:255\nStickX = abs:0:1:0:255\n"
	                   "[input2]\nDeviceId = kbd\nPort = 3\nStickX = keys:30:32\nButtonStart = key:28\nTriggerR = abs:5:1\n"));
	pe_dev d, d2, kb;
	pe_dev_init(&d, pe_map_find(&m, "pad"));
	pe_dev_init(&d2, pe_map_find(&m, "pad2"));
	pe_dev_init(&kb, pe_map_find(&m, "kbd"));
	pe_dev_absinfo(&d, 16, -1, 1);
	pe_dev_absinfo(&d, 17, -1, 1);
	pe_dev_absinfo(&d, 2, 0, 1023);
	pe_dev_absinfo(&d, 3, -5, 5);//the map's 0:255 wins
	pe_dev_absinfo(&d, 9, 5, 5);//bogus , ignored
	CHECK(d.amin[9] == -32768 && d.amax[9] == 32767);
	pad_state st;
	merge1(&d, &st);
	CHECK(st.buttons == 0 && st.stick_x == 0x80 && st.stick_y == 0x80 && st.cstick_x == 0x80 && st.trig_l == 0 && st.trig_r == 0);

	//hat -> dpad
	bool ex = false;
	CHECK(pe_dev_event(&d, A, 17, -1, &ex));
	merge1(&d, &st);
	CHECK(st.buttons == PAD_UP);
	pe_dev_event(&d, A, 16, 1, &ex);
	merge1(&d, &st);
	CHECK(st.buttons == (PAD_UP | PAD_RIGHT));
	pe_dev_event(&d, A, 17, 1, &ex);
	pe_dev_event(&d, A, 16, 0, &ex);
	merge1(&d, &st);
	CHECK(st.buttons == PAD_DOWN);
	pe_dev_event(&d, A, 17, 0, &ex);
	CHECK(!pe_dev_event(&d, A, 17, 0, &ex));//no change
	CHECK(!pe_dev_event(&d, 0, 0, 0, &ex));//syn
	CHECK(!pe_dev_event(&d, A, 40, 7, &ex));//unmapped

	//stick : default range -32768..32767 , deadzone 12 , y inverted (evdev y down)
	pe_dev_event(&d, A, 0, 32767, &ex);
	merge1(&d, &st);
	CHECK(st.stick_x == 0xFF);
	pe_dev_event(&d, A, 0, -32768, &ex);
	merge1(&d, &st);
	CHECK(st.stick_x == 0x01);
	pe_dev_event(&d, A, 0, 3000, &ex);//~9 % , inside the deadzone
	merge1(&d, &st);
	CHECK(st.stick_x == 0x80);
	pe_dev_event(&d, A, 0, 16384, &ex);//50 % -> (0.5 - 0.12) / 0.88 = 0.43 -> 55
	merge1(&d, &st);
	CHECK(st.stick_x == 0x80 + 55);
	pe_dev_event(&d, A, 1, -32768, &ex);//up
	merge1(&d, &st);
	CHECK(st.stick_y == 0xFF && !(st.buttons & PAD_Z));
	pe_dev_event(&d, A, 1, 32767, &ex);//down , also ButtonZ (an axis past half in dir)
	merge1(&d, &st);
	CHECK(st.stick_y == 0x01 && (st.buttons & PAD_Z));
	pe_dev_event(&d, A, 1, 0, &ex);
	pe_dev_event(&d, A, 0, 0, &ex);
	//custom min:max
	pe_dev_event(&d, A, 3, 255, &ex);
	merge1(&d, &st);
	CHECK(st.cstick_x == 0xFF);
	pe_dev_event(&d, A, 3, 0, &ex);
	merge1(&d, &st);
	CHECK(st.cstick_x == 0x01);
	pe_dev_event(&d, A, 3, 128, &ex);
	merge1(&d, &st);
	CHECK(st.cstick_x == 0x80);
	//keys pair stick , both held cancel
	pe_dev_event(&d, K, 21, 1, &ex);
	merge1(&d, &st);
	CHECK(st.cstick_y == 0xFF);
	pe_dev_event(&d, K, 20, 1, &ex);
	merge1(&d, &st);
	CHECK(st.cstick_y == 0x80);
	pe_dev_event(&d, K, 21, 0, &ex);
	merge1(&d, &st);
	CHECK(st.cstick_y == 0x01);
	pe_dev_event(&d, K, 20, 0, &ex);
	//analog trigger 0..1023 , digital l from >= 0xE0 (ButtonL unmapped)
	pe_dev_event(&d, A, 2, 512, &ex);
	merge1(&d, &st);
	CHECK(st.trig_l == 128 && !(st.buttons & PAD_L));
	pe_dev_event(&d, A, 2, 1023, &ex);
	merge1(&d, &st);
	CHECK(st.trig_l == 255 && (st.buttons & PAD_L));
	pe_dev_event(&d, A, 2, 0, &ex);
	//a key on a trigger : 255 + the digital r (ButtonR empty = unmapped)
	pe_dev_event(&d, K, 311, 1, &ex);
	merge1(&d, &st);
	CHECK(st.trig_r == 255 && st.buttons == PAD_R);
	pe_dev_event(&d, K, 311, 0, &ex);
	//keys , autorepeat stays pressed
	pe_dev_event(&d, K, 304, 1, &ex);
	pe_dev_event(&d, K, 304, 2, &ex);
	merge1(&d, &st);
	CHECK(st.buttons == PAD_A);
	pe_dev_event(&d, K, 304, 0, &ex);
	merge1(&d, &st);
	CHECK(st.buttons == 0 && st.trig_l == 0 && st.trig_r == 0 && st.stick_x == 0x80 && st.stick_y == 0x80);
	//exit on the press only
	CHECK(!ex);
	pe_dev_event(&d, K, 316, 1, &ex);
	CHECK(ex);
	ex = false;
	pe_dev_event(&d, K, 316, 2, &ex);
	pe_dev_event(&d, K, 316, 0, &ex);
	CHECK(!ex);
	merge1(&d, &st);
	CHECK(st.buttons == 0);

	//a screenshot : its button's press , Print Screen's (no target) , once however long ; Print Screen mapped is what it's mapped to
	{
		static pe_map ms;
		CHECK(pe_map_parse(&ms, "[input0]\nDeviceId = k\nButtonScreenshot = key:314\nButtonA = key:30\n[input1]\nDeviceId = m\nButtonB = key:99\n"));
		pe_dev k, m1;
		pe_dev_init(&k, &ms.sec[0]);
		pe_dev_init(&m1, &ms.sec[1]);
		bool sh = false;
		static const s32 ev[][3] = { { 314, 1, 1 }, { 314, 2, 0 }, { 314, 2, 0 }, { 314, 0, 0 }, { 314, 1, 1 }, { 99, 1, 1 }, { 99, 2, 0 }, { 99, 0, 0 }, { 30, 1, 0 } };
		for (u32 i = 0; i < sizeof(ev) / sizeof(ev[0]); i++)
		{
			sh = ex = false;
			pe_dev_event(&k, K, ev[i][0], ev[i][1], &ex, &sh);
			CHECK(sh == (ev[i][2] != 0) && !ex);
		}
		pe_dev_event(&k, K, 99, 1, &ex);//nobody to tell
		merge1(&k, &st);
		CHECK(st.buttons == PAD_A);
		sh = false;
		CHECK(pe_dev_event(&m1, K, 99, 1, &ex, &sh) && !sh);
		merge1(&m1, &st);
		CHECK(st.buttons == PAD_B);
	}

	//pad2 : ButtonL forces 255 + l , its trigger alone doesn't make l ; deadzone 0
	pe_dev_event(&d2, A, 2, 250, &ex);
	merge1(&d2, &st);
	CHECK(st.trig_l == 250 && !(st.buttons & PAD_L));
	pe_dev_event(&d2, A, 2, 0, &ex);
	pe_dev_event(&d2, K, 310, 1, &ex);
	merge1(&d2, &st);
	CHECK(st.trig_l == 255 && st.buttons == PAD_L);
	pe_dev_event(&d2, K, 310, 0, &ex);

	//two devices on port 0 , a keyboard on port 3
	const pe_dev* all[4] = { &d, 0, &d2, &kb };
	pad_state p[PAD_PORTS];
	pe_dev_event(&d, K, 304, 1, &ex);
	pe_dev_event(&d2, K, 305, 1, &ex);
	pe_dev_event(&d, A, 0, -16384, &ex);//-55
	pe_dev_event(&d2, A, 0, 200, &ex);//+72 (deadzone 0)
	pe_dev_event(&d, A, 2, 1023, &ex);
	pe_dev_event(&d2, A, 2, 100, &ex);
	pe_dev_event(&kb, K, 30, 1, &ex);
	pe_dev_event(&kb, K, 28, 1, &ex);
	pe_merge(all, 4, p);
	CHECK(p[0].buttons == (PAD_A | PAD_B | PAD_L));
	CHECK(p[0].stick_x == 0x80 + 72);
	CHECK(p[0].trig_l == 255);
	CHECK(p[1].buttons == 0 && p[1].stick_x == 0x80 && p[2].buttons == 0);
	CHECK(p[3].buttons == PAD_START && p[3].stick_x == 0x80 - 127 && p[3].trig_r == 0);
	//a device gone : its contribution goes
	all[0] = 0;
	pe_merge(all, 4, p);
	CHECK(p[0].buttons == PAD_B && p[0].stick_x == 0x80 + 72 && p[0].trig_l == 100);
}

//replugged twins : the exact id , else a free section for the same device
static void t_pick()
{
	static pe_map m;
	CHECK(pe_map_parse(&m, "[input0]\nDeviceId = base\nPort = 0\n[input1]\nDeviceId = base#event5\nPort = 1\n"
	                       "[input2]\nDeviceId = basex\nPort = 2\n[input3]\nDeviceId = other\nPort = 3\n"));
	bool used[PE_SECTIONS];
	memset(used, 0, sizeof(used));
	CHECK(pe_pick(&m, "base", "base", used) == 0);
	CHECK(pe_pick(&m, "base#event5", "base", used) == 1);
	//pad1 (event3 , "base") replugged as event7 while pad2 (event5) is open : base#event7 , takes "base"
	used[1] = true;
	CHECK(pe_pick(&m, "base#event7", "base", used) == 0);
	//pad2 replugged as event7 while pad1 is open
	used[0] = true;
	used[1] = false;
	CHECK(pe_pick(&m, "base#event7", "base", used) == 1);
	//both taken , a third : none ; basex is another device
	used[1] = true;
	CHECK(pe_pick(&m, "base#event9", "base", used) == -1);
	CHECK(pe_pick(&m, "nope", "nope", used) == -1);
	CHECK(pe_pick(&m, "other", "other", used) == 3);
	used[3] = true;
	CHECK(pe_pick(&m, "other", "other", used) == -1);
}

//EVIOCGKEY bitmaps (a resync , keys held when it opens)
static void t_keys()
{
	static pe_map m;
	CHECK(pe_map_parse(&m, "[input0]\nDeviceId = pad\nButtonA = key:304\nStickX = keys:30:32\nButtonExit = key:316\nTriggerR = key:311\n"));
	pe_dev d;
	pe_dev_init(&d, &m.sec[0]);
	u8 kb[PE_KEY_CODES / 8];
	memset(kb, 0, sizeof(kb));
	kb[304 / 8] |= 1 << (304 & 7);
	kb[32 / 8] |= 1 << (32 & 7);
	kb[316 / 8] |= 1 << (316 & 7);
	CHECK(pe_dev_keys(&d, kb, sizeof(kb)));
	CHECK(d.v[PE_A] == 1 && d.v[PE_SX] == 127 && d.v[PE_EXIT] == 1 && d.v[PE_TRIG_R] == 0);
	CHECK(!pe_dev_keys(&d, kb, sizeof(kb)));
	//the release lost w/ a SYN_DROPPED
	memset(kb, 0, sizeof(kb));
	kb[30 / 8] |= 1 << (30 & 7);
	CHECK(pe_dev_keys(&d, kb, sizeof(kb)));
	CHECK(d.v[PE_A] == 0 && d.v[PE_SX] == -127 && d.v[PE_EXIT] == 0);
	//a short bitmap : the codes past it untouched
	CHECK(!pe_dev_keys(&d, kb, 8));
}

#ifdef __linux__
#include <sys/stat.h>
#include <stdlib.h>
static void put_file(const char* dir, const char* name, const char* text)
{
	char p[512];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	FILE* f = fopen(p, "wb");
	CHECK(f != 0);
	if (f)
	{
		fputs(text, f);
		fclose(f);
	}
}

//the ids from sysfs , the same as the ioctls' (DreamSTer's)
static void t_sysfs()
{
	char dir[] = "/tmp/pe_sysfs_XXXXXX", sub[64];
	CHECK(mkdtemp(dir) != 0);
	snprintf(sub, sizeof(sub), "%s/id", dir);
	CHECK(mkdir(sub, 0700) == 0);
	char id[PE_ID_MAX];
	CHECK(!pe_sysfs_id(dir, id, sizeof(id)));
	put_file(dir, "id/bustype", "0003\n");
	put_file(dir, "id/vendor", "045e\n");
	put_file(dir, "id/product", "028e\n");
	put_file(dir, "id/version", "0110\n");
	put_file(dir, "uniq", "\n");
	CHECK(pe_sysfs_id(dir, id, sizeof(id)) && !strcmp(id, "0003:045e:028e:0110"));
	put_file(dir, "uniq", "aa:bb:cc\n");
	CHECK(pe_sysfs_id(dir, id, sizeof(id)) && !strcmp(id, "0003:045e:028e:0110:aa:bb:cc"));
	//uniq cut at 64 like EVIOCGUNIQ(64)
	put_file(dir, "uniq", "0123456789012345678901234567890123456789012345678901234567890123456789\n");
	CHECK(pe_sysfs_id(dir, id, sizeof(id)) && !strcmp(id, "0003:045e:028e:0110:0123456789012345678901234567890123456789012345678901234567890123"));
	put_file(dir, "id/vendor", "zz\n");
	CHECK(!pe_sysfs_id(dir, id, sizeof(id)));
	const char* fs[6] = { "id/bustype", "id/vendor", "id/product", "id/version", "uniq", "id" };
	for (u32 i = 0; i < 6; i++)
	{
		char p[128];
		snprintf(p, sizeof(p), "%s/%s", dir, fs[i]);
		CHECK((i < 5 ? unlink(p) : rmdir(p)) == 0);
	}
	CHECK(rmdir(dir) == 0);
}

static volatile int exits, shots;
static void on_shot_cb()
{
	shots++;
}
static void on_exit_cb()
{
	exits++;
}

static void put(int fd, u16 type, u16 code, s32 value)
{
	struct input_event e;
	memset(&e, 0, sizeof(e));
	e.type = type;
	e.code = code;
	e.value = value;
	CHECK(write(fd, &e, sizeof(e)) == (ssize_t)sizeof(e));
}

//port 2 (index) until cond or 2 s
static bool wait_pad(bool (*cond)(const pad_state*))
{
	pad_state s;
	for (u32 i = 0; i < 400; i++)
	{
		pad_get(2, &s);
		if (cond(&s))
			return true;
		plat_sleep_ms(5);
	}
	return false;
}
static bool is_a_up(const pad_state* s)
{
	return s->buttons == (PAD_A | PAD_UP | PAD_L) && s->stick_x == 0xFF && s->trig_l == 255;//l : the trigger past 0xE0
}
static bool is_neutral(const pad_state* s)
{
	return s->buttons == 0 && s->stick_x == 0x80 && s->trig_l == 0;
}

static void t_thread()
{
	CHECK(!pad_evdev_init(0, "none"));
	CHECK(!pad_evdev_init(NGC_TEST_DATA "/pad_evdev/missing.ini", 0));
	pad_evdev_stop();
	CHECK(pad_evdev_init(NGC_TEST_DATA "/pad_evdev/map.ini", "none"));
	CHECK(pad_evdev_ports() == 3);
	CHECK(pad_evdev_fed() == 4);
	int pf[2];
	CHECK(pipe(pf) == 0);
	CHECK(!pad_evdev_attach(pf[0], "test:pipe"));//the suffix is part of the id
	CHECK(pad_evdev_attach(pf[0], "test:pipe#event7"));
	exits = 0;
	shots = 0;
	CHECK(pad_evdev_start(on_exit_cb, on_shot_cb));
	put(pf[1], EV_KEY, 304, 1);
	put(pf[1], EV_ABS, 17, -1);
	put(pf[1], EV_ABS, 0, 255);
	put(pf[1], EV_ABS, 2, 255);
	put(pf[1], EV_SYN, SYN_REPORT, 0);
	CHECK(wait_pad(is_a_up));
	//Print Screen held , then the exit
	put(pf[1], EV_KEY, KEY_SYSRQ, 1);
	put(pf[1], EV_KEY, KEY_SYSRQ, 2);
	put(pf[1], EV_KEY, KEY_SYSRQ, 2);
	put(pf[1], EV_KEY, KEY_SYSRQ, 0);
	put(pf[1], EV_KEY, 316, 1);
	put(pf[1], EV_KEY, 316, 0);
	for (u32 i = 0; i < 400 && !exits; i++)
		plat_sleep_ms(5);
	CHECK(exits == 1);
	for (u32 i = 0; i < 400 && !shots; i++)
		plat_sleep_ms(5);
	CHECK(shots == 1);
	//SYN_DROPPED : skipped up to the next SYN_REPORT (then the state read back , a pipe has none)
	put(pf[1], EV_SYN, SYN_DROPPED, 0);
	put(pf[1], EV_KEY, 304, 0);
	put(pf[1], EV_SYN, SYN_REPORT, 0);
	put(pf[1], EV_KEY, 316, 1);
	put(pf[1], EV_SYN, SYN_REPORT, 0);
	for (u32 i = 0; i < 400 && exits == 1; i++)
		plat_sleep_ms(5);
	CHECK(exits == 2);
	CHECK(wait_pad(is_a_up));
	//unplugged (eof) : the port neutral
	close(pf[1]);
	CHECK(wait_pad(is_neutral));
	pad_evdev_stop();
	pad_state s;
	pad_get(2, &s);
	CHECK(is_neutral(&s));
}
#endif

static int pad_evdev_tests()
{
	fails = 0;
	t_parse();
	t_events();
	t_pick();
	t_keys();
#ifdef __linux__
	t_sysfs();
	t_thread();
#endif
	return fails;
}
UNIT_TEST(pad_evdev, pad_evdev_tests);
