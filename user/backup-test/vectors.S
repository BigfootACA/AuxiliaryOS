/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vectors.h"

/* The assembler holds each file to the size C is told. */
	.macro vector name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "user/backup-test/vectors/\file"
	.if . - \name - \size
	.error "\file: size differs from vectors.h"
	.endif
	.size \name,. - \name
	.endm

	vector empty_settings_vector, empty-settings.auxback, EMPTY_SETTINGS_VECTOR_SIZE
	vector app_vector, app.auxback, APP_VECTOR_SIZE
	.section .note.GNU-stack,"",%progbits
