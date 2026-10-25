/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_BOOTLOGO_PRIVATE_H
#define KERNEL_VIDEO_BOOTLOGO_PRIVATE_H

#include<stdint.h>
#include<stddef.h>
#include<kernel/video/bootlogo.h>

/* One turn of an angle, the unit poses rotate in. */
#define BOOTLOGO_TURN 65536U
#define BOOTLOGO_MAX_LAYERS 8U
/* A pose that clips nothing. */
#define BOOTLOGO_NO_CLIP INT64_MIN

/* An SVG's shapes as coverage masks, each with its colour, width x height. */
typedef struct bootlogo_masks{
	uint32_t width;
	uint32_t height;
	size_t count;
	uint32_t colors[BOOTLOGO_MAX_LAYERS];
	uint8_t*coverage[BOOTLOGO_MAX_LAYERS];
}bootlogo_masks;

/* Where a frame draws an artwork: centre and height in destination pixels as 16.16 fixed point. */
typedef struct bootlogo_pose{
	int64_t x;
	int64_t y;
	int64_t side;
	/* Clockwise, BOOTLOGO_TURN to a whole turn. */
	uint32_t angle;
	/* 0 to 256. */
	uint32_t alpha;
	/* Nothing of the artwork left of this destination x (16.16), or BOOTLOGO_NO_CLIP. */
	int64_t clip_left;
}bootlogo_pose;

typedef struct bootlogo_art{
	const bootlogo_masks*masks;
	bootlogo_pose pose;
}bootlogo_art;

/* The artworks the build rasterised from data/icons. */
extern const uint8_t bootlogo_data[];
extern const uint64_t bootlogo_data_len;
extern const uint8_t bootlogo_wordmark_data[];
extern const uint64_t bootlogo_wordmark_data_len;

/* Masks height pixels tall, as wide as the artwork's proportions make them. */
extern int bootlogo_masks_build(bootlogo_masks*masks,const uint8_t*data,uint64_t length,uint32_t height);
extern void bootlogo_masks_free(bootlogo_masks*masks);
/*
 * Fills width x height 0xAARRGGBB pixels, whose top-left is at (left,top) in
 * the poses' coordinates, with background and the posed artworks over it,
 * later ones on top.
 */
extern void bootlogo_compose(
	uint32_t*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_art*arts,size_t count,uint32_t background
);
extern void bootlogo_compose_c(
	uint32_t*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_art*arts,size_t count,uint32_t background
);
/* One coloured mask in BGRA8888 with coverage in alpha, for hardware blending. */
extern int bootlogo_render_mask(
	void*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_art*art,size_t index
);
/* sin of angle as 2.14 fixed point. */
extern int32_t bootlogo_sine(uint32_t angle);

#endif
