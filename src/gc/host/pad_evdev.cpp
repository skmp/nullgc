//evdev pads , the map (DreamSTer's format , after DreamSTer Scripts/DreamSTer.sh decode_mapping / DCState) ,
//the event translation and the linux reader thread
#include "pad_evdev.h"
#include "platform/plat.h"
#include <strings.h>
#include <ctype.h>

static const char* const pe_names[PE_TARGETS] = {
	"DpadUp", "DpadDown", "DpadLeft", "DpadRight", "ButtonA", "ButtonB", "ButtonX", "ButtonY", "ButtonZ", "ButtonStart", "ButtonL", "ButtonR",
	"TriggerL", "TriggerR", "StickX", "StickY", "CStickX", "CStickY", "ButtonExit", "ButtonScreenshot"
};
static const u16 pe_bits[PE_TRIG_L] = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_A, PAD_B, PAD_X, PAD_Y, PAD_Z, PAD_START, PAD_L, PAD_R };

#define PE_KEY_SYSRQ 99//Print Screen

static bool pe_is_button(u32 t)
{
	return t < PE_TRIG_L || t == PE_EXIT || t == PE_SHOT;
}
static bool pe_is_trig(u32 t)
{
	return t == PE_TRIG_L || t == PE_TRIG_R;
}

void pe_neutral(pad_state* s)
{
	memset(s, 0, sizeof(*s));
	s->stick_x = s->stick_y = s->cstick_x = s->cstick_y = 0x80;
}

static char* pe_trim(char* s)
{
	while (*s == ' ' || *s == '\t')
		s++;
	char* e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = 0;
	return s;
}

//the leading decimal ints split by ':' , up to the first junk field (it and the rest ignored)
static u32 pe_ints(const char* s, s32* v, u32 max)
{
	u32 n = 0;
	while (*s && n < max)
	{
		char* e;
		long x = strtol(s, &e, 10);
		if (e == s || (*e && *e != ':'))
			return n;
		v[n++] = (s32)x;
		s = *e ? e + 1 : e;
	}
	return n;
}

//key:<code> | keys:<neg>:<pos> | abs:<code>:<dir>[:<min>:<max>] , extra fields ignored , else unmapped
static void pe_bind_parse(const char* t, pe_bind* b)
{
	memset(b, 0, sizeof(*b));
	s32 v[4];
	u32 n;
	if (strncasecmp(t, "key:", 4) == 0 && (n = pe_ints(t + 4, v, 4)) >= 1 && v[0] >= 0 && v[0] < PE_KEY_CODES)
	{
		b->kind = PE_KEY;
		b->code = v[0];
	}
	else if (strncasecmp(t, "keys:", 5) == 0 && (n = pe_ints(t + 5, v, 4)) >= 2 && v[0] < PE_KEY_CODES && v[1] < PE_KEY_CODES)
	{
		b->kind = PE_KEYS;
		b->code = v[0] < 0 ? -1 : v[0];
		b->pos = v[1] < 0 ? -1 : v[1];
	}
	else if (strncasecmp(t, "abs:", 4) == 0 && (n = pe_ints(t + 4, v, 4)) >= 2 && v[0] >= 0 && v[0] < PE_ABS_CODES)
	{
		b->kind = PE_ABS;
		b->code = v[0];
		b->dir = v[1] >= 0 ? 1 : -1;
		//a bogus range is ignored
		if (n >= 4 && v[3] > v[2])
		{
			b->range = true;
			b->min = v[2];
			b->max = v[3];
		}
	}
}

static void pe_section_init(pe_section* s)
{
	memset(s, 0, sizeof(*s));
	s->deadzone = 12;
}

bool pe_map_parse(pe_map* m, const char* text)
{
	memset(m, 0, sizeof(*m));
	pe_section* cur = 0;
	char line[512];
	while (*text)
	{
		u32 n = 0;
		while (*text && *text != '\n')
		{
			if (n + 1 < sizeof(line))
				line[n++] = *text;
			text++;
		}
		if (*text)
			text++;
		line[n] = 0;
		char* l = pe_trim(line);
		if (!*l || *l == ';' || *l == '#')
			continue;
		if (*l == '[')
		{
			cur = 0;
			char* e = strchr(l, ']');
			if (!e)
				continue;
			*e = 0;
			char* nm = pe_trim(l + 1);
			if (strncasecmp(nm, "input", 5) || !nm[5])
				continue;
			bool num = true;
			for (char* c = nm + 5; *c; c++)
				num &= isdigit((u8)*c) != 0;
			if (num && m->cnt < PE_SECTIONS)
				pe_section_init(cur = &m->sec[m->cnt++]);
			continue;
		}
		char* eq = strchr(l, '=');
		if (!cur || !eq)
			continue;
		*eq = 0;
		char* k = pe_trim(l);
		char* v = eq + 1;
		//inline comments need a blank before them (ids can hold '#event<n>')
		for (char* c = v; *c; c++)
		{
			if ((*c == ';' || *c == '#') && c > v && (c[-1] == ' ' || c[-1] == '\t'))
			{
				*c = 0;
				break;
			}
		}
		v = pe_trim(v);
		char* e;
		if (strcasecmp(k, "DeviceId") == 0)
		{
			strncpy(cur->id, v, PE_ID_MAX - 1);
			cur->id[PE_ID_MAX - 1] = 0;
		}
		else if (strcasecmp(k, "Port") == 0)
		{
			unsigned long p = strtoul(v, &e, 10);
			if (*v && !*e && p < PAD_PORTS)
				cur->port = (u32)p;
		}
		else if (strcasecmp(k, "Deadzone") == 0)
		{
			unsigned long d = strtoul(v, &e, 10);
			if (*v && !*e && d < 100)
				cur->deadzone = (u32)d;
		}
		else
		{
			for (u32 t = 0; t < PE_TARGETS; t++)
				if (strcasecmp(k, pe_names[t]) == 0)
					pe_bind_parse(v, &cur->b[t]);
		}
	}
	//sections w/o an id , or an id an earlier section has , are dropped
	u32 o = 0;
	for (u32 i = 0; i < m->cnt; i++)
	{
		if (!m->sec[i].id[0])
			continue;
		bool dup = false;
		for (u32 j = 0; j < o; j++)
			dup |= strcmp(m->sec[j].id, m->sec[i].id) == 0;
		if (dup)
			continue;
		if (o != i)
			m->sec[o] = m->sec[i];
		o++;
	}
	m->cnt = o;
	return o != 0;
}

bool pe_map_load(pe_map* m, const char* file)
{
	FILE* f = fopen(file, "rb");
	if (!f)
	{
		printf("pad: can't open %s\n", file);
		return false;
	}
	char* buf = 0;
	u32 len = 0, cap = 0;
	for (;;)
	{
		if (len + 4096 + 1 > cap)
			buf = (char*)realloc(buf, cap = cap * 2 + 8192);
		size_t r = fread(buf + len, 1, 4096, f);
		len += (u32)r;
		if (r == 0)
			break;
	}
	fclose(f);
	buf[len] = 0;
	bool ok = pe_map_parse(m, buf);
	free(buf);
	if (!ok)
		printf("pad: %s has no [inputN] section w/ a DeviceId\n", file);
	return ok;
}

const pe_section* pe_map_find(const pe_map* m, const char* id)
{
	for (u32 i = 0; i < m->cnt; i++)
		if (strcmp(m->sec[i].id, id) == 0)
			return &m->sec[i];
	return 0;
}

//base , or base#event<n>
static bool pe_same_dev(const char* id, const char* base)
{
	u32 l = (u32)strlen(base);
	return strncmp(id, base, l) == 0 && (!id[l] || strncmp(id + l, "#event", 6) == 0);
}

s32 pe_pick(const pe_map* m, const char* id, const char* base, const bool* used)
{
	const pe_section* s = pe_map_find(m, id);
	if (s && !used[s - m->sec])
		return (s32)(s - m->sec);
	for (u32 i = 0; i < m->cnt; i++)
		if (!used[i] && pe_same_dev(m->sec[i].id, base))
			return (s32)i;
	return -1;
}

void pe_dev_id(char* out, u32 sz, u16 bus, u16 vendor, u16 product, u16 version, const char* uniq, s32 dup_event)
{
	int n = snprintf(out, sz, "%04x:%04x:%04x:%04x", bus, vendor, product, version);
	if (uniq && *uniq && n >= 0 && (u32)n < sz)
		n += snprintf(out + n, sz - n, ":%s", uniq);
	if (dup_event >= 0 && n >= 0 && (u32)n < sz)
		snprintf(out + n, sz - n, "#event%d", dup_event);
}

void pe_dev_init(pe_dev* d, const pe_section* s)
{
	memset(d, 0, sizeof(*d));
	d->s = s;
	for (u32 i = 0; i < PE_ABS_CODES; i++)
	{
		d->amin[i] = -32768;
		d->amax[i] = 32767;
	}
}

void pe_dev_absinfo(pe_dev* d, u32 code, s32 min, s32 max)
{
	if (code < PE_ABS_CODES && max > min)
	{
		d->amin[code] = min;
		d->amax[code] = max;
	}
}

static s32 pe_clamp(s32 v, s32 lo, s32 hi)
{
	return v < lo ? lo : v > hi ? hi
	                            : v;
}

//a stick value from -1..1 , the deadzone cut and the rest stretched back to the full range
static s32 pe_stick(float n, u32 dz)
{
	float z = dz / 100.0f, a = n < 0 ? -n : n;
	if (a <= z)
		return 0;
	a = (a - z) / (1.0f - z);
	s32 v = (s32)(a * 127.0f + 0.5f);
	v = v > 127 ? 127 : v;
	return n < 0 ? -v : v;
}

bool pe_dev_event(pe_dev* d, u32 type, u32 code, s32 value, bool* exit, bool* shot)
{
	if (!d->s || (type != 1 && type != 3))
		return false;
	bool changed = false, sysrq = type == 1 && code == PE_KEY_SYSRQ && value == 1;
	for (u32 t = 0; t < PE_TARGETS; t++)
	{
		const pe_bind* b = &d->s->b[t];
		s32 nv;
		if (type == 1 && b->kind == PE_KEY && (s32)code == b->code)
		{
			//1 press , 2 autorepeat , 0 release
			s32 on = value != 0;
			nv = pe_is_button(t) ? on : pe_is_trig(t) ? on * 255
			                                          : on * 127;
		}
		else if (type == 1 && b->kind == PE_KEYS && ((s32)code == b->code || (s32)code == b->pos))
		{
			if ((s32)code == b->code)
				d->kneg[t] = value != 0;
			if ((s32)code == b->pos)
				d->kpos[t] = value != 0;
			s32 dv = (s32)d->kpos[t] - (s32)d->kneg[t];
			nv = pe_is_button(t) ? dv > 0 : pe_is_trig(t) ? (dv > 0) * 255
			                                              : dv * 127;
		}
		else if (type == 3 && b->kind == PE_ABS && (s32)code == b->code)
		{
			s32 lo = b->range ? b->min : d->amin[code], hi = b->range ? b->max : d->amax[code];
			float n = (float)(((double)value - lo) / ((double)hi - lo) * 2.0 - 1.0) * b->dir;
			if (pe_is_button(t))
				nv = n > 0.5f;
			else if (pe_is_trig(t))
				nv = pe_clamp((s32)((n + 1.0f) * 0.5f * 255.0f + 0.5f), 0, 255);
			else
				nv = pe_stick(n < -1.0f ? -1.0f : n > 1.0f ? 1.0f
				                                           : n,
				              d->s->deadzone);
		}
		else
			continue;
		sysrq = false;
		if (nv == d->v[t])
			continue;
		if (t == PE_EXIT && nv && exit)
			*exit = true;
		if (t == PE_SHOT && nv && shot)
			*shot = true;
		d->v[t] = nv;
		changed = true;
	}
	if (sysrq && shot)
		*shot = true;
	return changed;
}

bool pe_dev_keys(pe_dev* d, const u8* bits, u32 bytes)
{
	if (!d->s)
		return false;
	bool changed = false;
	for (u32 t = 0; t < PE_TARGETS; t++)
	{
		const pe_bind* b = &d->s->b[t];
		s32 c[2] = { b->code, b->kind == PE_KEYS ? b->pos : -1 };
		if (b->kind != PE_KEY && b->kind != PE_KEYS)
			continue;
		for (u32 k = 0; k < 2; k++)
			if (c[k] >= 0 && (u32)c[k] / 8 < bytes)
				changed |= pe_dev_event(d, 1, c[k], (bits[c[k] / 8] >> (c[k] & 7)) & 1, 0);
	}
	return changed;
}

//a sysfs attribute's first line , false if missing
static bool pe_attr(const char* dir, const char* name, char* out, u32 sz)
{
	char p[512];
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	FILE* f = fopen(p, "rb");
	if (!f)
		return false;
	u32 n = (u32)fread(out, 1, sz - 1, f);
	fclose(f);
	out[n] = 0;
	out[strcspn(out, "\n")] = 0;
	return true;
}

bool pe_sysfs_id(const char* dir, char* base, u32 sz)
{
	static const char* const nm[4] = { "id/bustype", "id/vendor", "id/product", "id/version" };
	u32 v[4];
	char t[PE_UNIQ_MAX + 1];
	for (u32 i = 0; i < 4; i++)
	{
		char* e;
		if (!pe_attr(dir, nm[i], t, sizeof(t)))
			return false;
		unsigned long x = strtoul(t, &e, 16);
		if (e == t || *e || x > 0xFFFF)
			return false;
		v[i] = (u32)x;
	}
	if (!pe_attr(dir, "uniq", t, sizeof(t)))
		t[0] = 0;
	pe_dev_id(base, sz, (u16)v[0], (u16)v[1], (u16)v[2], (u16)v[3], t, -1);
	return true;
}

static void pe_axis(u8* out, s32 v)
{
	s32 cur = (s32)*out - 0x80;
	if ((v < 0 ? -v : v) > (cur < 0 ? -cur : cur))
		*out = (u8)(0x80 + v);
}

void pe_merge(const pe_dev* const* d, u32 n, pad_state out[PAD_PORTS])
{
	for (u32 p = 0; p < PAD_PORTS; p++)
		pe_neutral(&out[p]);
	for (u32 i = 0; i < n; i++)
	{
		if (!d[i] || !d[i]->s)
			continue;
		const pe_dev* e = d[i];
		pad_state* o = &out[e->s->port];
		for (u32 t = 0; t < PE_TRIG_L; t++)
			if (e->v[t])
				o->buttons |= pe_bits[t];
		pe_axis(&o->stick_x, e->v[PE_SX]);
		pe_axis(&o->stick_y, e->v[PE_SY]);
		pe_axis(&o->cstick_x, e->v[PE_CX]);
		pe_axis(&o->cstick_y, e->v[PE_CY]);
		u8* trig[2] = { &o->trig_l, &o->trig_r };
		for (u32 k = 0; k < 2; k++)
		{
			s32 a = e->v[PE_TRIG_L + k];
			if (e->s->b[PE_L + k].kind != PE_NONE)
				a = e->v[PE_L + k] ? 255 : a;
			else if (a >= 0xE0)
				o->buttons |= k ? PAD_R : PAD_L;
			if (a > *trig[k])
				*trig[k] = (u8)a;
		}
	}
}

#ifdef __linux__
#include <linux/input.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <string.h>

#define PE_SLOTS 16
#define PE_PATHS 8
#define PE_NODES 256

struct pe_slot
{
	int fd;//-1 free
	char path[64];//"" : attached (tests)
	char base[PE_ID_MAX];//the id w/o the #event suffix (duplicate counting)
	bool drop;//SYN_DROPPED : the events up to the next SYN_REPORT skipped , then the state read back
	pe_dev d;
};

static pe_map* pe_cfg;
static bool pe_auto, pe_none;
static char pe_paths[PE_PATHS][PATH_MAX];
static char pe_bad[PE_PATHS][PATH_MAX];//the node a listed path is , told it isn't usable , not waited for
static u32 pe_npaths;
static pe_slot pe_slots[PE_SLOTS];
static u32 pe_ports_fed;
static bool pe_told[PE_SECTIONS];//"no device yet" printed
static u8 pe_denied[PE_NODES / 8];//an open failure printed
static int pe_wake[2] = { -1, -1 };
static plat_thread* pe_thr;
static void (*pe_on_exit)();
static void (*pe_on_shot)();

u32 pad_evdev_ports()
{
	u32 n = 0;
	for (u32 i = 0; pe_cfg && i < pe_cfg->cnt; i++)
		if (pe_cfg->sec[i].port + 1 > n)
			n = pe_cfg->sec[i].port + 1;
	return n;
}

u32 pad_evdev_fed()
{
	return pe_ports_fed;
}

bool pad_evdev_init(const char* map_file, const char* devs)
{
	if (!map_file)
	{
		printf("pad: --pad-evdev needs --pad-map\n");
		return false;
	}
	for (u32 i = 0; i < PE_SLOTS; i++)
		pe_slots[i].fd = -1;
	memset(pe_told, 0, sizeof(pe_told));
	memset(pe_denied, 0, sizeof(pe_denied));
	memset(pe_bad, 0, sizeof(pe_bad));
	pe_cfg = (pe_map*)calloc(1, sizeof(pe_map));
	if (!pe_map_load(pe_cfg, map_file))
		return false;
	pe_auto = !devs || strcmp(devs, "auto") == 0;
	pe_none = devs && strcmp(devs, "none") == 0;
	pe_npaths = 0;
	if (!pe_auto && !pe_none)
	{
		const char* p = devs;
		while (*p)
		{
			const char* e = strchr(p, ',');
			u32 n = e ? (u32)(e - p) : (u32)strlen(p);
			if (n == 0 || n >= sizeof(pe_paths[0]) || pe_npaths == PE_PATHS)
			{
				printf("pad: bad --pad-evdev list %s\n", devs);
				return false;
			}
			memcpy(pe_paths[pe_npaths], p, n);
			pe_paths[pe_npaths++][n] = 0;
			p += n + (e ? 1 : 0);
		}
	}
	pe_ports_fed = 0;
	for (u32 i = 0; i < pe_cfg->cnt; i++)
		pe_ports_fed |= 1 << pe_cfg->sec[i].port;
	return true;
}

//the mapped axes' values and the mapped keys' states , now
static bool pe_sync(pe_slot* sl)
{
	const pe_section* s = sl->d.s;
	bool changed = false;
	for (u32 t = 0; t < PE_TARGETS; t++)
	{
		struct input_absinfo ai;
		if (s->b[t].kind == PE_ABS && ioctl(sl->fd, EVIOCGABS(s->b[t].code), &ai) == 0)
		{
			pe_dev_absinfo(&sl->d, s->b[t].code, ai.minimum, ai.maximum);
			changed |= pe_dev_event(&sl->d, EV_ABS, s->b[t].code, ai.value, 0);
		}
	}
	u8 kb[PE_KEY_CODES / 8];
	memset(kb, 0, sizeof(kb));
	if (ioctl(sl->fd, EVIOCGKEY(sizeof(kb)), kb) >= 0)
		changed |= pe_dev_keys(&sl->d, kb, sizeof(kb));
	return changed;
}

static pe_slot* pe_slot_new(int fd, const char* path, const char* base, const pe_section* s)
{
	for (u32 i = 0; i < PE_SLOTS; i++)
	{
		pe_slot* sl = &pe_slots[i];
		if (sl->fd >= 0)
			continue;
		sl->fd = fd;
		sl->drop = false;
		snprintf(sl->path, sizeof(sl->path), "%s", path);
		snprintf(sl->base, sizeof(sl->base), "%s", base);
		pe_dev_init(&sl->d, s);
		pe_sync(sl);
		return sl;
	}
	return 0;
}

bool pad_evdev_attach(int fd, const char* id)
{
	const pe_section* s = pe_cfg ? pe_map_find(pe_cfg, id) : 0;
	if (!s || !pe_slot_new(fd, "", id, s))
		return false;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	return true;
}

//the id w/o the duplicate suffix , -1 if it isn't an input device ; a failed open (eacces) told once a node
static int pe_open(const char* path, u32 num, char* base, u32 sz)
{
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
	{
		if (errno != ENOENT && num < PE_NODES && !(pe_denied[num / 8] & (1 << (num & 7))))
		{
			pe_denied[num / 8] |= 1 << (num & 7);
			printf("pad: can't open %s (%s)\n", path, strerror(errno));
		}
		return -1;
	}
	struct input_id iid;
	char uniq[PE_UNIQ_MAX + 1];
	memset(uniq, 0, sizeof(uniq));
	if (ioctl(fd, EVIOCGID, &iid) < 0)
	{
		close(fd);
		return -1;
	}
	if (ioctl(fd, EVIOCGUNIQ(PE_UNIQ_MAX), uniq) < 0)
		uniq[0] = 0;
	pe_dev_id(base, sz, iid.bustype, iid.vendor, iid.product, iid.version, uniq, -1);
	return fd;
}

static int pe_num_cmp(const void* a, const void* b)
{
	u32 x = *(const u32*)a, y = *(const u32*)b;
	return x < y ? -1 : x > y;
}

static bool pe_listed(u32 i, const char* path)
{
	char rp[PATH_MAX];
	return strcmp(pe_paths[i], path) == 0 || (realpath(pe_paths[i], rp) && strcmp(rp, path) == 0);
}

static bool pe_wanted(const char* path)
{
	bool w = pe_auto;
	for (u32 i = 0; i < pe_npaths && !w; i++)
		w = pe_listed(i, path);
	return w;
}

//true if a section (auto) or a listed path has no open device ; listed paths that aren't event nodes or no
//section names aren't waited for (told once)
static bool pe_missing()
{
	if (pe_none)
		return false;
	for (u32 i = 0; pe_auto && i < pe_cfg->cnt; i++)
	{
		bool open = false;
		for (u32 k = 0; k < PE_SLOTS; k++)
			open |= pe_slots[k].fd >= 0 && pe_slots[k].d.s == &pe_cfg->sec[i];
		if (!open)
			return true;
	}
	bool miss = false;
	for (u32 i = 0; i < pe_npaths; i++)
	{
		char rp[PATH_MAX], c;
		u32 n;
		//not there (yet , a replug) : wait
		if (!realpath(pe_paths[i], rp))
		{
			miss = true;
			continue;
		}
		if (strcmp(pe_bad[i], rp) == 0)
			continue;
		if (sscanf(rp, "/dev/input/event%u%c", &n, &c) != 1)
		{
			printf("pad: %s isn't an evdev node (%s)\n", pe_paths[i], rp);
			snprintf(pe_bad[i], sizeof(pe_bad[i]), "%s", rp);
			continue;
		}
		bool open = false;
		for (u32 k = 0; k < PE_SLOTS; k++)
			open |= pe_slots[k].fd >= 0 && strcmp(pe_slots[k].path, rp) == 0;
		miss |= !open;
	}
	return miss;
}

//a listed node w/o a section : told once , not waited for
static void pe_unmatched(const char* path, const char* id)
{
	for (u32 i = 0; i < pe_npaths; i++)
	{
		if (!pe_listed(i, path) || strcmp(pe_bad[i], path) == 0)
			continue;
		printf("pad: %s (%s) , no section names it\n", path, id);
		snprintf(pe_bad[i], sizeof(pe_bad[i]), "%s", path);
	}
}

//every /dev/input/eventN in N order , the ids from sysfs (duplicates get #event<N>) , opens only the wanted ones a
//section takes (the node itself when sysfs isn't there)
static void pe_scan()
{
	DIR* dir = opendir("/dev/input");
	if (!dir)
		return;
	u32 nums[PE_NODES], cnt = 0;
	struct dirent* de;
	while ((de = readdir(dir)) && cnt < PE_NODES)
	{
		char* e;
		if (strncmp(de->d_name, "event", 5) == 0 && isdigit((u8)de->d_name[5]))
		{
			unsigned long n = strtoul(de->d_name + 5, &e, 10);
			if (!*e)
				nums[cnt++] = (u32)n;
		}
	}
	closedir(dir);
	qsort(nums, cnt, sizeof(nums[0]), pe_num_cmp);
	bool used[PE_SECTIONS];
	memset(used, 0, sizeof(used));
	for (u32 k = 0; k < PE_SLOTS; k++)
		if (pe_slots[k].fd >= 0 && pe_slots[k].d.s)
			used[pe_slots[k].d.s - pe_cfg->sec] = true;
	static char seen[PE_NODES][PE_ID_MAX];
	u32 nseen = 0;
	for (u32 i = 0; i < cnt; i++)
	{
		char path[64], sys[64], base[PE_ID_MAX], id[PE_ID_MAX];
		snprintf(path, sizeof(path), "/dev/input/event%u", nums[i]);
		snprintf(sys, sizeof(sys), "/sys/class/input/event%u/device", nums[i]);
		pe_slot* open = 0;
		for (u32 k = 0; k < PE_SLOTS; k++)
			if (pe_slots[k].fd >= 0 && strcmp(pe_slots[k].path, path) == 0)
				open = &pe_slots[k];
		int fd = -1;
		if (open)
			snprintf(base, sizeof(base), "%s", open->base);
		else if (!pe_sysfs_id(sys, base, sizeof(base)) && (fd = pe_open(path, nums[i], base, sizeof(base))) < 0)
			continue;
		bool dup = false;
		for (u32 k = 0; k < nseen && !dup; k++)
			dup = strcmp(seen[k], base) == 0;
		if (!dup)
			snprintf(seen[nseen++], PE_ID_MAX, "%s", base);
		if (open)
			continue;
		snprintf(id, sizeof(id), "%s", base);
		if (dup)
		{
			u32 l = (u32)strlen(id);
			snprintf(id + l, sizeof(id) - l, "#event%u", nums[i]);
		}
		s32 si = pe_wanted(path) ? pe_pick(pe_cfg, id, base, used) : -1;
		if (si >= 0 && fd < 0)
		{
			char b2[PE_ID_MAX];
			fd = pe_open(path, nums[i], b2, sizeof(b2));
			//sysfs and the node disagree (replaced mid scan) : the next scan
			if (fd >= 0 && strcmp(b2, base) != 0)
			{
				close(fd);
				fd = -1;
			}
			if (fd < 0)
				continue;
		}
		pe_slot* sl = si >= 0 ? pe_slot_new(fd, path, base, &pe_cfg->sec[si]) : 0;
		if (!sl)
		{
			if (fd >= 0)
				close(fd);
			if (si < 0 && !pe_auto)
				pe_unmatched(path, id);
			continue;
		}
		used[si] = true;
		const pe_section* s = sl->d.s;
		printf("pad: %s (%s) on port %u%s%s\n", path, id, s->port + 1, strcmp(id, s->id) ? " , as " : "", strcmp(id, s->id) ? s->id : "");
	}
	for (u32 k = 0; k < pe_cfg->cnt; k++)
	{
		if (used[k] || pe_told[k])
			continue;
		pe_told[k] = true;
		printf("pad: no device for %s (port %u) yet\n", pe_cfg->sec[k].id, pe_cfg->sec[k].port + 1);
	}
}

static void pe_publish()
{
	const pe_dev* d[PE_SLOTS];
	for (u32 i = 0; i < PE_SLOTS; i++)
		d[i] = pe_slots[i].fd >= 0 ? &pe_slots[i].d : 0;
	pad_state st[PAD_PORTS];
	pe_merge(d, PE_SLOTS, st);
	for (u32 p = 0; p < PAD_PORTS; p++)
		if (pe_ports_fed & (1 << p))
			pad_set(p, &st[p]);
}

static void pe_close(pe_slot* sl)
{
	if (sl->path[0])
		printf("pad: %s gone\n", sl->path);
	close(sl->fd);
	sl->fd = -1;
	sl->drop = false;
	sl->d.s = 0;
}

static u32 pe_thread(void*)
{
	u64 last_scan = 0;
	bool dirty = true;
	for (;;)
	{
		u64 now = plat_time_us();
		if (!pe_none && (last_scan == 0 || now - last_scan >= 1000000))
		{
			last_scan = now;
			if (pe_missing())
			{
				pe_scan();
				dirty = true;
			}
		}
		if (dirty)
			pe_publish();
		dirty = false;

		struct pollfd pf[PE_SLOTS + 1];
		pe_slot* ps[PE_SLOTS + 1];
		u32 n = 0;
		pf[n].fd = pe_wake[0];
		pf[n].events = POLLIN;
		ps[n++] = 0;
		for (u32 i = 0; i < PE_SLOTS; i++)
		{
			if (pe_slots[i].fd < 0)
				continue;
			pf[n].fd = pe_slots[i].fd;
			pf[n].events = POLLIN;
			ps[n++] = &pe_slots[i];
		}
		int r = poll(pf, n, pe_none ? -1 : 250);
		if (r < 0 && errno != EINTR)
		{
			//no more input : the ports neutral , not stuck
			printf("pad: the evdev reader stops (%s)\n", strerror(errno));
			for (u32 i = 0; i < PE_SLOTS; i++)
				if (pe_slots[i].fd >= 0)
					pe_close(&pe_slots[i]);
			pe_publish();
			break;
		}
		if (r <= 0)
			continue;
		if (pf[0].revents)
			break;
		for (u32 i = 1; i < n; i++)
		{
			if (!pf[i].revents)
				continue;
			pe_slot* sl = ps[i];
			struct input_event ev[64];
			ssize_t got = read(sl->fd, ev, sizeof(ev));
			if (got < 0 && (errno == EAGAIN || errno == EINTR))
				continue;
			if (got <= 0)
			{
				//ENODEV (unplugged) , eof (a test pipe) , errors : neutral until it's back
				pe_close(sl);
				dirty = true;
				continue;
			}
			bool exit = false, shot = false;
			for (u32 k = 0; k < (u32)got / sizeof(ev[0]); k++)
			{
				const struct input_event* e = &ev[k];
				if (e->type == EV_SYN && e->code == SYN_DROPPED)
					sl->drop = true;
				else if (!sl->drop)
					dirty |= pe_dev_event(&sl->d, e->type, e->code, e->value, &exit, &shot);
				else if (e->type == EV_SYN && e->code == SYN_REPORT)
				{
					sl->drop = false;
					dirty |= pe_sync(sl);
				}
			}
			if (exit && pe_on_exit)
				pe_on_exit();
			if (shot && pe_on_shot)
				pe_on_shot();
		}
	}
	return 0;
}

bool pad_evdev_start(void (*on_exit)(), void (*on_shot)())
{
	if (!pe_cfg || pe_thr)
		return false;
	if (pipe(pe_wake) < 0)
		return false;
	pe_on_exit = on_exit;
	pe_on_shot = on_shot;
	pe_thr = plat_thread_create(pe_thread, 0);
	return pe_thr != 0;
}

void pad_evdev_stop()
{
	if (pe_thr)
	{
		char c = 1;
		if (write(pe_wake[1], &c, 1) != 1)
			printf("pad: can't wake the evdev thread\n");
		plat_thread_join(pe_thr);
		pe_thr = 0;
	}
	for (u32 i = 0; i < 2; i++)
	{
		if (pe_wake[i] >= 0)
			close(pe_wake[i]);
		pe_wake[i] = -1;
	}
	for (u32 i = 0; i < PE_SLOTS; i++)
	{
		if (pe_slots[i].fd >= 0)
			close(pe_slots[i].fd);
		pe_slots[i].fd = -1;
		pe_slots[i].d.s = 0;
	}
	if (pe_cfg)
	{
		pe_publish();
		free(pe_cfg);
	}
	pe_cfg = 0;
	pe_ports_fed = 0;
}

#else

bool pad_evdev_init(const char*, const char*)
{
	printf("pad: --pad-map / --pad-evdev need linux evdev\n");
	return false;
}
u32 pad_evdev_ports()
{
	return 0;
}
u32 pad_evdev_fed()
{
	return 0;
}
bool pad_evdev_attach(int, const char*)
{
	return false;
}
bool pad_evdev_start(void (*)(), void (*)())
{
	return false;
}
void pad_evdev_stop()
{
}

#endif
