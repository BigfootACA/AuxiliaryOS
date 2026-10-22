/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WM_PROTOCOL_H
#define AUXILIARYOS_GUI_WM_PROTOCOL_H

#include<stdint.h>
#include<sys/window.h>
#include<gui/shell-prefs.h>

#define WM_SOCKET_DEFAULT "/tmp/wm.sock"
/* Desktop chrome sizes at SHELL_PREFS_DPI_DEFAULT, scaled to the process ui dpi. */
#define WM_TITLEBAR_HEIGHT_BASE 34U
#define WM_TITLEBAR_HEIGHT shell_prefs_px(WM_TITLEBAR_HEIGHT_BASE)
#define WM_BORDER_WIDTH_BASE 2U
#define WM_BORDER_WIDTH shell_prefs_px(WM_BORDER_WIDTH_BASE)
#define WM_BORDER_FOCUSED_ARGB UINT32_C(0xff539bd1)
#define WM_BORDER_INACTIVE_ARGB UINT32_C(0xff49505a)
#define WM_DESKTOP_PANEL_HEIGHT_BASE 40U
#define WM_DESKTOP_PANEL_HEIGHT shell_prefs_px(WM_DESKTOP_PANEL_HEIGHT_BASE)
#define WM_MOBILE_STATUS_HEIGHT_BASE 32U
#define WM_MOBILE_NAV_HEIGHT_BASE 48U
#define WM_MOBILE_STATUS_HEIGHT WM_MOBILE_STATUS_HEIGHT_BASE
#define WM_MOBILE_NAV_HEIGHT WM_MOBILE_NAV_HEIGHT_BASE

#define WM_MSG_LIST          1U
#define WM_MSG_ACTIVATE      2U
#define WM_MSG_CLOSE         3U
#define WM_MSG_SHOW_DESKTOP  4U
#define WM_MSG_RELOAD_PREFS  5U
#define WM_MSG_IME_SHOW      6U
#define WM_MSG_IME_HIDE      7U
#define WM_MSG_INJECT_KEY    8U
#define WM_MSG_IME_STATUS    9U
#define WM_MSG_REPLY_OK  10U
#define WM_MSG_REPLY_ERR 11U
#define WM_MSG_REPLY_END 12U
#define WM_MSG_MINIMIZE       13U
#define WM_MSG_TOGGLE_MAXIMIZE 14U
#define WM_MSG_SNAP_LEFT       15U
#define WM_MSG_SNAP_RIGHT      16U
#define WM_MSG_RESTORE_OR_MINIMIZE 17U
#define WM_MSG_ACTIVITY_STATUS 18U
#define WM_MSG_SNAPSHOT        19U
#define WM_MSG_SET_WORKAREA    20U
#define WM_MSG_ICON            21U
/* The whole output as shown, at its own size: a wm_snapshot_info with window_id 0, then the pixels. */
#define WM_MSG_SCREENSHOT      22U
/*
 * Keep the connection open after the reply: the manager then writes a
 * WM_MSG_NOTIFY whenever something a shell would otherwise poll for changes,
 * with the WM_CHANGE_* bits in window_id. Several changes may share one.
 */
#define WM_MSG_SUBSCRIBE       23U
#define WM_MSG_NOTIFY          24U

/* The window list: a window came, went, moved, was retitled or took the focus. */
#define WM_CHANGE_WINDOWS  UINT32_C(0x00000001)
/* The launcher shortcut was seen; WM_MSG_ACTIVITY_STATUS has the new count. */
#define WM_CHANGE_LAUNCHER UINT32_C(0x00000002)
#define WM_CHANGE_IME      UINT32_C(0x00000004)
/* Someone asked for the saved preferences to be read again. */
#define WM_CHANGE_PREFS    UINT32_C(0x00000008)

#define WM_ACTIVITY_VERSION 2U
#define WM_SNAPSHOT_VERSION 1U

/*
 * Manager-side state added to the kernel's WINDOW_STATE_* bits in
 * wm_window_info.flags, so the shell can tell a maximised window from a
 * merely large one without asking for each frame.
 */
#define WM_WINDOW_FLAG_MAXIMIZED UINT32_C(0x00010000)
#define WM_WINDOW_FLAG_SNAPPED   UINT32_C(0x00020000)

#define WM_RESTORE_RESULT_RESTORED  1U
#define WM_RESTORE_RESULT_MINIMIZED 2U

struct wm_request{
	uint32_t type;
	uint32_t window_id;
	uint32_t reserved[2];
};

struct wm_window_info{
	uint32_t id;
	uint32_t desktop_id;
	uint32_t flags;
	int32_t owner_pid;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint64_t frame;
	char title[WINDOW_TITLE_MAX];
};

/*
 * The manager keeps one decoded copy of every icon it is asked for and hands
 * out descriptors to it, so a shell, a taskbar and a titlebar share the same
 * pixels instead of each decoding and holding their own.
 */
#define WM_ICON_NAME_MAX 64U
#define WM_ICON_FORMAT_ARGB8888 0U

struct wm_icon_request{
	uint32_t size;
	uint32_t reserved;
	char name[WM_ICON_NAME_MAX];
};

struct wm_icon_info{
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint64_t bytes;
};

struct wm_activity_info{
	uint32_t version;
	uint32_t size;
	uint64_t timestamp_ms;
	/*
	 * How many times the manager has seen the launcher shortcut since it
	 * started. The shell polls this status every tick anyway, so a counter
	 * here lets a shortcut pressed over any window reach the launcher
	 * without the shell needing keyboard focus.
	 */
	uint32_t launcher_requests;
	uint32_t reserved;
};

struct wm_snapshot_info{
	uint32_t version;
	uint32_t size;
	uint32_t window_id;
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t reserved0;
	uint64_t frame;
	uint64_t data_size;
	uint64_t reserved[2];
};

#endif
