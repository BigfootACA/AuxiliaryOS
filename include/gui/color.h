/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_COLOR_H
#define AUXILIARYOS_GUI_COLOR_H

#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_color gui_color;

/* A straight-alpha RGBA colour, as decoded images and terminal cells carry it. */
struct gui_color{
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t alpha;
};

#define GUI_COLOR(_r,_g,_b,_a) ((gui_color){(_r),(_g),(_b),(_a)})
#define GUI_COLOR_BLACK GUI_COLOR(0,0,0,255)
#define GUI_COLOR_WHITE GUI_COLOR(255,255,255,255)
#define GUI_COLOR_TRANSPARENT GUI_COLOR(0,0,0,0)

#ifdef __cplusplus
}
#endif

#endif
