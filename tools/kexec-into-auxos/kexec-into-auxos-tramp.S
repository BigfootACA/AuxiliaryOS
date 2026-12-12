/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The kexec-into-auxos trampoline, copied into its own page and entered
 * through an identity map with interrupts masked:
 *	x0 = the physical address of the first entry-list page
 *	x1 = the Image's physical address
 *	x2 = the tree's physical address
 *	x3 = flags: bit 0 leaves the Gunyah watchdog running
 * It stops the timers and interrupt group 1, turns the MMU and caches off,
 * then for each entry cleans and invalidates
 * the destination page (stale lines from Android must not be written back
 * over the copy later), copies the page, turns the Gunyah watchdog off, and
 * finally enters the Image as the arm64 boot protocol asks. Position
 * independent; no stack.
 *
 * Where it cannot go on, it waits in WFI with interrupts masked: the
 * watchdog, still on, then restarts the device into Android.
 */
#include <linux/linkage.h>

	.section .rodata, "a"
	.balign 16
	.globl kexec_into_auxos_tramp
	.globl kexec_into_auxos_tramp_end
kexec_into_auxos_tramp:
	mov	x20, x1			/* the Image (x19+ survive the SMCs below) */
	mov	x21, x2			/* the tree */
	mov	x22, x3			/* flags */
	/* nothing of Android's may fire once AuxOS unmasks: timers off, group 1 off */
	msr	cntv_ctl_el0, xzr
	msr	cntp_ctl_el0, xzr
	msr	S3_0_C12_C12_7, xzr		/* ICC_IGRPEN1_EL1 */
	isb
	/*
	 * MMU, caches, pointer authentication and BTI off in one write: Linux's
	 * INIT_SCTLR_EL1_MMU_OFF (LSMAOE, nTLSMD, EIS, TSCXT, EOS; little endian)
	 */
	movz	x4, #0x0800
	movk	x4, #0x3050, lsl #16
	msr	sctlr_el1, x4
	isb
	/*
	 * Read back the bits that must be clear (RES1 bits may read either
	 * way): M, C, I, EnDB, WXN, E0E, EE, EnDA, EnIB, EnIA, BT0, BT1.
	 */
	mrs	x5, sctlr_el1
	movz	x6, #0x3005
	movk	x6, #0xcb08, lsl #16
	movk	x6, #0x0018, lsl #32
	tst	x5, x6
	b.ne	9f
	ic	iallu
	dsb	nsh
	isb
	mrs	x12, ctr_el0			/* DminLine: words per D-cache line */
	ubfx	x12, x12, #16, #4
	mov	x13, #4
	lsl	x12, x13, x12			/* bytes per D-cache line */
1:	ldp	x5, x6, [x0], #16		/* dst, src */
	cbz	x5, 4f				/* end of the list */
	cmp	x5, #1
	b.ne	2f
	mov	x0, x6				/* the next list page */
	b	1b
2:	add	x7, x5, #4096			/* clean and invalidate the destination */
	mov	x8, x5
3:	dc	civac, x8
	add	x8, x8, x12
	cmp	x8, x7
	b.lo	3b
	dsb	sy
	mov	x7, #256			/* 4096 / 16 */
5:	ldp	x8, x9, [x6], #16
	stp	x8, x9, [x5], #16
	subs	x7, x7, #1
	b.ne	5b
	b	1b
4:	dsb	sy
	ic	iallu
	dsb	sy
	isb
	/*
	 * The Gunyah watchdog would bite AuxOS about 30 s after Android's last
	 * pet, and a ping alone does not hold it off: turn it off, AuxOS's
	 * driver sets it up again (SMCCC vendor hyp 0x86000005, arg 2).
	 */
	tbnz	x22, #0, 6f			/* keep_watchdog: AuxOS hangs end in a warm reset */
	movz	w0, #0x0005
	movk	w0, #0x8600, lsl #16
	mov	x1, #2
	mov	x2, xzr
	smc	#0
	cbz	w0, 6f				/* SMCCC success */
	cmn	w0, #1				/* NOT_SUPPORTED: no watchdog to stop */
	b.ne	9f
6:	mov	x0, x21
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	br	x20
9:	wfi
	b	9b
kexec_into_auxos_tramp_end:
