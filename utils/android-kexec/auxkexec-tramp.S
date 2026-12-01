/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The auxkexec trampoline, copied into its own page and entered through an
 * identity map with interrupts masked:
 *	x0 = the physical address of the first entry-list page
 *	x1 = the Image's physical address
 *	x2 = the tree's physical address
 * It turns the MMU and caches off, then for each entry cleans and invalidates
 * the destination page (stale lines from Android must not be written back
 * over the copy later), copies the page, and finally enters the Image as the
 * arm64 boot protocol asks. Position independent; no stack.
 */
#include <linux/linkage.h>

	.section .rodata, "a"
	.balign 16
	.globl auxkexec_tramp
	.globl auxkexec_tramp_end
auxkexec_tramp:
	mov	x10, x1			/* the Image */
	mov	x11, x2			/* the tree */
	/* MMU, D-cache and I-cache off; with them go PAC and BTI */
	mrs	x4, sctlr_el1
	mov	x5, #(1 << 0) | (1 << 2)	/* M, C */
	orr	x5, x5, #(1 << 12)		/* I */
	bic	x4, x4, x5
	msr	sctlr_el1, x4
	isb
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
	mov	x0, x11
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	br	x10
auxkexec_tramp_end:
