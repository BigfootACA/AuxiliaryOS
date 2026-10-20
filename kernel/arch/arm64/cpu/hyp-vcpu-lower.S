/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"
#include"hyp-vcpu.h"

#define LOWER_SCTLR_ISS ((3<<20)|(1<<10))
#define LOWER_TTBR0_ISS ((3<<20)|(2<<10))
#define LOWER_TTBR1_ISS ((3<<20)|(2<<10)|(1<<17))
#define LOWER_TCR_ISS ((3<<20)|(2<<10)|(2<<17))
#define LOWER_MAIR_ISS ((3<<20)|(10<<10)|(2<<1))

.section .hyp.text,"ax",@progbits

/* x1=ESR, x6=policy. Only the separately leased inactive snapshot is used.
 * Logical unchanged writes do not write the active physical EL1 bank that
 * currently implements virtualEL2. TLBI and every changed value still exit.
 * x0-x5/LR scratch, x1/x6 preserved, w0=native_assist_result. */
DECL_ASM_FUNC(hyp_vcpu_emulate_lower)
	mov x0, x30
	tbz x6, #NRUN_NV_LOWER_CONTROLS_BIT, .Llower_unhandled
	tbz x1, #25, .Llower_unhandled
	lsr x2, x1, #32
	cbnz x2, .Llower_unhandled
	mrs x2, spsr_el1
	and x2, x2, #31
	cmp x2, #4
	b.eq .Llower_unhandled
	cmp x2, #5
	b.eq .Llower_unhandled
	ubfx x2, x1, #0, #25
	bic x2, x2, #(31<<5)
	bic x2, x2, #1
	ldr x3, =LOWER_SCTLR_ISS
	cmp x2, x3
	mov x4, #NCTX_LOWER_SCTLR
	b.eq .Llower_select
	ldr x3, =LOWER_TTBR0_ISS
	cmp x2, x3
	mov x4, #NCTX_LOWER_TTBR0
	b.eq .Llower_select
	ldr x3, =LOWER_TTBR1_ISS
	cmp x2, x3
	mov x4, #NCTX_LOWER_TTBR1
	b.eq .Llower_select
	ldr x3, =LOWER_TCR_ISS
	cmp x2, x3
	mov x4, #NCTX_LOWER_TCR
	b.eq .Llower_select
	ldr x3, =LOWER_MAIR_ISS
	cmp x2, x3
	mov x4, #NCTX_LOWER_MAIR
	b.ne .Llower_unhandled
.Llower_select:
	mrs x2, cnthp_ctl_el2
	tbnz x2, #2, .Llower_expired
	add x5, sp, #HYP_VECTOR_FRAME_SIZE
	add x5, x5, #HYP_CONTEXT_SIZE
	ldr x5, [x5, #HYP_SCOPE_CONTEXT]
	ldr x3, [x5, x4]
	ubfx x2, x1, #5, #5
	tbz x1, #0, .Llower_write
	cmp x2, #31
	b.eq .Llower_done
	str x3, [sp, x2, lsl #3]
	b .Llower_done
.Llower_write:
	tbz x6, #NRUN_NV_LOWER_WRITES_BIT, .Llower_unhandled
	mov x5, xzr
	cmp x2, #31
	b.eq .Llower_operand
	ldr x5, [sp, x2, lsl #3]
.Llower_operand:
	cmp x4, #NCTX_LOWER_SCTLR
	b.ne .Llower_compare
	orr x5, x5, #NATIVE_LOWER_SCTLR_RES1
.Llower_compare:
	cmp x3, x5
	b.ne .Llower_unhandled
.Llower_done:
	mov x30, x0
	mov w0, #NASSIST_COMPLETED
	ret
.Llower_unhandled:
	mov x30, x0
	mov w0, wzr
	ret
.Llower_expired:
	mov x30, x0
	mov w0, #NASSIST_EXPIRED
	ret
END_ASM_FUNC(hyp_vcpu_emulate_lower)

.section .note.GNU-stack,"",@progbits
