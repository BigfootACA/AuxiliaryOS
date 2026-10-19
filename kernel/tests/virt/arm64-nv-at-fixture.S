/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>

.section .rodata.virt_nv_at_fixture,"a",@progbits
.balign 16
.global native_nv_at_start,native_nv_at_end
.global native_nv_at_read,native_nv_at_write,native_nv_at_zero
.global native_nv_at_lower,native_nv_at_loop
native_nv_at_start:
native_nv_at_read:
	at s1e2r, x0
	isb
	mrs x10, par_el1
	hvc #HYP_HVC_IMM
	b .
native_nv_at_write:
	at s1e2w, x0
	isb
	mrs x10, par_el1
	hvc #HYP_HVC_IMM
	b .
native_nv_at_zero:
	at s1e2r, xzr
	isb
	mrs x10, par_el1
	hvc #HYP_HVC_IMM
	b .
native_nv_at_lower:
	at s1e1r, x0
	hvc #HYP_HVC_IMM
	b .
native_nv_at_loop:
	at s1e2r, x0
	add x20, x20, #1
	b native_nv_at_loop
native_nv_at_end:

.section .note.GNU-stack,"",@progbits
