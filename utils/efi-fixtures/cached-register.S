/* SPDX-License-Identifier: LGPL-3.0-or-later */

.section .text.cached_register,"ax",%progbits
.balign 4
.global cached_register_current_el
.global cached_register_current_el_end
cached_register_current_el:
	msr ttbr0_el1,x0
	isb
	cbz x2,1f
	tlbi vmalle1
	dsb ish
	isb
1:
	mrs x0,CurrentEL
	msr ttbr0_el1,x1
	isb
	ret
cached_register_current_el_end:

.global cached_register_control
.global cached_register_control_end
cached_register_control:
	msr ttbr0_el1,x0
	isb
	cbz x2,1f
	tlbi vmalle1
	dsb ish
	isb
1:
	mrs x0,sctlr_el1
	msr ttbr0_el1,x1
	isb
	ret
cached_register_control_end:

.section .note.GNU-stack,"",%progbits
