/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux ARM64 compatible boot head
 *
 */

#include<defines.h>
#include<pe.h>
#include<asm.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<efi/efi_status.h>

.section .setup.head,"a",@progbits
.globl linux_head
linux_head:
	ccmp x18, #0, #0xd, pl               // pe/coff magic
	b linux_post_entry                   // jump to entry
	.quad 0                              // text offset
	.quad kernel_end - linux_head        // image size
	/*
	 * Loaders may refuse an image that leaves the page size unspecified.
	 * This kernel uses fixed 4K pages, so declare them.
	 */
	.quad 0x2                            // flags: little endian, 4K pages
	.quad 0                              // reserved 2
	.quad 0                              // reserved 3
	.quad 0                              // reserved 4
	.ascii "ARM\x64"                     // linux kernel magic
	.long .Lpe_header - linux_head       // efi pe/coff offset

.Lpe_header:
	.long PE_MAGIC                   // pe magic
	.short PE_MACH_ARM64             // machine type
	.short .Lpe_section_cnt          // section count
	.long 0                          // timestamp
	.long 0                          // symbol table pointer
	.long 0                          // symbol count
	.short .Lpe_optional_header_size // optional header size
	.short \
		PE_FLAG_DEBUG_STRIPPED | \
		PE_FLAG_EXECUTABLE_IMAGE | \
		PE_FLAG_LINE_NUMS_STRIPPED

.set .Lpe_optional_header_size, .Lpe_optional_header_end - .Lpe_optional_header
.Lpe_optional_header:
	.short PE64_MAGIC                     // magic
	.byte 0x02                            // linker version major
	.byte 0x14                            // linker version minor
	.long text_size                       // code size
	.long data_size                       // initiailzed data size
	.long bss_size                        // uninitialized data size
	.long efi_post_entry - linux_head   // entry point address
	.long text_start - linux_head       // code base
	.quad 0                               // image base
	/*
	 * Section alignment has to be what the linker script actually did, and
	 * kernel.lds.S aligns every section to 0x1000. Claiming 0x10000 here
	 * also made SizeOfImage invalid, because the PE specification requires
	 * it to be a multiple of this. EDK2 loads the image in one piece and
	 * did not care, but a loader that placed sections individually would
	 * have scattered them.
	 */
	.long 0x1000                          // section alignment
	.long 0x200                           // file alignment
	.short 0                              // os version major
	.short 0                              // os version minor
	.short 1                              // image version major
	.short 0                              // image version minor
	.short 0                              // subsystem version major
	.short 0                              // subsystem version minor
	.long 0                               // win32 version value
	.long kernel_size                     // image size
	.long .Lefi_header_end - linux_head // headers size
	.long 0                               // check sum
	.short PE_SUBSYS_EFI_APP              // subsystem
	.short 0                              // dll characteristics
	.quad 0                               // stack reserve size
	.quad 0                               // stack commit size
	.quad 0                               // heap reserve size
	.quad 0                               // heap commit size
	.long 0                               // loader flags
	.long (.Lpe_section_table - .) / 8    // rva counts sizes
	.quad 0                               // export table
	.quad 0                               // import table
	.quad 0                               // resource table
	.quad 0                               // exception table
	.quad 0                               // certification table
	.quad 0                               // base relocation table
.Lpe_optional_header_end:

#define PE_SECTION(_name,_sect,_flags)\
	pe_sect_##_sect: \
	1:.ascii _name;2:                    /* section name */; \
	.iflt 8 - (2b - 1b); \
	.error "section name too long"; \
	.endif; \
	.ifgt 8 - (2b - 1b); \
	.zero 8 - (2b - 1b); \
	.endif; \
	.long _sect##_size                   /* virtual size */; \
	.long _sect##_start - linux_head   /* virtual address */; \
	.long _sect##_size                   /* raw data size */; \
	.long _sect##_start - linux_head   /* raw data pointer */; \
	.long 0                              /* relocations pointer */; \
	.long 0                              /* line numbers pointer */; \
	.short 0                             /* relocations count */; \
	.short 0                             /* line numbers count */; \
	.long _flags                         /* characteristics */; \

.set .Lpe_section_cnt, (.Lpe_section_table_end - .Lpe_section_table) / 40
.Lpe_section_table:
	PE_SECTION(".heap",    setupheap,  PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RWX|PE_SCN_HAVE_UNINIT_DATA)
	PE_SECTION(".stack",   setupstack, PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RWX|PE_SCN_HAVE_UNINIT_DATA)
	PE_SECTION(".data.s",  setupdata,  PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".text.s",  setupcode,  PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_ROX|PE_SCN_CNT_CODE)
	PE_SECTION(".text",    text,       PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_ROX|PE_SCN_CNT_CODE)
	PE_SECTION(".rodata",  rodata,     PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RO|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".dyndbg",  dyndbg,     PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".data",    data,       PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".symbols", symbols,    PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RO|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".i.data",  initdata,   PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".m.data",  mmudata,    PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_UNINIT_DATA)
	PE_SECTION(".bss",     bss,        PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_UNINIT_DATA)
	PE_SECTION(".got",     got,        PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RW|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".rel",     reldyn,     PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RO|PE_SCN_HAVE_INIT_DATA)
	PE_SECTION(".rela",    reladyn,    PE_SCN_ALIGN_4096BYTES|PE_SCN_MEM_RO|PE_SCN_HAVE_INIT_DATA)
.Lpe_section_table_end:

.Lefi_header_end:

.section .setup.code,"ax",@progbits
DECL_ASM_FUNC(linux_post_entry)

	// dtb ptr must not zero
	mov x20, #BOOT_STATUS_BAD_FDT
	cbz x0, boot_failed

	// dtb ptr must in physical address range
	ldr x7, =PHY_ADDR_MAX
	cmp x0, x7
	bge boot_failed

	/*
	 * The arm64 boot protocol only promises an 8-byte aligned dtb. ABL
	 * stacks the dtb under an initrd it aligns to 0x800, so a page-size
	 * check stopped the boot before any output whenever the initrd size
	 * moved the dtb off a page boundary. kernel_check_fdt() maps the
	 * enclosing pages, so any 8-byte aligned address works.
	 */
	tst x0, #7
	b.ne boot_failed

	// save dtb ptr
	adr x5, fdt_phy_address
	str x0, [x5]
	// arm64 boot protocol bounds the dtb at 2 MiB
	mov x5, #0x200000
	adr x6, fdt_phy_size
	str x5, [x6]

	// image must in physical address range
	mov x20, #BOOT_STATUS_BAD_KERNEL
	adr x6, linux_head
	cmp x6, x7
	bge boot_failed

	// image must align to page size
	ldr x7, =PAGE_SIZE-1
	and x5, x6, x7
	cbnz x5, boot_failed

	// save image ptr
	adr x5, image_phy_start
	str x6, [x5]

	// check el
	mov x20, #BOOT_STATUS_UNKNOWN_PRIV
	mrs x6, CurrentEL
	cmp x6, #AARCH64_EL1
	beq 3f
	cmp x6, #AARCH64_EL2
	beq 3f
	b boot_failed
3:	nop

	// save el
	adr x5, cpu_real_el
	str x6, [x5]

	b kernel_entry
END_ASM_FUNC(linux_post_entry)

DECL_ASM_FUNC(efi_post_entry)
	cbz x0, 1f
	cbz x1, 1f
	push4(x2,x3,x4,x5)

	// save image ptr
	adr x2, linux_head
	adr x3, image_phy_start
	str x2, [x3]

	// image must in physical address range
	ldr x5, =PHY_ADDR_MAX
	cmp x2, x5
	bge 2f

	// image must align to page size
	ldr x4, =PAGE_SIZE-1
	and x3, x2, x4
	cbnz x3, 2f

	// check el
	adr x2, cpu_real_el
	mrs x3, CurrentEL
	str x3, [x2]
	cmp x3, #AARCH64_EL1
	beq 3f
	cmp x3, #AARCH64_EL2
	beq 3f
	b 2f
3:	nop

	pop4(x2,x3,x4,x5)
	b efi_entry // should not return
1:	ldr x0, =EFI_INVALID_PARAMETER
	ret
2:	ldr x0, =EFI_LOAD_ERROR
	ret
END_ASM_FUNC(efi_post_entry)
