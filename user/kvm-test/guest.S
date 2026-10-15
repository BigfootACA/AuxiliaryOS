/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Relocation-free, real AArch64 EL1 code for a userspace KVM VMM. */

.section .rodata,"a",@progbits
.balign 16
.global kvm_guest_start,kvm_guest_end,kvm_guest_load,kvm_guest_store,kvm_guest_spin
kvm_guest_start:
	mrs x10, CurrentEL
	str x10, [x0]
	movi v8.16b, #0x5a
	str q8, [x0, #16]
	mov x3, #35
	add x3, x3, #7
	str x3, [x9]
	ldrsb x4, [x9, #8]
	str x4, [x0, #8]
	str x4, [x9, #16]
	ldrsb w5, [x9, #24]
	str x5, [x9, #32]
	mov x6, #0x1234
	msr contextidr_el1, x6
	isb
	mrs x7, contextidr_el1
	str x7, [x9, #40]
kvm_guest_spin:
	msr daifset, #15
	b .
kvm_guest_load:
	ldr x2, [x1]
	str x2, [x9]
	b kvm_guest_spin
kvm_guest_store:
	str x2, [x1]
	str x2, [x9]
	b kvm_guest_spin
.global kvm_guest_hvc,kvm_guest_smc,kvm_guest_bad_hvc
.global kvm_guest_secondary,kvm_guest_wfi,kvm_guest_wfe
kvm_guest_hvc:
	hvc #0
	str x0, [x9]
	b kvm_guest_spin
kvm_guest_smc:
	smc #0
	str x0, [x9]
	b kvm_guest_spin
kvm_guest_bad_hvc:
	hvc #1
	str x0, [x9]
	b kvm_guest_spin
kvm_guest_secondary:
	mov x9, #0x28000000
	str x0, [x9]
	mrs x2, mpidr_el1
	str x2, [x9, #8]
	movz x0, #2
	movk x0, #0x8400, lsl #16
	hvc #0
	mov x0, #0xbad
	str x0, [x9, #16]
	b kvm_guest_spin
kvm_guest_wfi:
	wfi
	str x0, [x9]
	b kvm_guest_spin
kvm_guest_wfe:
	wfe
	str x0, [x9]
	b kvm_guest_spin
.global kvm_guest_irq_wait,kvm_guest_irq_after,kvm_guest_irq_active,kvm_guest_irq_loop
.global kvm_guest_irq_masked,kvm_guest_vtimer,kvm_guest_ptimer,kvm_guest_counters
.global kvm_guest_ptval,kvm_guest_vtval,kvm_guest_vectors
kvm_guest_irq_wait:
	adr x10, kvm_guest_vectors
	msr vbar_el1, x10
	isb
	msr daifclr, #3
	wfi
kvm_guest_irq_after:
	mov x23, #0x71
	str x23, [x9]
	b kvm_guest_spin
kvm_guest_irq_active:
	adr x10, kvm_guest_vectors
	msr vbar_el1, x10
	isb
	msr daifclr, #3
	mov x23, #0
kvm_guest_irq_loop:
	add x23, x23, #1
	b kvm_guest_irq_loop
kvm_guest_irq_masked:
	adr x10, kvm_guest_vectors
	msr vbar_el1, x10
	isb
	msr daifset, #3
	wfi
	mov x23, #0x72
	str x23, [x9]
	b kvm_guest_spin
kvm_guest_vtimer:
	adr x10, kvm_guest_vectors
	msr vbar_el1, x10
	isb
	msr daifclr, #3
	mrs x10, cntvct_el0
	mrs x11, cntfrq_el0
	mov x12, #20
	udiv x11, x11, x12
	add x10, x10, x11
	msr cntv_cval_el0, x10
	mov x10, #1
	msr cntv_ctl_el0, x10
	isb
	wfi
	mov x23, #0x73
	str x23, [x9]
	b kvm_guest_spin
kvm_guest_ptimer:
	adr x10, kvm_guest_vectors
	msr vbar_el1, x10
	isb
	msr daifclr, #3
	mrs x10, cntpct_el0
	mrs x11, cntfrq_el0
	mov x12, #20
	udiv x11, x11, x12
	add x10, x10, x11
	msr cntp_cval_el0, x10
	mov x10, #1
	msr cntp_ctl_el0, x10
	isb
	wfi
	mov x23, #0x74
	str x23, [x9]
	b kvm_guest_spin
kvm_guest_counters:
	mrs x10, cntpct_el0
	mrs x11, cntvct_el0
	mrs x12, cntfrq_el0
	str x10, [x9]
	str x11, [x9, #8]
	str x12, [x9, #16]
	b kvm_guest_spin
kvm_guest_ptval:
	mov x10, #-100
	msr cntp_tval_el0, x10
	mrs x11, cntp_tval_el0
	str x11, [x9]
	b kvm_guest_spin
kvm_guest_vtval:
	mov x10, #-100
	msr cntv_tval_el0, x10
	mrs x11, cntv_tval_el0
	str x11, [x9]
	b kvm_guest_spin
.global kvm_guest_be_mmio
kvm_guest_be_mmio:
	ldr x2, [x9]
	str x2, [x9, #8]
	b kvm_guest_spin
.Lfixture_irq:
	mov x20, #1
	b .Lfixture_interrupt
.Lfixture_fiq:
	mov x20, #2
.Lfixture_interrupt:
	msr cntv_ctl_el0, xzr
	msr cntp_ctl_el0, xzr
	isb
	str x20, [x9, #0x80]
	eret
.Lfixture_exception:
	mrs x20, esr_el1
	str x20, [x9, #0x88]
	b kvm_guest_spin

.balign 2048
kvm_guest_vectors:
.macro fixture_vector target
	b \target
	.balign 128
.endm
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_irq
	fixture_vector .Lfixture_fiq
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_irq
	fixture_vector .Lfixture_fiq
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_irq
	fixture_vector .Lfixture_fiq
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_exception
	fixture_vector .Lfixture_irq
	fixture_vector .Lfixture_fiq
	fixture_vector .Lfixture_exception
kvm_guest_end:
.section .note.GNU-stack,"",@progbits
