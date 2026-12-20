/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_DESKTOP_SHELL_WALLPAPER_H
#define AUXILIARYOS_DESKTOP_SHELL_WALLPAPER_H

#include <gui/shell-prefs.h>
#include <ipcbus.h>
#include <lvgl.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHELL_WALLPAPER_LIVE_FRAME_MS 100U

typedef struct shell_wallpaper_power_state{
	bool battery_present;
	bool charging;
	uint32_t percent;
	bool thermal_throttled;
	bool display_on;
}shell_wallpaper_power_state;

typedef struct shell_wallpaper_runtime{
	uint64_t next_frame_ms;
}shell_wallpaper_runtime;

enum shell_wallpaper_step{
	SHELL_WALLPAPER_STEP_NONE=0,
	SHELL_WALLPAPER_STEP_DRAW=1U<<0,
	SHELL_WALLPAPER_STEP_PRESENT=1U<<1,
	SHELL_WALLPAPER_STEP_SCHEDULE=1U<<2,
	SHELL_WALLPAPER_STEP_PAUSED=1U<<3,
};

extern const lv_image_dsc_t *shell_wallpaper_image(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height
);

extern const lv_image_dsc_t *shell_wallpaper_image_at(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height,uint64_t now_ms,bool power_save
);
extern bool shell_wallpaper_is_light(
	shell_prefs_wallpaper wallpaper, shell_prefs_theme theme
);

extern bool shell_wallpaper_power_save(
	bool battery_present,bool charging,uint32_t percent
);

extern bool shell_wallpaper_power_save_state(
	const shell_wallpaper_power_state*state
);

extern unsigned shell_wallpaper_runtime_step(
	shell_wallpaper_runtime*runtime,uint64_t now_ms,
	const shell_wallpaper_power_state*power
);
extern void shell_wallpaper_runtime_reset(shell_wallpaper_runtime*runtime);

/* Read Linux thermal, framebuffer and backlight state; missing sysfs is benign. */
extern bool shell_wallpaper_thermal_throttled(const char*root);
extern bool shell_wallpaper_display_on(const char*root);
extern bool shell_wallpaper_display_on_bus(int bus,unsigned output);
extern bool shell_wallpaper_display_power_view(ipcbus_view value);
extern void shell_wallpaper_release(void);
extern size_t shell_wallpaper_resource_bytes(void);

/* Apply service state without loading or saving the wider shell preferences. */
extern int shell_wallpaper_apply_service_state(
	shell_prefs*prefs,bool image,shell_prefs_wallpaper preset
);

extern void shell_wallpaper_event_handle(
	int*state_watch,int*events_watch,bool*wallpaper_due,
	const ipcbus_message*message
);

#ifdef __cplusplus
}
#endif

#endif
