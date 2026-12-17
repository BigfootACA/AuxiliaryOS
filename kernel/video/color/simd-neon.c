/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <platform.h>
#include <asm/hwcap.h>
#include <reference/current_el.h>
#include <reference/sctlr.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/mm/memory.h>
#include "internal.h"

extern void color_neon_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
				const uint8_t tbl16[16], uint32_t alpha_mask,
				uint32_t alpha_val);
extern void color_neon_24_swap(uint8_t *dst, const uint8_t *src, size_t pixels);
extern void color_neon_24_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
				uint32_t code, uint8_t alpha);
extern void color_neon_32_to_24(uint8_t *dst, const uint8_t *src, size_t pixels,
				uint32_t code);
extern void color_neon_565_to_32(uint8_t *dst, const uint8_t *src,
				 size_t pixels, uint32_t code, uint8_t alpha);
extern void color_neon_32_to_565(uint8_t *dst, const uint8_t *src,
				 size_t pixels, uint32_t code);

static bool color_neon_available(void)
{
	return (arm_hwcap() & HWCAP_ASIMD) != 0 && !arm_read_sctlr().A;
}

static uint32_t color_order_code_to32(const struct color_fast_plan *plan)
{
	uint32_t swap = plan->map[plan->dst_alpha == 0 ? 1 : 0] == 2 ? 1U : 0U;
	return (plan->dst_alpha == 0 ? 0U : 2U) | swap;
}

static uint32_t color_order_code_from32(const struct color_fast_plan *plan)
{
	uint32_t src_alpha = (plan->r_idx == 0 || plan->b_idx == 0) ? 3U : 0U;
	uint32_t swap = plan->map[0] > (src_alpha == 0 ? 1U : 0U) ? 1U : 0U;
	return (src_alpha == 0 ? 0U : 2U) | swap;
}

static bool conv_neon_accept(color_convertor *conv, color_format from,
			     color_format to)
{
	(void)conv;
	return color_fast_accept(from, to);
}

static int conv_neon(color_convertor_ctx *ctx)
{
	struct color_fast_plan plan;
	size_t pixels, slen, dlen, done = 0;
	const uint8_t *src;
	uint8_t *dst;
	if (unlikely(!ctx || !ctx->conv))
		RET(EINVAL);
	if (!color_neon_available())
		RET(ENOTSUP);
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
	src = ctx->src.ptr, dst = ctx->dest.ptr;
	if (!mm_virt_is_normal(src, slen) || !mm_virt_is_normal(dst, dlen))
		RET(ENOTSUP);
	if (src != dst && color_ranges_overlap(src, slen, dst, dlen))
		RET(ENOTSUP);
	if (src == dst && plan.kind != COLOR_FAST_32_TO_32 &&
	    plan.kind != COLOR_FAST_24_SWAP)
		RET(ENOTSUP);
	switch (plan.kind) {
	case COLOR_FAST_32_TO_32: {
		uint8_t tbl[16];
		uint32_t amask = 0, aval = 0;
		for (unsigned p = 0; p < 4; p++)
			for (unsigned c = 0; c < 4; c++)
				tbl[p * 4 + c] = (uint8_t)(p * 4 + plan.map[c]);
		if (plan.set_alpha) {
			uint32_t shift = (uint32_t)plan.dst_alpha * 8U;
			amask = ~(0xffU << shift);
			aval = (uint32_t)plan.alpha_val << shift;
		}
		done = pixels & ~(size_t)3;
		if (done)
			color_neon_32_to_32(dst, src, done, tbl, amask, aval);
		if (done < pixels)
			return color_scalar_run(&plan, src + done * 4,
						dst + done * 4, pixels - done);
		return 0;
	}
	case COLOR_FAST_24_SWAP:
		done = pixels & ~(size_t)15;
		if (done)
			color_neon_24_swap(dst, src, done);
		if (done < pixels)
			return color_scalar_run(&plan, src + done * 3,
						dst + done * 3, pixels - done);
		return 0;
	case COLOR_FAST_24_TO_32:
		done = pixels & ~(size_t)15;
		if (done)
			color_neon_24_to_32(dst, src, done,
					    color_order_code_to32(&plan),
					    plan.alpha_val);
		if (done < pixels)
			return color_scalar_run(&plan, src + done * 3,
						dst + done * 4, pixels - done);
		return 0;
	case COLOR_FAST_32_TO_24:
		done = pixels & ~(size_t)15;
		if (done)
			color_neon_32_to_24(dst, src, done,
					    color_order_code_from32(&plan));
		if (done < pixels)
			return color_scalar_run(&plan, src + done * 4,
						dst + done * 3, pixels - done);
		return 0;
	case COLOR_FAST_565_TO_32:
		done = pixels & ~(size_t)7;
		if (done)
			color_neon_565_to_32(dst, src, done,
					     color_order_code_to32(&plan),
					     plan.alpha_val);
		if (done < pixels)
			return color_scalar_run(&plan, src + done * 2,
						dst + done * 4, pixels - done);
		return 0;
	case COLOR_FAST_32_TO_565:
		done = pixels & ~(size_t)7;
		if (done)
			color_neon_32_to_565(dst, src, done,
					     color_order_code_from32(&plan));
		if (done < pixels)
			return color_scalar_run(&plan, src + done * 4,
						dst + done * 2, pixels - done);
		return 0;
	default:
		RET(ENOTSUP);
	}
}

REGISTER_COLOR_CONVERTOR(neon) {
	.name = "neon",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_neon_accept,
	.priority = COLOR_CONVERTOR_PRIO_NEON,
	.flags = COLOR_CONVERTOR_FLAG_SIMD | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_neon,
};
