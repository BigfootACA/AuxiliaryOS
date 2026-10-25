/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.arch armv8.2-a+sve
.text

.macro sve_regs op,base
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	\op z\n,[\base,#\n,MUL VL]
	.endr
.endm

.macro sve_pred op,base
	mov x9,\base
	\op p0,[x9]
	add x9,x9,#2
	\op p1,[x9]
	add x9,x9,#2
	\op p2,[x9]
	add x9,x9,#2
	\op p3,[x9]
	add x9,x9,#2
	\op p4,[x9]
	add x9,x9,#2
	\op p5,[x9]
	add x9,x9,#2
	\op p6,[x9]
	add x9,x9,#2
	\op p7,[x9]
	add x9,x9,#2
	\op p8,[x9]
	add x9,x9,#2
	\op p9,[x9]
	add x9,x9,#2
	\op p10,[x9]
	add x9,x9,#2
	\op p11,[x9]
	add x9,x9,#2
	\op p12,[x9]
	add x9,x9,#2
	\op p13,[x9]
	add x9,x9,#2
	\op p14,[x9]
	add x9,x9,#2
	\op p15,[x9]
.endm

/* Seed every register, cross syscalls/preemption, and return the raw state. */
DECL_ASM_FUNC(sve_state_test)
	stp x19,x20,[sp,#-96]!
	stp x21,x30,[sp,#16]
	stp d8,d9,[sp,#32]
	stp d10,d11,[sp,#48]
	stp d12,d13,[sp,#64]
	stp d14,d15,[sp,#80]
	mov x19,x1
	mov x20,x2
	mov x21,x3
	sve_regs ldr,x0
	add x0,x0,#512
	add x1,x0,#32
	ldr p0,[x1]
	wrffr p0.b
	sve_pred ldr,x0
	mov x12,#32
1:	mov x8,x20
	mov x0,x21
	mov x1,#10
	cmp x20,#220
	b.ne 3f
	mov x0,#17
	mov x1,#0
	mov x2,#0
	mov x3,#0
	mov x4,#0
3:
	svc #0
	cmp x20,#220
	b.eq 4f
	mov x11,#0xffff
2:	add z31.s,z31.s,#1
	sub z31.s,z31.s,#1
	subs x11,x11,#1
	b.ne 2b
	subs x12,x12,#1
	b.ne 1b
4:
	sve_regs str,x19
	add x19,x19,#512
	sve_pred str,x19
	add x19,x19,#32
	rdffr p0.b
	str p0,[x19]
	ldp d8,d9,[sp,#32]
	ldp d10,d11,[sp,#48]
	ldp d12,d13,[sp,#64]
	ldp d14,d15,[sp,#80]
	ldp x21,x30,[sp,#16]
	ldp x19,x20,[sp],#96
	ret
END_ASM_FUNC(sve_state_test)

DECL_ASM_FUNC(sve_state_clobber)
	stp d8,d9,[sp,#-64]!
	stp d10,d11,[sp,#16]
	stp d12,d13,[sp,#32]
	stp d14,d15,[sp,#48]
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	dup z\n\().b,#0
	.endr
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	pfalse p\n\().b
	.endr
	wrffr p0.b
	ldp d10,d11,[sp,#16]
	ldp d12,d13,[sp,#32]
	ldp d14,d15,[sp,#48]
	ldp d8,d9,[sp],#64
	ret
END_ASM_FUNC(sve_state_clobber)

DECL_ASM_FUNC(sve_predicates_read)
	sve_pred str,x0
	add x0,x0,#32
	rdffr p0.b
	str p0,[x0]
	ret
END_ASM_FUNC(sve_predicates_read)
