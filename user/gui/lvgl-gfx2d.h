/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _GUI_LVGL_GFX2D_H
#define _GUI_LVGL_GFX2D_H
#include<lvgl.h>

extern lv_draw_unit_t*aux_lv_gfx2d_init(void);
extern void aux_lv_gfx2d_display_attach(void*display,void*client);
extern void aux_lv_gfx2d_display_destroy(void*display);
#endif
