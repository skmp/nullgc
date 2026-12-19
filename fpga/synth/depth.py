#!/usr/bin/env python3
#logic depth of a mapped netlist (yosys json after synth_intel_alm , flattened) : the longest register to register
#path in lut levels . a lut (or not) is 1 , a carry chain bit 1/16 (a 16 bit adder is one more level) , a dsp block
#5 (combinational 9x9 .. 27x27 , yosys maps no dsp registers) , m10k reads are registered (a start) , mlab reads are
#combinational (1) . a proxy for fmax , calibrated in docs/fpga/RTL.md section 9 . --per : the worst path by the top's
#instance (u_<unit>) of its end , for the fit top (the merged netlist maps deeper than each module alone)
import json, sys
from collections import defaultdict

W = {'MISTRAL_NOT': 1.0, 'MISTRAL_BUF': 0.0, 'MISTRAL_MUL9X9': 5.0, 'MISTRAL_MUL18X18': 5.0, 'MISTRAL_MUL27X27': 5.0}
SEQ = ('MISTRAL_FF', 'MISTRAL_M10K')


#the top , or the module yosys marks top (chparam renames it : $paramod\<top>\<p>=<v>)
def topmod(d, top):
	ms = d['modules']
	if top in ms:
		return ms[top]
	return next(v for v in ms.values() if int(v.get('attributes', {}).get('top', '0'), 2))


def main():
	a = [x for x in sys.argv[1:] if x != '--per']
	per = len(a) != len(sys.argv) - 1
	d = json.load(open(a[0]))
	top = a[1]
	m = topmod(d, top)
	drv = {}#net bit -> (cell , port)
	for n, c in m['cells'].items():
		for p, bits in c['connections'].items():
			if c['port_directions'].get(p) == 'output':
				for b in bits:
					drv[b] = (n, p)
	memo = {}

	def arr(n, p):#arrival at output p of cell n
		k = (n, p)
		if k in memo:
			return memo[k]
		memo[k] = 0.0#cycles (none in a synchronous design) stop here
		c = m['cells'][n]
		t = c['type']
		if t in SEQ:
			return 0.0
		if t == 'MISTRAL_MLAB':
			ins, w = [q for q in c['connections'] if q.startswith('B1ADDR')], 1.0
		elif t == 'MISTRAL_ALUT_ARITH':
			ins, w = None, None
		else:
			ins, w = [q for q, dd in c['port_directions'].items() if dd == 'input'], W.get(t, 1.0)
		best = 0.0
		if t == 'MISTRAL_ALUT_ARITH':
			for q, dd in c['port_directions'].items():
				if dd != 'input':
					continue
				w = 1.0 / 16 if q == 'CI' else 1.0
				for b in c['connections'][q]:
					if b in drv:
						best = max(best, arr(*drv[b]) + w)
					elif isinstance(b, int):
						best = max(best, w)
		else:
			for q in ins:
				for b in c['connections'][q]:
					if b in drv:
						best = max(best, arr(*drv[b]) + w)
					elif isinstance(b, int):
						best = max(best, w)
		memo[k] = best
		return best

	sys.setrecursionlimit(1000000)
	ends = []
	for n, c in m['cells'].items():
		if c['type'] not in SEQ and c['type'] != 'MISTRAL_MLAB':
			continue
		for p, bits in c['connections'].items():
			if c['port_directions'].get(p) != 'input' or p in ('CLK', 'CLK1'):
				continue
			for b in bits:
				if b in drv:
					ends.append((arr(*drv[b]), n))
	for p, v in m['ports'].items():
		if v['direction'] == 'output':
			for b in v['bits']:
				if b in drv:
					ends.append((arr(*drv[b]), p))
	if per:
		u = {}
		for l, n in ends:
			k = n.split('.')[0] if n.startswith('u_') else 'ports'
			u[k] = max(u.get(k, 0.0), l)
		print(' , '.join('%s %.1f' % (k, u[k]) for k in sorted(u, key=lambda k: -u[k])))
		return
	print('%.1f' % (max(l for l, _ in ends) if ends else 0.0))


main()
