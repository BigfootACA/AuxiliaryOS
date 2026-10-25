/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_GFX2D_H
#define _SYS_GFX2D_H

#include<stdint.h>
#include<sys/color.h>

#define GFX2D_MAX_OPS 256U
#define GFX2D_MAX_BOS 64U
#define GFX2D_MAX_SIZE (64U*1024U*1024U)

enum gfx2d_opcode{
	GFX2D_FILL,
	GFX2D_COPY,
	GFX2D_BLEND,
	GFX2D_SCALE,
	GFX2D_ROTATE,
	GFX2D_CONVERT,
	GFX2D_OP_COUNT,
};

#define GFX2D_CAP(op) (1U<<(op))
#define GFX2D_CAP_ALL ((1U<<GFX2D_OP_COUNT)-1)
#define GFX2D_BILINEAR 1U
#define GFX2D_FLIP_H 2U
#define GFX2D_FLIP_V 4U

struct gfx2d_rect{
	uint32_t x,y,w,h;
};

/* Native endian, 64 bytes. COPY/BLEND/CONVERT require equal extents.
 * BLEND uses straight alpha. SCALE samples endpoints for bilinear filtering.
 * ROTATE is clockwise, then flips in destination space. */
struct gfx2d_cmd{
	uint32_t op,src,dst,flags;
	struct gfx2d_rect from,to;
	uint32_t argb,alpha,rotation,reserved;
};

#endif
