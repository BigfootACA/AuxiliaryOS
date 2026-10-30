/* SPDX-License-Identifier: LGPL-3.0-or-later */
.text
.globl coro_register_test
.type coro_register_test,@function
coro_register_test:
	addi sp,sp,-208
	sd ra,192(sp)
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	sd s\n,8*\n(sp)
	fsd fs\n,96+8*\n(sp)
	li s\n,\n+1
	li t0,\n+1
	fmv.d.x fs\n,t0
	.endr
	call __coro_context_switch
	li a0,0
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	li t0,\n+1
	bne s\n,t0,1f
	fmv.x.d t1,fs\n
	bne t0,t1,1f
	.endr
	j 2f
1:	li a0,1
2:
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	ld s\n,8*\n(sp)
	fld fs\n,96+8*\n(sp)
	.endr
	ld ra,192(sp)
	addi sp,sp,208
	ret
.size coro_register_test,.-coro_register_test
.globl coro_stack_fault
.type coro_stack_fault,@function
coro_stack_fault:
	mv sp,a0
	sd zero,-8(sp)
	unimp
.size coro_stack_fault,.-coro_stack_fault
.section .note.GNU-stack,"",@progbits
