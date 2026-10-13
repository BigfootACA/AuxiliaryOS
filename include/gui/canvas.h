/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_CANVAS_H
#define AUXILIARYOS_GUI_CANVAS_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/geometry.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef enum gui_pixel_format gui_pixel_format;
typedef struct gui_color gui_color;
typedef struct gui_canvas gui_canvas;

enum gui_pixel_format{
	GUI_PIXEL_ARGB8888=0,
	GUI_PIXEL_XRGB8888,
	GUI_PIXEL_RGB565,
};

struct gui_color{
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t alpha;
};

struct gui_canvas{
	uint8_t*pixels;
	size_t buffer_size;
	size_t stride;
	uint32_t width;
	uint32_t height;
	gui_pixel_format format;
	gui_rect clip;
	gui_rect damage;
	bool damage_valid;
};

#define GUI_COLOR(_r,_g,_b,_a) ((gui_color){(_r),(_g),(_b),(_a)})
#define GUI_COLOR_BLACK GUI_COLOR(0,0,0,255)
#define GUI_COLOR_WHITE GUI_COLOR(255,255,255,255)
#define GUI_COLOR_TRANSPARENT GUI_COLOR(0,0,0,0)

extern size_t gui_canvas_bytes_per_pixel(gui_pixel_format format);
extern int gui_canvas_required_size(
	uint32_t width,uint32_t height,size_t stride,
	gui_pixel_format format,size_t*size
);
extern int gui_canvas_init(
	gui_canvas*canvas,void*buffer,size_t buffer_size,
	uint32_t width,uint32_t height,size_t stride,
	gui_pixel_format format
);
extern bool gui_canvas_valid(const gui_canvas*canvas);
extern int gui_canvas_set_clip(gui_canvas*canvas,const gui_rect*clip);
extern int gui_canvas_get_clip(const gui_canvas*canvas,gui_rect*clip);
extern int gui_canvas_clear(gui_canvas*canvas,gui_color color);
extern int gui_canvas_fill_rect(gui_canvas*canvas,const gui_rect*rect,gui_color color);
extern int gui_canvas_stroke_rect(
	gui_canvas*canvas,const gui_rect*rect,uint32_t width,gui_color color
);
extern int gui_canvas_fill_round_rect(
	gui_canvas*canvas,const gui_rect*rect,uint32_t radius,gui_color color
);
extern int gui_canvas_stroke_round_rect(
	gui_canvas*canvas,const gui_rect*rect,uint32_t radius,uint32_t width,
	gui_color color
);
extern int gui_canvas_put_pixel(gui_canvas*canvas,int32_t x,int32_t y,gui_color color);
extern int gui_canvas_get_pixel(const gui_canvas*canvas,int32_t x,int32_t y,gui_color*color);
extern int gui_canvas_blit(
	gui_canvas*destination,gui_point position,
	const gui_canvas*source,const gui_rect*source_rect
);
extern int gui_canvas_mark_damage(gui_canvas*canvas,const gui_rect*rect);
extern bool gui_canvas_take_damage(gui_canvas*canvas,gui_rect*rect);
extern int gui_canvas_restore_damage(gui_canvas*canvas,const gui_rect*rect);
extern int gui_canvas_draw_line(
	gui_canvas*canvas,gui_point first,gui_point second,gui_color color
);

#ifdef __cplusplus
}
#endif

#endif
