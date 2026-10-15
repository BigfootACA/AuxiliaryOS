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
kvm_guest_end:
.section .note.GNU-stack,"",@progbits
