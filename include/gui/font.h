/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FONT_H
#define AUXILIARYOS_GUI_FONT_H

#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_font gui_font;

typedef int(*gui_font_glyph_fn)(
	const gui_font*font,uint32_t code,uint8_t*rows,size_t row_count
);

struct gui_font{
	uint8_t glyph_width;
	uint8_t glyph_height;
	uint8_t advance;
	uint8_t line_gap;
	gui_font_glyph_fn glyph;
};

extern const gui_font*gui_font_builtin(void);
extern const gui_font*gui_font_i18n(void);
extern int gui_font_measure(
	const gui_font*font,const char*text,size_t length,gui_size*size
);
extern int gui_font_draw(
	gui_canvas*canvas,gui_point origin,const gui_font*font,
	const char*text,size_t length,gui_color foreground,gui_color background
);
extern int gui_utf8_decode(
	const char*text,size_t length,size_t*used,uint32_t*code
);

#ifdef __cplusplus
}
#endif

#endif
