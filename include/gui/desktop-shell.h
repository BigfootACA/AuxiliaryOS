/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_DESKTOP_SHELL_H
#define AUXILIARYOS_GUI_DESKTOP_SHELL_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<limits.h>
#include<gui/canvas.h>
#include<gui/theme.h>
#include<linux/input.h>
#include<sys/window.h>
#include<gui/window-client.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_DESKTOP_SHELL_INITIAL_APPS 24U
#define GUI_DESKTOP_SHELL_INITIAL_TASKS 16U
#define GUI_DESKTOP_SHELL_INITIAL_DESKTOPS 8U
#define GUI_DESKTOP_SHELL_CLOCK_MAX 32U
#define GUI_DESKTOP_SHELL_NO_INDEX SIZE_MAX

typedef enum gui_desktop_shell_mode gui_desktop_shell_mode;
typedef enum gui_desktop_shell_theme gui_desktop_shell_theme;
typedef enum gui_desktop_shell_mobile_view gui_desktop_shell_mobile_view;
typedef enum gui_desktop_shell_hit_kind gui_desktop_shell_hit_kind;
typedef struct gui_desktop_shell_app gui_desktop_shell_app;
typedef struct gui_desktop_shell_task gui_desktop_shell_task;
typedef struct gui_desktop_shell_hit gui_desktop_shell_hit;
typedef struct gui_desktop_shell_layout gui_desktop_shell_layout;
typedef struct gui_desktop_shell_backend gui_desktop_shell_backend;
typedef struct gui_desktop_shell_input gui_desktop_shell_input;
typedef struct gui_desktop_shell_axis_input gui_desktop_shell_axis_input;
typedef struct gui_desktop_shell gui_desktop_shell;

enum gui_desktop_shell_mode{
	GUI_DESKTOP_SHELL_MODE_AUTO,
	GUI_DESKTOP_SHELL_MODE_DESKTOP,
	GUI_DESKTOP_SHELL_MODE_MOBILE,
};

enum gui_desktop_shell_theme{
	GUI_DESKTOP_SHELL_THEME_DARK,
	GUI_DESKTOP_SHELL_THEME_LIGHT,
	GUI_DESKTOP_SHELL_THEME_HIGH_CONTRAST,
};

enum gui_desktop_shell_mobile_view{
	GUI_DESKTOP_SHELL_MOBILE_HOME,
	GUI_DESKTOP_SHELL_MOBILE_APP,
	GUI_DESKTOP_SHELL_MOBILE_TASKS,
};

enum gui_desktop_shell_hit_kind{
	GUI_DESKTOP_SHELL_HIT_NONE,
	GUI_DESKTOP_SHELL_HIT_LAUNCHER,
	GUI_DESKTOP_SHELL_HIT_APP,
	GUI_DESKTOP_SHELL_HIT_TASK,
	GUI_DESKTOP_SHELL_HIT_TASK_CLOSE,
	GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS,
	GUI_DESKTOP_SHELL_HIT_TASK_NEXT,
	GUI_DESKTOP_SHELL_HIT_DESKTOP,
	GUI_DESKTOP_SHELL_HIT_DESKTOP_PREVIOUS,
	GUI_DESKTOP_SHELL_HIT_DESKTOP_NEXT,
	GUI_DESKTOP_SHELL_HIT_NAV_BACK,
	GUI_DESKTOP_SHELL_HIT_NAV_HOME,
	GUI_DESKTOP_SHELL_HIT_NAV_TASKS,
	GUI_DESKTOP_SHELL_HIT_LAUNCHER_PREVIOUS,
	GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT,
};

struct gui_desktop_shell_app{
	uint32_t id;
	char*name;
	char*command;
};

struct gui_desktop_shell_task{
	uint32_t id;
	uint32_t window_id;
	uint32_t desktop_id;
	int32_t owner_pid;
	uint64_t scene_generation;
	bool close_requested;
	char*title;
};

struct gui_desktop_shell_hit{
	gui_desktop_shell_hit_kind kind;
	size_t index;
};

struct gui_desktop_shell_layout{
	gui_rect bounds;
	gui_rect top_panel;
	gui_rect bottom_panel;
	gui_rect workspace;
	gui_rect launcher;
	gui_rect launcher_popup;
	gui_rect launcher_query;
	gui_rect launcher_previous;
	gui_rect launcher_page_label;
	gui_rect launcher_next;
	gui_rect clock;
	gui_rect nav_back;
	gui_rect nav_home;
	gui_rect nav_tasks;
	gui_rect task_previous;
	gui_rect task_next;
	gui_rect desktop_previous;
	gui_rect desktop_next;
	gui_rect*apps;
	gui_rect*desktop_apps;
	gui_rect*tasks;
	gui_rect*task_closes;
	gui_rect*desktops;
};

struct gui_desktop_shell_backend{
	int(*launch)(void*opaque,const gui_desktop_shell_app*app,uint32_t*task_id);
	int(*activate_task)(void*opaque,const gui_desktop_shell_task*task);
	int(*close_task)(void*opaque,const gui_desktop_shell_task*task);
	int(*activate_desktop)(void*opaque,uint32_t desktop_id);
	int(*present)(void*opaque,const gui_rect*damage);
	int(*clock_text)(void*opaque,char*buffer,size_t length);
};

struct gui_desktop_shell_axis_input{
	int64_t legacy;
	int64_t high_resolution;
	bool legacy_seen;
	bool high_resolution_seen;
};

struct gui_desktop_shell_input{
	gui_point pointer;
	int32_t abs_x_min;
	int32_t abs_x_max;
	int32_t abs_y_min;
	int32_t abs_y_max;
	int32_t pending_x;
	int32_t pending_y;
	bool absolute_x;
	bool absolute_y;
	bool pressed;
	bool pending_pressed;
	bool pending;
	uint32_t current_touch_slot;
	uint32_t touch_slot;
	gui_desktop_shell_axis_input vertical_axis;
	gui_desktop_shell_axis_input horizontal_axis;
	bool touch_active;
};

struct gui_desktop_shell{
	const gui_desktop_shell_backend*backend;
	void*backend_opaque;
	gui_desktop_shell_mode requested_mode;
	gui_desktop_shell_mode mode;
	gui_desktop_shell_theme theme_variant;
	gui_desktop_shell_mobile_view mobile_view;
	gui_theme theme;
	gui_desktop_shell_layout layout;
	gui_desktop_shell_app*apps;
	gui_desktop_shell_task*tasks;
	gui_rect*app_frames;
	gui_rect*desktop_app_frames;
	gui_rect*task_frames;
	gui_rect*task_close_frames;
	uint32_t*desktops;
	gui_rect*desktop_frames;
	size_t*launcher_matches;
	gui_desktop_shell_app app_storage[GUI_DESKTOP_SHELL_INITIAL_APPS];
	gui_rect app_frame_storage[GUI_DESKTOP_SHELL_INITIAL_APPS];
	gui_rect desktop_app_frame_storage[GUI_DESKTOP_SHELL_INITIAL_APPS];
	size_t launcher_match_storage[GUI_DESKTOP_SHELL_INITIAL_APPS];
	uint32_t desktop_storage[GUI_DESKTOP_SHELL_INITIAL_DESKTOPS];
	gui_rect desktop_frame_storage[GUI_DESKTOP_SHELL_INITIAL_DESKTOPS];
	size_t app_count;
	size_t app_capacity;
	size_t task_count;
	size_t task_capacity;
	size_t desktop_count;
	size_t desktop_capacity;
	size_t active_task;
	size_t active_desktop;
	size_t launcher_match_count;
	size_t launcher_selection;
	size_t launcher_columns;
	size_t launcher_query_length;
	size_t launcher_query_capacity;
	size_t launcher_page;
	size_t launcher_page_size;
	size_t launcher_page_count;
	size_t task_page;
	size_t task_page_size;
	size_t task_page_count;
	size_t desktop_page;
	size_t desktop_page_size;
	size_t desktop_page_count;
	int64_t vertical_axis_remainder;
	int64_t horizontal_axis_remainder;
	gui_point pointer;
	gui_desktop_shell_hit hover;
	gui_desktop_shell_hit pressed;
	char clock[GUI_DESKTOP_SHELL_CLOCK_MAX];
	char*launcher_query;
	uint32_t width;
	uint32_t height;
	uint32_t next_task_id;
	int last_error;
	bool launcher_open;
	bool pointer_pressed;
	bool task_page_follow_active;
	bool desktop_page_follow_active;
	bool alt_pressed;
	bool ctrl_pressed;
	bool meta_pressed;
	bool shift_pressed;
	bool running;
	bool dirty;
};

extern void gui_desktop_shell_init(gui_desktop_shell*shell);
extern void gui_desktop_shell_destroy(gui_desktop_shell*shell);
extern int gui_desktop_shell_set_backend(
	gui_desktop_shell*shell,const gui_desktop_shell_backend*backend,void*opaque
);
extern int gui_desktop_shell_configure(
	gui_desktop_shell*shell,uint32_t width,uint32_t height,
	gui_desktop_shell_mode mode
);
extern int gui_desktop_shell_set_theme(
	gui_desktop_shell*shell,gui_desktop_shell_theme theme
);
extern int gui_desktop_shell_set_desktops(
	gui_desktop_shell*shell,const uint32_t*desktops,size_t count,
	uint32_t active
);
extern int gui_desktop_shell_add_app(
	gui_desktop_shell*shell,uint32_t id,const char*name,const char*command
);
extern int gui_desktop_shell_set_launcher_query(
	gui_desktop_shell*shell,const char*query
);
extern int gui_desktop_shell_add_task(
	gui_desktop_shell*shell,uint32_t id,uint32_t desktop_id,const char*title
);
extern int gui_desktop_shell_remove_task(gui_desktop_shell*shell,uint32_t id);
extern int gui_desktop_shell_set_active_task(gui_desktop_shell*shell,uint32_t id);
extern int gui_desktop_shell_close_task(gui_desktop_shell*shell,size_t index);
extern int gui_desktop_shell_update_window(
	gui_desktop_shell*shell,const gui_window_manager_window*window
);
extern int gui_desktop_shell_remove_window(gui_desktop_shell*shell,uint32_t window_id);
extern size_t gui_desktop_shell_remove_owner(gui_desktop_shell*shell,int32_t owner_pid);
extern int gui_desktop_shell_set_active_window(
	gui_desktop_shell*shell,uint32_t window_id
);
extern int gui_desktop_shell_clear_active_window(
	gui_desktop_shell*shell,uint32_t window_id
);
extern int gui_desktop_shell_update_clock(gui_desktop_shell*shell,const char*text);
extern int gui_desktop_shell_tick(gui_desktop_shell*shell);
extern void gui_desktop_shell_request_exit(gui_desktop_shell*shell);

extern int gui_desktop_shell_layout_update(gui_desktop_shell*shell);
extern gui_desktop_shell_hit gui_desktop_shell_hit_test(
	const gui_desktop_shell*shell,gui_point point
);
extern int gui_desktop_shell_activate(
	gui_desktop_shell*shell,gui_desktop_shell_hit hit
);
extern int gui_desktop_shell_pointer(
	gui_desktop_shell*shell,gui_point point,bool pressed
);
extern int gui_desktop_shell_key(gui_desktop_shell*shell,uint16_t code,int32_t value);
extern int gui_desktop_shell_global_key(
	gui_desktop_shell*shell,uint16_t code,int32_t value
);
extern void gui_desktop_shell_global_reset(gui_desktop_shell*shell);

extern void gui_desktop_shell_input_init(
	gui_desktop_shell_input*input,uint32_t width,uint32_t height
);
extern int gui_desktop_shell_input_set_absolute(
	gui_desktop_shell_input*input,int32_t x_min,int32_t x_max,
	int32_t y_min,int32_t y_max
);
extern int gui_desktop_shell_handle_evdev(
	gui_desktop_shell*shell,gui_desktop_shell_input*input,
	const struct input_event*event
);
extern int gui_desktop_shell_handle_window_event(
	gui_desktop_shell*shell,gui_desktop_shell_input*input,
	const struct window_event*event
);

extern int gui_desktop_shell_render(
	const gui_desktop_shell*shell,gui_canvas*canvas
);
extern int gui_desktop_shell_flush(gui_desktop_shell*shell,gui_canvas*canvas);

#ifdef __cplusplus
}
#endif

#endif
