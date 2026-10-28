/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _VIDEO_PIXEL_OPS_H
#define _VIDEO_PIXEL_OPS_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

extern void pixel_fill32(void*dest,uint32_t pixel,size_t count);
extern void pixel_fill32_c(void*dest,uint32_t pixel,size_t count);
extern void pixel_fill16(void*dest,uint16_t pixel,size_t count);
extern void pixel_fill16_c(void*dest,uint16_t pixel,size_t count);
extern void pixel_blend32(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity);
extern void pixel_blend32_c(void*dest,const void*source,size_t count,
	unsigned alpha_byte,bool has_alpha,uint8_t opacity);
extern bool pixel_simd_available(void);
extern void pixel_copy(void*dest,const void*source,size_t size);
extern void pixel_move(void*dest,const void*source,size_t size);
extern void pixel_scale32(void*dest,const void*source,size_t width,size_t source_width);
#endif
