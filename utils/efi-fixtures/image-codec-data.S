/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"image-codec-data.h"

/* The assembler holds each file to the size C is told. */
	.macro fixture name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "utils/efi-fixtures/images/\file"
	.if . - \name - \size
	.error "\file: size differs from image-codec-data.h"
	.endif
	.size \name,. - \name
	.endm

	fixture image_fixture_png, rgb.png, IMAGE_FIXTURE_PNG_SIZE
	fixture image_fixture_jpeg, baseline.jpg, IMAGE_FIXTURE_JPEG_SIZE
	.section .note.GNU-stack,"",%progbits
