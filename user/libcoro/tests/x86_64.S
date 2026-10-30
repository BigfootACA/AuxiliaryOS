/* SPDX-License-Identifier: LGPL-3.0-or-later */
.text
.globl coro_register_test
.type coro_register_test,@function
coro_register_test:
	endbr64
	push %rbx
	push %rbp
	push %r12
	push %r13
	push %r14
	push %r15
	sub $8,%rsp
	mov $1,%rbx
	mov $2,%rbp
	mov $3,%r12
	mov $4,%r13
	mov $5,%r14
	mov $6,%r15
	call __coro_context_switch
	xor %eax,%eax
	cmp $1,%rbx
	jne 1f
	cmp $2,%rbp
	jne 1f
	cmp $3,%r12
	jne 1f
	cmp $4,%r13
	jne 1f
	cmp $5,%r14
	jne 1f
	cmp $6,%r15
	jne 1f
	jmp 2f
1:	mov $1,%eax
2:	add $8,%rsp
	pop %r15
	pop %r14
	pop %r13
	pop %r12
	pop %rbp
	pop %rbx
	ret
.size coro_register_test,.-coro_register_test
.globl coro_stack_fault
.type coro_stack_fault,@function
coro_stack_fault:
	endbr64
	mov %rdi,%rsp
	push %rax
	ud2
.size coro_stack_fault,.-coro_stack_fault
.section .note.GNU-stack,"",@progbits
