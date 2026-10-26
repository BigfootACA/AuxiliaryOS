/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Decoded images and the cache in front of them. An icon is described once, as
 * a scalable drawing, and rasterised on demand for the size that is actually
 * needed; the cache keeps the result so the second window that shows the same
 * icon pays nothing for it.
 */

#ifndef AUXILIARYOS_GUI_IMAGE_H
#define AUXILIARYOS_GUI_IMAGE_H

#include<image-decode.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_IMAGE_KEY_MAX 160U
/* Longest side either decoder produces; matches what imaged serves. */
#define GUI_IMAGE_MAX_SIZE 4096U
/* Raster sources larger than this are refused before any pixel is decoded. */
#define GUI_IMAGE_RASTER_MAX_DIMENSION 8192
#define GUI_IMAGE_RASTER_PIXEL_LIMIT (16U*1024U*1024U)
#define GUI_ICON_THEME_ROOT "/usr/share/icons/auxiliaryos"

typedef struct gui_image gui_image;

struct gui_image{
	uint32_t width;
	uint32_t height;
	size_t stride;          /* bytes per row */
	uint32_t*pixels;        /* ARGB8888, straight alpha */
	size_t size;            /* bytes in pixels */
	uint64_t used_ms;
	unsigned references;
	bool cached;
	char key[GUI_IMAGE_KEY_MAX];
};

/* Decoded frames in the toolkit's ARGB8888 layout, offsets relative to pixels. */
typedef struct gui_image_animation{
	uint32_t width;
	uint32_t height;
	size_t stride;
	uint32_t*pixels;
	size_t size;
	uint32_t frame_count;
	uint32_t loop_count;
	uint64_t duration_ms;
	image_frame*frames;
}gui_image_animation;

/* Rasterise one image. The caller owns the result and frees it. */
extern int gui_image_decode(
	const void*data,size_t length,const char*type,uint32_t size,gui_image*image
);
extern int gui_image_load(const char*path,uint32_t size,gui_image*image);
extern void gui_image_destroy(gui_image*image);
/* Decode one image or every animation frame, fitted inside size x size. */
extern int gui_image_animation_decode(const void*data,size_t length,const char*type,uint32_t size,bool animate,gui_image_animation*image);
extern int gui_image_animation_load(const char*path,uint32_t size,bool animate,gui_image_animation*image);
extern void gui_image_animation_destroy(gui_image_animation*image);
/*
 * Raster formats recognised by content (PNG, JPEG, BMP, GIF, TGA, PSD, PNM).
 * The bitmap is fitted inside size x size, or kept native when size is 0.
 */
extern bool gui_image_raster_supported(const void*data,size_t length);
extern int gui_image_decode_raster(const void*data,size_t length,uint32_t size,gui_image*image);

/*
 * The cache holds decoded images by path and size. gui_image_get() hands back
 * a reference; gui_image_put() returns it, and an unreferenced image survives
 * until the next sweep so that a redraw does not decode it again.
 */
extern gui_image*gui_image_get(const char*path,uint32_t size);
extern void gui_image_put(gui_image*image);
extern int gui_image_cache_gc(void);
extern void gui_image_cache_clear(void);
extern void gui_image_cache_stats(
	unsigned long*hits,unsigned long*misses,unsigned long*failures
);

/* Icon names resolve inside the theme directory. */
extern int gui_icon_path(const char*name,char*path,size_t length);
/*
 * Icon names follow the program, not the window title: a window called
 * "passwd - Text Editor" still belongs to text-editor. Unknown programs get
 * the generic "application" icon.
 */
extern const char*gui_icon_name_for_program(const char*program);
extern const char*gui_icon_name_for_pid(int32_t pid,char*buffer,size_t length);
extern gui_image*gui_icon_get(const char*name,uint32_t size);

#ifdef __cplusplus
}
#endif

#endif
