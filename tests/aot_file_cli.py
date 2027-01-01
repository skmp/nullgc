#!/usr/bin/env python3
"""nullGC --aot-build , --aot-version , --aot on end to end on our own dols (docs/dynarec/AOT-FILE.md 1 , 7) : the name , the same
bytes twice , which config , what is refused writes nothing and stops ; the version is the sources' ; the launcher reads the header
  aot_file_cli.py nullGC_headless source_dir cmake x.dol"""
import sys, os, re, hashlib, resource, shutil, signal, struct, subprocess, tempfile, time

EXE, SRC, CMAKE, DOL = sys.argv[1:5]
JIT = ['--cpu', 'jit', '--fp', 'fast', '--gx-sync', 'relaxed']  # the board's


def check(ok, what, out=''):
    if not ok:
        print('failed : ' + what + '\n' + out)
        sys.exit(1)


def run(*a):
    r = subprocess.run([EXE] + list(a), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, errors='replace')
    return r.returncode, r.stdout


def files(d):
    return sorted(os.listdir(d))


def head(p):
    with open(p, 'rb') as f:
        b = f.read()
    t = b[:b.index(b'\nend\n')].decode('ascii')
    return dict(l.split(': ', 1) for l in t.split('\n')[1:] if not l.startswith('| ')), b


def wipe(d):
    for f in files(d):
        os.remove(os.path.join(d, f))


def build_id(h):
    return hashlib.sha256(('version: %s\nflags: %s\nconfig-sha256: %s\n' % (h['version'], h['flags'], h['config-sha256'])).encode()).hexdigest()[:16]


def builds(d):
    cache, conf = os.path.join(d, 'aotcache'), os.path.join(d, 'aotconfig')
    os.mkdir(cache)
    os.mkdir(conf)
    dol = os.path.join(d, 'x.dol')
    shutil.copy(DOL, dol)
    with open(dol, 'rb') as f:
        data = f.read()
    end = max([256] + [o + n for o, n in zip(struct.unpack('>18I', data[:72]), struct.unpack('>18I', data[0x90:0xD8])) if n])
    sha = hashlib.sha256(data[:end]).hexdigest()
    # none there : refused , the words of the doc
    rc, t = run(*JIT, '--aot', 'on', dol)
    check(rc == 3 and 'aot: no file for dol (dol %s' % sha[:16] in t and 'aot: looked in ' + d + ' , ' + cache in t and '--aot-build' in t, 'no file : %d' % rc, t)
    # twice : the same but for the time
    rc, t = run('--aot-build', cache, dol)
    check(rc == 0 and len(files(cache)) == 1, 'build : %d' % rc, t)
    p = os.path.join(cache, files(cache)[0])
    h, b = head(p)
    check(os.path.basename(p) == 'dol-%s-%s.ngcaot' % (sha[:16], build_id(h)) and h['dol-sha256'] == sha, 'its name : ' + p)
    check(hashlib.sha256(b[int(h['binary-offset']):]).hexdigest() == h['binary-sha256'], 'its sum')
    check(run('--aot-build', cache, dol)[0] == 0 and files(cache) == [os.path.basename(p)], 'built again')
    cut = lambda x: re.sub(rb'\nbuilt: [^\n]*', b'', x)
    check(cut(head(p)[1]) == cut(b), 'the same bytes twice')
    rc, t = run('--aot-version')
    check(rc == 0 and 'version: ' + h['version'] + '\n' in t and 'flags: ' + h['flags'] + '\n' in t, '--aot-version', t)
    # other cores and modes have none
    for o in (['--cpu', 'interp'], ['--cpu', 'jit', '--jit-lockstep']):
        rc, t = run(*o, '--aot', 'on', dol)
        check(rc == 3 and '--aot on needs' in t, 'refused w/ %s : %d' % (o, rc), t)
    # another option
    for o in (['--fp', 'safe'], ['--fp', 'exact'], ['--wii-fifo']):
        rc, t = run(*JIT, *o, '--aot', 'on', dol)
        check(rc == 3 and os.path.basename(p) + ' : for other options' in t, 'other options %s : %d' % (o, rc), t)
    # it fits , a pc can't run it
    rc, t = run(*JIT, '--aot', 'on', dol)
    check(rc == 3 and 'its code is for ARM' in t and 'cpu init' not in t, 'on a pc : %d' % rc, t)
    # each tier of floats has its own , the other two refuse it
    for fp in ('safe', 'exact', 'fast'):
        q = os.path.join(d, 'fp_' + fp)
        os.mkdir(q)
        rc, t = run('--aot-build', q, '--fp', fp, dol)
        check(rc == 0 and len(files(q)) == 1 and ' fp=%s ' % fp in head(os.path.join(q, files(q)[0]))[0]['flags'], 'build , --fp %s : %d' % (fp, rc), t)
        rc, t = run('--aot-version', '--fp', fp)
        check(' fp=%s ' % fp in t, '--aot-version --fp ' + fp, t)
        for o in ('safe', 'exact', 'fast'):
            rc, t = run('--cpu', 'jit', '--gx-sync', 'relaxed', '--fp', o, '--aot', 'on', '--aot-cache', q, dol)
            check(rc == 3 and ('its code is for ARM' if o == fp else ' : for other options') in t, "--fp %s w/ %s's file : %d" % (o, fp, rc), t)
        shutil.rmtree(q)
    # one bit
    x = bytearray(head(p)[1])
    x[-5] ^= 4
    with open(p, 'wb') as f:
        f.write(x)
    rc, t = run(*JIT, '--aot', 'on', dol)
    check(rc == 3 and ' : damaged' in t, 'damaged : %d' % rc, t)
    wipe(cache)
    # a config : by game and dol only , for a dol alone
    m = re.search(r'^aot: functions (\d+)', run('--aot-build', cache, dol)[1], re.M)
    check(m and int(m.group(1)) > 0, 'functions')
    wipe(cache)
    entry = struct.unpack('>I', data[0xE0:0xE4])[0]
    cfg = os.path.join(conf, 'dol-%s.cfg' % sha[:16])

    def config(text, name=cfg):
        with open(name, 'w', newline='') as f:
            f.write(text)
    config('nopass cse\n', os.path.join(conf, 'dol.cfg'))
    t = run('--aot-build', cache, dol)[1]
    check('config none' in t, 'dol.cfg is nobody\'s', t)
    config('# all of it\ndol %s\nleft %08X\n' % (sha[:20], entry))
    rc, t = run('--aot-build', cache, dol)
    check(rc == 0 and 'config ' + cfg in t and 'left to the jit : %08X  left out by the config' % entry in t, 'left : %d' % rc, t)
    check(len(files(cache)) == 2, 'another config , another name')
    wipe(cache)
    for text, say in (('dol ' + '0' * 16, 'it is for dol'), ('left 80000004', ''), ('left', 'left ADDR'), ('dol 123', 'dol HASH'), ('lost 1', 'unknown line')):
        config(text + '\n')
        rc, t = run('--aot-build', cache, dol)
        check(rc == 2 and say in t and not files(cache), 'config "%s" : %d' % (text, rc), t)
    types(d, cache, conf, dol, config, cfg)
    # a function it can't do : nothing written , or told
    config('nopass frame\n')
    rc, t = run('--aot-build', cache, dol)
    check(rc == 3 and 'aot: refused : ' in t and 'no file is written' in t and not files(cache), 'refused : %d' % rc, t)
    rc, t = run('--aot-build', cache, '--aot-keep-going', dol)
    check(rc == 1 and 'left to the jit : ' in t and len(files(cache)) == 1, '--aot-keep-going : %d' % rc, t)
    wipe(cache)
    os.remove(cfg)
    rc, t = run('--aot-build', os.path.join(d, 'none'), dol)
    check(rc == 5 and "can't write" in t, 'no such directory : %d' % rc, t)
    # what the run's options say , the build takes (the launcher gives it the same)
    for o in (['--gx-sync', 'strict'], ['--gx-inline']):
        rc, t = run('--aot-build', cache, *o, dol)
        check(rc == 0 and len(files(cache)) == 1, 'build %s : %d' % (o, rc), t)
        check('flags: ' + head(os.path.join(cache, files(cache)[0]))[0]['flags'] + '\n' in run('--aot-version', *o)[1], 'its flags')
        rc, t = run(*JIT, *o, '--aot', 'on', dol)
        check(rc == 3 and 'its code is for ARM' in t, 'a run w/ %s : %d' % (o, rc), t)
        rc, t = run(*JIT, '--aot', 'on', dol)
        check(rc == 3 and ' : for other options' in t, 'a run w/o %s : %d' % (o, rc), t)
        wipe(cache)
    for o in (['--wii-fifo'], ['--cycle-checks', 'full'], ['--jit-irq-regs', 'keep']):
        rc, t = run('--aot-build', cache, *o, dol)
        check(rc == 2 and not files(cache), 'no code for %s : %d' % (o, rc), t)
    watch(d, cache, dol)
    # a disc : the game's id , the config by it alone too
    disc = os.path.join(d, 'x.iso')
    subprocess.check_call([sys.executable, '-I', os.path.join(SRC, 'tools', 'mkgcm', 'mkgcm.py'), '--id', 'N77E00', '--name', 'one : two', DOL, disc], stdout=subprocess.DEVNULL)
    config('# \xe9 , a tab\n\tnopass\tcse # why\r\n\n', os.path.join(conf, 'N77E00.cfg'))
    rc, t = run('--aot-build', cache, '--disc', disc)
    f = files(cache)
    check(rc == 0 and len(f) == 1, 'a disc : %d' % rc, t)
    h = head(os.path.join(cache, f[0]))[0]
    check(h['game'] == 'N77E00' and h['title'] == 'one : two' and f[0].startswith('N77E00-' + h['dol-sha256'][:16]) and 'config ' + os.path.join(conf, 'N77E00.cfg') in t, 'its id : ' + h['game'], t)
    return os.path.join(cache, f[0])


def sections(p):
    h, b = head(p)
    b = b[int(h['binary-offset']):]
    r = {}
    for i in range(struct.unpack_from('<I', b, 8)[0]):
        s = struct.unpack_from('<4s5I', b, 16 + 24 * i)
        r[s[0].decode()] = b[s[1]:s[1] + s[2]]
    return r


def types(d, cache, conf, dol, config, cfg):
    """vertex lines : their kernels in the section VERT , in the config's order ; the rest of the file is as without them"""
    can = 'vb16,nt0,nc1/1,ortho,p:1.4.2.0+0,c0:1.5.1.0+8,U0.m3'
    cant = 'vb24,nt1,nc1/1,p:1.4.3.0+0,n:3.4.3.0+12,t0:1.4.2.0+14,L0.m0.on1.a0.d20.at30.l111,g0:2.3.0.p0.q1'
    for text, say in (('vertex', 'vertex NAME'), ('vertex x', "no vertex type's name : x"), ('vertex %s\nvertex %s' % (can, can), 'line 2: vertex : this type is there already'),
                      ('vertex %s\r\r' % can, "line 1: a cr that isn't at its end"), ('# x\nvertex %s\r # c\r' % can, "line 2: a cr that isn't at its end"), ('vertex %s\nleft\0' % can, 'a 0 byte')):
        config(text + '\n')
        rc, t = run('--aot-build', cache, dol)
        check(rc == 2 and say in t and not files(cache), 'config "%s" : %d' % (text, rc), t)
    config('# nothing\n')
    rc, t = run('--aot-build', cache, dol)
    check(rc == 0 and 'vertex kernel' not in t, 'no types : %d' % rc, t)
    was = sections(os.path.join(cache, files(cache)[0]))
    check(was['VERT'] == b'XKRN' + b'\0' * 60, 'an empty VERT')
    wipe(cache)
    config('vertex %s # why\n\n\tvertex\t%s\r\n' % (cant, can))
    rc, t = run('--aot-build', cache, '--aot-progress', dol)
    check(rc == 0 and len(files(cache)) == 1, 'types alone : %d' % rc, t)
    check(re.search(r"^aot: vertex kernels 1  code \d+ bytes  can't be yet 1$", t, re.M) and re.search(r'^aot: vertex kernel : none , .* : ' + re.escape(cant) + '$', t, re.M) and
          re.search(r'^aot: vertex kernel : \d+ bytes , .* : ' + re.escape(can) + '$', t, re.M), 'each one is named', t)
    x = [float(m) for m in re.findall(r'^aot-progress: ([\d.]+)', t, re.M)]
    check(x == sorted(x) and x[-1] == 100, 'percents %s' % x, t)
    p = os.path.join(cache, files(cache)[0])
    now = sections(p)
    check(struct.unpack_from('<4sI', now['VERT']) == (b'XKRN', 2) and {k: v for k, v in was.items() if k != 'VERT'} == {k: v for k, v in now.items() if k != 'VERT'}, 'the other sections')
    a = re.sub(rb'\nbuilt: [^\n]*', b'', head(p)[1])
    check(run('--aot-build', cache, dol)[0] == 0 and re.sub(rb'\nbuilt: [^\n]*', b'', head(p)[1]) == a, 'the same bytes twice')
    # a run w/ --aot off on a pc has no kernels : it doesn't look
    rc, t = run('--cpu', 'jit', '--max-cycles', '100000', dol)
    check('cpu thread run' in t and 'aot:' not in t, '--aot off here', t)
    wipe(cache)


def watch(d, cache, dol):
    """--aot-progress : the lines , how it ends , nothing left behind"""
    check(run('--aot-build', cache, dol)[0] == 0, 'build')
    p = os.path.join(cache, files(cache)[0])
    cut = lambda: re.sub(rb'\nbuilt: [^\n]*', b'', head(p)[1])
    b = cut()
    os.remove(p)
    rc, t = run('--aot-build', cache, '--aot-progress', dol)
    check(rc == 0 and os.path.exists(p) and cut() == b, '--aot-progress : %d' % rc, t)
    x = [(float(m.group(1)), m.group(2)) for m in re.finditer(r'^aot-progress: ([\d.]+) \d+ \d+ (.+)$', t, re.M)]
    check(len(x) >= 2 and x == sorted(x, key=lambda y: y[0]) and x[-1] == (100.0, 'done'), 'percents %s' % x, t)
    wipe(cache)
    check(run('--aot-progress', dol)[0] == 2, 'w/o --aot-build')
    bad = os.path.join(d, 'bad.dol')
    with open(bad, 'wb') as f:
        f.write(b'\0' * 40)
    wrong = os.path.join(d, 'wrong.cfg')
    with open(wrong, 'w') as f:
        f.write('lost 1\n')
    for a, want in (([os.path.join(d, 'none.dol')], 6), ([bad], 6), (['--disc', dol], 6), (['--aot-config', wrong, dol], 2), (['--aot-config', os.path.join(d, 'none'), dol], 2)):
        for w in ([], ['--aot-progress']):
            rc, t = run('--aot-build', cache, *w, *a)
            check(rc == want and not files(cache), '%s %s : %d' % (w, a, rc), t)
    rc, t = run('--aot-build', os.path.join(d, 'none'), '--aot-progress', dol)
    check(rc == 5 and "can't write" in t, 'no such directory : %d' % rc, t)
    # the disk is full in the middle of the file (python ignores SIGXFSZ , so does what it starts here)
    r = subprocess.run([EXE, '--aot-build', cache, '--aot-progress', dol], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, restore_signals=False,
                       preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (5000, 5000)), universal_newlines=True)
    check(r.returncode == 5 and "can't write" in r.stdout and not files(cache), 'disk full : %d' % r.returncode, r.stdout)
    # stopped , killed : it waits for a config nobody writes , a half file is there
    fifo = os.path.join(d, 'fifo')
    os.mkfifo(fifo)
    for sig, whom, want, say in ((signal.SIGTERM, 0, 143, 'stopped by a signal'), (signal.SIGINT, 0, 130, 'stopped by a signal'), (signal.SIGKILL, 1, 7, 'not enough memory'), (signal.SIGSEGV, 1, 8, 'signal 11')):
        q = subprocess.Popen([EXE, '--aot-build', cache, '--aot-progress', '--aot-config', fifo, dol], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        t = ''
        while 'config ' + fifo not in t:
            l = q.stdout.readline()
            check(l, 'it ended', t)
            t += l
        with open('/proc/%d/task/%d/children' % (q.pid, q.pid)) as f:
            kid = int(f.read())
        half = os.path.join(cache, 'x.ngcaot.%d.tmp' % kid)
        open(half, 'w').close()
        os.kill((q.pid, kid)[whom], sig)
        t += q.communicate(timeout=60)[0]
        check(q.returncode == want and say in t and not files(cache), 'signal %d : %d' % (sig, q.returncode), t)
        check(not os.path.exists('/proc/%d' % kid), 'its process is there')
    # who started it is gone : so is it
    q = subprocess.Popen([EXE, '--aot-build', cache, '--aot-progress', '--aot-config', fifo, dol], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    q.stdout.readline()
    q.stdout.close()
    check(q.wait(60) == 128 + signal.SIGPIPE and not files(cache), 'nobody listens : %d' % q.returncode)


def version(d, *change):
    s = os.path.join(d, 'src')
    out = os.path.join(d, 'v.cpp')
    for c in change:
        c(s)
    r = subprocess.run([CMAKE, '-DSRC=' + s, '-DOUT=' + out, '-P', os.path.join(SRC, 'cmake', 'aot_version.cmake')], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    if r.returncode:
        return r.stdout
    with open(out) as f:
        return re.search(r'"([0-9a-f]{64})"', f.read()).group(1)


def add(name, text):
    def f(s):
        with open(os.path.join(s, name), 'ab') as h:
            h.write(text)
    return f


def crlf(name):
    def f(s):
        with open(os.path.join(s, name), 'rb') as h:
            b = h.read()
        with open(os.path.join(s, name), 'wb') as h:
            h.write(b.replace(b'\n', b'\r\n'))
    return f


def versions(d):
    shutil.copytree(os.path.join(SRC, 'src'), os.path.join(d, 'src'))
    v = version(d)
    check('version: ' + v + '\n' in run('--aot-version')[1], 'the version is the sources\'')
    for n in ('gc/aot/README.md', 'gc/aot/aot_file.cpp', 'gc/aot/aot_run.cpp', 'gc/aot/aot_watch.cpp', 'gc/jit/rt_blk.cpp', 'gc/jit/x64_sel.cpp', 'gc/gx/x.cpp', 'gc/gx/xf/xk_run.cpp', 'gc/gx/xf/xf_neon.h', 'gc/jit/a.orig'):
        check(version(d, add(n, b'//\n')) == v, n + ' counts')
    check(version(d, crlf('gc/aot/aot_share.cpp')) == v, 'a cr counts')
    seen = {v}
    for n in ('gc/aot/aot_share.cpp', 'gc/aot/aot_build.cpp', 'gc/jit/ops_a32_mem.def', 'gc/jit/nir_ops.inc', 'gc/gc_context.h', 'gc/mem/gpipe.h', 'gc/gekko/timer.cpp', 'gc/pi/pi_state.h', 'gc/pi/pi.h', 'gc/cp/cp.h', 'gc/mem/mem.h', 'types.h', 'gc/gx/xf/xk_gen.cpp', 'gc/gx/xf/xk_file.cpp', 'gc/gx/xf/xk_poll.h', 'gc/gx/xf/xc_one.h', 'gc/gx/setup/compact.h'):
        w = version(d, add(n, b'//\n'))
        check(re.match('[0-9a-f]{64}$', w) and w not in seen, n + ' doesn\'t count')
        seen.add(w)
    w = version(d, add('gc/jit/new_pass.cpp', b'//\n'))
    check('gc/jit/new_pass.cpp is in none of its lists' in w, 'a new source', w)


def launcher(p):
    sys.dont_write_bytecode = True
    sys.path.insert(0, os.path.join(SRC, 'mister', 'tests'))
    from launcher import L
    lines, names, why = L.read_aot_header(p)
    check(why is None and names['game'] == head(p)[0]['game'], 'the launcher reads it : %s' % why)
    # it knows a disc and a config by the same hashes
    disc = os.path.join(os.path.dirname(os.path.dirname(p)), 'x.iso')
    g = L.aot_program(disc)
    check((g['game'], g['dol'], str(g['bytes'])) == (names['game'], names['dol-sha256'], names['dol-bytes']), 'the launcher\'s program : %s' % g)
    c = L.aot_config_find(disc, g, os.path.dirname(p))
    with open(c, 'rb') as f:
        check(L.aot_config_hash(f.read()) == names['config-sha256'], 'the launcher\'s config : ' + c)


with tempfile.TemporaryDirectory() as d:
    launcher(builds(d))
with tempfile.TemporaryDirectory() as d:
    versions(d)
print('aot_file_cli : ok')
