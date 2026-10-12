/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"exception-observation.h"

.text
.balign 4
.global efi_exception_handler
.type efi_exception_handler,%function
efi_exception_handler:
	stp x0,x1,[sp,#-32]!
	stp x2,x3,[sp,#16]
	adrp x3,efi_exception_observation
	add x3,x3,:lo12:efi_exception_observation
	mrs x0,esr_el1
	mrs x1,far_el1
	mrs x2,elr_el1
	str x0,[x3,#EXCEPTION_OBS_ESR]
	str x1,[x3,#EXCEPTION_OBS_FAR]
	str x2,[x3,#EXCEPTION_OBS_ELR]
	ldr x0,[x3,#EXCEPTION_OBS_COUNT]
	add x0,x0,#1
	str x0,[x3,#EXCEPTION_OBS_COUNT]
	add x2,x2,#4
	msr elr_el1,x2
	ldp x2,x3,[sp,#16]
	ldp x0,x1,[sp],#32
	ldp x16,x17,[sp],#16
	eret
.size efi_exception_handler,.-efi_exception_handler

.balign 8
.global efi_exception_vector_template
.type efi_exception_vector_template,%object
efi_exception_vector_template:
	stp x16,x17,[sp,#-16]!
	ldr x16,.Lexception_vector_handler
	br x16
	nop
.Lexception_vector_handler:
	.quad 0
.size efi_exception_vector_template,.-efi_exception_vector_template
.section .note.GNU-stack,"",%progbits
