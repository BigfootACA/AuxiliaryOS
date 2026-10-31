/* SPDX-License-Identifier: LGPL-3.0-or-later */
#if __riscv_flen == 64
#define FP_STORE fsd
#define FP_LOAD fld
#define FP_SIZE 8
#elif __riscv_flen == 32
#define FP_STORE fsw
#define FP_LOAD flw
#define FP_SIZE 4
#endif
.text
.globl __coro_context_switch
.type __coro_context_switch,@function
__coro_context_switch:
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	sw s\n,4*\n(a0)
	.endr
	sw sp,48(a0)
	sw ra,52(a0)
#ifdef FP_SIZE
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	FP_STORE fs\n,56+FP_SIZE*\n(a0)
	FP_LOAD fs\n,56+FP_SIZE*\n(a1)
	.endr
	frcsr t0
	sw t0,56+12*FP_SIZE(a0)
	lw t0,56+12*FP_SIZE(a1)
	fscsr t0
#endif
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11
	lw s\n,4*\n(a1)
	.endr
	lw sp,48(a1)
	lw ra,52(a1)
	ret
.size __coro_context_switch,.-__coro_context_switch
.globl __coro_bootstrap
.type __coro_bootstrap,@function
__coro_bootstrap:
	mv a0,s1
	jalr s0
	unimp
.size __coro_bootstrap,.-__coro_bootstrap
.section .note.GNU-stack,"",@progbits
