#!/usr/bin/env python3
#a whole run : shot_run.py <dol> <field> <out dir> <nullGC_headless> [args..] : an --input script asks for a screenshot of the
#field , the png (python's zlib) has the lines --dump-frame gives for it , the frame crcs are those of a run w/o one
import glob, os, re, shutil, struct, subprocess, sys, zlib


def png(fn):
    b = open(fn, "rb").read()
    assert b[:8] == b"\x89PNG\r\n\x1a\n"
    p, z = 8, b""
    while p < len(b):
        n, t = struct.unpack(">I4s", b[p:p + 8])
        d = b[p + 8:p + 8 + n]
        assert zlib.crc32(t + d) == struct.unpack(">I", b[p + 8 + n:p + 12 + n])[0]
        if t == b"IHDR":
            w, h, bits, col = struct.unpack(">IIBB", d[:10])
            assert (bits, col) == (8, 2)
        elif t == b"IDAT":
            z += d
        p += 12 + n
    r, nb, out, up = zlib.decompress(z), w * 3, [], bytearray(w * 3)
    assert len(r) == (nb + 1) * h
    for y in range(h):
        f, l = r[y * (nb + 1)], bytearray(r[y * (nb + 1) + 1:(y + 1) * (nb + 1)])
        for x in range(nb):
            a = l[x - 3] if x >= 3 else 0
            c = up[x - 3] if x >= 3 else 0
            u = up[x]
            if f == 1:
                v = a
            elif f == 2:
                v = u
            elif f == 3:
                v = (a + u) >> 1
            elif f == 4:
                q = (abs(u - c), abs(a - c), abs(a + u - 2 * c))
                v = a if q[0] <= q[1] and q[0] <= q[2] else u if q[1] <= q[2] else c
            else:
                v = 0
            l[x] = (l[x] + v) & 255
        out.append(bytes(l))
        up = l
    return w, h, out


def main():
    dol, field, d, exe = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4:]
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    ppm = os.path.join(d, "f.ppm")
    base = exe + ["--gx-inline", "--rtc", "0", "--frame-crc", "--frames", str(field + 3)]
    a = subprocess.run(base + [dol], stdout=subprocess.PIPE, text=True, errors="replace")
    b = subprocess.run(base + ["--input", "inline:%d shot" % field, "--screenshot-dir", os.path.join(d, "x", "shots"),
                               "--dump-frame", str(field), ppm, dol], stdout=subprocess.PIPE, text=True, errors="replace")
    crc = [re.findall(r"^vi: field \d+ crc \w+", r.stdout, re.M) for r in (a, b)]
    assert a.returncode == b.returncode == 0, (a.returncode, b.returncode)
    assert len(crc[0]) == field + 3 and crc[0] == crc[1], "the screenshot changed the run"
    fn = glob.glob(os.path.join(d, "x", "shots", "*"))
    assert len(fn) == 1 and re.search(r"/\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d-%s\.png$" % re.escape(os.path.basename(dol)[:-4]), fn[0]), fn
    assert "screenshot : " + fn[0] in b.stdout
    w, h, l = png(fn[0])
    hd, wh, _, px = open(ppm, "rb").read().split(b"\n", 3)
    pw, ph = map(int, wh.split())
    f = [px[y * pw * 3:(y + 1) * pw * 3] for y in range(ph)]
    assert w == pw and h in (ph, ph * 2), (w, h, pw, ph)
    #as it is , a field of a frame (even or odd lines) , or the lines twice
    how = [n for n, g in (("frame", l), ("field 0", l[::2]), ("field 1", l[1::2])) if g == f]
    assert how, "not the field's lines"
    assert len(set(f)) > 1, "a flat picture shows nothing"
    print("shot: ok %dx%d , %s of %s , %d bytes" % (w, h, " and ".join(how), os.path.basename(fn[0]), os.path.getsize(fn[0])))


main()
