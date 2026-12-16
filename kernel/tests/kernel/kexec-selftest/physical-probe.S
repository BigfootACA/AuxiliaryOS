/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<kernel/core/asm.h>
#include"physical-probe.h"
#include"../../../kexec/arm64/handoff-private.h"
#include"../../../uefi/retained/image/retained-state.h"

#if defined(KEXEC_PROBE_EL2)
#define kexec_physical_probe_start kexec_physical_el2_probe_start
#define kexec_physical_probe_end kexec_physical_el2_probe_end
#define kexec_physical_probe_fault_start kexec_physical_el2_probe_fault_start
#define kexec_physical_probe_fault_end kexec_physical_el2_probe_fault_end
#define kexec_runtime_notify_start kexec_runtime_el2_notify_start
#define kexec_runtime_notify_end kexec_runtime_el2_notify_end
#define PROBE_SCTLR sctlr_el2
#define PROBE_TTBR0 ttbr0_el2
#define PROBE_TCR tcr_el2
#define PROBE_TLBI alle2
#define PROBE_TRANSLATE s1e2w
#define PROBE_CONDUIT smc
#define PROBE_CURRENT_EL 8
#else
#if defined(KEXEC_PROBE_SMC)
#define kexec_physical_probe_start kexec_physical_smc_probe_start
#define kexec_physical_probe_end kexec_physical_smc_probe_end
#define kexec_physical_probe_fault_start kexec_physical_smc_probe_fault_start
#define kexec_physical_probe_fault_end kexec_physical_smc_probe_fault_end
#define kexec_runtime_notify_start kexec_runtime_smc_notify_start
#define kexec_runtime_notify_end kexec_runtime_smc_notify_end
#define PROBE_CONDUIT smc
#else
#define PROBE_CONDUIT hvc
#define kexec_physical_probe_fault_start kexec_physical_probe_fault_start
#define kexec_physical_probe_fault_end kexec_physical_probe_fault_end
#endif
#define PROBE_SCTLR sctlr_el1
#define PROBE_TTBR0 ttbr0_el1
#define PROBE_TCR tcr_el1
#define PROBE_TLBI vmalle1
#define PROBE_TRANSLATE s1e1w
#define PROBE_CURRENT_EL 4
#endif

.section .text,"ax",@progbits
.macro probe_runtime_call
	/* UEFI reserves x18 for the caller's platform state (Windows PCR). */
	mov x18, #0x5a18
	blr x16
	mov x17, #0x5a18
	cmp x18, x17
	b.ne .Lprobe_fail
.endm

.macro probe_bridge_hvc failure
#if defined(KEXEC_PROBE_SMC)&&!defined(KEXEC_PROBE_EL2)
	movz x0, #0x8400, lsl #16
	mov x1, #0x5a01
	mov x9, #0x5a09
	mov x18, #0x5a18
	cmp xzr, x1
	hvc #0
	cmn x0, #1
	b.ne \failure
	mov x0, #0x5a01
	cmp x1, x0
	b.ne \failure
	mov x0, #0x5a09
	cmp x9, x0
	b.ne \failure
	mov x0, #0x5a18
	cmp x18, x0
	b.ne \failure
#endif
.endm

.balign 16
DECL_ASM_FUNC(kexec_physical_probe_start)
	sub sp, sp, #KEXEC_PROBE_FRAME_SIZE
	stp x0, x1, [sp, #0]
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
	add x1, sp, #KEXEC_PROBE_FRAME_SIZE
	str x1, [sp, #KEXEC_PROBE_SP_OFFSET]
	stp q0, q1, [sp, #KEXEC_PROBE_Q_OFFSET(0)]
	stp q2, q3, [sp, #KEXEC_PROBE_Q_OFFSET(2)]
	stp q4, q5, [sp, #KEXEC_PROBE_Q_OFFSET(4)]
	stp q6, q7, [sp, #KEXEC_PROBE_Q_OFFSET(6)]
	stp q8, q9, [sp, #KEXEC_PROBE_Q_OFFSET(8)]
	stp q10, q11, [sp, #KEXEC_PROBE_Q_OFFSET(10)]
	stp q12, q13, [sp, #KEXEC_PROBE_Q_OFFSET(12)]
	stp q14, q15, [sp, #KEXEC_PROBE_Q_OFFSET(14)]
	stp q16, q17, [sp, #KEXEC_PROBE_Q_OFFSET(16)]
	stp q18, q19, [sp, #KEXEC_PROBE_Q_OFFSET(18)]
	stp q20, q21, [sp, #KEXEC_PROBE_Q_OFFSET(20)]
	stp q22, q23, [sp, #KEXEC_PROBE_Q_OFFSET(22)]
	stp q24, q25, [sp, #KEXEC_PROBE_Q_OFFSET(24)]
	stp q26, q27, [sp, #KEXEC_PROBE_Q_OFFSET(26)]
	stp q28, q29, [sp, #KEXEC_PROBE_Q_OFFSET(28)]
	stp q30, q31, [sp, #KEXEC_PROBE_Q_OFFSET(30)]
	mrs x1, nzcv
	str x1, [sp, #KEXEC_PROBE_NZCV_OFFSET]
	mrs x1, PROBE_SCTLR
	str x1, [sp, #KEXEC_PROBE_SCTLR_OFFSET]
	mrs x1, CurrentEL
	str x1, [sp, #KEXEC_PROBE_EL_OFFSET]
	mrs x1, daif
	str x1, [sp, #KEXEC_PROBE_DAIF_OFFSET]
	mrs x1, fpsr
	str x1, [sp, #KEXEC_PROBE_FPSR_OFFSET]
	mrs x1, fpcr
	str x1, [sp, #KEXEC_PROBE_FPCR_OFFSET]
	mov x19, x0
	add x1, x19, #KEXEC_ARM64_X_OFFSET(0)
	mov x2, sp
	mov x3, #31
.Lprobe_gpr:
	ldr x4, [x1], #8
	ldr x5, [x2], #8
	cmp x4, x5
	b.ne .Lprobe_fail
	subs x3, x3, #1
	b.ne .Lprobe_gpr
	add x1, x19, #KEXEC_ARM64_Q_OFFSET(0)
	add x2, sp, #KEXEC_PROBE_Q_OFFSET(0)
	mov x3, #64
.Lprobe_simd:
	ldr x4, [x1], #8
	ldr x5, [x2], #8
	cmp x4, x5
	b.ne .Lprobe_fail
	subs x3, x3, #1
	b.ne .Lprobe_simd
	ldr x1, [x19, #KEXEC_ARM64_SP_OFFSET]
	ldr x2, [sp, #KEXEC_PROBE_SP_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr x1, [x19, #KEXEC_ARM64_NZCV_OFFSET]
	ldr x2, [sp, #KEXEC_PROBE_NZCV_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr w1, [x19, #KEXEC_ARM64_FPSR_OFFSET]
	ldr x2, [sp, #KEXEC_PROBE_FPSR_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr w1, [x19, #KEXEC_ARM64_FPCR_OFFSET]
	ldr x2, [sp, #KEXEC_PROBE_FPCR_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr x1, [sp, #KEXEC_PROBE_EL_OFFSET]
	cmp x1, #PROBE_CURRENT_EL
	b.ne .Lprobe_fail
	ldr x1, [sp, #KEXEC_PROBE_DAIF_OFFSET]
	cmp x1, #0x3c0
	b.ne .Lprobe_fail
	ldr x1, [sp, #KEXEC_PROBE_SCTLR_OFFSET]
	mov x2, #0x1005 /* M, C, I */
	tst x1, x2
	b.ne .Lprobe_fail
#if !defined(KEXEC_PROBE_EL2)
	ldr x1, [x19, #KEXEC_PROBE_RUNTIME_VECTORS_OFFSET]
	mrs x2, vbar_el1
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr x1, [x19, #KEXEC_PROBE_FAULT_MODE_OFFSET]
	cbnz x1, .Lprobe_after_native_counter
	/* Counter access remains native after continuation. */
	mrs x3, cntvct_el0
	mrs x4, cntfrq_el0
	add x3, x3, x4
.Lprobe_after_native_counter:
#endif
#if defined(KEXEC_PROBE_EL2)
	/* Ordinary EL2 retains a genuinely separate EL1 bank. Deliberately
	 * different roots, attributes and vectors detect accidental aliasing. */
	mrs x1, ttbr0_el1
	ldr x2, [x19, #KEXEC_PROBE_EL1_ROOT_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	mrs x1, ttbr0_el2
	ldr x2, [x19, #KEXEC_PROBE_EL2_ROOT_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	mrs x1, mair_el1
	ldr x2, [x19, #KEXEC_PROBE_EL1_MAIR_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	mrs x1, mair_el2
	ldr x2, [x19, #KEXEC_PROBE_EL2_MAIR_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	mrs x1, vbar_el1
	ldr x2, [x19, #KEXEC_PROBE_EL1_VBAR_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	mrs x1, vbar_el2
	ldr x2, [x19, #KEXEC_PROBE_EL2_VBAR_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	mrs x1, cntpct_el0
	mrs x2, cntpct_el0
	cmp x2, x1
	b.lo .Lprobe_fail
#endif
	probe_bridge_hvc .Lprobe_fail
	ldr x1, [x19, #KEXEC_PROBE_DATA_OFFSET]
	mov x2, #0
.Lprobe_payload:
	ldrb w3, [x1, x2]
	cmp x2, #64
	b.hs .Lprobe_bss
	cmp w3, #KEXEC_PROBE_MARKER
	b.ne .Lprobe_fail
	b .Lprobe_byte_done
.Lprobe_bss:
	cbnz w3, .Lprobe_fail
.Lprobe_byte_done:
	add x2, x2, #1
	cmp x2, #0x3000
	b.lo .Lprobe_payload
	ldr x24, [x19, #KEXEC_PROBE_CPU_COUNT_OFFSET]
	mov x25, #0
.Lprobe_cpu:
	cmp x25, x24
	b.hs .Lprobe_all_cpus
	add x26, x19, #KEXEC_PROBE_CPU_IDS_OFFSET
	ldr x1, [x26, x25, lsl #3]
	movz x0, #(KEXEC_PROBE_PSCI_AFFINITY_INFO&0xffff)
	movk x0, #(KEXEC_PROBE_PSCI_AFFINITY_INFO>>16), lsl #16
	mov x2, #0
	PROBE_CONDUIT #0
	cmp x0, #KEXEC_PROBE_AFFINITY_OFF
	b.ne .Lprobe_fail
	/* A new OS must be able to start the CPUs again, not just observe OFF. */
	ldr x1, [x26, x25, lsl #3]
	adr x2, .Lprobe_secondary
	add x3, x19, #KEXEC_PROBE_MAILBOX_OFFSET
	add x3, x3, x25, lsl #3
	movz x0, #(KEXEC_PROBE_PSCI_CPU_ON&0xffff)
	movk x0, #(KEXEC_PROBE_PSCI_CPU_ON>>16), lsl #16
	PROBE_CONDUIT #0
	cbnz x0, .Lprobe_fail
	mrs x27, cntvct_el0
	mrs x28, cntfrq_el0
	add x27, x27, x28
.Lprobe_mailbox:
	add x1, x19, #KEXEC_PROBE_MAILBOX_OFFSET
	add x1, x1, x25, lsl #3
	ldar x2, [x1]
	mov x3, #KEXEC_PROBE_AP_MARKER
	cmp x2, x3
	b.eq .Lprobe_restarted
	cbnz x2, .Lprobe_fail
	mrs x2, cntvct_el0
	cmp x2, x27
	b.hs .Lprobe_fail
	yield
	b .Lprobe_mailbox
.Lprobe_restarted:
	ldr x1, [x26, x25, lsl #3]
	movz x0, #(KEXEC_PROBE_PSCI_AFFINITY_INFO&0xffff)
	movk x0, #(KEXEC_PROBE_PSCI_AFFINITY_INFO>>16), lsl #16
	mov x2, #0
	PROBE_CONDUIT #0
	cmp x0, #KEXEC_PROBE_AFFINITY_OFF
	b.eq .Lprobe_next_cpu
	mrs x2, cntvct_el0
	cmp x2, x27
	b.hs .Lprobe_fail
	yield
	b .Lprobe_restarted
.Lprobe_next_cpu:
	add x25, x25, #1
	b .Lprobe_cpu
.Lprobe_all_cpus:
	add x0, x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET
	add x1, x19, #KEXEC_PROBE_CAPS_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_TIME_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldrh w1, [x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET]
	cmp w1, #1900
	b.lo .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_CAPS_OUTPUT_OFFSET]
	cmp w1, #1
	b.ne .Lprobe_fail
	add x0, x19, #KEXEC_PROBE_VARIABLE_NAME_OFFSET
	add x1, x19, #KEXEC_PROBE_VARIABLE_GUID_OFFSET
	mov x2, #0
	add x3, x19, #KEXEC_PROBE_VARIABLE_SIZE_OFFSET
	add x4, x19, #KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_VARIABLE_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET]
	movz w2, #(KEXEC_PROBE_VARIABLE_VALUE&0xffff)
	movk w2, #(KEXEC_PROBE_VARIABLE_VALUE>>16), lsl #16
	cmp w1, w2
	b.ne .Lprobe_fail
	add x0, x19, #KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_MONOTONIC_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET]
	cbz w1, .Lprobe_fail
	str w1, [x19, #KEXEC_PROBE_MONOTONIC_BASE_OFFSET]
	/* Install new page tables after proving the physical MMU-off ABI. Both
	 * aliases of the independent service body are now read-only executable. */
	ldr x1, [x19, #KEXEC_PROBE_TRANSLATION_ROOT_OFFSET]
	ldr x2, [x19, #KEXEC_PROBE_TRANSLATION_TCR_OFFSET]
	msr PROBE_TTBR0, x1
#if !defined(KEXEC_PROBE_EL2)
	msr ttbr1_el1, xzr
#endif
	msr PROBE_TCR, x2
	isb
	tlbi PROBE_TLBI
	dsb sy
	isb
	mrs x1, PROBE_SCTLR
	mov x2, #0x1005 /* M, C, I */
	orr x1, x1, x2
	msr PROBE_SCTLR, x1
	isb
	ldr x1, [x19, #KEXEC_PROBE_FAULT_MODE_OFFSET]
	cmp x1, #1
	b.eq .Lprobe_runtime_fault
	cmp x1, #3
	b.eq .Lprobe_runtime_fault
	cmp x1, #4
	b.eq .Lprobe_runtime_fault
	cmp x1, #5
	b.eq .Lprobe_runtime_fault
	/* A mapping proposal cannot alter the firmware's cacheability policy.
	 * Reject this transaction before any virtual-address notification. */
	add x26, x19, #KEXEC_PROBE_RUNTIME_MAP_OFFSET
	ldr x27, [x26, #KEXEC_PROBE_RUNTIME_ATTRIBUTE_OFFSET]
	mov x28, #KEXEC_PROBE_RUNTIME_CACHE_TOGGLE
	eor x28, x27, x28
	str x28, [x26, #KEXEC_PROBE_RUNTIME_ATTRIBUTE_OFFSET]
	ldr x0, [x19, #KEXEC_PROBE_RUNTIME_COUNT_OFFSET]
	mov x1, #KEXEC_PROBE_RUNTIME_MAP_STRIDE
	mul x0, x0, x1
	mov x2, #1
	mov x3, x26
	ldr x16, [x19, #KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET]
	probe_runtime_call
	str x0, [x19, #KEXEC_PROBE_SVAM_STATUS_OFFSET]
	tbz x0, #63, .Lprobe_fail
	cmp w0, #KEXEC_PROBE_EFI_NOT_FOUND
	b.ne .Lprobe_fail
	str x27, [x26, #KEXEC_PROBE_RUNTIME_ATTRIBUTE_OFFSET]
	ldr x1, [x19, #KEXEC_PROBE_FAULT_MODE_OFFSET]
	cmp x1, #7
	b.eq .Lprobe_runtime_mismatch
	ldr x0, [x19, #KEXEC_PROBE_RUNTIME_COUNT_OFFSET]
	mov x1, #KEXEC_PROBE_RUNTIME_MAP_STRIDE
	mul x0, x0, x1
	mov x2, #1
	add x3, x19, #KEXEC_PROBE_RUNTIME_MAP_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET]
	probe_runtime_call
	str x0, [x19, #KEXEC_PROBE_SVAM_STATUS_OFFSET]
	cbnz x0, .Lprobe_fail
	ldr x1, [x19, #KEXEC_PROBE_FAULT_MODE_OFFSET]
	cmp x1, #2
	b.eq .Lprobe_runtime_fault
	cmp x1, #6
	b.eq .Lprobe_runtime_fault
	cmp x1, #8
	b.eq .Lprobe_runtime_fault
	cmp x1, #9
	b.eq .Lprobe_runtime_fault
	/* Publish the converted ResetSystem entry before removing the physical
	 * aliases so failure reporting can still shut the guest down. */
	ldr x24, [x19, #KEXEC_PROBE_VIRTUAL_RUNTIME_OFFSET]
	ldr x16, [x24, #KEXEC_PROBE_RS_TABLE_RESET_OFFSET]
	str x16, [x19, #KEXEC_PROBE_RS_RESET_OFFSET]
	/* The new OS maps only the converted virtual Runtime regions. A cached
	 * physical wrapper target is trapped instead of reaching an identity
	 * alias, matching the loader's post-SVAM page tables. */
	ldr x1, [x19, #KEXEC_PROBE_VIRTUAL_TRANSLATION_ROOT_OFFSET]
	msr PROBE_TTBR0, x1
	isb
	tlbi PROBE_TLBI
	dsb sy
	isb
	/* A function cached before SVAM must reach the converted virtual stub. */
	add x0, x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET
	add x1, x19, #KEXEC_PROBE_CAPS_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_VIRTUAL_GET_TIME_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldrh w1, [x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET]
	cmp w1, #1900
	b.lo .Lprobe_fail
	add x0, x19, #KEXEC_PROBE_VARIABLE_NAME_OFFSET
	add x1, x19, #KEXEC_PROBE_VARIABLE_GUID_OFFSET
	mov x2, #0
	add x3, x19, #KEXEC_PROBE_VARIABLE_SIZE_OFFSET
	add x4, x19, #KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_VIRTUAL_GET_VARIABLE_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET]
	movz w2, #(KEXEC_PROBE_VARIABLE_VALUE&0xffff)
	movk w2, #(KEXEC_PROBE_VARIABLE_VALUE>>16), lsl #16
	cmp w1, w2
	b.ne .Lprobe_fail
	add x0, x19, #KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_VIRTUAL_HIGH_MONOTONIC_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET]
	ldr w2, [x19, #KEXEC_PROBE_MONOTONIC_BASE_OFFSET]
	add w2, w2, #1
	cmp w1, w2
	b.ne .Lprobe_fail
	/* All 14 trampoline targets live in the RW/NX page after the stub page
	 * and the public Runtime entries must point at the converted stubs. */
	ldr x20, [x19, #KEXEC_PROBE_RUNTIME_STUBS_VIRTUAL_OFFSET]
	lsr x26, x20, #12
	lsl x26, x26, #12
	add x26, x26, #(EFI_RETAINED_PAGE_SIZE)
	ldr x21, [x19, #KEXEC_PROBE_RUNTIME_WRAPPERS_VIRTUAL_OFFSET]
	mov x22, #0
.Lprobe_stub_check:
	ldr x23, [x26, x22, lsl #3]
	lsl x27, x22, #5
	add x27, x21, x27
	cmp x23, x27
	b.ne .Lprobe_fail
	add x22, x22, #1
	cmp x22, #KEXEC_PROBE_RUNTIME_METHOD_COUNT
	b.lo .Lprobe_stub_check
	mov x22, #0
.Lprobe_entry_check:
	add x23, x24, #KEXEC_PROBE_RS_TABLE_TIME_OFFSET
	ldr x23, [x23, x22, lsl #3]
	lsl x26, x22, #4
	add x26, x20, x26
	cmp x23, x26
	b.ne .Lprobe_fail
	add x22, x22, #1
	cmp x22, #KEXEC_PROBE_RUNTIME_METHOD_COUNT
	b.lo .Lprobe_entry_check
	ldr x25, [x19, #KEXEC_PROBE_NOTIFICATION_VIRTUAL_OFFSET]
	ldr x1, [x25, #KEXEC_PROBE_NOTIFICATION_POINTER_OFFSET]
	cmp x1, x24
	b.ne .Lprobe_fail
	ldr x1, [x25, #KEXEC_PROBE_NOTIFICATION_CALLS_OFFSET]
	cmp x1, #1
	b.ne .Lprobe_fail
	ldr x1, [x25, #KEXEC_PROBE_NOTIFICATION_STATUS_OFFSET]
	cbnz x1, .Lprobe_fail
	ldr x1, [x25, #KEXEC_PROBE_NOTIFICATION_HANDLE_OFFSET]
	ldr x2, [x19, #KEXEC_PROBE_EXPECTED_NOTIFY_HANDLE_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr x1, [x19, #KEXEC_PROBE_EXPECTED_DISPATCH_VIRTUAL_OFFSET]
	ldr x1, [x1]
	ldr x2, [x19, #KEXEC_PROBE_RUNTIME_STATE_VIRTUAL_OFFSET]
	cmp x1, x2
	b.ne .Lprobe_fail
	ldr x1, [x19, #KEXEC_PROBE_EXPECTED_SYSTEM_VIRTUAL_OFFSET]
	ldr x2, [x1, #KEXEC_PROBE_SYSTEM_FIRMWARE_VENDOR_OFFSET]
	ldr x3, [x19, #KEXEC_PROBE_EXPECTED_VENDOR_VIRTUAL_OFFSET]
	cmp x2, x3
	b.ne .Lprobe_fail
	ldr x2, [x1, #KEXEC_PROBE_SYSTEM_RUNTIME_SERVICES_OFFSET]
	cmp x2, x24
	b.ne .Lprobe_fail
	ldr x2, [x1, #KEXEC_PROBE_SYSTEM_CFG_TABLE_OFFSET]
	ldr x3, [x19, #KEXEC_PROBE_EXPECTED_CONFIG_VIRTUAL_OFFSET]
	cmp x2, x3
	b.ne .Lprobe_fail
	/* The converted public table still reaches the same services. */
	add x0, x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET
	add x1, x19, #KEXEC_PROBE_CAPS_OUTPUT_OFFSET
	ldr x16, [x24, #KEXEC_PROBE_RS_TABLE_TIME_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldrh w1, [x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET]
	cmp w1, #1900
	b.lo .Lprobe_fail
	add x0, x19, #KEXEC_PROBE_VARIABLE_NAME_OFFSET
	add x1, x19, #KEXEC_PROBE_VARIABLE_GUID_OFFSET
	mov x2, #0
	add x3, x19, #KEXEC_PROBE_VARIABLE_SIZE_OFFSET
	add x4, x19, #KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET
	ldr x16, [x24, #KEXEC_PROBE_RS_TABLE_VARIABLE_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_VARIABLE_OUTPUT_OFFSET]
	movz w2, #(KEXEC_PROBE_VARIABLE_VALUE&0xffff)
	movk w2, #(KEXEC_PROBE_VARIABLE_VALUE>>16), lsl #16
	cmp w1, w2
	b.ne .Lprobe_fail
	add x0, x19, #KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET
	ldr x16, [x24, #KEXEC_PROBE_RS_TABLE_MONOTONIC_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	ldr w1, [x19, #KEXEC_PROBE_MONOTONIC_OUTPUT_OFFSET]
	ldr w2, [x19, #KEXEC_PROBE_MONOTONIC_BASE_OFFSET]
	add w2, w2, #2
	cmp w1, w2
	b.ne .Lprobe_fail
	/* The original host image must survive the new OS's virtual map too.
	 * Execute a self-contained .text function, deny writes to .text/.rodata,
	 * and access writable .data without the retired host's page tables. */
	ldr x16, [x19, #KEXEC_PROBE_IMAGE_FUNCTION_OFFSET]
	at PROBE_TRANSLATE, x16
	isb
	mrs x1, par_el1
	tbz x1, #0, .Lprobe_fail
	movz x0, #(KEXEC_PROBE_IMAGE_VALUE&0xffff)
	movk x0, #(KEXEC_PROBE_IMAGE_VALUE>>16), lsl #16
	mov x27, x0
	blr x16
	mvn x28, x27
	cmp x0, x28
	b.ne .Lprobe_fail
	ldr x2, [x19, #KEXEC_PROBE_IMAGE_RODATA_OFFSET]
	ldr x1, [x2]
	cmp x1, x27
	b.ne .Lprobe_fail
	at PROBE_TRANSLATE, x2
	isb
	mrs x1, par_el1
	tbz x1, #0, .Lprobe_fail
	ldr x2, [x19, #KEXEC_PROBE_IMAGE_DATA_OFFSET]
	ldr x1, [x2]
	cmp x1, x27
	b.ne .Lprobe_fail
	str x28, [x2]
	ldr x1, [x2]
	cmp x1, x28
	b.ne .Lprobe_fail
	adr x20, .Lprobe_success
	b .Lprobe_output
.Lprobe_runtime_mismatch:
	/* A generic validation failure followed by an RtCode/RtData offset
	 * mismatch must promote the diagnostic, then a corrected map must
	 * succeed without losing the latched offset details. */
	ldr x25, [x19, #KEXEC_PROBE_RUNTIME_COUNT_OFFSET]
	add x20, x19, #KEXEC_PROBE_RUNTIME_MAP_OFFSET
	ldr x27, [x19, #KEXEC_PROBE_EXPECTED_DISPATCH_OFFSET]
.Lprobe_mismatch_find:
	cbz x25, .Lprobe_fail
	ldr x1, [x20, #KEXEC_PROBE_RUNTIME_PHYSICAL_OFFSET]
	ldr x2, [x20, #KEXEC_PROBE_RUNTIME_PAGES_OFFSET]
	lsl x2, x2, #12
	sub x3, x27, x1
	cmp x3, x2
	b.lo .Lprobe_mismatch_found
	add x20, x20, #KEXEC_PROBE_RUNTIME_MAP_STRIDE
	sub x25, x25, #1
	b .Lprobe_mismatch_find
.Lprobe_mismatch_found:
	ldr x21, [x20, #KEXEC_PROBE_RUNTIME_VIRTUAL_OFFSET]
	ldr x22, [x19, #KEXEC_PROBE_EXPECTED_CODE_VIRTUAL_OFFSET]
	ldr x1, [x19, #KEXEC_PROBE_EXPECTED_CODE_OFFSET]
	sub x1, x27, x1
	add x22, x22, x1
	/* Corrupt the physical GetTime entry so the first SVAM fails pointer
	 * validation (MAP_INVALID) with an otherwise correct map. */
	ldr x23, [x19, #KEXEC_PROBE_RUNTIME_MAP_SLOT_OFFSET]
	sub x23, x23, #(KEXEC_PROBE_RS_TABLE_VIRTUAL_MAP_OFFSET-KEXEC_PROBE_RS_TABLE_TIME_OFFSET)
	ldr x24, [x23]
	movz x1, #0xdead
	movk x1, #0xbeef, lsl #16
	movk x1, #0xdead, lsl #32
	movk x1, #0xbeef, lsl #48
	str x1, [x23]
	str x22, [x20, #KEXEC_PROBE_RUNTIME_VIRTUAL_OFFSET]
	ldr x0, [x19, #KEXEC_PROBE_RUNTIME_COUNT_OFFSET]
	mov x1, #KEXEC_PROBE_RUNTIME_MAP_STRIDE
	mul x0, x0, x1
	mov x2, #1
	add x3, x19, #KEXEC_PROBE_RUNTIME_MAP_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET]
	probe_runtime_call
	str x0, [x19, #KEXEC_PROBE_SVAM_STATUS_OFFSET]
	movz x2, #0x0011
	movk x2, #0x8000, lsl #48
	cmp x0, x2
	b.ne .Lprobe_fail
	str x24, [x23]
	ldr x26, [x19, #KEXEC_PROBE_RUNTIME_STATE_OFFSET]
	ldr w3, [x26, #EFI_RETAINED_STATE_PHASE_OFFSET]
	cmp w3, #2 /* EFI_RETAINED_PHYSICAL */
	b.ne .Lprobe_fail
	ldr w3, [x26, #EFI_RETAINED_STATE_REASON_OFFSET]
	cmp w3, #1 /* EFI_RETAINED_REASON_MAP_INVALID */
	b.ne .Lprobe_fail
	add x27, x26, #EFI_RETAINED_STATE_DIAGNOSTIC_OFFSET
	ldr w3, [x27, #EFI_RETAINED_DIAGNOSTIC_REASON_OFFSET]
	cmp w3, #1
	b.ne .Lprobe_fail
	ldr w3, [x27, #EFI_RETAINED_DIAGNOSTIC_ATTEMPTS_OFFSET]
	cmp w3, #1
	b.ne .Lprobe_fail
	/* Retry with the wrong displacement: the offset failure must promote
	 * the diagnostic even though the generic reason latched first. */
	str x21, [x20, #KEXEC_PROBE_RUNTIME_VIRTUAL_OFFSET]
	ldr x0, [x19, #KEXEC_PROBE_RUNTIME_COUNT_OFFSET]
	mov x1, #KEXEC_PROBE_RUNTIME_MAP_STRIDE
	mul x0, x0, x1
	mov x2, #1
	add x3, x19, #KEXEC_PROBE_RUNTIME_MAP_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET]
	probe_runtime_call
	str x0, [x19, #KEXEC_PROBE_SVAM_STATUS_OFFSET]
	movz x2, #0x0011
	movk x2, #0x8000, lsl #48
	cmp x0, x2
	b.ne .Lprobe_fail
	ldr x26, [x19, #KEXEC_PROBE_RUNTIME_STATE_OFFSET]
	ldr w3, [x26, #EFI_RETAINED_STATE_REASON_OFFSET]
	cmp w3, #2
	b.ne .Lprobe_fail
	ldr w3, [x26, #EFI_RETAINED_STATE_PHASE_OFFSET]
	cmp w3, #2 /* EFI_RETAINED_PHYSICAL */
	b.ne .Lprobe_fail
	ldr w3, [x26, #EFI_RETAINED_STATE_DISABLED_OFFSET]
	cbnz w3, .Lprobe_fail
	add x27, x26, #EFI_RETAINED_STATE_DIAGNOSTIC_OFFSET
	ldr w3, [x27, #EFI_RETAINED_DIAGNOSTIC_REASON_OFFSET]
	cmp w3, #2
	b.ne .Lprobe_fail
	ldr w3, [x27, #EFI_RETAINED_DIAGNOSTIC_ATTEMPTS_OFFSET]
	cmp w3, #2
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_CODE_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_CODE_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_DISPATCH_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_DISPATCH_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_CODE_VIRTUAL_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_CODE_VIRTUAL_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_DISPATCH_VIRTUAL_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_DISPATCH_VIRTUAL_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	/* The public SetVirtualAddressMap entry must still be the physical wrapper. */
	ldr x4, [x19, #KEXEC_PROBE_RUNTIME_MAP_SLOT_OFFSET]
	ldr x5, [x4]
	ldr x6, [x19, #KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET]
	cmp x5, x6
	b.ne .Lprobe_fail
	/* Runtime calls remain usable while conversion stays unpublished. */
	add x0, x19, #KEXEC_PROBE_TIME_OUTPUT_OFFSET
	add x1, x19, #KEXEC_PROBE_CAPS_OUTPUT_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_TIME_OFFSET]
	probe_runtime_call
	cbnz x0, .Lprobe_fail
	/* The corrected map must succeed and retain the offset diagnostic
	 * after the transient state reason is cleared. */
	str x22, [x20, #KEXEC_PROBE_RUNTIME_VIRTUAL_OFFSET]
	ldr x0, [x19, #KEXEC_PROBE_RUNTIME_COUNT_OFFSET]
	mov x1, #KEXEC_PROBE_RUNTIME_MAP_STRIDE
	mul x0, x0, x1
	mov x2, #1
	add x3, x19, #KEXEC_PROBE_RUNTIME_MAP_OFFSET
	ldr x16, [x19, #KEXEC_PROBE_RS_VIRTUAL_MAP_OFFSET]
	probe_runtime_call
	str x0, [x19, #KEXEC_PROBE_SVAM_STATUS_OFFSET]
	cbnz x0, .Lprobe_fail
	ldr x26, [x19, #KEXEC_PROBE_RUNTIME_STATE_OFFSET]
	ldr w3, [x26, #EFI_RETAINED_STATE_PHASE_OFFSET]
	cmp w3, #4 /* EFI_RETAINED_VIRTUAL */
	b.ne .Lprobe_fail
	ldr w3, [x26, #EFI_RETAINED_STATE_REASON_OFFSET]
	cbnz w3, .Lprobe_fail
	add x27, x26, #EFI_RETAINED_STATE_DIAGNOSTIC_OFFSET
	ldr w3, [x27, #EFI_RETAINED_DIAGNOSTIC_REASON_OFFSET]
	cmp w3, #2
	b.ne .Lprobe_fail
	ldr w3, [x27, #EFI_RETAINED_DIAGNOSTIC_ATTEMPTS_OFFSET]
	cmp w3, #2
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_CODE_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_CODE_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_DISPATCH_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_DISPATCH_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_CODE_VIRTUAL_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_CODE_VIRTUAL_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	ldr x4, [x27, #EFI_RETAINED_DIAGNOSTIC_DISPATCH_VIRTUAL_OFFSET]
	ldr x5, [x19, #KEXEC_PROBE_EXPECTED_DISPATCH_VIRTUAL_OFFSET]
	cmp x4, x5
	b.ne .Lprobe_fail
	adr x20, .Lprobe_mismatch_message
	b .Lprobe_output
.Lprobe_runtime_fault:
	/* The retained vector park mode records the fault and keeps this probe
	 * stopped for an external dump. A return means the injection failed. */
	DECL_ASM_FUNC(kexec_physical_probe_fault_start)
	mov x15,#0x1515
	/* Distinct x17 and TPIDRRO_EL0 markers for vector-entry preservation. */
	movz x17, #0x1717
	movk x17, #0x1717, lsl #16
	movk x17, #0x1717, lsl #32
	movk x17, #0x1717, lsl #48
	movz x4, #0xace0
	movk x4, #0x2468, lsl #16
	movk x4, #0x9bdf, lsl #32
	movk x4, #0x1357, lsl #48
	msr tpidrro_el0, x4
	ldr x1,[x19, #KEXEC_PROBE_FAULT_MODE_OFFSET]
	cmp x1,#5
	b.ne .Lprobe_runtime_fault_unmapped
	ldr x2,[x19, #KEXEC_PROBE_RUNTIME_VECTORS_OFFSET]
	str xzr,[x2]
	b .Lprobe_fail
.Lprobe_runtime_fault_unmapped:
	movz x2, #0xdead
	movk x2, #0xbeef, lsl #16
	movk x2, #0xdead, lsl #32
	movk x2, #0xbeef, lsl #48
	ldr x3, [x2]
	DECL_ASM_FUNC(kexec_physical_probe_fault_end)
	b .Lprobe_fail
.Lprobe_fail:
	adr x20, .Lprobe_failure
.Lprobe_output:
	ldr x21, [x19, #KEXEC_PROBE_UART_OFFSET]
.Lprobe_string:
	ldrb w22, [x20], #1
	cbz w22, .Lprobe_off
.Lprobe_uart_wait:
	ldr w23, [x21, #0x18]
	tst w23, #KEXEC_PROBE_UART_TX_FULL
	b.ne .Lprobe_uart_wait
	str w22, [x21]
	b .Lprobe_string
.Lprobe_off:
	adr x1, .Lprobe_failure_end
	cmp x20, x1
	b.eq .Lprobe_svam_status
	adr x1, .Lprobe_mismatch_message_end
	cmp x20, x1
	b.eq .Lprobe_park
.Lprobe_reset:
	dsb sy
	mov x0, #KEXEC_PROBE_EFI_RESET_SHUTDOWN
	mov x1, #0
	mov x2, #0
	mov x3, #0
	ldr x16, [x19, #KEXEC_PROBE_RS_RESET_OFFSET]
	blr x16
	movz x0, #(KEXEC_PROBE_PSCI_SYSTEM_OFF&0xffff)
	movk x0, #(KEXEC_PROBE_PSCI_SYSTEM_OFF>>16), lsl #16
	PROBE_CONDUIT #0
.Lprobe_park:
	wfe
	b .Lprobe_park
.Lprobe_svam_status:
	ldr x24, [x19, #KEXEC_PROBE_SVAM_STATUS_OFFSET]
	mov x25, #16
.Lprobe_svam_digit:
	lsr x22, x24, #60
	cmp x22, #10
	b.lo .Lprobe_svam_decimal
	add x22, x22, #87
	b .Lprobe_svam_putc
.Lprobe_svam_decimal:
	add x22, x22, #48
.Lprobe_svam_putc:
	ldr w23, [x21, #0x18]
	tst w23, #KEXEC_PROBE_UART_TX_FULL
	b.ne .Lprobe_svam_putc
	str w22, [x21]
	lsl x24, x24, #4
	subs x25, x25, #1
	b.ne .Lprobe_svam_digit
	mov w22, #13
.Lprobe_svam_cr:
	ldr w23, [x21, #0x18]
	tst w23, #KEXEC_PROBE_UART_TX_FULL
	b.ne .Lprobe_svam_cr
	str w22, [x21]
	mov w22, #10
.Lprobe_svam_lf:
	ldr w23, [x21, #0x18]
	tst w23, #KEXEC_PROBE_UART_TX_FULL
	b.ne .Lprobe_svam_lf
	str w22, [x21]
	b .Lprobe_reset
.Lprobe_secondary:
	/* Firmware starts here with x0=context. No inherited stack or host access. */
	mov x19, x0
	mrs x1, CurrentEL
	cmp x1, #PROBE_CURRENT_EL
	b.ne .Lprobe_secondary_bad
	probe_bridge_hvc .Lprobe_secondary_bad
	mrs x1, PROBE_SCTLR
	tbnz x1, #0, .Lprobe_secondary_bad
	mov x1, #KEXEC_PROBE_AP_MARKER
	b .Lprobe_secondary_publish
.Lprobe_secondary_bad:
	mov x1, #1
.Lprobe_secondary_publish:
	stlr x1, [x19]
	dsb sy
	sev
	movz x0, #(KEXEC_PROBE_PSCI_CPU_OFF&0xffff)
	movk x0, #(KEXEC_PROBE_PSCI_CPU_OFF>>16), lsl #16
	mov x1, #0x10000
	PROBE_CONDUIT #0
	b .Lprobe_park
.Lprobe_success:
#if defined(KEXEC_PROBE_EL2)
	.ascii "KEXEC_ARM64_PHYSICAL_PASS: EL2 MMU/cache off, registers restored, relocation/BSS correct, CPU_OFF/CPU_ON verified, "
	.ascii "independent EL1/EL2 bank snapshots verified, "
#else
	.ascii "KEXEC_ARM64_PHYSICAL_PASS: EL1 MMU/cache off, registers restored, relocation/BSS correct, CPU_OFF/CPU_ON verified, "
#endif
#if defined(KEXEC_PROBE_SMC)&&!defined(KEXEC_PROBE_EL2)
	.ascii "BSP/AP HVC NOT_SUPPORTED and registers verified, "
#endif
	.ascii "retained RS verified, RX code and independent virtual mappings verified, "
	.ascii "notification/cached Runtime entries verified, production RS activation verified, "
	.ascii "cacheability rejection verified, "
	.ascii "platform register x18 preserved, "
	.ascii "kernel image code/data/rodata retained, "
	.asciz "platform reset and IRQ retirement verified\r\n"
.Lprobe_failure:
	.ascii "KEXEC_ARM64_PHYSICAL_FAIL SVAM_STATUS=0x"
	.byte 0
.Lprobe_failure_end:
.Lprobe_mismatch_message:
	.asciz "KEXEC_RUNTIME_SVAM_MIXED_PASS reason=2 attempts=2 phase=4\r\n"
.Lprobe_mismatch_message_end:
.balign 16
END_ASM_FUNC(kexec_physical_probe_start)
DECL_ASM_VAR(kexec_physical_probe_end)
END_ASM_VAR(kexec_physical_probe_end)

.balign 16
DECL_ASM_FUNC(kexec_runtime_notify_start)
	stp x19, x30, [sp, #-16]!
	mov x19, x1
	str x0, [x19, #KEXEC_PROBE_NOTIFICATION_HANDLE_OFFSET]
	add x1, x19, #KEXEC_PROBE_NOTIFICATION_POINTER_OFFSET
	mov x0, #0
	ldr x16, [x19, #KEXEC_PROBE_NOTIFICATION_CONVERTER_OFFSET]
	blr x16
	str x0, [x19, #KEXEC_PROBE_NOTIFICATION_STATUS_OFFSET]
	ldr x1, [x19, #KEXEC_PROBE_NOTIFICATION_CALLS_OFFSET]
	add x1, x1, #1
	str x1, [x19, #KEXEC_PROBE_NOTIFICATION_CALLS_OFFSET]
	ldp x19, x30, [sp], #16
	ret
END_ASM_FUNC(kexec_runtime_notify_start)
DECL_ASM_VAR(kexec_runtime_notify_end)
END_ASM_VAR(kexec_runtime_notify_end)
