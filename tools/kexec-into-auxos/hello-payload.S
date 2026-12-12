/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A minimal kexec test payload with an arm64 Image header. Entered like a
 * kernel (MMU off, x0 = tree), it waits HELLO_DELAY_S seconds on the generic
 * timer, pinging the Gunyah watchdog each second so it does not bite first
 * (with HELLO_WDT_DISABLE it turns that watchdog off at the start), and then
 * asks PSCI (SMC conduit) for SYSTEM_RESET. Seen from USB: the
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
#ifdef HELLO_WDT_DISABLE
	/* turn the Gunyah watchdog off first, as AuxOS's driver does before it sets it up */
	movz	w0, #0x0005		/* Gunyah watchdog control: SMCCC vendor hyp 0x86000005 */
	movk	w0, #0x8600, lsl #16
	mov	x1, #2			/* bit 1 reserved and set, bit 0 (enable) clear */
	mov	x2, xzr
	smc	#0
#endif
	/* the deadline, in counter ticks; the Gunyah watchdog is pinged each second */
	mrs	x20, cntfrq_el0
	mov	x1, #HELLO_DELAY_S
	mul	x1, x20, x1
	isb
	mrs	x21, cntvct_el0
	add	x21, x21, x1
1:	movz	w0, #0x0007		/* Gunyah watchdog ping: SMCCC vendor hyp 0x86000007 */
	movk	w0, #0x8600, lsl #16
	mov	x1, xzr
	mov	x2, xzr
	smc	#0			/* clobbers x0-x17 only */
	isb
	mrs	x22, cntvct_el0
	add	x22, x22, x20		/* one second from now */
2:	isb
	mrs	x4, cntvct_el0
	cmp	x4, x21
	b.hs	3f
	cmp	x4, x22
	b.lo	2b
	b	1b
3:
	movz	w0, #0x0009		/* PSCI SYSTEM_RESET: 0x84000009 */
	movk	w0, #0x8400, lsl #16
	smc	#0
2:	wfi
	b	2b
