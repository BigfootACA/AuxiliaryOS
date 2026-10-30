/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
.section .setup.head,"a",@progbits
.globl x86_efi_head
x86_efi_head:
	.short 0x5a4d
	.zero 58
	.long .Lpe-x86_efi_head
.Lpe:
	.long 0x4550
	.short 0x8664
	.short 1
	.long 0,0,0
	.short .Loptional_end-.Loptional
	.short 0x206
.Loptional:
	.short 0x20b
	.byte 0,0
	.long _pe_code_size,0,0
	.long efi_post_entry-x86_efi_head
	.long 0x1000
	.quad 0x0000000140000000
	.long 0x1000,0x200
	.short 0,0,0,1,0,0
	.long 0
	.long kernel_size
	.long 0x1000
	.long 0
	.short 10,0
	.quad 0,0,0,0
	.long 0,6
	.quad 0,0,0,0,0,0
.Loptional_end:
	.ascii ".kernel\0"
	.long kernel_size-0x1000
	.long 0x1000
	.long _pe_code_size
	.long 0x1000
	.long 0,0
	.short 0,0
	.long 0xe0000060
.section .note.GNU-stack,"",@progbits
