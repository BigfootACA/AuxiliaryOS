/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/asm.h>
#include"psci-entry-private.h"

.section .text,"ax",@progbits
.balign 16
DECL_ASM_FUNC(kexec_psci_start)
DECL_ASM_FUNC(kexec_psci_install)
	msr daifset, #15
	msr spsel, #1
	msr tpidr_el2, x0
	add x1, x0, #KEXEC_PSCI_SLOT_SIZE
	mov sp, x1
	ldr x1, [x0, #KEXEC_PSCI_SLOT_HEADER]
	ldr x1, [x1, #KEXEC_PSCI_HEADER_VECTORS]
	msr vbar_el2, x1
	mov x1, #(1<<31)
	orr x1, x1, #(1<<19)
	msr hcr_el2, x1
	msr vttbr_el2, xzr
	msr vtcr_el2, xzr
	msr hstr_el2, xzr
	msr cntvoff_el2, xzr
	msr cnthp_ctl_el2, xzr
	mov x1, #3
	msr cnthctl_el2, x1
	mov x1, #0x33ff
	msr cptr_el2, x1
	mrs x1, id_aa64dfr0_el1
	ubfx x1, x1, #8, #4
	mov x2, xzr
	cbz x1, .Lno_pmu
	cmp x1, #15
	b.eq .Lno_pmu
	mrs x1, pmcr_el0
	ubfx x2, x1, #11, #5
.Lno_pmu:
	msr mdcr_el2, x2
	mrs x1, id_aa64pfr0_el1
	ubfx x2, x1, #24, #4
	cbz x2, .Lno_gic_sysreg
	mrs x2, S3_4_C12_C9_5
	orr x2, x2, #1
	orr x2, x2, #8
	msr S3_4_C12_C9_5, x2
	isb
.Lno_gic_sysreg:
	ubfx x2, x1, #32, #4
	cbz x2, .Lno_sve
	mrs x2, cptr_el2
	bic x2, x2, #(1<<8)
	msr cptr_el2, x2
	mov x2, #15
	msr S3_4_C1_C2_0, x2
.Lno_sve:
	mov x1, #1
	str x1, [x0, #KEXEC_PSCI_SLOT_LEVEL]
	dsb sy
	isb
	ret
END_ASM_FUNC(kexec_psci_install)

DECL_ASM_FUNC(kexec_psci_secondary)
	mov x19, x0
	bl kexec_psci_install
	mov x1, #0x800
	movk x1, #0x3050, lsl #16
	msr sctlr_el1, x1
	msr ttbr0_el1, xzr
	msr ttbr1_el1, xzr
	msr vbar_el1, xzr
	msr cntp_ctl_el0, xzr
	msr cntv_ctl_el0, xzr
	ldr x1, [x19, #KEXEC_PSCI_SLOT_ENTRY]
	msr elr_el2, x1
	mov x1, #0x3c5
	msr spsr_el2, x1
	mov x1, #2
	add x2, x19, #KEXEC_PSCI_SLOT_STATE
	stlr x1, [x2]
	ldr x0, [x19, #KEXEC_PSCI_SLOT_CONTEXT]
	dsb sy
	isb
	eret
END_ASM_FUNC(kexec_psci_secondary)

DECL_ASM_FUNC(kexec_psci_sync)
	sub sp, sp, #256
	stp x0, x1, [sp]
	stp x2, x3, [sp, #16]
	stp x4, x5, [sp, #32]
	stp x6, x7, [sp, #48]
	stp x8, x9, [sp, #64]
	stp x10, x11, [sp, #80]
	stp x12, x13, [sp, #96]
	stp x14, x15, [sp, #112]
	stp x16, x17, [sp, #128]
	stp x18, x19, [sp, #144]
	stp x20, x21, [sp, #160]
	stp x22, x23, [sp, #176]
	stp x24, x25, [sp, #192]
	stp x26, x27, [sp, #208]
	stp x28, x29, [sp, #224]
	str x30, [sp, #240]
	mrs x9, esr_el2
	lsr x9, x9, #26
	cmp x9, #0x16
	b.eq .Lunsupported
	cmp x9, #0x17
	b.ne .Lfault
	mrs x9, elr_el2
	add x9, x9, #4
	msr elr_el2, x9
	mov w9, #3
	movk w9, #0x8400, lsl #16
	cmp w0, w9
	b.eq .Lcpu_on32
	movk w9, #0xc400, lsl #16
	cmp w0, w9
	b.eq .Lcpu_on
	mov w9, #2
	movk w9, #0x8400, lsl #16
	cmp w0, w9
	b.ne .Lforward
	mrs x9, tpidr_el2
	str xzr, [x9, #KEXEC_PSCI_SLOT_STATE]
	smc #0
	mrs x9, tpidr_el2
	mov x10, #2
	str x10, [x9, #KEXEC_PSCI_SLOT_STATE]
	b .Lreturn
.Lcpu_on32:
	mov w1, w1
	mov w2, w2
	mov w3, w3
.Lcpu_on:
	mrs x9, tpidr_el2
	ldr x9, [x9, #KEXEC_PSCI_SLOT_HEADER]
	ldp x10, x11, [x9, #KEXEC_PSCI_HEADER_COUNT]
.Lfind_cpu:
	cbz x10, .Linvalid_cpu
	ldr x12, [x11, #KEXEC_PSCI_SLOT_MPIDR]
	cmp x12, x1
	b.eq .Lclaim_cpu
	add x11, x11, #KEXEC_PSCI_SLOT_SIZE
	sub x10, x10, #1
	b .Lfind_cpu
.Lclaim_cpu:
	add x12, x11, #KEXEC_PSCI_SLOT_STATE
.Lclaim_retry:
	ldaxr x13, [x12]
	cbnz x13, .Lalready_on
	mov x13, #1
	stlxr w14, x13, [x12]
	cbnz w14, .Lclaim_retry
	stp x2, x3, [x11, #KEXEC_PSCI_SLOT_ENTRY]
	ldr x12, [x11, #KEXEC_PSCI_SLOT_CALLS]
	add x12, x12, #1
	str x12, [x11, #KEXEC_PSCI_SLOT_CALLS]
	str x11, [sp, #248]
	ldr x2, [x9, #KEXEC_PSCI_HEADER_SECONDARY]
	mov x3, x11
	mov w0, #3
	movk w0, #0xc400, lsl #16
	dsb sy
	smc #0
	ldr x9, [sp, #248]
	str x0, [x9, #KEXEC_PSCI_SLOT_RESULT]
	cbz w0, .Lreturn
	str xzr, [x9, #KEXEC_PSCI_SLOT_STATE]
	b .Lreturn
.Lalready_on:
	clrex
	mov x0, #-4
	cmp x13, #1
	b.ne .Lreturn
	mov x0, #-5
	b .Lreturn
.Linvalid_cpu:
	mov x0, #-2
	b .Lreturn
.Lunsupported:
	/* HVC already advances ELR_EL2 past the instruction. */
	mov x0, #-1
	b .Lreturn
.Lfault:
	mrs x9, tpidr_el2
	mrs x10, esr_el2
	str x10, [x9, #KEXEC_PSCI_SLOT_FAULT_ESR]
	mrs x10, elr_el2
	str x10, [x9, #KEXEC_PSCI_SLOT_FAULT_ELR]
	dsb sy
.Lfault_wait:
	wfe
	b .Lfault_wait
.Lforward:
	smc #0
	stp x1, x2, [sp, #8]
	stp x3, x4, [sp, #24]
	stp x5, x6, [sp, #40]
	stp x7, x8, [sp, #56]
	stp x9, x10, [sp, #72]
	stp x11, x12, [sp, #88]
	stp x13, x14, [sp, #104]
	stp x15, x16, [sp, #120]
	str x17, [sp, #136]
.Lreturn:
	str x0, [sp]
	ldp x0, x1, [sp]
	ldp x2, x3, [sp, #16]
	ldp x4, x5, [sp, #32]
	ldp x6, x7, [sp, #48]
	ldp x8, x9, [sp, #64]
	ldp x10, x11, [sp, #80]
	ldp x12, x13, [sp, #96]
	ldp x14, x15, [sp, #112]
	ldp x16, x17, [sp, #128]
	ldp x18, x19, [sp, #144]
	ldp x20, x21, [sp, #160]
	ldp x22, x23, [sp, #176]
	ldp x24, x25, [sp, #192]
	ldp x26, x27, [sp, #208]
	ldp x28, x29, [sp, #224]
	ldr x30, [sp, #240]
	add sp, sp, #256
	eret
END_ASM_FUNC(kexec_psci_sync)
DECL_ASM_END(kexec_psci_start)
.global kexec_psci_end
kexec_psci_end:
