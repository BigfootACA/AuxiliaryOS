/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SHELL_PREFS_H
#define AUXILIARYOS_GUI_SHELL_PREFS_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<ipcbus.h>
#include<gui/watch-shell.h>

#define SHELL_PREFS_PATH_DEFAULT "/etc/auxiliaryos-shell.prefs"
#define SHELL_PREFS_CONFIG_PATH "/desktop/shell"
#define SHELL_PREFS_FORMAT_VERSION 1U
#define SHELL_PREFS_PATH_MAX 4096U
#define SHELL_PREFS_DPI_DEFAULT 130U
/* A stored dpi of 0 follows the density the output reports. */
#define SHELL_PREFS_DPI_AUTO 0U
#define SHELL_PREFS_DPI_MIN 72U
#define SHELL_PREFS_DPI_MAX 480U
#define SHELL_PREFS_PIN_HASH_MAX 64U
#define SHELL_PREFS_LANGUAGE_MAX 16U
#define SHELL_PREFS_THEME_PACK_MAX 64U
#define SHELL_PREFS_THEME_PACK_DEFAULT "material3-dark"
#define SHELL_PREFS_GESTURE_EDGE_MIN 12U
#define SHELL_PREFS_GESTURE_EDGE_MAX 40U
/* Backlight brightness as a percentage of the panel's reported range. */
#define SHELL_PREFS_BRIGHTNESS_MIN 1U
#define SHELL_PREFS_BRIGHTNESS_MAX 100U
#define SHELL_PREFS_BRIGHTNESS_DEFAULT 100U
/* Pointer speed as a percentage of the raw evdev delta; 100 is unchanged. */
#define SHELL_PREFS_POINTER_SPEED_MIN 20U
#define SHELL_PREFS_POINTER_SPEED_MAX 200U
#define SHELL_PREFS_POINTER_SPEED_DEFAULT 100U
/* What a television crops off each edge, in thousandths of that dimension. */
#define SHELL_PREFS_OVERSCAN_SCALE 1000U
#define SHELL_PREFS_OVERSCAN_MAX 250U

typedef enum shell_prefs_mode{
	SHELL_PREFS_MODE_AUTO,
	SHELL_PREFS_MODE_DESKTOP,
	SHELL_PREFS_MODE_MOBILE,
	SHELL_PREFS_MODE_HANDHELD,
	SHELL_PREFS_MODE_EINK,
	SHELL_PREFS_MODE_TABLET,
	SHELL_PREFS_MODE_WATCH,
	SHELL_PREFS_MODE_CAR,
	SHELL_PREFS_MODE_TV,
}shell_prefs_mode;

typedef enum shell_prefs_theme{
	SHELL_PREFS_THEME_DARK,
	SHELL_PREFS_THEME_LIGHT,
	SHELL_PREFS_THEME_HIGH_CONTRAST,
}shell_prefs_theme;

typedef enum shell_prefs_nav{
	SHELL_PREFS_NAV_BUTTONS,
	SHELL_PREFS_NAV_GESTURES,
}shell_prefs_nav;

typedef enum shell_prefs_wallpaper{
	SHELL_PREFS_WALLPAPER_AUTO,
	SHELL_PREFS_WALLPAPER_AURORA,
	SHELL_PREFS_WALLPAPER_DUSK,
	SHELL_PREFS_WALLPAPER_MIST,
	SHELL_PREFS_WALLPAPER_SOLID,
	SHELL_PREFS_WALLPAPER_LIVE,
}shell_prefs_wallpaper;

typedef enum shell_prefs_form_factor{
	SHELL_FORM_FACTOR_UNKNOWN,
	SHELL_FORM_FACTOR_DESKTOP,
	SHELL_FORM_FACTOR_HANDHELD,
	SHELL_FORM_FACTOR_TABLET,
}shell_prefs_form_factor;

typedef struct shell_prefs{
	shell_prefs_mode mode;
	gui_watch_shape watch_shape;
	gui_watch_input watch_input;
	shell_prefs_theme theme;
	char theme_pack[SHELL_PREFS_THEME_PACK_MAX];
	shell_prefs_nav nav;
	uint32_t gesture_sensitivity;
	uint32_t gesture_edge_width_dp;
	bool gesture_handle_visible;
	bool gesture_immersive;
	shell_prefs_wallpaper wallpaper;
	uint32_t dpi;
	int32_t cutout_x;
	int32_t cutout_y;
	uint32_t cutout_w;
	uint32_t cutout_h;
	bool rotation_locked;
	bool lock_enabled;
	char lock_pin_hash[SHELL_PREFS_PIN_HASH_MAX];
	uint32_t idle_lock_sec;
	char language[SHELL_PREFS_LANGUAGE_MAX];
	uint32_t brightness;
	uint32_t pointer_speed;
	bool show_fps;
	uint32_t overscan_left;
	uint32_t overscan_top;
	uint32_t overscan_right;
	uint32_t overscan_bottom;
}shell_prefs;

extern void shell_prefs_init(shell_prefs*prefs);
/* NULL/empty path uses confd; explicit paths use the legacy file format. */
extern int shell_prefs_load(shell_prefs*prefs,const char*path);
extern int shell_prefs_save(const shell_prefs*prefs,const char*path);
extern int shell_prefs_watch(int bus,ipcbus_event_cb callback,void*userdata);
extern bool shell_prefs_changed(const ipcbus_message*message);
/* The bar is shown only when both the preference and the window state allow it. */
extern bool shell_prefs_gesture_handle_shown(
	const shell_prefs*prefs,bool navigation_handle_visible
);
extern uint32_t shell_prefs_scale(uint32_t base_px,uint32_t dpi);
/* The configured dpi, else the output's reported density clamped to the allowed range, else the default. */
extern uint32_t shell_prefs_resolve_dpi(uint32_t configured,uint32_t detected);
/*
 * Process-wide density for fixed-size desktop chrome (panels, title bars,
 * borders). Set it once the output's dpi is resolved; shell_prefs_px()
 * scales a size given at SHELL_PREFS_DPI_DEFAULT to it.
 */
extern void shell_prefs_set_ui_dpi(uint32_t dpi);
extern uint32_t shell_prefs_ui_dpi(void);
extern uint32_t shell_prefs_px(uint32_t base_px);
extern bool shell_prefs_mode_is_mobile(
	shell_prefs_mode mode,uint32_t width,uint32_t height
);
/* Classify an output from firmware physical size; unknown never guesses. */
extern shell_prefs_form_factor shell_prefs_form_factor_from_output(
	uint32_t width,uint32_t height,uint32_t width_mm,uint32_t height_mm
);
/* Resolve the same output and mode policy used by mobile shell layouts. */
extern bool shell_prefs_output_is_mobile(
	shell_prefs_form_factor form_factor,
	uint32_t width,uint32_t height,uint32_t width_mm,uint32_t height_mm,
	shell_prefs_mode mode
);
extern bool shell_prefs_mode_is_car(shell_prefs_mode mode);
/* width and height are the shown size; the cutout is in panel pixels, turned by rotation. */
extern void shell_prefs_safe_area(
	const shell_prefs*prefs,uint32_t width,uint32_t height,uint32_t rotation,
	uint32_t*status_h,uint32_t*nav_h
);
/* Whether the shown cutout sits in the left half of the status bar. */
extern bool shell_prefs_cutout_left(
	const shell_prefs*prefs,uint32_t width,uint32_t height,uint32_t rotation
);
extern int shell_prefs_store_pin(const char*pin,char*out,size_t out_size);
extern int shell_prefs_remove_pin(void);
extern bool shell_prefs_pin_matches(const shell_prefs*prefs,const char*pin);
extern const char*shell_prefs_mode_name(shell_prefs_mode mode);
extern const char*shell_prefs_theme_name(shell_prefs_theme theme);
extern const char*shell_prefs_theme_pack_default(shell_prefs_theme theme);
extern bool shell_prefs_theme_pack_valid(const char*id);
/* Follow a saved theme without replacing a custom pack with a legacy default. */
extern bool shell_prefs_theme_sync(shell_prefs*prefs,const shell_prefs*current);
extern const char*shell_prefs_nav_name(shell_prefs_nav nav);
extern const char*shell_prefs_wallpaper_name(shell_prefs_wallpaper wallpaper);
extern int shell_prefs_parse_mode(const char*text,shell_prefs_mode*mode);
extern int shell_prefs_parse_theme(const char*text,shell_prefs_theme*theme);
extern int shell_prefs_parse_nav(const char*text,shell_prefs_nav*nav);
extern int shell_prefs_parse_wallpaper(const char*text,shell_prefs_wallpaper*wallpaper);
extern bool shell_prefs_ui_changed(const shell_prefs*old,const shell_prefs*new);

#endif
