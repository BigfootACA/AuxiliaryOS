/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"el2-context.h"

.text
.balign 4
.global efi_el2_context_enter
.type efi_el2_context_enter,%function
efi_el2_context_enter:
	stp x19,x20,[sp,#-96]!
	stp x21,x22,[sp,#16]
	stp x23,x24,[sp,#32]
	stp x25,x26,[sp,#48]
	stp x27,x28,[sp,#64]
	stp x29,x30,[sp,#80]
	adrp x3,efi_el2_observation
	add x3,x3,:lo12:efi_el2_observation
	adr x0,.Lcontext_resume
	str x0,[x3,#EL2_CONTEXT_RETURN_OFFSET]
	adr x0,.Lcontext_lower
	msr elr_el2,x0
	mov x0,#EL2_CONTEXT_MODE_EL1H
	msr spsr_el2,x0
	eret
.Lcontext_lower:
	mrs x0,CurrentEL
	str x0,[x3,#EL2_CONTEXT_LEVEL_OFFSET]
	mrs x0,tpidr_el1
	str x0,[x3,#EL2_CONTEXT_TPIDR_OFFSET]
	mrs x0,id_aa64dfr0_el1
	str x0,[x3,#EL2_CONTEXT_DFR0_LOW_OFFSET]
	mov x19,#EL2_CONTEXT_CALLS
.Lcontext_loop:
	hvc #EL2_CONTEXT_HVC_STEP
	subs x19,x19,#1
	b.ne .Lcontext_loop
	hvc #EL2_CONTEXT_HVC_FINISH
	brk #0
.Lcontext_resume:
	mrs x0,id_aa64dfr0_el1
	str x0,[x3,#EL2_CONTEXT_DFR0_HIGH_OFFSET]
	ldp x21,x22,[sp,#16]
	ldp x23,x24,[sp,#32]
	ldp x25,x26,[sp,#48]
	ldp x27,x28,[sp,#64]
	ldp x29,x30,[sp,#80]
	ldp x19,x20,[sp],#96
	ret
.size efi_el2_context_enter,.-efi_el2_context_enter

.balign 4
.global efi_el2_context_handler
.type efi_el2_context_handler,%function
efi_el2_context_handler:
	stp x0,x1,[sp,#-32]!
	stp x2,x3,[sp,#16]
	adrp x3,efi_el2_observation
	add x3,x3,:lo12:efi_el2_observation
	mrs x0,esr_el2
	lsr x1,x0,#26
	cmp x1,#EL2_CONTEXT_HVC_EC
	b.ne .Lcontext_bad
	and x1,x0,#0xffff
	cmp x1,#EL2_CONTEXT_HVC_FINISH
	b.eq .Lcontext_finish
	cmp x1,#EL2_CONTEXT_HVC_STEP
	b.ne .Lcontext_bad
	ldr x0,[x3,#EL2_CONTEXT_COUNT_OFFSET]
	add x0,x0,#1
	str x0,[x3,#EL2_CONTEXT_COUNT_OFFSET]
	cmp x0,#1
	b.ne .Lcontext_return
	stp x29,x30,[sp,#-16]!
	bl efi_el2_context_service
	ldp x29,x30,[sp],#16
	b .Lcontext_return
.Lcontext_bad:
	mov x0,#1
	str x0,[x3,#EL2_CONTEXT_FAILED_OFFSET]
.Lcontext_finish:
	ldr x0,[x3,#EL2_CONTEXT_RETURN_OFFSET]
	msr elr_el2,x0
	mov x0,#EL2_CONTEXT_MODE_EL2H
	msr spsr_el2,x0
.Lcontext_return:
	ldp x2,x3,[sp,#16]
	ldp x0,x1,[sp],#32
	ldp x16,x17,[sp],#16
	eret
.size efi_el2_context_handler,.-efi_el2_context_handler

.balign 8
.global efi_el2_vector_template
.global efi_el2_vector_template_end
efi_el2_vector_template:
	stp x16,x17,[sp,#-16]!
	ldr x16,.Lcontext_handler
	br x16
	nop
.Lcontext_handler:
	.quad 0
efi_el2_vector_template_end:
.section .note.GNU-stack,"",%progbits
