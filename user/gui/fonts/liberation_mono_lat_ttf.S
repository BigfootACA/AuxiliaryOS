/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Subset of Liberation Mono Regular (SIL Open Font License 1.1), see README.md. */

	.section .rodata.aux_gui_font_liberation_mono_ttf,"a",%progbits

	.balign 16
	.global aux_gui_font_liberation_mono_ttf
	.type aux_gui_font_liberation_mono_ttf, %object
aux_gui_font_liberation_mono_ttf:
	.incbin "user/gui/fonts/liberation_mono_lat.ttf"
.Lend:
	.size aux_gui_font_liberation_mono_ttf, .Lend-aux_gui_font_liberation_mono_ttf

	/* a size_t, as the C declaration reads it */
	.balign 8
	.global aux_gui_font_liberation_mono_ttf_size
	.type aux_gui_font_liberation_mono_ttf_size, %object
aux_gui_font_liberation_mono_ttf_size:
#if __SIZEOF_POINTER__ == 8
	.quad .Lend-aux_gui_font_liberation_mono_ttf
#else
	.long .Lend-aux_gui_font_liberation_mono_ttf
#endif
	.size aux_gui_font_liberation_mono_ttf_size, .-aux_gui_font_liberation_mono_ttf_size

	.section .note.GNU-stack,"",%progbits
