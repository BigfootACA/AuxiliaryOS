/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_THEME_H
#define AUXILIARYOS_GUI_THEME_H

#include<stdint.h>
#include<stdbool.h>
#include<gui/color.h>
#include<gui/shell-prefs.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_theme gui_theme;
typedef enum gui_theme_density gui_theme_density;

enum gui_theme_density{
	GUI_THEME_COMPACT,
	GUI_THEME_DESKTOP,
	GUI_THEME_TOUCH,
};

struct gui_theme{
	gui_color background;
	gui_color surface;
	gui_color surface_alt;
	gui_color foreground;
	gui_color muted;
	gui_color accent;
	gui_color accent_text;
	gui_color border;
	gui_color focus;
	uint16_t border_width;
	uint16_t radius;
	uint16_t padding;
	uint16_t spacing;
	uint16_t control_height;
	bool high_contrast;
	/* Shell preference this palette came from, for gui_theme_sync(). */
	shell_prefs_theme kind;
	/* Theme pack id, empty for a legacy palette. */
	char pack[64];
};

extern void gui_theme_default(gui_theme*theme);
extern void gui_theme_light(gui_theme*theme);
/* Palette for an explicit shell preference. */
extern void gui_theme_select(gui_theme*theme,shell_prefs_theme kind);
/* Palette for the preference currently saved on disk. */
extern void gui_theme_load(gui_theme*theme);
/* Reload the saved palette into an existing theme; true when it changed. */
extern bool gui_theme_sync(gui_theme*theme);
extern int gui_theme_set_density(gui_theme*theme,gui_theme_density density);
extern void gui_theme_high_contrast(gui_theme*theme,bool enabled);
extern gui_color gui_theme_blend(gui_color first,gui_color second,uint8_t amount);
extern gui_color gui_theme_text_on(gui_color background);

#ifdef __cplusplus
}
#endif

#endif
