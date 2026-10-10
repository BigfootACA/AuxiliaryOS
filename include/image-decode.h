/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUX_IMAGE_DECODE_H
#define AUX_IMAGE_DECODE_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

typedef enum image_encoding{
	IMAGE_ENCODING_PNG,
	IMAGE_ENCODING_JPEG,
}image_encoding;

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
}inspected_image;

/* Owned RGBA8888 output. A failed decode leaves the caller's output untouched. */
extern int image_decode(const void*bytes,size_t size,image_encoding encoding,size_t pixel_limit,decoded_image*image);
extern void image_decode_release(decoded_image*image);
/* Header-only geometry query; does not allocate or decode an output bitmap. */
extern int image_inspect(const void*bytes,size_t size,image_encoding encoding,size_t pixel_limit,inspected_image*image);

#endif
