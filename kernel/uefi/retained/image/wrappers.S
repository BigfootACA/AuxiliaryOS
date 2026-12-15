/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

.section .text.retained,"ax",@progbits
.balign EFI_RETAINED_WRAPPER_SIZE
.global efi_retained_image_start
efi_retained_image_start:
	.quad EFI_RETAINED_IMAGE_SIGNATURE
	.quad __efi_retained_image_size
	.quad efi_retained_wrappers
	.quad (efi_retained_wrappers_end-efi_retained_wrappers)/EFI_RETAINED_WRAPPER_SIZE
	.quad __efi_retained_image_code_size
	.quad efi_retained_dispatch_state
	.quad efi_retained_dispatch

.balign EFI_RETAINED_WRAPPER_SIZE
.global efi_retained_wrappers
efi_retained_wrappers:
.set .Lmethod_count,0
.irp method,get_time,set_time,get_wakeup_time,set_wakeup_time,set_va_map,convert_pointer,get_var, \
	get_next_var_name,set_var,get_next_high_mono_count,reset_system,update_capsule,query_capsule_caps,query_var_info
	mov x6, #.Lmethod_count
	adr x7, efi_retained_dispatch_state
	ldr x7, [x7]
	adr x16, efi_retained_dispatch
	br x16
	.space EFI_RETAINED_WRAPPER_SIZE-20
.set .Lmethod_count,.Lmethod_count+1
.endr
efi_retained_wrappers_end:

/* Keep vectors and the fault recorder in the RX retained service image. The
 * SetVirtualAddressMap context lives in a separate page-aligned RW data area. */
.balign EFI_RETAINED_PAGE_SIZE
.global efi_retained_code_vectors_page
efi_retained_code_vectors_page:
.Lrt_state_pa:
	.quad 0
.space EFI_RETAINED_VECTOR_HANDLER_OFFSET-(.-efi_retained_code_vectors_page)
.balign 4
.Lrt_fault_handler:
	mrs x16,CurrentEL
	cmp x16,#8
	b.eq .Lrt_fault_el2_elr
	mrs x16,elr_el1
	b .Lrt_fault_check_recursion
.Lrt_fault_el2_elr:
	mrs x16,elr_el2
.Lrt_fault_check_recursion:
	/* Guard the whole handler and vector table before touching RtData. */
	adr x17,.Lrt_fault_handler
	sub x16,x16,x17
	cmp x16,#EFI_RETAINED_PAGE_SIZE-EFI_RETAINED_VECTOR_HANDLER_OFFSET
	b.lo .Lrt_fault_park
	/* VBAR and the record retain their identity addresses across SVAM. */
	ldr x16,.Lrt_state_pa
	ldr x17,[x16,#EFI_RETAINED_FAULT_COUNT_OFFSET]
	cbnz x17,.Lrt_fault_park
	mrs x17,tpidr_el0
	str x17,[x16,#EFI_RETAINED_FAULT_SLOT_OFFSET]
	str x0,[x16,#EFI_RETAINED_FAULT_X_OFFSET+0*8]
	str x1,[x16,#EFI_RETAINED_FAULT_X_OFFSET+1*8]
	str x2,[x16,#EFI_RETAINED_FAULT_X_OFFSET+2*8]
	str x3,[x16,#EFI_RETAINED_FAULT_X_OFFSET+3*8]
	str x4,[x16,#EFI_RETAINED_FAULT_X_OFFSET+4*8]
	str x5,[x16,#EFI_RETAINED_FAULT_X_OFFSET+5*8]
	str x6,[x16,#EFI_RETAINED_FAULT_X_OFFSET+6*8]
	str x7,[x16,#EFI_RETAINED_FAULT_X_OFFSET+7*8]
	str x8,[x16,#EFI_RETAINED_FAULT_X_OFFSET+8*8]
	str x9,[x16,#EFI_RETAINED_FAULT_X_OFFSET+9*8]
	str x10,[x16,#EFI_RETAINED_FAULT_X_OFFSET+10*8]
	str x11,[x16,#EFI_RETAINED_FAULT_X_OFFSET+11*8]
	str x12,[x16,#EFI_RETAINED_FAULT_X_OFFSET+12*8]
	str x13,[x16,#EFI_RETAINED_FAULT_X_OFFSET+13*8]
	str x14,[x16,#EFI_RETAINED_FAULT_X_OFFSET+14*8]
	str x15,[x16,#EFI_RETAINED_FAULT_X_OFFSET+15*8]
	mrs x17,tpidr_el1
	str x17,[x16,#EFI_RETAINED_FAULT_X_OFFSET+16*8]
	mrs x17,tpidrro_el0
	str x17,[x16,#EFI_RETAINED_FAULT_X_OFFSET+17*8]
	str x18,[x16,#EFI_RETAINED_FAULT_X_OFFSET+18*8]
	str x19,[x16,#EFI_RETAINED_FAULT_X_OFFSET+19*8]
	str x20,[x16,#EFI_RETAINED_FAULT_X_OFFSET+20*8]
	str x21,[x16,#EFI_RETAINED_FAULT_X_OFFSET+21*8]
	str x22,[x16,#EFI_RETAINED_FAULT_X_OFFSET+22*8]
	str x23,[x16,#EFI_RETAINED_FAULT_X_OFFSET+23*8]
	str x24,[x16,#EFI_RETAINED_FAULT_X_OFFSET+24*8]
	str x25,[x16,#EFI_RETAINED_FAULT_X_OFFSET+25*8]
	str x26,[x16,#EFI_RETAINED_FAULT_X_OFFSET+26*8]
	str x27,[x16,#EFI_RETAINED_FAULT_X_OFFSET+27*8]
	str x28,[x16,#EFI_RETAINED_FAULT_X_OFFSET+28*8]
	str x29,[x16,#EFI_RETAINED_FAULT_X_OFFSET+29*8]
	str x30,[x16,#EFI_RETAINED_FAULT_X_OFFSET+30*8]
	mrs x15,CurrentEL
	str x15,[x16,#EFI_RETAINED_FAULT_CURRENT_EL_OFFSET]
	cmp x15,#8
	b.eq .Lrt_fault_save_el2
	mrs x15,esr_el1
	str x15,[x16,#EFI_RETAINED_FAULT_ESR_OFFSET]
	mrs x15,elr_el1
	str x15,[x16,#EFI_RETAINED_FAULT_ELR_OFFSET]
	mrs x15,far_el1
	str x15,[x16,#EFI_RETAINED_FAULT_FAR_OFFSET]
	mrs x15,spsr_el1
	str x15,[x16,#EFI_RETAINED_FAULT_SPSR_OFFSET]
	mrs x15,sctlr_el1
	str x15,[x16,#EFI_RETAINED_FAULT_SCTLR_OFFSET]
	mrs x15,ttbr0_el1
	str x15,[x16,#EFI_RETAINED_FAULT_TTBR0_OFFSET]
	mrs x15,ttbr1_el1
	str x15,[x16,#EFI_RETAINED_FAULT_TTBR1_OFFSET]
	mrs x15,tcr_el1
	str x15,[x16,#EFI_RETAINED_FAULT_TCR_OFFSET]
	mrs x15,mair_el1
	str x15,[x16,#EFI_RETAINED_FAULT_MAIR_OFFSET]
	mrs x15,vbar_el1
	str x15,[x16,#EFI_RETAINED_FAULT_VBAR_OFFSET]
	b .Lrt_fault_save_common
.Lrt_fault_save_el2:
	mrs x15,esr_el2
	str x15,[x16,#EFI_RETAINED_FAULT_ESR_OFFSET]
	mrs x15,elr_el2
	str x15,[x16,#EFI_RETAINED_FAULT_ELR_OFFSET]
	mrs x15,far_el2
	str x15,[x16,#EFI_RETAINED_FAULT_FAR_OFFSET]
	mrs x15,spsr_el2
	str x15,[x16,#EFI_RETAINED_FAULT_SPSR_OFFSET]
	mrs x15,sctlr_el2
	str x15,[x16,#EFI_RETAINED_FAULT_SCTLR_OFFSET]
	mrs x15,ttbr0_el2
	str x15,[x16,#EFI_RETAINED_FAULT_TTBR0_OFFSET]
	str xzr,[x16,#EFI_RETAINED_FAULT_TTBR1_OFFSET]
	mrs x15,tcr_el2
	str x15,[x16,#EFI_RETAINED_FAULT_TCR_OFFSET]
	mrs x15,mair_el2
	str x15,[x16,#EFI_RETAINED_FAULT_MAIR_OFFSET]
	mrs x15,vbar_el2
	str x15,[x16,#EFI_RETAINED_FAULT_VBAR_OFFSET]
.Lrt_fault_save_common:
	mov x15,sp
	str x15,[x16,#EFI_RETAINED_FAULT_SP_OFFSET]
	mrs x15,tpidrro_el0
	str x15,[x16,#EFI_RETAINED_FAULT_TPIDRRO_OFFSET]
	movz x15,#0x5541
	movk x15,#0x5258,lsl #16
	movk x15,#0x4654,lsl #32
	movk x15,#0x544c,lsl #48
	str x15,[x16,#EFI_RETAINED_FAULT_MAGIC_OFFSET]
	mov x15,#1
	str x15,[x16,#EFI_RETAINED_FAULT_COUNT_OFFSET]
	ldr x15,[x16,#EFI_RETAINED_FAULT_PARK_OFFSET]
	mov x14,x15
	ldr x2,[x16,#EFI_RETAINED_FAULT_RESET_OFFSET]
	ldr x0,[x16,#EFI_RETAINED_FAULT_COLD_RESET_OFFSET]
	mov x1,xzr
	str x0,[x16,#EFI_RETAINED_FAULT_CALL_X0_OFFSET]
	str x1,[x16,#EFI_RETAINED_FAULT_CALL_X1_OFFSET]
	mov x3,x2
	/* The record is RtData; make every cache line visible before the reset. */
	mov x15,x16
	mrs x17,ctr_el0
	ubfx x17,x17,#16,#4
	mov x2,#4
	lsl x2,x2,x17
	add x17,x16,#EFI_RETAINED_FAULT_BYTES
.Lrt_fault_flush:
	dc civac,x15
	add x15,x15,x2
	cmp x15,x17
	b.lo .Lrt_fault_flush
	dsb sy
	cbnz x14,.Lrt_fault_park
	cbz x3,.Lrt_fault_park
	cmp x3,#1
	b.eq .Lrt_fault_smc
	cmp x3,#2
	b.ne .Lrt_fault_park
	hvc #0
	b .Lrt_fault_park
.Lrt_fault_smc:
	smc #0
	/* A returned PSCI call is still terminal for this continuation. */
.Lrt_fault_park:
	msr daifset,#0xf
.Lrt_fault_wfe:
	wfe
	b .Lrt_fault_wfe

.space EFI_RETAINED_VECTOR_TABLE_OFFSET-(.-efi_retained_code_vectors_page)
.macro RT_VECTOR slot
	/* The recorder never returns. Save its scratch registers without SP. */
	msr tpidr_el1,x16
	msr tpidrro_el0,x17
	mov x16,#\slot
	msr tpidr_el0,x16
	b .Lrt_fault_handler
	.balign 0x80
.endm
RT_VECTOR 0
RT_VECTOR 1
RT_VECTOR 2
RT_VECTOR 3
RT_VECTOR 4
RT_VECTOR 5
RT_VECTOR 6
RT_VECTOR 7
RT_VECTOR 8
RT_VECTOR 9
RT_VECTOR 10
RT_VECTOR 11
RT_VECTOR 12
RT_VECTOR 13
RT_VECTOR 14
RT_VECTOR 15
.balign EFI_RETAINED_PAGE_SIZE

.section .retained.data,"aw",@progbits
.balign EFI_RETAINED_PAGE_SIZE
.global efi_retained_dispatch_state
efi_retained_dispatch_state:
	.quad 0
.space EFI_RETAINED_PAGE_SIZE-8

.section .note.GNU-stack,"",@progbits
