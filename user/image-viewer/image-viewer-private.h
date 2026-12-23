/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H
#define AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H

#include<gui/image-viewer.h>
#include<lvgl.h>

#define IMAGE_VIEWER_DOUBLE_TAP_MS 500U

typedef struct image_viewer_geometry image_viewer_geometry;

/* Where the picture lands in its area, scaled and turned. */
struct image_viewer_geometry{
	int64_t x;
	int64_t y;
	uint64_t width;
	uint64_t height;
	uint32_t source_width;
	uint32_t source_height;
	uint32_t zoom_milli;
};

extern int image_viewer_decode_bmp(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
);
extern int image_viewer_decode_pnm(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
);
extern int image_viewer_decode_png(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
);
extern int image_viewer_decode_jpeg(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
);
extern void image_viewer_set_status(gui_image_viewer*viewer,const char*message,int code);
extern void image_viewer_set_operation_error(
	gui_image_viewer*viewer,const char*operation,int code
);
extern int image_viewer_submit_open(gui_image_viewer*viewer);
/* A key the window gets; width and height are the picture's area, pan_step how far an arrow pans. */
extern int image_viewer_handle_key(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height,int32_t pan_step
);
extern uint32_t image_viewer_effective_zoom(
	const gui_image_viewer*viewer,uint32_t width,uint32_t height
);
extern int image_viewer_geometry_compute(
	gui_image_viewer*viewer,uint32_t width,uint32_t height,
	image_viewer_geometry*geometry
);
extern int image_viewer_clamp_pan(
	gui_image_viewer*viewer,uint32_t width,uint32_t height
);

/* The window over the viewer, for main and the selftest. */
extern gui_image_viewer*viewer_model(void);
/* Readies the viewer with backend and the manager on output: 0, or -1 and errno. */
extern int viewer_ui_init(const gui_image_viewer_backend_ops*backend,void*opaque,unsigned output);
/* Hides an input method still shown and releases the viewer and its picture. */
extern void viewer_ui_destroy(void);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void viewer_build(lv_obj_t*screen,void*opaque);
extern int viewer_event(const struct window_event*event,void*opaque);
/* Draws what the model holds now, rather than once LVGL runs its timers. */
extern void viewer_sync_now(void);

typedef struct image_viewer_canvas image_viewer_canvas;

/* The widget that shows the picture: the window around it sets viewer and the callbacks. */
struct image_viewer_canvas{
	gui_image_viewer*viewer;
	lv_obj_t*obj;
	/* The model changed and what surrounds the picture has to follow. */
	void(*changed)(void*opaque);
	/* A swipe or a double click asks for an action. */
	void(*action)(gui_image_viewer_action action,void*opaque);
	void*opaque;
	/* The decoded picture in LVGL's pixel order, and what it was made from. */
	lv_image_dsc_t picture;
	uint8_t*picture_data;
	const gui_color*picture_source;
	size_t picture_index;
	lv_point_t drag;
	uint32_t last_click;
	/* Fingers on the picture: their slots and places, and the spread, zoom and middle a pinch began at. */
	struct{
		uint32_t slot;
		int64_t x;
		int64_t y;
		bool down;
	}fingers[2];
	float pinch_spread;
	uint32_t pinch_zoom;
	int64_t pinch_x;
	int64_t pinch_y;
	bool pinching;
};

/* The file's name, or the program's while there is none. */
extern const char*image_viewer_title(const gui_image_viewer*viewer);
/* Where the picture stands and how large it is; empty while there is none. */
extern void image_viewer_info(const gui_image_viewer*viewer,char*buffer,size_t size);
/* A child of parent that draws the picture and takes drags, clicks and swipes on it. */
extern lv_obj_t*image_viewer_canvas_create(image_viewer_canvas*canvas,lv_obj_t*parent);
/* The picture's area in pixels, 1 by 1 while there is none. */
extern void image_viewer_canvas_size(const image_viewer_canvas*canvas,uint32_t*width,uint32_t*height);
/* Takes over what the model decoded and draws it again. */
extern void image_viewer_canvas_refresh(image_viewer_canvas*canvas);
/* One touch event of the window, for pinching. */
extern void image_viewer_canvas_touch(image_viewer_canvas*canvas,const struct window_event*event);
/* Frees the copy of the picture. */
extern void image_viewer_canvas_release(image_viewer_canvas*canvas);

#endif
