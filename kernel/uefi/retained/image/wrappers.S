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

.global efi_retained_wrappers
efi_retained_wrappers:
.set .Lmethod_count,0
.irp method,get_time,set_time,get_wakeup_time,set_wakeup_time,set_va_map,convert_pointer,get_var, \
	get_next_var_name,set_var,get_next_high_mono_count,reset_system,update_capsule,query_capsule_caps,query_var_info
	mov x6, #.Lmethod_count
	ldr x7, .Lcontext_\method
	ldr x16, .Lentry_\method
	br x16
.Lcontext_\method:
	.quad 0
.Lentry_\method:
	.quad efi_retained_dispatch
.set .Lmethod_count,.Lmethod_count+1
.endr
efi_retained_wrappers_end:

/* The wrapper page is also the only self-contained exception vector image.
 * Its constants are filled with physical addresses when the page is copied. */
.space EFI_RETAINED_THUNK_CONSTANTS_OFFSET-(.-efi_retained_wrappers)
.Lrt_thunks_pa:
	.quad 0
.Lrt_state_pa:
	.quad 0
.Lrt_state_va:
	.quad 0
.Lrt_fault_flags:
	.quad 0

.space 0x200-(.-efi_retained_wrappers)
.balign 4
.Lrt_fault_handler:
	/* The vector entries save the two scratch registers before arriving here. */
	adr x15,.Lrt_fault_handler
	and x15,x15,#-4096
	mrs x16,elr_el1
	and x16,x16,#-4096
	cmp x15,x16
	b.eq .Lrt_fault_park
	ldr x16,[x15,#EFI_RETAINED_THUNK_CONSTANTS_OFFSET]
	cmp x15,x16
	b.ne .Lrt_fault_virtual
	ldr x16,[x15,#EFI_RETAINED_THUNK_CONSTANTS_OFFSET+8]
	b .Lrt_fault_state
.Lrt_fault_virtual:
	ldr x16,[x15,#EFI_RETAINED_THUNK_CONSTANTS_OFFSET+16]
.Lrt_fault_state:
	ldr x15,[x16,#EFI_RETAINED_FAULT_COUNT_OFFSET]
	cbnz x15,.Lrt_fault_park
	str x14,[x16,#EFI_RETAINED_FAULT_SLOT_OFFSET]
	/* x15 and x16 were scratch registers; their interrupted values were
	 * retained in TPIDR_EL0 and TPIDRRO_EL0 by the vector entry. */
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
	mrs x15,tpidr_el1
	str x15,[x16,#EFI_RETAINED_FAULT_X_OFFSET+14*8]
	mrs x15,tpidr_el0
	str x15,[x16,#EFI_RETAINED_FAULT_X_OFFSET+15*8]
	mrs x15,tpidrro_el0
	str x15,[x16,#EFI_RETAINED_FAULT_X_OFFSET+16*8]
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
	/* The record is RtData; make every cache line visible before the reset. */
	mov x15,x16
	mov x17,#7
.Lrt_fault_flush:
	dc civac,x15
	add x15,x15,#64
	subs x17,x17,#1
	b.ne .Lrt_fault_flush
	dsb sy
	ldr x15,[x16,#EFI_RETAINED_FAULT_PARK_OFFSET]
	cbnz x15,.Lrt_fault_park
	ldr x0,[x16,#EFI_RETAINED_FAULT_RESET_OFFSET]
	ldr x1,[x16,#EFI_RETAINED_FAULT_COLD_RESET_OFFSET]
	cbz x0,.Lrt_fault_park
	mov x2,xzr
	mov x3,xzr
	cmp x0,#1
	b.eq .Lrt_fault_smc
	cmp x0,#2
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

.space EFI_RETAINED_THUNK_VECTORS_OFFSET-(.-efi_retained_wrappers)
.macro RT_VECTOR slot
	msr tpidrro_el0,x16
	msr tpidr_el0,x15
	msr tpidr_el1,x14
	mov x14,#\slot
	b .Lrt_fault_handler
	.space 0x74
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
.balign EFI_RETAINED_THUNK_BYTES

.section .note.GNU-stack,"",@progbits
