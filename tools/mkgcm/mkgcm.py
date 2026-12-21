#!/usr/bin/env python3
"""mkgcm: a GameCube disc image (gcm / .iso) from a dol, booted by nullGC's IPL HLE (and an IPL) through our
own apploader (apploader.S, MIT). Python 3.9, stdlib only.

  python3 -I tools/mkgcm/mkgcm.py [--id N01E00] [--name text] [--pal] in.dol out.iso
  python3 -I tools/mkgcm/mkgcm.py --batch outdir a.dol b.dol ...   (ids N01E00 , N02E00 , ... , names from the files)

Layout: header 0x440 (id , name , magic , dol / fst offsets) , bi2 0x2000 (region) , apploader at 0x2440 , an fst
with the root only , the dol re-laid so every section's offset is its address mod 32 (the apploader's reads are
32 byte aligned at both ends: no two sections may share a 32 byte line)."""

import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MAGIC = 0xC2339F3D
APP_ADDR = 0x81200000
APP_OFS = 0x2440
DATE = b"2026/12/21"


def be32(b, o):
    return struct.unpack_from(">I", b, o)[0]


def align(x, a):
    return (x + a - 1) & ~(a - 1)


def relayout(dol):
    """the dol w/ each section at offset = address mod 32 , sections in address order"""
    if len(dol) < 0x100:
        raise ValueError("not a dol (%d bytes)" % len(dol))
    secs = []
    for i in range(18):
        ofs, addr, size = be32(dol, i * 4), be32(dol, 0x48 + i * 4), be32(dol, 0x90 + i * 4)
        if size == 0:
            continue
        if ofs + size > len(dol):
            raise ValueError("section %d 0x%X+0x%X past the dol's end" % (i, ofs, size))
        secs.append((addr, size, i, ofs))
    secs.sort()
    for (a0, s0, i0, _), (a1, _, i1, _) in zip(secs, secs[1:]):
        if a0 + s0 > a1:
            raise ValueError("sections %d and %d overlap" % (i0, i1))
        if (a0 + s0 - 1) >> 5 == a1 >> 5:
            raise ValueError("sections %d and %d share a 32 byte line" % (i0, i1))
    hdr = bytearray(dol[:0x100])
    body = bytearray()
    for addr, size, i, ofs in secs:
        at = 0x100 + len(body)
        at += (addr - at) & 31
        body += bytes(at - 0x100 - len(body)) + dol[ofs:ofs + size]
        struct.pack_into(">I", hdr, i * 4, at)
    return bytes(hdr + body)


def apploader():
    with open(os.path.join(HERE, "apploader.bin"), "rb") as f:
        code = f.read()
    size = align(len(code), 32)
    h = DATE.ljust(0x10, b"\0") + struct.pack(">III", APP_ADDR, size, 0) + bytes(4)
    return h + code.ljust(size, b"\0")


def make(dol, game_id, name, pal=False):
    if len(game_id) != 6:
        raise ValueError("the id is 6 characters")
    hdr = bytearray(0x440)
    hdr[0:6] = game_id.encode("ascii")
    struct.pack_into(">I", hdr, 0x1C, MAGIC)
    hdr[0x20:0x20 + 0x3DF] = name.encode("ascii", "replace")[:0x3DF].ljust(0x3DF, b"\0")
    bi2 = bytearray(0x2000)
    struct.pack_into(">I", bi2, 0x18, 2 if pal else 1)
    app = apploader()
    #fst : the root alone (a directory , no name , 1 entry) , then an empty string table
    fst = struct.pack(">III", 0x01000000, 0, 1) + b"\0"
    fst_ofs = align(APP_OFS + len(app), 32)
    dol_ofs = align(fst_ofs + len(fst), 32)
    struct.pack_into(">IIII", hdr, 0x420, dol_ofs, fst_ofs, len(fst), len(fst))
    img = bytearray(hdr) + bi2 + app
    img += bytes(fst_ofs - len(img)) + fst
    img += bytes(dol_ofs - len(img)) + relayout(dol)
    #the reads round up to 32 bytes : room past the end
    img += bytes(align(len(img), 32) + 32 - len(img))
    return bytes(img)


def prog_name(path):
    return os.path.splitext(os.path.basename(path))[0]


def main(argv):
    args = list(argv)
    game_id, name, pal, batch = None, None, False, None
    while args and args[0].startswith("--"):
        a = args.pop(0)
        if a == "--pal":
            pal = True
        elif a in ("--id", "--name", "--batch") and args:
            v = args.pop(0)
            if a == "--id":
                game_id = v
            elif a == "--name":
                name = v
            else:
                batch = v
        else:
            print(__doc__.strip(), file=sys.stderr)
            return 2
    if batch is not None:
        if not args:
            return main(["--help"])
        os.makedirs(batch, exist_ok=True)
        for n, dol in enumerate(args, 1):
            out = os.path.join(batch, prog_name(dol) + ".iso")
            with open(dol, "rb") as f:
                img = make(f.read(), "N%02dE00" % n, prog_name(dol), pal)
            with open(out, "wb") as f:
                f.write(img)
            print("mkgcm: %s -> %s (N%02dE00 , %d bytes)" % (dol, out, n, len(img)))
        return 0
    if len(args) != 2:
        return main(["--help"])
    with open(args[0], "rb") as f:
        img = make(f.read(), game_id or "N01E00", name or prog_name(args[0]), pal)
    with open(args[1], "wb") as f:
        f.write(img)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (OSError, ValueError) as e:
        print("mkgcm: %s" % e, file=sys.stderr)
        sys.exit(1)
