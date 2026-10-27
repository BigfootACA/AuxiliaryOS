/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<context.h>
#include<kernel/core/asm.h>
.section .text,"ax",@progbits

DECL_ASM_FUNC(arch_task_switch)
	mov %rbx,CTX_OFF_RBX(%rdi)
	mov %rbp,CTX_OFF_RBP(%rdi)
	mov %r12,CTX_OFF_R12(%rdi)
	mov %r13,CTX_OFF_R13(%rdi)
	mov %r14,CTX_OFF_R14(%rdi)
	mov %r15,CTX_OFF_R15(%rdi)
	lea 8(%rsp),%rax
	mov %rax,CTX_OFF_RSP(%rdi)
	mov (%rsp),%rax
	mov %rax,CTX_OFF_RIP(%rdi)
	mov %rdx,CTX_OFF_RFLAGS(%rdi)
	fxsave64 CTX_OFF_FX(%rdi)

	mov CTX_OFF_RSP(%rsi),%rsp
	and $-16,%rsp
	sub $16,%rsp
	mov %rsi,(%rsp)
	mov %rcx,%rdi
	call sched_post_switch
	mov (%rsp),%r11
	fxrstor64 CTX_OFF_FX(%r11)
	mov CTX_OFF_RBX(%r11),%rbx
	mov CTX_OFF_RBP(%r11),%rbp
	mov CTX_OFF_R12(%r11),%r12
	mov CTX_OFF_R13(%r11),%r13
	mov CTX_OFF_R14(%r11),%r14
	mov CTX_OFF_R15(%r11),%r15
	mov CTX_OFF_RIP(%r11),%r10
	mov CTX_OFF_RSP(%r11),%rsp
	jmp *%r10
END_ASM_FUNC(arch_task_switch)
.section .note.GNU-stack,"",@progbits
