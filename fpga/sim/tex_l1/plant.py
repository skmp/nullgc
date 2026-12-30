#!/usr/bin/env python3
#planted bugs of the ready path and the fills of crl_tex_l1 and of crl_tex_addr's stages (docs/fpga/RTL.md 7.3) : each
#one a one-line change of the rtl , then the unit's bench (random , no stall , a heavy one ; tex_l1's --directed) ;
#'assert' : one of the rtl's assertions stopped it . the rtl is restored after each bug .
#  fpga/sim/tex_l1/plant.py build_dir [bug index ...]
import os, re, shutil, subprocess, sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'rtl') + '/'
B = os.path.abspath(sys.argv[1])
FILL, TAG, ADDR = 'tex_l1/crl_tex_l1_fill.sv', 'tex_l1/crl_tex_l1_tag.sv', 'tex_addr/crl_tex_addr.sv'
bugs = [
 ('a fill slot ready at its first beat', FILL, "if (bt) rp <= rp + 1'b1;", "if (!bt) rp <= rp + 1'b1;"),
 ('a beat written before its valid', FILL, ".wd(rdq)", ".wd(m_rd_d)"),
 ('the range\'s end a line group late', TAG, "iv_l  <= iv_n == iv_e;", "iv_l  <= iv_c == iv_e;"),
 ('a long range\'s end by its low bits', TAG, "iv_l  <= iv_n == iv_e;", "iv_l  <= iv_n[13:0] == iv_e[13:0];"),
 ('the lines after the range\'s end', TAG, "!(iv_l && j > iv_hi)", "1'b1"),
 ('ready w/o the queue\'s room', TAG, "p_v && p_last && q_ok;", "p_v && p_last;"),
 ('ready before the word\'s last round', TAG, "p_v && p_last && q_ok;", "p_v && q_ok;"),
 ('ready before the second pass', TAG, "(!w_v || (w_ps == w_two && !p_v))", "(!w_v || !p_v)"),
 ('ready under an invalidate', TAG, "assign rdy0   = t_ok && !inv_v && !inv_busy", "assign rdy0   = t_ok && !inv_v"),
 ('the waiting word dropped', ADDR, "assign pw_n = e_rdy ? pw_x : pw_s;", "assign pw_n = pw_x;"),
 ('the waiting word\'s valid dropped', ADDR, "(pen ? x_v || !e_rdy : sv[0])", "(pen ? x_v : sv[0])"),
 ('X\'s word taken over the waiting one', ADDR, "e_rdy <= rst || pen || (e_rdy && !x_v);", "e_rdy <= rst || pen || !x_v;"),
 ('a word waiting that is none', ADDR, "e_rdy <= rst || pen || (e_rdy && !x_v);", "e_rdy <= rst || pen;"),
 ('the level size of X\'s request , not the waiting word\'s', ADDR, "cx_b[{1'b0, pw_n.tag}]", "cx_b[{1'b0, pw_x.tag}]"),
 ('the map\'s fields a request late', ADDR, ".ra({q4.slot, q4.mi})", ".ra({q5.slot, q5.mi})"),
 ('the map\'s fields not held', ADDR, "if (ren) wd5 <= wd4;", "wd5 <= wd4;"),
]
sel = [int(x) for x in sys.argv[2:]] if len(sys.argv) > 2 else range(len(bugs))


def run(cmd):
	r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
	return r.stdout + r.stderr


def num(o):
	m = re.search(r': (\d+) failures', o)
	return m.group(1) if m else ('assert' if 'Assertion failed' in o or 'Error' in o else '?')


print('| bug | s1 | s2 , no stall | s3 , 60 % | directed |')
print('|-----|---:|---:|---:|---:|')
for i in sel:
	name, f, a, b = bugs[i]
	u = f.split('/')[0]
	p, x = R + f, f'timeout 300 {B}/fpga/sim/{u}/{u}'
	src = open(p).read()
	assert src.count(a) == 1, (name, src.count(a))
	shutil.copy(p, p + '.orig')
	try:
		open(p, 'w').write(src.replace(a, b))
		o = run(f'nice cmake --build {B} --target {u} -j 4 2>&1 | grep -E " error"')
		if o.strip():
			print(name, 'BUILD', o[:300])
			continue
		c = [f'{x} --iters 5000 --seed {s} --stall {st}' for s, st in ((1, 25), (2, 0), (3, 60))]
		r = [num(run(y)) for y in c]
		r.append(num(run(f'{x} --directed')) if u == 'tex_l1' else '-')
		print('| %s | %s |' % (name, ' | '.join(r)), flush=True)
	finally:
		shutil.move(p + '.orig', p)
		os.utime(p)
for u in ('tex_l1', 'tex_addr'):
	run(f'nice cmake --build {B} --target {u} -j 4')
