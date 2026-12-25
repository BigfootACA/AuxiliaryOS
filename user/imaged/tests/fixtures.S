/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fixtures.h"

/* The assembler holds each file to the size C is told. */
	.macro fixture name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "user/imaged/tests/fixtures/\file"
	.if . - \name - \size
	.error "\file: size differs from fixtures.h"
	.endif
	.size \name,. - \name
	.endm

	fixture fixture_png, red-blue.png, FIXTURE_PNG_SIZE
	fixture fixture_anim, animated.webp, FIXTURE_ANIM_SIZE
	fixture fixture_jpeg, red-blue.jpg, FIXTURE_JPEG_SIZE
	fixture fixture_bmp, red-blue.bmp, FIXTURE_BMP_SIZE
	fixture fixture_gif, red-blue.gif, FIXTURE_GIF_SIZE
	fixture fixture_qoi, red-blue.qoi, FIXTURE_QOI_SIZE
	fixture fixture_tga, red-blue.tga, FIXTURE_TGA_SIZE
	fixture fixture_ppm, red-blue.ppm, FIXTURE_PPM_SIZE
	.section .note.GNU-stack,"",%progbits
