/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WM_CLIENT_H
#define AUXILIARYOS_GUI_WM_CLIENT_H

/*
 * Calls to the window manager at path on the process's bus, WM_BUS_PATH for
 * NULL. Each is 0, or -1 and errno, ENOENT when no manager serves path.
 */

#include<gui/wm-protocol.h>
#include<gui/tablet-shell.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>

#ifdef __cplusplus
extern "C"{
#endif

/* Where the manager of display output serves: 0, or -1 and ENAMETOOLONG when it does not fit. */
extern int gui_wm_client_path(unsigned output,char*path,size_t length);
extern int gui_wm_client_scene_tasks(
	const char*path,struct wm_window_info*windows,size_t capacity,
	size_t*count
);
/* Whether the output is locked with no lock screen up, which the shell has to show. */
extern int gui_wm_client_lock_pending(const char*path,bool*pending);
extern int gui_wm_client_attach_shell(const char*path,uint32_t id,uint64_t birth);
extern int gui_wm_client_activate(const char*path,uint32_t window_id,uint64_t birth);
/* The same for a caller that went by the Scene at rev: -1 and ESTALE if a window came up since. */
extern int gui_wm_client_activate_seen(const char*path,uint32_t window_id,uint64_t rev);
extern int gui_wm_client_close(const char*path,uint32_t window_id,uint64_t birth);
/* As a user closes it: a visible window whose application asked for it is asked first. */
extern int gui_wm_client_request_close(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_focus(const char*path,uint32_t window_id);
extern int gui_wm_client_move(
	const char*path,uint32_t window_id,int64_t x,int64_t y,
	uint32_t width,uint32_t height,uint32_t desktop
);
extern int gui_wm_client_migrate(
	const char*path,const char*source_path,uint32_t window_id,
	int64_t x,int64_t y,uint32_t width,uint32_t height,uint32_t desktop,
	uint32_t*replacement
);
extern int gui_wm_client_freeze_input(const char*path,uint32_t window_id);
extern int gui_wm_client_route_input(
	const char*path,uint32_t window_id,uint64_t generation
);
extern int gui_wm_client_placeholder(const char*path,uint32_t window_id,bool visible);
/* Shows a new window with its frame, so it never appears without one; -1 and errno without a manager. */
extern int gui_wm_client_show(const char*path,uint32_t window_id);
/* Shows a window over the whole output with no frame, above the panels. */
extern int gui_wm_client_show_fullscreen(const char*path,uint32_t window_id);
/* Makes id a transient child of parent_id; zero parent clears the relation. */
extern int gui_wm_client_set_transient(
	const char*path,uint32_t window_id,uint32_t parent_id,bool modal
);
extern int gui_wm_client_show_modal(const char*path,uint32_t window_id);
extern int gui_wm_client_hide_modal(const char*path,uint32_t window_id);
extern int gui_wm_client_lock_surface(const char*path,uint32_t window_id,bool enabled);
extern int gui_wm_client_minimize(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_toggle_maximize(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_snap_left(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_snap_right(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_snap_top_left(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_snap_top_right(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_snap_bottom_left(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_snap_bottom_right(const char*path,uint32_t window_id,uint64_t birth);
extern int gui_wm_client_restore_or_minimize(
	const char*path,uint32_t window_id,uint64_t birth,bool*minimized
);
/* Place two windows side by side; ratio is the left pane in 1/10000. */
extern int gui_wm_client_split(
	const char*path,uint32_t left_id,uint32_t right_id,uint32_t ratio
);
extern int gui_wm_client_set_split_ratio(const char*path,uint32_t ratio);
extern int gui_wm_client_float(const char*path,uint32_t window_id);
extern int gui_wm_client_show_desktop(const char*path);
extern int gui_wm_client_show_recents(
	const char*path,int32_t x,int32_t y,uint32_t width,uint32_t height
);
extern int gui_wm_client_set_launch_origin(
	const char*path,int32_t x,int32_t y,uint32_t width,uint32_t height,bool cold
);
extern int gui_wm_client_set_recents_origin(
	const char*path,int32_t x,int32_t y,uint32_t width,uint32_t height
);
/* Covers the output before the program has a window, and again after it ended. */
extern int gui_wm_client_arm_kiosk(const char*path);
extern int gui_wm_client_enter_kiosk(const char*path,uint32_t window_id);
extern int gui_wm_client_exit_kiosk(const char*path);
typedef struct gui_wm_kiosk_status{
	bool active;
	uint32_t window_id;
	/* An id is given out again, its birth is not; 0 with no window. */
	uint64_t window_birth;
}gui_wm_kiosk_status;
extern int gui_wm_client_kiosk_status(
	const char*path,gui_wm_kiosk_status*status
);
extern int gui_wm_client_ime_show(const char*path,uint32_t window_id);
extern int gui_wm_client_ime_hide(const char*path,uint32_t window_id);
/* The user calls the on-screen keyboard up, which shows it even with a keyboard plugged in, or puts it down. */
extern int gui_wm_client_ime_request(const char*path,bool shown);
extern int gui_wm_client_inject_key(const char*path,uint32_t keycode,bool pressed);
/* A key for one window, whatever has the focus: the shell's Back for the app in front. */
extern int gui_wm_client_send_key(const char*path,uint32_t window_id,uint64_t birth,uint32_t keycode,bool pressed);
/* A target of 0 chooses none, and ends the choice. */
extern int gui_wm_client_choose_layout(
	const char*path,uint32_t mode,uint32_t source_id,uint32_t target_id
);
/* Raw Linux gamepad/touch input for one window, including neutral and SYN values. */
extern int gui_wm_client_send_input(
	const char*path,uint32_t window_id,uint32_t source_kind,
	uint16_t source_bustype,uint16_t source_vendor,uint16_t source_product,
	uint16_t source_version,uint16_t input_type,uint16_t input_code,
	int32_t input_value,uint64_t timestamp_ms,uint64_t sequence
);
extern int gui_wm_client_touchpad_route(
	const char*path,uint16_t source_bustype,uint16_t source_vendor,
	uint16_t source_product,uint16_t source_version,bool grabbed
);
/* Pause or resume the focused application through the WM lifecycle contract. */
extern int gui_wm_client_handheld_lifecycle(
	const char*path,uint32_t window_id,const char*method,uint32_t generation
);
extern int gui_wm_client_handheld_lifecycle_state(
	const char*path,uint32_t window_id,const char*method,uint32_t generation,
	bool*paused,int32_t*owner_pid,bool*target_gone
);
extern int gui_wm_client_handheld_lifecycle_ack(
	const char*path,uint32_t window_id,const char*method,uint32_t generation
);
typedef int(*gui_wm_client_send_key_test_hook)(
	const char*path,uint32_t window_id,uint32_t keycode,bool pressed,void*opaque
);
extern void gui_wm_client_test_set_send_key_hook(
	gui_wm_client_send_key_test_hook hook,void*opaque
);
typedef int(*gui_wm_client_send_input_test_hook)(
	const char*path,uint32_t window_id,uint32_t source_kind,
	uint16_t source_bustype,uint16_t source_vendor,uint16_t source_product,
	uint16_t source_version,uint16_t input_type,uint16_t input_code,
	int32_t input_value,void*opaque
);
typedef int(*gui_wm_client_touchpad_route_test_hook)(
	const char*path,uint16_t source_bustype,uint16_t source_vendor,
	uint16_t source_product,uint16_t source_version,bool grabbed,void*opaque
);
extern void gui_wm_client_test_set_touchpad_hooks(
	gui_wm_client_send_input_test_hook send_input,
	gui_wm_client_touchpad_route_test_hook route,void*opaque
);
typedef struct gui_wm_ime_status{
	uint32_t window_id;
	uint64_t birth;
	/* The on-screen keyboard should show. */
	bool visible;
	/* The touchscreen was used last, so a desktop shows the keyboard too. */
	bool touch;
	/* A text field wants input, whether the on-screen keyboard shows for it or not. */
	bool field;
	/* A typing keyboard is plugged in. */
	bool keyboard;
	/* The focused text target is a terminal that needs extra control keys. */
	bool terminal;
}gui_wm_ime_status;

extern int gui_wm_client_ime_status(const char*path,gui_wm_ime_status*status);
extern int gui_wm_client_activity_status(
	const char*path,uint64_t*timestamp_ms
);
typedef struct gui_wm_navigation_state{
	uint32_t schema;
	uint64_t epoch;
	uint64_t revision;
	uint32_t action;
	uint32_t window_id;
	uint32_t edge;
	uint32_t mode;
	uint32_t changes;
	bool immersive;
	bool handle_visible;
	bool back_handler;
	uint32_t layout_mode;
	uint32_t layout_source;
	uint32_t layout_selected;
	uint32_t layout_targets[8];
	size_t layout_target_count;
}gui_wm_navigation_state;
extern int gui_wm_client_navigation_state(
	const char*path,gui_wm_navigation_state*state
);
/*
 * Ask the manager for an icon. On success *fd is a read-only descriptor for
 * the shared pixels, which the caller maps and closes when done with it.
 */
extern int gui_wm_client_icon(
	const char*path,const char*name,uint32_t size,
	struct wm_icon_info*info,int*fd
);
extern int gui_wm_client_set_workarea(
	const char*path,uint32_t window_id,uint32_t top,uint32_t bottom
);
/* Whether the manager holds requested rotations until the shell unlocks. */
extern int gui_wm_client_set_rotation_lock(const char*path,uint32_t window_id,bool locked);
/* The insets the manager keeps windows clear of: the shell's bars, or its defaults. */
extern int gui_wm_client_workarea(const char*path,uint32_t*top,uint32_t*bottom);
/* Publish the shell's cutout-safe insets for its window. */
extern int gui_wm_client_set_safe_area(
	const char*path,uint32_t window_id,
	uint32_t left,uint32_t top,uint32_t right,uint32_t bottom
);
/* The shell's cutout-safe insets, zero until the shell publishes them. */
extern int gui_wm_client_safe_area(const char*path,gui_safe_insets*insets);
/* Let window_id draw under the cutout; ordinary windows stay inside the safe area. */
extern int gui_wm_client_set_cutout_extend(
	const char*path,uint32_t window_id,bool extend
);
extern int gui_wm_client_snapshot(
	const char*path,uint32_t window_id,uint64_t birth,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
);
/* The whole output as shown, in BGRA8888 rows of result->stride bytes; free *pixels when done. */
extern int gui_wm_client_screenshot(
	const char*path,void**pixels,struct wm_snapshot_info*result
);
/*
 * Hear Changed on the process's bus: the subscription's handle, or -1 and
 * errno. The callback reads what changed with gui_wm_client_changes.
 */
extern int gui_wm_client_watch(const char*path,ipcbus_event_cb callback,void*userdata);
/*
 * The WM_CHANGE_* bits a Changed message carries; all of them for a manager
 * that came or went, or events lost, since anything may have changed then.
 */
extern uint32_t gui_wm_client_changes(const ipcbus_message*message);

#ifdef __cplusplus
}
#endif

#endif
