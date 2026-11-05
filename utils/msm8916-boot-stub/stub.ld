OUTPUT_ARCH(aarch64)
ENTRY(_start)
SECTIONS
{
	. = STUB_LOAD_ADDR;
	.text : { *(.text.entry) *(.text*) }
	.rodata : { *(.rodata*) }
	.dtb : ALIGN(8) { *(.dtb) }
	.payload : ALIGN(8) { *(.payload) }
	.bss (NOLOAD) : ALIGN(4096) {
		*(.bss*)
		*(COMMON)
		. = ALIGN(4096);
		pgtable = .;
		. += 4096;
		. = ALIGN(16);
		. += STUB_STACK_SIZE;
		stack_top = .;
	}
	/DISCARD/ : { *(.comment) *(.note*) }
}
