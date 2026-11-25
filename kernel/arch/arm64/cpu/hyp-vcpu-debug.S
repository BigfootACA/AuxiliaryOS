/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<kernel/core/asm.h>
#include"hyp-vcpu.h"

.section .hyp.text,"ax",@progbits

/* Keep TDA set: guest register accesses are always emulated. While debug
 * events are enabled, only the guest address and control pairs are live. */
.macro debug_slot value, control, n, restore
	.if !\restore
	mrs x5, \value\()\n\()_el1
	mrs x6, \control\()\n\()_el1
	stp x5, x6, [x10, #(16*\n)]
	.endif
	ldp x5, x6, [x9, #(16*\n)]
	msr \value\()\n\()_el1, x5
	msr \control\()\n\()_el1, x6
.endm

.macro debug_swap value, control, count, base, restore
	add x9, x1, #\base
	add x10, x2, #\base
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	cmp \count, #\n
	b.lo .Ldebug_end_\@
	debug_slot \value, \control, \n, \restore
	.endr
.Ldebug_end_\@:
.endm

.macro debug_banks restore
	mov x1, #NATIVE_VCPU_GUEST_DEBUG
	add x1, x0, x1
	ldr x3, [x1, #NDEBUG_MDSCR]
	mov x4, #0x8001
	tst x3, x4
	b.eq .Ldebug_return_\@
	ldr x3, [x1, #NDEBUG_ID]
	ubfx x7, x3, #ARM64_DEBUG_BRP_SHIFT, #4
	ubfx x8, x3, #ARM64_DEBUG_WRP_SHIFT, #4
	mov x2, #NATIVE_VCPU_HOST_DEBUG
	add x2, x0, x2
	.if \restore
	msr mdscr_el1, xzr
	isb
	mov x1, x2
	.else
	/* The physical lock belongs to the suspended context. The frontend
	 * masks its own events when the emulated guest OS lock is set. */
	mrs x4, oslsr_el1
	ubfx x4, x4, #1, #1
	str x4, [x0, #NCTX_DEBUG_OS_LOCK]
	cbz x4, .Ldebug_load_slots_\@
	msr oslar_el1, xzr
	isb
.Ldebug_load_slots_\@:
	.endif
	debug_swap dbgbvr, dbgbcr, x7, NDEBUG_BP, \restore
	debug_swap dbgwvr, dbgwcr, x8, NDEBUG_WP, \restore
	.if \restore
	ldr x4, [x0, #NCTX_DEBUG_OS_LOCK]
	cbz x4, .Ldebug_barrier_\@
	msr oslar_el1, x4
.Ldebug_barrier_\@:
	.else
	ldr x3, [x1, #NDEBUG_MDSCR]
	msr mdscr_el1, x3
	.endif
	isb
.Ldebug_return_\@:
	ret
.endm

DECL_ASM_FUNC(hyp_vcpu_load_debug)
	debug_banks 0
END_ASM_FUNC(hyp_vcpu_load_debug)

DECL_ASM_FUNC(hyp_vcpu_restore_debug)
	debug_banks 1
END_ASM_FUNC(hyp_vcpu_restore_debug)
