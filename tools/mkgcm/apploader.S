#nullGC's apploader (MIT) : loads the disc's dol (the 0x420 header word) for the ipl / nullGC's boot runner
#loaded and run at 0x81200000 , position independent , no relocations
#  entry (r3 = &init , r4 = &main , r5 = &close) : the three function pointers
#  init (r3 = report) : resets the state
#  main (r3 = &dst , r4 = &len , r5 = &ofs) : 1 and a read request , 0 when done
#    0x420 (the dol's offset) , the dol header , bss cleared (like nullGC's dol loader , sdk dols list .sdata
#    inside it) , then the 18 sections : mkgcm.py lays each out w/ its disc offset = its address mod 32 , so a
#    read is 32 byte aligned at both ends (dst , len , ofs rounded down / up by addr & 31)
#  close () : icbi over the text sections , the dol's entry
#build : tools/mkgcm/build-apploader.sh (clang --target=powerpc-unknown-eabi , llvm-objcopy) -> apploader.bin
	.set VARS, 0x81201000#phase , section , dol offset
	.set BUF, 0x81202000#0x20 at disc 0x420 , then the dol header at +0x100
	.text
	.globl _start
_start:
	mflr 0
	bl 1f
1:	mflr 6
	mtlr 0
	addi 7, 6, init - 1b
	stw 7, 0(3)
	addi 7, 6, main - 1b
	stw 7, 0(4)
	addi 7, 6, close - 1b
	stw 7, 0(5)
	blr

init:
	lis 6, VARS@h
	ori 6, 6, VARS@l
	li 0, 0
	stw 0, 0(6)
	stw 0, 4(6)
	stw 0, 8(6)
	blr

main:
	lis 6, VARS@h
	ori 6, 6, VARS@l
	lis 8, BUF@h
	ori 8, 8, BUF@l
	lwz 7, 0(6)
	cmpwi 7, 0
	bne 1f
	#0 : the disc header's dol offset
	stw 8, 0(3)
	li 0, 0x20
	stw 0, 0(4)
	li 0, 0x420
	stw 0, 0(5)
	li 0, 1
	stw 0, 0(6)
	li 3, 1
	blr
1:	cmpwi 7, 1
	bne 2f
	#1 : the dol header
	lwz 9, 0(8)
	stw 9, 8(6)
	addi 0, 8, 0x100
	stw 0, 0(3)
	li 0, 0x100
	stw 0, 0(4)
	stw 9, 0(5)
	li 0, 2
	stw 0, 0(6)
	li 3, 1
	blr
2:	cmpwi 7, 2
	bne 5f
	#2 : bss cleared , flushed to memory before the dma reads
	addi 10, 8, 0x100
	lwz 11, 0xD8(10)
	lwz 12, 0xDC(10)
	cmpwi 12, 0
	beq 4f
	add 9, 11, 12
	mtctr 12
	addi 10, 11, -1
	li 0, 0
3:	stbu 0, 1(10)
	bdnz 3b
	rlwinm 11, 11, 0, 0, 26
3:	dcbf 0, 11
	addi 11, 11, 32
	cmplw 11, 9
	blt 3b
	sync
4:	li 0, 3
	stw 0, 0(6)
	#3 : the next section w/ a size
5:	lwz 9, 4(6)
	cmpwi 9, 18
	bge 6f
	addi 0, 9, 1
	stw 0, 4(6)
	slwi 10, 9, 2
	addi 11, 8, 0x100
	add 11, 11, 10
	lwz 12, 0x90(11)
	cmpwi 12, 0
	beq 5b
	lwz 0, 0(11)
	lwz 7, 0x48(11)
	rlwinm 10, 7, 0, 27, 31
	subf 7, 10, 7
	stw 7, 0(3)
	add 12, 12, 10
	stw 12, 0(4)
	lwz 9, 8(6)
	add 0, 0, 9
	subf 0, 10, 0
	stw 0, 0(5)
	li 3, 1
	blr
6:	li 3, 0
	blr

close:
	lis 8, BUF@h
	ori 8, 8, BUF@l
	addi 8, 8, 0x100
	li 9, 0
1:	slwi 10, 9, 2
	add 11, 8, 10
	lwz 12, 0x90(11)
	lwz 7, 0x48(11)
	cmpwi 12, 0
	beq 3f
	add 12, 7, 12
	rlwinm 7, 7, 0, 0, 26
2:	icbi 0, 7
	addi 7, 7, 32
	cmplw 7, 12
	blt 2b
3:	addi 9, 9, 1
	cmpwi 9, 7
	blt 1b
	sync
	isync
	lwz 3, 0xE0(8)
	blr
