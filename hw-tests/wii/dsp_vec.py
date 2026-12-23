#one dsp instruction at a time , random registers , a wii (WII=ip) against nullgc's lle core :
#dsp_vec.py gen set.in | run set.in set.out [nullgc-exe] | cmp set.in a.out b.out [examples per instruction]
#tests/data/dsp_wii_ops.bin has a sample of such sets w/ the wii's results (tests/dsp_lle_test.cpp)
import random
import re
import struct
import sys

import dsp
R=dsp.REGS
def table():
	s=open(dsp.HERE + '/../../src/gc/dsp/dsp_isa.h').read()
	ops=[(m[0],int(m[1],16),int(m[2],16),int(m[3]),m[4]) for m in re.findall(r'X\((\w+), "[^"]*", (0x\w+), (0x\w+), (\d), "([^"]*)"\)',s)]
	ex=[(m[0],int(m[1],16),int(m[2],16)) for m in re.findall(r'X\((\w+), "[^"]*", (0x\w\w), (0x\w\w), "[^"]*"\)',s)]
	return ops,ex
OPS,EXT=table()
def opname(w):
	for n,o,m,_,_ in OPS:
		if w&m==o: break
	else: return 'BAD%04X'%w
	if w>=0x3000:
		x=w&(0x7F if w>>12==3 else 0xFF)
		for e,o2,m2 in EXT:
			if x&m2==o2: break
		if e!='NOP': n+="'"+e
	return n
E16=[0,1,2,0x7FFF,0x8000,0x8001,0xFFFF,0xFFFE,0x4000,0xC000,0x40,0x41,0x7F,0x3F,0x10,0x50,0x70]
def r16(r): return r.choice(E16) if r.random()<.45 else r.getrandbits(16)
def r8(r): return r.choice([0,0,1,0x7F,0x80,0xFF,0xFF]) if r.random()<.7 else r.getrandbits(8)
def state(r,srmask=0xE0FF):
	c=[0]*64
	for i in range(4):
		c[i]=0xE20+r.randrange(16); c[4+i]=r.randrange(-3,4)&0xFFFF; c[8+i]=0xFFFF
	for i in range(0x14,0x20): c[i]=r16(r)
	c[0x10]=r8(r);c[0x11]=r8(r);c[0x12]=0x0E;c[0x13]=r.getrandbits(16)&srmask;c[0x16]=r8(r)
	for i in range(16): c[0x20+i]=r.getrandbits(16)
	return c
SKIP={'HALT','LOOP','BLOOP','IFCC','JCC','CALLCC','RETCC','RTICC','LOOPI','BLOOPI','JRCC','CALLRCC','SI'}
BADREG={12,13,14,15}
def okreg(w,o):
	for m in re.finditer(r'r(\d+)',o):
		q=(w>>int(m[1]))&31
		if q in BADREG: return False
	return True
def gen(n,seed,filt=None):
	r=random.Random(seed); out=[]
	for name,o,m,words,opr in OPS:
		if name in SKIP or (filt and name not in filt): continue
		k=0
		while k<n:
			w=o|(r.getrandbits(16)&~m&0xFFFF)
			if o>=0x3000: w&=0xFF80 if o>>12==3 else 0xFF00     # no parallel half here
			if not okreg(w,opr): continue
			c=state(r)
			imm=r16(r)
			if 'M0' in opr: imm=0xE20+r.randrange(16)
			if 'c0' in opr: w=(w&0xFF00)|0x20+r.randrange(16)
			if name in('LRI','LR') and w&31==0x13: continue
			if name=='MRR' and (w>>5)&31==0x13: continue
			if name[:3]=='LRR' and w&31==0x13: continue
			if name[:4]=='ILRR':
				c[w&3]=0x200+r.randrange(8)
			if name[:3]=='SRR' or name=='SR' or name[:3]=='LRR':pass
			if name in('SBCLR','SBSET') and w&7 in(3,5): continue
			c[60]=w;c[61]=imm if words==2 else 0
			out.append(c);k+=1
	return out
def ext(n,seed,mains=None):
	r=random.Random(seed); out=[]
	for e,o,m in EXT[1:]:
		for k in range(n):
			x=o|(r.getrandbits(8)&~m&0xFF)
			name,mo,mm,_,_=r.choice([q for q in OPS if q[1]>=0x4000 or (q[1]>=0x3000 and x<0x80)] if not mains else [q for q in OPS if q[0] in mains])
			if mo>>12==3 and x>=0x80: continue
			w=mo|(r.getrandbits(16)&~mm&0xFF00)|x
			c=state(r);c[60]=w;out.append(c)
	return out
def save(f,cs): open(f,'wb').write(b''.join(struct.pack('>64H',*c) for c in cs))
def load(f):
	b=open(f,'rb').read(); return [struct.unpack_from('>64H',b,i) for i in range(0,len(b),128)]
def cmp(fi,a,b,show=3):
	I=load(fi);A=load(a);B=load(b);bad={};tot={};split=0
	for i,x,y in zip(I,A,B):
		n=opname(i[60]);tot[n]=tot.get(n,0)+1
		ps=lambda z:((((z[22]&255)<<32)+((z[21]+z[23])<<16)+z[20])&((1<<40)-1))
		if x[21:24]!=y[21:24] and ps(x)==ps(y): split+=1; y=y[:21]+x[21:24]+y[24:]
		if x[:48]!=y[:48]: bad.setdefault(n,[]).append((i,x,y))
	print('cases',len(I),'bad',sum(map(len,bad.values())),'product split differs',split)
	for n in bad:
		print('%-16s %d/%d'%(n,len(bad[n]),tot[n]))
		for i,x,y in bad[n][:show]:
			nm=lambda q:R[q] if q<32 else 'm%X'%(q-32)
			d=' '.join('%s %04X>%04X/%04X'%(nm(q),i[q],x[q],y[q]) for q in range(48) if x[q]!=y[q])
			acc=lambda z:'ac0 %02X%04X%04X ac1 %02X%04X%04X ax0 %04X%04X ax1 %04X%04X p %02X:%04X+%04X:%04X sr %04X'%(z[16]&255,z[30],z[28],z[17]&255,z[31],z[29],z[26],z[24],z[27],z[25],z[22]&255,z[21],z[23],z[20],z[19])
			print('   %04X %04X  in %s | in>a/b %s'%(i[60],i[61],acc(i),d))
if __name__=='__main__':
	a=sys.argv[1:]
	if a[0]=='gen': save(a[1],gen(40,1)+ext(60,3))
	elif a[0]=='run':
		t=dsp.target(a[3:]); save(a[2],[c for c in dsp.step(t,load(a[1]))])
	elif a[0]=='cmp': cmp(*a[1:4],show=int(a[4]) if len(a)>4 else 3)
