/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Drawing images that imaged decoded. A view maps the image's shared pixels
 * read-only; every process that shows the same image at the same size reads
 * the same pages and none of them decodes it.
 */

#ifndef AUXILIARYOS_GUI_IMAGE_CLIENT_H
#define AUXILIARYOS_GUI_IMAGE_CLIENT_H

#include<gui/image-protocol.h>
#include<image-decode.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_image_view gui_image_view;
typedef struct gui_image_animation_view gui_image_animation_view;

struct gui_image_view{
	uint32_t width;
	uint32_t height;
	size_t stride;          /* bytes per row */
	size_t bytes;
	const uint32_t*pixels;  /* ARGB8888, straight alpha, mapped read-only */
	/* the mapping pixels lies in, for gui_image_client_detach */
	size_t map_offset;
	size_t map_size;
};

struct gui_image_animation_view{
	gui_image_view image;   /* pixels maps every frame, frame_count of them */
	uint32_t frame_count;
	uint32_t loop_count;    /* 0 repeats forever */
	uint64_t duration_ms;
	image_frame*frames;     /* owned metadata, offsets relative to image.pixels */
};

/*
 * Map an icon (IMAGED_REQUEST_ICON) or an absolute file path
 * (IMAGED_REQUEST_FILE) fitted inside size x size; 0 keeps the natural size.
 * It asks imaged at path on the process's bus, IMAGED_BUS_PATH for NULL.
 */
extern int gui_image_client_attach(
	const char*path,uint32_t type,const char*name,uint32_t size,gui_image_view*view
);
/* Attach every frame. The view owns frames and the mapping until detached. */
extern int gui_image_client_attach_animation(
	const char*path,uint32_t type,const char*name,uint32_t size,
	gui_image_animation_view*view
);
extern void gui_image_client_detach(gui_image_view*view);
extern void gui_image_client_detach_animation(gui_image_animation_view*view);
extern int gui_image_client_stats(const char*path,struct imaged_stats*stats);

#ifdef __cplusplus
}
#endif

#endif
