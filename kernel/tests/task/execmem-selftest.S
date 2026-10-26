/* SPDX-License-Identifier: LGPL-3.0-or-later */
.section .rodata
.balign 4
.global execmem_reader_start
.global execmem_reader_end
execmem_reader_start:
	mov x19,x0
	mov x20,x1
	mov w21,#1
	add x2,x19,#12
	stlr w21,[x2]
1:
	ldar w0,[x19]
	tbnz w0,#31,3f
	cmp w0,w21
	b.ne 1b
	blr x20
	str w0,[x19,#4]
	add x2,x19,#8
	stlr w21,[x2]
	add w21,w21,#1
	b 1b
3:
	mov x0,#0
	mov x8,#93
	svc #0
	b .
execmem_reader_end:
