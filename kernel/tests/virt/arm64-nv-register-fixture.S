/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>

.section .rodata.virt_nv_register_fixture,"a",@progbits
.balign 16
.global native_nv_register_start,native_nv_register_end
.global native_nv_read_sctlr,native_nv_write_sctlr,native_nv_read_vbar,native_nv_write_vbar
.global native_nv_read_tpidr,native_nv_write_tpidr,native_nv_read_tpidr_x0
.global native_nv_read_tpidr_xzr,native_nv_write_tpidr_xzr
.global native_nv_read_vbar_xzr,native_nv_write_vbar_xzr,native_nv_read_sctlr_xzr
.global native_nv_read_lower_tpidr,native_nv_read_lower_vbar,native_nv_register_loop
.global native_nv_write_sctlr_xzr,native_nv_sctlr_write_loop,native_nv_write_lower_sctlr
.global native_nv_zero_vbar_loop,native_nv_write_lower_vbar
.global native_nv_restore_vbar,native_nv_restore_vbar_loop
native_nv_register_start:
native_nv_read_sctlr:
	mrs x10, sctlr_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_write_sctlr:
	msr sctlr_el2, x0
	hvc #HYP_HVC_IMM
	b .
native_nv_write_sctlr_xzr:
	msr sctlr_el2, xzr
	hvc #HYP_HVC_IMM
	b .
native_nv_write_lower_sctlr:
	msr sctlr_el1, x0
	hvc #HYP_HVC_IMM
	b .
native_nv_read_vbar:
	mrs x10, vbar_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_write_vbar:
	msr vbar_el2, x0
	hvc #HYP_HVC_IMM
	b .
native_nv_read_tpidr:
	mrs x10, tpidr_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_write_tpidr:
	msr tpidr_el2, x0
	hvc #HYP_HVC_IMM
	b .
native_nv_read_tpidr_x0:
	mrs x0, tpidr_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_read_tpidr_xzr:
	mrs xzr, tpidr_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_write_tpidr_xzr:
	msr tpidr_el2, xzr
	hvc #HYP_HVC_IMM
	b .
native_nv_read_vbar_xzr:
	mrs xzr, vbar_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_write_vbar_xzr:
	msr vbar_el2, xzr
	hvc #HYP_HVC_IMM
	b .
native_nv_write_lower_vbar:
	msr vbar_el1, xzr
	hvc #HYP_HVC_IMM
	b .
native_nv_read_sctlr_xzr:
	mrs xzr, sctlr_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_read_lower_tpidr:
	mrs x10, tpidr_el1
	hvc #HYP_HVC_IMM
	b .
native_nv_read_lower_vbar:
	mrs x10, vbar_el1
	hvc #HYP_HVC_IMM
	b .
native_nv_register_loop:
	mrs x10, tpidr_el2
	add x20, x20, #1
	b native_nv_register_loop
native_nv_sctlr_write_loop:
	mrs x10, sctlr_el2
	msr sctlr_el2, x10
	add x20, x20, #1
	b native_nv_sctlr_write_loop
native_nv_zero_vbar_loop:
	msr vbar_el2, xzr
	add x20, x20, #1
	b native_nv_zero_vbar_loop
native_nv_restore_vbar:
	msr vbar_el2, xzr
	msr vbar_el2, x0
	mrs x10, vbar_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_restore_vbar_loop:
	msr vbar_el2, xzr
	msr vbar_el2, x0
	add x20, x20, #1
	b native_nv_restore_vbar_loop
native_nv_register_end:

.section .note.GNU-stack,"",@progbits
