#a recording is what happened : nullGC --gx-rec w/ a tape , then gxreplay to a tape , the recorded frames' bytes have to be the same
#  gx_rec.py nullGC_headless gxreplay dol tmpdir skip:frames fields [--run "prefix"] [nullGC options ..]
#each draw alone (--gx-verts single) : which ones go together , and so where their vertices are , depends on where the bytes ended then
#prefix : in front of both programs (qemu-arm -L ..)
#emu "unit:ngc_unit" : its gx_rec test's stream (gx_rec_test.cpp) , dol : the seed , skip:frames 1:12 , fields : 1 the consumer inline
#--full : a file that can't get longer than 100 KB : the run goes on , the recording isn't there afterwards
import os, re, resource, shlex, subprocess, sys


def run(c, **k):
	r = subprocess.run(c, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **k)
	return r.returncode, r.stdout.decode("latin-1")


def fail(s, o=""):
	print(o[-4000:])
	print("gx_rec: FAILED : " + s)
	sys.exit(1)


a = sys.argv[1:]
emu, rep, dol, tmp, fr, fields = a[:6]
a = a[6:]
pre = []
if a and a[0] == "--run":
	pre = shlex.split(a[1])
	a = a[2:]
full = "--full" in a
a = [x for x in a if x != "--full"]
os.makedirs(tmp, exist_ok=True)
f = {k: os.path.join(tmp, k) for k in ("live.tape", "rec.gxr", "rep.tape")}
try:
	if full:
		#(sigxfsz stays ignored , a write fails)
		rc, o = run(pre + [emu, "--headless", "--gx-backend", "clipper", "--clipper-io", "tape:/dev/null", "--frames", fields, "--gx-rec", f["rec.gxr"],
		                   "--gx-rec-frames", fr, "--gx-verts", "single"] + a + [dol],
		            preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (100000, 100000)), restore_signals=False)
		if rc or "WRITING FAILED" not in o or os.path.exists(f["rec.gxr"]):
			fail("no room for the file : exit %d , the file is %sthere" % (rc, "" if os.path.exists(f["rec.gxr"]) else "not "), o)
		print("gx_rec: ok , a file that couldn't be written is gone")
		sys.exit(0)
	if emu.startswith("unit:"):
		e = {"GXR_TAPE": "tape:" + f["live.tape"], "GXR_FILE": f["rec.gxr"], "GXR_SEED": dol, "GXR_INLINE": fields}
		rc, o = run(pre + [emu[5:], "gx_rec"], env=dict(os.environ, **e))
	else:
		rc, o = run(pre + [emu, "--headless", "--gx-backend", "clipper", "--clipper-io", "tape:" + f["live.tape"], "--frames", fields, "--gx-rec", f["rec.gxr"],
		                   "--gx-rec-frames", fr, "--gx-verts", "single"] + a + [dol])
	m0 = re.search(r"gx rec: \d+ frames to .* , tape at (\d+)", o)
	m1 = re.search(r"gx rec: (\d+) frames in .* , tape at (\d+)", o)
	if rc or not m0 or not m1 or "WRITING FAILED" in o:
		fail("the run (%d) made no recording" % rc, o)
	if m1.group(1) != fr.split(":")[1]:
		fail("%s frames recorded , not %s" % (m1.group(1), fr), o)
	print(m1.group(0))
	rc, o = run(pre + [rep, "--io", "tape:" + f["rep.tape"], "--verts", "single", f["rec.gxr"]])
	m = re.search(r"the frames are bytes (\d+) \.\. (\d+)", o)
	if rc or not m:
		fail("the replay (%d)" % rc, o)
	compact = " compact prims" in o
	b = []
	for n, s, e in (("live.tape", m0.group(1), m1.group(2)), ("rep.tape", m.group(1), m.group(2))):
		with open(f[n], "rb") as h:
			h.seek(int(s))
			b.append(h.read(int(e) - int(s)))
	if len(b[0]) < 1000:
		fail("nothing on the tape")
	if b[0] != b[1]:
		n = min(len(b[0]), len(b[1]))
		d = next((i for i in range(n) if b[0][i] != b[1][i]), n)
		fail("the tapes differ : %u and %u bytes , the first at %u" % (len(b[0]), len(b[1]), d))
	#as it is timed : both ios run through it (and find as many draws as there were)
	for io in ("null", "core"):
		if io == "core" and not compact:
			continue
		rc, o2 = run(pre + [rep, "--io", io, "--passes", "2", f["rec.gxr"]])
		if rc or "median" not in o2:
			fail("the replay w/ --io %s (%d)" % (io, rc), o2)
	print("gx_rec: ok , %u bytes of tape the same" % len(b[0]))
finally:
	for x in f.values():
		if os.path.exists(x) and "GX_REC_KEEP" not in os.environ:
			os.remove(x)
