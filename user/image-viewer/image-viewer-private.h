/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H
#define AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H

#include<gui/accessibility.h>
#include<gui/image-viewer.h>
#include<gui/window-client.h>

#define IMAGE_VIEWER_TOOLBAR_HEIGHT 48U
#define IMAGE_VIEWER_STATUS_HEIGHT 26U
#define IMAGE_VIEWER_LAYOUT_PADDING 8U
#define IMAGE_VIEWER_BUTTON_GAP 5U
#define IMAGE_VIEWER_BUTTON_COUNT 7U
#define IMAGE_VIEWER_COMPACT_WIDTH 560U
#define IMAGE_VIEWER_PAN_STEP 48
#define IMAGE_VIEWER_SWIPE_MIN 64U
#define IMAGE_VIEWER_DOUBLE_TAP_MS 500U
#define IMAGE_VIEWER_TAP_DISTANCE 8U
#define IMAGE_VIEWER_ACCESSIBILITY_NODE_CAPACITY 16U
#define IMAGE_VIEWER_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_ID UINT64_C(3)
#define IMAGE_VIEWER_ACCESSIBILITY_PATH_ID UINT64_C(4)
#define IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID UINT64_C(5)
#define IMAGE_VIEWER_ACCESSIBILITY_STATUS_ID UINT64_C(6)
#define IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE UINT64_C(100)

typedef struct image_viewer_layout image_viewer_layout;
typedef struct image_viewer_geometry image_viewer_geometry;
typedef struct image_viewer_accessibility image_viewer_accessibility;

struct image_viewer_layout{
	gui_rect toolbar;
	gui_rect content;
	gui_rect status;
	gui_rect buttons[IMAGE_VIEWER_BUTTON_COUNT];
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
extern int image_viewer_layout_compute(
	image_viewer_layout*layout,uint32_t width,uint32_t height
);
extern gui_image_viewer_action image_viewer_layout_hit(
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
