/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<kernel/core/asm.h>
#include"handoff-private.h"

.section .text,"ax",@progbits
.balign 16

/* x0 = physical root, x1 = physical code, x2 = physical control record.
 * No stack access or return after replacing the former TTBR0. */
DECL_ASM_FUNC(kexec_arm64_install)
	msr daifset, #15
	msr cntv_ctl_el0, xzr
	msr cntp_ctl_el0, xzr
	dsb sy
	msr ttbr0_el1, xzr
	isb
	tlbi vmalle1
	dsb sy
	msr ttbr0_el1, x0
	mrs x3, tcr_el1
	bic x3, x3, #(1<<7) /* enable TTBR0 walks */
	bic x3, x3, #(1<<22) /* select TTBR0 ASID */
	msr tcr_el1, x3
	ic iallu
	dsb sy
	isb
	mov x0, x2
	br x1
END_ASM_FUNC(kexec_arm64_install)

.balign 16
DECL_ASM_FUNC(kexec_arm64_trampoline_start)
	mov x19, x0
	/* Stop cache allocation first; clean/invalidate by set/way before turning
	 * off translations. All code below is position independent and retained. */
	mrs x1, sctlr_el1
	bic x1, x1, #4
	dsb sy
	msr sctlr_el1, x1
	isb
	mrs x16, csselr_el1
	mrs x1, clidr_el1
	ubfx x15, x1, #24, #3
	mov x14, #0
	mrs x2, id_aa64mmfr2_el1
	ubfx x17, x2, #20, #4 /* FEAT_CCIDX */
.Lcache_level:
	cmp x14, x15
	b.hs .Lcache_done
	add x2, x14, x14, lsl #1
	lsr x2, x1, x2
	and x2, x2, #7
	cmp x2, #2
	b.lo .Lnext_cache
	lsl x2, x14, #1
	msr csselr_el1, x2
	isb
	mrs x2, ccsidr_el1
	and w5, w2, #7
	add w5, w5, #4
	cbnz x17, .Lcache_extended
	ubfx x3, x2, #3, #10 /* maximum way */
	ubfx x4, x2, #13, #15 /* maximum set */
	b .Lcache_geometry
.Lcache_extended:
	ubfx x3, x2, #3, #21
	ubfx x4, x2, #32, #24
.Lcache_geometry:
	clz w7, w3
.Lcache_way:
	mov x6, x4
.Lcache_set:
	lsl w8, w3, w7
	lsl x9, x6, x5
	orr x8, x8, x9
	orr x8, x8, x14, lsl #1
	dc cisw, x8
	subs x6, x6, #1
	b.ge .Lcache_set
	subs x3, x3, #1
	b.ge .Lcache_way
	dsb sy
.Lnext_cache:
	add x14, x14, #1
	b .Lcache_level
.Lcache_done:
	msr csselr_el1, x16
	dsb sy
	ic iallu
	dsb sy
	isb
	movz x1, #(KEXEC_ARM64_SCTLR_MMU_OFF&0xffff)
	movk x1, #(KEXEC_ARM64_SCTLR_MMU_OFF>>16), lsl #16
	msr sctlr_el1, x1
	isb
	tlbi vmalle1
	dsb sy
	isb
	adr x1, kexec_arm64_trampoline_start
	add x2, x1, #KEXEC_ARM64_VECTOR_OFFSET
	msr vbar_el1, x2
	add x1, x1, #KEXEC_ARM64_MEMORY_SIZE
	mov sp, x1
	isb

	ldr x20, [x19, #KEXEC_ARM64_MOVE_COUNT_OFFSET]
	add x21, x19, #KEXEC_ARM64_MOVES_OFFSET
.Lmove:
	cbz x20, .Lrestore
	ldp x1, x2, [x21]
	ldr x3, [x21, #16]
	cmp x1, x2
	b.eq .Lmove_next
	b.hi .Lcopy_forward
	add x4, x1, x3
	cmp x2, x4
	b.hs .Lcopy_forward
	/* memmove backwards for overlap within this segment. */
	add x1, x1, x3
	add x2, x2, x3
.Lcopy_backward:
	cbz x3, .Lmove_next
	ldrb w4, [x1, #-1]!
	strb w4, [x2, #-1]!
	sub x3, x3, #1
	b .Lcopy_backward
.Lcopy_forward:
	cmp x3, #16
	b.lo .Lcopy_tail
	ldp x4, x5, [x1], #16
	stp x4, x5, [x2], #16
	sub x3, x3, #16
	b .Lcopy_forward
.Lcopy_tail:
	cbz x3, .Lmove_next
	ldrb w4, [x1], #1
	strb w4, [x2], #1
	sub x3, x3, #1
	b .Lcopy_tail
.Lmove_next:
	add x21, x21, #KEXEC_ARM64_MOVE_SIZE
	sub x20, x20, #1
	b .Lmove

.Lrestore:
	dsb sy
	ic iallu
	dsb sy
	isb
	ldr x1, [x19, #KEXEC_ARM64_PC_OFFSET]
	msr elr_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_NZCV_OFFSET]
	mov x2, #KEXEC_ARM64_SPSR_EL1H
	orr x1, x1, x2
	msr spsr_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_SP_OFFSET]
	cbz x1, .Lstack_ready
	mov sp, x1
.Lstack_ready:
	ldr w1, [x19, #KEXEC_ARM64_FPSR_OFFSET]
	msr fpsr, x1
	ldr w1, [x19, #KEXEC_ARM64_FPCR_OFFSET]
	msr fpcr, x1
	add x18, x19, #KEXEC_ARM64_Q_OFFSET(0)
	ldp q0, q1, [x18], #32
	ldp q2, q3, [x18], #32
	ldp q4, q5, [x18], #32
	ldp q6, q7, [x18], #32
	ldp q8, q9, [x18], #32
	ldp q10, q11, [x18], #32
	ldp q12, q13, [x18], #32
	ldp q14, q15, [x18], #32
	ldp q16, q17, [x18], #32
	ldp q18, q19, [x18], #32
	ldp q20, q21, [x18], #32
	ldp q22, q23, [x18], #32
	ldp q24, q25, [x18], #32
	ldp q26, q27, [x18], #32
	ldp q28, q29, [x18], #32
	ldp q30, q31, [x18]
	mov x18, x19
	ldp x0, x1, [x18, #KEXEC_ARM64_X_OFFSET(0)]
	ldp x2, x3, [x18, #KEXEC_ARM64_X_OFFSET(2)]
	ldp x4, x5, [x18, #KEXEC_ARM64_X_OFFSET(4)]
	ldp x6, x7, [x18, #KEXEC_ARM64_X_OFFSET(6)]
	ldp x8, x9, [x18, #KEXEC_ARM64_X_OFFSET(8)]
	ldp x10, x11, [x18, #KEXEC_ARM64_X_OFFSET(10)]
	ldp x12, x13, [x18, #KEXEC_ARM64_X_OFFSET(12)]
	ldp x14, x15, [x18, #KEXEC_ARM64_X_OFFSET(14)]
	ldp x16, x17, [x18, #KEXEC_ARM64_X_OFFSET(16)]
	ldr x19, [x18, #KEXEC_ARM64_X_OFFSET(19)]
	ldp x20, x21, [x18, #KEXEC_ARM64_X_OFFSET(20)]
	ldp x22, x23, [x18, #KEXEC_ARM64_X_OFFSET(22)]
	ldp x24, x25, [x18, #KEXEC_ARM64_X_OFFSET(24)]
	ldp x26, x27, [x18, #KEXEC_ARM64_X_OFFSET(26)]
	ldp x28, x29, [x18, #KEXEC_ARM64_X_OFFSET(28)]
	ldr x30, [x18, #KEXEC_ARM64_X_OFFSET(30)]
	ldr x18, [x18, #KEXEC_ARM64_X_OFFSET(18)]
	eret
END_ASM_FUNC(kexec_arm64_trampoline_start)
DECL_ASM_VAR(kexec_arm64_trampoline_end)
END_ASM_VAR(kexec_arm64_trampoline_end)
