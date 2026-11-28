/* SPDX-License-Identifier: GPL-2.0-only */

.section .rodata.virt_guest_tiny,"a"
.balign 16
.global vmm_tiny_guest_start
.global vmm_tiny_guest_end
vmm_tiny_guest_start:
	msr daifset,#15
	mov x1,#0
	movk x1,#0x4000,lsl #16
	ldr x2,[x1,#0x3000]
	mov x3,#0x5a
	eor x2,x2,x3
	str x2,[x1,#0x4000]
	mov w0,#8
	movk w0,#0x8400,lsl #16
	hvc #0
1:
	wfi
	b 1b
.balign 4
vmm_tiny_guest_end:
