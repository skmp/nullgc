/* the dsp probe kernel (dspk.c) : one flat image , anything that isn't code is an error */
OUTPUT_FORMAT("elf32-powerpc")
OUTPUT_ARCH(powerpc:common)
ENTRY(dspk)
SECTIONS
{
	. = 0x80100000;
	.text : { KEEP(*(.init)) *(.text .text.*) *(.rodata .rodata.*) }
	.bad : { *(.data .data.* .bss .bss.* .sdata* .sbss* COMMON) }
	ASSERT(SIZEOF(.bad) == 0, "dspk : has data")
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.gnu.attributes) *(.PPC.EMB.apuinfo) }
}
