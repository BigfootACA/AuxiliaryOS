/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Relocation-free code copied into guest RAM, never called by the host. */

#include<asm.h>
#include<hyp.h>
#include<errno.h>
#include<kernel/core/asm.h>

.section .text,"ax",@progbits

/* AAPCS64's d8/d9 must survive the entire host -> guest -> host call. */
DECL_ASM_FUNC(native_host_abi_run)
	stp x19, x30, [sp, #-48]!
	stp d8, d9, [sp, #16]
	str x18, [sp, #32]
	ldr x19, =0x1122334455667788
	mov x18, x19
	fmov d8, x19
	mvn x9, x19
	fmov d9, x9
	bl arm64_native_vcpu_run
	cmp x18, x19
	b.ne .Lnative_bad_fp
	fmov x9, d8
	cmp x9, x19
	b.ne .Lnative_bad_fp
	fmov x9, d9
	mvn x10, x19
	cmp x9, x10
	b.eq .Lnative_host_return
.Lnative_bad_fp:
	mov x0, #EIO
.Lnative_host_return:
	ldp d8, d9, [sp, #16]
	ldr x18, [sp, #32]
	ldp x19, x30, [sp], #48
	ret
END_ASM_FUNC(native_host_abi_run)

.section .rodata,"a",@progbits
.balign 16
.global native_fixture_start, native_fixture_end
.global native_fixture_basic, native_fixture_resume, native_fixture_load
.global native_fixture_store, native_fixture_fetch, native_fixture_private_hvc
.global native_fixture_sysreg, native_fixture_wfx, native_fixture_smc
.global native_fixture_loop, native_fixture_counter
.global native_fixture_pmccntr_el0
.global native_fixture_mmu
.global native_fixture_signal_loop
.global native_fixture_cache_loop
.global native_fixture_tlbi_loop

native_fixture_start:
	b native_fixture_basic
native_fixture_cache_loop:
	dc ivac, x0
	b native_fixture_cache_loop
native_fixture_tlbi_loop:
	msr daifset, #15
	tlbi vmalle1is
	tlbi vae1is, x0
	tlbi aside1is, x1
	tlbi vale1, x2
	b native_fixture_tlbi_loop
native_fixture_basic:
	mrs x9, CurrentEL
	str x9, [x0]
	add x10, x2, x3
	str x10, [x0, #8]
	msr tpidr_el0, x10
	msr tpidrro_el0, x10
	msr tpidr_el1, x10
	movi v0.16b, #0xa5
	movi v8.16b, #0x5a
	str q0, [x0, #16]
	str q8, [x0, #32]
	stp x2, x3, [sp, #-16]!
	ldp x12, x13, [sp], #16
	mov x11, #42
	hvc #0x1234
native_fixture_resume:
	add x11, x11, #1
	hvc #0x5678
	b native_fixture_resume

native_fixture_load:
	ldr x2, [x1]
	hvc #0x2345

native_fixture_store:
	str x2, [x1]
	hvc #0x2345

native_fixture_fetch:
	br x1

native_fixture_private_hvc:
	hvc #HYP_HVC_IMM
	b native_fixture_private_hvc

native_fixture_sysreg:
	mrs x2, id_aa64pfr0_el1
	hvc #0x3456

native_fixture_pmccntr_el0:
	mrs x2, pmccntr_el0
	hvc #0x789a

native_fixture_mmu:
	msr sctlr_el1, x1
	hvc #0x3456

native_fixture_wfx:
	wfi
	wfe
	hvc #0x4567

native_fixture_smc:
	smc #0
	hvc #0x4567

native_fixture_loop:
	msr daifset, #15
	b .

native_fixture_signal_loop:
	str x2, [x0]
	dmb sy
	msr daifset, #15
	b .

native_fixture_counter:
	add x19, x19, #1
	hvc #0x6789
	b native_fixture_counter
native_fixture_end:

.balign 16
.global native_cache_probe_start,native_cache_probe_end,native_cache_patch,native_cache_poc_only
.global native_cache_setway
native_cache_probe_start:
	mov x19, #17
	str x19, [x0]
native_cache_poc_only:
	dc cvac, x0
	dc civac, x0
	dsb ish
	ldr x19, [x0]
	hvc #HYP_HVC_IMM
	b .
native_cache_setway:
	dc cisw, xzr
	dc cisw, xzr
	hvc #HYP_HVC_IMM
	b .
native_cache_probe_end:
native_cache_patch:
	mov x19, #29

.section .note.GNU-stack,"",@progbits
