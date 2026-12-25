/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_GFX2D_H
#define _SYS_GFX2D_H

#include<stdint.h>
#include<sys/color.h>

#define GFX2D_MAX_OPS 16384U
#define GFX2D_MAX_BOS 2048U
#define GFX2D_MAX_SIZE (64U*1024U*1024U)
#define GFX2D_MAX_CLIENT_BYTES (256U*1024U*1024U)
#define GFX2D_ABI_VERSION 2U
#define GFX2D_V1_SIZE 64U
#define GFX2D_V2_SIZE 272U
#define GFX2D_MAX_STOPS 8U

enum gfx2d_opcode{
	GFX2D_FILL,
	GFX2D_COPY,
	GFX2D_BLEND,
	GFX2D_SCALE,
	GFX2D_ROTATE,
	GFX2D_CONVERT,
	GFX2D_ROUND_RECT,
	GFX2D_BORDER,
	GFX2D_SHADOW,
	GFX2D_GRADIENT,
	GFX2D_MASK,
	GFX2D_AFFINE,
	GFX2D_TRIANGLE,
	GFX2D_LINE,
	GFX2D_ARC,
	GFX2D_OP_COUNT,
};

#define GFX2D_CAP(op) (1U<<(op))
#define GFX2D_CAP_ALL ((1U<<GFX2D_OP_COUNT)-1)
#define GFX2D_BILINEAR 1U
#define GFX2D_FLIP_H 2U
#define GFX2D_FLIP_V 4U
#define GFX2D_SRC_STRAIGHT 8U
#define GFX2D_DST_STRAIGHT 16U
#define GFX2D_ROUND_START 32U
#define GFX2D_ROUND_END 64U
#define GFX2D_SHADOW_KNOCKOUT 128U
#define GFX2D_DESTINATION_IN 256U
#define GFX2D_SRC_OPAQUE 512U
#define GFX2D_DST_OPAQUE 1024U
#define GFX2D_ZERO_PASSTHROUGH 2048U
/* BLEND of argb alone, without a source buffer. For the kernel's compositor: a client's BLEND names a source. */
#define GFX2D_SRC_SOLID 4096U
#define GFX2D_BORDER_TOP 1U
#define GFX2D_BORDER_RIGHT 2U
#define GFX2D_BORDER_BOTTOM 4U
#define GFX2D_BORDER_LEFT 8U
#define GFX2D_GRAD_LINEAR 1U
#define GFX2D_GRAD_RADIAL 2U
#define GFX2D_GRAD_CONICAL 3U
#define GFX2D_GRAD_HORIZONTAL 4U
#define GFX2D_GRAD_VERTICAL 5U

struct gfx2d_stop{
	uint32_t position,argb;
};

/* Geometry/matrix: signed 16.16. Box is x,y,w,h; radii TL,TR,BR,BL.
 * Points are triangle vertices, line endpoints, or gradient start/end.
 * Radial uses point[0:1] as center and point[2] as radius.
 * Arc uses point[0:1] as center, point[2] as outer radius, clockwise degrees.
 * Stops are premultiplied ARGB, position 0..65536, clamped at both ends.
 * Affine maps absolute destination centers to source centers (texel 0 at .5).
 * New ops source-over; argb is premultiplied, alpha is global opacity.
 * Coverage is 4x4; shadow is a separable box kernel of radius blur. */
struct gfx2d_paint{
	int32_t box[4],radius[4];
	int32_t width,blur,spread,offset[2];
	int32_t point[6],matrix[6];
	uint32_t gradient,stop_count;
	struct gfx2d_stop stops[GFX2D_MAX_STOPS];
	uint32_t recolor,recolor_alpha;
	int32_t start_angle,end_angle;
	uint32_t sides,reserved[4];
};

struct gfx2d_rect{
	uint32_t x,y,w,h;
};

/* Native endian. The first 64 bytes are ABI v1; paint is ABI v2.
 * COPY/BLEND/CONVERT require equal extents.
 * BLEND uses straight alpha. SCALE samples endpoints for bilinear filtering.
 * ROTATE is clockwise, then flips in destination space. */
struct gfx2d_cmd{
	uint32_t op,src,dst,flags;
	struct gfx2d_rect from,to;
	uint32_t argb,alpha,rotation,reserved;
	struct gfx2d_paint paint;
};

static inline int gfx2d_uses_source(uint32_t op){
	return (op>=GFX2D_COPY&&op<=GFX2D_CONVERT)||op==GFX2D_MASK||op==GFX2D_AFFINE;
}

#endif
