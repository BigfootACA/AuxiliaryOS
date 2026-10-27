/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
.section .rodata,"a",@progbits
.balign 16
.globl x86_ap_start,x86_ap_end
x86_ap_start:
.code16
	cli
	cld
	movw %cs,%ax
	movw %ax,%ds
	xorw %ax,%ax
	movw %ax,%ss
	movl %cr4,%eax
	andl $~((1<<7)|(1<<12)|(1<<16)|(1<<17)|(1<<18)),%eax
	orl $((1<<5)|(1<<9)|(1<<10)),%eax
	movl %eax,%cr4
	movl (x86_ap_root-x86_ap_start),%eax
	movl %eax,%cr3
	movl $0xc0000080,%ecx
	rdmsr
	orl $((1<<8)|(1<<11)),%eax
	wrmsr
	lgdtl (x86_ap_gdtr-x86_ap_start)
	movl %cr0,%eax
	andl $~((1<<2)|(1<<3)),%eax
	orl $0x80010023,%eax
	movl %eax,%cr0
	ljmpl *(x86_ap_far-x86_ap_start)
.code64
x86_ap_long:
	movw $16,%ax
	movw %ax,%ds
	movw %ax,%es
	movw %ax,%ss
	movl $1,%eax
	cpuid
	shrl $24,%ebx
	shlq $4,%rbx
	movq x86_ap_slots(%rip),%rax
	movq (%rax,%rbx),%rsp
	movq 8(%rax,%rbx),%rdi
	testq %rsp,%rsp
	jz 2f
	testq %rdi,%rdi
	jz 2f
	xorq %rbp,%rbp
	fninit
	movq x86_ap_entry(%rip),%rax
	jmp *%rax
2:
	cli
	hlt
	jmp 2b
.balign 8
.globl x86_ap_root,x86_ap_slots,x86_ap_entry,x86_ap_far,x86_ap_gdtr,x86_ap_gdt,x86_ap_long
x86_ap_root: .quad 0
x86_ap_slots: .quad 0
x86_ap_entry: .quad 0
x86_ap_far: .long 0
	.word 8
x86_ap_gdtr: .word 23
	.long 0
.balign 8
x86_ap_gdt:
	.quad 0,0x00af9a000000ffff,0x00cf92000000ffff
x86_ap_end:
.text
DECL_ASM_FUNC(x86_secondary_entry)
	call x86_secondary_setup
	movq %rax,%rdi
	call secondary_main
1:
	cli
	hlt
	jmp 1b
END_ASM_FUNC(x86_secondary_entry)
.section .note.GNU-stack,"",@progbits
