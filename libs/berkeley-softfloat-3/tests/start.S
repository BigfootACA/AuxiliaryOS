/* SPDX-License-Identifier: BSD-2-Clause-Patent */
.syntax unified
.arm
.section .text.start,"ax"
.global _start
_start:
	ldr	r0,=__bss_start
	ldr	r1,=__bss_end
	mov	r2,#0
1:	cmp	r0,r1
	strlo	r2,[r0],#4
	blo	1b
	ldr	sp,=__stack_top
	bl	test_main
2:	b	2b

.section .bss
.align 3
.space 16384
__stack_top:
