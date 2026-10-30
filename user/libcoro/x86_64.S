/* SPDX-License-Identifier: LGPL-3.0-or-later */
.text
.globl __coro_context_switch
.type __coro_context_switch,@function
__coro_context_switch:
	endbr64
	mov %rbx,0(%rdi)
	mov %rbp,8(%rdi)
	mov %r12,16(%rdi)
	mov %r13,24(%rdi)
	mov %r14,32(%rdi)
	mov %r15,40(%rdi)
	mov %rsp,48(%rdi)
	stmxcsr 56(%rdi)
	fnstenv 64(%rdi)
	mov 0(%rsi),%rbx
	mov 8(%rsi),%rbp
	mov 16(%rsi),%r12
	mov 24(%rsi),%r13
	mov 32(%rsi),%r14
	mov 40(%rsi),%r15
	mov 48(%rsi),%rsp
	ldmxcsr 56(%rsi)
	fldenv 64(%rsi)
	ret
.size __coro_context_switch,.-__coro_context_switch
.globl __coro_bootstrap
.type __coro_bootstrap,@function
__coro_bootstrap:
	endbr64
	sub $8,%rsp
	mov %r13,%rdi
	call *%r12
	ud2
.size __coro_bootstrap,.-__coro_bootstrap
.section .note.GNU-stack,"",@progbits
