/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <value.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/mm/memory.h>
#include <kernel/task/sync.h>
#include <kernel/task/task-api.h>
#include <kernel/video/color.h>
#include <kernel/interaction/display/gfx2d.h>

#define GFX2D_COLOR_SLOTS 4U
#define GFX2D_COLOR_MIN_PIXELS 4096U
#define GFX2D_COLOR_MAX_DIM 16384U
#define GFX2D_COLOR_MAX_BYTES (16U * 1024U * 1024U)
#define GFX2D_COLOR_RESHAPE_W 256U

struct gfx2d_color_slot {
	mutex lock;
	gfx_bo *src_bo;
	gfx_bo *dst_bo;
};

static struct gfx2d_color_slot gfx2d_color_slots[GFX2D_COLOR_SLOTS] = {
	{ .lock = mutex_initiator("gfx2d-color-0") },
	{ .lock = mutex_initiator("gfx2d-color-1") },
	{ .lock = mutex_initiator("gfx2d-color-2") },
	{ .lock = mutex_initiator("gfx2d-color-3") },
};

static bool gfx2d_color_no_alpha(color_format fmt)
{
	return fmt == FORMAT_RGB565 || fmt == FORMAT_BGR565 ||
	       fmt == FORMAT_RGB888 || fmt == FORMAT_BGR888;
}

static bool gfx2d_color_format_valid(color_format fmt)
{
	return fmt >= FORMAT_RGB565 && fmt <= FORMAT_BGRA1010102;
}

static int gfx2d_color_ensure_bo(gfx_bo **slot_bo, uint32_t w, uint32_t h,
				 size_t min_stride, color_format fmt)
{
	gfx_bo *bo = *slot_bo;
	if (bo && bo->format == fmt && bo->width >= w && bo->height >= h &&
	    bo->stride >= min_stride)
		return 0;
	if (bo) {
		gfx_bo_put(bo);
		*slot_bo = NULL;
	}
	return gfx_bo_create_cached(w, h, min_stride, fmt, slot_bo);
}

static struct gfx2d_color_slot *gfx2d_color_acquire_slot(void)
{
	for (size_t i = 0; i < GFX2D_COLOR_SLOTS; i++)
		if (mutex_trylock(&gfx2d_color_slots[i].lock) == 0)
			return &gfx2d_color_slots[i];
	return NULL;
}

static bool gfx2d_color_dst_exact(color_format fmt)
{
	return fmt == FORMAT_ARGB8888 || fmt == FORMAT_ABGR8888 ||
	       fmt == FORMAT_RGBA8888 || fmt == FORMAT_BGRA8888;
}

static bool conv_gfx2d_accept(color_convertor *conv, color_format from,
			      color_format to)
{
	(void)conv;
	/* Fixed-function 565 hardware quantization can differ by 1 LSB from software rounding. */
	return from != to && gfx2d_color_format_valid(from) &&
	       gfx2d_color_dst_exact(to);
}

static int conv_gfx2d(color_convertor_ctx *ctx)
{
	struct gfx2d_color_slot *slot;
	size_t pixels, slen, dlen, sbpp, dbpp, srow, drow, sstride, dstride;
	uint32_t tw, th;
	bool src_no_alpha, dst_no_alpha;
	gfx2d_op op;
	int r;
	if (unlikely(!ctx || !ctx->conv))
		RET(EINVAL);
	if (!sched_can_block())
		RET(ENOTSUP);
	if (!gfx2d_hardware_supports_convert(ctx->from, ctx->to))
		RET(ENOTSUP);
	if (ctx->arg && ctx->arg->keep_background)
		RET(ENOTSUP);
	src_no_alpha = gfx2d_color_no_alpha(ctx->from);
	dst_no_alpha = gfx2d_color_no_alpha(ctx->to);
	/* Hardware GFX2D_CONVERT emits opaque alpha from alpha-less sources and keeps source alpha otherwise. */
	if (!dst_no_alpha) {
		if (src_no_alpha) {
			if (!ctx->arg || !ctx->arg->add_alpha ||
			    ctx->arg->alpha != UINT8_MAX)
				RET(ENOTSUP);
		} else if (ctx->arg && ctx->arg->add_alpha) {
			RET(ENOTSUP);
		}
	}
	if (unlikely(ctx->width > SIZE_MAX / ctx->height))
		RET(EOVERFLOW);
	pixels = ctx->width * ctx->height;
	if (pixels < GFX2D_COLOR_MIN_PIXELS)
		RET(ENOTSUP);
	sbpp = color_format_bytes(ctx->from);
	dbpp = color_format_bytes(ctx->to);
	if (!sbpp || !dbpp)
		RET(ENOTSUP);
	if (unlikely(
		    !color_image_size(ctx->from, ctx->width, ctx->height,
				      &slen) ||
		    !color_image_size(ctx->to, ctx->width, ctx->height, &dlen)))
		RET(EOVERFLOW);
	if (slen > GFX2D_COLOR_MAX_BYTES || dlen > GFX2D_COLOR_MAX_BYTES)
		RET(ENOTSUP);
	if (!mm_virt_is_normal(ctx->src.ptr, slen) ||
	    !mm_virt_is_normal(ctx->dest.ptr, dlen))
		RET(ENOTSUP);
	/* Contiguous packed buffers divisible by 256 reshape into 128B-aligned rows with zero padding. */
	if ((pixels % GFX2D_COLOR_RESHAPE_W) == 0 &&
	    (pixels / GFX2D_COLOR_RESHAPE_W) <= GFX2D_COLOR_MAX_DIM &&
	    ((GFX2D_COLOR_RESHAPE_W * sbpp) & 127U) == 0 &&
	    ((GFX2D_COLOR_RESHAPE_W * dbpp) & 127U) == 0) {
		tw = GFX2D_COLOR_RESHAPE_W;
		th = (uint32_t)(pixels / GFX2D_COLOR_RESHAPE_W);
	} else if (ctx->width <= GFX2D_COLOR_MAX_DIM &&
		   ctx->height <= GFX2D_COLOR_MAX_DIM) {
		tw = (uint32_t)ctx->width;
		th = (uint32_t)ctx->height;
	} else {
		RET(ENOTSUP);
	}
	srow = (size_t)tw * sbpp;
	drow = (size_t)tw * dbpp;
	sstride = round_up(srow, 128U);
	dstride = round_up(drow, 128U);
	if (sstride * (size_t)th > GFX2D_COLOR_MAX_BYTES ||
	    dstride * (size_t)th > GFX2D_COLOR_MAX_BYTES)
		RET(ENOTSUP);
	slot = gfx2d_color_acquire_slot();
	if (!slot)
		RET(EBUSY);
	r = gfx2d_color_ensure_bo(&slot->src_bo, tw, th, sstride, ctx->from);
	if (!r)
		r = gfx2d_color_ensure_bo(&slot->dst_bo, tw, th, dstride,
					  ctx->to);
	if (r) {
		mutex_unlock(&slot->lock);
		RET(ENOTSUP);
	}
	if (slot->src_bo->stride == srow) {
		memcpy(slot->src_bo->cpu, ctx->src.ptr, slen);
	} else {
		const uint8_t *sp = ctx->src.ptr;
		uint8_t *dp = slot->src_bo->cpu;
		for (uint32_t y = 0; y < th; y++)
			memcpy(dp + (size_t)y * slot->src_bo->stride,
			       sp + (size_t)y * srow, srow);
	}
	op = (gfx2d_op){
		.src = slot->src_bo,
		.dst = slot->dst_bo,
		.cmd = {
			.op = GFX2D_CONVERT,
			.from = { 0, 0, tw, th },
			.to = { 0, 0, tw, th },
		},
	};
	/* Hardware-only batch dispatch avoids any recursion into gfx2d_cpu_exec. */
	r = gfx2d_accelerate_batch(&op, 1);
	if (!r) {
		if (slot->dst_bo->stride == drow) {
			memcpy(ctx->dest.ptr, slot->dst_bo->cpu, dlen);
		} else {
			const uint8_t *sp = slot->dst_bo->cpu;
			uint8_t *dp = ctx->dest.ptr;
			for (uint32_t y = 0; y < th; y++)
				memcpy(dp + (size_t)y * drow,
				       sp + (size_t)y * slot->dst_bo->stride,
				       drow);
		}
	}
	mutex_unlock(&slot->lock);
	return r ? ENOTSUP : 0;
}

REGISTER_COLOR_CONVERTOR(gfx2d) {
	.name = "gfx2d",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_gfx2d_accept,
	.priority = COLOR_CONVERTOR_PRIO_GFX2D,
	.flags = COLOR_CONVERTOR_FLAG_HW | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_gfx2d,
};
