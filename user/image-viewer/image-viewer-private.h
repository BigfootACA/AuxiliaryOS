/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H
#define AUXILIARYOS_USER_IMAGE_VIEWER_PRIVATE_H

#include<gui/image-viewer.h>

#define IMAGE_VIEWER_TOOLBAR_HEIGHT 48U
#define IMAGE_VIEWER_STATUS_HEIGHT 26U
#define IMAGE_VIEWER_LAYOUT_PADDING 8U
#define IMAGE_VIEWER_BUTTON_GAP 5U
#define IMAGE_VIEWER_BUTTON_COUNT 7U
#define IMAGE_VIEWER_COMPACT_WIDTH 560U
#define IMAGE_VIEWER_PAN_STEP 48

typedef struct image_viewer_layout image_viewer_layout;
typedef struct image_viewer_geometry image_viewer_geometry;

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

extern int image_viewer_decode_bmp(
	const uint8_t*data,size_t length,gui_image_viewer_image*image
);
extern int image_viewer_decode_pnm(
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

#endif
