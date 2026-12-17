/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <platform.h>
#include <asm/hwcap.h>
#include <reference/cpacr.h>
#include <reference/current_el.h>
#include <reference/sctlr.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/mm/memory.h>
#include <kernel/soc/cpu.h>
#include <kernel/task/task-api.h>
#include "internal.h"

extern void color_sve2_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
				uint32_t map_word, uint32_t set_alpha,
				uint32_t dst_alpha, uint32_t alpha_val);
extern void color_sve_24_swap(uint8_t *dst, const uint8_t *src, size_t pixels);
extern void color_sve_24_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
			       uint32_t code, uint8_t alpha);
extern void color_sve_32_to_24(uint8_t *dst, const uint8_t *src, size_t pixels,
			       uint32_t code);
extern void color_sve2_565_to_32(uint8_t *dst, const uint8_t *src,
				 size_t pixels, uint32_t code, uint8_t alpha);
extern void color_sve2_32_to_565(uint8_t *dst, const uint8_t *src,
				 size_t pixels, uint32_t code);

static bool color_sve2_available(void)
{
	return (arm_hwcap() & HWCAP_SVE) != 0 &&
	       (arm_hwcap2() & HWCAP2_SVE2) != 0 && !arm_read_sctlr().A &&
	       sched_can_block();
}

static uint32_t color_sve2_code_to32(const struct color_fast_plan *plan)
{
	uint32_t swap = plan->map[plan->dst_alpha == 0 ? 1 : 0] == 2 ? 1U : 0U;
	return (plan->dst_alpha == 0 ? 0U : 2U) | swap;
}

static uint32_t color_sve2_code_from32(const struct color_fast_plan *plan)
{
	uint32_t src_alpha = (plan->r_idx == 0 || plan->b_idx == 0) ? 3U : 0U;
	uint32_t swap = plan->map[0] > (src_alpha == 0 ? 1U : 0U) ? 1U : 0U;
	return (src_alpha == 0 ? 0U : 2U) | swap;
}

static bool conv_sve2_accept(color_convertor *conv, color_format from,
			     color_format to)
{
	(void)conv;
	return color_fast_accept(from, to);
}

static int conv_sve2(color_convertor_ctx *ctx)
{
	struct color_fast_plan plan;
	size_t pixels, slen, dlen;
	const uint8_t *src;
	uint8_t *dst;
	if (unlikely(!ctx || !ctx->conv))
		RET(EINVAL);
	if (!color_sve2_available())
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
	cpu_atomic_enter();
	if ((arm_read_cpacr_el1().ZEN & 1U) == 0) {
		cpu_atomic_exit();
		RET(ENOTSUP);
	}
	switch (plan.kind) {
	case COLOR_FAST_32_TO_32: {
		uint32_t map_word = (uint32_t)plan.map[0] |
				    ((uint32_t)plan.map[1] << 8) |
				    ((uint32_t)plan.map[2] << 16) |
				    ((uint32_t)plan.map[3] << 24);
		color_sve2_32_to_32(dst, src, pixels, map_word,
				    plan.set_alpha ? 1U : 0U, plan.dst_alpha,
				    plan.alpha_val);
		break;
	}
	case COLOR_FAST_24_SWAP:
		color_sve_24_swap(dst, src, pixels);
		break;
	case COLOR_FAST_24_TO_32:
		color_sve_24_to_32(dst, src, pixels,
				   color_sve2_code_to32(&plan), plan.alpha_val);
		break;
	case COLOR_FAST_32_TO_24:
		color_sve_32_to_24(dst, src, pixels,
				   color_sve2_code_from32(&plan));
		break;
	case COLOR_FAST_565_TO_32:
		color_sve2_565_to_32(dst, src, pixels,
				     color_sve2_code_to32(&plan),
				     plan.alpha_val);
		break;
	case COLOR_FAST_32_TO_565:
		color_sve2_32_to_565(dst, src, pixels,
				     color_sve2_code_from32(&plan));
		break;
	default:
		cpu_atomic_exit();
		RET(ENOTSUP);
	}
	cpu_atomic_exit();
	return 0;
}

REGISTER_COLOR_CONVERTOR(sve2) {
	.name = "sve2",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_sve2_accept,
	.priority = COLOR_CONVERTOR_PRIO_SVE2,
	.flags = COLOR_CONVERTOR_FLAG_SIMD | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_sve2,
};
