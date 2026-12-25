/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fixtures.h"

/* The assembler holds each file to the size C is told. */
	.macro fixture name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "kernel/lib/image/tests/fixtures/\file"
	.if . - \name - \size
	.error "\file: size differs from fixtures.h"
	.endif
	.size \name,. - \name
	.endm

	fixture image_fixture_progressive_jpeg, progressive.jpg, IMAGE_FIXTURE_PROGRESSIVE_JPEG_SIZE
	fixture image_fixture_palette_png, palette.png, IMAGE_FIXTURE_PALETTE_PNG_SIZE
	fixture image_fixture_gif, animated.gif, IMAGE_FIXTURE_GIF_SIZE
	fixture image_fixture_qoi, rgba.qoi, IMAGE_FIXTURE_QOI_SIZE
	fixture image_fixture_webp, still.webp, IMAGE_FIXTURE_WEBP_SIZE
	fixture image_fixture_anim, animated.webp, IMAGE_FIXTURE_ANIM_SIZE
	.section .note.GNU-stack,"",%progbits
