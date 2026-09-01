/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_IMAGE_VIEWER_H
#define AUXILIARYOS_GUI_IMAGE_VIEWER_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/scroll.h>
#include<gui/text-edit.h>
#include<gui/theme.h>
#include<sys/window.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_IMAGE_VIEWER_FILE_MAX (32U*1024U*1024U)
#define GUI_IMAGE_VIEWER_PIXEL_MAX (16U*1024U*1024U)
#define GUI_IMAGE_VIEWER_DIMENSION_MAX 16384U
#define GUI_IMAGE_VIEWER_PATH_MAX 4096U
#define GUI_IMAGE_VIEWER_STATUS_MAX 160U
#define GUI_IMAGE_VIEWER_ZOOM_MIN 1U
#define GUI_IMAGE_VIEWER_ZOOM_MAX 32000U

typedef enum gui_image_viewer_format gui_image_viewer_format;
typedef enum gui_image_viewer_zoom_mode gui_image_viewer_zoom_mode;
typedef enum gui_image_viewer_action gui_image_viewer_action;
typedef struct gui_image_viewer_image gui_image_viewer_image;
typedef struct gui_image_viewer_backend_ops gui_image_viewer_backend_ops;
typedef struct gui_image_viewer gui_image_viewer;

enum gui_image_viewer_format{
	GUI_IMAGE_VIEWER_FORMAT_UNKNOWN,
	GUI_IMAGE_VIEWER_FORMAT_BMP,
	GUI_IMAGE_VIEWER_FORMAT_PBM,
	GUI_IMAGE_VIEWER_FORMAT_PGM,
	GUI_IMAGE_VIEWER_FORMAT_PPM,
	GUI_IMAGE_VIEWER_FORMAT_PNG,
	GUI_IMAGE_VIEWER_FORMAT_JPEG,
};

enum gui_image_viewer_zoom_mode{
	GUI_IMAGE_VIEWER_ZOOM_FIT,
	GUI_IMAGE_VIEWER_ZOOM_ACTUAL,
	GUI_IMAGE_VIEWER_ZOOM_CUSTOM,
};

enum gui_image_viewer_action{
	GUI_IMAGE_VIEWER_ACTION_PREVIOUS,
	GUI_IMAGE_VIEWER_ACTION_NEXT,
	GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,
	GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,
	GUI_IMAGE_VIEWER_ACTION_FIT,
	GUI_IMAGE_VIEWER_ACTION_ACTUAL,
	GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE,
	GUI_IMAGE_VIEWER_ACTION_FIRST,
	GUI_IMAGE_VIEWER_ACTION_LAST,
	GUI_IMAGE_VIEWER_ACTION_QUIT,
	GUI_IMAGE_VIEWER_ACTION_OPEN,
	GUI_IMAGE_VIEWER_ACTION_CANCEL,
};

struct gui_image_viewer_image{
	gui_color*pixels;
	uint32_t width;
	uint32_t height;
	gui_image_viewer_format format;
};

struct gui_image_viewer_backend_ops{
	int(*load)(void*opaque,const char*path,uint8_t**data,size_t*length,size_t limit);
};

struct gui_image_viewer{
	const gui_image_viewer_backend_ops*backend;
	void*backend_opaque;
	gui_image_viewer_image image;
	gui_text_edit prompt;
	char**paths;
	size_t path_count;
	size_t current;
	char path[GUI_IMAGE_VIEWER_PATH_MAX];
	char prompt_buffer[GUI_IMAGE_VIEWER_PATH_MAX];
	char status[GUI_IMAGE_VIEWER_STATUS_MAX];
	uint32_t zoom_milli;
	uint32_t rotation;
	int64_t pan_x;
	int64_t pan_y;
	int64_t drag_x;
	int64_t drag_y;
	int64_t pointer_start_x;
	int64_t pointer_start_y;
	int64_t last_tap_x;
	int64_t last_tap_y;
	int64_t touch_start_x;
	int64_t touch_start_y;
	int64_t touch_secondary_x;
	int64_t touch_secondary_y;
	gui_scroll_axis_input wheel_input;
	int status_code;
	gui_image_viewer_zoom_mode zoom_mode;
	gui_image_viewer_action pointer_action;
	uint32_t touch_slot;
	uint32_t touch_secondary_slot;
	uint32_t touch_pinch_distance;
	uint32_t touch_pinch_zoom_milli;
	uint32_t pointer_target;
	uint64_t last_tap_time;
	bool quit_requested;
	bool focused;
	bool control_pressed;
	bool shift_pressed;
	bool alt_pressed;
	bool caps_lock;
	bool open_dialog;
	bool pointer_down;
	bool pointer_toolbar;
	bool pointer_panning;
	bool touch_active;
	bool touch_secondary_active;
	bool touch_pinching;
	bool touch_multitouch;
	bool touch_swipe_candidate;
	bool last_tap_touch;
};

extern int gui_image_viewer_image_allocate(
	gui_image_viewer_image*image,uint32_t width,uint32_t height,
	gui_image_viewer_format format
);
extern void gui_image_viewer_image_destroy(gui_image_viewer_image*image);
extern int gui_image_viewer_decode(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
);
extern const char*gui_image_viewer_format_name(gui_image_viewer_format format);

extern int gui_image_viewer_init(
	gui_image_viewer*viewer,const gui_image_viewer_backend_ops*backend,
	void*backend_opaque
);
extern int gui_image_viewer_destroy(gui_image_viewer*viewer);
extern int gui_image_viewer_set_files(
	gui_image_viewer*viewer,const char*const*paths,size_t count,size_t initial
);
extern int gui_image_viewer_load_current(gui_image_viewer*viewer);
extern int gui_image_viewer_load_index(gui_image_viewer*viewer,size_t index);
extern int gui_image_viewer_open_path(gui_image_viewer*viewer,const char*path);
extern int gui_image_viewer_dispatch(
	gui_image_viewer*viewer,gui_image_viewer_action action,
	uint32_t width,uint32_t height
);
extern int gui_image_viewer_pan(
	gui_image_viewer*viewer,int64_t x,int64_t y,
	uint32_t width,uint32_t height
);
extern int gui_image_viewer_set_zoom(
	gui_image_viewer*viewer,uint32_t zoom_milli,
	uint32_t width,uint32_t height
);
extern int gui_image_viewer_handle_window_event(
	gui_image_viewer*viewer,const struct window_event*event,
	uint32_t width,uint32_t height
);
extern int gui_image_viewer_render(
	gui_image_viewer*viewer,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
);
extern const gui_image_viewer_backend_ops*gui_image_viewer_posix_backend(void);

#ifdef __cplusplus
}
#endif

#endif
