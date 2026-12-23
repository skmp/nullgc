; a boot loader of ours for the tests of --dsp fpga (docs/fpga/DSP.md 10): the mails nullGC's own loader for --dsp lle takes
; (src/gc/dsp/dsp_lle.cpp rom_boot, docs/hw/DSP.md), 0x80F3xxxx then a value. dspasm boot.s boot.bin
	.org 0x8000
	set16
	lri $cr, #0xFF
start:
	lr $ac0.m, @0xFFFC
	andf $ac0.m, #0x8000
	jlnz start
	si @0xFFFC, #0x8071
	si @0xFFFD, #0xFEED
next:
	call get
	clr $ac1
	mrr $ac1.m, $ac0.l
	andi $ac1.m, #0x7FFF
	sr @0x0F00, $ac1.m
	call get
	clr $ac1
	lr $ac1.m, @0x0F00
	cmpi $ac1, #0x2001
	jz imm
	cmpi $ac1, #0x2002
	jz ilen
	cmpi $ac1, #0x4002
	jz iat
	cmpi $ac1, #0x3001
	jz dmm
	cmpi $ac1, #0x3002
	jz dlen
	cmpi $ac1, #0x4001
	jz dat
	cmpi $ac1, #0x5001
	jz go
	jmp next
imm:
	sr @0x0F01, $ac0.m
	sr @0x0F02, $ac0.l
	jmp next
ilen:
	sr @0x0F03, $ac0.l
	jmp next
iat:
	sr @0x0F04, $ac0.l
	jmp next
dmm:
	sr @0x0F05, $ac0.m
	sr @0x0F06, $ac0.l
	jmp next
dlen:
	sr @0x0F07, $ac0.l
	jmp next
dat:
	sr @0x0F08, $ac0.l
	jmp next
go:
	mrr $ar0, $ac0.l
	clr $ac1
	lr $ac1.m, @0x0F03
	tst $ac1
	jz data
	lr $ac0.m, @0x0F01
	sr @0xFFCE, $ac0.m
	lr $ac0.m, @0x0F02
	sr @0xFFCF, $ac0.m
	lr $ac0.m, @0x0F04
	sr @0xFFCD, $ac0.m
	si @0xFFC9, #2
	sr @0xFFCB, $ac1.m
	call dma
data:
	clr $ac1
	lr $ac1.m, @0x0F07
	tst $ac1
	jz run
	lr $ac0.m, @0x0F05
	sr @0xFFCE, $ac0.m
	lr $ac0.m, @0x0F06
	sr @0xFFCF, $ac0.m
	lr $ac0.m, @0x0F08
	sr @0xFFCD, $ac0.m
	si @0xFFC9, #0
	sr @0xFFCB, $ac1.m
	call dma
run:
	jmpr $ar0
dma:
	lr $ac0.m, @0xFFC9
	andf $ac0.m, #4
	jlnz dma
	ret
get:
	lr $ac0.m, @0xFFFE
	andcf $ac0.m, #0x8000
	jlnz get
	lr $ac0.l, @0xFFFF
	ret
