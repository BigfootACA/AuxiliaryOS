/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fixtures.h"

/* The assembler holds each file to the size C is told. */
	.macro fixture name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "user/image-viewer/tests/fixtures/\file"
	.if . - \name - \size
	.error "\file: size differs from fixtures.h"
	.endif
	.size \name,. - \name
	.endm

	fixture test_png_rgba, rgba.png, TEST_PNG_RGBA_SIZE
	fixture test_jpeg_red, red.jpg, TEST_JPEG_RED_SIZE
	.section .note.GNU-stack,"",%progbits
