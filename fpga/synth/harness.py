#!/usr/bin/env python3
#a place and route harness for one module (fpga/synth/synth.sh --pnr) : the board has too few pins for a module's
#ports , so every input bit comes from a shift chain (si , a ff a bit) and every output bit is registered into a
#loadable shift chain (ld , so) . all of the module's paths are then register to register , as in polly2-rtl's
#quartus/timming_tests stage harnesses . overhead : a ff a port bit , a lut a output bit .
#  harness.py dut.json top h.v [name=value ...] : the top's parameters (synth.sh -P) go on the instance
import json, sys


#the top , or the module yosys marks top (chparam renames it : $paramod\<top>\<p>=<v>)
def topmod(d, top):
	ms = d['modules']
	if top in ms:
		return ms[top]
	return next(v for v in ms.values() if int(v.get('attributes', {}).get('top', '0'), 2))


def main():
	d = json.load(open(sys.argv[1]))
	top = sys.argv[2]
	m = topmod(d, top)
	ins, outs = [], []
	for n, v in m['ports'].items():
		w = len(v['bits'])
		if n == 'clk':
			continue
		(ins if v['direction'] == 'input' else outs).append((n, w))
	ni = sum(w for _, w in ins)
	no = sum(w for _, w in outs)
	o = []
	o.append('module crl_h (input wire clk, input wire si, input wire ld, output wire so);')
	o.append('  reg [%d:0] ic;' % max(ni - 1, 0))
	o.append('  reg [%d:0] oc;' % max(no - 1, 0))
	for n, w in outs:
		o.append('  wire [%d:0] o_%s;' % (w - 1, n))
	o.append('  always @(posedge clk) ic <= {ic, si};' if ni > 1 else '  always @(posedge clk) ic <= si;')
	cat = ', '.join('o_%s' % n for n, _ in outs) if outs else "1'b0"
	sh = '{oc[%d:0], 1\'b0}' % (no - 2) if no > 1 else "1'b0"
	o.append('  always @(posedge clk) oc <= ld ? {%s} : %s;' % (cat, sh))
	o.append('  assign so = oc[%d];' % max(no - 1, 0))
	conn = []
	if 'clk' in m['ports']:
		conn.append('.clk(clk)')
	k = 0
	for n, w in ins:
		conn.append('.%s(ic[%d:%d])' % (n, k + w - 1, k))
		k += w
	for n, w in outs:
		conn.append('.%s(o_%s)' % (n, n))
	ps = ', '.join('.%s(%s)' % tuple(p.split('=', 1)) for p in sys.argv[4:])
	o.append('  %s%s u_dut (%s);' % (top, ' #(%s)' % ps if ps else '', ', '.join(conn)))
	o.append('endmodule')
	open(sys.argv[3], 'w').write('\n'.join(o) + '\n')
	print(ni, no)


main()
