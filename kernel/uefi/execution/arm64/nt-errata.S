/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Runs in winload right before OslArm64TransferToKernel and falls into it.
 *
 * The platform's EL2 and EL3 make ACTLR_EL1 and AMCNTENSET0_EL0 undefined
 * at EL1 and fail PSCI MEM_PROTECT, all of which the Windows kernel uses
 * unconditionally. As Qualcomm's KernelErrataPatcherLib (after DuoWoA's
 * shellcode) does, every module on the loader block's load-order list is
 * patched before the kernel starts:
 *   mrs xN, AMCNTENSET0_EL0 -> movz xN, #0
 *   mrs xN, ACTLR_EL1       -> movz xN, #0
 *   msr ACTLR_EL1, xN       -> nop
 *   the PSCI MEM_PROTECT callers' entry -> ret
 * Matches are exact encodings, unlike the original masks, and patched
 * instructions are made visible to instruction fetch.
 *
 * In:  x0 LOADER_PARAMETER_BLOCK, x1 kernel entry; both are preserved.
 * Uses x2-x17 only, as the call into OslArm64TransferToKernel allows.
 */

#define KLDR_DLL_BASE      48
#define KLDR_SIZE_OF_IMAGE 64
#define LOAD_ORDER_LIST    16

.macro LOAD32 reg, value
	movz \reg, #((\value) & 0xffff)
	movk \reg, #((\value) >> 16), lsl #16
.endm

.macro PATCH address, value
	str \value, [\address]
	dc cvau, \address
	dsb ish
	ic ivau, \address
.endm

	.section .rodata.efi_nt_errata,"a"
	.balign 4
	.global efi_nt_errata_blob
	.global efi_nt_errata_blob_end
efi_nt_errata_blob:
	LOAD32 w11, 0xD53BD2A0		/* mrs x0, AMCNTENSET0_EL0 */
	LOAD32 w12, 0xD5381020		/* mrs x0, ACTLR_EL1 */
	LOAD32 w13, 0xD5181020		/* msr ACTLR_EL1, x0 */
	LOAD32 w14, 0xD2800000		/* movz x0, #0 */
	LOAD32 w15, 0xD503201F		/* nop */
	LOAD32 w16, 0xD65F03C0		/* ret */
	LOAD32 w17, 0x180002D5		/* ldr w21, #0x58 */
	add x9, x0, #LOAD_ORDER_LIST
	ldr x10, [x9]
.Lmodule:
	cmp x10, x9
	b.eq .Ldone
	ldr x2, [x10, #KLDR_DLL_BASE]
	ldr w3, [x10, #KLDR_SIZE_OF_IMAGE]
	mov x8, x2			/* image start, for the entry patches */
	add x3, x2, x3
.Lword:
	cmp x2, x3
	b.hs .Lnext
	ldr w5, [x2]
	and w6, w5, #0xffffffe0
	and w7, w5, #0x1f
	cmp w6, w11
	b.eq .Lzero
	cmp w6, w12
	b.eq .Lzero
	cmp w6, w13
	b.ne .Lpsci
	PATCH x2, w15
	b .Lstep
.Lzero:
	orr w7, w7, w14
	PATCH x2, w7
	b .Lstep
.Lpsci:
	/* A four-instruction window and a preceding entry must fit. */
	add x4, x2, #16
	cmp x4, x3
	b.hi .Lstep
	sub x4, x2, #32
	cmp x4, x8
	b.lo .Lstep
	ldp w5, w6, [x2]
	cmp w5, w17			/* ldr w21, #0x58; movz x3..x1, #0 */
	b.ne .Lpsci_b
	orr w7, w14, #3
	cmp w6, w7
	b.ne .Lstep
	ldp w5, w6, [x2, #8]
	orr w7, w14, #2
	cmp w5, w7
	b.ne .Lstep
	orr w7, w14, #1
	cmp w6, w7
	b.ne .Lstep
	PATCH x4, w16			/* entry 8 instructions back */
	b .Lstep
.Lpsci_b:
	orr w7, w14, #3			/* movz x3..x1, #0; ldr w0, #0x48 or #0x58 */
	cmp w5, w7
	b.ne .Lstep
	orr w7, w14, #2
	cmp w6, w7
	b.ne .Lstep
	ldp w5, w6, [x2, #8]
	orr w7, w14, #1
	cmp w5, w7
	b.ne .Lstep
	LOAD32 w7, 0x18000240
	cmp w6, w7
	b.eq .Lpsci_hit
	LOAD32 w7, 0x180002C0
	cmp w6, w7
	b.ne .Lstep
.Lpsci_hit:
	add x4, x4, #4			/* entry 7 instructions back */
	PATCH x4, w16
.Lstep:
	add x2, x2, #4
	b .Lword
.Lnext:
	ldr x10, [x10]
	b .Lmodule
.Ldone:
	dsb ish
	isb
	/* The host places a branch back to OslArm64TransferToKernel after the copy. */
efi_nt_errata_blob_end:
