/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nv-fault.h"
.text
.balign 4
.global efi_nv_fault_roundtrip,efi_nv_fault_h,efi_nv_fault_t
.type efi_nv_fault_roundtrip,%function
efi_nv_fault_roundtrip:
	stp x19,x20,[sp,#-48]!
	stp x29,x30,[sp,#16]
	mrs x19,vbar_el2
	mrs x20,sp_el0
	adrp x9,efi_nv_vectors
	add x9,x9,:lo12:efi_nv_vectors
	msr vbar_el2,x9
	msr sp_el0,x0
	isb
	mov x11,xzr
efi_nv_fault_h:
	ldr xzr,[x11]
	msr spsel,#0
efi_nv_fault_t:
	ldr xzr,[x11]
	msr spsel,#1
	msr vbar_el2,x19
	msr sp_el0,x20
	isb
	ldp x29,x30,[sp,#16]
	ldp x19,x20,[sp],#48
	ret
.size efi_nv_fault_roundtrip,.-efi_nv_fault_roundtrip

.balign 2048
.global efi_nv_vectors
efi_nv_vectors:
.rept 16
	b .Lnv_handler
	.space 124
.endr
.Lnv_handler:
	stp x0,x1,[sp,#-48]!
	stp x2,x3,[sp,#16]
	stp x16,x17,[sp,#32]
	adrp x3,nv_observation
	add x3,x3,:lo12:nv_observation
	ldr x0,[x3,#NV_FAULT_COUNT]
	cmp x0,#2
	b.hs .Lnv_return
	add x2,x3,x0,lsl #3
	mrs x1,esr_el2
	str x1,[x2,#NV_FAULT_ESR]
	mrs x1,far_el2
	str x1,[x2,#NV_FAULT_FAR]
	mrs x1,spsr_el2
	str x1,[x2,#NV_FAULT_SPSR]
	mrs x1,elr_el2
	str x1,[x2,#NV_FAULT_ELR]
	add x1,sp,#48
	str x1,[x2,#NV_FAULT_STACK]
	add x0,x0,#1
	str x0,[x3,#NV_FAULT_COUNT]
.Lnv_return:
	mrs x1,elr_el2
	add x1,x1,#4
	msr elr_el2,x1
	ldp x16,x17,[sp,#32]
	ldp x2,x3,[sp,#16]
	ldp x0,x1,[sp],#48
	eret
.section .note.GNU-stack,"",%progbits
