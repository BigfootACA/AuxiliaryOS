/* SPDX-License-Identifier: LGPL-3.0-or-later */

OUTPUT_FORMAT("elf64-littleaarch64")
OUTPUT_ARCH(aarch64)
ENTRY(efi_retained_image_start)

SECTIONS{
	. = 0;
	.text : {
		KEEP(*(.text.retained))
		*(.text .text.*)
		*(.rodata .rodata.*)
	}
	__efi_retained_image_size = .;
	.data : { *(.data .data.* .got .got.*) }
	.bss : { *(.bss .bss.* COMMON) }
	ASSERT(SIZEOF(.data)==0,"retained services must receive mutable state explicitly")
	ASSERT(SIZEOF(.bss)==0,"retained services cannot depend on implicit global state")
	ASSERT(__efi_retained_image_size<=65536,"retained runtime image exceeds its code allocation")
	/DISCARD/ : { *(.note.* .comment .eh_frame .eh_frame_hdr .gnu.hash .hash) }
}
