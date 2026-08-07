/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 Hypervisor vectors handler
 *
 */

#include<asm.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<kernel/asm.h>
#include<kernel/kernel.h>
#include<hyp.h>

#define EXC_ENTRY(_name,_type)\
	.balign 0x80;\
	DECL_ASM_FUNC(hyp_hand_##_name);\
	mov x1, ##_type;\
	b hyp_proc;\
	END_ASM_FUNC(hyp_hand_##_name)

.balign 0x1000
hyp_vector_table:
	.globl hyp_vector_table
	.type hyp_vector_table, %object
EXC_ENTRY(sync_sp0,AARCH64_EXC_SYNC_SP0)
EXC_ENTRY(irq_sp0,AARCH64_EXC_IRQ_SP0)
EXC_ENTRY(fiq_sp0,AARCH64_EXC_FIQ_SP0)
EXC_ENTRY(serr_sp0,AARCH64_EXC_SERR_SP0)
EXC_ENTRY(sync_spx,AARCH64_EXC_SYNC_SPX)
EXC_ENTRY(irq_spx,AARCH64_EXC_IRQ_SPX)
EXC_ENTRY(fiq_spx,AARCH64_EXC_FIQ_SPX)
EXC_ENTRY(serr_spx,AARCH64_EXC_SERR_SPX)
EXC_ENTRY(sync_aarch64,AARCH64_EXC_SYNC_AARCH64)
EXC_ENTRY(irq_aarch64,AARCH64_EXC_IRQ_AARCH64)
EXC_ENTRY(fiq_aarch64,AARCH64_EXC_FIQ_AARCH64)
EXC_ENTRY(serr_aarch64,AARCH64_EXC_SERR_AARCH64)
EXC_ENTRY(sync_aarch32,AARCH64_EXC_SYNC_AARCH32)
EXC_ENTRY(irq_aarch32,AARCH64_EXC_IRQ_AARCH32)
EXC_ENTRY(fiq_aarch32,AARCH64_EXC_FIQ_AARCH32)
EXC_ENTRY(serr_aarch32,AARCH64_EXC_SERR_AARCH32)
.balign 0x100
DECL_ASM_END(hyp_vector_table)

.balign 0x1000
hyp_call_table:
	.globl hyp_call_table
	.type hyp_call_table, %object
	b hyp_proc_call_nop               // HYP_CALL_ID_NOP
	b hyp_proc_call_jump              // HYP_CALL_ID_JUMP
	b hyp_proc_call_jump_light        // HYP_CALL_ID_JUMP_LIGHT
	ret                               // HYP_CALL_LAST
DECL_ASM_END(hyp_call_table)

DECL_ASM_FUNC(hyp_proc_call_nop)
	nop
	ret
DECL_ASM_END(hyp_proc_call_nop)

DECL_ASM_FUNC(hyp_proc_call_jump_light)
	ldr x7, [x0, #HYP_CALL_DATA_REQ_ARG0]
	ldr x6, [x0, #HYP_CALL_DATA_REQ_ARG7]
	ldr x5, [x0, #HYP_CALL_DATA_REQ_ARG6]
	ldr x4, [x0, #HYP_CALL_DATA_REQ_ARG5]
	ldr x3, [x0, #HYP_CALL_DATA_REQ_ARG4]
	ldr x2, [x0, #HYP_CALL_DATA_REQ_ARG3]
	ldr x1, [x0, #HYP_CALL_DATA_REQ_ARG2]
	ldr x0, [x0, #HYP_CALL_DATA_REQ_ARG1]
	br x7
DECL_ASM_END(hyp_proc_call_jump_light)

DECL_ASM_FUNC(hyp_proc_call_jump)
	msr sctlr_el1, xzr
	msr sctlr_el2, xzr
	isb
	b hyp_proc_call_jump_light
DECL_ASM_END(hyp_proc_call_jump)

// $x0 = hyp_call_data*, $x1 = AARCH64_EXC_TYPES
DECL_ASM_FUNC(hyp_proc)
	set_boot_status(0x8888)
	ldr x2, [x0, #HYP_CALL_DATA_REQ_ID]
	cmp x2, #HYP_CALL_ID_LAST
	bge .Linvalid_call
	adr x4, hyp_call_table
	lsl x3, x2, #3
	add x2, x3, x4
	blr x2
	eret
.Linvalid_call:
	mov x2, #ENOSYS
	str x2, [x0, #HYP_CALL_DATA_RES_ERRNO]
	eret
END_ASM_FUNC(hyp_proc)

DECL_ASM_FUNC(hyp_init)
	push6(x0, x1, x2, x3, x29, x30)
	// install hyp vector and move to EL1
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL2
	bne 1f
	msr hcr_el2, xzr
	ldr x1, =0x30C50838
	msr sctlr_el2, x1
	msr vttbr_el2, xzr
	msr ttbr0_el2, xzr
	adr x1, hyp_vector_table
	msr vbar_el2, x1
	msr daifclr, #DAIF_WR_ALL
	isb
	mov x2, sp
	bl arm_el2_to_el1
	mov sp, x2
1:	nop
	pop6(x0, x1, x2, x3, x29, x30)
	ret
END_ASM_FUNC(hyp_init)

DECL_ASM_FUNC(hyp_call)
	push8(x0, x1, x2, x3, x4, x5, x6, x7)
	push8(x8, x9, x10,x11,x12,x13,x14,x15)
	push8(x16,x17,x18,x19,x20,x21,x22,x23)
	push8(x24,x25,x26,x27,x28,x29,x30,xzr)
	adrp x1, cpu_real_el
	add x1, x1, #:lo12:cpu_real_el
	ldr x1, [x1]
	cmp x2, #AARCH64_EL1
	beq 1f
	bl mm_virt_to_phys
	cmp x0, #UINT64_MAX
	beq 2f
	b 3f
	mov x2, #ERANGE
	b 2f
1:	mov x2, #ENOTSUP
2:	adrp x1, errno
	add x1, x1, #:lo12:errno
	mov x0, xzr
	str xzr, [sp, #0x00]
	b 4f
3:	hvc #0
4:	nop
	pop8(x24,x25,x26,x27,x28,x29,x30,xzr)
	pop8(x16,x17,x18,x19,x20,x21,x22,x23)
	pop8(x8, x9, x10,x11,x12,x13,x14,x15)
	pop8(x0, x1, x2, x3, x4, x5, x6, x7)
	ret
END_ASM_FUNC(hyp_call)
