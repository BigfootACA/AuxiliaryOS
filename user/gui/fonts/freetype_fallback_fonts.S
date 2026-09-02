/* SPDX-License-Identifier: LGPL-3.0-or-later */

	.section .rodata.aux_lv_fallback_fonts,"a",%progbits

	.balign 16
	.global aux_lv_font_cjk_ttf
	.type aux_lv_font_cjk_ttf, %object
aux_lv_font_cjk_ttf:
	.incbin "user/gui/fonts/aux_cjk_ui.ttf"
	.global aux_lv_font_cjk_ttf_end
	.type aux_lv_font_cjk_ttf_end, %object
aux_lv_font_cjk_ttf_end:
	.size aux_lv_font_cjk_ttf_end, 0
	.size aux_lv_font_cjk_ttf, aux_lv_font_cjk_ttf_end-aux_lv_font_cjk_ttf

	.balign 16
	.global aux_lv_font_icons_ttf
	.type aux_lv_font_icons_ttf, %object
aux_lv_font_icons_ttf:
	.incbin "user/gui/fonts/aux_lvgl_icons.ttf"
	.global aux_lv_font_icons_ttf_end
	.type aux_lv_font_icons_ttf_end, %object
aux_lv_font_icons_ttf_end:
	.size aux_lv_font_icons_ttf_end, 0
	.size aux_lv_font_icons_ttf, aux_lv_font_icons_ttf_end-aux_lv_font_icons_ttf

	.section .note.GNU-stack,"",%progbits
