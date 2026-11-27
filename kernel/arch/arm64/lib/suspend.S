/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/asm.h>

.section .bss,"aw",@nobits
.balign 16
arm64_psci_suspend_stack:
.space 4096
arm64_psci_suspend_stack_end:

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
1:
	wfi
	b 1b
END_ASM_FUNC(arm64_psci_suspend_entry)
