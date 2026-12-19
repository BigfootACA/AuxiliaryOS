/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _GUI_LVGL_GFX2D_H
#define _GUI_LVGL_GFX2D_H
#include<gui/geometry.h>
#include<lvgl.h>

#define AUX_LV_GFX2D_TASK_TYPES 32U
#define AUX_LV_IMAGE_FLAG_IMMUTABLE LV_IMAGE_FLAGS_USER1

typedef struct aux_lv_gfx2d_stats{
	uint64_t gpu_tasks,cpu_tasks,software_tasks,unknown_tasks,gpu_ops,cpu_ops;
	uint64_t software_by_type[AUX_LV_GFX2D_TASK_TYPES];
	uint64_t cpu_by_type[AUX_LV_GFX2D_TASK_TYPES];
}aux_lv_gfx2d_stats;

extern lv_draw_unit_t*aux_lv_gfx2d_init(void);
extern void aux_lv_gfx2d_display_attach(void*display,void*client);
extern void aux_lv_gfx2d_set_opaque(void*display,bool opaque);
extern void aux_lv_gfx2d_display_suspend(void *display);
extern void aux_lv_gfx2d_display_destroy(void*display);
extern int aux_lv_gfx2d_get_stats(void*display,aux_lv_gfx2d_stats*out);
extern int aux_lv_gfx2d_flush(void*display);
extern uint32_t aux_lv_gfx2d_commit_bo(void*display);
extern void aux_lv_gfx2d_swap_bo(void*display,bool ok);
extern bool aux_lv_gfx2d_active(void*display);
extern void aux_lv_gfx2d_release_image(void*display,const void*data);
extern void aux_lv_gfx2d_set_enabled(void*display,bool enabled);
extern void aux_lv_gfx2d_prewarm_tint(void*display,const void*data,uint32_t recolor,uint8_t opa);
extern int aux_lv_gfx2d_capture_rect(
	void*display,uint32_t x,uint32_t y,uint32_t w,uint32_t h,lv_image_dsc_t*out
);
extern int aux_lv_gfx2d_sync_back_buffer(void*display);
extern int aux_lv_gfx2d_scroll_rect(
	void *display, int32_t x, int32_t y,
	uint32_t width, uint32_t height, int32_t dy
);
extern void aux_lv_gfx2d_expand_damage(void *display, gui_rect *damage);
extern bool aux_lv_gfx2d_display_clean(void*display);
extern void aux_lv_gfx2d_release_snapshot(void*display);
#endif
