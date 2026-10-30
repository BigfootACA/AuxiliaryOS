/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL2 monitor per-CPU initialization and EL1 call gate
 *
 */

#include<asm.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<arch/arm64/pan-asm.h>
#include<hyp.h>

#define HYP_MAX_CPUS             (PAGE_SIZE/8)
#define HYP_STACKS_SIZE          (HYP_MAX_CPUS*PAGE_SIZE)
#define HYP_CPU_RECORD_SIZE      0x10
#define HYP_CPU_RECORD_MPIDR     0x00
#define HYP_CPU_RECORD_READY     0x08
#define HYP_SPSR_EL1H_MASKED     0x3C5

.section .hyp.bss,"aw",@nobits
.balign PAGE_SIZE
DECL_ASM_SPACE(hyp_stacks,HYP_STACKS_SIZE)
.balign 64
DECL_ASM_SPACE(hyp_cpu_records,HYP_MAX_CPUS*HYP_CPU_RECORD_SIZE)

.section .text,"ax",@progbits

/* Return true only when this physical CPU installed our EL2 monitor. */
DECL_ASM_FUNC(hyp_cpu_is_available)
	ldr x1, =0xff00ffffff
	mrs x0, mpidr_el1
	and x0, x0, x1
	adrp x1, hyp_cpu_records
	add x1, x1, #:lo12:hyp_cpu_records
	mov x2, #HYP_MAX_CPUS
.Lhyp_cpu_find:
	ldp x3, x4, [x1], #HYP_CPU_RECORD_SIZE
	cmp x3, x0
	b.ne .Lhyp_cpu_next
	cmp x4, #1
	b.eq .Lhyp_cpu_found
.Lhyp_cpu_next:
	subs x2, x2, #1
	b.ne .Lhyp_cpu_find
	mov x0, xzr
	ret
.Lhyp_cpu_found:
	mov x0, #1
	ret
END_ASM_FUNC(hyp_cpu_is_available)

DECL_ASM_FUNC(arm64_host_is_vhe)
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL2
	b.ne .Lhost_not_vhe
	mrs x0, hcr_el2
	tbz x0, #34, .Lhost_not_vhe
	tbz x0, #27, .Lhost_not_vhe
	mov x0, #1
	ret
.Lhost_not_vhe:
	mov x0, xzr
	ret
END_ASM_FUNC(arm64_host_is_vhe)

/*
 * x0 is the logical CPU index. Install a private physical bootstrap stack;
 * retain EL2 for VHE, otherwise enter EL1 with the original stack restored.
 */
DECL_ASM_FUNC(hyp_init)
	push2(x2,x3)
	cmp x0, #HYP_MAX_CPUS
	b.lo .Lhyp_index_valid
	set_boot_failed(BOOT_STATUS_BAD_CPU)
.Lhyp_index_valid:
	mrs x9, CurrentEL
	cmp x9, #AARCH64_EL2
	b.ne .Lhyp_init_done
	mrs x2, hcr_el2
	tbnz x2, #34, .Lhyp_pan_sctlr_el12
	arm64_sctlr_pan_policy sctlr_el1,x2,x3
	b .Lhyp_pan_policy_done
.Lhyp_pan_sctlr_el12:
	arm64_sctlr_pan_policy S3_5_C1_C0_0,x2,x3
.Lhyp_pan_policy_done:
	adrp x9, hyp_cpu_records
	add x9, x9, #:lo12:hyp_cpu_records
	add x9, x9, x0, lsl #4
	ldr x11, =0xff00ffffff
	mrs x12, mpidr_el1
	and x12, x12, x11
	stp x12, xzr, [x9, #HYP_CPU_RECORD_MPIDR]
	dc cvac, x9
	dsb sy
	/* Keep the post-push caller SP in the frame across the EL2 stack switch. */
	mov x10, sp
	msr spsel, #1
	adrp x11, hyp_stacks
	add x11, x11, #:lo12:hyp_stacks
	add x11, x11, x0, lsl #PAGE_SIZE_BITS
	add x11, x11, #PAGE_SIZE
	mov sp, x11
	msr tpidr_el2, x0
	push8(x0,x1,x2,x3,x4,x5,x6,x7)
	push4(x8,x10,x29,x30)

	bl hyp_init_el2_state

	adrp x0, hyp_vector_table
	add x0, x0, #:lo12:hyp_vector_table
	msr vbar_el2, x0
	dsb sy
	tlbi alle2
	dsb sy
	isb

	/* Publish availability only after the stack, vectors and EL2 state exist. */
	mrs x0, tpidr_el2
	adrp x1, hyp_cpu_records
	add x1, x1, #:lo12:hyp_cpu_records
	add x1, x1, x0, lsl #4
	add x1, x1, #HYP_CPU_RECORD_READY
	mov x2, #1
	stlr x2, [x1]
	dc cvac, x1
	dsb sy
	mrs x0, hcr_el2
	tbnz x0, #27, .Lhyp_init_vhe_return

	/* Use the saved-frame alias at EL1, but leave SP_EL2 at its clean top. */
	mov x9, sp
	msr sp_el1, x9
	add sp, sp, #0x60
	mov x0, #HYP_SPSR_EL1H_MASKED
	/* Read the feature again after EL2 setup, which clobbers the policy temp. */
	mrs x9, id_aa64mmfr1_el1
	ubfx x9, x9, #20, #4
	cbz x9, 1f
	orr x0, x0, #AARCH64_PSTATE_PAN
1:
	msr spsr_el2, x0
	adr x0, .Lhyp_init_return
	msr elr_el2, x0
	isb
	eret
.Lhyp_init_return:
	pop4(x8,x10,x29,x30)
	pop8(x0,x1,x2,x3,x4,x5,x6,x7)
	mov sp, x10
.Lhyp_init_done:
	pop2(x2,x3)
	ret
.Lhyp_init_vhe_return:
	/* VHE never leaves EL2, so it does not pass through ERET. */
	arm64_enable_pan x9
	pop4(x8,x10,x29,x30)
	pop8(x0,x1,x2,x3,x4,x5,x6,x7)
	mov sp, x10
	ret
END_ASM_FUNC(hyp_init)

/*
 * hyp_call_data *hyp_call(hyp_call_data *data)
 *
 * nVHE passes the EL1 request entirely in registers and writes it back after
 * ERET. VHE uses the direct EL2 gateway.
 */
DECL_ASM_FUNC(hyp_call)
	push4(x19,x20,x29,x30)
	mov x19, x0
	cbz x19, .Lhyp_call_invalid
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL2
	b.eq .Lhyp_call_vhe
	cmp x0, #AARCH64_EL1
	b.ne .Lhyp_call_unsupported
	bl hyp_cpu_is_available
	cbz x0, .Lhyp_call_unsupported
	ldr x0, [x19, #HYP_CALL_DATA_REQ_ID]
	ldp x1, x2, [x19, #HYP_CALL_DATA_REQ_ARG0]
	ldp x3, x4, [x19, #HYP_CALL_DATA_REQ_ARG2]
	ldp x5, x6, [x19, #HYP_CALL_DATA_REQ_ARG4]
	ldp x7, x8, [x19, #HYP_CALL_DATA_REQ_ARG6]
	hvc #HYP_HVC_IMM
	str x0, [x19, #HYP_CALL_DATA_RES_ERRNO]
	stp x1, x2, [x19, #HYP_CALL_DATA_RES_ARG0]
	stp x3, x4, [x19, #HYP_CALL_DATA_RES_ARG2]
	mov x0, x19
	b .Lhyp_call_done
.Lhyp_call_invalid:
	mov x20, #EINVAL
	b .Lhyp_call_error
.Lhyp_call_unsupported:
	mov x20, #ENOTSUP
.Lhyp_call_error:
	cbz x19, .Lhyp_call_set_errno
	str x20, [x19, #HYP_CALL_DATA_RES_ERRNO]
	stp xzr, xzr, [x19, #HYP_CALL_DATA_RES_ARG0]
	stp xzr, xzr, [x19, #HYP_CALL_DATA_RES_ARG2]
.Lhyp_call_set_errno:
	bl __errno_location
	str w20, [x0]
	mov x0, xzr
.Lhyp_call_done:
	pop4(x19,x20,x29,x30)
	ret
.Lhyp_call_vhe:
	mov x0, x19
	bl arm64_vhe_hyp_call
	b .Lhyp_call_done
END_ASM_FUNC(hyp_call)
