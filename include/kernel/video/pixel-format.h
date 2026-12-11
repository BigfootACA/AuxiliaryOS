/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _VIDEO_PIXEL_FORMAT_H
#define _VIDEO_PIXEL_FORMAT_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/color.h>

#define AUX_MEDIA_MAX_PLANES 4

/* Fourcc and modifier values match the DRM uapi encodings. */
#define AUX_MEDIA_FOURCC(a,b,c,d) \
	((uint32_t)(a)|((uint32_t)(b)<<8)|((uint32_t)(c)<<16)|((uint32_t)(d)<<24))

#define AUX_MEDIA_FOURCC_INVALID 0U
#define AUX_MEDIA_FOURCC_RGB565 AUX_MEDIA_FOURCC('R','G','1','6')
#define AUX_MEDIA_FOURCC_BGR565 AUX_MEDIA_FOURCC('B','G','1','6')
#define AUX_MEDIA_FOURCC_RGB888 AUX_MEDIA_FOURCC('R','G','2','4')
#define AUX_MEDIA_FOURCC_BGR888 AUX_MEDIA_FOURCC('B','G','2','4')
#define AUX_MEDIA_FOURCC_XRGB8888 AUX_MEDIA_FOURCC('X','R','2','4')
#define AUX_MEDIA_FOURCC_ARGB8888 AUX_MEDIA_FOURCC('A','R','2','4')
#define AUX_MEDIA_FOURCC_ABGR8888 AUX_MEDIA_FOURCC('A','B','2','4')
#define AUX_MEDIA_FOURCC_RGBA8888 AUX_MEDIA_FOURCC('R','A','2','4')
#define AUX_MEDIA_FOURCC_BGRA8888 AUX_MEDIA_FOURCC('B','A','2','4')
#define AUX_MEDIA_FOURCC_NV12 AUX_MEDIA_FOURCC('N','V','1','2')
#define AUX_MEDIA_FOURCC_NV16 AUX_MEDIA_FOURCC('N','V','1','6')
#define AUX_MEDIA_FOURCC_P010 AUX_MEDIA_FOURCC('P','0','1','0')
#define AUX_MEDIA_FOURCC_YUV420 AUX_MEDIA_FOURCC('Y','U','1','2')
#define AUX_MEDIA_FOURCC_YUV422 AUX_MEDIA_FOURCC('Y','U','1','6')

#define AUX_MEDIA_MODIFIER_QCOM(value) \
	(UINT64_C(0x0500000000000000)|((uint64_t)(value)&UINT64_C(0x00ffffffffffffff)))
#define AUX_MEDIA_MODIFIER_LINEAR UINT64_C(0)
#define AUX_MEDIA_MODIFIER_QCOM_COMPRESSED AUX_MEDIA_MODIFIER_QCOM(1)
#define AUX_MEDIA_MODIFIER_QCOM_TILED3 AUX_MEDIA_MODIFIER_QCOM(3)

typedef struct aux_media_format{
	uint32_t fourcc;
	const char*name;
	uint8_t num_planes;
	uint8_t hsub[AUX_MEDIA_MAX_PLANES];
	uint8_t vsub[AUX_MEDIA_MAX_PLANES];
	uint8_t cpp[AUX_MEDIA_MAX_PLANES];
	color_format color;
}aux_media_format;

typedef struct aux_media_plane{
	size_t offset;
	size_t pitch;
}aux_media_plane;

typedef struct aux_media_layout{
	uint32_t fourcc;
	uint64_t modifier;
	uint32_t width,height;
	aux_media_plane planes[AUX_MEDIA_MAX_PLANES];
	size_t size;
}aux_media_layout;

extern const aux_media_format*aux_media_format_get(uint32_t fourcc);
extern bool aux_media_format_modifier_supported(uint32_t fourcc,uint64_t modifier);
extern int aux_media_format_from_color(color_format format,uint32_t*fourcc);
extern int aux_media_format_to_color(uint32_t fourcc,color_format*format);

/* Build a tightly packed linear layout; tiled producers supply their layout. */
extern int aux_media_layout_init(
	aux_media_layout*layout,uint32_t fourcc,uint64_t modifier,
	uint32_t width,uint32_t height
);
/* Only LINEAR is modeled; buffer_size backs the whole layout. */
extern int aux_media_layout_validate(const aux_media_layout*layout,size_t buffer_size);
/* Validate declared plane extents against the recalculated linear footprint. */
extern int aux_media_layout_validate_extents(const aux_media_layout*layout,
	const size_t lengths[AUX_MEDIA_MAX_PLANES],size_t buffer_size);

#endif
