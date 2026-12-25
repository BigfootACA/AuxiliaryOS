/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 registers bits and asm functions template
 *
 */

#ifndef _AARCH64_ASM_H
#define _AARCH64_ASM_H
#define AARCH64_EL1              0x4
#define AARCH64_EL2              0x8
#define AARCH64_EL3              0xC
#define DAIF_WR_FIQ_BIT          (1<<0)
#define DAIF_WR_IRQ_BIT          (1<<1)
#define DAIF_WR_ABORT_BIT        (1<<2)
#define DAIF_WR_DEBUG_BIT        (1<<3)
#define DAIF_WR_INT_BIT          (DAIF_WR_FIQ_BIT|DAIF_WR_IRQ_BIT)
#define DAIF_WR_ALL              (DAIF_WR_DEBUG_BIT|DAIF_WR_ABORT_BIT|DAIF_WR_INT_BIT)
#define CPACR_VFP_BITS           (3ULL<<20)
#define AARCH64_CPTR_TFP         (1ULL<<10)
#define AARCH64_PSTATE_PAN_BIT   22
#define AARCH64_PSTATE_PAN       (1<<AARCH64_PSTATE_PAN_BIT)
#define AARCH64_SCTLR_SPAN_BIT   23
#define AARCH64_SCTLR_SPAN       (1<<AARCH64_SCTLR_SPAN_BIT)
#define AARCH64_EXC_EL_CUR       (0x1000ULL)
#define AARCH64_EXC_EL_LOW       (0x2000ULL)
#define AARCH64_EXC_EL_MASK      (0xF000ULL)
#define AARCH64_EXC_SP_EL0       (0x0100ULL)
#define AARCH64_EXC_SP_ELX       (0x0200ULL)
#define AARCH64_EXC_SP_MASK      (0x0F00ULL)
#define AARCH64_EXC_LOW_AARCH32  (0x0010ULL)
#define AARCH64_EXC_LOW_AARCH64  (0x0020ULL)
#define AARCH64_EXC_LOW_MASK     (0x00F0ULL)
#define AARCH64_EXC_TYPE_SYNC    (0x0001ULL)
#define AARCH64_EXC_TYPE_IRQ     (0x0002ULL)
#define AARCH64_EXC_TYPE_FIQ     (0x0004ULL)
#define AARCH64_EXC_TYPE_SERR    (0x0008ULL)
#define AARCH64_EXC_TYPE_MASK    (0x000FULL)
#define AARCH64_EXC_SYNC_SP0     (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_EL0|AARCH64_EXC_TYPE_SYNC)
#define AARCH64_EXC_IRQ_SP0      (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_EL0|AARCH64_EXC_TYPE_IRQ)
#define AARCH64_EXC_FIQ_SP0      (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_EL0|AARCH64_EXC_TYPE_FIQ)
#define AARCH64_EXC_SERR_SP0     (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_EL0|AARCH64_EXC_TYPE_SERR)
#define AARCH64_EXC_SYNC_SPX     (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_ELX|AARCH64_EXC_TYPE_SYNC)
#define AARCH64_EXC_IRQ_SPX      (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_ELX|AARCH64_EXC_TYPE_IRQ)
#define AARCH64_EXC_FIQ_SPX      (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_ELX|AARCH64_EXC_TYPE_FIQ)
#define AARCH64_EXC_SERR_SPX     (AARCH64_EXC_EL_CUR|AARCH64_EXC_SP_ELX|AARCH64_EXC_TYPE_SERR)
#define AARCH64_EXC_SYNC_AARCH64 (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH64|AARCH64_EXC_TYPE_SYNC)
#define AARCH64_EXC_IRQ_AARCH64  (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH64|AARCH64_EXC_TYPE_IRQ)
#define AARCH64_EXC_FIQ_AARCH64  (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH64|AARCH64_EXC_TYPE_FIQ)
#define AARCH64_EXC_SERR_AARCH64 (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH64|AARCH64_EXC_TYPE_SERR)
#define AARCH64_EXC_SYNC_AARCH32 (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH32|AARCH64_EXC_TYPE_SYNC)
#define AARCH64_EXC_IRQ_AARCH32  (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH32|AARCH64_EXC_TYPE_IRQ)
#define AARCH64_EXC_FIQ_AARCH32  (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH32|AARCH64_EXC_TYPE_FIQ)
#define AARCH64_EXC_SERR_AARCH32 (AARCH64_EXC_EL_LOW|AARCH64_EXC_SP_EL0|AARCH64_EXC_LOW_AARCH32|AARCH64_EXC_TYPE_SERR)
/* Any exception from EL1 that found its stack used up. */
#define AARCH64_EXC_OVERFLOW     (0x4000ULL|AARCH64_EXC_SP_ELX)
#define HAVE_AARCH64_EXC_TYPES
#ifdef _ASM_FILE
#define set_boot_status(val) \
	dmb sy;\
	adrp x10, boot_status;\
	add x10, x10, :lo12:boot_status;\
	mov x11, ##val;\
	str x11, [x10];\
	dmb sy
#define set_boot_failed(val)\
	set_boot_status(val);\
	b cpu_freeze
#define CHECK_EL(reg)\
	mrs reg, CurrentEL;\
	cmp reg, ##AARCH64_EL3;\
	beq 3f;\
	cmp reg, ##AARCH64_EL2;\
	beq 2f;\
	cmp reg, ##AARCH64_EL1;\
	beq 1f;\
	set_boot_failed(BOOT_STATUS_UNKNOWN_PRIV);

#define OUT_SYSREG(name,reg,val)\
	DECL_ASM_FUNC(arm_##name);\
		msr reg, val; isb; ret;\
	END_ASM_FUNC(arm_##name)
#define RO_SYSREG(name,reg)\
	DECL_ASM_FUNC(arm_read_##name);\
		mrs x0, reg; isb; ret;\
	END_ASM_FUNC(arm_read_##name)

#define WO_SYSREG(name,reg) OUT_SYSREG(write_##name,reg,x0)
#define RW_SYSREG(name,reg) RO_SYSREG(name,reg);WO_SYSREG(name,reg)

#define EL_FUNC(name)\
	DECL_ASM_FUNC(name);\
		stp x29, x30, [sp, #-0x10]!;\
		CHECK_EL(x1)\
	1:      bl name##_el1;\
		b 4f;\
	2:      bl name##_el2;\
		b 4f;\
	3:      bl name##_el3;\
	4:	ldp x29, x30, [sp], #0x10;\
		ret;\
	END_ASM_FUNC(name);\
	DECL_ASM_FUNC(name##_elx);\
		stp x29, x30, [sp, #-0x10]!;\
		CHECK_EL(x1)\
	3:      bl name##_el3;\
	2:      bl name##_el2;\
	1:      bl name##_el1;\
		ldp x29, x30, [sp], #0x10;\
		ret;\
	END_ASM_FUNC(name##_elx)

#define push2(r1,r2) stp r1, r2, [sp, #-0x10]!
#define push1(r1) push2(r1,xzr)
#define push4(r1,r2,r3,r4) push2(r1,r2);push2(r3,r4)
#define push3(r1,r2,r3) push4(r1,r2,r3,xzr)
#define push6(r1,r2,r3,r4,r5,r6) push4(r1,r2,r3,r4);push2(r5,r6)
#define push5(r1,r2,r3,r4,r5) push6(r1,r2,r3,r4,r5,xzr)
#define push8(r1,r2,r3,r4,r5,r6,r7,r8) push4(r1,r2,r3,r4);push4(r5,r6,r7,r8)
#define push7(r1,r2,r3,r4,r5,r6,r7) push8(r1,r2,r3,r4,r5,r6,r7,xzr)
#define pop2(r1,r2) ldp r1, r2, [sp], #0x10
#define pop1(r1) pop2(r1,xzr)
#define pop4(r1,r2,r3,r4) pop2(r3,r4);pop2(r1,r2)
#define pop3(r1,r2,r3) pop3(r1,r2,r3,xzr)
#define pop6(r1,r2,r3,r4,r5,r6) pop2(r5,r6);pop4(r1,r2,r3,r4)
#define pop5(r1,r2,r3,r4,r5) pop6(r1,r2,r3,r4,r5,xzr)
#define pop8(r1,r2,r3,r4,r5,r6,r7,r8) pop4(r5,r6,r7,r8);pop4(r1,r2,r3,r4)
#define pop7(r1,r2,r3,r4,r5,r6,r7) pop8(r1,r2,r3,r4,r5,r6,r7,xzr)

#define EL_TOGGLE_FUNC(name) EL_FUNC(arm_enable_##name);EL_FUNC(arm_disable_##name)
#define EL_RW_FUNC(name) EL_FUNC(arm_read_##name);EL_FUNC(arm_write_##name)
#endif
#endif
