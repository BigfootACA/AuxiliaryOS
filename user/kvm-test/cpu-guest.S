/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Real ID/cache reads and a live S1 remapping across Stage-2 exits. */
.section .rodata,"a",@progbits
.balign 16
.global kvm_cpu_guest_start,kvm_cpu_guest_end,kvm_cpu_guest_ids,kvm_cpu_guest_mmu
.global kvm_cpu_guest_modify,kvm_cpu_guest_modified
.global kvm_cpu_guest_patch99,kvm_cpu_guest_patch123,kvm_cpu_guest_patch45
kvm_cpu_guest_start:
kvm_cpu_guest_ids:
	mrs x10, midr_el1
	str x10, [x0]
	mrs x10, revidr_el1
	str x10, [x0, #8]
	mrs x10, ctr_el0
	str x10, [x0, #16]
	mrs x10, dczid_el0
	str x10, [x0, #24]
	mrs x10, clidr_el1
	str x10, [x0, #32]
	mrs x10, id_aa64pfr0_el1
	str x10, [x0, #40]
	mrs x10, id_aa64pfr1_el1
	str x10, [x0, #48]
	mrs x10, id_aa64dfr0_el1
	str x10, [x0, #56]
	mrs x10, id_aa64isar0_el1
	str x10, [x0, #64]
	mrs x10, id_aa64isar1_el1
	str x10, [x0, #72]
	mrs x10, id_aa64mmfr0_el1
	str x10, [x0, #80]
	msr csselr_el1, x3
	isb
	mrs x10, ccsidr_el1
	str x10, [x0, #88]
	mov x10, #0x1000
	msr mdscr_el1, x10
	mrs x10, mdscr_el1
	str x10, [x0, #96]
	msr mdccint_el1, xzr
	mov x10, #1
	msr oslar_el1, x10
	mrs x10, oslsr_el1
	str x10, [x0, #104]
	msr oslar_el1, xzr
	mrs x10, oslsr_el1
	str x10, [x0, #112]
	msr osdlr_el1, xzr
	mrs x10, osdlr_el1
	str x10, [x0, #120]
	mov x10, #0
	dc ivac, x0
	dc isw, x10
	dc csw, x10
	dc cisw, x10
	dc cvac, x0
	dc cvau, x0
	dc civac, x0
	ic iallu
	ic ialluis
	ic ivau, x0
	dsb sy
	isb
	str x10, [x9]
	b .
kvm_cpu_guest_mmu:
	/* Establish an unrelated HPFAR, then fault through a virtual alias. */
	str xzr, [x9]
	str x4, [x0]
	ldr x10, [x0]
	str x10, [x9, #8]
	mrs x10, par_el1
	str x10, [x9, #16]
	/* Break before make; invalidate the old alias with the guest's VMID. */
	str xzr, [x1]
	dc cvac, x1
	dc cvau, x1
	ic ivau, x1
	ic ialluis
	dsb ishst
	tlbi vmalle1is
	dsb ish
	str x2, [x1]
	dsb ishst
	lsr x10, x0, #12
	tlbi vae1is, x10
	tlbi aside1is, xzr
	tlbi vaae1is, x10
	tlbi vale1is, x10
	tlbi vaale1is, x10
	tlbi vmalle1
	dsb ish
	isb
	ldr x10, [x0]
	str x10, [x9, #24]
	mrs x10, par_el1
	str x10, [x9, #32]
	b .
kvm_cpu_guest_modify:
	adr x11, kvm_cpu_guest_modified
	adr x12, kvm_cpu_guest_patch99
	ldr w12, [x12]
	str w12, [x11]
	dsb sy
	isb
kvm_cpu_guest_modified:
	mov x10, #17
	str x10, [x9]
	b .
kvm_cpu_guest_patch99:
	mov x10, #99
kvm_cpu_guest_patch123:
	mov x10, #123
kvm_cpu_guest_patch45:
	mov x10, #45
kvm_cpu_guest_end:
