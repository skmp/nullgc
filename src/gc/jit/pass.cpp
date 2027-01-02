//pass manager , the profiles
#include "pass.h"
#include "ra.h"

jit_dbg jit_debug;
#if NGC_AOT
bool jit_board;
void (*pm_left)(nfn& f, const char* pass);
#endif

void jit_debug_env()
{
	const char* v = getenv("NGC_JIT_VALIDATE");
	jit_debug.validate = v && *v && *v != '0';
	const char* d = getenv("NGC_JIT_DUMP");
	jit_debug.dump[0] = 0;
	if (d)
		snprintf(jit_debug.dump, sizeof(jit_debug.dump), "%s", d);
}

//pass is in the comma list (or the list is "all")
bool jit_dump_on(const char* pass)
{
	const char* l = jit_debug.dump;
	if (!*l)
		return false;
	if (strcmp(l, "all") == 0)
		return true;
	u32 n = strlen(pass);
	while (*l)
	{
		const char* e = strchr(l, ',');
		u32 k = e ? (u32)(e - l) : (u32)strlen(l);
		if (k == n && memcmp(l, pass, n) == 0)
			return true;
		if (!e)
			break;
		l = e + 1;
	}
	return false;
}

bool pm_run(nfn& f, const jit_profile& p, char* err, u32 errcap)
{
	if (errcap)
		err[0] = 0;
	if (f.props & P_VEC)
	{
		snprintf(err, errcap, "%s: a vertex kernel (nir_vec.h) , no pass takes one", p.name);
		return false;
	}
	if (jit_dump_on("form"))
	{
		printf("---- form (%s)\n", p.name);
		nir_dump(f, stdout);
	}
	for (u32 i = 0; i < p.npipe; i++)
	{
		const jit_pass& x = *p.pipe[i];
		if (x.needs & ~f.props)
		{
			snprintf(err, errcap, "%s: needs props 0x%X , has 0x%X", x.name, x.needs, f.props);
			return false;
		}
		x.run(f, p);
		//a failed pass gives nothing (the region is as it left it , for the dumps)
		if (!f.fail)
			f.props = (f.props & ~x.kills) | x.gives;
		if (f.oflow)
		{
			snprintf(err, errcap, "%s: arena overflow", x.name);
			return false;
		}
		if (f.fail)
		{
			snprintf(err, errcap, "%s: %s", x.name, nir_fail_msg(f));
			return false;
		}
#if NGC_AOT
		if (pm_left)
			pm_left(f, x.name);
		//a whole function's nodes and lists outgrow the 16 bit ids w/o this (half of them are dead after a rewrite)
		if (nir_big(f) && ((f.nn > f.maxn / 3 && f.nn - f.nseq > f.nn / 4) || f.npool > f.maxpool / 3))
			nir_compact(f);
#endif
		if (jit_dump_on(x.name))
		{
			printf("---- %s (%s)\n", x.name, p.name);
			nir_dump(f, stdout);
		}
		if (jit_debug.validate)
		{
			char e[256];
			if (!(f.props & P_CFG))
				cfg_build(f);
			if (!nir_validate(f, e, sizeof(e)))
			{
				snprintf(err, errcap, "after %s: %s", x.name, e);
				return false;
			}
			if ((f.props & P_RA) && !(f.props & P_GRA) && f.hd && !ra_validate(f, *f.hd, e, sizeof(e)))
			{
				snprintf(err, errcap, "after %s: ra: %s", x.name, e);
				return false;
			}
		}
	}
	return true;
}

//---- profiles ----
static const jit_pass* const pipe_lift[] = { &P_lift };
static const jit_pass* const pipe_light[] = { &P_gdead, &P_lift, &P_ctrack, &P_dce };
static const jit_pass* const pipe_full[] = { &P_gdead, &P_lift, &P_ctrack, &P_dce };
#define NPIPE(a) (u8)(sizeof(a) / sizeof(a[0]))

const jit_profile kIrintInterp = { "irint_interp", GISA_BLK_CAP, 1, false, false, true, false, 0, pipe_lift, NPIPE(pipe_lift) };
const jit_profile kIrintNoOpt = { "irint_noopt", GISA_BLK_CAP, 1, false, false, false, false, 2, pipe_lift, NPIPE(pipe_lift) };
const jit_profile kIrint = { "irint", GISA_BLK_CAP, 1, false, false, false, false, 2, pipe_light, NPIPE(pipe_light) };
const jit_profile kIrintFull = { "irint_full", 255, 16, true, true, false, false, 2, pipe_full, NPIPE(pipe_full) };

static const jit_profile* const profiles[] = { &kIrint, &kIrintNoOpt, &kIrintInterp, &kIrintFull };

const jit_profile* jit_profile_find(const char* name)
{
	for (u32 i = 0; i < sizeof(profiles) / sizeof(profiles[0]); i++)
		if (strcmp(profiles[i]->name, name) == 0)
			return profiles[i];
	return 0;
}
