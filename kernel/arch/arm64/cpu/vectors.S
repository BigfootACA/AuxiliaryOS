/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 Exception vectors handler
 *
 */

#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

.macro exception_entry, val
	sub sp,  sp, #0x340 // sizeof(cpu_context)
	stp x0,  x1,  [sp, #0x10]
	stp x2,  x3,  [sp, #0x20]
	stp x26, x27, [sp, #0xe0]
	stp x28, x29, [sp, #0xf0]
	mov x3, x30
	mov x27, sp
	add sp, sp, #0x340 // sizeof(cpu_context)
	mov x26, #\val
	and x1, x26, #AARCH64_EXC_SP_MASK
	cmp x1, #AARCH64_EXC_SP_EL0
	beq 0f
	cmp x1, #AARCH64_EXC_SP_ELX
	beq 1f
	set_boot_failed(BOOT_STATUS_BAD_EXCEPTION)
0:	mrs x2, sp_el0
	b 2f
1:	mov x2, sp
2:	stp x3, x2, [x27, #0x100] // offsetof(cpu_context,arm64.lr)
	b exception_proc
.endm

#define EXC_ENTRY(_name,_type)\
	.balign 0x80;\
	DECL_ASM_FUNC(exception_hand_##_name);\
	exception_entry _type;\
	eret;\
	END_ASM_FUNC(exception_hand_##_name)

.balign 0x1000
vector_table:
	.globl vector_table
	.type vector_table, %object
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
.balign 0x100;
DECL_ASM_END(vector_table)

DECL_ASM_FUNC(exception_proc)
	// store remaining general registers
	add sp,  x27, #0x10 // offsetof(cpu_context,arm64)
	stp x4,  x5,  [sp, #0x20]
	stp x6,  x7,  [sp, #0x30]
	stp x8,  x9,  [sp, #0x40]
	stp x10, x11, [sp, #0x50]
	stp x12, x13, [sp, #0x60]
	stp x14, x15, [sp, #0x70]
	stp x16, x17, [sp, #0x80]
	stp x18, x19, [sp, #0x90]
	stp x20, x21, [sp, #0xa0]
	stp x22, x23, [sp, #0xb0]
	stp x24, x25, [sp, #0xc0]

	// store vfp registers
	add sp,  x27, #0x110 // offsetof(cpu_context,arm64.v0)
	stp q0,  q1,  [sp, #0x000]
	stp q2,  q3,  [sp, #0x020]
	stp q4,  q5,  [sp, #0x040]
	stp q6,  q7,  [sp, #0x060]
	stp q8,  q9,  [sp, #0x080]
	stp q10, q11, [sp, #0x0a0]
	stp q12, q13, [sp, #0x0c0]
	stp q14, q15, [sp, #0x0e0]
	stp q16, q17, [sp, #0x100]
	stp q18, q19, [sp, #0x120]
	stp q20, q21, [sp, #0x140]
	stp q22, q23, [sp, #0x160]
	stp q24, q25, [sp, #0x180]
	stp q26, q27, [sp, #0x1a0]
	stp q28, q29, [sp, #0x1c0]
	stp q30, q31, [sp, #0x1e0]

	// store specified registers
	CHECK_EL(x1)
1:	mrs x2, elr_el1
	mrs x3, spsr_el1
	mrs x5, esr_el1
	mrs x6, far_el1
	b 4f
2:	mrs x2, elr_el2
	mrs x3, spsr_el2
	mrs x5, esr_el2
	mrs x6, far_el2
	b 4f
3:	mrs x2, elr_el3
	mrs x3, spsr_el3
	mrs x5, esr_el3
	mrs x6, far_el3
4:	mrs x4, fpsr
	mrs x8, fpcr
	mrs x7, daif

	add sp, x27, #0x310 // offsetof(cpu_context,arm64.elr)
	stp x2, x3, [sp, #0x00] // elr spsr
	str w4, [sp, #0x10] // fpsr
	str w8, [sp, #0x14] // fpcr
	str x5, [sp, #0x18] // esr
	stp x6, x7, [sp, #0x20] // far daif

	// put cpu arch
	add sp, x27, #0x00 // offsetof(cpu_context,arch)
	mov x1, #0x04 // ARCH_ARM64
	mov x2, #816  // sizeof(cpu_context_aarch64)
	stp x1, x2, [sp, #0x00]

	set_boot_status(0xfefe)
	// call trap handler
	mov sp, x27
	mov x0, x26
	mov x1, x27
	bl trap_handler
	msr daifset, #DAIF_WR_IRQ_BIT

	// restore vfp registers
	add sp,  x27, #0x110 // offsetof(cpu_context,arm64.v0)
	ldp q0,  q1,  [sp, #0x000]
	ldp q2,  q3,  [sp, #0x020]
	ldp q4,  q5,  [sp, #0x040]
	ldp q6,  q7,  [sp, #0x060]
	ldp q8,  q9,  [sp, #0x080]
	ldp q10, q11, [sp, #0x0a0]
	ldp q12, q13, [sp, #0x0c0]
	ldp q14, q15, [sp, #0x0e0]
	ldp q16, q17, [sp, #0x100]
	ldp q18, q19, [sp, #0x120]
	ldp q20, q21, [sp, #0x140]
	ldp q22, q23, [sp, #0x160]
	ldp q24, q25, [sp, #0x180]
	ldp q26, q27, [sp, #0x1a0]
	ldp q28, q29, [sp, #0x1c0]
	ldp q30, q31, [sp, #0x1e0]
	add sp,  x27, #0x310 // offsetof(cpu_context,arm64.v0)
	ldp x2, x3, [sp, #0x00] // elr spsr
	ldr w4, [sp, #0x10] // fpsr
	ldr w8, [sp, #0x14] // fpcr
	ldr x5, [sp, #0x18] // esr
	ldp x6, x7, [sp, #0x20] // far daif
	msr fpsr, x4
	msr fpcr, x8
	CHECK_EL(x1)
1:	msr elr_el1, x2
	msr spsr_el1, x3
	msr esr_el1, x5
	msr far_el1, x6
	b 4f
2:	msr elr_el2, x2
	msr spsr_el2, x3
	msr esr_el2, x5
	msr far_el2, x6
	b 4f
3:	msr elr_el3, x2
	msr spsr_el3, x3
	msr esr_el3, x5
	msr far_el3, x6
4:	ldp x30, x2, [x27, #0x100] // offsetof(cpu_context,arm64.lr)
	and x1, x26, #AARCH64_EXC_SP_MASK
	cmp x1, #AARCH64_EXC_SP_EL0
	beq 0f
	cmp x1, #AARCH64_EXC_SP_ELX
	beq 1f
	set_boot_failed(BOOT_STATUS_BAD_EXCEPTION)
0:	msr sp_el0, x2
	/*
	 * Put SP_EL1 back where it was before this exception carved its frame
	 * out of the stack.
	 *
	 * The epilogue above uses sp as a scratch base pointer to reach the
	 * register save area, so by here it points at x27+0x310, not at the
	 * frame base and not at where it started. On the EL1 path below that
	 * does not matter, because the saved sp is reloaded from the frame.
	 * On this path nothing reloads it, so without this every single
	 * exception taken from EL0 left SP_EL1 0x30 bytes lower than it found
	 * it. A process making a few thousand syscalls walked its kernel stack
	 * off the bottom and started writing exception frames over whatever
	 * was underneath.
	 */
	add sp, x27, #0x340 // sizeof(cpu_context)
	b 2f
1:	mov sp, x2
2:	ldp x0,  x1,  [x27, #0x10]
	ldp x2,  x3,  [x27, #0x20]
	ldp x4,  x5,  [x27, #0x30]
	ldp x6,  x7,  [x27, #0x40]
	ldp x8,  x9,  [x27, #0x50]
	ldp x10, x11, [x27, #0x60]
	ldp x12, x13, [x27, #0x70]
	ldp x14, x15, [x27, #0x80]
	ldp x16, x17, [x27, #0x90]
	ldp x18, x19, [x27, #0xa0]
	ldp x20, x21, [x27, #0xb0]
	ldp x22, x23, [x27, #0xc0]
	ldp x24, x25, [x27, #0xd0]
	ldp x28, x29, [x27, #0xf0]
	ldp x26, x27, [x27, #0xe0]
	eret
END_ASM_FUNC(exception_proc)
