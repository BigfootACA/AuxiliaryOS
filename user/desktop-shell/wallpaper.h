/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_DESKTOP_SHELL_WALLPAPER_H
#define AUXILIARYOS_DESKTOP_SHELL_WALLPAPER_H

#include <gui/shell-prefs.h>
#include <lvgl.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_image_dsc_t *shell_wallpaper_image(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height
);

#ifdef __cplusplus
}
#endif

#endif
