/* SPDX-License-Identifier: LGPL-3.0-or-later */
.section .text
.global _start
_start:
	b .Lstart
	.word 0
	.quad 0x80000
	.quad .Lend-_start
	.quad 0
	.quad 0
	.quad 0
	.quad 0
	.word 0x644d5241
	.word 0
.Lstart:
	ldr x4,=0x08000000
	mov w5,#0x52
	str w5,[x4]
	dsb sy
	ldr x4,=0x080a0000
	ldr x5,=(0x58000780 | (LPI_ID_BITS - 1))
	ldr x6,=0x58020780
	mov w7,#4
	mov w8,#1
.Lrdist:
	str wzr,[x4,#0x14]
	str x5,[x4,#0x70]
	str x6,[x4,#0x78]
	dsb sy
	str w8,[x4]
	dsb sy
	add x4,x4,#0x20,lsl #12
	add x6,x6,#0x10,lsl #12
	subs w7,w7,#1
	b.ne .Lrdist
	dsb sy
	isb
	ldr x4,=0x40200000
	br x4
	.ltorg
.Lend:
