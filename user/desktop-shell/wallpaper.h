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

extern const lv_image_dsc_t *shell_wallpaper_image(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height
);

extern const lv_image_dsc_t *shell_wallpaper_image_at(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height,uint64_t now_ms,bool power_save
);

extern bool shell_wallpaper_power_save(
	bool battery_present,bool charging,uint32_t percent
);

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
