/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A minimal kexec test payload with an arm64 Image header. Entered like a
 * kernel (MMU off, x0 = tree), it waits HELLO_DELAY_S seconds on the generic
 * timer and then asks PSCI (SMC conduit) for SYSTEM_RESET. Seen from USB: the
 * device goes quiet for the delay and then comes back through the
 * bootloader, which tells "the jump landed" apart from "the restart went on
 * at once" (a failure before the jump) and from a hang (a much later
 * watchdog reset).
 */
#ifndef HELLO_DELAY_S
#define HELLO_DELAY_S 6
#endif

	.section .text
	.globl _start
_start:
	b	entry			/* code0 */
	.long	0			/* code1 */
	.quad	0			/* text_offset */
	.quad	0x10000			/* image_size */
	.quad	0x2			/* flags: little endian, 4K pages */
	.quad	0, 0, 0			/* res2..res4 */
	.ascii	"ARM\x64"		/* magic */
	.long	0			/* res5 */
entry:
	mrs	x1, cntfrq_el0
	mov	x2, #HELLO_DELAY_S
	mul	x1, x1, x2
	isb
	mrs	x3, cntvct_el0
	add	x3, x3, x1
1:	isb
	mrs	x4, cntvct_el0
	cmp	x4, x3
	b.lo	1b
	movz	w0, #0x0009		/* PSCI SYSTEM_RESET: 0x84000009 */
	movk	w0, #0x8400, lsl #16
	smc	#0
2:	wfi
	b	2b
