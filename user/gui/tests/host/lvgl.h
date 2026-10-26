/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_TESTS_HOST_LVGL_H
#define AUXILIARYOS_TESTS_HOST_LVGL_H

#include<stdbool.h>
#include<stdint.h>

typedef struct lv_obj_t lv_obj_t;
typedef struct lv_display_t lv_display_t;
typedef struct lv_font_t lv_font_t;
typedef struct lv_theme_t lv_theme_t;
typedef struct lv_color_t{
	uint8_t red,green,blue;
}lv_color_t;

enum{
	LV_TEXT_ALIGN_AUTO,
	LV_TEXT_ALIGN_LEFT,
	LV_TEXT_ALIGN_CENTER,
	LV_TEXT_ALIGN_RIGHT,
};

enum{
	LV_TEXT_DECOR_NONE=0,
	LV_TEXT_DECOR_UNDERLINE=1,
	LV_TEXT_DECOR_STRIKETHROUGH=2,
};

enum{
	LV_BORDER_SIDE_NONE=0,
	LV_BORDER_SIDE_BOTTOM=2,
	LV_BORDER_SIDE_TOP=1,
	LV_BORDER_SIDE_LEFT=4,
	LV_BORDER_SIDE_RIGHT=8,
	LV_BORDER_SIDE_FULL=15,
};

static inline lv_color_t lv_color_make(uint8_t red,uint8_t green,uint8_t blue){
	return (lv_color_t){.red=red,.green=green,.blue=blue};
}

static inline lv_color_t lv_color_black(void){
	return lv_color_make(0,0,0);
}

#endif
