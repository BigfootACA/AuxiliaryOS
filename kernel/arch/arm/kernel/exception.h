/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7 exception entry ABI shared by C and assembly
 *
 */

#ifndef _ARM_KERNEL_EXCEPTION_H
#define _ARM_KERNEL_EXCEPTION_H

#define ARM_EXC_RESET      0
#define ARM_EXC_UNDEFINED  1
#define ARM_EXC_SVC        2
#define ARM_EXC_PREFETCH   3
#define ARM_EXC_DATA       4
#define ARM_EXC_RESERVED   5
#define ARM_EXC_IRQ        6
#define ARM_EXC_FIQ        7

#define ARM_MODE_USR       0x10
#define ARM_MODE_FIQ       0x11
#define ARM_MODE_IRQ       0x12
#define ARM_MODE_SVC       0x13
#define ARM_MODE_MON       0x16
#define ARM_MODE_ABT       0x17
#define ARM_MODE_HYP       0x1a
#define ARM_MODE_UND       0x1b
#define ARM_MODE_SYS       0x1f

#define ARM_SCTLR_V         0x00002000
#define ARM_SCTLR_TE        0x40000000

/* Values fixed by cpu_context and cpu_context_arm. */
#define ARM_EXC_ARCH             3
#define ARM_EXC_CONTEXT_SIZE     0x160
#define ARM_EXC_FRAME_SIZE       0x170

/*
 * SRS contributes pc/cpsr and the vector stub temporarily saves r0-r12.
 * Four bytes of padding keep the C stack aligned to the AAPCS requirement.
 */
#define ARM_EXC_ALIGN_PAD        0x04
#define ARM_EXC_TEMP_REGS        0x174
#define ARM_EXC_SAVED_PC         0x1a8
#define ARM_EXC_SAVED_CPSR       0x1ac
#define ARM_EXC_ORIGINAL_SVC_SP  0x1b0
#define ARM_EXC_RFE_SKIP         0x164

#ifndef _ASM_FILE
#if defined(HAVE_uint32_t)&&defined(HAVE_cpu_context)
extern void arm_exception_handler(uint32_t vector,cpu_context*ctx);
#endif
#endif
#endif
