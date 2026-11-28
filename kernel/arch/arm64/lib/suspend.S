/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/asm.h>

.section .bss,"aw",@nobits
.balign 16
arm64_psci_suspend_stack:
.space 4096
arm64_psci_suspend_stack_end:
.balign 16
arm64_psci_suspend_context:
.space 112

.section .text,"ax",@progbits
.balign 16
.macro adr_l, reg, sym
	adrp \reg, \sym
	add \reg, \reg, #:lo12:\sym
.endm
DECL_ASM_FUNC(arm64_psci_suspend_entry)
	adr_l x1, arm64_psci_suspend_stack_end
	mov sp, x1
	bl arm64_psci_suspend_resume
	adr_l x9, arm64_psci_suspend_context
	ldr x10, [x9, #104]
	msr daif, x10
	ldr x10, [x9, #96]
	mov sp, x10
	ldp x19, x20, [x9, #0]
	ldp x21, x22, [x9, #16]
	ldp x23, x24, [x9, #32]
	ldp x25, x26, [x9, #48]
	ldp x27, x28, [x9, #64]
	ldp x29, x30, [x9, #80]
	mov x0, xzr
	ret
END_ASM_FUNC(arm64_psci_suspend_entry)

/* Save the notifier continuation so PSCI SYSTEM_SUSPEND can return on wake. */
DECL_ASM_FUNC(arm64_psci_system_suspend)
	adr_l x9, arm64_psci_suspend_context
	stp x19, x20, [x9, #0]
	stp x21, x22, [x9, #16]
	stp x23, x24, [x9, #32]
	stp x25, x26, [x9, #48]
	stp x27, x28, [x9, #64]
	stp x29, x30, [x9, #80]
	mov x10, sp
	str x10, [x9, #96]
	mrs x10, daif
	str x10, [x9, #104]
	mov x4, xzr
	bl psci_func_call
	adr_l x9, arm64_psci_suspend_context
	ldr x30, [x9, #80]
	ret
END_ASM_FUNC(arm64_psci_system_suspend)
