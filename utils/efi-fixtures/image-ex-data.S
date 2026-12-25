/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"image-ex-data.h"

/* The assembler holds each file to the size C is told. */
	.macro fixture name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "utils/efi-fixtures/images/\file"
	.if . - \name - \size
	.error "\file: size differs from image-ex-data.h"
	.endif
	.size \name,. - \name
	.endm

	fixture image_alpha_png, alpha.png, IMAGE_ALPHA_PNG_SIZE
	fixture image_progressive_jpeg, progressive.jpg, IMAGE_PROGRESSIVE_JPEG_SIZE
	.section .note.GNU-stack,"",%progbits
