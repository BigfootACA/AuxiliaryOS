/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_WINDOW_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_WINDOW_MANAGER_PRIVATE_H

#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/wm-protocol.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/window.h>

#define WM_INITIAL_FRAME_CAPACITY 8U
#define WM_INITIAL_IPC_CAPACITY 8U
#define WM_IPC_LISTEN_BACKLOG 128

typedef struct wm_frame wm_frame;
typedef struct wm_state wm_state;

struct wm_frame{
	uint32_t client_id;
	uint32_t frame_id;
	aux_lv_window*window;
	lv_obj_t*title_label;
	lv_obj_t*close_btn;
	char title[WINDOW_TITLE_MAX];
	int64_t client_x;
	int64_t client_y;
	uint32_t client_width;
	uint32_t client_height;
	bool dragging;
	bool pressing;
	int64_t drag_pointer_x;
	int64_t drag_pointer_y;
	int64_t drag_origin_x;
	int64_t drag_origin_y;
	bool alive;
};

struct wm_ipc_client{
	int fd;
	struct wm_request request;
	size_t received;
};

struct wm_state{
	unsigned output;
	char socket_path[108];
	gui_window_client manager;
	uint64_t cookie;
	uint64_t manager_generation;
	uint32_t output_width;
	uint32_t output_height;
	shell_prefs prefs;
	uint32_t status_h;
	uint32_t nav_h;
	uint32_t ime_h;
	bool mobile_layout;
	bool ime_visible;
	uint32_t ime_target;
	uint32_t shell_window_id;
	bool locked;
	wm_frame**frames;
	size_t frame_count;
	size_t frame_capacity;
	int listen_fd;
	struct wm_ipc_client*ipc_clients;
	size_t ipc_count;
	size_t ipc_capacity;
	aux_lv_window*cursor_window;
	uint32_t cursor_id;
	int64_t cursor_x;
	int64_t cursor_y;
	bool cursor_ready;
	uint64_t cursor_restack_ms;
	uint32_t raised_focus_id;
	bool running;
	bool once;
};

extern int wm_state_open(wm_state*state,unsigned output,const char*socket_path,bool once);
extern void wm_state_close(wm_state*state);
extern int wm_state_step(wm_state*state,int timeout_ms);
extern int wm_state_reload_prefs(wm_state*state);
extern void wm_state_apply_layout(wm_state*state);
extern int wm_ipc_client_reserve(wm_state*state,size_t needed);

#endif
