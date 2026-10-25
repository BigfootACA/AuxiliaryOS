/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>

.arch armv8.2-a+sve
.section .text,"ax"

DECL_ASM_FUNC(arch_sve_save)
	mov x1,x0
	str p0,[x1]
	add x1,x1,#2
	str p1,[x1]
	add x1,x1,#2
	str p2,[x1]
	add x1,x1,#2
	str p3,[x1]
	add x1,x1,#2
	str p4,[x1]
	add x1,x1,#2
	str p5,[x1]
	add x1,x1,#2
	str p6,[x1]
	add x1,x1,#2
	str p7,[x1]
	add x1,x1,#2
	str p8,[x1]
	add x1,x1,#2
	str p9,[x1]
	add x1,x1,#2
	str p10,[x1]
	add x1,x1,#2
	str p11,[x1]
	add x1,x1,#2
	str p12,[x1]
	add x1,x1,#2
	str p13,[x1]
	add x1,x1,#2
	str p14,[x1]
	add x1,x1,#2
	str p15,[x1]
	add x1,x0,#32
	rdffr p0.b
	str p0,[x1]
	ret
END_ASM_FUNC(arch_sve_save)

DECL_ASM_FUNC(arch_sve_restore)
	mov x1,x0
	ldr p0,[x1]
	add x1,x1,#2
	ldr p1,[x1]
	add x1,x1,#2
	ldr p2,[x1]
	add x1,x1,#2
	ldr p3,[x1]
	add x1,x1,#2
	ldr p4,[x1]
	add x1,x1,#2
	ldr p5,[x1]
	add x1,x1,#2
	ldr p6,[x1]
	add x1,x1,#2
	ldr p7,[x1]
	add x1,x1,#2
	ldr p8,[x1]
	add x1,x1,#2
	ldr p9,[x1]
	add x1,x1,#2
	ldr p10,[x1]
	add x1,x1,#2
	ldr p11,[x1]
	add x1,x1,#2
	ldr p12,[x1]
	add x1,x1,#2
	ldr p13,[x1]
	add x1,x1,#2
	ldr p14,[x1]
	add x1,x1,#2
	ldr p15,[x1]
	add x1,x0,#32
	ldr p0,[x1]
	wrffr p0.b
	ldr p0,[x0]
	ret
END_ASM_FUNC(arch_sve_restore)
