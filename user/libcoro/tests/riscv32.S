/* SPDX-License-Identifier: LGPL-3.0-or-later */
#if __riscv_flen == 64
#define FP_STORE fsd
#define FP_LOAD fld
#define FP_INT fcvt.d.w
#define FP_EQUAL feq.d
#define FP_SIZE 8
#elif __riscv_flen == 32
#define FP_STORE fsw
#define FP_LOAD flw
#define FP_INT fcvt.s.w
#define FP_EQUAL feq.s
#define FP_SIZE 4
#endif
.text
.globl coro_register_test
.type coro_register_test,@function
coro_register_test:
	addi sp,sp,-160
	sw ra,48(sp)
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	sw s\n,4*\n(sp)
	li s\n,\n+1
#ifdef FP_SIZE
	FP_STORE fs\n,56+FP_SIZE*\n(sp)
	FP_INT fs\n,s\n
#endif
	.endr
	call __coro_context_switch
	li a0,0
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	li t0,\n+1
	bne s\n,t0,1f
#ifdef FP_SIZE
	FP_INT ft0,t0
	FP_EQUAL t1,fs\n,ft0
	beqz t1,1f
#endif
	.endr
	j 2f
1:	li a0,1
2:
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	lw s\n,4*\n(sp)
#ifdef FP_SIZE
	FP_LOAD fs\n,56+FP_SIZE*\n(sp)
#endif
	.endr
	lw ra,48(sp)
	addi sp,sp,160
	ret
.size coro_register_test,.-coro_register_test
.globl coro_stack_fault
.type coro_stack_fault,@function
coro_stack_fault:
	mv sp,a0
	sw zero,-4(sp)
	unimp
.size coro_stack_fault,.-coro_stack_fault
.globl coro_signal_fp_test
.type coro_signal_fp_test,@function
coro_signal_fp_test:
#ifdef FP_SIZE
	addi sp,sp,-32
	FP_STORE f0,0(sp)
	FP_STORE f31,8(sp)
	frcsr t0
	sw t0,16(sp)
	li t0,0x135
	FP_INT f0,t0
	li t0,0x246
	FP_INT f31,t0
	li t0,96
	fscsr t0
	li a7,129
	ecall
	li a0,1
	li t0,0x135
	FP_INT ft1,t0
	FP_EQUAL t1,f0,ft1
	beqz t1,1f
	li t0,0x246
	FP_INT ft1,t0
	FP_EQUAL t1,f31,ft1
	beqz t1,1f
	frcsr t1
	li t0,96
	bne t0,t1,1f
	li a0,0
1:	FP_LOAD f0,0(sp)
	FP_LOAD f31,8(sp)
	lw t0,16(sp)
	fscsr t0
	addi sp,sp,32
#else
	li a0,0
#endif
	ret
.size coro_signal_fp_test,.-coro_signal_fp_test
.section .note.GNU-stack,"",@progbits
