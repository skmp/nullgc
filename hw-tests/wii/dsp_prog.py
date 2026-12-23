#dsp_prog.py group [nullgc-exe [args]] : small programs on the dsp , a wii's (WII=ip) or nullgc's lle core , each leaves
#its results at dram 0x0800.. , printed as words (docs/hw/DSP.md says what they mean)
#dsp_prog.py --check nullgc-exe : every group on nullgc against dsp_prog.txt , a wii's answers
#needs NGC_DSPASM (tools/dspasm) . the probes write 0x80100000..0x80FFFFFF only , dsp.py's put() checks that
import random
import struct
import sys

import dsp
EMU = False
END_='''
fin:
	sbclr #9
	sbclr #11
	lri $cr, #0xFF
	set16
	lri $wr0, #0xFFFF
	lri $wr1, #0xFFFF
	lri $wr2, #0xFFFF
	lri $wr3, #0xFFFF
	lri $ac0.m, #0x0060
	lri $ac0.l, #0x0000
	lri $ax0.l, #0x0800
	lri $ax0.h, #0x0200
	lri $ax1.l, #1
	call dma
	lri $ac0.m, #0x8D5E
	call putmail
	halt
'''
CLEAR='''
	lri $ar0, #0x0800
	lri $ac1.l, #0
	lri $ac1.m, #0x0100
	loop $ac1.m
	srri @$ar0, $ac1.l
	lri $ar0, #0x0FE0
	loopi #0x20
	srri @$ar0, $ac1.l
	lri $ar0, #0x0800
	clr $ac1
	clr $ac0
'''
#aram : sample data at byte 0x700000 : the wii's accelerator reads main memory there , nullgc's ucode copies it into its aram
ARD='''
	lri $ac0.m, #0x0070
	lri $ac0.l, #0
	lri $ax0.l, #0x0800
	lri $ax0.h, #0x0200
	lri $ax1.l, #0
	call dma
	si @FORMAT, #2
	si @ACSAH, #0
	si @ACSAL, #0
	si @ACEAH, #0x07FF
	si @ACEAL, #0xFFFF
	si @ACCAH, #0x8038
	si @ACCAL, #0
	lri $ar0, #0x0800
	bloopi #0xFF, ard1
	lrri $ac0.m, @$ar0
	sr @ACDRAW, $ac0.m
ard1 equ ard2-1
ard2:
'''
def prog(t,code,n=32,script=[],clear=1,aram=None,**k):
	if aram:
		dsp.put(t,0xC0700000,aram+bytes(-len(aram)&31))
		if EMU: code=ARD+CLEAR+code
	img=dsp.asm(dsp.PRE+dsp.VEC+(dsp.INIT if clear else 'start:\n')+(CLEAR if clear else '')+code+END_+dsp.SUBS)
	assert len(img)<=0x1000
	dsp.put(t,dsp.DATA,bytes(0x400))
	s=dsp.run(t,img,script+[(dsp.WAIT,0)],us=300000,**k)
	if s[-1][0]!=0x8D5E0000: return ['mail %08X'%s[-1][0]]+['%04X'%0]*0,s
	return ['%04X'%x for x in struct.unpack('>512H',t.read(dsp.DATA,1024))[:n]],s
G={}
def T(g,name,code,**k): G.setdefault(g,[]).append((name,code,k))
regs=['ar0','ar1','ar2','ar3','ix0','ix1','ix2','ix3','wr0','wr1','wr2','wr3','st0','st1','st2','st3','ac0.h','ac1.h','cr','sr','prod.l','prod.m1','prod.h','prod.m2','ax0.l','ax1.l','ax0.h','ax1.h','ac0.l','ac1.l','ac0.m','ac1.m']
T('entry','registers at entry',''.join('\tsr @0x%04X, $%s\n'%(0x800+i,r) for i,r in enumerate(regs) if i not in(12,13,14,15))+''.join('\tlr $ac0.m, @0x%04X\n\tsr @0x%04X, $ac0.m\n'%(a,0x820+i) for i,a in enumerate([0xFFC9,0xFFCB,0xFFCD,0xFFCE,0xFFCF,0xFFD1,0xFFD2,0xFFD4,0xFFD5,0xFFD6,0xFFD7,0xFFD8,0xFFD9,0xFFDA,0xFFDB,0xFFDC,0xFFDE,0xFFDF,0xFFEF])),clear=0,n=0x34)
S='\tsrri @$ar0, $%s\n'
T('stack','st1 push 6 pop 7',''.join('\tlri $st1, #0x%04X\n'%(0x1111*i) for i in range(1,7))+(S%'st1')*7,n=10)
T('stack','st0 push 10 pop 11',''.join('\tlri $st0, #0x%04X\n'%(0x111*i) for i in range(1,11))+(S%'st0')*11,n=12)
T('stack','st2 push 6 pop 7',''.join('\tlri $st2, #0x%04X\n'%(0x7000+i) for i in range(1,7))+(S%'st2')*7,n=10)
T('stack','st3 push 6 pop 7',''.join('\tlri $st3, #0x%04X\n'%(0x7000+i) for i in range(1,7))+(S%'st3')*7,n=10)
T('loop','bloopi 3 , 1w last','\tbloopi #3, e\n\tinc $ac0\ne:\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','bloopi 0','\tbloopi #0, e\n\tinc $ac0\ne:\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','bloopi 3 , 2w last (end=2nd)','\tbloopi #3, e\n\tinc $ac0\n\taddi $ac0, #0x0010\ne equ x-1\nx:\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','bloopi 3 , end=1st of 2w','\tbloopi #3, e\n\tinc $ac0\ne:\taddi $ac0, #0x0010\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','nested , same end','\tbloopi #3, e\n\tinc $ac0\n\tbloopi #4, e\n\tnop\ne:\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m'+S%'st2',n=4)
T('loop','nested , inner before','\tbloopi #3, e\n\tinc $ac0\n\tbloopi #4, f\nf:\tincm $ac0\ne:\tnop\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','loopi last','\tbloopi #3, e\n\tinc $ac0\n\tloopi #5\ne:\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','loopi itself last','\tbloopi #3, e\n\tinc $ac0\ne:\tloopi #5\n\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','loopi 0 skips last','\tbloopi #3, e\n\tinc $ac0\n\tloopi #0\ne:\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','if skips last','\tbloopi #3, e\n\tinc $ac0\n\tifz\ne:\tincm $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','jump not taken last','\tbloopi #3, e\n\tinc $ac0\n\tjz fin\ne equ x-1\nx:\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','jump taken last , out','\tbloopi #3, e\n\tinc $ac0\n\tjnz o\ne equ x-1\nx:\n\tincm $ac0\no:\n'+S%'ac0.l'+S%'ac0.m'+S%'st2'+S%'st3'+S%'st0',n=6)
T('loop','call last','\tbloopi #3, e\n\tinc $ac0\n\tcall s\ne equ x-1\nx:\n\tjmp o\ns:\tincm $ac0\n\tret\no:\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','bloop reg 0x8000 count','\tlri $ac1.m, #0x8001\n\tbloop $ac1.m, e\n\tnop\ne:\tinc $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','bloop 40b sat','\tset40\n\tlri $ac1.m, #0x0100\n\tlri $ac1.h, #0x01\n\tbloop $ac1.m, e\n\tnop\ne:\tinc $ac0\n\tset16\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','loop reg','\tlri $ax0.l, #300\n\tloop $ax0.l\n\tinc $ac0\n'+S%'ac0.l'+S%'ac0.m',n=3)
T('loop','jump into last, no loop','\tjmp e\ne:\tinc $ac0\n'+S%'ac0.l',n=2)
T('loop','end word read st3 inside','\tbloopi #3, e\n\tlri $ac1.m, #0\ne:\tsrri @$ar0, $st3\n',n=5,)
S='\tsrri @$ar0, $%s\n'
CN='\n'.join('\tlr $ac1.m, @0x%04X\n\tsrri @$ar0, $ac1.m'%(0xFF0+i) for i in range(1,8))+'\n\tlr $ac1.m, @0x0FE1\n\tsrri @$ar0, $ac1.m\n'
def push(r,n,b=0x7000): return ''.join('\tlri $%s, #0x%04X\n'%(r,b+i) for i in range(1,n+1))
for n in(1,2,3): T('st','st2 push %d pop'%n,push('st2',n)+'\tnop\n'+(S%'st2')*3+S%'sr'+CN,n=14)
T('st','st2 , st3 push 1','\tlri $st3, #5\n\tlri $st2, #0x7001\n\tnop\n'+S%'st2'+S%'st3'+S%'st2',n=5)
for r,n in(('st1',3),('st1',4),('st1',5),('st3',4),('st3',5),('st2',4),('st2',5),('st0',7),('st0',8),('st0',9)): T('st','%s push %d , exceptions'%(r,n),push(r,n)+'\tnop\n\tnop\n\tnop\n\tnop\n'+CN+S%r,n=9)
for r in('st1','st3','st0'): T('st','%s pop empty'%r,S%r+'\tnop\n\tnop\n\tnop\n'+CN,n=10)
T('st','count 0FF1 , ie set','\tsbset #9\n'+push('st1',6)+'\tnop\n\tnop\n'+CN,n=9)
D=S%'ac0.l'+S%'ac0.m'
T('lp2','1 instruction block','\tbloopi #3, e\ne:\tinc $ac0\n\tnop\n\tnop\n'+D+S%'st3'+S%'st0',n=4)
T('lp2','1 , 2 word instruction','\tbloopi #3, e\n\taddi $ac0, #0x10\ne equ x-1\nx:\n\tnop\n\tnop\n'+D+S%'st3',n=4)
T('lp2','2 instructions , bloopi 1','\tbloopi #1, e\n\tinc $ac0\ne:\tincm $ac0\n'+D+S%'st3',n=4)
T('lp2','2 back to back','\tbloopi #2, e\n\tinc $ac0\ne:\tincm $ac0\n\tbloopi #3, f\n\tinc $ac0\nf:\tincm $ac0\n'+D+S%'st3',n=4)
T('lp2','loopi 0 last','\tbloopi #3, e\n\tinc $ac0\ne:\tloopi #0\n\tincm $ac0\n\tnop\n'+D+S%'st3',n=4)
T('lp2','if last , true','\tbloopi #3, e\n\tinc $ac0\ne:\tifnz\n\tincm $ac0\n\tnop\n'+D+S%'st3',n=4)
T('lp2','if last , false','\tbloopi #3, e\n\tinc $ac0\ne:\tifz\n\tincm $ac0\n\tnop\n'+D+S%'st3',n=4)
T('lp2','if skips 1st word of 2','\tbloopi #3, e\n\tinc $ac0\n\tifz\n\tlri $ax0.l, #0x7600\ne equ x-1\nx:\n'+D+S%'st3',n=4)
T('lp2','if skips past the end','\tbloopi #3, e\n\tinc $ac0\ne:\tifz\n\tnop\n\tincm $ac0\n'+D+S%'st3',n=4)
T('lp2','nested , inner of 2','\tbloopi #3, e\n\tinc $ac0\n\tbloopi #4, f\n\tnop\nf:\tincm $ac0\ne:\tnop\n'+D,n=3)
T('lp2','inner end , outer end next','\tbloopi #3, e\n\tbloopi #4, f\n\tnop\nf:\tincm $ac0\ne:\tinc $ac0\n'+D,n=3)
T('lp2','loop in a last , same end','\tbloopi #3, e\n\tinc $ac0\n\tbloopi #0, f\n\tnop\nf:\tnop\ne:\tincm $ac0\n'+D,n=3)
T('lp2','loopi 0x23 loopi','\tloopi #5\n\tloopi #3\n\tinc $ac0\n'+D,n=2)
T('lp2','bloop from st','\tlri $st3, #3\n\tbloop $st3, e\n\tnop\ne:\tinc $ac0\n'+D,n=2)
T('lp2','ret last word','\tbloopi #3, e\n\tinc $ac0\n\tcall s\n\tnop\ne:\tnop\n\tjmp o\ns:\tincm $ac0\n\tret\no:\n'+D,n=2)
T('exc','stovf , sbset ie late','\tlri $sr, #0\n'+push('st1',5)+'\tinc $ac0\n\tinc $ac0\n\tinc $ac0\n'+S%'ac0.l'+CN,n=10)
def P(s): return s
# interrupts from the cpu : post waits for a mail , sets PIINT
WM='\tlri $ac0.m, #0x8D11\n\tcall putmail\n\tlri $ax1.l, #0x4000\n\tloop $ax1.l\n\tnop\n'
I=[(dsp.WAIT,0),(dsp.CSR,2),(dsp.R16,0xA)]
for sr in(0,0x200,0x800,0xA00): T('int','piint , sr %04X'%sr,'\tlri $sr, #0x%04X\n'%sr+WM+S%'sr'+CN,n=9,script=I)
T('int','piint while off , then on',WM+'\tlri $sr, #0x0A00\n\tinc $ac0\n\tinc $ac0\n'+CN,n=9,script=I)
#not measured yet : the games' ucodes set bits 8 and 12 too
for sr in(0x1800,0x1A00,0x1B00): T('int','piint , sr %04X'%sr,'\tlri $sr, #0x%04X\n'%sr+WM+S%'sr'+CN,n=9,script=I)
T('int','piint , ie off by handler?','\tlri $sr, #0x0A00\n'+WM+'\tnop\n'+S%'sr'+'\tlr $ac1.m, @0x0FE1\n'+S%'ac1.m',n=3,script=I)
#accelerator addresses , in units
def A(sa,ea,ca,fmt,**k):
	r='\tsi @FORMAT, #0x%04X\n'%fmt
	for n,v in(('ACSA',sa),('ACEA',ea),('ACCA',ca)): r+='\tsi @%sH, #0x%04X\n\tsi @%sL, #0x%04X\n'%(n,v>>16,n,v&0xFFFF)
	for n,v in k.items(): r+='\tsi @%s, #0x%04X\n'%(n,v)
	return r
RD='\tlr $ac1.m, @%s\n\tsrri @$ar0, $ac1.m\n'
CA=RD%'ACCAH'+RD%'ACCAL'
r=random.Random(5)
AR=bytes(r.getrandbits(8) for _ in range(0x1F0))
B=0x700000

Q=RD%'ACDRAW'
def raw(sz,sa,ea,ca,n): return A(sa,ea,ca,sz)+Q*n+CA
b=(B*2,B,B//2)
for z in(2,1,0):
	T('raw','raw size %d'%z,raw(z,b[z],b[z]+0xFF,b[z],12),n=16,aram=AR)
	T('raw','raw size %d at 5'%z,raw(z,b[z],b[z]+0xFF,b[z]+5,12),n=16,aram=AR)
	T('raw','raw size %d , 8 long'%z,raw(z,b[z]+2,b[z]+9,b[z]+4,14)+'\tnop\n\tnop\n'+CN,n=26,aram=AR)
	T('raw','raw size %d , w/ nops'%z,A(b[z],b[z]+0xFF,b[z],z)+(Q+'\tnop\n'*8)*12+CA,n=16,aram=AR)
T('raw','start past end',raw(2,b[2]+8,b[2]+4,b[2]+6,6),n=9,aram=AR)
T('raw','cur past end',raw(2,b[2],b[2]+4,b[2]+6,6),n=9,aram=AR)
DS=RD%'ACDSAMP'
AR=bytes(r.getrandbits(8) if i%8 else (r.randrange(8)<<4|r.randrange(0,12)) for i in range(0x1F0))
co=[(0,0),(0x0400,0),(0x0700,0xFD00),(0x0800,0x0123),(0xF800,0x0200),(0x0F00,0xF900),(0x0321,0xFCBA),(0x7FFF,0x8000)]
CO=''.join('\tsi @0x%04X, #0x%04X\n'%(0xFFA0+2*i+j,c[j]) for i,c in enumerate(co) for j in(0,1))
def smp(f,sa,ea,ca,n,**k):
	z=f&3; k.setdefault('GAIN',0x0800);k.setdefault('PSCALE',0);k.setdefault('YN1',0);k.setdefault('YN2',0);k.setdefault('ACIN',0)
	return CO+A(sa,ea,ca,f,**k)+DS*n+CA+RD%'PSCALE'+RD%'YN1'+RD%'YN2'+RD%'GAIN'
N=B*2
T('adpcm','adpcm',smp(0,N,N+0x1FF,N+2,30,PSCALE=AR[0]),n=36,aram=AR)
T('adpcm','adpcm hist',smp(0,N,N+0x1FF,N+0x15,30,PSCALE=0x35,YN1=0x1234,YN2=0xF123),n=36,aram=AR)
T('adpcm','adpcm from header',smp(0,N,N+0x1FF,N+0x10,18,PSCALE=0x11),n=24,aram=AR)
T('adpcm','adpcm gain bits 1',smp(0x10,N,N+0x1FF,N+2,16,PSCALE=0x14),n=22,aram=AR)
T('adpcm','adpcm gain bits 2',smp(0x20,N,N+0x1FF,N+2,16,PSCALE=0x14),n=22,aram=AR)
T('adpcm','adpcm scales 12-15',smp(0,N,N+0x1FF,N+2,8,PSCALE=0x1D),n=14,aram=AR)
T('adpcm','end',smp(0,N+0x12,N+0x1A,N+0x16,10,PSCALE=0x03)+'\tnop\n'*3+CN,n=26,aram=AR)
T('adpcm','end at 0xF',smp(0,N+0x12,N+0x1F,N+0x1C,10,PSCALE=0x03),n=16,aram=AR)
T('adpcm','end at header+1',smp(0,N+0x12,N+0x21,N+0x1C,10,PSCALE=0x03),n=16,aram=AR)
T('adpcm','end , yn2 , on',smp(0,N+0x12,N+0x1A,N+0x18,5,PSCALE=0x03)+'\tsi @PSCALE, #0x14\n\tsi @YN2, #0x100\n'+DS*5+CA,n=20,aram=AR)
for f in(0xA,0x1A,0x2A,0x3A): T('pcm','pcm16 f %02X'%f,smp(f,B//2,B//2+0xFF,B//2,12),n=18,aram=AR)
for f in(0x9,0x19,0x29): T('pcm','pcm8 f %02X'%f,smp(f,B,B+0xFF,B,12),n=18,aram=AR)
for f in(0x8,0x18): T('pcm','pcm4 f %02X'%f,smp(f,N,N+0xFF,N,20),n=26,aram=AR)
T('pcm','pcm16 filter',smp(0xA,B//2,B//2+0xFF,B//2,12,PSCALE=0x30,GAIN=0x0400,YN1=0x1000),n=18,aram=AR)
T('pcm','pcm16 filter , g1',smp(0x1A,B//2,B//2+0xFF,B//2,12,PSCALE=0x25,GAIN=1),n=18,aram=AR)
T('pcm','pcm8 filter , g1',smp(0x19,B,B+0xFF,B,12,PSCALE=0x15,GAIN=0x0100),n=18,aram=AR)
T('pcm','pcm16 filter , g2',smp(0x2A,B//2,B//2+0xFF,B//2,12,PSCALE=0x35,GAIN=0x7FFF),n=18,aram=AR)
T('pcm','pcm16 neg gain',smp(0xA,B//2,B//2+0xFF,B//2,12,PSCALE=0,GAIN=0xF800),n=18,aram=AR)
T('pcm','pcm16 end',smp(0xA,B//2,B//2+4,B//2+2,8)+'\tnop\n'*3+CN,n=22,aram=AR)
for f in(0x4,0x6,0xC,0xE,0x1E): T('pcm','acin f %02X'%f,smp(f,B//2,B//2+4,B//2+2,6,ACIN=0x1234,GAIN=0x800),n=12,aram=AR)
T('pcm','size 3 dec',smp(0xB,B//2,B//2+0xFF,B//2,6),n=12,aram=AR)
def I_(sr,c): return '\tlri $sr, #0x%04X\n'%sr+c+'\tnop\n'*4+'\tlri $sr, #0\n'
for sr in(0,0x200,0x800,0xA00):
	T('ax','sample end , sr %X'%sr,I_(sr,smp(2|8,B//2,B//2+4,B//2+2,5))+CN,n=20,aram=AR)
	T('ax','raw read end , sr %X'%sr,I_(sr,A(B//2,B//2+4,B//2+3,2)+Q*4)+CN,n=14,aram=AR) if 0 else T('ax','raw read end , sr %X'%sr,I_(sr,A(B//2,B//2+4,B//2+3,2)+(RD%'ACDRAW')*4)+CN,n=14,aram=AR)
T('ax','raw read end then on',A(B//2,B//2+4,B//2+3,2)+(RD%'ACDRAW')*4+I_(0x200,'')+CN,n=14,aram=AR)
T('ax','raw write end',I_(0x200,A(B//2+0x80,B//2+0x81,(B//2+0x80)|0x80000000,2)+'\tsi @ACDRAW, #0x1111\n'*3)+CA+CN,n=14,aram=AR)
T('ax','header at the end',I_(0x200,smp(0,N+0x12,N+0x21,N+0x1C,6,PSCALE=0x03))+CN,n=20,aram=AR)
T('ax','header after wrap',smp(0,N+0x10,N+0x1A,N+0x18,3,PSCALE=0x03)+'\tsi @YN2, #0\n'+DS*4+CA+RD%'PSCALE',n=24,aram=AR)
T('ax','end at frame end',smp(0,N+0x10,N+0x1F,N+0x1D,3,PSCALE=0x03)+'\tsi @YN2, #0\n'+DS*4+CA+RD%'PSCALE',n=24,aram=AR)
T('ax','acin writes',smp(0xE,B//2,B//2+0xF,B//2+2,3,ACIN=0x1234,GAIN=0x800)+('\tsi @ACIN, #0x222\n'+DS)*3+CA,n=20,aram=AR)
T('ax','acin 6 writes',smp(0x6,B//2,B//2+0xF,B//2+2,3,ACIN=0x1234,GAIN=0x800)+('\tsi @ACIN, #0x222\n'+DS)*3+CA,n=20,aram=AR)
T('ax','raw then sample',smp(0xA,B//2,B//2+0xFF,B//2,2)+RD%'ACDRAW'+DS*2+CA,n=20,aram=AR)
T('ax','acca masks','\tsi @ACSAH, #0xFFFF\n\tsi @ACSAL, #0xFFFF\n\tsi @ACEAH, #0xFFFF\n\tsi @ACEAL, #0xFFFF\n\tsi @ACCAH, #0x7FFF\n\tsi @ACCAL, #0xFFFF\n'+''.join(RD%q for q in('ACSAH','ACSAL','ACEAH','ACEAL'))+CA,n=6)
T('ax','ifx masks',''.join('\tsi @0x%04X, #0xFFFF\n'%(0xFF00|q)+'\tlr $ac1.m, @0x%04X\n\tsrri @$ar0, $ac1.m\n'%(0xFF00|q) for q in(0xA0,0xAF,0xCD,0xCE,0xCF,0xD1,0xD2,0xDA,0xDB,0xDC,0xDE,0xDF,0xEF)),n=14)

#mailboxes , memories over a reset
T('mail','dmb written twice','\tsi @DMBH, #0x8111\n\tsi @DMBL, #0x2222\n\tsi @DMBH, #0x8333\n\tsi @DMBL, #0x4444\n'+RD%'DMBH'+RD%'DMBL',n=3,script=[(dsp.DELAY,2000),(dsp.R32,0xCC005004),(dsp.DELAY,1)],post=lambda s:'%08X'%s[1][0])
T('mail','dmb hi alone','\tsi @DMBH, #0x8111\n'+RD%'DMBH'+'\tsi @DMBH, #0x0111\n'+RD%'DMBH'+'\tlri $ac0.m, #0x0123\n',n=3)
T('mail','cmb hi , lo read twice','\tlri $ac0.m, #0x8D11\n\tcall putmail\nw:\tlr $ac1.m, @CMBH\n\tandcf $ac1.m, #0x8000\n\tjlnz w\n\tsrri @$ar0, $ac1.m\n'+RD%'CMBH'+RD%'CMBL'+RD%'CMBH'+RD%'CMBL',n=6,script=[(dsp.WAIT,0),(dsp.SEND,0xABCD1234)])
T('mail','dirq reads','\tsi @DIRQ, #1\n'+RD%'DIRQ'+'\tsi @DIRQ, #0\n'+RD%'DIRQ',n=3)
T('mem','dram over a reset 1','\tlri $ac0.m, #0x5A5A\n\tsr @0x0C00, $ac0.m\n',n=2)
T('mem','dram over a reset 2','\tlr $ac1.m, @0x0C00\n\tsrri @$ar0, $ac1.m\n',n=2)

M='\tlri $ac0.m, #0x8D%02X\n\tclr $ac1\n\tcall putmail\n'
def tm(name,body,n=0x4000,per=1,pre=''):
	# mails around n turns ; TB ticks*2 = dsp cycles (81/40.5 , 121.5/60.75)
	c=pre+M%1+'\tlri $ax1.h, #%d\n\tbloop $ax1.h, tl-1\n'%n+body+'\ntl:\n'+M%2
	T('time',name,c,n=0,aram=AR if 'ACDSAMP' in body or 'ACDRAW' in body else None,script=[(dsp.WAIT,0),(dsp.WAIT,0)],post=lambda s:'%.2f cycles a turn'%(((s[1][1]-s[0][1])&0xffffffff)*2/n))
tm('4 nop','\tnop\n'*4); tm('8 nop','\tnop\n'*8)
tm('4 nop 4 mul','\tnop\n'*4+'\tmul $ax0.l, $ax0.h\n'*4)
tm('+4 lri','\tnop\n'*4+'\tlri $ax0.l, #1\n'*4)
tm('+4 addi','\tnop\n'*4+'\taddi $ac0, #1\n'*4)
tm('+4 lr dram','\tnop\n'*4+'\tlr $ax0.l, @0x900\n'*4)
tm('+4 sr dram','\tnop\n'*4+'\tsr @0x900, $ax0.l\n'*4)
tm('+4 lrr','\tnop\n'*4+'\tlrr $ax0.l, @$ar0\n'*4)
tm('+4 srr','\tnop\n'*4+'\tsrr @$ar0, $ax0.l\n'*4)
tm('+4 lrs ifx','\tnop\n'*4+'\tlrs $ax0.l, @DSCR\n'*4)
tm('+4 mrr','\tnop\n'*4+'\tmrr $ax0.l, $ax1.l\n'*4)
F4='\tnop\n'*4
tm('call ret inc',F4+'\tcall xs\n\tnop\n\tnop\n',pre='\tjmp xo\nxs:\tinc $ac1\n\tret\nxo:\n')
tm('call nop nop ret',F4+'\tcall xs\n\tnop\n\tnop\n',pre='\tjmp xo\nxs:\tnop\n\tnop\n\tret\nxo:\n')
tm('2 call nop nop ret',F4+'\tcall xs\n\tnop\n\tcall xs\n\tnop\n\tnop\n',pre='\tjmp xo\nxs:\tnop\n\tnop\n\tret\nxo:\n')
tm('retz not taken x4',F4+'\ttstaxh $ax1.h\n'+'\tretz\n'*4+'\tnop\n')
tm('callz not taken x4',F4+'\ttstaxh $ax1.h\n'+'\tcallz fin\n'*4+'\tnop\n')
tm('jrz not taken x4',F4+'\ttstaxh $ax1.h\n'+'\tjrz $ar0\n'*4+'\tnop\n')
tm('jnz taken x4',F4+'\ttstaxh $ax1.h\n'+''.join('\tjnz j%d\nj%d:\n'%(i,i) for i in range(4))+'\tnop\n')
tm('jmpr x2',F4+'\tlri $ar1, #j1\n\tjmpr $ar1\nj1:\tnop\n\tnop\n')
tm('ifnz taken x4',F4+'\ttstaxh $ax1.h\n'+'\tifnz\n\tnop\n'*4+'\tnop\n')
tm("mul 'ld x4 other banks",F4+"\tmul'ld $ax0.l, $ax0.h : $ax0.h, $ax1.h, @$ar1\n"*4,pre='\tlri $wr1, #7\n\tlri $wr3, #7\n\tlri $ar1, #0x100\n\tlri $ar3, #0x808\n')
tm("mul 'ld x4 same bank",F4+"\tmul'ld $ax0.l, $ax0.h : $ax0.h, $ax1.h, @$ar1\n"*4,pre='\tlri $wr1, #7\n\tlri $wr3, #7\n\tlri $ar1, #0x900\n\tlri $ar3, #0x808\n')
tm("mul 'ls x4 same bank",F4+"\tmul'ls $ax0.l, $ax0.h : $ax0.h, $ac0.m\n"*4,pre='\tlri $wr0, #7\n\tlri $wr3, #7\n\tlri $ar0, #0x908\n\tlri $ar3, #0x808\n')
tm("ilrr x1",F4+'\tilrr $ac0.m, @$ar1\n')
tm("lrri coef x4",F4+'\tlrr $ax0.l, @$ar1\n'*4,pre='\tlri $ar1, #0x1000\n')
tm("bloopi 0",F4+'\tbloopi #0, q\n\tnop\nq:\tnop\n\tnop\n')
tm("bloopi 2",F4+'\tbloopi #2, q\n\tnop\nq:\tnop\n\tnop\n')
tm("loopi 0",F4+'\tloopi #0\n\tnop\n\tnop\n')
tm("rti",F4+'\tlri $st0, #q1\n\tlri $st1, #0\n\trti\nq1:\tnop\n\tnop\n')
for g in(0,1,2,3,4,6): tm('ACDSAMP + %d nop'%g,F4+('\tlr $ax0.l, @ACDSAMP\n'+'\tnop\n'*g)*4,pre=A(B//2,0x7000000,B//2,0xA,YN2=0))
for g in(0,1,2,4): tm('ACDRAW lrs + %d nop'%g,F4+('\tlrs $ax0.l, @ACDRAW\n'+'\tnop\n'*g)*4,pre=A(B//2,0x7000000,B//2,2))
for z in(4,32,64,128,256,1024,2048):
	for c in(0,1):
		d='\tsi @DSMAH, #0x0070\n\tsi @DSMAL, #0x1000\n\tsi @DSPA, #0x0800\n\tsi @DSCR, #%d\n\tsi @DSBL, #%d\nw:\tlr $ac1.m, @DSCR\n\tandf $ac1.m, #4\n\tjlnz w\n\tnop\n'%(c,z)
		tm('dma %s %d'%('to  ' if c==0 else 'from',z),d,n=0x400)

#what the core knowingly does otherwise (docs/hw/DSP.md)
OTHER = {"dirq reads", "dram over a reset 2", "registers at entry", "bloopi 3 , end=1st of 2w", "end word read st3 inside", "loopi 0 last", "if last , false", "if skips past the end",
	"bloop from st", "st1 pop empty", "st0 pop empty", "raw write end", "acca masks", "ifx masks", "size 3 dec", "piint , sr 0800", "piint , sr 0A00",
	"piint while off , then on", "piint , ie off by handler?", "retz not taken x4", "jrz not taken x4", "count 0FF1 , ie set"}

#the accelerator group hung a wii's accelerator once (all ACDSAMP reads after it , till a power cycle) : run it last
def results(t, g):
	for name, code, k in G[g]:
		k = dict(k)
		post = k.pop("post", None)
		r, s = prog(t, code, **k)
		yield name, (post(s) if post else " ".join(r))

def main(a):
	global EMU
	if a[0] == "--check":
		EMU = True
		want = {}
		for l in open(dsp.HERE + "/dsp_prog.txt"):
			g, name, v = l.rstrip("\n").split("\t")
			want[g, name] = v
		bad = n = none = other = 0
		for g in G:
			for name, v in results(dsp.target(a[1:]), g):
				w = want.get((g, name))
				n += 1
				if w is None:
					none += 1
					continue
				ok = v == w
				if g == "time" and w:
					x, y = float(v.split()[0]), float(w.split()[0])
					ok = abs(x - y) < max(0.6, 0.25 * y)
				if not ok and name in OTHER:
					other += 1
				elif not ok:
					bad += 1
					print("%s %s\n  got  %s\n  want %s" % (g, name, v, w))
		print("dsp_prog: %d programs , %d wrong , %d known to differ , %d w/o a wii's answer" % (n, bad, other, none))
		return bad != 0
	EMU = len(a) > 1
	for g in (list(G) if a[0] == "all" else [a[0]]):
		for name, v in results(dsp.target(a[1:]), g):
			print("%s\t%s\t%s" % (g, name, v), flush=True)

if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
