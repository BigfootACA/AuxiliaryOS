/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
#include<tls.h>

.section .text,"ax",@progbits

/* AuxiliaryOS keeps the asm-generic syscall numbers on every architecture. */
DECL_ASM_FUNC(syscall)
	mov %rdi,%rax
	mov %rsi,%rdi
	mov %rdx,%rsi
	mov %rcx,%rdx
	mov %r8,%r10
	mov %r9,%r8
	mov 8(%rsp),%r9
	syscall
	ret
END_ASM_FUNC(syscall)

DECL_ASM_FUNC(__clone)
	and $-16,%rsi
	sub $16,%rsi
	mov %rdi,(%rsi)
	mov %rcx,8(%rsi)
	mov %rdx,%rdi
	mov %r8,%rdx
	mov %r9,%r10
	mov 8(%rsp),%r8
	mov $220,%eax
	syscall
	test %rax,%rax
	jnz 1f
	pop %rax
	pop %rdi
	call *%rax
	mov %eax,%edi
	mov $93,%eax
	syscall
	ud2
1:	ret
END_ASM_FUNC(__clone)

DECL_ASM_FUNC(__get_thread_pointer)
	xor %eax,%eax
	cmpb $0,.Ltls_ready(%rip)
	je 1f
	mov %fs:0,%rax
1:
	ret
END_ASM_FUNC(__get_thread_pointer)

DECL_ASM_FUNC(__set_thread_pointer)
	mov %rdi,%rsi
	mov $ARCH_SET_FS,%edi
	mov $SYS_arch_prctl,%eax
	syscall
	test %rax,%rax
	jnz 1f
	test %rsi,%rsi
	setnz .Ltls_ready(%rip)
1:
	ret
END_ASM_FUNC(__set_thread_pointer)

DECL_ASM_FUNC(setjmp)
	mov %rbx,(%rdi)
	mov %rbp,8(%rdi)
	mov %r12,16(%rdi)
	mov %r13,24(%rdi)
	mov %r14,32(%rdi)
	mov %r15,40(%rdi)
	lea 8(%rsp),%rax
	mov %rax,48(%rdi)
	mov (%rsp),%rax
	mov %rax,56(%rdi)
	xor %eax,%eax
	ret
END_ASM_FUNC(setjmp)

DECL_ASM_FUNC(longjmp)
	mov %rsi,%rax
	test %eax,%eax
	jnz 1f
	inc %eax
1:	mov (%rdi),%rbx
	mov 8(%rdi),%rbp
	mov 16(%rdi),%r12
	mov 24(%rdi),%r13
	mov 32(%rdi),%r14
	mov 40(%rdi),%r15
	mov 48(%rdi),%rsp
	jmp *56(%rdi)
END_ASM_FUNC(longjmp)

.bss
.Ltls_ready:
	.byte 0

.section .note.GNU-stack,"",@progbits
