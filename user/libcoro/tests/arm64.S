/* SPDX-License-Identifier: LGPL-3.0-or-later */
.text
.globl coro_register_test
.type coro_register_test,%function
coro_register_test:
	hint #34
	sub sp,sp,#160
	.irp n,19,20,21,22,23,24,25,26,27,28,29,30
	str x\n,[sp,#8*(\n-19)]
	.endr
	.irp n,8,9,10,11,12,13,14,15
	str d\n,[sp,#96+8*(\n-8)]
	mov x2,#\n
	fmov d\n,x2
	.endr
	.irp n,19,20,21,22,23,24,25,26,27,28,29
	mov x\n,#\n
	.endr
	bl __coro_context_switch
	mov w0,#0
	.irp n,19,20,21,22,23,24,25,26,27,28,29
	cmp x\n,#\n
	b.ne 1f
	.endr
	.irp n,8,9,10,11,12,13,14,15
	fmov x2,d\n
	cmp x2,#\n
	b.ne 1f
	.endr
	b 2f
1:	mov w0,#1
2:
	.irp n,19,20,21,22,23,24,25,26,27,28,29,30
	ldr x\n,[sp,#8*(\n-19)]
	.endr
	.irp n,8,9,10,11,12,13,14,15
	ldr d\n,[sp,#96+8*(\n-8)]
	.endr
	add sp,sp,#160
	ret
.size coro_register_test,.-coro_register_test
.globl coro_stack_fault
.type coro_stack_fault,%function
coro_stack_fault:
	mov sp,x0
	str xzr,[sp,#-16]!
	brk #0
.size coro_stack_fault,.-coro_stack_fault
.section .note.GNU-stack,"",%progbits
