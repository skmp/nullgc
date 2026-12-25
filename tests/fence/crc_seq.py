#!/usr/bin/env python3
# crc_seq.py strict.log async.log [min%] : the pictures ("vi: field N crc 0x..") of an async run against a strict one's . when a
# field shows them isn't the same (the host's timing) : repeats drop , then each of async's is one of strict's , in
# order , and min% (80) of strict's are there
import re
import sys


def seq(fn):
    r = []
    for m in re.finditer(r"vi: field \d+ crc (0x[0-9A-F]{8})", open(fn, errors="replace").read()):
        if not r or r[-1] != m.group(1):
            r.append(m.group(1))
    return r


a, b = seq(sys.argv[1]), seq(sys.argv[2])
pct = int(sys.argv[3]) if len(sys.argv) > 3 else 80
p = 0
bad = []
for i, c in enumerate(b):
    try:
        p = a.index(c, p) + 1
    except ValueError:
        # past the strict run's end : a faster one
        if p < len(a):
            bad.append((i, c))
print("crc_seq: %d pictures , %d in async , %d not in strict's order , reached %d" % (len(a), len(b), len(bad), p))
print("crc_seq: " + ("ok" if a and not bad and p * 100 >= len(a) * pct else "differ %s" % bad[:4]))
