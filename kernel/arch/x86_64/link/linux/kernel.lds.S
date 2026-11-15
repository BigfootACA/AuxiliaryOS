/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
OUTPUT_ARCH(i386:x86-64)
ENTRY(efi_post_entry)
SECTIONS {
	. = VIRT_KERNEL_START;
	_kernel_start = .;
	.setup.head : {
		_setuphead_start = .;
		x86_efi_head = .;
		BYTE(0x4d); BYTE(0x5a);
		. += 58;
		LONG(0x40);
		LONG(0x4550); SHORT(0x8664); SHORT(1);
		LONG(0); LONG(0); LONG(0);
		SHORT(0xa0); SHORT(0x206);
		SHORT(0x20b); BYTE(0); BYTE(0);
		LONG(_pe_code_size); LONG(0); LONG(0);
		LONG(efi_post_entry - x86_efi_head);
		LONG(0x1000);
		QUAD(0x0000000140000000);
		LONG(0x1000); LONG(0x200);
		SHORT(0); SHORT(0); SHORT(0); SHORT(1); SHORT(0); SHORT(0);
		LONG(0);
		LONG(kernel_size);
		LONG(0x1000);
		LONG(0);
		SHORT(10); SHORT(0);
		QUAD(0); QUAD(0); QUAD(0); QUAD(0);
		LONG(0); LONG(6);
		. += 48;
		BYTE(0x2e); BYTE(0x6b); BYTE(0x65); BYTE(0x72);
		BYTE(0x6e); BYTE(0x65); BYTE(0x6c); BYTE(0);
		LONG(kernel_size - 0x1000);
		LONG(0x1000);
		LONG(_pe_code_size);
		LONG(0x1000);
		LONG(0); LONG(0);
		SHORT(0); SHORT(0);
		LONG(0xe0000060);
		_setuphead_end = .;
	}
	. = ALIGN(0x1000);
	DECL_SECTION_NORMAL_ALIGN(.setup.data,setupdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.code,setupcode,0x1000)
	DECL_SECTION_ALIGN(.text,text,0x1000,KEEP(*(.text .text.*)))
	DECL_SECTION_ALIGN(.rodata,rodata,0x1000,
		KEEP(*(.rodata .rodata.*))
		. = ALIGN(0x1000); _security_ro_start = .;
		KEEP(*(.data.security_ro))
		. = ALIGN(0x1000); _security_ro_end = .;
	)
	DECL_SECTION_ALIGN(.dyndbg,dyndbg,8,KEEP(*(.dyndbg)))
	DECL_SECTION_ALIGN(.data,data,0x1000,KEEP(*(.data .data.*)))
	DECL_SECTION_NORMAL_ALIGN(.init.data,initdata,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.mmu.data,mmudata,0x1000)
	DECL_SECTION_ALIGN(.bss,bss,0x1000,KEEP(*(COMMON .bss .bss.*)))
	DECL_SECTION_NORMAL(.got,got)
	DECL_SECTION_ALIGN(.rela.dyn,reladyn,8,*(.rela .rela.*))
	DECL_SECTION_NORMAL_ALIGN(.setup.stack,setupstack,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.setup.heap,setupheap,0x1000)
	DECL_SECTION_NORMAL_ALIGN(.symbols,symbols,0x1000)
	.imagepad : { BYTE(0); . = ALIGN(0x1000); }
	_kernel_end = .;
	/DISCARD/ : { *(.comment .note .note.* .eh_frame .eh_frame_hdr) }
	DECL_EMPTY_SECTION(.plt,"plt must be empty",*(.plt .plt.* .iplt .igot .igot.plt))
}
DECL_SECTION_INFO(kernel);
DECL_SECTION_INFO(setuphead);
DECL_SECTION_INFO(setupdata);
DECL_SECTION_INFO(setupcode);
DECL_SECTION_INFO(text);
DECL_SECTION_INFO(rodata);
DECL_SECTION_INFO(dyndbg);
DECL_SECTION_INFO(data);
DECL_SECTION_INFO(initdata);
DECL_SECTION_INFO(mmudata);
DECL_SECTION_INFO(bss);
DECL_SECTION_INFO(got);
DECL_SECTION_INFO(reladyn);
DECL_SECTION_INFO(setupstack);
DECL_SECTION_INFO(setupheap);
DECL_SECTION_INFO(symbols);
_pe_code_size = (_symbols_end - _kernel_start - 0x1000) & ~0x1ff;
