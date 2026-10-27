/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUX_IMAGE_DECODE_H
#define AUX_IMAGE_DECODE_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

typedef enum image_encoding{
	IMAGE_ENCODING_PNG,
	IMAGE_ENCODING_JPEG,
	IMAGE_ENCODING_WEBP,
	IMAGE_ENCODING_GIF,
	IMAGE_ENCODING_QOI,
	IMAGE_ENCODING_UNKNOWN,
}image_encoding;

#define IMAGE_INPUT_LIMIT (32U*1024U*1024U)
#define IMAGE_WIDTH_LIMIT 8192U
#define IMAGE_HEIGHT_LIMIT 8192U
#define IMAGE_PIXEL_LIMIT (16U*1024U*1024U)
#define IMAGE_FRAME_LIMIT 256U
#define IMAGE_FRAME_DELAY_MIN 20U
#define IMAGE_FRAME_DELAY_LIMIT 60000U
#define IMAGE_DURATION_LIMIT (24ULL*60U*60U*1000U)
#define IMAGE_LOOP_LIMIT 65535U
#define IMAGE_OUTPUT_LIMIT (64U*1024U*1024U)

typedef struct decoded_image{
	uint8_t*pixels;
	unsigned width;
	unsigned height;
}decoded_image;

typedef struct inspected_image{
	unsigned width;
	unsigned height;
	unsigned channels;
	unsigned depth;
	bool progressive;
	bool interlaced;
	bool animated;
	bool alpha;
	bool lossless;
	uint32_t frame_count;
	uint32_t loop_count;
	uint64_t duration_ms;
}inspected_image;

typedef struct image_limits{
	uint32_t max_width;
	uint32_t max_height;
	uint32_t max_frames;
	uint32_t max_delay_ms;
	uint32_t max_loops;
	uint64_t max_pixels;
	uint64_t max_bytes;
	uint64_t max_duration_ms;
	uint64_t max_input;
}image_limits;

typedef struct image_frame{
	uint32_t offset;
	uint32_t delay_ms;
}image_frame;

typedef struct decoded_animation{
	uint8_t*pixels;
	size_t bytes;
	unsigned width;
	unsigned height;
	unsigned stride;
	uint32_t frame_count;
	uint32_t loop_count;
	uint64_t duration_ms;
	image_frame*frames;
}decoded_animation;

typedef struct image_probe_result{
	image_encoding encoding;
	const char*name;
	unsigned score;
}image_probe_result;

extern image_limits image_limits_default(void);
/* Zero and near-zero animation delays would busy-loop a player. */
extern uint32_t image_delay_ms(uint32_t delay);

/* Owned RGBA8888 output. A failed decode leaves the caller's output untouched. */
extern int image_decode(const void*bytes,size_t size,image_encoding encoding,size_t pixel_limit,decoded_image*image);
extern void image_decode_release(decoded_image*image);
/* Header-only geometry query; does not allocate or decode an output bitmap. */
extern int image_inspect(const void*bytes,size_t size,image_encoding encoding,size_t pixel_limit,inspected_image*image);

/* Content wins; MIME and extension only help when the bytes are inconclusive. */
extern int image_probe(const void*bytes,size_t size,const char*mime,const char*extension,image_probe_result*result);
extern int image_inspect_auto(const void*bytes,size_t size,const char*mime,const char*extension,const image_limits*limits,inspected_image*image);
/*
 * Decode every frame when animate is set, otherwise only the first. Frame
 * offsets are relative to pixels, and every frame is a full RGBA8888 canvas.
 * A static image, and the first frame of an animation requested with
 * animate=false, reports frame_count=1, loop_count=0, duration_ms=0 and a
 * zero delay. An animation reports its total passes in loop_count (0 loops
 * forever) and the sum of its per-frame delays in duration_ms.
 */
extern int image_decode_auto(const void*bytes,size_t size,const char*mime,const char*extension,bool animate,const image_limits*limits,decoded_animation*image);
extern void image_decode_animation_release(decoded_animation*image);

#endif
