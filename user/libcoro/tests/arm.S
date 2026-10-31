/* SPDX-License-Identifier: LGPL-3.0-or-later */
.syntax unified
.text
.globl coro_register_test
.type coro_register_test,%function
coro_register_test:
	push {r4-r11,lr}
	sub sp,sp,#4
#ifdef __ARM_FP
	vpush {d8-d15}
	.irp n,8,9,10,11,12,13,14,15
	mov r2,#\n
	mvn r3,r2
	vmov d\n,r2,r3
	.endr
#endif
	.irp n,4,5,6,7,8,9,10,11
	mov r\n,#\n
	.endr
	bl __coro_context_switch
	mov r0,#0
	.irp n,4,5,6,7,8,9,10,11
	cmp r\n,#\n
	bne 1f
	.endr
#ifdef __ARM_FP
	.irp n,8,9,10,11,12,13,14,15
	vmov r2,r3,d\n
	cmp r2,#\n
	bne 1f
	mvn r2,r2
	cmp r2,r3
	bne 1f
	.endr
#endif
	b 2f
1:	mov r0,#1
2:
#ifdef __ARM_FP
	vpop {d8-d15}
#endif
	add sp,sp,#4
	pop {r4-r11,pc}
.size coro_register_test,.-coro_register_test
.globl coro_stack_fault
.type coro_stack_fault,%function
coro_stack_fault:
	mov sp,r0
	str r0,[sp,#-4]!
	udf #0
.size coro_stack_fault,.-coro_stack_fault
.section .note.GNU-stack,"",%progbits
