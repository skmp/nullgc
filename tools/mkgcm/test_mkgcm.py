"""tools/mkgcm : the image layout , the dol re-layout , the apploader blob against a fresh build (when a clang w/ the
powerpc target is there). python3 -I tools/mkgcm/test_mkgcm.py"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mkgcm  # noqa: E402


def dol(secs, bss=(0, 0), entry=0x80003100):
    """secs : [(index , addr , bytes)]"""
    hdr = bytearray(0x100)
    body = bytearray()
    for i, addr, data in secs:
        struct.pack_into(">I", hdr, i * 4, 0x100 + len(body))
        struct.pack_into(">I", hdr, 0x48 + i * 4, addr)
        struct.pack_into(">I", hdr, 0x90 + i * 4, len(data))
        body += data
    struct.pack_into(">III", hdr, 0xD8, bss[0], bss[1], entry)
    return bytes(hdr + body)


def be32(b, o):
    return struct.unpack_from(">I", b, o)[0]


class T(unittest.TestCase):
    def test_image(self):
        d = dol([(0, 0x80003100, b"\x11" * 0x105), (7, 0x80010044, b"\x22" * 3), (17, 0x80020000, b"\x33" * 64)],
                (0x80030000, 0x100))
        img = mkgcm.make(d, "N07E00", "prog", pal=True)
        self.assertEqual(img[:6], b"N07E00")
        self.assertEqual(be32(img, 0x1C), mkgcm.MAGIC)
        self.assertEqual(img[0x20:0x24], b"prog")
        self.assertEqual(be32(img, 0x440 + 0x18), 2)
        #apploader : entry at its load address , size a 32 byte multiple , the code
        self.assertEqual(be32(img, 0x2440 + 0x10), 0x81200000)
        size = be32(img, 0x2440 + 0x14)
        self.assertEqual(size % 32, 0)
        with open(os.path.join(HERE, "apploader.bin"), "rb") as f:
            code = f.read()
        self.assertEqual(img[0x2460:0x2460 + len(code)], code)
        dofs, fofs, fsize, fmax = struct.unpack_from(">IIII", img, 0x420)
        self.assertEqual((dofs % 32, fofs % 32, fsize, fmax), (0, 0, 13, 13))
        self.assertEqual(img[fofs:fofs + 12], struct.pack(">III", 0x01000000, 0, 1))
        self.assertGreaterEqual(fofs, 0x2460 + size)
        #the dol : each section at offset = address mod 32 , bytes kept , the rest of the header kept
        hd = img[dofs:dofs + 0x100]
        for i, addr, n, v in ((0, 0x80003100, 0x105, 0x11), (7, 0x80010044, 3, 0x22), (17, 0x80020000, 64, 0x33)):
            o = be32(hd, i * 4)
            self.assertEqual((dofs + o) % 32, addr % 32)
            self.assertEqual(img[dofs + o:dofs + o + n], bytes([v]) * n)
        self.assertEqual(hd[0x48:], d[0x48:0x100])
        self.assertEqual(len(img) % 32, 0)

    def test_bad(self):
        with self.assertRaises(ValueError):
            mkgcm.relayout(dol([(0, 0x80003100, b"x" * 0x10), (1, 0x80003118, b"y" * 4)]))
        with self.assertRaises(ValueError):
            mkgcm.relayout(dol([(0, 0x80003100, b"x" * 0x40), (1, 0x80003120, b"y" * 4)]))
        with self.assertRaises(ValueError):
            mkgcm.relayout(b"short")
        with self.assertRaises(ValueError):
            mkgcm.make(dol([(0, 0x80003100, b"x")]), "N1", "x")

    def test_blob(self):
        clang = shutil.which("clang")
        if not clang or subprocess.run([clang, "--target=powerpc-unknown-eabi", "-x", "assembler", "-c", "-o",
                                        os.devnull, "-"], input=b"", capture_output=True).returncode:
            self.skipTest("no clang w/ the powerpc target")
        with tempfile.TemporaryDirectory() as t:
            out = os.path.join(t, "a.bin")
            subprocess.run(["bash", os.path.join(HERE, "build-apploader.sh"), out], check=True)
            with open(out, "rb") as f, open(os.path.join(HERE, "apploader.bin"), "rb") as g:
                self.assertEqual(f.read(), g.read(), "apploader.bin is not apploader.S's build")


if __name__ == "__main__":
    unittest.main()
