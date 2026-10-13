/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FONT_PRIVATE_H
#define AUXILIARYOS_GUI_FONT_PRIVATE_H

#include<gui/font.h>

extern const gui_font*gui_font_freetype(void);

extern const uint8_t aux_gui_font_liberation_mono_ttf[];
extern const size_t aux_gui_font_liberation_mono_ttf_size;

#define aux_gui_font_liberation_sans_ttf aux_lv_font_liberation_sans_ttf
#define aux_gui_font_liberation_sans_ttf_size aux_lv_font_liberation_sans_ttf_size
extern const uint8_t aux_lv_font_liberation_sans_ttf[];
extern const size_t aux_lv_font_liberation_sans_ttf_size;

#endif
