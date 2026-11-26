/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_IMAGE_ANIMATION_H
#define AUXILIARYOS_GUI_IMAGE_ANIMATION_H

#include<gui/image-client.h>
#include<lvgl.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_image_animation_player gui_image_animation_player;

/*
 * Play an attached animation on one lv_image object without copying pixels.
 * A successful create takes ownership of view; destroy releases its mapping.
 */
extern gui_image_animation_player*gui_image_animation_player_create(
	lv_obj_t*image,gui_image_animation_view*view
);
extern gui_image_animation_player*gui_image_animation_player_create_at(
	lv_obj_t*image,gui_image_animation_view*view,uint64_t now_ms
);
extern void gui_image_animation_player_pause(gui_image_animation_player*player);
extern void gui_image_animation_player_resume(gui_image_animation_player*player);
extern void gui_image_animation_player_resume_at(gui_image_animation_player*player,uint64_t now_ms);
/* Pause only players that were running and restore that set on resume. */
extern void gui_image_animation_pause_all(void);
extern void gui_image_animation_resume_all(void);
/* Pause only players whose LVGL object belongs to display. */
extern int gui_image_animation_pause_display(lv_display_t*display);
extern int gui_image_animation_resume_display(lv_display_t*display);
extern bool gui_image_animation_ambient_paused(void);
extern void gui_image_animation_player_destroy(gui_image_animation_player*player);
extern uint32_t gui_image_animation_player_frame(const gui_image_animation_player*player);
extern bool gui_image_animation_player_playing(const gui_image_animation_player*player);
/* Advance by the monotonic clock; explicit now_ms keeps tests deterministic. */
extern void gui_image_animation_player_advance(gui_image_animation_player*player,uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
