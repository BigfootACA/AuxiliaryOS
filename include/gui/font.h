/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_FONT_H
#define AUXILIARYOS_GUI_FONT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_font gui_font;
typedef struct gui_font_raster gui_font_raster;

/* Room for one glyph of the embedded faces at the highest supported density. */
#define GUI_FONT_RASTER_CAPACITY 4096U

struct gui_font_raster{
	const uint8_t*coverage;
	size_t stride;
	uint16_t width;
	uint16_t height;
	int16_t x;
	int16_t y;
};

typedef int(*gui_font_glyph_fn)(
	const gui_font*font,uint32_t code,uint8_t*rows,size_t row_count
);
typedef int(*gui_font_rasterize_fn)(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
);
/* Horizontal advance of one glyph, for faces that are not fixed width. */
typedef int(*gui_font_advance_fn)(
	const gui_font*font,uint32_t code,uint16_t*advance
);

struct gui_font{
	uint8_t glyph_width;
	uint8_t glyph_height;
	uint8_t advance;
	uint8_t line_gap;
	/* Glyphs carry their own advance and may overhang their cell. */
	bool proportional;
	gui_font_glyph_fn glyph;
	gui_font_rasterize_fn rasterize;
	gui_font_advance_fn advance_of;
};

extern const gui_font*gui_font_builtin(void);
extern const gui_font*gui_font_i18n(void);
/* Proportional face for window chrome; falls back to the fixed-width one. */
extern const gui_font*gui_font_ui(void);
/* Sizes the embedded faces for a density; fonts already handed out follow it. */
extern void gui_font_set_dpi(uint32_t dpi);
extern uint16_t gui_font_code_advance(const gui_font*font,uint32_t code);
extern int gui_font_rasterize(
	const gui_font*font,uint32_t code,gui_font_raster*raster,
	uint8_t*storage,size_t storage_size
);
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
