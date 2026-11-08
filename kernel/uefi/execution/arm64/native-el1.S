/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native EL1 firmware entry and exit.
 *
 * efi_native_enter saves the kernel's EL1 state, installs the firmware
 * context's TTBR0 and jumps to the entry code in the identity-mapped copy of
 * the page pair below. That code loads the remaining firmware state and
 * erets to EL1. The firmware context's vectors are in the same copy: an
 * exception taken with them installed stores the firmware state, restores
 * the kernel's and returns from efi_native_enter.
 *
 * Firmware runs at EL1 against user-accessible mappings. Disable PAN for the
 * firmware call and restore the kernel policy on return.
 */

#include<kernel/core/asm.h>
#include"native-el1.h"

.arch armv8.1-a

.section .text,"ax",@progbits
.balign 16
DECL_ASM_FUNC(efi_native_enter)
	stp x29, x30, [sp, #-16]!
	mov x29, sp
	add x9, x1, #EFI_NATIVE_HOST_X19
	stp x19, x20, [x9]
	stp x21, x22, [x9, #16]
	stp x23, x24, [x9, #32]
	stp x25, x26, [x9, #48]
	stp x27, x28, [x9, #64]
	mrs x9, ttbr0_el1
	str x9, [x1, #EFI_NATIVE_HOST_TTBR0]
	mrs x9, ttbr1_el1
	str x9, [x1, #EFI_NATIVE_HOST_TTBR1]
	mrs x9, tcr_el1
	str x9, [x1, #EFI_NATIVE_HOST_TCR]
	mrs x9, mair_el1
	str x9, [x1, #EFI_NATIVE_HOST_MAIR]
	mrs x9, sctlr_el1
	str x9, [x1, #EFI_NATIVE_HOST_SCTLR]
	mrs x9, vbar_el1
	str x9, [x1, #EFI_NATIVE_HOST_VBAR]
	mrs x9, tpidr_el1
	str x9, [x1, #EFI_NATIVE_HOST_TPIDR]
	mrs x9, sp_el0
	str x9, [x1, #EFI_NATIVE_HOST_SP_EL0]
	mrs x9, cpacr_el1
	str x9, [x1, #EFI_NATIVE_HOST_CPACR]
	/* PAN exists from Armv8.1: ID_AA64MMFR1_EL1.PAN, bits 23:20. */
	mrs x9, id_aa64mmfr1_el1
	ubfx x9, x9, #20, #4
	cbz x9, 1f
	mrs x9, pan
	orr x9, x9, #1
1:	str x9, [x1, #EFI_NATIVE_HOST_PAN]
	tbz x9, #0, 2f
	msr pan, #0
2:
	adr x9, .Lefi_native_return
	str x9, [x1, #EFI_NATIVE_HOST_RESUME]
	/* The return path finds the data page again on the kernel stack. */
	str x1, [sp, #-16]!
	mov x9, sp
	str x9, [x1, #EFI_NATIVE_HOST_SP]
	msr ttbr0_el1, x2
	isb
	tlbi vmalle1
	dsb nsh
	isb
	br x0
.Lefi_native_return:
	ldr x1, [sp], #16
	ldr x9, [x1, #EFI_NATIVE_HOST_TTBR0]
	msr ttbr0_el1, x9
	isb
	tlbi vmalle1
	dsb nsh
	isb
	/* Bit 0 marks a saved PAN; bit 22 is the value to restore. */
	ldr x9, [x1, #EFI_NATIVE_HOST_PAN]
	tbz x9, #0, 1f
	tbz x9, #22, 2f
	msr pan, #1
	b 1f
2:	msr pan, #0
1:
	add x9, x1, #EFI_NATIVE_HOST_X19
	ldp x19, x20, [x9]
	ldp x21, x22, [x9, #16]
	ldp x23, x24, [x9, #32]
	ldp x25, x26, [x9, #48]
	ldp x27, x28, [x9, #64]
	ldp x29, x30, [sp], #16
	ret
END_ASM_FUNC(efi_native_enter)

/* The page pair; copied, never executed here. Only PC-relative addressing. */
.section .rodata.efi_native,"a",@progbits
.balign 4096
.global efi_native_blob
efi_native_blob:

.macro efi_native_vector index
	.balign 0x80
	msr tpidrro_el0, x0
	adr x0, efi_native_frame
	stp x1, x2, [x0, #EFI_NATIVE_X+8]
	mov x1, #\index
	b efi_native_exit
.endm

	efi_native_vector 0
	efi_native_vector 1
	efi_native_vector 2
	efi_native_vector 3
	efi_native_vector 4
	efi_native_vector 5
	efi_native_vector 6
	efi_native_vector 7
	efi_native_vector 8
	efi_native_vector 9
	efi_native_vector 10
	efi_native_vector 11
	efi_native_vector 12
	efi_native_vector 13
	efi_native_vector 14
	efi_native_vector 15

.balign 0x800
efi_native_guest_entry:
	adr x0, efi_native_frame
	ldr x1, [x0, #EFI_NATIVE_MAIR]
	msr mair_el1, x1
	ldr x1, [x0, #EFI_NATIVE_TCR]
	msr tcr_el1, x1
	ldr x1, [x0, #EFI_NATIVE_TTBR1]
	msr ttbr1_el1, x1
	ldr x1, [x0, #EFI_NATIVE_SCTLR]
	msr sctlr_el1, x1
	isb
	tlbi vmalle1
	dsb nsh
	isb
	ldr x1, [x0, #EFI_NATIVE_VBAR]
	msr vbar_el1, x1
	ldr x1, [x0, #EFI_NATIVE_TPIDR]
	msr tpidr_el1, x1
	ldr x1, [x0, #EFI_NATIVE_SP_EL0]
	msr sp_el0, x1
	ldr x1, [x0, #EFI_NATIVE_CPACR]
	msr cpacr_el1, x1
	isb
	ldr x1, [x0, #EFI_NATIVE_PC]
	msr elr_el1, x1
	ldr x1, [x0, #EFI_NATIVE_PSTATE]
	msr spsr_el1, x1
	add x1, x0, #EFI_NATIVE_Q
	ldp q0, q1, [x1, #0]
	ldp q2, q3, [x1, #32]
	ldp q4, q5, [x1, #64]
	ldp q6, q7, [x1, #96]
	ldp q8, q9, [x1, #128]
	ldp q10, q11, [x1, #160]
	ldp q12, q13, [x1, #192]
	ldp q14, q15, [x1, #224]
	ldp q16, q17, [x1, #256]
	ldp q18, q19, [x1, #288]
	ldp q20, q21, [x1, #320]
	ldp q22, q23, [x1, #352]
	ldp q24, q25, [x1, #384]
	ldp q26, q27, [x1, #416]
	ldp q28, q29, [x1, #448]
	ldp q30, q31, [x1, #480]
	ldr x1, [x0, #EFI_NATIVE_FPSR]
	msr fpsr, x1
	ldr x1, [x0, #EFI_NATIVE_FPCR]
	msr fpcr, x1
	ldr x1, [x0, #EFI_NATIVE_SP]
	mov sp, x1
	ldp x2, x3, [x0, #EFI_NATIVE_X+16]
	ldp x4, x5, [x0, #EFI_NATIVE_X+32]
	ldp x6, x7, [x0, #EFI_NATIVE_X+48]
	ldp x8, x9, [x0, #EFI_NATIVE_X+64]
	ldp x10, x11, [x0, #EFI_NATIVE_X+80]
	ldp x12, x13, [x0, #EFI_NATIVE_X+96]
	ldp x14, x15, [x0, #EFI_NATIVE_X+112]
	ldp x16, x17, [x0, #EFI_NATIVE_X+128]
	ldp x18, x19, [x0, #EFI_NATIVE_X+144]
	ldp x20, x21, [x0, #EFI_NATIVE_X+160]
	ldp x22, x23, [x0, #EFI_NATIVE_X+176]
	ldp x24, x25, [x0, #EFI_NATIVE_X+192]
	ldp x26, x27, [x0, #EFI_NATIVE_X+208]
	ldp x28, x29, [x0, #EFI_NATIVE_X+224]
	ldr x30, [x0, #EFI_NATIVE_X+240]
	ldr x1, [x0, #EFI_NATIVE_X+8]
	ldr x0, [x0, #EFI_NATIVE_X]
	eret

/* x0: firmware state, x1: vector index; x1 and x2 are already stored. */
efi_native_exit:
	str x1, [x0, #EFI_NATIVE_VECTOR]
	stp x3, x4, [x0, #EFI_NATIVE_X+24]
	stp x5, x6, [x0, #EFI_NATIVE_X+40]
	stp x7, x8, [x0, #EFI_NATIVE_X+56]
	stp x9, x10, [x0, #EFI_NATIVE_X+72]
	stp x11, x12, [x0, #EFI_NATIVE_X+88]
	stp x13, x14, [x0, #EFI_NATIVE_X+104]
	stp x15, x16, [x0, #EFI_NATIVE_X+120]
	stp x17, x18, [x0, #EFI_NATIVE_X+136]
	stp x19, x20, [x0, #EFI_NATIVE_X+152]
	stp x21, x22, [x0, #EFI_NATIVE_X+168]
	stp x23, x24, [x0, #EFI_NATIVE_X+184]
	stp x25, x26, [x0, #EFI_NATIVE_X+200]
	stp x27, x28, [x0, #EFI_NATIVE_X+216]
	stp x29, x30, [x0, #EFI_NATIVE_X+232]
	mrs x1, tpidrro_el0
	str x1, [x0, #EFI_NATIVE_X]
	mov x1, sp
	str x1, [x0, #EFI_NATIVE_SP]
	mrs x1, sp_el0
	str x1, [x0, #EFI_NATIVE_SP_EL0]
	mrs x1, elr_el1
	str x1, [x0, #EFI_NATIVE_PC]
	mrs x1, spsr_el1
	str x1, [x0, #EFI_NATIVE_PSTATE]
	mrs x1, esr_el1
	str x1, [x0, #EFI_NATIVE_ESR]
	mrs x1, far_el1
	str x1, [x0, #EFI_NATIVE_FAR]
	mrs x1, ttbr0_el1
	str x1, [x0, #EFI_NATIVE_TTBR0]
	mrs x1, ttbr1_el1
	str x1, [x0, #EFI_NATIVE_TTBR1]
	mrs x1, tcr_el1
	str x1, [x0, #EFI_NATIVE_TCR]
	mrs x1, mair_el1
	str x1, [x0, #EFI_NATIVE_MAIR]
	mrs x1, sctlr_el1
	str x1, [x0, #EFI_NATIVE_SCTLR]
	mrs x1, vbar_el1
	str x1, [x0, #EFI_NATIVE_VBAR]
	mrs x1, tpidr_el1
	str x1, [x0, #EFI_NATIVE_TPIDR]
	mrs x1, cpacr_el1
	str x1, [x0, #EFI_NATIVE_CPACR]
	add x1, x0, #EFI_NATIVE_Q
	stp q0, q1, [x1, #0]
	stp q2, q3, [x1, #32]
	stp q4, q5, [x1, #64]
	stp q6, q7, [x1, #96]
	stp q8, q9, [x1, #128]
	stp q10, q11, [x1, #160]
	stp q12, q13, [x1, #192]
	stp q14, q15, [x1, #224]
	stp q16, q17, [x1, #256]
	stp q18, q19, [x1, #288]
	stp q20, q21, [x1, #320]
	stp q22, q23, [x1, #352]
	stp q24, q25, [x1, #384]
	stp q26, q27, [x1, #416]
	stp q28, q29, [x1, #448]
	stp q30, q31, [x1, #480]
	mrs x1, fpsr
	str x1, [x0, #EFI_NATIVE_FPSR]
	mrs x1, fpcr
	str x1, [x0, #EFI_NATIVE_FPCR]
	/* The identity copy stays reachable through the firmware TTBR0 until the
	 * kernel side restores its own. */
	ldr x1, [x0, #EFI_NATIVE_HOST_MAIR]
	msr mair_el1, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_TCR]
	msr tcr_el1, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_TTBR1]
	msr ttbr1_el1, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_SCTLR]
	msr sctlr_el1, x1
	isb
	tlbi vmalle1
	dsb nsh
	isb
	ldr x1, [x0, #EFI_NATIVE_HOST_VBAR]
	msr vbar_el1, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_TPIDR]
	msr tpidr_el1, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_SP_EL0]
	msr sp_el0, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_CPACR]
	msr cpacr_el1, x1
	isb
	ldr x1, [x0, #EFI_NATIVE_HOST_SP]
	mov sp, x1
	ldr x1, [x0, #EFI_NATIVE_HOST_RESUME]
	br x1

.balign 4096
efi_native_frame:
	.space 4096
.global efi_native_blob_end
efi_native_blob_end:
