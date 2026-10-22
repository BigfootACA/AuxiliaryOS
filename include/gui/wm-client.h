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
	const char*socket_path,uint64_t*timestamp_ms,uint32_t*launcher_requests
);
/*
 * Ask the manager for an icon. On success *fd is a read-only descriptor for
 * the shared pixels, which the caller maps and closes when done with it.
 */
extern int gui_wm_client_icon(
	const char*socket_path,const char*name,uint32_t size,
	struct wm_icon_info*info,int*fd
);
extern int gui_wm_client_set_workarea(
	const char*socket_path,uint32_t window_id,uint32_t top,uint32_t bottom
);
extern int gui_wm_client_snapshot(
	const char*socket_path,uint32_t window_id,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
);
/* The whole output as shown, in BGRA8888 rows of result->stride bytes; free *pixels when done. */
extern int gui_wm_client_screenshot(
	const char*socket_path,void**pixels,struct wm_snapshot_info*result
);
/*
 * Open a connection the manager reports changes on (WM_MSG_SUBSCRIBE). The
 * descriptor is non-blocking; poll it for input and close it when done.
 */
extern int gui_wm_client_subscribe(const char*socket_path);
/*
 * Read the notifications waiting on a subscription and add their WM_CHANGE_*
 * bits to *changes. Fails with EPIPE once the manager has gone; the caller
 * closes the descriptor and subscribes again.
 */
extern int gui_wm_client_read_changes(int fd,uint32_t*changes);

#ifdef __cplusplus
}
#endif

#endif
