/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "vbmeta-fixture.h"

	.section .rodata.vbmeta_fixture,"a",%progbits

	.macro fixture symbol,file,size
	.balign 16
	.global \symbol
	.type \symbol,%object
\symbol:
	.incbin "user/android-images/tests/\file"
	.size \symbol,.-\symbol
	.if .-\symbol != \size
	.error "\file does not have the size vbmeta-fixture.h declares"
	.endif
	.endm

	fixture original_vbmeta_bin,vbmeta-original.bin,ORIGINAL_VBMETA_SIZE
	fixture lower_vbmeta_bin,vbmeta-lower.bin,LOWER_VBMETA_SIZE
	fixture tag1_vbmeta_bin,vbmeta-tag1.bin,TAG1_VBMETA_SIZE
	fixture tag1_key_bin,vbmeta-tag1-key.bin,TAG1_KEY_SIZE

	.section .note.GNU-stack,"",%progbits
