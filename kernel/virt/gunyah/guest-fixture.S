/* SPDX-License-Identifier: LGPL-3.0-or-later */
.section .rodata.gunyah_guest,"a"
.balign 16
.global gunyah_guest_start
.global gunyah_guest_end
gunyah_guest_start:
	msr daifset,#15
	mov x1,#0x09000000
	adr x2,1f
0:
	ldrb w3,[x2],#1
	cbz w3,2f
	strb w3,[x1]
	b 0b
2:
	mov w3,#1
	str w3,[x1,#8]
	mov w0,#8
	movk w0,#0x8400,lsl #16
	hvc #0
3:
	wfi
	b 3b
1:
	.asciz "GUNYAH_GUEST_HELLO\n"
.balign 4
gunyah_guest_end:
