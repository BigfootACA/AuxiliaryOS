/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H
#define AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H

#include<gui/accessibility.h>
#include<gui/image-viewer.h>
#include<gui/style.h>
#include<gui/window-client.h>

/*
 * Chrome metrics come from the shared style so the viewer matches the other
 * apps and grows touch-sized targets on a narrow screen.
 */
#define IMAGE_VIEWER_HEADER_HEIGHT (gui_style_current()->bar)
#define IMAGE_VIEWER_TOOLBAR_HEIGHT (gui_style_current()->bar)
#define IMAGE_VIEWER_STATUS_HEIGHT (gui_style_current()->status)
#define IMAGE_VIEWER_LAYOUT_PADDING (gui_style_current()->pad)
#define IMAGE_VIEWER_BUTTON_GAP (gui_style_current()->gap)
#define IMAGE_VIEWER_BUTTON_COUNT 8U
#define IMAGE_VIEWER_COMPACT_WIDTH GUI_STYLE_COMPACT_WIDTH
#define IMAGE_VIEWER_DIALOG_BUTTON_HEIGHT (gui_style_current()->control)
#define IMAGE_VIEWER_DIALOG_BUTTON_GAP (gui_style_current()->gap)
#define IMAGE_VIEWER_CHROME_HEIGHT (IMAGE_VIEWER_HEADER_HEIGHT+\
	IMAGE_VIEWER_TOOLBAR_HEIGHT+IMAGE_VIEWER_STATUS_HEIGHT)
/* Lengths below are given at the base density and follow the style's. */
#define IMAGE_VIEWER_PAN_STEP ((int32_t)gui_style_px(48U))
#define IMAGE_VIEWER_SWIPE_MIN gui_style_px(64U)
#define IMAGE_VIEWER_DOUBLE_TAP_MS 500U
#define IMAGE_VIEWER_TAP_DISTANCE gui_style_px(8U)
#define IMAGE_VIEWER_WINDOW_WIDTH gui_style_px(960U)
#define IMAGE_VIEWER_WINDOW_HEIGHT gui_style_px(640U)
/* The smallest frame the viewer lays out: a usable width and room for some image. */
#define IMAGE_VIEWER_MIN_WIDTH gui_style_px(200U)
#define IMAGE_VIEWER_MIN_CONTENT gui_style_px(48U)
#define IMAGE_VIEWER_ACCESSIBILITY_NODE_CAPACITY 20U
#define IMAGE_VIEWER_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_ID UINT64_C(3)
#define IMAGE_VIEWER_ACCESSIBILITY_PATH_ID UINT64_C(4)
#define IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID UINT64_C(5)
#define IMAGE_VIEWER_ACCESSIBILITY_STATUS_ID UINT64_C(6)
#define IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE UINT64_C(100)
#define IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID UINT64_C(200)
#define IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID UINT64_C(201)
#define IMAGE_VIEWER_ACCESSIBILITY_DIALOG_OPEN_ID UINT64_C(202)
#define IMAGE_VIEWER_ACCESSIBILITY_DIALOG_CANCEL_ID UINT64_C(203)

typedef struct image_viewer_layout image_viewer_layout;
typedef struct image_viewer_geometry image_viewer_geometry;
typedef struct image_viewer_accessibility image_viewer_accessibility;
typedef enum image_viewer_pointer_target image_viewer_pointer_target;

enum image_viewer_pointer_target{
	IMAGE_VIEWER_POINTER_NONE,
	IMAGE_VIEWER_POINTER_DIALOG_FIELD,
	IMAGE_VIEWER_POINTER_DIALOG_OPEN,
	IMAGE_VIEWER_POINTER_DIALOG_CANCEL,
};

struct image_viewer_layout{
	gui_rect header;
	gui_rect toolbar;
	gui_rect content;
	gui_rect status;
	gui_rect buttons[IMAGE_VIEWER_BUTTON_COUNT];
	gui_rect dialog;
	gui_rect dialog_field;
	gui_rect dialog_open;
	gui_rect dialog_cancel;
	bool compact;
};

struct image_viewer_geometry{
	int64_t x;
	int64_t y;
	uint64_t width;
	uint64_t height;
	uint32_t source_width;
	uint32_t source_height;
	uint32_t zoom_milli;
};

struct image_viewer_accessibility{
	gui_accessibility_node nodes[IMAGE_VIEWER_ACCESSIBILITY_NODE_CAPACITY];
	gui_accessibility_tree tree;
	uint64_t focused_id;
	char image_value[64];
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
extern int image_viewer_handle_key(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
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
/* The picture's area of a window of the given size, under its chrome. */
extern int image_viewer_content_size(
	uint32_t width,uint32_t height,uint32_t*content_width,uint32_t*content_height
);
extern int image_viewer_layout_compute(
	image_viewer_layout*layout,uint32_t width,uint32_t height
);
extern const char*image_viewer_button_label(size_t index,bool compact);
extern gui_image_viewer_action image_viewer_layout_hit(
	const image_viewer_layout*layout,int64_t x,int64_t y
);
extern image_viewer_pointer_target image_viewer_dialog_hit(
	const image_viewer_layout*layout,int64_t x,int64_t y
);
extern int image_viewer_accessibility_init(
	image_viewer_accessibility*accessibility
);
extern void image_viewer_accessibility_destroy(
	image_viewer_accessibility*accessibility
);
extern int image_viewer_accessibility_build(
	image_viewer_accessibility*accessibility,
	const gui_image_viewer*viewer,uint32_t width,uint32_t height
);
extern int image_viewer_accessibility_publish(
	image_viewer_accessibility*accessibility,
	const gui_image_viewer*viewer,gui_window_client*client,
	uint32_t width,uint32_t height
);
extern int image_viewer_accessibility_handle_event(
	image_viewer_accessibility*accessibility,gui_image_viewer*viewer,
	const struct window_event*event,uint32_t width,uint32_t height
);

#endif
