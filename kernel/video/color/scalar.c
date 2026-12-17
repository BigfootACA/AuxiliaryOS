/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include "internal.h"

int color_scalar_run(const struct color_fast_plan *plan, const uint8_t *src,
		     uint8_t *dst, size_t pixels)
{
	switch (plan->kind) {
	case COLOR_FAST_32_TO_32: {
		uint8_t m0 = plan->map[0], m1 = plan->map[1], m2 = plan->map[2],
			m3 = plan->map[3];
		bool set_a = plan->set_alpha;
		uint8_t da = plan->dst_alpha, av = plan->alpha_val;
		for (size_t i = 0; i < pixels; i++, src += 4, dst += 4) {
			uint8_t b0 = src[m0], b1 = src[m1], b2 = src[m2],
				b3 = src[m3];
			dst[0] = b0, dst[1] = b1, dst[2] = b2, dst[3] = b3;
			if (set_a)
				dst[da] = av;
		}
		return 0;
	}
	case COLOR_FAST_24_SWAP:
		for (size_t i = 0; i < pixels; i++, src += 3, dst += 3) {
			uint8_t b0 = src[2], b1 = src[1], b2 = src[0];
			dst[0] = b0, dst[1] = b1, dst[2] = b2;
		}
		return 0;
	case COLOR_FAST_24_TO_32: {
		uint8_t m0 = plan->map[0], m1 = plan->map[1], m2 = plan->map[2],
			m3 = plan->map[3];
		uint8_t av = plan->alpha_val;
		for (size_t i = 0; i < pixels; i++, src += 3, dst += 4) {
			uint8_t s[4] = { src[0], src[1], src[2], av };
			dst[0] = s[m0], dst[1] = s[m1], dst[2] = s[m2],
			dst[3] = s[m3];
		}
		return 0;
	}
	case COLOR_FAST_32_TO_24: {
		uint8_t m0 = plan->map[0], m1 = plan->map[1], m2 = plan->map[2];
		for (size_t i = 0; i < pixels; i++, src += 4, dst += 3) {
			uint8_t b0 = src[m0], b1 = src[m1], b2 = src[m2];
			dst[0] = b0, dst[1] = b1, dst[2] = b2;
		}
		return 0;
	}
	case COLOR_FAST_565_TO_32: {
		uint8_t m0 = plan->map[0], m1 = plan->map[1], m2 = plan->map[2],
			m3 = plan->map[3];
		uint8_t av = plan->alpha_val;
		for (size_t i = 0; i < pixels; i++, src += 2, dst += 4) {
			uint16_t v = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
			uint8_t c[4] = {
				color_u5_to_u8(v & 0x1fU),
				color_u6_to_u8((v >> 5) & 0x3fU),
				color_u5_to_u8(v >> 11),
				av,
			};
			dst[0] = c[m0], dst[1] = c[m1], dst[2] = c[m2],
			dst[3] = c[m3];
		}
		return 0;
	}
	case COLOR_FAST_32_TO_565: {
		uint8_t m0 = plan->map[0], m1 = plan->map[1], m2 = plan->map[2];
		for (size_t i = 0; i < pixels; i++, src += 4, dst += 2) {
			uint16_t v = color_u8_to_u5(src[m0]) |
				     (uint16_t)(color_u8_to_u6(src[m1]) << 5) |
				     (uint16_t)(color_u8_to_u5(src[m2]) << 11);
			dst[0] = (uint8_t)(v & 0xffU);
			dst[1] = (uint8_t)(v >> 8);
		}
		return 0;
	}
	default:
		return ENOTSUP;
	}
}

static bool conv_scalar_accept(color_convertor *conv, color_format from,
			       color_format to)
{
	(void)conv;
	return color_fast_accept(from, to);
}

static int conv_scalar(color_convertor_ctx *ctx)
{
	struct color_fast_plan plan;
	size_t pixels, slen, dlen;
	if (unlikely(!ctx || !ctx->conv))
		RET(EINVAL);
	if (!color_fast_build_plan(ctx, &plan))
		RET(ENOTSUP);
	if (unlikely(ctx->width > SIZE_MAX / ctx->height))
		RET(EOVERFLOW);
	pixels = ctx->width * ctx->height;
	if (unlikely(
		    !color_image_size(ctx->from, ctx->width, ctx->height,
				      &slen) ||
		    !color_image_size(ctx->to, ctx->width, ctx->height, &dlen)))
		RET(EOVERFLOW);
	/* Only 32->32 and 24->24 are safe when src == dst; reject partial overlap. */
	if (ctx->src.ptr != ctx->dest.ptr &&
	    color_ranges_overlap(ctx->src.ptr, slen, ctx->dest.ptr, dlen))
		RET(ENOTSUP);
	if (ctx->src.ptr == ctx->dest.ptr && plan.kind != COLOR_FAST_32_TO_32 &&
	    plan.kind != COLOR_FAST_24_SWAP)
		RET(ENOTSUP);
	return color_scalar_run(&plan, ctx->src.ptr, ctx->dest.ptr, pixels);
}

REGISTER_COLOR_CONVERTOR(scalar) {
	.name = "scalar",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_scalar_accept,
	.priority = COLOR_CONVERTOR_PRIO_SCALAR,
	.flags = COLOR_CONVERTOR_FLAG_SCALAR | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_scalar,
};
