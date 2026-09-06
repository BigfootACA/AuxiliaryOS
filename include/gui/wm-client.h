/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WM_CLIENT_H
#define AUXILIARYOS_GUI_WM_CLIENT_H

#include<gui/wm-protocol.h>
#include<stdbool.h>
#include<stddef.h>

#ifdef __cplusplus
extern "C"{
#endif

extern int gui_wm_client_list(
	const char*socket_path,struct wm_window_info*windows,size_t capacity,
	size_t*count
);
extern int gui_wm_client_activate(const char*socket_path,uint32_t window_id);
extern int gui_wm_client_close(const char*socket_path,uint32_t window_id);
extern int gui_wm_client_minimize(const char*socket_path,uint32_t window_id);
extern int gui_wm_client_toggle_maximize(
	const char*socket_path,uint32_t window_id
);
extern int gui_wm_client_snap_left(const char*socket_path,uint32_t window_id);
extern int gui_wm_client_snap_right(const char*socket_path,uint32_t window_id);
extern int gui_wm_client_restore_or_minimize(
	const char*socket_path,uint32_t window_id,bool*minimized
);
extern int gui_wm_client_show_desktop(const char*socket_path);
extern int gui_wm_client_reload_prefs(const char*socket_path);
extern int gui_wm_client_ime_show(const char*socket_path,uint32_t window_id);
extern int gui_wm_client_ime_hide(const char*socket_path);
extern int gui_wm_client_inject_key(
	const char*socket_path,uint32_t keycode,bool pressed
);
extern int gui_wm_client_ime_status(
	const char*socket_path,uint32_t*window_id,bool*visible
);
extern int gui_wm_client_activity_status(
	const char*socket_path,uint64_t*timestamp_ms
);
extern int gui_wm_client_set_workarea(
	const char*socket_path,uint32_t window_id,uint32_t top,uint32_t bottom
);
extern int gui_wm_client_snapshot(
	const char*socket_path,uint32_t window_id,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
);

#ifdef __cplusplus
}
#endif

#endif
