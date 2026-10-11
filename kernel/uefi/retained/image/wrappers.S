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

.section .note.GNU-stack,"",@progbits
