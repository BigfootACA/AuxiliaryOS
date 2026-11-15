/* SPDX-License-Identifier: LGPL-3.0-or-later */
.section .rodata.vmmgr_guest,"a"
.balign 16
.global vmmgr_guest_start, vmmgr_guest_end
vmmgr_guest_start:
	msr daifset, #15
	mov x1, #0x09000000
	mov w3, #0x301
	str w3, [x1, #0x30]
	adr x2, 2f
0:
	ldrb w3, [x2], #1
	cbz w3, 1f
3:
	ldr w4, [x1, #0x18]
	tbnz w4, #5, 3b
	strb w3, [x1]
	b 0b
1:
	ldr w3, [x1, #0x18]
	tbnz w3, #4, 1b
	ldr w3, [x1]
	strb w3, [x1]
	cmp w3, #'q'
	b.ne 1b
	mov w0, #8
	movk w0, #0x8400, lsl #16
	hvc #0
	b .
2:
	.asciz "VMMGR_GUEST_READY\n"
.balign 4
vmmgr_guest_end:
