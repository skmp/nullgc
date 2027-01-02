//gxreplay : a recording (nullGC --gx-rec , src/gc/gx/meas/gx_rec.h) again , through the gx thread's own loop (gx_drain_run and all
//behind it) on this thread , no guest . times a frame , or the clipper backend's tape for a compare of two versions
//
//what is timed : the runs of gx_drain_run . what isn't : the ring's bytes (written as the cpu's burst did , --ahead KB at a time , so the
//gx finds them in the caches) , the guest ram that changed . so the l2 has the gx' data alone , the game's cpu thread has most of it for
//itself (--noise KB : another thread walks that much memory meanwhile)
//--io core : a core that is through w/ everything at once , behind the driver (clipper_drv.cpp) and window mode as on the board . its
//registers are plain memory , no bridge ; its arenas are cached memory , the board's are write combining : counted , not timed
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/gc_context.h"
#include "gc/gx/gx_cp.h"
#include "gc/gx/gx_fifo.h"
#include "gc/gx/gx_note.h"
#include "gc/gx/backend.h"
#include "gc/gx/xf/xf.h"
#include "gc/gx/xf/xk.h"
#include "gc/gx/clipper/clipper.h"
#include "gc/gx/clipper/crl_enc.h"
#include "gc/gx/meas/gx_rec.h"
#include "gc/gx/meas/gx_ideal.h"
#include "gc/gx/meas/gx_count.h"
#include "gc/aot/aot_file.h"
#include "gc/mem/gmem.h"
#include "platform/plat.h"
#include "platform/plat_pin.h"
#include <algorithm>
#include <atomic>
#include <errno.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

//this thread's time : what else runs on its core isn't in it (--wall : the clock)
static clockid_t clk_id = CLOCK_THREAD_CPUTIME_ID;
static u64 ns()
{
	struct timespec t;
	clock_gettime(clk_id, &t);
	return (u64)t.tv_sec * 1000000000ull + t.tv_nsec;
}

//---- the core (meas/gx_ideal.h)
static gx_ideal qio;
static bool a_small;
static void* q_open()
{
	if (!qio.open())
	{
		printf("gxreplay: mmap : %s\n", strerror(errno));
		exit(2);
	}
	if (a_small)
	{
		//the prims' arenas : the same 16 KB again and again , always in the l1 or nearly
		const u32 k = 16384;
		const int f = (int)memfd_create("arena", 0);
		bool ok = f >= 0 && ftruncate(f, k) == 0;
		for (u32 a = 0; ok && a < 2 * GV_PRIM_SIZE; a += k)
			ok = mmap(qio.m + (GV_PRIM_BASE(0) - CLIPPER_DDR_BASE) + a, k, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, f, 0) != MAP_FAILED;
		if (!ok)
		{
			printf("gxreplay: --arena small : %s\n", strerror(errno));
			exit(2);
		}
	}
	return &qio;
}

//---- the recording
struct op
{
	u32 kind, a, b;
	const u8* p;
	u32 n;
};
static std::vector<u8> file;
static gxr_state* st0;
static std::vector<op> ops;
static u32 n_frames;
static gxr_frame_info fi_0, fi_1;//the first frame's , the last one's
static bool xf_as = true;//the transform it was recorded w/
struct line
{
	u32 a;
	const u8* p;
};
static std::vector<line> undo;//lines that change , as they are first

static void bad(const char* s)
{
	printf("gxreplay: %s\n", s);
	exit(2);
}

static void load(const char* fn)
{
	FILE* f = fopen(fn, "rb");
	if (!f)
		bad("can't read the recording");
	fseek(f, 0, SEEK_END);
	file.resize((size_t)ftell(f));
	rewind(f);
	if (fread(file.data(), 1, file.size(), f) != file.size())
		bad("can't read the recording");
	fclose(f);
	gxr_head h;
	if (file.size() < sizeof(h))
		bad("not a recording");
	memcpy(&h, file.data(), sizeof(h));
	if (h.magic != GXR_MAGIC || h.version != GXR_VERSION)
		bad("not a recording , another version , or one that never ended");
	if (h.state != sizeof(gxr_state))
		bad("a recording of another build (its state has another size) : use the gxreplay made w/ that nullGC");
	size_t at = sizeof(h);
	bool end = false;
	//(a line's record in the file : in ram's order , the highest address first)
	std::vector<const u8*> l(RAM_SIZE / 32, nullptr), l0(RAM_SIZE / 32, nullptr);
	while (!end)
	{
		gxr_rec r;
		if (at + sizeof(r) > file.size())
			bad("the recording ends too early");
		memcpy(&r, &file[at], sizeof(r));
		at += sizeof(r);
		if (r.n > file.size() - at)
			bad("the recording ends too early");
		const u8* p = &file[at];
		at += r.n;
		if (r.kind == GXR_STATE)
		{
			st0 = new gxr_state;
			memcpy((void*)st0, p, sizeof(*st0));
		}
		else if (r.kind == GXR_END)
			end = true;
		else if (r.kind == GXR_MEM)
		{
			//the first time : there from the start . later : what differs from what was there
			if (r.a > RAM_SIZE || r.n > RAM_SIZE - r.a || (r.a | r.n) & 31)
				bad("a damaged recording (ram)");
			for (u32 i = 0; i < r.n; i += 32)
			{
				const u32 a = r.a + i;
				const u8* q = p + r.n - 32 - i;
				const u8*& c = l[a >> 5];
				if (!l0[a >> 5])
				{
					l0[a >> 5] = c = q;
					memcpy(gptr(a, 32), q, 32);
					continue;
				}
				if (!memcmp(c, q, 32))
					continue;
				if (c == l0[a >> 5])
					undo.push_back({ a, c });
				c = q;
				ops.push_back({ GXR_MEM, a, 32, q, 32 });
			}
		}
		else
		{
			if ((r.kind == GXR_DATA && (r.a > RAM_SIZE || r.n > RAM_SIZE - r.a)) || (r.kind == GXR_RING && (r.n != 4 || r.a > RAM_SIZE || r.b > RAM_SIZE - r.a)))
				bad("a damaged recording (the ring)");
			n_frames += r.kind == GXR_FRAME;
			if (r.kind == GXR_FRAME && r.n != sizeof(gxr_frame_info))
				bad("a damaged recording (a frame)");
			ops.push_back({ r.kind, r.a, r.b, p, r.n });
		}
	}
	if (!st0 || !n_frames)
		bad("nothing in the recording");
	static const char* const pn[] = { "record", "compact", "strip" };//CRL_*
	printf("gxreplay: %s : %u frames , %.1f MB , %u lines of ram change (at most) , recorded w/ %s , %s prims , guest ram %s\n", fn, n_frames,
	       file.size() / 1048576.0, (u32)undo.size(), st0->xf_fast ? "--xf-fast" : "--xf-exact", pn[st0->c.compact % 3],
	       st0->c.window ? "in the window" : "mirrored");
}

//---- a pass
struct frame
{
	u64 t;//ns
	u32 runs, looks;//gx_rp_run , times the clock was read around some
	u64 bytes;
	io_cnt io;
	gx_stats_t s;
};
static u32 ahead = 32768;
static u64 t_clk;//ns the clock itself takes
static std::vector<u32> w_run;

//w/ names of their own in a profile
static __attribute__((noinline)) void rp_feed(const op* o)
{
	memcpy(gptr(o->a, o->n), o->p, o->n);
}
static __attribute__((noinline)) void rp_runs()
{
	for (u32 w : w_run)
		gx_rp_run(w);
}

//---- the other core's part : the ring's bytes , and the notes of copy loops (gx_note.h) as if each list draw's vertices came from one
struct note
{
	u32 key, n, sz;
	std::vector<u16> ix;
};
static std::vector<std::vector<note>> notes;//by batch
static std::map<std::vector<u8>, u16> n_seen;//the last one's vertices so far
static u32 n_batch, n_mode;//1 : they're looked for , 2 : they're there
static void n_spy(u32 key, u32 n, u32 sz)
{
	static u32 end, b0, i0;
	const u32 pa = key & ((1u << NT_LAP) - 1), top = gc_ctx()->gx.base + gc_ctx()->gx.size;
	if (pa + n * sz > top)
	{
		end = 0;
		return;
	}
	if (notes.size() <= n_batch)
		notes.resize(n_batch + 1);
	if (key != end || notes[b0][i0].sz != sz)
	{
		b0 = n_batch;
		i0 = (u32)notes[b0].size();
		notes[b0].push_back({ key, 0, sz, {} });
		n_seen.clear();
	}
	note& o = notes[b0][i0];
	for (u32 i = 0; i < n; i++)
	{
		const u8* p = gptr(pa + i * sz, sz);
		o.ix.push_back(n_seen.emplace(std::vector<u8>(p, p + sz), (u16)n_seen.size()).first->second);
	}
	o.n += n;
	end = key + n * sz;
}
static u64 n_made;
static std::vector<const op*> w_feed;
static void feed_all()
{
	for (const op* o : w_feed)
		rp_feed(o);
	if (n_mode != 2 || n_batch >= notes.size())
		return;
	for (const note& o : notes[n_batch])
	{
		gx_nt.on = 1;
		gx_nt.k = 0;
		u16* x = gx_note_open(o.key, o.n, o.sz, 0);
		if (x)
			memcpy(x, o.ix.data(), o.n * 2);
		n_made += x != 0;
	}
}
static bool other;
static std::atomic<u32> f_ask{ 0 }, f_done{ 0 };
static std::atomic<bool> f_stop{ false };
static void feeder()
{
	plat_thread_pin(PIN_CPU);
	for (u32 n = 0;;)
	{
		while (f_ask.load(std::memory_order_acquire) == n)
		{
			if (f_stop)
				return;
			plat_cpu_relax();
		}
		n++;
		feed_all();
		f_done.store(n, std::memory_order_release);
	}
}
static void feed()
{
	if (other)
	{
		const u32 n = f_ask.load(std::memory_order_relaxed) + 1;
		f_ask.store(n, std::memory_order_release);
		while (f_done.load(std::memory_order_acquire) != n)
			plat_cpu_relax();
	}
	else
		feed_all();
	w_feed.clear();
}

static void pass(std::vector<frame>& out)
{
	n_batch = 0;
	for (const line& l : undo)
		memcpy(gptr(l.a, 32), l.p, 32);
	gx_cp_load(st0);
	xf_load(st0->sv);
	gx_clipper_load(&st0->c);
	frame f = {};
	u32 fed = 0, size = 0;
	io_cnt i0 = qio.n;
	gx_stats_t s0 = gx_stats;
	const auto go = [&] {
		if (!w_run.empty() || !w_feed.empty())
			feed();
		if (!w_run.empty())
		{
			const u64 t = ns();
			rp_runs();
			const u64 d = ns() - t;
			f.t += d > t_clk ? d - t_clk : 0;
			f.runs += (u32)w_run.size();
			f.looks++;
			w_run.clear();
			n_batch++;
			gx_rp_fences();
		}
		fed = 0;
	};
	for (const op& o : ops)
		switch (o.kind)
		{
		case GXR_RING: {
			go();
			u32 at;
			memcpy(&at, o.p, 4);
			gx_rp_ring(o.a, o.b, at);
			size = o.b;
			break;
		}
		case GXR_DATA:
			//(never over bytes that haven't run)
			if (fed && fed + o.n > std::min(ahead, size / 2))
				go();
			w_feed.push_back(&o);
			fed += o.n;
			f.bytes += o.n;
			break;
		case GXR_RUN:
			for (u32 i = 0; i < o.n; i += 4)
			{
				u32 w;
				memcpy(&w, o.p + i, 4);
				w_run.push_back(w);
			}
			break;
		case GXR_MEM:
			go();
			memcpy(gptr(o.a, 32), o.p, 32);
			break;
		case GXR_EFB:
			go();
			//(a poke : the same but for the word)
			gx_be->peek(o.a & 1023, o.a >> 10 & 1023, o.a >> 20 & 1);
			break;
		case GXR_ABORT:
			go();
			gx_cp_abort();
			break;
		case GXR_SYNC:
			go();
			gx_tri_flush();
			break;
		case GXR_FRAME: {
			go();
			for (u32 k = 0; k < sizeof(f.io) / 8; k++)
				((u64*)&f.io)[k] = ((u64*)&qio.n)[k] - ((u64*)&i0)[k];
			for (u32 k = 0; k < sizeof(f.s) / 4; k++)
				((u32*)&f.s)[k] = ((u32*)&gx_stats)[k] - ((u32*)&s0)[k];
			gxr_frame_info fi;
			memcpy(&fi, o.p, sizeof(fi));
			fi_0 = out.empty() ? fi : fi_0;
			fi_1 = fi;
			//all counts as they were , or it isn't the same thing (another transform : the triangles' may differ)
			if (memcmp(&fi.s, &f.s, xf_as ? sizeof(f.s) : offsetof(gx_stats_t, tris)))
			{
				printf("gxreplay: frame %u isn't what was recorded : draws %u (%u) , vertices %u (%u) , commands %u (%u) , triangles %u (%u) , rejected %u (%u) , clipped %u (%u)\n",
				       (u32)out.size(), f.s.draws, fi.s.draws, f.s.vertices, fi.s.vertices, f.s.cmds, fi.s.cmds, f.s.tris, fi.s.tris, f.s.tris_rej, fi.s.tris_rej, f.s.tris_clip, fi.s.tris_clip);
				exit(1);
			}
			out.push_back(f);
			f = {};
			//(nobody waits here : the vertex kernels of the types so far , not in the times)
			while (xk_work())
				xk_field();
			i0 = qio.n;
			s0 = gx_stats;
			break;
		}
		}
	go();
}

//v sorted
static f64 at(const std::vector<f64>& v, f64 q)
{
	return v[(size_t)(q * (f64)(v.size() - 1) + 0.5)];
}

//the vertex kernels of an aot file (its section VERT , docs/dynarec/AOT-FILE.md 1.5) : whatever it is for , xk_init checks them
static void kernels_of(const char* n)
{
	static std::vector<u8> b;
	FILE* f = fopen(n, "rb");
	int c;
	while (f && (c = fgetc(f)) != EOF)
		b.push_back((u8)c);
	if (f)
		fclose(f);
	static const char k[] = "\nbinary-offset: ";
	const auto t = std::search(b.begin(), b.end(), k, k + sizeof(k) - 1);
	const u64 o = b.end() - t > 32 ? (u64)atoi((const char*)&*t + sizeof(k) - 1) : b.size();
	af_head h;
	if (o + sizeof(h) <= b.size())
	{
		memcpy(&h, &b[o], sizeof(h));
		for (u32 i = 0; i < h.nsect && o + sizeof(h) + (i + 1) * sizeof(af_sect) <= b.size(); i++)
		{
			af_sect s;
			memcpy(&s, &b[o + sizeof(h) + i * sizeof(s)], sizeof(s));
			if (memcmp(s.id, "VERT", 4) || o + s.ofs + s.bytes > b.size())
				continue;
			xk_file_use(&b[o + s.ofs], s.bytes);
			return;
		}
	}
	bad("no aot file w/ vertex kernels");
}

static void usage()
{
	printf("usage: gxreplay [options] recording\n"
	       "  --io null        times : a tape into /dev/null (guest ram mirrored : compares and uploads the board doesn't have)\n"
	       "  --io core        times : a core that answers at once , guest ram in the window (default : as the board)\n"
	       "  --io tape:file   the tape , one pass : two versions' are the same or not . where the frames are in it is printed\n"
	       "  --passes n       the recording n times (default 5) , the first frame of each isn't counted\n"
	       "  --ahead kb       ring bytes written before they're run (default 32)\n"
	       "  --arena small    --io core : the prims always into the same 16 KB (default ram : cached memory)\n"
	       "  --noise kb       another thread reads that much memory , over and over\n"
	       "  --feed own|other who writes the ring's bytes : this thread (default) or one on the other core\n"
	       "  --notes          each list draw's vertices have numbers , as if they came from a copy loop's index list (gx_note.h)\n"
	       "  --wall           the clock's time , not this thread's\n"
	       "  --xf fast|exact  another transform than it was recorded w/\n"
	       "  --prims compact|strips  other prims than it was recorded w/\n"
	       "  --verts v        --gx-verts\n"
	       "  --kernels v      --gx-kernels (default : off)\n"
	       "  --kernels-of f   .. on , the first ones out of aot file f\n"
	       "  --each           a line a frame\n");
#if NGC_GX_COUNT
	printf("  --gx-count file  the counters (one pass) , the report there (- : here)\n");
#endif
	exit(2);
}

int main(int argc, char** argv)
{
	setvbuf(stdout, 0, _IOLBF, 0);
	const char *fn = 0, *io = "core";
	u32 passes = 5, noise = 0;
	int xf = -1, prims = -1;
	bool each = false;
	gc_config_init(&gc_cfg);
	for (int i = 1; i < argc; i++)
	{
		const std::string a = argv[i];
		const char* v = i + 1 < argc ? argv[i + 1] : 0;
		if (a == "--each")
			each = true;
		else if (a == "--notes")
			n_mode = 1;
		else if (a == "--wall")
			clk_id = CLOCK_MONOTONIC;
		else if (a[0] != '-' && !fn)
			fn = argv[i];
		else if (!v)
			usage();
		else if (a == "--io" && (!strcmp(v, "null") || !strcmp(v, "core") || !strncmp(v, "tape:", 5)))
			io = argv[++i];
		else if (a == "--passes" && atoi(v) > 0)
			passes = (u32)atoi(argv[++i]);
		else if (a == "--ahead" && atoi(v) > 0)
			ahead = (u32)atoi(argv[++i]) * 1024;
		else if (a == "--feed" && (!strcmp(v, "own") || !strcmp(v, "other")))
			other = !strcmp(argv[++i], "other");
		else if (a == "--noise" && atoi(v) > 0)
			noise = (u32)atoi(argv[++i]) * 1024;
		else if (a == "--arena" && (!strcmp(v, "small") || !strcmp(v, "ram")))
			a_small = !strcmp(argv[++i], "small");
		else if (a == "--xf" && (!strcmp(v, "fast") || !strcmp(v, "exact")))
			xf = !strcmp(argv[++i], "fast");
		else if (a == "--prims" && (!strcmp(v, "compact") || !strcmp(v, "strips")))
			prims = !strcmp(argv[++i], "strips") ? CRL_RECS : CRL_COMPACT;
		else if (a == "--verts" && (!strcmp(v, "old") || !strcmp(v, "single") || !strcmp(v, "fast")))
		{
			gc_cfg.gx_old_verts = !strcmp(argv[++i], "old");
			xf_no_join = !strcmp(argv[i], "single");
		}
		else if (a == "--kernels" && v && xk_mode_by(v))
			i++;
		else if (a == "--kernels-of")
		{
			kernels_of(argv[++i]);
			xk_mode = XKM_ON;
		}
#if NGC_GX_COUNT
		else if (a == "--gx-count")
			gxc_file = argv[++i];
#endif
		else
			usage();
	}
	if (!fn)
		usage();
	const bool core = !strcmp(io, "core"), tape = !strncmp(io, "tape:", 5);
	if (tape)
		passes = 1;
#if NGC_GX_COUNT
	if (gxc_file)
		passes = 1;
#endif

	//the state's settings first (the backend asks for them when it opens)
	{
		gxr_head h;
		gxr_rec r;
		static gxr_state s;
		FILE* f = fopen(fn, "rb");
		if (!f || fread(&h, sizeof(h), 1, f) != 1 || h.magic != GXR_MAGIC || h.state != sizeof(s) || fread(&r, sizeof(r), 1, f) != 1 || r.kind != GXR_STATE || fread((void*)&s, sizeof(s), 1, f) != 1)
			bad("not a recording , or another build's");
		fclose(f);
		gc_cfg.xf_fast = xf < 0 ? s.xf_fast != 0 : xf != 0;
		gc_cfg.gx_compact = prims < 0 ? s.c.compact : (u32)prims;
		qio.ver = gc_cfg.gx_compact == CRL_RECS ? GV_VERSION_RECS : GV_VERSION_COMPACT;
		xf_as = gc_cfg.xf_fast == (s.xf_fast != 0);
	}
	gc_cfg.gx_backend = "clipper";
	gc_cfg.gx_inline = true;
	gc_cfg.throttle = false;
	gc_cfg.clipper_io = core ? "sim" : tape ? io
	                                        : "tape:/dev/null";
	gc_cfg.clipper_mem = core ? "window" : 0;
	gc_cfg.fpga_irq = core;
	gx_clipper_sim_open = q_open;
	gc_set_cpu_core(GC_CPU_INTERPRETER);
	if (!gc_init())
		bad("gc_init failed");
	gc_reset(0x80003100);
	load(fn);
	gx_rp_open();
	for (u32 i = 0; i < 1000; i++)
	{
		const u64 t = ns(), d = ns() - t;
		t_clk = !i || d < t_clk ? d : t_clk;
	}
	std::atomic<bool> stop{ false };
	std::thread nt;
	if (noise)
		nt = std::thread([&] {
			std::vector<u32> b(noise / 4, 1);
			volatile u32 x = 0;
			while (!stop)
				for (size_t i = 0; i < b.size(); i += 8)
					x = b[i];
			(void)x;
		});
#if NGC_GX_COUNT
	if (gxc_file)
		gxc_open();
#endif
	std::thread ft;
	if (other)
	{
		plat_pins_on();
		plat_thread_pin(PIN_GX);
		ft = std::thread(feeder);
	}
	if (n_mode)
	{
		std::vector<frame> p;
		gx_note_spy = n_spy;
		pass(p);
		gx_note_spy = 0;
		n_mode = 2;
		gx_nt.used = 0;
	}
	std::vector<std::vector<frame>> ps(passes);
	for (std::vector<frame>& p : ps)
	{
		p.reserve(n_frames);
		const u64 t0 = gx_clipper_tape();
		pass(p);
		if (tape)
			printf("gxreplay: tape %s : the frames are bytes %llu .. %llu\n", io + 5, (unsigned long long)t0, (unsigned long long)gx_clipper_tape());
	}
#if NGC_GX_COUNT
	gxc_close();
#endif
	if (n_mode)
		printf("gxreplay: notes : %.1f a frame , %.1f vertices w/ a number\n", (f64)n_made / passes / n_frames, (f64)gx_nt.used / passes / n_frames);
	f_stop = true;
	if (ft.joinable())
		ft.join();
	stop = true;
	if (nt.joinable())
		nt.join();
	if (tape)
	{
		gc_term();
		return 0;
	}
	if (gx_be_failed)
	{
		printf("gxreplay: the backend failed (above) , no times\n");
		return 1;
	}
	std::vector<f64> all, med;
	frame s = {};
	u32 nc = 0;
	for (u32 i = n_frames > 1; i < n_frames; i++)
	{
		std::vector<f64> v;
		for (const std::vector<frame>& p : ps)
			v.push_back((f64)p[i].t * 1e-6);
		all.insert(all.end(), v.begin(), v.end());
		std::sort(v.begin(), v.end());
		med.push_back(at(v, 0.5));
		const frame& f = ps[0][i];
		if (each)
			printf("  frame %4u : %7.3f ms (%.3f .. %.3f) , %u draws , %u vertices , %.1f KB\n", i, med.back(), v[0], v.back(), f.s.draws, f.s.vertices, f.bytes / 1024.0);
		nc++;
		s.runs += f.runs;
		s.looks += f.looks;
		s.bytes += f.bytes;
		for (u32 k = 0; k < sizeof(s.s) / 4; k++)
			((u32*)&s.s)[k] += ((const u32*)&f.s)[k];
		for (u32 k = 0; k < sizeof(s.io) / 8; k++)
			((u64*)&s.io)[k] += ((const u64*)&f.io)[k];
	}
	std::sort(all.begin(), all.end());
	const f64 n = nc;
	f64 sum = 0;
	for (f64 x : med)
		sum += x;
	printf("a frame : %.1f draws , %.0f vertices , %.0f commands , %.1f KB of the ring , %.1f runs , %.1f batches\n", s.s.draws / n, s.s.vertices / n, s.s.cmds / n,
	       s.bytes / n / 1024, s.runs / n, s.looks / n);
	if (core)
		printf("to the core , a frame : %.1f register reads , %.1f writes , %.1f commands (%.1f segments) , %.1f KB written besides the prims\n", s.io.rd / n, s.io.wr / n, s.io.cmds / n,
		       s.io.segs / n, s.io.mwr_b / n / 1024);
	printf("ms a frame (%s%s%s , %u passes , %u frames) : median %.3f , 10 %% %.3f , 90 %% %.3f , least %.3f , most %.3f\n", io, a_small ? " , small arena" : "", clk_id == CLOCK_MONOTONIC ? " , wall" : "", passes, nc,
	       at(all, 0.5), at(all, 0.1), at(all, 0.9), all[0], all.back());
	printf("ms a frame , each frame's median over the passes , mean : %.3f\n", sum / n);
	//(what it has to be done in : a field , 16.7 ms at 60 hz)
	const u32 nfl = fi_1.fields - fi_0.fields;
	if (n_frames > 1 && nfl)
		printf("%.2f vi fields a frame when it was recorded : %.3f ms a field ; it ran at %.1f fields a second then\n", nfl / n, sum / nfl, nfl * 1e6 / (fi_1.us - fi_0.us));
	gc_term();
	return 0;
}
