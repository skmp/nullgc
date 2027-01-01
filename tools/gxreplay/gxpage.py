#!/usr/bin/env python3
#one page about a recording (nullGC --gx-rec) : where the gx thread's time goes on the board , what its vertices and draws are , what other
#tables would find . runs on the pc , the board does the work :
#  gxpage.py [options] rec.gxr
#  --board h    ssh host (default root@MiSTer ; "here" : this machine)      --dir d    a scratch directory there (default
#               /media/fat/workdir/gxm : not the ram disk , the replay needs the ram)
#  --time f     gxreplay of an NGC_GX_REC build , w/ its symbols            --count f  .. of an NGC_GX_COUNT one (default : next to this
#               file , gxreplay and gxreplay-count)
#  --perf p     perf there (default /media/fat/linux/perf)                  --lock f   flock'd while it runs (default : none)
#  --passes n   of the timed runs (default : 25 s of profile)               --keep d   the raw outputs go there
#samples are cpu-clock's (the mister's pmu counts but doesn't interrupt) : a sample is 1/999 s of the thread
#the launcher's nullGC running there : nothing is done , the game has the board
import argparse, collections, os, re, shlex, subprocess, sys

GROUPS = [
	("positions , clip codes", ("xc_pos", "xl_pos", "xl_mat")),
	("vertex lookup and store (xc_new)", ("xc_new",)),
	("triangles : tests", ("xc_test", "xc_cull", "xc_open", "xc_clip", "xc_piece", "suc_")),
	("triangles : prims , tile lists", ("xc_emit", "xc_room", "xc_put")),
	("lights , normals", ("xl_light", "xl_nrm", "xl_")),
	("colors , coordinates , packing", ("xr_", "xc_fuse", "xc_attrs")),
	("pieces of a draw (xf_piece_raw)", ("xf_piece",)),
	("command loop", ("gx_drain", "gx_rp_run", "rp_runs", "gx_cp_exec", "gx_src")),
	("draw setup , formats", ("gx_cp", "xf_open", "plan_get", "decode", "tk_get", "vtx_", "draw_", "xf_")),
	("state , segments , to the core", ("q_put", "crl_", "cb_", "draw_tex", "state_", "tev_", "tex_", "clipper_", "gx_ideal", "publish", "drv_io", "fpga_", "sync_range", "gmem_")),
	("the replay's own (not the gx thread's)", ("rp_feed", "pass(", "load(", "main", "std::")),
]
OTHER = "libc , kernel , other (memcpy : the replay's feeding too)"

p = argparse.ArgumentParser(add_help=False)
here = os.path.dirname(os.path.abspath(__file__))
for o, d in (("board", "root@MiSTer"), ("dir", "/media/fat/workdir/gxm"), ("time", os.path.join(here, "gxreplay")), ("count", os.path.join(here, "gxreplay-count")),
             ("perf", "/media/fat/linux/perf"), ("lock", ""), ("passes", "0"), ("keep", "")):
	p.add_argument("--" + o, default=d)
p.add_argument("-h", "--help", action="store_true")
p.add_argument("rec", nargs="?")
a = p.parse_args()
if a.help or not a.rec:
	for l in open(__file__):
		if l.startswith("#!"):
			continue
		if not l.startswith("#"):
			break
		print(l[1:], end="")
	sys.exit(0 if a.help else 2)

CHECK = """for p in $(pidof nullGC_headless); do [ "$(readlink /proc/$p/exe)" = /media/fat/nullGC/nullGC_headless ] && { echo PLAYING; exit 9; }; done
"""


def die(s):
	sys.exit("gxpage: " + s)


def sh(c, **k):
	c = "cd %s && { %s\n}" % (shlex.quote(a.dir), c)
	r = subprocess.run(["bash", "-c", c] if a.board == "here" else ["ssh", "-o", "BatchMode=yes", a.board, "bash -c " + shlex.quote(c)], stdout=subprocess.PIPE,
	                   stderr=subprocess.PIPE, **k)
	o = r.stdout.decode("latin-1")
	if r.returncode:
		die("%s : %s" % ("a nullGC of the launcher runs there" if "PLAYING" in o else "exit %d there" % r.returncode, (o + r.stderr.decode("latin-1"))[-1500:]))
	return o


def put(f, to):
	#(packed : the ram disk has one program unpacked at a time)
	sh("cat > %s.gz" % to, input=subprocess.run(["gzip", "-1", "-c", f], stdout=subprocess.PIPE, check=True).stdout)


def find(rx, s, what):
	m = re.search(rx, s, re.M)
	if not m:
		die("no %s in :\n%s" % (what, s[-1500:]))
	return m


for f in (a.rec, a.time, a.count):
	if not os.path.exists(f):
		die("no " + f)
made, had = [], True
try:
	q = shlex.quote(a.dir)
	d, a.dir = a.dir, "/"
	had = "had" in sh("[ -d %s ] && echo had; mkdir -p %s%s" % (q, q, " " + shlex.quote(os.path.dirname(a.lock)) if a.lock else ""))
	a.dir = d
	made = ["page.gxr", "page.rep", "page.data", "page.data.old", "page.gxr.gz", "page.cnt.gz", "page.tim.gz"]
	put(a.rec, "page.gxr")
	put(a.count, "page.cnt")
	put(a.time, "page.tim")
	#all at once , the lock is waited for one time . the passes : from a short run's time
	c = CHECK + """set -e
gzip -df page.gxr.gz
gzip -dc page.cnt.gz > page.rep; chmod 700 page.rep; ./page.rep --gx-count - page.gxr; echo @@
gzip -dc page.tim.gz > page.rep; ./page.rep --passes 3 page.gxr > page.data; cat page.data
n=%d; [ $n -gt 0 ] || n=$(awk '/ frames , /{f = $4} /mean : /{n = int(25000 / ($NF * f) + 1); n = n < 3 ? 3 : n; n = n < 400 ? n : 400; print n}' page.data)
echo @@; echo $n; echo @@
%s record -e cpu-clock -F 999 -o page.data ./page.rep --passes $n page.gxr; echo @@
%s report -i page.data -n --sort sym --stdio 2>/dev/null""" % (int(a.passes), a.perf, a.perf)
	o = sh("flock -w 3000 %s bash -c %s" % (shlex.quote(a.lock), shlex.quote(c)) if a.lock else c).split("@@\n")
	if len(o) != 5:
		die("the runs there broke off :\n" + "".join(o)[-1500:])
	cnt, t, n, tm, rp = o
	n = int(n)
	fr = int(find(r": (\d+) frames , ", t, "frames")[1])
finally:
	if made:
		sh("rm -f " + " ".join(made))
		a.dir, d = "/", a.dir
		if not had:
			sh("rmdir %s 2>/dev/null || true" % shlex.quote(d))
if a.keep:
	os.makedirs(a.keep, exist_ok=True)
	for k, v in (("count.txt", cnt), ("time.txt", tm), ("perf.txt", rp)):
		with open(os.path.join(a.keep, k), "w") as h:
			h.write(v)


#---- the counters' lines : a frame , total , % ; k : the k th line that starts so
def ln(s, k=0):
	m = [x for x in cnt.split("\n") if x.strip().startswith(s)]
	if len(m) <= k:
		return (0.0, 0, 0.0)
	v = re.findall(r"[\d.]+", m[k].strip()[len(s):].split(")")[-1])
	return (float(v[0]), int(float(v[1])), float(v[2]) if len(v) > 2 else 0.0)


def part(head):
	#a table's rows : name -> its numbers
	i = cnt.find(head)
	r = collections.OrderedDict()
	if i < 0:
		return r
	for l in cnt[cnt.index("\n", i) + 1:].split("\n"):
		if not l.startswith("  "):
			if r:
				break
			continue
		w = re.match(r"  (.+?)((?:\s{2,}[\d.]+|\s{2,}-)+)$", l)
		if w:
			r[w[1].strip()] = [float(x) if x != "-" else 0.0 for x in w[2].split()]
	return r


m = find(r"^ms a frame \(.*median ([\d.]+) , 10 % ([\d.]+) , 90 % ([\d.]+)", tm, "times")
mean = float(find(r"mean : ([\d.]+)", tm, "times")[1])
print("%s : %d frames (an xfb copy to the next) , on %s" % (os.path.basename(a.rec), fr, a.board))
print(find(r"^a frame : .*$", tm, "frame")[0])
print(find(r"^to the core.*$", tm, "io")[0])
print("\nGX THREAD , ms a frame : %.2f mean , %s median , %s .. %s (10 .. 90 %%)   (its own cpu time , a core that never waits)" % (mean, m[1], m[2], m[3]))

f1 = re.search(r"^[\d.]+ vi fields a frame.*$", tm, re.M)
if f1:
	print(f1[0] + "   (60 hz : 16.7 ms)")

#---- the profile
g = collections.OrderedDict((k, 0) for k, _ in GROUPS)
g[OTHER] = 0
fn = collections.Counter()
for l in rp.split("\n"):
	w = re.match(r"\s*[\d.]+%\s+(\d+)\s+\[(.)\]\s+(.*)$", l)
	if not w:
		continue
	c, s = int(w[1]), re.sub(r"^(?:static |void |bool |unsigned int |u32 )+", "", w[3].strip())
	s = s.replace("(anonymous namespace)::", "")
	k = OTHER if w[2] == "k" else next((k for k, v in GROUPS if s.startswith(v)), OTHER)
	g[k] += c
	fn[re.sub(r"\(.*", "", s)[:60] if w[2] != "k" else "[kernel] " + s] += c
u = 1000.0 / 999 / (n * fr)
own = GROUPS[-1][0]
tot = sum(v for k, v in g.items() if k != own)
if not tot:
	die("no samples :\n" + rp[-800:])
print("\nBY GROUP (%d samples)%35s ms   %%" % (sum(g.values()), ""))
for k, v in g.items():
	print("  %-58s %6.2f %s" % (k, v * u, "  %4.1f" % (100.0 * v / tot) if k != own else ""))
print("  %-58s %6.2f" % ("all but the replay's own", tot * u))
print("  the most : " + " , ".join("%s %.2f" % (k, v * u) for k, v in fn.most_common(9)))

#---- the vertices
ask, hit = ln("asked for")[0], ln("found")[0]
print("\nVERTICES a frame : %.0f , again in their draw %.1f %% , asked of the table %.0f , found %.0f (%.1f %%)" % (ln("vertices")[0], ln("again in the draw")[2], ask, hit, 100 * hit / ask if ask else 0))
i = cnt.find("\nby primitive")
if i >= 0:
	print(cnt[i + 1:cnt.index("\n\n", i + 1)])
dn = ("1 .. 8 back", "9 .. 16", "17 .. 64", "65 .. 256", "more")
print("  the last one w/ the same bytes : " + " , ".join("%s %.1f %%" % (x, ln("the last one " + x)[2]) for x in dn))
print("  not found , of the asked : new %.1f %% , earlier draw %.1f %% + %.1f %% (same state) , pushed out %.1f %% , table emptied %.1f %%" % tuple(ln(x)[2] for x in (
	"not in the draw or an earlier one", "in an earlier draw , the state is", "in an earlier draw , w/ the same", "was in the table ,", "was in it before it was")))
print("  by the address in the ring (direct vertices) : asked %.0f , found %.0f" % (ln("asked", 1)[0], ln("the address was there")[0]))

#---- the tables
md, tb = part("other tables , looked up where it is now") or part("other tables , looked up before"), part("time of a lookup on this host")
NM = [("the last 2 that weren't found", "the last 2"), ("the last 4 that weren't found", "the last 4"), ("the last 8 that weren't found", "the last 8"), ("cheap bits : (x + 2y + 4z) >> 13 , 256", "(x + 2y + 4z) >> 13 , 256"), ("cheap bits : (x + 2y + 4z) >> 13 , 64", "(x + 2y + 4z) >> 13 , 64"),
      ("cheap bits : x ^ y>>5 ^ z>>10 folded , 256", "x ^ y>>5 ^ z>>10 folded , 256"), ("cheap bits : x ^ y>>5 ^ z>>10 folded , 64", "x ^ y>>5 ^ z>>10 folded , 64"),
      ("multiplied position , 256", "multiplied position , 256"), ("multiplied position , 64", "multiplied position , 64")]
print("\nTABLES (what xc_new is asked for)%22s found %%   kept %%   ns asked   ms a frame   vertices stored" % "")
if "every vertex of the draw (no limit)" in md:
	v = md["every vertex of the draw (no limit)"]
	print("  %-52s %8.1f %8.1f %10s %12s %17.0f" % ("no limit (the most there is)", v[0], v[1], "", "", ask * (1 - v[0] / 100)))
adr = tb.get("by address , 256")
if adr:
	print("  %-52s %8.1f %8.1f %10.0f %12.2f %17.0f" % ("by address , 256", 0, 0, adr[1], ask * adr[1] * 1e-6, ask))
for x, y in NM:
	if x in md and y in tb:
		v, t = md[x], tb[y]
		print("  %-52s %8.1f %8.1f %10.0f %12.2f %17.0f" % (x, v[0], v[1], t[1], ask * t[1] * 1e-6, ask * (1 - v[0] / 100)))
r0 = tb.get("the position read , nothing looked up")
if r0:
	print("  (ns , ms : the lookup alone , %.0f of the ns are reading the position ; storing a vertex that isn't found comes on top . kept : not emptied in a draw)" % r0[1])

#---- the draws
i = cnt.find("\ndraws a frame by vertices")
if i >= 0:
	print("\n" + cnt[i + 1:cnt.index("\n\n", i + 1)])
print("DRAWS : %.0f a frame ; since the one before nothing written %.1f %% , only the same values %.1f %% , only matrices %.1f %% , only textures %.1f %%" % (
	ln("draws")[0], ln("nothing")[2], ln("only values that were there already")[2], ln("only matrices , their indices")[2], ln("only textures")[2]))
for l in re.findall(r"^  (the same .* : [\d.]+ instead of [\d.]+)$", cnt, re.M):
	print("  could be one : " + l)
