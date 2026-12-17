/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <platform.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/mm/memory.h>
#include "internal.h"

extern void color_ssse3_32_to_32(uint8_t *dst, const uint8_t *src,
				 size_t pixels, const uint8_t tbl16[16],
				 uint32_t alpha_mask, uint32_t alpha_val);
extern void color_avx2_32_to_32(uint8_t *dst, const uint8_t *src, size_t pixels,
				const uint8_t tbl16[16], uint32_t alpha_mask,
				uint32_t alpha_val);

static bool x86_has_ssse3(void)
{
	uint32_t a, b, c, d;
	x86_cpuid(1, 0, &a, &b, &c, &d);
	return (c & BIT(9)) != 0;
}

static bool x86_has_avx2(void)
{
	uint32_t a, b, c, d, lo, hi;
	x86_cpuid(0, 0, &a, &b, &c, &d);
	if (a < 7)
		return false;
	x86_cpuid(1, 0, &a, &b, &c, &d);
	if (!(c & BIT(27)) || !(c & BIT(28)))
		return false;
	asm volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
	if ((lo & 6U) != 6U)
		return false;
	x86_cpuid(7, 0, &a, &b, &c, &d);
	return (b & BIT(5)) != 0;
}

static int color_x86_check_common(color_convertor_ctx *ctx,
				  struct color_fast_plan *plan, size_t *pixels)
{
	size_t slen, dlen;
	if (unlikely(!ctx || !ctx->conv))
		RET(EINVAL);
	if (!color_fast_build_plan(ctx, plan))
		RET(ENOTSUP);
	if (unlikely(ctx->width > SIZE_MAX / ctx->height))
		RET(EOVERFLOW);
	*pixels = ctx->width * ctx->height;
	if (unlikely(
		    !color_image_size(ctx->from, ctx->width, ctx->height,
				      &slen) ||
		    !color_image_size(ctx->to, ctx->width, ctx->height, &dlen)))
		RET(EOVERFLOW);
	if (!mm_virt_is_normal(ctx->src.ptr, slen) ||
	    !mm_virt_is_normal(ctx->dest.ptr, dlen))
		RET(ENOTSUP);
	if (ctx->src.ptr != ctx->dest.ptr &&
	    color_ranges_overlap(ctx->src.ptr, slen, ctx->dest.ptr, dlen))
		RET(ENOTSUP);
	if (ctx->src.ptr == ctx->dest.ptr &&
	    plan->kind != COLOR_FAST_32_TO_32 &&
	    plan->kind != COLOR_FAST_24_SWAP)
		RET(ENOTSUP);
	return 0;
}

static bool conv_x86_32_accept(color_convertor *conv, color_format from,
			       color_format to)
{
	(void)conv;
	return from != to && color_is_rgb32(from) && color_is_rgb32(to);
}

static int conv_sse2(color_convertor_ctx *ctx)
{
	struct color_fast_plan plan;
	size_t pixels;
	int r = color_x86_check_common(ctx, &plan, &pixels);
	if (r)
		return r;
	if (plan.kind != COLOR_FAST_32_TO_32)
		RET(ENOTSUP);
	const uint32_t *s = (const uint32_t *)ctx->src.ptr;
	uint32_t *d = (uint32_t *)ctx->dest.ptr;
	uint32_t s0 = plan.map[0] * 8U, s1 = plan.map[1] * 8U,
		 s2 = plan.map[2] * 8U, s3 = plan.map[3] * 8U;
	uint32_t amask = plan.set_alpha ? ~(0xffU << (plan.dst_alpha * 8U)) :
					  0xffffffffU;
	uint32_t aval = plan.set_alpha ? ((uint32_t)plan.alpha_val
					  << (plan.dst_alpha * 8U)) :
					 0U;
	for (size_t i = 0; i < pixels; i++) {
		uint32_t v = s[i];
		uint32_t out = (((v >> s0) & 0xffU)) |
			       (((v >> s1) & 0xffU) << 8) |
			       (((v >> s2) & 0xffU) << 16) |
			       (((v >> s3) & 0xffU) << 24);
		d[i] = (out & amask) | aval;
	}
	return 0;
}

static int conv_ssse3(color_convertor_ctx *ctx)
{
	struct color_fast_plan plan;
	size_t pixels, done;
	uint8_t tbl[16];
	uint32_t amask = 0, aval = 0;
	int r;
	if (!x86_has_ssse3())
		RET(ENOTSUP);
	r = color_x86_check_common(ctx, &plan, &pixels);
	if (r)
		return r;
	if (plan.kind != COLOR_FAST_32_TO_32)
		RET(ENOTSUP);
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
		color_ssse3_32_to_32(ctx->dest.ptr, ctx->src.ptr, done, tbl,
				     amask, aval);
	if (done < pixels)
		return color_scalar_run(
			&plan, (const uint8_t *)ctx->src.ptr + done * 4,
			(uint8_t *)ctx->dest.ptr + done * 4, pixels - done);
	return 0;
}

static int conv_avx2(color_convertor_ctx *ctx)
{
	struct color_fast_plan plan;
	size_t pixels, done;
	uint8_t tbl[16];
	uint32_t amask = 0, aval = 0;
	int r;
	if (!x86_has_avx2())
		RET(ENOTSUP);
	r = color_x86_check_common(ctx, &plan, &pixels);
	if (r)
		return r;
	if (plan.kind != COLOR_FAST_32_TO_32)
		RET(ENOTSUP);
	for (unsigned p = 0; p < 4; p++)
		for (unsigned c = 0; c < 4; c++)
			tbl[p * 4 + c] = (uint8_t)(p * 4 + plan.map[c]);
	if (plan.set_alpha) {
		uint32_t shift = (uint32_t)plan.dst_alpha * 8U;
		amask = ~(0xffU << shift);
		aval = (uint32_t)plan.alpha_val << shift;
	}
	done = pixels & ~(size_t)7;
	if (done)
		color_avx2_32_to_32(ctx->dest.ptr, ctx->src.ptr, done, tbl,
				    amask, aval);
	if (done < pixels)
		return color_scalar_run(
			&plan, (const uint8_t *)ctx->src.ptr + done * 4,
			(uint8_t *)ctx->dest.ptr + done * 4, pixels - done);
	return 0;
}

REGISTER_COLOR_CONVERTOR(sse2) {
	.name = "sse2",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_x86_32_accept,
	.priority = COLOR_CONVERTOR_PRIO_SSE2,
	.flags = COLOR_CONVERTOR_FLAG_SIMD | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_sse2,
};

REGISTER_COLOR_CONVERTOR(ssse3) {
	.name = "ssse3",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_x86_32_accept,
	.priority = COLOR_CONVERTOR_PRIO_SSSE3,
	.flags = COLOR_CONVERTOR_FLAG_SIMD | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_ssse3,
};

REGISTER_COLOR_CONVERTOR(avx2) {
	.name = "avx2",
	.from = FORMAT_NONE,
	.to = FORMAT_NONE,
	.is_accept = conv_x86_32_accept,
	.priority = COLOR_CONVERTOR_PRIO_AVX2,
	.flags = COLOR_CONVERTOR_FLAG_SIMD | COLOR_CONVERTOR_FLAG_BENCH,
	.func = conv_avx2,
};
