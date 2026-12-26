/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_WINDOW_H
#define AUXILIARYOS_GUI_LVGL_WINDOW_H

#include<gui/window-client.h>
#include<stdbool.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct aux_lv_window aux_lv_window;
typedef struct lv_timer_t lv_timer_t;
typedef struct lv_anim_t lv_anim_t;
typedef void(*aux_lv_window_event_observer)(
	void*opaque,aux_lv_window*window,const struct window_event*event
);
/*
 * Runs synchronously after a successful present, once that frame's
 * accessibility has been published. The callback may destroy the window;
 * it must then return without using the pointer again.
 */
typedef void(*aux_lv_window_present_observer)(
	void*opaque,aux_lv_window*window,uint64_t frame
);

/* A present or poll observer destroyed the window; the caller must not use it again. */
#define AUX_LV_WINDOW_DESTROYED 1
typedef void(*aux_lv_window_destroy_observer)(void*opaque);
typedef void(*aux_lv_window_retire_observer)(void*opaque);
/* Runs on the LVGL owner thread before timer dispatch.  next_ms is the
 * owner's deadline and UINT32_MAX means that it has no deadline. */
typedef int(*aux_lv_window_poll_observer)(
	void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms
);

struct aux_lv_window_create{
	unsigned output;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	uint32_t role;
	const char*title;
	const char*application;
	bool decorated;
	bool fullscreen;
	bool disable_keypad;
	/* Map hardware volume keys to focus navigation for menus that opt in. */
	bool map_volume_keys;
	bool disable_cursor;
	bool no_input;
	bool no_keyboard_focus;
	bool monitor_ui;
	bool secure_input;
	bool start_hidden;
	/* A desktop activity starts hidden and draws only while visible. */
	bool activity;
	bool transparent;
	/* Placement capabilities declared to the kernel at Create time. */
	uint32_t capabilities;
	bool partial_flush;
	bool eink_policy;
	bool disable_animations;
	/*
	 * The caller publishes the window's accessibility tree itself. Otherwise
	 * a window that takes input gets one read off its LVGL objects.
	 */
	bool own_accessibility;
	const gui_window_client_ops*ops;
	void*ops_opaque;
	aux_lv_window_event_observer event_observer;
	void*event_opaque;
	aux_lv_window_present_observer present_observer;
	void*present_opaque;
};

extern int aux_lv_init(void);
extern void aux_lv_deinit(void);
extern void aux_lv_tick(uint32_t milliseconds);
/* Runs LVGL's due timers; returns the milliseconds until the next one. */
extern uint32_t aux_lv_timer_handler(void);
/* Returns the milliseconds until LVGL's next due timer without running it. */
extern uint32_t aux_lv_timer_next_ms(void);

extern aux_lv_window*aux_lv_window_create(const struct aux_lv_window_create*options);
extern void aux_lv_window_destroy(aux_lv_window*window);
extern gui_window_client*aux_lv_window_client(aux_lv_window*window);
extern aux_lv_window*aux_lv_window_for_display(void*display);
extern int aux_lv_window_set_transient(
	aux_lv_window*window,aux_lv_window*parent,bool modal
);
extern int aux_lv_window_set_secure_input(aux_lv_window*window,bool secure);
/* As map_volume_keys at creation, for a menu in a window its host made. */
extern int aux_lv_window_set_map_volume_keys(aux_lv_window*window,bool map);
extern int aux_lv_window_set_destroy_observer(
	aux_lv_window*window,aux_lv_window_destroy_observer observer,void*opaque
);
/* Runs before the display/client are released, while window hooks are live. */
extern int aux_lv_window_set_retire_observer(
	aux_lv_window*window,aux_lv_window_retire_observer observer,void*opaque
);
extern int aux_lv_window_set_input_observer(
	aux_lv_window*window,aux_lv_window_event_observer observer,void*opaque
);
extern int aux_lv_window_set_poll_observer(
	aux_lv_window*window,aux_lv_window_poll_observer observer,void*opaque
);
/*
 * An owner thread wake fd included in the blocking event wait, -1 for none;
 * ENOTSUP when the window's transport cannot wait for one.
 */
extern int aux_lv_window_set_wake_fd(aux_lv_window *window, int fd);
/*
 * Every frame of the window is this one colour, so the compositor need not
 * read it. Take it back with NULL before drawing anything else.
 */
extern int aux_lv_window_set_solid(aux_lv_window*window,const uint32_t*argb);
/* Suppress accessibility snapshots while a retained compositor transform moves. */
extern int aux_lv_window_set_accessibility_suspended(
	aux_lv_window*window,bool suspended
);
/* The display and client an LVGL window owns. */
extern void*aux_lv_window_display(aux_lv_window*window);
extern uint32_t aux_lv_window_id(const aux_lv_window*window);
/* False once the manager has destroyed the window. */
extern bool aux_lv_window_alive(const aux_lv_window*window);
extern bool aux_lv_window_ui_monitor(const aux_lv_window*window);
extern void*aux_lv_window_screen(aux_lv_window*window);
/*
 * Returns AUX_LV_WINDOW_DESTROYED when a callback destroyed the window, or a
 * negative errno on failure. Otherwise zero.
 */
extern int aux_lv_window_poll(aux_lv_window*window,int timeout_ms);
extern int aux_lv_window_wait_limit(const aux_lv_window*window,int timeout_ms);
extern int aux_lv_window_idle(aux_lv_window*window,int timeout_ms);
extern int aux_lv_window_dispatch(aux_lv_window*window);
extern int aux_lv_window_dispatch_input(aux_lv_window*window);
/* Completes the current outer UI turn for one pending kernel probe. */
extern int aux_lv_window_checkpoint(aux_lv_window*window);
/* The event observer consumed this input; skip the window's later handling. */
extern void aux_lv_window_consume_input(aux_lv_window *window);
/* The same destroyed result as aux_lv_window_poll() is returned here. */
extern int aux_lv_window_dispatch_transients(aux_lv_window*window);
extern int aux_lv_window_present(aux_lv_window*window);
extern bool aux_lv_window_needs_present(const aux_lv_window *window);
extern int aux_lv_window_schedule_frame(aux_lv_window*window);
extern void aux_lv_window_set_continuous_frame(aux_lv_window *window, bool enabled);
extern int aux_lv_window_scroll_rect(
	aux_lv_window *window, int32_t x, int32_t y,
	uint32_t width, uint32_t height, int32_t dy
);
extern int aux_lv_window_present_full(aux_lv_window*window);
/* Ambient owner present: ordinary application frame authority stays revoked. */
extern int aux_lv_window_present_ambient(aux_lv_window*window);
extern int aux_lv_window_refresh_rect(aux_lv_window*window,const gui_rect*rect);
extern void aux_lv_window_set_dpi(aux_lv_window*window,uint32_t dpi);
extern int aux_lv_window_set_partial_flush(aux_lv_window*window,bool enabled);
extern int aux_lv_window_set_eink_policy(aux_lv_window*window,bool enabled);
extern void aux_lv_window_set_disable_animations(aux_lv_window*window,bool disabled);
extern void aux_lv_window_become_default(aux_lv_window*window);
extern void aux_lv_window_set_refresh(aux_lv_window*window,bool enabled);
extern void aux_lv_window_set_refresh_rate(aux_lv_window*window,uint32_t hz);
extern void aux_lv_window_set_present_interval(aux_lv_window*window,unsigned milliseconds);
extern bool aux_lv_window_refresh_enabled(const aux_lv_window*window);
extern int aux_lv_window_set_refresh_period(aux_lv_window*window,uint32_t period_ms);
extern uint32_t aux_lv_window_refresh_period(const aux_lv_window*window);
extern void aux_lv_window_skip_flush_damage(aux_lv_window*window,bool skip);
extern bool aux_lv_window_flush_damage_skipped(const aux_lv_window*window);
extern int aux_lv_window_set_timers_paused(bool paused);
extern bool aux_lv_window_timers_paused(void);
/* Scene-scoped timer state; this never gates timers belonging to other windows. */
extern int aux_lv_window_set_scene_timers_paused(aux_lv_window*window,bool paused);
extern bool aux_lv_window_scene_timers_paused(const aux_lv_window*window);
extern int aux_lv_window_set_scene_animations_paused(aux_lv_window*window,bool paused);
extern bool aux_lv_window_scene_animations_paused(const aux_lv_window*window);
extern int aux_lv_window_register_scene_timer(aux_lv_window*window,lv_timer_t*timer);
extern int aux_lv_window_unregister_scene_timer(aux_lv_window*window,lv_timer_t*timer);
extern int aux_lv_window_register_scene_animation(aux_lv_window*window,lv_anim_t*animation);
extern int aux_lv_window_unregister_scene_animation(aux_lv_window*window,lv_anim_t*animation);
extern int aux_lv_window_set_input_enabled(aux_lv_window*window,bool enabled);
extern bool aux_lv_window_input_enabled(const aux_lv_window*window);
extern int aux_lv_window_cancel_input(aux_lv_window*window);
extern int aux_lv_window_set_frame_authority(aux_lv_window*window,bool enabled);
extern bool aux_lv_window_frame_authority(const aux_lv_window*window);
extern int aux_lv_window_set_gpu_enabled(aux_lv_window*window,bool enabled);
extern bool aux_lv_window_gpu_enabled(const aux_lv_window*window);
extern int aux_lv_window_set_screen_on(aux_lv_window*window,bool on);
extern bool aux_lv_window_screen_on(const aux_lv_window*window);
/* Resizes the window; LVGL draws into the buffer it gets in place of the old one, which goes. */
extern int aux_lv_window_resize(aux_lv_window*window,uint32_t width,uint32_t height,uint64_t cookie);
extern void aux_lv_window_inject_pointer(
	aux_lv_window*window,int32_t x,int32_t y,bool pressed
);
extern void aux_lv_window_inject_pointer_axis(
	aux_lv_window*window,uint16_t code,int32_t value
);
extern void aux_lv_window_inject_key(aux_lv_window*window,uint16_t code,int32_t value);
/* The character an evdev key types in the layout windows use, or 0. */
extern uint32_t aux_lv_key_text(uint32_t code,bool shift,bool caps_lock);
/* Normalizes one Linux gamepad axis to a focus action with a dead zone. */
extern void aux_lv_window_inject_gamepad_axis(
	aux_lv_window*window,uint16_t code,int32_t value,
	int32_t minimum,int32_t maximum,uint64_t source_serial
);
extern void aux_lv_window_get_pointer(
	const aux_lv_window*window,int32_t*x,int32_t*y,bool*pressed
);
/* The screen position of the last input event; false when it was injected. */
extern bool aux_lv_window_get_global_pointer(
	const aux_lv_window*window,int64_t*x,int64_t*y
);
extern bool aux_lv_window_take_click(aux_lv_window*window,int32_t*x,int32_t*y);
/*
 * The name a screen reader says for an LVGL object, in place of the text it
 * shows: an operator key showing a sign says what it does. NULL takes it back.
 */
extern int aux_lv_set_accessible_name(void*object,const char*name);
extern const char *aux_lv_get_accessible_name(void *object);
extern int aux_lv_set_accessible_role(void*object,gui_accessibility_role role);
extern int aux_lv_clear_accessible_role(void*object);

#ifdef __cplusplus
}
#endif

#endif
