/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_VIDEO_COLOR_INTERNAL_H
#define _KERNEL_VIDEO_COLOR_INTERNAL_H

#include <defines.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <value.h>
#include <kernel/video/color.h>

enum color_fast_kind {
	COLOR_FAST_NONE = 0,
	COLOR_FAST_32_TO_32,
	COLOR_FAST_24_SWAP,
	COLOR_FAST_24_TO_32,
	COLOR_FAST_32_TO_24,
	COLOR_FAST_565_TO_32,
	COLOR_FAST_32_TO_565,
};

struct color_fast_plan {
	enum color_fast_kind kind;
	uint8_t map[4]; /* 32->32: dst[k] = src[map[k]]; 24->32/32->24: channel map */
	uint8_t dst_alpha; /* 32-bit dst alpha byte index (0 or 3) */
	uint8_t r_idx; /* 32-bit R byte index */
	uint8_t g_idx; /* 32-bit G byte index */
	uint8_t b_idx; /* 32-bit B byte index */
	bool src_bgr; /* 24/16-bit source is BGR order (B low / byte 0) */
	bool dst_bgr; /* 24/16-bit dest is BGR order (B low / byte 0) */
	bool set_alpha; /* overwrite dst alpha with alpha_val */
	uint8_t alpha_val; /* replacement/fill alpha value */
};

static inline bool color_is_rgb32(color_format fmt)
{
	return fmt == FORMAT_ARGB8888 || fmt == FORMAT_ABGR8888 ||
	       fmt == FORMAT_RGBA8888 || fmt == FORMAT_BGRA8888;
}

static inline bool color_is_rgb24(color_format fmt)
{
	return fmt == FORMAT_RGB888 || fmt == FORMAT_BGR888;
}

static inline bool color_is_rgb565(color_format fmt)
{
	return fmt == FORMAT_RGB565 || fmt == FORMAT_BGR565;
}

static inline void color_rgb32_indices(color_format fmt, uint8_t *a, uint8_t *r,
				       uint8_t *g, uint8_t *b)
{
	switch (fmt) {
	case FORMAT_ARGB8888:
		*a = 0, *r = 1, *g = 2, *b = 3;
		break;
	case FORMAT_ABGR8888:
		*a = 0, *r = 3, *g = 2, *b = 1;
		break;
	case FORMAT_RGBA8888:
		*a = 3, *r = 0, *g = 1, *b = 2;
		break;
	case FORMAT_BGRA8888:
		*a = 3, *r = 2, *g = 1, *b = 0;
		break;
	default:
		*a = 0, *r = 1, *g = 2, *b = 3;
		break;
	}
}

static inline bool color_fast_accept(color_format from, color_format to)
{
	if (from == to)
		return false;
	if (color_is_rgb32(from) && color_is_rgb32(to))
		return true;
	if (color_is_rgb24(from) && color_is_rgb24(to))
		return true;
	if (color_is_rgb24(from) && color_is_rgb32(to))
		return true;
	if (color_is_rgb32(from) && color_is_rgb24(to))
		return true;
	if (color_is_rgb565(from) && color_is_rgb32(to))
		return true;
	if (color_is_rgb32(from) && color_is_rgb565(to))
		return true;
	return false;
}

static inline bool color_fast_build_plan(const color_convertor_ctx *ctx,
					 struct color_fast_plan *plan)
{
	uint8_t sa, sr, sg, sb, da, dr, dg, db;
	if (!ctx || !plan || !color_fast_accept(ctx->from, ctx->to))
		return false;
	*plan = (struct color_fast_plan){ 0 };
	if (ctx->arg && ctx->arg->add_alpha) {
		plan->set_alpha = true;
		plan->alpha_val = ctx->arg->alpha;
	}
	if (color_is_rgb32(ctx->from) && color_is_rgb32(ctx->to)) {
		color_rgb32_indices(ctx->from, &sa, &sr, &sg, &sb);
		color_rgb32_indices(ctx->to, &da, &dr, &dg, &db);
		plan->kind = COLOR_FAST_32_TO_32;
		plan->map[da] = sa;
		plan->map[dr] = sr;
		plan->map[dg] = sg;
		plan->map[db] = sb;
		plan->dst_alpha = da;
		plan->r_idx = dr, plan->g_idx = dg, plan->b_idx = db;
		return true;
	}
	if (color_is_rgb24(ctx->from) && color_is_rgb24(ctx->to)) {
		plan->kind = COLOR_FAST_24_SWAP;
		return true;
	}
	if (color_is_rgb24(ctx->from) && color_is_rgb32(ctx->to)) {
		color_rgb32_indices(ctx->to, &da, &dr, &dg, &db);
		plan->kind = COLOR_FAST_24_TO_32;
		plan->src_bgr = ctx->from == FORMAT_BGR888;
		plan->dst_alpha = da;
		plan->r_idx = dr, plan->g_idx = dg, plan->b_idx = db;
		plan->map[da] = 3;
		plan->map[dr] = plan->src_bgr ? 2 : 0;
		plan->map[dg] = 1;
		plan->map[db] = plan->src_bgr ? 0 : 2;
		if (!plan->set_alpha)
			plan->alpha_val = 0;
		return true;
	}
	if (color_is_rgb32(ctx->from) && color_is_rgb24(ctx->to)) {
		color_rgb32_indices(ctx->from, &sa, &sr, &sg, &sb);
		plan->kind = COLOR_FAST_32_TO_24;
		plan->dst_bgr = ctx->to == FORMAT_BGR888;
		plan->r_idx = sr, plan->g_idx = sg, plan->b_idx = sb;
		plan->map[0] = plan->dst_bgr ? sb : sr;
		plan->map[1] = sg;
		plan->map[2] = plan->dst_bgr ? sr : sb;
		return true;
	}
	if (color_is_rgb565(ctx->from) && color_is_rgb32(ctx->to)) {
		color_rgb32_indices(ctx->to, &da, &dr, &dg, &db);
		plan->kind = COLOR_FAST_565_TO_32;
		plan->src_bgr = ctx->from == FORMAT_BGR565;
		plan->dst_alpha = da;
		plan->r_idx = dr, plan->g_idx = dg, plan->b_idx = db;
		/* map[dst_lane] = 0:lo5, 1:mid6, 2:hi5, 3:alpha */
		plan->map[da] = 3;
		plan->map[dr] = plan->src_bgr ? 2 : 0;
		plan->map[dg] = 1;
		plan->map[db] = plan->src_bgr ? 0 : 2;
		if (!plan->set_alpha)
			plan->alpha_val = 0;
		return true;
	}
	if (color_is_rgb32(ctx->from) && color_is_rgb565(ctx->to)) {
		color_rgb32_indices(ctx->from, &sa, &sr, &sg, &sb);
		plan->kind = COLOR_FAST_32_TO_565;
		plan->dst_bgr = ctx->to == FORMAT_BGR565;
		plan->r_idx = sr, plan->g_idx = sg, plan->b_idx = sb;
		/* map[0]=lo5 src lane, map[1]=mid6 src lane, map[2]=hi5 src lane */
		plan->map[0] = plan->dst_bgr ? sb : sr;
		plan->map[1] = sg;
		plan->map[2] = plan->dst_bgr ? sr : sb;
		return true;
	}
	return false;
}

static inline bool color_ranges_overlap(const void *a, size_t alen,
					const void *b, size_t blen)
{
	uintptr_t sa = (uintptr_t)a, sb = (uintptr_t)b;
	return sa < sb + blen && sb < sa + alen;
}

/* Exact bit-for-bit equivalents of (v*255 + max/2)/max and (c*max + 127)/255. */
static inline uint8_t color_u5_to_u8(uint16_t v)
{
	return (uint8_t)((v * 527U + 23U) >> 6);
}

static inline uint8_t color_u6_to_u8(uint16_t v)
{
	return (uint8_t)((v * 259U + 33U) >> 6);
}

static inline uint16_t color_u8_to_u5(uint8_t c)
{
	uint32_t t = (uint32_t)c * 31U + 127U;
	return (uint16_t)((t + (t >> 8) + 1U) >> 8);
}

static inline uint16_t color_u8_to_u6(uint8_t c)
{
	uint32_t t = (uint32_t)c * 63U + 127U;
	return (uint16_t)((t + (t >> 8) + 1U) >> 8);
}

extern int color_scalar_run(const struct color_fast_plan *plan,
			    const uint8_t *src, uint8_t *dst, size_t pixels);

#endif
