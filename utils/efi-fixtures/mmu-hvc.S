/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mmu-hvc.h"

.text
.balign 4
.global efi_mmu_hvc_exit
.type efi_mmu_hvc_exit,%function
efi_mmu_hvc_exit:
	stp x19,x20,[sp,#-16]!
	stp x29,x30,[sp,#-16]!
	mrs x19,vbar_el2
	adr x20,.Lhvc_vectors
	msr vbar_el2,x20
	isb
	hvc #EFI_MMU_HVC_EXIT
	msr vbar_el2,x19
	isb
	ldp x29,x30,[sp],#16
	ldp x19,x20,[sp],#16
	ret
.size efi_mmu_hvc_exit,.-efi_mmu_hvc_exit

.balign 2048
.Lhvc_vectors:
.rept 16
	b .Lhvc_handler
	.balign 128
.endr
.Lhvc_handler:
	stp x29,x30,[sp,#-32]!
	mrs x3,elr_el2
	mrs x4,spsr_el2
	stp x3,x4,[sp,#16]
	mrs x5,esr_el2
	lsr x6,x5,#26
	cmp x6,#EFI_MMU_HVC_EC
	b.ne .Lhvc_unexpected
	and x5,x5,#0xffff
	cmp x5,#EFI_MMU_HVC_EXIT
	b.ne .Lhvc_unexpected
	blr x2
	ldp x3,x4,[sp,#16]
	msr elr_el2,x3
	msr spsr_el2,x4
	ldp x29,x30,[sp],#32
	eret
.Lhvc_unexpected:
	udf #0
.section .note.GNU-stack,"",%progbits
