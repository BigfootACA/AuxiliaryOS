/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WALLPAPER_CLIENT_H
#define AUXILIARYOS_GUI_WALLPAPER_CLIENT_H

#include<gui/shell-prefs.h>
#include<ipcbus.h>
#include<stdbool.h>

#define GUI_WALLPAPER_BUS_PATH "/desktop/wallpaper"
#define GUI_WALLPAPER_STATE_NAME "State"
#define GUI_WALLPAPER_SET_PRESET "SetPreset"
#define GUI_WALLPAPER_EVENTS_NAME "Events"
#define GUI_WALLPAPER_ID_LENGTH 32U

typedef struct gui_wallpaper_state{
	char id[GUI_WALLPAPER_ID_LENGTH+1U];
	bool image;
	shell_prefs_wallpaper preset;
}gui_wallpaper_state;

/* Reads the authoritative state. The result is complete only on success. */
extern int gui_wallpaper_read(int bus,gui_wallpaper_state*state);
/* Sets a preset with an optimistic expected-id check. */
extern int gui_wallpaper_set_preset(
	int bus,const char*expected_id,shell_prefs_wallpaper preset,
	gui_wallpaper_state*state,bool*changed
);
extern int gui_wallpaper_watch_state(int bus,ipcbus_event_cb callback,void*userdata);
extern int gui_wallpaper_watch_events(int bus,ipcbus_event_cb callback,void*userdata);

#endif
