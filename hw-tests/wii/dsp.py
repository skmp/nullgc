#dsp probes : ucodes of ours (tools/dspasm) booted through the rom loader's mails , on the wii (wiimon.Wii) or
#nullgc (emu.Emu , --dsp lle) , docs/hw/DSP.md . only the dsp interface is touched
import os
import struct
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CODE, REQ, UCODE, DATA = 0x80100000, 0xC0108000, 0xC0110000, 0xC0600000
END, WAIT, SEND, CSR, DELAY, R16, W16, R32, POST, CLR, MEM = range(11)


#one flat image at CODE : no jump tables , no data (a section placed elsewhere would blow the binary up)
def kernel():
	with tempfile.TemporaryDirectory() as t:
		cc = os.environ.get("NGC_PPC_GCC", "powerpc64-linux-gnu-gcc")
		subprocess.check_call([cc, "-m32", "-mcpu=750", "-mbig-endian", "-O2", "-Wall", "-ffreestanding", "-nostdlib", "-fno-pic",
			"-fno-builtin", "-fno-stack-protector", "-fno-jump-tables", "-msoft-float", "-mno-sdata", "-static", "-no-pie",
			"-Wl,-T," + HERE + "/dspk.ld", "-Wl,--build-id=none",
			"-o", t + "/k.elf", HERE + "/dspk.c"])
		subprocess.check_call(["powerpc64-linux-gnu-objcopy", "-O", "binary", t + "/k.elf", t + "/k.bin"])
		k = open(t + "/k.bin", "rb").read()
		if not 0 < len(k) <= 0x4000:
			raise ValueError("dspk : a %d byte image" % len(k))
		return k


#the probe's own memory , 0x80100000 .. 0x80FFFFFF : the monitor is at 0x81200000
def put(t, addr, data):
	a = addr & 0x3FFFFFFF
	if a < 0x100000 or a + len(data) > 0x1000000:
		raise ValueError("dsp : a write of %d bytes at %08X" % (len(data), addr))
	t.write(addr, data)


K = kernel()


#text -> image , the assembler is $NGC_DSPASM
def asm(src):
	with tempfile.TemporaryDirectory() as t:
		open(t + "/u.s", "w").write(src)
		r = subprocess.run([os.environ["NGC_DSPASM"], t + "/u.s", t + "/u.bin"], capture_output=True, text=True)
		if r.returncode:
			raise ValueError(r.stdout)
		return open(t + "/u.bin", "rb").read()


#boots the image and runs the script [(op , arg)] -> [(value , tb)]
def run(t, img, script, entry=0x10, iaddr=0, us=200000, secs=20):
	img = img + bytes(-len(img) & 31)
	put(t, CODE, K)
	if img:
		put(t, UCODE, img)
	s = list(script)
	assert len(s) < 127
	v = [x for y in s for x in y] + [0] * (256 - 2 * len(s))
	put(t, REQ, struct.pack(">6I", UCODE & 0x3FFFFFFF if img else 0, len(img), iaddr, entry, us, len(s)) +
		struct.pack(">256I", *[x & 0xFFFFFFFF for x in v]) + bytes(4 + 1024))
	r = t.call(CODE, (REQ,), secs=secs)
	if r[0]:
		raise RuntimeError("dsp : vector %X at %08X" % (r[0], r[2]))
	o = struct.unpack(">257I", t.read(REQ + 24 + 1024, 1028))
	if o[0] != 1:
		raise RuntimeError("dsp : boot step %d , mail %08X" % (o[0], o[1 + 254]))
	return [(o[1 + 2 * i], o[2 + 2 * i]) for i in range(len(s))]


#hardware registers and helpers every ucode here uses
#dma \dir : a sub , main memory address in $ac0.m:$ac0.l , dsp address $ax0.l , bytes $ax0.h , control $ax1.l
PRE = """
DSCR equ 0xFFC9
DSBL equ 0xFFCB
DSPA equ 0xFFCD
DSMAH equ 0xFFCE
DSMAL equ 0xFFCF
FORMAT equ 0xFFD1
UNK1 equ 0xFFD2
ACDRAW equ 0xFFD3
ACSAH equ 0xFFD4
ACSAL equ 0xFFD5
ACEAH equ 0xFFD6
ACEAL equ 0xFFD7
ACCAH equ 0xFFD8
ACCAL equ 0xFFD9
PSCALE equ 0xFFDA
YN1 equ 0xFFDB
YN2 equ 0xFFDC
ACDSAMP equ 0xFFDD
GAIN equ 0xFFDE
ACIN equ 0xFFDF
AMDM equ 0xFFEF
DIRQ equ 0xFFFB
DMBH equ 0xFFFC
DMBL equ 0xFFFD
CMBH equ 0xFFFE
CMBL equ 0xFFFF
"""
#exceptions : a count per vector at 0x0FF0 + n
VEC = "\tjmp start\n" + "".join("\tjmp exc%d\n" % i for i in range(1, 8))
SUBS = """
dma:
	sr @DSMAH, $ac0.m
	sr @DSMAL, $ac0.l
	sr @DSPA, $ax0.l
	sr @DSCR, $ax1.l
	sr @DSBL, $ax0.h
dma1:
	lr $ac1.m, @DSCR
	andf $ac1.m, #4
	jlnz dma1
	ret
;a mail from the cpu -> $ac0.m:$ac0.l
getmail:
	lr $ac0.m, @CMBH
	andcf $ac0.m, #0x8000
	jlnz getmail
	lr $ac0.l, @CMBL
	andi $ac0.m, #0x7FFF
	ret
;$ac0.m:$ac0.l to the cpu
putmail:
	lr $ac1.m, @DMBH
	andf $ac1.m, #0x8000
	jlnz putmail
	sr @DMBH, $ac0.m
	sr @DMBL, $ac0.l
	ret
""" + "".join("""
exc%d:
	sr @0x0FE0, $ac0.m
	sr @0x0FE1, $sr
	lr $ac0.m, @0x0FF%d
	addis $ac0, #1
	sr @0x0FF%d, $ac0.m
	lr $ac0.m, @0x0FE0
	rti
""" % (i, i, i) for i in range(1, 8))
INIT = """
start:
	lri $cr, #0xFF
	lri $sr, #0
	lri $wr0, #0xFFFF
	lri $wr1, #0xFFFF
	lri $wr2, #0xFFFF
	lri $wr3, #0xFFFF
	clr $ac0
	clr $ac1
"""

#one instruction at a time : a case is 64 words , regs[32] (st0-3 unused) , mem[16] at 0x0E20 , 12 unused , op[4]
#in : the state before , out : the state after
STEP = PRE + VEC + INIT + """
	lri $ac0.m, #0x8D50
	call putmail
	call getmail
	sr @0x0EF0, $ac0.m
	sr @0x0EF1, $ac0.l
	call getmail
	sr @0x0EF2, $ac0.l
next:
	lr $ac0.m, @0x0EF0
	lr $ac0.l, @0x0EF1
	lri $ax0.l, #0x0E00
	lri $ax0.h, #128
	lri $ax1.l, #0
	call dma
	lri $ax0.l, #120
	clr $ac0
	lr $ac0.m, @0x0EF0
	lr $ac0.l, @0x0EF1
	addaxl $ac0, $ax0.l
	lri $ax0.l, #slot
	lri $ax0.h, #8
	lri $ax1.l, #2
	call dma
	sbclr #7
%s
	lr $sr, @0x0E13
	jmp slot
	.org 0x0200
slot:
	nop
	nop
	nop
	nop
	sr @0x0E13, $sr
	set16
%s
	lri $cr, #0xFF
	lri $sr, #0
	lr $ac0.m, @0x0EF0
	lr $ac0.l, @0x0EF1
	lri $ax0.l, #0x0E00
	lri $ax0.h, #128
	lri $ax1.l, #1
	call dma
	clr $ac0
	lr $ac0.m, @0x0EF0
	lr $ac0.l, @0x0EF1
	lri $ax0.l, #128
	addaxl $ac0, $ax0.l
	sr @0x0EF0, $ac0.m
	sr @0x0EF1, $ac0.l
	clr $ac1
	lr $ac1.m, @0x0EF2
	addis $ac1, #-1
	sr @0x0EF2, $ac1.m
	jnz next
	lri $ac0.m, #0x8D5E
	call putmail
	halt
"""
REGS = ["ar0", "ar1", "ar2", "ar3", "ix0", "ix1", "ix2", "ix3", "wr0", "wr1", "wr2", "wr3", "st0", "st1", "st2", "st3",
	"ac0.h", "ac1.h", "cr", "sr", "prod.l", "prod.m1", "prod.h", "prod.m2", "ax0.l", "ax1.l", "ax0.h", "ax1.h", "ac0.l", "ac1.l",
	"ac0.m", "ac1.m"]
_all = [i for i in range(32) if not 12 <= i < 16 and i != 0x13]
STEP = STEP % ("\n".join("\tlr $%s, @0x%04X" % (REGS[i], 0xE00 + i) for i in _all),
	"\n".join("\tsr @0x%04X, $%s" % (0xE00 + i, REGS[i]) for i in _all)) + SUBS


#cases [64 words] -> [64 words]
def step(t, cases):
	r = []
	img = asm(STEP)
	for o in range(0, len(cases), 4096):
		c = cases[o:o + 4096]
		put(t, DATA, b"".join(struct.pack(">64H", *x) for x in c))
		s = run(t, img, [(WAIT, 0), (SEND, DATA & 0x3FFFFFFF | 0x80000000), (SEND, 0x80000000 | len(c)), (WAIT, 0)], us=2000000)
		if s[0][0] != 0x8D500000 or s[3][0] >> 16 != 0x8D5E:
			raise RuntimeError("dsp step : mails %08X %08X" % (s[0][0], s[3][0]))
		d = t.read(DATA, 128 * len(c))
		r += [struct.unpack_from(">64H", d, i * 128) for i in range(len(c))]
	return r


#a target from the command line : [nullgc_headless [args]] , else the wii at $WII
def target(a):
	if a:
		import emu
		return emu.Emu(a[0], ["--dsp", "lle"] + a[1:])
	import wiimon
	return wiimon.Wii()
