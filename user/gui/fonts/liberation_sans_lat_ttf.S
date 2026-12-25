/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Subset of Liberation Sans Regular (SIL Open Font License 1.1), see README.md. */

	.section .rodata.aux_lv_font_liberation_sans_ttf,"a",%progbits

	.balign 16
	.global aux_lv_font_liberation_sans_ttf
	.type aux_lv_font_liberation_sans_ttf, %object
aux_lv_font_liberation_sans_ttf:
	.incbin "user/gui/fonts/liberation_sans_lat.ttf"
.Lend:
	.size aux_lv_font_liberation_sans_ttf, .Lend-aux_lv_font_liberation_sans_ttf

	/* a size_t, as the C declaration reads it */
	.balign 8
	.global aux_lv_font_liberation_sans_ttf_size
	.type aux_lv_font_liberation_sans_ttf_size, %object
aux_lv_font_liberation_sans_ttf_size:
#if __SIZEOF_POINTER__ == 8
	.quad .Lend-aux_lv_font_liberation_sans_ttf
#else
	.long .Lend-aux_lv_font_liberation_sans_ttf
#endif
	.size aux_lv_font_liberation_sans_ttf_size, .-aux_lv_font_liberation_sans_ttf_size

	.section .note.GNU-stack,"",%progbits
