/* SPDX-License-Identifier: LGPL-3.0-or-later */
.text
.globl riscv_fp_save
.type riscv_fp_save,@function
riscv_fp_save:
	.set n,0
	.irp reg,f0,f1,f2,f3,f4,f5,f6,f7,f8,f9,f10,f11,f12,f13,f14,f15,f16,f17,f18,f19,f20,f21,f22,f23,f24,f25,f26,f27,f28,f29,f30,f31
	fsd \reg,8*n(a0)
	.set n,n+1
	.endr
	frcsr t0
	sw t0,256(a0)
	ret
.size riscv_fp_save,.-riscv_fp_save
.globl riscv_fp_restore
.type riscv_fp_restore,@function
riscv_fp_restore:
	.set n,0
	.irp reg,f0,f1,f2,f3,f4,f5,f6,f7,f8,f9,f10,f11,f12,f13,f14,f15,f16,f17,f18,f19,f20,f21,f22,f23,f24,f25,f26,f27,f28,f29,f30,f31
	fld \reg,8*n(a0)
	.set n,n+1
	.endr
	lw t0,256(a0)
	fscsr t0
	ret
.size riscv_fp_restore,.-riscv_fp_restore
.section .note.GNU-stack,"",@progbits
