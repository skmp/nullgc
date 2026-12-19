#!/usr/bin/env python3
#hier.py stat.json : the counts of each module of a synth w/o flatten (synth.sh --hier) , a module once (not times its
#instances , a parent w/o its children) , the alm estimate of synth.sh (RTL.md 9.1)
import json, sys

m = json.load(open(sys.argv[1]))['modules']
for n, d in sorted(m.items()):
	c = d.get('num_cells_by_type', {})
	g = lambda k: c.get('MISTRAL_' + k, 0)
	sm = sum(g(k) for k in 'ALUT5 ALUT4 ALUT3 ALUT2 NOT'.split())
	a = g('ALUT6') + (sm + 1) // 2 + (g('ALUT_ARITH') + 1) // 2 + (g('MLAB') + 1) // 2
	ff = g('FF')
	#the luts' estimate (a design's is the larger of its sum and the ff floor over the whole design , not per module)
	print('%-40s alm %5d (luts %5d)  ff %5d  m10k %3d  mlab %4d  mul 9/18/27 %d/%d/%d' %
	      (n.lstrip('\\')[:40], max(a, (ff + 1) // 2), a, ff, g('M10K'), g('MLAB'), g('MUL9X9'), g('MUL18X18'), g('MUL27X27')))
