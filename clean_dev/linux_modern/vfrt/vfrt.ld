/* vfrt image: KSEG0 view of physical 0x05000000 (see vfrt.h). */
OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS
{
	. = 0x85000000;
	.vectors : { KEEP(*(.vectors)) }
	.text : { *(.text .text.*) }
	.rodata : { *(.rodata .rodata.*) }
	. = ALIGN(16);
	.data : { *(.data .data.* .sdata .sdata.*) }
	. = ALIGN(16);
	_bss_start = .;
	.bss : { *(.bss .bss.* .sbss .sbss.* COMMON) }
	. = ALIGN(16);
	_bss_end = .;
	. = . + 0x4000;
	. = ALIGN(16);
	_stack_top = .;
	_image_end = .;
	/DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.comment) *(.pdr) *(.gnu.attributes) *(.mdebug*) }
}
