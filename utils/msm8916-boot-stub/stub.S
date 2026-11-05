/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Small AArch64 boot image for loaders with a fixed low-memory window:
 * it carries an LZ4-compressed kernel above the arm64 Image header and
 * expands it at STUB_KERNEL_ADDR before entering it.
 *
 * The decoder is entered with the MMU off, where all accesses are
 * treated as Device memory (no unaligned accesses, no caches), so a
 * temporary identity map with Normal memory is installed first. The
 * image is cleaned to the point of coherency and the MMU is turned off
 * again before entering the kernel, as the arm64 boot protocol asks.
 */

#include "payload.h"

#define PTE_BLOCK		0x1
#define PTE_AF			(1UL << 10)
#define PTE_ATTR_DEVICE		(1UL << 2)

/* 4 GiB identity map: 1 GiB blocks, 4 KiB granule. */
#define TCR_VALUE		0x0000000200000520UL
#define MAIR_VALUE		0xffUL

.section .text.entry,"ax"
.global _start
_start:
	b	stub_entry
	.word	0
	.quad	STUB_TEXT_OFFSET
	.quad	payload_end - _start
	.quad	0
	.quad	0
	.quad	0
	.quad	0
	.word	0x644d5241
	.word	0

stub_entry:
	/* x0 holds the device tree address supplied by the loader. */
	mov	x19,x0

	/* The reset value of SCTLR_EL1.A is not defined. */
	mrs	x9,sctlr_el1
	bic	x9,x9,#2
	msr	sctlr_el1,x9
	isb

	adrp	x0,pgtable
	add	x0,x0,:lo12:pgtable
	mov	x1,#512
	mov	x2,xzr
1:	str	x2,[x0],#8
	subs	x1,x1,#1
	b.ne	1b

	/* [0, 1G) is Device (UART), [1G, 4G) is Normal memory. */
	adrp	x0,pgtable
	add	x0,x0,:lo12:pgtable
	mov	x4,#PTE_BLOCK
	orr	x4,x4,#PTE_AF
	orr	x4,x4,#PTE_ATTR_DEVICE
	str	x4,[x0],#8
	movz	x1,#0x4000,lsl #16
	movz	x5,#0x4000,lsl #16
	mov	x3,#3
2:	mov	x4,#PTE_BLOCK
	orr	x4,x4,#PTE_AF
	orr	x2,x1,x4
	str	x2,[x0],#8
	add	x1,x1,x5
	subs	x3,x3,#1
	b.ne	2b

	ldr	x9,=MAIR_VALUE
	msr	mair_el1,x9
	ldr	x9,=TCR_VALUE
	msr	tcr_el1,x9
	adrp	x0,pgtable
	add	x0,x0,:lo12:pgtable
	msr	ttbr0_el1,x0
	dsb	sy
	tlbi	vmalle1
	dsb	sy
	isb

	mrs	x9,sctlr_el1
	orr	x9,x9,#1
	orr	x9,x9,#4
	orr	x9,x9,#(1<<12)
	bic	x9,x9,#2
	msr	sctlr_el1,x9
	isb

	adrp	x0,stack_top
	add	x0,x0,:lo12:stack_top
	mov	sp,x0
	bl	stub_decompress
	cbnz	x0,stub_halt

	ldr	x2,=STUB_KERNEL_ADDR
	ldr	x3,=STUB_KERNEL_SIZE
	add	x3,x3,x2
3:	dc	civac,x2
	add	x2,x2,#64
	cmp	x2,x3
	b.lo	3b
	dsb	sy
	ic	ialluis
	dsb	sy
	isb

	/* The arm64 boot protocol requires the MMU and caches off. */
	mrs	x9,sctlr_el1
	bic	x9,x9,#1
	bic	x9,x9,#4
	bic	x9,x9,#(1<<12)
	msr	sctlr_el1,x9
	isb

	mov	x0,x19
	mov	x1,xzr
	mov	x2,xzr
	mov	x3,xzr
	ldr	x9,=STUB_KERNEL_ENTRY
	br	x9
stub_halt:
	wfe
	b	stub_halt
