/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
#include<context.h>
.text
.altmacro
.macro vector n
.Lvector\n:
	.if !(\n==8||\n==10||\n==11||\n==12||\n==13||\n==14||\n==17||\n==21||\n==29||\n==30)
	pushq $0
	.endif
	pushq $\n
	jmp .Ltrap
.endm
.set n,0
.rept 256
	vector %n
	.set n,n+1
.endr
.pushsection .rodata
.globl x86_vectors
x86_vectors:
.macro vector_pointer n
	.quad .Lvector\n
.endm
.set n,0
.rept 256
	vector_pointer %n
	.set n,n+1
.endr
.popsection

DECL_ASM_FUNC(x86_syscall_entry)
	swapgs
	movq %rsp,%gs:8
	movq %gs:0,%rsp
	pushq $0x1b
	pushq %gs:8
	pushq %r11
	pushq $0x23
	pushq %rcx
	pushq $0
	pushq $0x80
	jmp .Lsave
END_ASM_FUNC(x86_syscall_entry)

.Ltrap:
	testb $3,24(%rsp)
	jz .Lsave
	swapgs
.Lsave:
	/* The C frame excludes one alignment word and seven hardware words. */
	subq $X86_TRAP_PREFIX,%rsp
	movq $2,0(%rsp)
	movq $X86_CONTEXT_SIZE,8(%rsp)
	movq %rbx,16(%rsp)
	movq %rbp,24(%rsp)
	movq %r12,32(%rsp)
	movq %r13,40(%rsp)
	movq %r14,48(%rsp)
	movq %r15,56(%rsp)
	movq %rax,88(%rsp)
	movq %rcx,96(%rsp)
	movq %rdx,104(%rsp)
	movq %rsi,112(%rsp)
	movq %rdi,120(%rsp)
	movq %r8,128(%rsp)
	movq %r9,136(%rsp)
	movq %r10,144(%rsp)
	movq %r11,152(%rsp)
	movq X86_TRAP_SP(%rsp),%rax
	movq %rax,64(%rsp)
	movq X86_TRAP_RIP(%rsp),%rax
	movq %rax,72(%rsp)
	movq X86_TRAP_FLAGS(%rsp),%rax
	movq %rax,80(%rsp)
	movq X86_TRAP_CS(%rsp),%rax
	movq %rax,160(%rsp)
	movq X86_TRAP_SS(%rsp),%rax
	movq %rax,168(%rsp)
	movq X86_TRAP_PREFIX(%rsp),%rax
	movq %rax,176(%rsp)
	movq X86_TRAP_PREFIX+8(%rsp),%rax
	movq %rax,184(%rsp)
	movq %cr2,%rax
	movq %rax,192(%rsp)
	fxsave64 208(%rsp)
	cld
	movq %rsp,%rdi
	call x86_trap_handler
.Lreturn:
	cli
	movq 72(%rsp),%rax
	movq %rax,X86_TRAP_RIP(%rsp)
	movq 160(%rsp),%rax
	movq %rax,X86_TRAP_CS(%rsp)
	movq 80(%rsp),%rax
	movq %rax,X86_TRAP_FLAGS(%rsp)
	movq 64(%rsp),%rax
	movq %rax,X86_TRAP_SP(%rsp)
	movq 168(%rsp),%rax
	movq %rax,X86_TRAP_SS(%rsp)
	fxrstor64 208(%rsp)
	movq 16(%rsp),%rbx
	movq 24(%rsp),%rbp
	movq 32(%rsp),%r12
	movq 40(%rsp),%r13
	movq 48(%rsp),%r14
	movq 56(%rsp),%r15
	movq 88(%rsp),%rax
	movq 96(%rsp),%rcx
	movq 104(%rsp),%rdx
	movq 112(%rsp),%rsi
	movq 120(%rsp),%rdi
	movq 128(%rsp),%r8
	movq 136(%rsp),%r9
	movq 144(%rsp),%r10
	movq 152(%rsp),%r11
	testb $3,160(%rsp)
	jz 1f
	swapgs
1:
	addq $X86_TRAP_RIP,%rsp
	iretq

DECL_ASM_FUNC(arch_user_return)
	cli
	movq %rdi,%rsi
	subq $(X86_TRAP_SIZE+16),%rsp
	andq $-16,%rsp
	movq %rsp,%rdi
	movq $(X86_CONTEXT_FRAME_SIZE/8),%rcx
	cld
	rep movsq
	jmp .Lreturn
END_ASM_FUNC(arch_user_return)

DECL_ASM_FUNC(x86_load_gdt)
	lgdt (%rdi)
	pushq $8
	leaq 1f(%rip),%rax
	pushq %rax
	lretq
1:
	movw $16,%ax
	movw %ax,%ds
	movw %ax,%es
	movw %ax,%ss
	xorl %eax,%eax
	movw %ax,%fs
	movw %ax,%gs
	movw $40,%ax
	ltr %ax
	ret
END_ASM_FUNC(x86_load_gdt)
.section .note.GNU-stack,"",@progbits
