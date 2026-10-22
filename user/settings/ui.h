/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_UI_H
#define AUXILIARYOS_USER_SETTINGS_UI_H

#include"settings-private.h"
#include"preferences.h"
#include<gui/lvgl-app-host.h>
#include<lvgl.h>
#include<sys/window.h>

typedef struct settings_ui_config settings_ui_config;

struct settings_ui_config{
	const settings_backend_ops*backend;
	void*backend_opaque;
	/* How a change is saved and announced: the preferences file and the session when NULL. */
	const settings_preferences_ops*preferences;
	void*preferences_opaque;
	/* The preferences shown first: read from the file when NULL. */
	const shell_prefs*prefs;
	/* The window manager to tell when there is no session; the output's own when NULL. */
	const char*socket_override;
	unsigned output;
};

/* Readies the pages before the window opens: 0, or -1 and errno. */
extern int settings_ui_init(const settings_ui_config*config);
/* Hides an input method still shown and releases what the pages hold. */
extern void settings_ui_destroy(void);
extern const shell_prefs*settings_ui_prefs(void);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void settings_build(lv_obj_t*screen,void*opaque);
extern int settings_event(const struct window_event*event,void*opaque);
/* An aux_lv_app_back_fn: a page goes back to the one it was opened from. */
extern enum aux_lv_app_back_result settings_back_step(void*opaque);

#endif
