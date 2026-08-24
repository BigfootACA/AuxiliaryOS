/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_GEOMETRY_H
#define AUXILIARYOS_GUI_GEOMETRY_H

#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_point gui_point;
typedef struct gui_size gui_size;
typedef struct gui_rect gui_rect;

struct gui_point{
	int32_t x;
	int32_t y;
};

struct gui_size{
	uint32_t width;
	uint32_t height;
};

struct gui_rect{
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

extern gui_rect gui_rect_make(int32_t x,int32_t y,uint32_t width,uint32_t height);
extern bool gui_rect_empty(const gui_rect*rect);
extern bool gui_rect_contains(const gui_rect*rect,gui_point point);
extern bool gui_rect_intersect(const gui_rect*first,const gui_rect*second,gui_rect*result);
extern gui_rect gui_rect_union(const gui_rect*first,const gui_rect*second);
extern gui_rect gui_rect_translate(const gui_rect*rect,int32_t x,int32_t y);
extern gui_rect gui_rect_inset(const gui_rect*rect,uint32_t amount);
extern gui_rect gui_rect_clamp(const gui_rect*rect,const gui_rect*bounds);

#ifdef __cplusplus
}
#endif

#endif
