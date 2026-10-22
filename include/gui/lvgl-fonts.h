/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_FONTS_H
#define AUXILIARYOS_GUI_LVGL_FONTS_H

#include<lvgl.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

/* Embedded Liberation Sans Regular subset (OFL-1.1). */
extern const uint8_t aux_lv_font_liberation_sans_ttf[];
extern const size_t aux_lv_font_liberation_sans_ttf_size;

/* Create FreeType 2 faces used by the desktop (idempotent). */
extern int aux_lv_fonts_init(void);

/* Apply TrueType theme fonts to a display. Falls back to LV_FONT_DEFAULT. */
extern void aux_lv_fonts_apply(lv_display_t*display);

extern const lv_font_t*aux_lv_font_small(void);
extern const lv_font_t*aux_lv_font_normal(void);
extern const lv_font_t*aux_lv_font_large(void);
/* The UI face at base_px, a size at SHELL_PREFS_DPI_DEFAULT; made on first use. */
extern const lv_font_t*aux_lv_font_px(uint32_t base_px);
/* The monospaced face at base_px, likewise; the UI face where it cannot be made. */
extern const lv_font_t*aux_lv_font_mono_px(uint32_t base_px);

/* CLIP + width + text on the stock face. Visible glyphs are CPU-blitted Liberation. */
extern void aux_lv_label_setup_ttf(
	lv_obj_t*label,const lv_font_t*font,int32_t width,const char*text
);
extern void aux_lv_list_button_use_ttf(lv_obj_t*button);
extern void aux_lv_blit_ttf_text(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
);
extern void aux_lv_blit_ttf_text_stride(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,size_t fb_stride,
	int32_t x,int32_t y,const lv_font_t*font,const char*text,lv_color_t color
);
/*
 * Rounded fills for the applications that paint their own framebuffer, so an
 * LVGL keypad or list row matches the canvas applications' chrome.
 */
extern void aux_lv_blit_round_rect(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,
	int32_t x,int32_t y,uint32_t width,uint32_t height,uint32_t radius,
	uint32_t pixel
);
extern void aux_lv_blit_ttf_obj_tree(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,lv_obj_t*obj
);

#ifdef __cplusplus
}
#endif

#endif
