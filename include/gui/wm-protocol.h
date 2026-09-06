/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WM_PROTOCOL_H
#define AUXILIARYOS_GUI_WM_PROTOCOL_H

#include<stdint.h>
#include<sys/window.h>

#define WM_SOCKET_DEFAULT "/tmp/wm.sock"
#define WM_TITLEBAR_HEIGHT 28U
#define WM_BORDER_WIDTH 4U
#define WM_BORDER_FOCUSED_ARGB UINT32_C(0xff539bd1)
#define WM_BORDER_INACTIVE_ARGB UINT32_C(0xff49505a)
#define WM_DESKTOP_PANEL_HEIGHT 40U
#define WM_DESKTOP_WORKAREA_BOTTOM_INSET 104U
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

#define WM_ACTIVITY_VERSION 1U
#define WM_SNAPSHOT_VERSION 1U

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

struct wm_activity_info{
	uint32_t version;
	uint32_t size;
	uint64_t timestamp_ms;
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
