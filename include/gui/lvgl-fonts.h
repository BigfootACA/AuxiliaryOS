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
/* Release faces before LVGL tears down its FreeType context. */
extern void aux_lv_fonts_deinit(void);

/* Where an image installs the GB2312 face that liblvgl does not embed. */
#define AUX_LV_FONT_CJK_EXTRA_PATH "/usr/share/fonts/auxiliaryos/cjk-gb2312.ttf"
/* Use path for faces made from now on; NULL restores the default. */
extern void aux_lv_font_set_cjk_extra_path(const char*path);

/* Apply TrueType theme fonts to a display. Falls back to LV_FONT_DEFAULT. */
extern void aux_lv_fonts_apply(lv_display_t*display);

extern const lv_font_t*aux_lv_font_small(void);
extern const lv_font_t*aux_lv_font_normal(void);
extern const lv_font_t*aux_lv_font_large(void);
/* The UI face at base_px, a size at SHELL_PREFS_DPI_DEFAULT; made on first use. */
extern const lv_font_t*aux_lv_font_px(uint32_t base_px);
/*
 * The same for a size that comes and goes, as a zoom: NULL with ENOSPC when all
 * sizes are in use. Give it back with aux_lv_font_px_put once no widget has it.
 */
extern const lv_font_t*aux_lv_font_px_get(uint32_t base_px);
extern void aux_lv_font_px_put(uint32_t base_px);
/* Changes when a font was freed, whose address another one may have now. */
extern unsigned aux_lv_font_serial(void);
/* The monospaced face at base_px, likewise; the UI face where it cannot be made. */
extern const lv_font_t*aux_lv_font_mono_px(uint32_t base_px);
/* The base pixel size a font was made for; its line height for other fonts. */
extern uint32_t aux_lv_font_px_of(const lv_font_t*font);

/* CLIP + width + text in font, the UI face when it is NULL. */
extern void aux_lv_label_setup_ttf(
	lv_obj_t*label,const lv_font_t*font,int32_t width,const char*text
);
extern void aux_lv_list_button_use_ttf(lv_obj_t*button);

#ifdef __cplusplus
}
#endif

#endif
