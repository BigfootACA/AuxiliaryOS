/* SPDX-License-Identifier: LGPL-3.0-or-later */

OUTPUT_FORMAT("elf64-littleaarch64")
OUTPUT_ARCH(aarch64)
ENTRY(efi_retained_image_start)

PHDRS{
	text PT_LOAD FLAGS(5);
	data PT_LOAD FLAGS(6);
}

SECTIONS{
	. = 0;
	.text : {
		KEEP(*(.text.retained))
		*(.text .text.*)
		*(.rodata .rodata.*)
	} :text
	__efi_retained_image_code_size = ALIGN(., 4096);
	. = __efi_retained_image_code_size;
	.retained_data : { KEEP(*(.retained.data)) } :data
	__efi_retained_image_size = .;
	.data : { *(.data .data.* .got .got.*) } :data
	.bss : { *(.bss .bss.* COMMON) } :data
	ASSERT(SIZEOF(.data)==0,"retained services must receive mutable state explicitly")
	ASSERT(SIZEOF(.bss)==0,"retained services cannot depend on implicit global state")
	ASSERT(__efi_retained_image_code_size<=65536,"retained runtime code exceeds its allocation")
	ASSERT(__efi_retained_image_size<=65536,"retained runtime image exceeds its allocation")
	ASSERT(SIZEOF(.retained_data)==4096,"retained dispatch data must occupy one page")
	ASSERT(efi_retained_code_vectors_page - efi_retained_image_start == 0x1000,"retained vector page must stay at EFI_RETAINED_CODE_VECTORS_OFFSET")
	/DISCARD/ : { *(.note.* .comment .eh_frame .eh_frame_hdr .gnu.hash .hash) }
}
