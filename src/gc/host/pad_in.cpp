#include "pad_in.h"
#include "video_out.h"
#include "gc/gc_config.h"
#include "platform/plat.h"

static plat_mutex* pad_lock;
static pad_state pad_live[PAD_PORTS];

struct pad_ev
{
	u32 field;
	u32 port;
	pad_state s;
};
static pad_ev* pad_evs;
static u32 pad_ev_cnt;
static u32 pad_ev_pos;
static bool pad_scripted[PAD_PORTS];
#define PAD_SHOTS 16
static u32 pad_shot_f[PAD_SHOTS];
static u32 pad_shot_cnt;
u32 pad_shots;
static pad_state pad_scr[PAD_PORTS];

static void pad_neutral(pad_state* s)
{
	memset(s, 0, sizeof(*s));
	s->stick_x = s->stick_y = s->cstick_x = s->cstick_y = 0x80;
}

void pad_set(u32 port, const pad_state* s)
{
	if (port >= PAD_PORTS)
		return;
	plat_mutex_lock(pad_lock);
	pad_live[port] = *s;
	plat_mutex_unlock(pad_lock);
}

void pad_get(u32 port, pad_state* s)
{
	if (port >= PAD_PORTS)
	{
		pad_neutral(s);
		return;
	}
	u32 f = vo_field_count();
	while (pad_ev_pos < pad_ev_cnt && pad_evs[pad_ev_pos].field <= f)
	{
		pad_ev* e = &pad_evs[pad_ev_pos++];
		pad_scripted[e->port] = true;
		pad_scr[e->port] = e->s;
	}
	if (pad_scripted[port])
	{
		*s = pad_scr[port];
		return;
	}
	plat_mutex_lock(pad_lock);
	*s = pad_live[port];
	plat_mutex_unlock(pad_lock);
}

bool pad_script_shot(u32 field)
{
	if (!pad_shots || pad_shot_f[pad_shot_cnt - pad_shots] > field)
		return false;
	pad_shots--;
	return true;
}

bool pad_connected(u32 port)
{
	return port < gc_cfg.pads && port < PAD_PORTS;
}

static const struct
{
	const char* name;
	u16 bit;
} pad_names[] = {
	{ "a", PAD_A }, { "b", PAD_B }, { "x", PAD_X }, { "y", PAD_Y }, { "z", PAD_Z }, { "l", PAD_L }, { "r", PAD_R }, { "start", PAD_START }, { "up", PAD_UP }, { "down", PAD_DOWN }, { "left", PAD_LEFT }, { "right", PAD_RIGHT }
};

static bool pad_parse_buttons(char* t, u16* out)
{
	if (strcmp(t, "-") == 0)
	{
		*out = 0;
		return true;
	}
	char* e;
	unsigned long v = strtoul(t, &e, 0);
	if (*e == 0)
	{
		*out = (u16)(v & PAD_BUTTONS);
		return true;
	}
	u16 b = 0;
	char* sv;
	for (char* n = strtok_r(t, "+", &sv); n; n = strtok_r(0, "+", &sv))
	{
		bool found = false;
		for (u32 i = 0; i < sizeof(pad_names) / sizeof(pad_names[0]); i++)
		{
			if (strcasecmp(n, pad_names[i].name) == 0)
			{
				b |= pad_names[i].bit;
				found = true;
			}
		}
		if (!found)
			return false;
	}
	*out = b;
	return true;
}

//next line of the script , a file or the inline text (lines split by '/')
static bool pad_next_line(FILE* f, const char** txt, char* line, u32 sz)
{
	if (f)
		return fgets(line, sz, f) != 0;
	if (!**txt)
		return false;
	u32 n = 0;
	while (**txt && **txt != '/' && n + 1 < sz)
		line[n++] = *(*txt)++;
	if (**txt == '/')
		(*txt)++;
	line[n] = 0;
	return true;
}

bool pad_script_load(const char* file)
{
	FILE* f = 0;
	const char* txt = 0;
	if (strncmp(file, "inline:", 7) == 0)
		txt = file + 7;
	else if (!(f = fopen(file, "r")))
	{
		printf("pad: can't open %s\n", file);
		return false;
	}
	char line[256];
	u32 cap = 0, ln = 0, last = 0;
	bool ok = true;
	while (ok && pad_next_line(f, &txt, line, sizeof(line)))
	{
		ln++;
		char* c = strchr(line, '#');
		if (c)
			*c = 0;
		char* tok[10];
		u32 nt = 0;
		char* sv;
		for (char* t = strtok_r(line, " \t\r\n", &sv); t && nt < 10; t = strtok_r(0, " \t\r\n", &sv))
			tok[nt++] = t;
		if (nt == 0)
			continue;
		pad_ev e;
		pad_neutral(&e.s);
		e.port = 0;
		char* end;
		e.field = (u32)strtoul(tok[0], &end, 0);
		u32 i = 1;
		if (*end || e.field < last)
			ok = false;
		if (ok && nt == 2 && strcmp(tok[1], "shot") == 0 && pad_shot_cnt < PAD_SHOTS)
		{
			last = pad_shot_f[pad_shot_cnt++] = e.field;
			continue;
		}
		if (ok && i < nt && (tok[i][0] == 'p' || tok[i][0] == 'P'))
		{
			e.port = (u32)strtoul(tok[i] + 1, &end, 10) - 1;
			ok = *end == 0 && e.port < PAD_PORTS;
			i++;
		}
		if (ok)
			ok = i < nt && pad_parse_buttons(tok[i++], &e.s.buttons);
		u8* ax[6] = { &e.s.stick_x, &e.s.stick_y, &e.s.cstick_x, &e.s.cstick_y, &e.s.trig_l, &e.s.trig_r };
		for (u32 k = 0; ok && i < nt; k++, i++)
		{
			unsigned long v = strtoul(tok[i], &end, 0);
			ok = k < 6 && *end == 0 && v < 256;
			if (ok)
				*ax[k] = (u8)v;
		}
		if (!ok)
		{
			printf("pad: %s:%u bad line\n", file, ln);
			break;
		}
		last = e.field;
		if (pad_ev_cnt == cap)
		{
			cap = cap ? cap * 2 : 64;
			pad_evs = (pad_ev*)realloc(pad_evs, cap * sizeof(pad_ev));
		}
		pad_evs[pad_ev_cnt++] = e;
	}
	if (f)
		fclose(f);
	return ok;
}

bool pad_in_init()
{
	pad_lock = plat_mutex_create();
	for (u32 i = 0; i < PAD_PORTS; i++)
		pad_neutral(&pad_live[i]);
	return !gc_cfg.input_file || pad_script_load(gc_cfg.input_file);
}

void pad_in_reset()
{
	pad_ev_pos = 0;
	pad_shots = pad_shot_cnt;
	for (u32 i = 0; i < PAD_PORTS; i++)
	{
		pad_scripted[i] = false;
		pad_neutral(&pad_scr[i]);
	}
}

void pad_in_term()
{
	free(pad_evs);
	pad_evs = 0;
	pad_ev_cnt = 0;
	pad_shot_cnt = pad_shots = 0;
	if (pad_lock)
		plat_mutex_destroy(pad_lock);
	pad_lock = 0;
}
