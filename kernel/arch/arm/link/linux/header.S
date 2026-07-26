/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux ARM compatible boot head
 *
 */

#include<asm.h>
#include<kernel/asm.h>

.section .setup.head,"a"
.Llinux_head:
	eor r5, r5, #0x4d000                 // pe/coff magic
	sub r6, pc, #0xC                     // calc image load base
	eor r5, r5, #0x4d000                 // undo magic opcode
	b .Llinux_post_entry                 // jump to entry
	.quad 0;.quad 0;.long 0              // padding
	.long 0x016f2818                     // magic 1
	.long kernel_start - .Llinux_head    // image start
	.long kernel_end - .Llinux_head      // image end
	.long 0x04030201                     // endianness flag
	.long 0x45454545                     // magic 2
	.long 0                              // additional data table
	.long .Lpe_header - .Llinux_head     // efi pe/coff offset

.Lpe_header:
	.long 0x4550                     // pe magic
	.short 0x01c0 /* MACH_THUMB */   // machine type
	.short .Lpe_section_cnt          // section count
	.long 0                          // timestamp
	.long 0                          // symbol table pointer
	.long 0                          // symbol count
	.short .Lpe_optional_header_size // optional header size
	.short 0x206                     // characteristics

.set .Lpe_optional_header_size, .Lpe_optional_header_end - .Lpe_optional_header
.Lpe_optional_header:
	.short 0x10b                          // magic
	.byte 0x02                            // linker version major
	.byte 0x14                            // linker version minor
	.long text_size                       // code size
	.long data_size                       // initiailzed data size
	.long bss_size                        // uninitialized data size
	.long .Lefi_post_entry - .Llinux_head // entry point address
	.long text_start - .Llinux_head       // code base
	.long data_start                      // data base
	.long 0                               // image base
	.long 0x1000                          // section alignment
	.long 0x200                           // file alignment
	.short 0                              // os version major
	.short 0                              // os version minor
	.short 0                              // image version major
	.short 1                              // image version minor
	.short 0                              // subsystem version major
	.short 0                              // subsystem version minor
	.long 0                               // win32 version value
	.long kernel_size                     // image size
	.long .Lefi_header_end - .Llinux_head // headers size
	.long 0                               // check sum
	.short 0x0a /* SUBSYS_EFI_APP */      // subsystem
	.short 0                              // dll characteristics
	.long 0                               // stack reserve size
	.long 0                               // stack commit size
	.long 0                               // heap reserve size
	.long 0                               // heap commit size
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
	.ascii _name                         /* section name */; \
	.long _sect##_size                   /* virtual size */; \
	.long _sect##_start - .Llinux_head   /* virtual address */; \
	.long _sect##_size                   /* raw data size */; \
	.long _sect##_start - .Llinux_head   /* raw data pointer */; \
	.long 0                              /* relocations pointer */; \
	.long 0                              /* line numbers pointer */; \
	.short 0                             /* relocations count */; \
	.short 0                             /* line numbers count */; \
	.long _flags                         /* characteristics */; \

.set .Lpe_section_cnt, (.Lpe_section_table_end - .Lpe_section_table) / 40
.Lpe_section_table:
	PE_SECTION(".heap\0\0\0",  setupheap,  0xE0D00080)
	PE_SECTION(".stack\0\0",   setupstack, 0xE0D00080)
	PE_SECTION(".s.data\0",    setupdata,  0xC0D00040)
	PE_SECTION(".s.code\0",    setupcode,  0x60D00020)
	PE_SECTION(".text\0\0\0",  text,       0x60D00020)
	PE_SECTION(".rodata\0",    rodata,     0x40D00040)
	PE_SECTION(".data\0\0\0",  data,       0xC0D00040)
	PE_SECTION(".dynsym\0",    dynsym,     0x40D00040)
	PE_SECTION(".dynstr\0",    dynstr,     0x40D00040)
	PE_SECTION(".i.data\0",    initdata,   0xC0D00040)
	PE_SECTION(".bss\0\0\0\0", bss,        0xC0D00080)
	PE_SECTION(".got\0\0\0\0", got,        0xC0D00040)
	PE_SECTION(".rela\0\0\0",  reladyn,    0x40D00040)
.Lpe_section_table_end:

.Lefi_header_end:

.section .setup.code,"ax"
.Llinux_post_entry:
	cmp r0, #0
	bne 0f
	cmp r2, #0
	beq 0f
	UNREL_ADDR(fdt_address,r7,r5)
	str r2, [r7]
	UNREL_ADDR(image_start,r7,r5)
	str r6, [r7]
	bl kernel_entry
0:      b cpu_freeze
	nop

.Lefi_post_entry:
	cmp r0, #0
	beq 1f
	cmp r1, #0
	beq 1f
	UNREL_ADDR(image_start,r7,r5)
	str r6, [r7]
	b efi_entry // should not return
1:	mov r0, #0x80000001 // efi load error
	bx lr
	nop
