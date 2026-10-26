ENTRY(_start)
PHDRS
{
	text PT_LOAD FLAGS(5);
	data PT_LOAD FLAGS(6);
}
SECTIONS
{
	. = 0x40010000;
	.text : { *(.text.start) *(.text*) } :text
	.rodata : { *(.rodata*) } :text
	.data : { *(.data*) } :data
	.bss : {
		__bss_start = .;
		*(.bss*) *(COMMON)
		__bss_end = .;
	} :data
}
