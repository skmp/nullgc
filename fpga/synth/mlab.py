#!/usr/bin/env python3
#mlab.py dut.json top [-v] : the LABs the MLAB cells take (docs/fpga/RTL.md 9.1) . yosys maps a memory to 32 x 1 cells ;
#a cyclone v MLAB is a whole LAB (10 ALMs) w/ one write port and one read address , 32 x 20 or 64 x 10 , so the cells
#that share the write address , the write enable and the read address pack 20 to a LAB and every other group takes a
#LAB of its own ; a 64 deep memory is two 32 deep halves (yosys' cells <mem>.<i>.<half>.<j> , the enable decoded) , one
#group . prints the LABs (and w/ -v the groups)
import json, sys
from collections import defaultdict


#the top , or the module yosys marks top (chparam renames it : $paramod\<top>\<p>=<v>)
def topmod(d, top):
	ms = d['modules']
	if top in ms:
		return ms[top]
	return next(v for v in ms.values() if int(v.get('attributes', {}).get('top', '0'), 2))


def main():
	m = topmod(json.load(open(sys.argv[1])), sys.argv[2])
	g = defaultdict(list)
	for n, c in m['cells'].items():
		if c['type'] != 'MISTRAL_MLAB':
			continue
		p = c['connections']
		k = n.split('.')
		half = len(k) > 3 and all(x.isdigit() for x in k[-3:]) and k[-2] != '0'
		#the upper half of a 64 deep memory joins the lower one's group : its enable , w/ the half's index 0
		g[(tuple(p['A1ADDR']), '.'.join(k[:-2] + ['0']) if half else None, tuple(p['B1ADDR']), tuple(p['CLK1']))].append((n, tuple(p['A1EN'])))
	#then by the enable , but a lower half and its upper half one group
	h = defaultdict(list)
	for key, v in g.items():
		if key[1] is not None:
			continue
		for n, en in v:
			h[key + (en, )].append(n)
	for key, v in g.items():
		if key[1] is None:
			continue
		lo = [k for k, w in h.items() if k[0] == key[0] and k[2:4] == key[2:4] and any(x.startswith(key[1][:-2]) for x in w)]
		for n, en in v:
			h[lo[0] if lo else key[:1] + (None, ) + key[2:4] + (en, )].append(n)
	g = h
	labs = sum((len(v) + 19) // 20 for v in g.values())
	if '-v' in sys.argv:
		for v in sorted(g.values(), key=lambda v: v[0]):
			print('%3d cells , %d labs : %s' % (len(v), (len(v) + 19) // 20, v[0]))
	print(labs)


main()
