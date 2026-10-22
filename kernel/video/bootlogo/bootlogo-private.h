/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_BOOTLOGO_PRIVATE_H
#define KERNEL_VIDEO_BOOTLOGO_PRIVATE_H

#include<stdint.h>
#include<stddef.h>
#include<kernel/video/bootlogo.h>

/* One turn of an angle, the unit poses rotate in. */
#define BOOTLOGO_TURN 65536U
#define BOOTLOGO_MAX_LAYERS 8U

/* The SVG's shapes as coverage masks, each with its colour, at size x size. */
typedef struct bootlogo_masks{
	uint32_t size;
	size_t count;
	uint32_t colors[BOOTLOGO_MAX_LAYERS];
	uint8_t*coverage[BOOTLOGO_MAX_LAYERS];
}bootlogo_masks;

/* Where a frame draws the logo: centre and side in destination pixels as 16.16 fixed point. */
typedef struct bootlogo_pose{
	int64_t x;
	int64_t y;
	int64_t side;
	/* Clockwise, BOOTLOGO_TURN to a whole turn. */
	uint32_t angle;
	/* 0 to 256. */
	uint32_t alpha;
}bootlogo_pose;

/* Built from the logo the build rasterised from data/icons/auxiliaryos-logo.svg. */
extern int bootlogo_masks_build(bootlogo_masks*masks,uint32_t size);
extern void bootlogo_masks_free(bootlogo_masks*masks);
/*
 * Fills width x height 0xAARRGGBB pixels, whose top-left is at (left,top) in
 * the pose's coordinates, with background and the posed logo over it.
 */
extern void bootlogo_compose(
	uint32_t*pixels,size_t stride,int64_t left,int64_t top,uint32_t width,uint32_t height,
	const bootlogo_masks*masks,const bootlogo_pose*pose,uint32_t background
);
/* sin of angle as 2.14 fixed point. */
extern int32_t bootlogo_sine(uint32_t angle);

#endif
