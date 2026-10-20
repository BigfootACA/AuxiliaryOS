/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"
#include"hyp-vcpu.h"

#define NV_CONTEXT_HCR_ISS ((3<<20)|(4<<14)|(1<<10)|(1<<1))
#define NV_CONTEXT_SP1_ISS ((3<<20)|(4<<14)|(4<<10)|(1<<1))
#define NV_CONTEXT_ELR_ISS ((3<<20)|(4<<14)|(4<<10)|(1<<17))
#define NV_CONTEXT_SPSR_ISS ((3<<20)|(4<<14)|(4<<10))
#define NV_CONTEXT_ESR_ISS ((3<<20)|(4<<14)|(5<<10)|(2<<1))
#define NV_CONTEXT_FAR_ISS ((3<<20)|(4<<14)|(6<<10))

.section .hyp.text,"ax",@progbits

/* x1=ESR, x6=policy; w0=native_assist_result. Same scratch contract as registers.
 * Neither physical HCR nor the effective EL1/active virtualEL2 SP is written.
 * A real NV same-level fault must reach frontend adoption before any shadow
 * read/write, even if its vector prologue already ran ordinary instructions. */
DECL_ASM_FUNC(hyp_vcpu_emulate_context)
	mov x0, x30
	tbz x6, #NRUN_NV_CONTEXT_BIT, .Lcontext_unhandled
	tbz x1, #25, .Lcontext_unhandled
	lsr x2, x1, #32
	cbnz x2, .Lcontext_unhandled
	mrs x2, spsr_el1
	and x2, x2, #31
	cmp x2, #4
	b.eq .Lcontext_unhandled
	cmp x2, #5
	b.eq .Lcontext_unhandled
	ubfx x2, x1, #0, #25
	bic x2, x2, #(31<<5)
	bic x2, x2, #1
	ldr x3, =NV_CONTEXT_HCR_ISS
	cmp x2, x3
	mov x4, #NCTX_NV_HCR
	b.eq .Lcontext_select
	ldr x3, =NV_CONTEXT_SP1_ISS
	cmp x2, x3
	mov x4, #NCTX_NV_SP1
	b.eq .Lcontext_select
	ldr x3, =NV_CONTEXT_ELR_ISS
	cmp x2, x3
	mov x4, #NCTX_NV_ELR
	b.eq .Lcontext_select
	ldr x3, =NV_CONTEXT_SPSR_ISS
	cmp x2, x3
	mov x4, #NCTX_NV_SPSR
	b.eq .Lcontext_select
	ldr x3, =NV_CONTEXT_ESR_ISS
	cmp x2, x3
	mov x4, #NCTX_NV_ESR
	b.eq .Lcontext_select
	ldr x3, =NV_CONTEXT_FAR_ISS
	cmp x2, x3
	mov x4, #NCTX_NV_FAR
	b.ne .Lcontext_unhandled
.Lcontext_select:
	mrs x2, cnthp_ctl_el2
	tbnz x2, #2, .Lcontext_expired
	add x5, sp, #HYP_VECTOR_FRAME_SIZE
	add x5, x5, #HYP_CONTEXT_SIZE
	ldr x5, [x5, #HYP_SCOPE_CONTEXT]
	add x5, x5, x4
	tbz x1, #0, .Lcontext_write
	ldr x3, [x5]
	ubfx x4, x1, #5, #5
	cmp x4, #31
	b.eq .Lcontext_done
	str x3, [sp, x4, lsl #3]
	b .Lcontext_done
.Lcontext_write:
	ubfx x2, x1, #5, #5
	mov x3, xzr
	cmp x2, #31
	b.eq .Lcontext_operand
	ldr x3, [sp, x2, lsl #3]
.Lcontext_operand:
	cmp x4, #NCTX_NV_HCR
	b.ne .Lcontext_store
	orr x3, x3, #NATIVE_NV_HCR_RW
	ldr x2, =NATIVE_NV_HCR_ALLOWED
	bic x2, x3, x2
	cbnz x2, .Lcontext_unhandled
.Lcontext_store:
	str x3, [x5]
.Lcontext_done:
	mov x30, x0
	mov w0, #NASSIST_COMPLETED
	ret
.Lcontext_unhandled:
	mov x30, x0
	mov w0, wzr
	ret
.Lcontext_expired:
	mov x30, x0
	mov w0, #NASSIST_EXPIRED
	ret
END_ASM_FUNC(hyp_vcpu_emulate_context)

.section .note.GNU-stack,"",@progbits
